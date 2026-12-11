#ifndef CHROME_BROWSER_UI_ZAN_ZAN_TEXTURE_EMBED_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_TEXTURE_EMBED_POLICY_H_

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <utility>

namespace zan {

inline constexpr int kTextureSlotCount = 3;
inline constexpr int kMaxRecoveryAttempts = 3;

struct TextureRecoveryState {
  uint64_t context_epoch = 1;
  uint64_t last_lost_epoch = 0;
  uint64_t presentation_gen = 1;
  int consecutive_failures = 0;
  bool ever_presented = false;
  bool has_active_layer_resource = false;
  bool needs_rebind = false;
  bool halted = false;
};

inline int RecoveryBackoffMs(int attempt) {
  const int shift = (attempt > 1) ? (attempt - 1) : 0;
  return 100 << (shift < 3 ? shift : 3);
}

inline void InvalidatePendingPresentations(TextureRecoveryState& r) {
  r.has_active_layer_resource = false;
  ++r.presentation_gen;
}
inline void MarkPresentedForEpoch(TextureRecoveryState& r, uint64_t epoch, uint64_t pres_gen) {
  if (r.halted || r.needs_rebind || !r.has_active_layer_resource ||
      epoch != r.context_epoch || epoch == r.last_lost_epoch || pres_gen != r.presentation_gen) {
    return;
  }
  r.ever_presented = true;
  r.consecutive_failures = 0;
}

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

// Permanently halts the surface, retiring all cached slots, stopping any timer,
// and immediately releasing the provider ref so halted views hold no provider.
template <typename SharedImageHandle, typename LossOps>
void HaltTextureSurface(TextureSlotCache<SharedImageHandle>& cache,
                        TextureRecoveryState& r, LossOps& ops) {
  r.halted = true;
  r.needs_rebind = false;
  InvalidatePendingPresentations(r);
  cache.Retire();
  ops.StopRecoveryTimer();
  ops.UnbindLostProvider();
}

// Deduplicated context-loss handler for `lost_epoch`:
// - Ignores stale epochs (`lost_epoch != context_epoch`) and duplicate loss
//   signals within the same epoch (`last_lost_epoch == lost_epoch`).
// - Drops cached SIs and releases the lost provider + detaches old Invar surface
//   immediately so in-flight `SlotLease`s tear down once last holder drops.
// - Halts permanently if never presented or `consecutive_failures >= 3`;
//   otherwise arms bounded backoff recovery via the single `OneShotTimer`.
template <typename SharedImageHandle, typename LossOps>
bool HandleContextLostForEpoch(TextureSlotCache<SharedImageHandle>& cache,
                               TextureRecoveryState& r, uint64_t lost_epoch,
                               LossOps& ops) {
  if (r.halted || lost_epoch != r.context_epoch ||
      r.last_lost_epoch == lost_epoch) {
    return false;
  }
  r.last_lost_epoch = lost_epoch;
  InvalidatePendingPresentations(r);
  cache.Clear();
  ++r.consecutive_failures;
  if (!r.ever_presented || r.consecutive_failures >= kMaxRecoveryAttempts) {
    HaltTextureSurface(cache, r, ops);
    return false;
  }
  r.needs_rebind = true;
  ops.UnbindLostProvider();
  ops.StartRecoveryTimer(RecoveryBackoffMs(r.consecutive_failures));
  return true;
}

// Bounded recovery attempt (driven ONLY by the single `OneShotTimer`):
// Binds new provider FIRST, verifies Chromium active GPU LUID, and attaches a
// fresh Invar texture surface with a new 3-slot ring (`AttachWithLuid`).
template <typename SharedImageHandle, typename RebindOps>
bool AttemptBoundedRecovery(TextureSlotCache<SharedImageHandle>& cache,
                            TextureRecoveryState& r, RebindOps& ops) {
  if (r.halted || !r.needs_rebind) return false;
  ops.StopRecoveryTimer();
  if (BindAndVerifyAdapterBeforeAttach(ops)) {
    ++r.context_epoch;
    r.needs_rebind = false;
    ops.RequestInvarRedraw();
    return true;
  }
  ++r.consecutive_failures;
  if (r.consecutive_failures >= kMaxRecoveryAttempts) {
    HaltTextureSurface(cache, r, ops);
    return false;
  }
  ops.StartRecoveryTimer(RecoveryBackoffMs(r.consecutive_failures));
  return false;
}

// Handles Viz release_cb for PR-b + PR-c:
// - `is_lost == true`: never return writable slot, destroy `si` at scope exit;
//   cross-epoch stale `is_lost` is ignored; current-epoch `is_lost` routes into
//   `HandleContextLostForEpoch` (or retires when `recovery == nullptr`).
// - `cache && cache->retired`: already retired, never return writable slot.
// - Otherwise constructs move-only `SlotLease` and hands to `SignalSyncToken`
//   or lets `~SlotLease()` return the slot synchronously on scope exit.
template <typename SharedImageHandle, typename ReleaseFn, typename DeferOps>
void CompleteOrDeferTextureRelease(TextureSlotCache<SharedImageHandle>* cache,
                                   SharedImageHandle si,
                                   const TextureFrameQuad& q,
                                   bool has_sync_token, bool is_lost,
                                   ReleaseFn release_fn, DeferOps& ops,
                                   TextureRecoveryState* recovery = nullptr,
                                   uint64_t submitted_epoch = 0) {
  if (is_lost) {
    if (cache && recovery) {
      HandleContextLostForEpoch(*cache, *recovery, submitted_epoch, ops);
    } else if (cache) {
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

struct TexturePixelSize {
  int32_t w = 1;
  int32_t h = 1;
  bool operator==(const TexturePixelSize&) const = default;
};

// Computes physical backing pixel size for a logical DIP rect at `scale`.
// Uses ceiling (with 1e-6 epsilon for exact binary-float multiples) so
// fractional DPIs (125%, 150%, 175%) never under-allocate by 1 physical pixel
// and leave a sub-pixel edge gap between the texture quad and shadow frame.
inline TexturePixelSize ComputeTextureBackingSizePx(int dip_w,
                                                    int dip_h,
                                                    double scale) {
  const double s = (scale > 0.0) ? scale : 1.0;
  auto to_px = [s](int dip) -> int32_t {
    if (dip <= 0) return 1;
    return std::max<int32_t>(
        1, static_cast<int32_t>(std::ceil(static_cast<double>(dip) * s - 1e-6)));
  };
  return {to_px(dip_w), to_px(dip_h)};
}

inline constexpr int kFirstFrameTimeoutMs = 1500;

inline void ResetRecoveryForDetach(TextureRecoveryState& r) {
  InvalidatePendingPresentations(r);
  ++r.context_epoch;
  r.needs_rebind = false;
}

template <typename SharedImageHandle, typename HaltOps>
inline bool HandleFirstFrameImportFailure(
    TextureSlotCache<SharedImageHandle>& cache,
    TextureRecoveryState& r,
    HaltOps& ops) {
  if (r.ever_presented || r.halted || r.needs_rebind) return false;
  HaltTextureSurface(cache, r, ops);
  return true;
}

template <typename SharedImageHandle, typename HaltOps>
inline bool HandleFirstFrameTimeout(TextureSlotCache<SharedImageHandle>& cache,
                                    TextureRecoveryState& r,
                                    HaltOps& ops) {
  if (r.has_active_layer_resource || r.halted || r.needs_rebind) return false;
  HaltTextureSurface(cache, r, ops);
  return true;
}

// Single-owner presentation plan for the Windows floating sidebar under
// `--zan-win-texture-embed`. Invariants:
// - When `switch_enabled == false`, always keeps the legacy path untouched.
// - During `texture_recovering`, recovery timer exclusively owns re-attach
//   (`should_attach_texture == false`).
// - Legacy HWND stays visible until `texture_has_frame == true` (no blank card
//   on first attach, late first frame, missing first frame, or recovery gap).
// - When flying out on the texture path, card corner radii match shadow radii
//   1:1 with `fast_rounded_corner = true` so only the card is clipped while
//   `ShadowFrameView` paints the shadow outside the clip at identical bounds.
struct FlyoutTexturePresentationPlan {
  bool use_texture_view = false;
  bool should_attach_texture = false;
  bool show_texture_view = false;
  bool show_legacy_host = true;
  int card_top_radius_dip = 0;
  int card_bottom_radius_dip = 0;
  bool fast_rounded_corner = false;
  int shadow_top_radius_dip = 0;
  int shadow_bottom_radius_dip = 0;
};

inline FlyoutTexturePresentationPlan ResolveFlyoutTexturePresentation(
    bool switch_enabled,
    bool flyout_active,
    bool has_non_empty_bounds,
    bool texture_attached,
    bool texture_fallback,
    int top_radius_dip,
    int bottom_radius_dip,
    int min_flyout_radius_dip = 8,
    bool texture_has_frame = false,
    bool texture_recovering = false) {
  FlyoutTexturePresentationPlan plan;
  if (flyout_active) {
    const int min_r = std::max(0, min_flyout_radius_dip);
    plan.shadow_top_radius_dip = std::max(top_radius_dip, min_r);
    plan.shadow_bottom_radius_dip = std::max(bottom_radius_dip, min_r);
  }
  if (!switch_enabled || !flyout_active || texture_fallback) {
    return plan;
  }
  const bool has_lifecycle = texture_attached || texture_recovering;
  plan.use_texture_view = has_lifecycle || has_non_empty_bounds;
  plan.should_attach_texture =
      !texture_attached && !texture_recovering && has_non_empty_bounds;
  plan.show_texture_view = texture_attached;
  const bool handoff_ready =
      texture_attached && texture_has_frame && !texture_recovering;
  plan.show_legacy_host = !handoff_ready;
  if (plan.show_texture_view) {
    plan.card_top_radius_dip = plan.shadow_top_radius_dip;
    plan.card_bottom_radius_dip = plan.shadow_bottom_radius_dip;
    plan.fast_rounded_corner =
        plan.card_top_radius_dip > 0 || plan.card_bottom_radius_dip > 0;
  }
  return plan;
}

// Tracks effective drawn visibility (self AND ancestors) so a texture view
// whose own `GetVisible()` stays true while an ancestor (`ZanShellView`) is
// hidden never pushes snapshots or kicks VSync until actually drawn again.
struct TextureVisibilityGate {
  bool effective_visible = false;
  bool snapshot_dirty = false;

  bool OnSnapshotPushed(bool attached) {
    if (!attached || !effective_visible) {
      snapshot_dirty = true;
      return false;
    }
    snapshot_dirty = false;
    return true;
  }

  bool OnVisibilityChanged(bool is_drawn, bool attached, bool has_snapshot) {
    effective_visible = is_drawn;
    if (!effective_visible || !attached) {
      return false;
    }
    if (snapshot_dirty && has_snapshot) {
      snapshot_dirty = false;
      return true;
    }
    return false;
  }
};

}  // namespace zan
#endif  // CHROME_BROWSER_UI_ZAN_ZAN_TEXTURE_EMBED_POLICY_H_
