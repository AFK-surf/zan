#ifndef CHROME_BROWSER_UI_ZAN_ZAN_DRM_INVAR_SURFACE_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_DRM_INVAR_SURFACE_POLICY_H_

#include <climits>
#include <cmath>
#include <cstdint>
#include <string_view>

#include "chrome/browser/ui/zan/zan_drm_container_host.h"
#include "chrome/browser/ui/zan/zan_invar_abi.h"

namespace zan {

inline constexpr std::string_view kDrmInvarSurfaceKind = "drm_container";

// Window property registered on the top-level browser HWND for the auto-hidden
// flyout sidebar (shared contract with `zan_invar_view_win.cc:kFlyoutProperty`).
inline constexpr wchar_t kDrmWinFlyoutSidebarProp[] = L"Zan.FlyoutSidebar";

struct DrmInvarPixelRect {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;

  bool operator==(const DrmInvarPixelRect&) const = default;
};

struct DrmWinPlaceDecision {
  bool show = false;
  bool insert_after_flyout = false;
  bool no_zorder = false;

  bool operator==(const DrmWinPlaceDecision&) const = default;
};

namespace detail {

inline int ClampRoundToInt(double v) {
  if (!std::isfinite(v)) {
    return 0;
  }
  constexpr double kMinInt = static_cast<double>(INT_MIN);
  constexpr double kMaxInt = static_cast<double>(INT_MAX);
  if (v <= kMinInt) {
    return INT_MIN;
  }
  if (v >= kMaxInt) {
    return INT_MAX;
  }
  return static_cast<int>(std::lround(v));
}

inline int EdgeExtentToPixels(int origin_dip,
                              double origin_px_d,
                              int origin_px,
                              int extent_dip,
                              double scale) {
  if (extent_dip <= 0) {
    return 0;
  }
  const double far_d =
      (static_cast<double>(origin_dip) + static_cast<double>(extent_dip)) *
      scale;
  constexpr double kMinInt = static_cast<double>(INT_MIN);
  constexpr double kMaxInt = static_cast<double>(INT_MAX);
  if (std::isfinite(origin_px_d) && std::isfinite(far_d) &&
      origin_px_d > kMinInt && origin_px_d < kMaxInt && far_d > kMinInt &&
      far_d < kMaxInt) {
    const int far_px = ClampRoundToInt(far_d);
    const int64_t diff =
        static_cast<int64_t>(far_px) - static_cast<int64_t>(origin_px);
    if (diff <= 0) {
      return 0;
    }
    return diff > INT_MAX ? INT_MAX : static_cast<int>(diff);
  }
  const int raw = ClampRoundToInt(static_cast<double>(extent_dip) * scale);
  return raw > 0 ? raw : 0;
}

}  // namespace detail

// Converts top-left DIP bounds to physical pixels for Win32 `SetWindowPos`
// using edge-based rounding (`right = round((x + w) * scale)`) so fractional
// DPI does not drift right/bottom edges by 1px. Uses live window `dpi` when
// non-zero; otherwise falls back to `bounds.device_scale_factor` (or 1.0 if
// non-finite or non-positive). Negative sizes clamp to 0.
inline DrmInvarPixelRect DrmDipToWinPixels(const DrmContainerBounds& bounds,
                                           uint32_t dpi) {
  const double scale =
      dpi != 0 ? (static_cast<double>(dpi) / 96.0)
               : ((std::isfinite(bounds.device_scale_factor) &&
                   bounds.device_scale_factor > 0.0f)
                      ? static_cast<double>(bounds.device_scale_factor)
                      : 1.0);
  const double left_d = static_cast<double>(bounds.x) * scale;
  const double top_d = static_cast<double>(bounds.y) * scale;
  const int left = detail::ClampRoundToInt(left_d);
  const int top = detail::ClampRoundToInt(top_d);
  return DrmInvarPixelRect{
      .x = left,
      .y = top,
      .width = detail::EdgeExtentToPixels(bounds.x, left_d, left, bounds.width,
                                          scale),
      .height = detail::EdgeExtentToPixels(bounds.y, top_d, top, bounds.height,
                                           scale),
  };
}

// Decides Win32 `SetWindowPos` show/hide and Z-order policy so an active
// auto-hidden flyout sidebar stays above the DRM child HWND, matching
// `zan_invar_view_win.cc` (`IsWindowVisible(flyout)` required).
inline constexpr DrmWinPlaceDecision ComputeDrmWinPlaceDecision(
    bool visible,
    bool flyout_exists,
    bool flyout_is_not_self,
    bool flyout_is_window,
    bool flyout_same_parent,
    bool flyout_is_visible) {
  if (!visible) {
    return DrmWinPlaceDecision{
        .show = false,
        .insert_after_flyout = false,
        .no_zorder = true,
    };
  }
  const bool below_flyout = flyout_exists && flyout_is_not_self &&
                            flyout_is_window && flyout_same_parent &&
                            flyout_is_visible;
  return DrmWinPlaceDecision{
      .show = true,
      .insert_after_flyout = below_flyout,
      .no_zorder = false,
  };
}

// Mixed-version safety gate: an older UI library without
// `ZAN_INVAR_CAP_DRM_CONTAINER` or without any required surface symbol causes
// `ZanDrmInvarSurface::Create` to fail open to Chromium.
inline constexpr bool DrmInvarSurfaceCapsReady(uint32_t capabilities,
                                               bool has_attach_ex,
                                               bool has_detach,
                                               bool has_push_snapshot,
                                               bool has_native_view) {
  return (capabilities & ZAN_INVAR_CAP_DRM_CONTAINER) != 0 && has_attach_ex &&
         has_detach && has_push_snapshot && has_native_view;
}

// Local fail-open deadline for Windows `mb_embed_prepare_show` (invar#2708).
// Bounds worst-case reveal latency from initial hide->show transition so a tab
// can never stall hidden even under continuous resize.
inline constexpr int kDrmPrepareShowFailOpenMs = 150;

inline constexpr bool DrmInvarPrepareShowCapsReady(uint32_t capabilities,
                                                   bool has_set_cb,
                                                   bool has_prepare,
                                                   bool has_cancel) {
  return (capabilities & ZAN_INVAR_CAP_PREPARE_SHOW) != 0 && has_set_cb &&
         has_prepare && has_cancel;
}

enum class DrmPrepareShowPhase {
  kHidden = 0,
  kPreparing,
  kShown,
};

struct DrmPrepareShowAction {
  bool cancel_old_ticket = false;
  uint64_t old_ticket = 0;
  bool resize_hidden = false;
  bool request_prepare = false;
  bool show_now = false;
  bool hide_now = false;
  bool arm_timer = false;
};

inline constexpr bool DrmBoundsEqual(const DrmContainerBounds& a,
                                     const DrmContainerBounds& b) {
  return a.x == b.x && a.y == b.y && a.width == b.width &&
         a.height == b.height && a.device_scale_factor == b.device_scale_factor;
}

// Pure C++20 state machine governing Windows `mb_embed_prepare_show`
// (invar#2708):
// - Always sizes the hidden surface before asking Invar to prepare.
// - While preparing, resize/move updates the hidden bounds in place without
//   cancelling the active ticket or resetting the 150ms reveal deadline.
// - On local 150ms fail-open timeout, reveals immediately WITHOUT cancelling
//   the ticket (per Invar's "showing without waiting is always right" contract,
//   avoiding a hide-then-show white flash); tracks the unreaped ticket so a
//   subsequent hide/detach cancels it cleanly.
// - Handles synchronous re-entrancy inside `prepare_show()` (including sync
//   hide/detach cancelling the freshly returned ticket).
class DrmPrepareShowMachine {
 public:
  DrmPrepareShowPhase phase() const { return phase_; }
  uint64_t active_ticket() const { return active_ticket_; }
  uint64_t late_ticket() const { return late_ticket_; }
  const DrmContainerBounds& bounds() const { return bounds_; }

  DrmPrepareShowAction OnPlace(const DrmContainerBounds& bounds,
                               bool visible,
                               bool can_prepare) {
    DrmPrepareShowAction act;
    if (!visible) {
      CancelAnyTicket(act);
      phase_ = DrmPrepareShowPhase::kHidden;
      ClearSyncPrepared();
      bounds_ = bounds;
      act.hide_now = true;
      return act;
    }

    // Empty bounds stay hidden so when real non-empty bounds arrive we still
    // run `prepare_show` instead of jumping straight into `kShown`.
    if (bounds.width <= 0 || bounds.height <= 0) {
      CancelAnyTicket(act);
      phase_ = DrmPrepareShowPhase::kHidden;
      ClearSyncPrepared();
      bounds_ = bounds;
      act.hide_now = true;
      return act;
    }

    if (!can_prepare) {
      CancelAnyTicket(act);
      phase_ = DrmPrepareShowPhase::kShown;
      ClearSyncPrepared();
      bounds_ = bounds;
      act.show_now = true;
      return act;
    }

    if (phase_ == DrmPrepareShowPhase::kShown) {
      bounds_ = bounds;
      act.show_now = true;
      return act;
    }

    if (phase_ == DrmPrepareShowPhase::kPreparing) {
      if (DrmBoundsEqual(bounds_, bounds)) {
        return act;  // Idempotent while already preparing at the same bounds.
      }
      // Resize hidden surface in place without cancelling the ticket or
      // resetting the 150ms reveal deadline: Invar paints at the new size and
      // continuous drag-resize can never starve reveal.
      bounds_ = bounds;
      act.resize_hidden = true;
      return act;
    }

    // Transition kHidden -> kPreparing: cancel any stale late ticket first.
    CancelAnyTicket(act);
    phase_ = DrmPrepareShowPhase::kPreparing;
    ClearSyncPrepared();
    bounds_ = bounds;
    act.resize_hidden = true;
    act.request_prepare = true;
    return act;
  }

  void BeginPrepareCall() {
    in_prepare_call_ = true;
    ClearSyncPrepared();
  }

  DrmPrepareShowAction EndPrepareCall(uint64_t ticket) {
    in_prepare_call_ = false;
    DrmPrepareShowAction act;
    if (phase_ != DrmPrepareShowPhase::kPreparing) {
      ClearSyncPrepared();
      if (ticket != 0) {
        act.cancel_old_ticket = true;
        act.old_ticket = ticket;
      }
      return act;
    }
    if (ticket == 0) {
      ClearSyncPrepared();
      phase_ = DrmPrepareShowPhase::kShown;
      active_ticket_ = 0;
      act.show_now = true;
      return act;
    }
    active_ticket_ = ticket;
    if (has_sync_prepared_ && sync_prepared_ticket_ == ticket) {
      const int32_t how = sync_prepared_how_;
      ClearSyncPrepared();
      return OnPrepared(ticket, how);
    }
    ClearSyncPrepared();
    act.arm_timer = true;
    return act;
  }

  DrmPrepareShowAction OnPrepared(uint64_t ticket, int32_t how) {
    DrmPrepareShowAction act;
    if (ticket == 0) {
      return act;
    }
    if (late_ticket_ != 0 && ticket == late_ticket_) {
      late_ticket_ = 0;
      return act;
    }
    if (phase_ != DrmPrepareShowPhase::kPreparing) {
      return act;
    }
    if (in_prepare_call_ && active_ticket_ == 0) {
      has_sync_prepared_ = true;
      sync_prepared_ticket_ = ticket;
      sync_prepared_how_ = how;
      return act;
    }
    if (ticket != active_ticket_) {
      return act;
    }
    active_ticket_ = 0;
    if (how == ZAN_INVAR_PREPARED_DETACHED) {
      phase_ = DrmPrepareShowPhase::kHidden;
      return act;
    }
    // READY, TIMED_OUT, LAPSED, CANCELLED (while we still want to be visible)
    // fail open so the container can never strand hidden.
    phase_ = DrmPrepareShowPhase::kShown;
    act.show_now = true;
    return act;
  }

  DrmPrepareShowAction OnFailOpenTimeout(uint64_t ticket) {
    DrmPrepareShowAction act;
    if (phase_ != DrmPrepareShowPhase::kPreparing || ticket == 0 ||
        ticket != active_ticket_) {
      return act;
    }
    // Reveal without cancelling so an in-flight prepared page is not pushed
    // back to hidden right before reveal; keep `late_ticket_` for hide/detach.
    late_ticket_ = active_ticket_;
    active_ticket_ = 0;
    phase_ = DrmPrepareShowPhase::kShown;
    act.show_now = true;
    return act;
  }

  DrmPrepareShowAction OnDetach() {
    DrmPrepareShowAction act;
    CancelAnyTicket(act);
    phase_ = DrmPrepareShowPhase::kHidden;
    in_prepare_call_ = false;
    ClearSyncPrepared();
    return act;
  }

 private:
  void CancelAnyTicket(DrmPrepareShowAction& act) {
    const uint64_t t = active_ticket_ != 0 ? active_ticket_ : late_ticket_;
    if (t != 0) {
      act.cancel_old_ticket = true;
      act.old_ticket = t;
    }
    active_ticket_ = 0;
    late_ticket_ = 0;
  }

  void ClearSyncPrepared() {
    has_sync_prepared_ = false;
    sync_prepared_ticket_ = 0;
    sync_prepared_how_ = 0;
  }

  DrmPrepareShowPhase phase_ = DrmPrepareShowPhase::kHidden;
  uint64_t active_ticket_ = 0;
  uint64_t late_ticket_ = 0;
  DrmContainerBounds bounds_{};
  bool in_prepare_call_ = false;
  bool has_sync_prepared_ = false;
  uint64_t sync_prepared_ticket_ = 0;
  int32_t sync_prepared_how_ = 0;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_DRM_INVAR_SURFACE_POLICY_H_
