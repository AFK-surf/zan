#ifndef CHROME_BROWSER_UI_ZAN_ZAN_TEXTURE_EMBED_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_TEXTURE_EMBED_POLICY_H_

#include <array>
#include <cstdint>
#include <utility>

namespace zan {

inline constexpr int kTextureSlotCount = 3;

struct TextureFrameQuad {
  int32_t surface_id = 0, slot_idx = -1;
  uint64_t gen = 0, frame_serial = 0;
};

struct TextureFrameDesc {
  int32_t surface_id = 0, slot_idx = -1;
  uintptr_t nt_handle = 0;
  uint64_t gen = 0;
  int32_t pixel_w = 0, pixel_h = 0;
  uint64_t frame_serial = 0;
  int32_t dip_w = 0, dip_h = 0;
};

struct LuidSnapshot {
  bool hardware_enabled = false, uses_swiftshader = false;
  uint32_t low = 0;
  int32_t high = 0;
};

inline bool IsValidHardwareLuid(const LuidSnapshot& s) {
  return s.hardware_enabled && !s.uses_swiftshader &&
         !(s.low == 0u && s.high == 0);
}

// Bind RasterContextProvider first, then read and verify Chromium's active LUID
// before attaching Invar, so an adapter switch inside Bind cannot slip past.
template <typename AttachOps>
bool BindAndVerifyAdapterBeforeAttach(AttachOps& ops) {
  ops.BindContextProvider();
  if (!ops.IsContextReady()) { ops.UnbindContextProvider(); return false; }
  const LuidSnapshot luid = ops.QueryChromiumLuid();
  if (!IsValidHardwareLuid(luid) || !ops.AttachWithLuid(luid.low, luid.high)) {
    ops.UnbindContextProvider();
    return false;
  }
  return true;
}

template <typename SharedImageHandle>
struct TextureSlotCache {
  struct Slot { SharedImageHandle si{}; uint64_t gen = 0; int32_t pw = 0, ph = 0; };
  std::array<Slot, kTextureSlotCount> slots{};
  bool retired = false;

  bool Matches(int idx, uint64_t gen, int32_t pw, int32_t ph) const {
    const Slot& s = slots[static_cast<size_t>(idx)];
    return static_cast<bool>(s.si) && s.gen == gen && s.pw == pw && s.ph == ph;
  }
  void Clear() { for (auto& s : slots) s = Slot{}; }
  void Retire() { retired = true; Clear(); }
};

// Handles one Invar frame; triggers SubmitAndSchedulePaint ONLY on new frames.
template <typename SharedImageHandle, typename FrameOps>
bool HandleTextureFrameReady(TextureSlotCache<SharedImageHandle>& cache,
                             const TextureFrameDesc& f, FrameOps& ops) {
  if (cache.retired) return false;
  const TextureFrameQuad q{f.surface_id, f.slot_idx, f.gen, f.frame_serial};
  if (f.slot_idx < 0 || f.slot_idx >= kTextureSlotCount || f.pixel_w <= 0 ||
      f.pixel_h <= 0 || f.dip_w <= 0 || f.dip_h <= 0 || f.nt_handle == 0 ||
      !ops.IsContextReady()) {
    ops.ReleaseInvarSlot(q);
    return false;
  }
  auto& slot = cache.slots[static_cast<size_t>(f.slot_idx)];
  if (!cache.Matches(f.slot_idx, f.gen, f.pixel_w, f.pixel_h)) {
    slot = {};
    auto si = ops.ImportSharedTexture(f.nt_handle, f.pixel_w, f.pixel_h);
    if (!si) { ops.ReleaseInvarSlot(q); return false; }
    slot = {std::move(si), f.gen, f.pixel_w, f.pixel_h};
  }
  ops.SubmitAndSchedulePaint(slot.si, q, f.dip_w, f.dip_h);
  return true;
}

// Move-only RAII lease for one in-flight DXGI shared-texture frame.
// Non-copyable, move-constructible only, and intentionally exposes NO early
// `release()` / `reset()` method: the Invar slot is returned and the
// SharedImage handle drops strictly in `~SlotLease()`.
template <typename SharedImageHandle, typename ReleaseFn>
class SlotLease {
 public:
  SlotLease(SharedImageHandle si, TextureFrameQuad quad, ReleaseFn release_fn)
      : si_(std::move(si)),
        quad_(quad),
        release_fn_(std::move(release_fn)),
        armed_(true) {}
  SlotLease(const SlotLease&) = delete;
  SlotLease& operator=(const SlotLease&) = delete;
  SlotLease& operator=(SlotLease&&) = delete;
  SlotLease(SlotLease&& other) noexcept
      : si_(std::move(other.si_)),
        quad_(other.quad_),
        release_fn_(std::move(other.release_fn_)),
        armed_(other.armed_) {
    other.armed_ = false;
  }
  ~SlotLease() {
    if (armed_) {
      armed_ = false;
      release_fn_(quad_);
    }
  }

  const TextureFrameQuad& quad() const { return quad_; }

 private:
  SharedImageHandle si_;
  TextureFrameQuad quad_;
  ReleaseFn release_fn_;
  bool armed_ = false;
};

// Handles Viz release_cb for PR-b:
// - `is_lost == true`: retire probe (if alive), never return writable slot,
//   destroy `si` at scope exit; does not touch other frames' in-flight leases.
// - `cache && cache->retired`: already retired, never return writable slot.
// - Otherwise constructs a move-only `SlotLease`: moves it into
//   `SignalSyncToken` when `has_sync_token && CanSignalSyncToken()`, or lets
//   `~SlotLease()` return the slot synchronously on scope exit.
template <typename SharedImageHandle, typename ReleaseFn, typename DeferOps>
void CompleteOrDeferTextureRelease(TextureSlotCache<SharedImageHandle>* cache,
                                   SharedImageHandle si,
                                   const TextureFrameQuad& q,
                                   bool has_sync_token, bool is_lost,
                                   ReleaseFn release_fn, DeferOps& ops) {
  if (is_lost) {
    if (cache) {
      const bool first_retire = !cache->retired;
      cache->Retire();
      if (first_retire) ops.OnRetiredAfterLost();
    }
    return;
  }
  if (cache && cache->retired) return;
  SlotLease<SharedImageHandle, ReleaseFn> lease(std::move(si), q,
                                                std::move(release_fn));
  if (has_sync_token && ops.CanSignalSyncToken()) {
    ops.SignalSyncToken(std::move(lease));
  }
}

}  // namespace zan
#endif  // CHROME_BROWSER_UI_ZAN_ZAN_TEXTURE_EMBED_POLICY_H_
