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

// Resolves a valid non-zero hardware adapter LUID for
// `mb_render_set_preferred_adapter_luid`. Returns false (and writes 0, 0) when
// hardware acceleration is disabled, SwiftShader is active, or the LUID is not
// yet populated so we never pin an invalid/zero adapter.
inline bool ResolvePreferredAdapterLuid(const LuidSnapshot& snap,
                                        uint32_t* out_low,
                                        int32_t* out_high) {
  if (IsValidHardwareLuid(snap)) {
    if (out_low) *out_low = snap.low;
    if (out_high) *out_high = snap.high;
    return true;
  }
  if (out_low) *out_low = 0u;
  if (out_high) *out_high = 0;
  return false;
}

// Deduplicates process-wide `mb_render_set_preferred_adapter_luid` writes so
// repeated loads or multiple views on the same adapter never re-invoke the
// setter and never clear Invar's 5-minute degraded-adapter cooldown.
struct PreferredAdapterLuidGate {
  bool applied = false;
  uint32_t last_low = 0u;
  int32_t last_high = 0;

  bool ShouldApply(const LuidSnapshot& snap,
                   uint32_t* out_low,
                   int32_t* out_high) {
    uint32_t low = 0u;
    int32_t high = 0;
    if (!ResolvePreferredAdapterLuid(snap, &low, &high)) {
      if (out_low) *out_low = 0u;
      if (out_high) *out_high = 0;
      return false;
    }
    if (applied && last_low == low && last_high == high) {
      if (out_low) *out_low = low;
      if (out_high) *out_high = high;
      return false;
    }
    applied = true;
    last_low = low;
    last_high = high;
    if (out_low) *out_low = low;
    if (out_high) *out_high = high;
    return true;
  }
};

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
    bool texture_recovering = false,
    bool native_page_visible = false) {
  FlyoutTexturePresentationPlan plan;
  if (flyout_active) {
    const int min_r = std::max(0, min_flyout_radius_dip);
    plan.shadow_top_radius_dip = std::max(top_radius_dip, min_r);
    plan.shadow_bottom_radius_dip = std::max(bottom_radius_dip, min_r);
  }
  // A Views texture cannot sit above the empty page's native input HWND.
  // Keep the sidebar on its native sibling while that page is mounted.
  if (!switch_enabled || !flyout_active || texture_fallback ||
      native_page_visible) {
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

// ============================================================================
// PR-e: Pointer / wheel / cursor / capture policy for headless texture views.
// Matches Invar `packages/host/native/win_app.c` (`pointer_by`, `wheel`,
// `cursor_name`, `mb_embed_inject_pointer`, `mb_embed_inject_wheel`).
// ============================================================================

inline constexpr int32_t kInvarPointerDown = 0;
inline constexpr int32_t kInvarPointerMove = 1;
inline constexpr int32_t kInvarPointerUp = 2;
inline constexpr int32_t kInvarPointerCancel = 3;
inline constexpr int32_t kInvarPointerLeave = 7;

inline constexpr int32_t kInvarButtonPrimary = 0;
inline constexpr int32_t kInvarButtonSecondary = 2;
inline constexpr int32_t kInvarButtonMiddle = 3;

inline constexpr int32_t kInvarCursorDefault = 0;
inline constexpr int32_t kInvarCursorHand = 1;
inline constexpr int32_t kInvarCursorIBeam = 2;
inline constexpr int32_t kInvarCursorSizeWE = 3;
inline constexpr int32_t kInvarCursorSizeNS = 4;
inline constexpr int32_t kInvarCursorSizeAll = 5;
inline constexpr int32_t kInvarCursorGrabbing = 6;
inline constexpr int32_t kInvarCursorCross = 7;
inline constexpr int32_t kInvarCursorNotAllowed = 8;
inline constexpr int32_t kInvarCursorSizeNWSE = 9;
inline constexpr int32_t kInvarCursorSizeNESW = 10;

inline constexpr uint32_t kWinWheelPageScroll = 0xFFFFFFFFu;

inline bool IsTextureHostEligibleForAttach(bool interactive,
                                           bool has_texture_support,
                                           bool has_input_support) {
  return interactive ? (has_texture_support && has_input_support)
                     : has_texture_support;
}

inline int32_t MapChangedButtonFlagsToInvar(int changed_button_flags,
                                            int left_flag,
                                            int right_flag,
                                            int middle_flag) {
  if (changed_button_flags & left_flag) return kInvarButtonPrimary;
  if (changed_button_flags & right_flag) return kInvarButtonSecondary;
  if (changed_button_flags & middle_flag) return kInvarButtonMiddle;
  return -1;
}

inline int32_t NormalizeInvarCursorKind(int32_t kind) {
  return (kind >= kInvarCursorDefault && kind <= kInvarCursorSizeNESW)
             ? kind
             : kInvarCursorDefault;
}

struct InvarWheelParams {
  double dx = 0.0;
  double dy = 0.0;
  int32_t mods = 4;  // phase 4 (discrete eased wheel), 0 modifiers.
};

// Converts Chromium `ui::MouseWheelEvent` offsets (±120 per notch on Windows),
// modifier flags, and Windows `SPI_GETWHEELSCROLLLINES` (`wheel_scroll_lines`,
// with `0xFFFFFFFF` = `WHEEL_PAGESCROLL` -> 20 lines) into Invar
// `mb_embed_inject_wheel` deltas and `4 | (mods << 4)` bitmask, matching
// Invar `packages/host/native/win_app.c:1581-1594`.
inline InvarWheelParams TranslateWheelEventToInvar(
    int x_offset,
    int y_offset,
    bool shift,
    bool ctrl,
    bool alt,
    uint32_t wheel_scroll_lines = 3u) {
  const uint32_t eff_lines =
      (wheel_scroll_lines == kWinWheelPageScroll) ? 20u : wheel_scroll_lines;
  const double scale =
      (static_cast<double>(eff_lines) * (100.0 / 3.0)) / 120.0;
  const int32_t mod_bits =
      (shift ? 1 : 0) | (ctrl ? 2 : 0) | (alt ? 4 : 0);
  InvarWheelParams out;
  out.mods = 4 | (mod_bits << 4);
  const double d_x = static_cast<double>(x_offset) * scale;
  const double d_y = static_cast<double>(y_offset) * scale;
  // Shift turns a vertical mouse wheel sideways with negated delta
  // (`win_app.c:1592`); native horizontal wheel keeps positive sign (`+d_x`),
  // while vertical wheel negates (`-d_y`).
  if (x_offset == 0 && y_offset != 0 && shift) {
    out.dx = -d_y;
    out.dy = 0.0;
  } else {
    out.dx = d_x;
    out.dy = -d_y;
  }
  return out;
}

struct InvarPointerEvent {
  int32_t kind = kInvarPointerMove;
  double x = 0.0;
  double y = 0.0;
  int32_t button = kInvarButtonPrimary;
};

// Tracks held pointer buttons and hover state so capture loss, hide, or detach
// deterministically cancels every held button and never leaves Invar stuck in
// a pressed/drag-resize state.
struct TexturePointerState {
  uint8_t pressed_mask = 0;
  bool hovered = false;

  static uint8_t ButtonBit(int32_t button) {
    switch (button) {
      case kInvarButtonPrimary:
        return 1u << 0;
      case kInvarButtonSecondary:
        return 1u << 1;
      case kInvarButtonMiddle:
        return 1u << 2;
      default:
        return 0;
    }
  }

  bool OnDown(int32_t button, double x, double y, InvarPointerEvent* out) {
    const uint8_t bit = ButtonBit(button);
    if (bit == 0) return false;
    pressed_mask |= bit;
    hovered = true;
    *out = {kInvarPointerDown, x, y, button};
    return true;
  }

  InvarPointerEvent OnMove(double x, double y) {
    hovered = true;
    return {kInvarPointerMove, x, y, kInvarButtonPrimary};
  }

  bool OnUp(int32_t button, double x, double y, InvarPointerEvent* out) {
    const uint8_t bit = ButtonBit(button);
    if (bit == 0 || (pressed_mask & bit) == 0) return false;
    pressed_mask &= static_cast<uint8_t>(~bit);
    *out = {kInvarPointerUp, x, y, button};
    return true;
  }

  bool OnExited(InvarPointerEvent* out) {
    // Do not emit leave while a button is held (e.g. dragging sidebar width
    // past the card edge).
    if (pressed_mask != 0 || !hovered) return false;
    hovered = false;
    *out = {kInvarPointerLeave, -1.0, -1.0, kInvarButtonPrimary};
    return true;
  }

  template <typename EmitFn>
  void CancelAllAndLeave(EmitFn&& emit) {
    constexpr int32_t kButtons[3] = {
        kInvarButtonPrimary, kInvarButtonSecondary, kInvarButtonMiddle};
    for (int32_t btn : kButtons) {
      const uint8_t bit = ButtonBit(btn);
      if (pressed_mask & bit) {
        pressed_mask &= static_cast<uint8_t>(~bit);
        emit(InvarPointerEvent{kInvarPointerCancel, -1.0, -1.0, btn});
      }
    }
    if (hovered) {
      hovered = false;
      emit(InvarPointerEvent{kInvarPointerLeave, -1.0, -1.0, kInvarButtonPrimary});
    }
  }
};

}  // namespace zan
#endif  // CHROME_BROWSER_UI_ZAN_ZAN_TEXTURE_EMBED_POLICY_H_
