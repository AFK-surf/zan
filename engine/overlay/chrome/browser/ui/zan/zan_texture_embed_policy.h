#ifndef CHROME_BROWSER_UI_ZAN_ZAN_TEXTURE_EMBED_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_TEXTURE_EMBED_POLICY_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

namespace zan {

inline constexpr int kTextureSlotCount = 3;
inline constexpr int kMaxConsecutiveContextLosses = 3;

struct TextureFrameQuad {
  int32_t surface_id = 0, slot_idx = -1;
  uint64_t gen = 0, frame_serial = 0;
  bool operator==(const TextureFrameQuad&) const = default;
};

struct TextureFrameDesc {
  int32_t surface_id = 0, slot_idx = -1;
  uintptr_t nt_handle = 0;
  uint64_t gen = 0;
  int32_t pw = 0, ph = 0;
  uint64_t frame_serial = 0;
  int32_t dip_w = 0, dip_h = 0;
};

using SharedImageId = uint64_t;
using FrameReleaseDoneCallback = std::function<void(bool gpu_ok, bool is_lost)>;
enum class TextureSurfaceState { kActive, kNeedsRebind, kHaltedBlank, kDetached };

// Shared lifetime accounting surviving Detach()/dtor so late async Viz releases balance.
struct TextureAccounting {
  uint64_t ready_frames = 0, submitted_frames = 0, returned_frames = 0;
  uint64_t imported_shared_images = 0, destroyed_shared_images = 0;
  uint64_t context_losses = 0, outstanding_releases = 0;
  bool detached = false;
  std::function<void(const TextureAccounting&)> on_finalized;
  void MaybeFinalize() const {
    if (detached && outstanding_releases == 0 && on_finalized) on_finalized(*this);
  }
};

class TextureEmbedBackend {
 public:
  virtual ~TextureEmbedBackend() = default;
  virtual bool IsContextReady() = 0;
  virtual bool TryReacquireContext() = 0;
  virtual SharedImageId ImportSharedTexture(uintptr_t nt_handle, int32_t pw, int32_t ph) = 0;
  virtual void SubmitSharedImageFrame(SharedImageId si, const TextureFrameQuad& quad,
                                      int32_t dip_w, int32_t dip_h,
                                      FrameReleaseDoneCallback on_done) = 0;
  virtual void SchedulePaintFullCard(int32_t dip_w, int32_t dip_h) = 0;
  virtual void ClearLayerTexture() = 0;
  virtual void FlushDeadContextFences() = 0;
  virtual void DestroySharedImage(SharedImageId si) = 0;
  virtual bool ReleaseInvarSlot(const TextureFrameQuad& quad) = 0;
  virtual void RequestInvarRedraw() = 0;
  virtual void ScheduleContextRecovery() = 0;
};

// Pure C++20 state machine governing the 3-slot DXGI shared-texture lifecycle,
// GPU-confirmed failure counting, static-surface recovery, and post-detach balance.
class TextureSurfaceController {
 public:
  TextureSurfaceController(int32_t surface_id, TextureEmbedBackend* backend)
      : surface_id_(surface_id),
        backend_(backend),
        accounting_(std::make_shared<TextureAccounting>()),
        alive_(std::make_shared<bool>(true)) {}
  ~TextureSurfaceController() {
    *alive_ = false;
    if (state_ != TextureSurfaceState::kDetached) Detach();
  }
  TextureSurfaceController(const TextureSurfaceController&) = delete;
  TextureSurfaceController& operator=(const TextureSurfaceController&) = delete;

  int32_t surface_id() const { return surface_id_; }
  TextureSurfaceState state() const { return state_; }
  int consecutive_failures() const { return consecutive_failures_; }
  const TextureAccounting& counters() const { return *accounting_; }
  std::shared_ptr<TextureAccounting> accounting() const { return accounting_; }
  size_t pending_retry_release_count() const { return pending_retry_releases_.size(); }

  bool OnFrameReady(const TextureFrameDesc& frame) {
    accounting_->ready_frames++;
    RetryPendingReleases();
    const TextureFrameQuad quad{frame.surface_id, frame.slot_idx, frame.gen,
                                frame.frame_serial};
    if (state_ == TextureSurfaceState::kDetached ||
        state_ == TextureSurfaceState::kHaltedBlank ||
        frame.surface_id != surface_id_ || frame.slot_idx < 0 ||
        frame.slot_idx >= kTextureSlotCount || frame.nt_handle == 0 ||
        frame.pw <= 0 || frame.ph <= 0 || frame.dip_w <= 0 || frame.dip_h <= 0) {
      ReleaseImmediateOrQueue(quad);
      return false;
    }
    if ((state_ == TextureSurfaceState::kNeedsRebind ||
         !backend_->IsContextReady()) &&
        !TryRecoverFromContextLoss(/*request_redraw=*/false)) {
      ReleaseImmediateOrQueue(quad);
      return false;
    }

    SlotEntry& slot = slots_.at(static_cast<size_t>(frame.slot_idx));
    if (slot.si == 0 || slot.gen != frame.gen || slot.pw != frame.pw ||
        slot.ph != frame.ph) {
      DestroySlotSi(slot);
      const SharedImageId imported =
          backend_->ImportSharedTexture(frame.nt_handle, frame.pw, frame.ph);
      if (imported == 0) {
        RecordFailureForCurrentEpoch();
        ReleaseImmediateOrQueue(quad);
        return false;
      }
      slot = SlotEntry{imported, frame.gen, frame.pw, frame.ph};
      accounting_->imported_shared_images++;
    }

    accounting_->submitted_frames++;
    accounting_->outstanding_releases++;
    const uint64_t submitted_epoch = context_epoch_;
    std::shared_ptr<TextureAccounting> acct = accounting_;
    std::weak_ptr<bool> weak_alive = alive_;
    backend_->SubmitSharedImageFrame(
        slot.si, quad, frame.dip_w, frame.dip_h,
        [this, weak_alive, acct, submitted_epoch](bool gpu_ok, bool is_lost) {
          acct->returned_frames++;
          if (acct->outstanding_releases > 0) acct->outstanding_releases--;
          if (!weak_alive.expired()) {
            if (gpu_ok) {
              ever_presented_ = true;
              consecutive_failures_ = 0;
            } else if (is_lost && submitted_epoch == context_epoch_ &&
                       state_ == TextureSurfaceState::kActive) {
              OnContextLost();
            }
          }
          acct->MaybeFinalize();
        });
    // `LayerWithExternalTexture::SetTextureSize` skips same-size updates.
    backend_->SchedulePaintFullCard(frame.dip_w, frame.dip_h);
    return true;
  }

  void OnContextLost() {
    if (state_ == TextureSurfaceState::kDetached) return;
    accounting_->context_losses++;
    RecordFailureForCurrentEpoch();
    backend_->ClearLayerTexture();
    backend_->FlushDeadContextFences();
    DestroyAllSlotSis();
    if (state_ == TextureSurfaceState::kNeedsRebind && !recovery_scheduled_) {
      recovery_scheduled_ = true;
      backend_->ScheduleContextRecovery();
    }
  }

  bool TryRecoverFromContextLoss(bool request_redraw = true) {
    recovery_scheduled_ = false;
    if (state_ == TextureSurfaceState::kDetached ||
        state_ == TextureSurfaceState::kHaltedBlank) {
      return false;
    }
    if (!backend_->TryReacquireContext()) {
      consecutive_failures_++;
      if (!ever_presented_ ||
          consecutive_failures_ >= kMaxConsecutiveContextLosses) {
        state_ = TextureSurfaceState::kHaltedBlank;
        backend_->ClearLayerTexture();
      }
      return false;
    }
    context_epoch_++;
    state_ = TextureSurfaceState::kActive;
    if (request_redraw) backend_->RequestInvarRedraw();
    return true;
  }

  void RetryPendingReleases() {
    if (pending_retry_releases_.empty()) return;
    std::vector<TextureFrameQuad> remaining;
    for (const auto& quad : pending_retry_releases_) {
      if (backend_->ReleaseInvarSlot(quad)) {
        accounting_->returned_frames++;
      } else {
        remaining.push_back(quad);
      }
    }
    pending_retry_releases_ = std::move(remaining);
  }

  void Detach() {
    if (state_ == TextureSurfaceState::kDetached) return;
    state_ = TextureSurfaceState::kDetached;
    accounting_->detached = true;
    backend_->ClearLayerTexture();
    RetryPendingReleases();
    DestroyAllSlotSis();
    accounting_->MaybeFinalize();
  }

 private:
  struct SlotEntry {
    SharedImageId si = 0;
    uint64_t gen = 0;
    int32_t pw = 0, ph = 0;
  };

  void ReleaseImmediateOrQueue(const TextureFrameQuad& quad) {
    if (backend_->ReleaseInvarSlot(quad)) {
      accounting_->returned_frames++;
    } else {
      pending_retry_releases_.push_back(quad);
    }
  }

  void DestroySlotSi(SlotEntry& slot) {
    if (slot.si == 0) return;
    backend_->DestroySharedImage(slot.si);
    accounting_->destroyed_shared_images++;
    slot = SlotEntry{};
  }

  void DestroyAllSlotSis() {
    for (auto& slot : slots_) DestroySlotSi(slot);
  }

  void RecordFailureForCurrentEpoch() {
    if (last_failed_epoch_ != context_epoch_) {
      last_failed_epoch_ = context_epoch_;
      consecutive_failures_++;
    }
    if (!ever_presented_ ||
        consecutive_failures_ >= kMaxConsecutiveContextLosses) {
      state_ = TextureSurfaceState::kHaltedBlank;
      backend_->ClearLayerTexture();
    } else if (state_ == TextureSurfaceState::kActive) {
      state_ = TextureSurfaceState::kNeedsRebind;
    }
  }

  int32_t surface_id_ = 0;
  TextureEmbedBackend* backend_ = nullptr;
  std::shared_ptr<TextureAccounting> accounting_;
  std::shared_ptr<bool> alive_;
  TextureSurfaceState state_ = TextureSurfaceState::kActive;
  bool ever_presented_ = false, recovery_scheduled_ = false;
  int consecutive_failures_ = 0;
  uint64_t context_epoch_ = 1, last_failed_epoch_ = 0;
  std::array<SlotEntry, kTextureSlotCount> slots_;
  std::vector<TextureFrameQuad> pending_retry_releases_;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_TEXTURE_EMBED_POLICY_H_
