#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "chrome/browser/ui/zan/zan_win_layout_policy.h"

#include <windows.h>
#include <commctrl.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <vector>

#include "base/i18n/rtl.h"
#include "base/no_destructor.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/widget/widget.h"
#include "ui/views/win/hwnd_util.h"

namespace zan {

namespace {

struct FlyoutRgnState {
  int w = 0;
  int h = 0;
  int top_radius_px = 0;
  int bottom_radius_px = 0;
  bool is_rtl = false;
  bool operator==(const FlyoutRgnState&) const = default;
};

bool IsChildPlacementSeqCurrent(uintptr_t key, uint64_t expected_seq);

std::map<uintptr_t, FlyoutRgnState>& ChildFlyoutRegions() {
  static base::NoDestructor<std::map<uintptr_t, FlyoutRgnState>> regions;
  return *regions;
}

HRGN CreateHalfTrailingRoundedRgn(int px_w,
                                  int y0,
                                  int y1,
                                  int radius_px,
                                  bool is_top,
                                  bool is_rtl) {
  if (radius_px <= 0) {
    return CreateRectRgn(0, y0, px_w, y1);
  }
  const int left = is_rtl ? 0 : -radius_px;
  const int right = is_rtl ? (px_w + radius_px + 1) : (px_w + 1);
  const int top = is_top ? y0 : (y0 - radius_px);
  const int bottom = is_top ? (y1 + radius_px + 1) : (y1 + 1);
  HRGN rounded =
      CreateRoundRectRgn(left, top, right, bottom, radius_px * 2, radius_px * 2);
  HRGN clip = CreateRectRgn(0, y0, px_w, y1);
  if (!rounded || !clip) {
    if (rounded) {
      DeleteObject(rounded);
    }
    if (clip) {
      DeleteObject(clip);
    }
    return nullptr;
  }
  const int combined = CombineRgn(rounded, rounded, clip, RGN_AND);
  DeleteObject(clip);
  if (combined == ERROR) {
    DeleteObject(rounded);
    return nullptr;
  }
  return rounded;
}

void SyncChildFlyoutRegion(HWND child,
                           HWND parent,
                           uint64_t expected_seq,
                           int px_w,
                           int px_h,
                           int top_radius_px,
                           int bottom_radius_px,
                           bool is_rtl) {
  const int mid_y = px_h / 2;
  const int tr = std::clamp(top_radius_px, 0, std::min(px_w, mid_y));
  const int br = std::clamp(bottom_radius_px, 0, std::min(px_w, px_h - mid_y));
  const uintptr_t key = reinterpret_cast<uintptr_t>(child);
  auto& regions = ChildFlyoutRegions();

  if (tr <= 0 && br <= 0) {
    if (regions.contains(key)) {
      if (SetWindowRgn(child, nullptr, TRUE) != 0) {
        if (IsChildPlacementSeqCurrent(key, expected_seq) && IsWindow(child) &&
            GetParent(child) == parent) {
          regions.erase(key);
        }
      }
    }
    return;
  }

  const FlyoutRgnState next{px_w, px_h, tr, br, is_rtl};
  if (auto it = regions.find(key); it != regions.end() && it->second == next) {
    return;
  }

  // Round only the trailing corners facing the webpage (supporting independent
  // top/bottom radii to match M159 CustomCornersBackground's kTopCorner and
  // kBottomCorner); keep the leading edge flush against the window border.
  HRGN top_half =
      CreateHalfTrailingRoundedRgn(px_w, 0, mid_y, tr, /*is_top=*/true, is_rtl);
  HRGN bot_half = CreateHalfTrailingRoundedRgn(px_w, mid_y, px_h, br,
                                               /*is_top=*/false, is_rtl);
  if (!top_half || !bot_half) {
    if (top_half) {
      DeleteObject(top_half);
    }
    if (bot_half) {
      DeleteObject(bot_half);
    }
    return;
  }
  const int combined = CombineRgn(top_half, top_half, bot_half, RGN_OR);
  DeleteObject(bot_half);
  if (combined == ERROR) {
    DeleteObject(top_half);
    return;
  }
  if (!SetWindowRgn(child, top_half, TRUE)) {
    DeleteObject(top_half);
    return;
  }
  if (IsChildPlacementSeqCurrent(key, expected_seq) && IsWindow(child) &&
      GetParent(child) == parent) {
    regions[key] = next;
  }
}

void PositionChildHwnd(views::NativeViewHost* host,
                       HWND child,
                       int flyout_top_radius_dip,
                       int flyout_bottom_radius_dip,
                       bool flyout_active = false,
                       bool force_raise = false);

struct CachedChildHwndEntry {
  uintptr_t parent_key = 0;
  ChildHwndPlacement placement;
};

std::map<uintptr_t, CachedChildHwndEntry>& ChildHwndPlacements() {
  static base::NoDestructor<std::map<uintptr_t, CachedChildHwndEntry>>
      placements;
  return *placements;
}

uint64_t NextChildPlacementSeq() {
  static uint64_t seq = 0;
  return ++seq;
}

std::map<uintptr_t, uint64_t>& ChildPlacementSeqs() {
  static base::NoDestructor<std::map<uintptr_t, uint64_t>> seqs;
  return *seqs;
}

bool IsChildPlacementSeqCurrent(uintptr_t key, uint64_t expected_seq) {
  const auto& seqs = ChildPlacementSeqs();
  auto it = seqs.find(key);
  return it != seqs.end() && it->second == expected_seq;
}

void CommitChildPlacementIfUnchanged(uintptr_t key,
                                     uintptr_t parent_key,
                                     HWND child,
                                     HWND parent,
                                     uint64_t expected_seq,
                                     const ChildHwndPlacement& placement) {
  if (IsChildPlacementSeqCurrent(key, expected_seq) && IsWindow(child) &&
      GetParent(child) == parent) {
    ChildHwndPlacements()[key] = CachedChildHwndEntry{parent_key, placement};
  }
}

void ReconcileChildHwndIfSuperseded(uintptr_t key,
                                    uintptr_t parent_key,
                                    HWND child,
                                    HWND parent,
                                    uint64_t expected_seq) {
  if (IsChildPlacementSeqCurrent(key, expected_seq) || !IsWindow(child) ||
      GetParent(child) != parent) {
    return;
  }
  static bool reconciling = false;
  if (reconciling) {
    return;
  }
  struct ReconcileGuard {
    bool& flag;
    ~ReconcileGuard() { flag = false; }
  };
  reconciling = true;
  ReconcileGuard guard{reconciling};
  for (int pass = 0; pass < 4; ++pass) {
    auto it_now = ChildHwndPlacements().find(key);
    if (it_now == ChildHwndPlacements().end() ||
        it_now->second.parent_key != parent_key) {
      return;
    }
    auto seq_it = ChildPlacementSeqs().find(key);
    const uint64_t target_seq =
        seq_it != ChildPlacementSeqs().end() ? seq_it->second : 0;
    const ChildHwndPlacement latest = it_now->second.placement;
    if (!latest.visible) {
      if (IsWindowVisible(child)) {
        ShowWindow(child, SW_HIDE);
      }
    } else {
      const UINT flags = latest.flyout
                             ? (SWP_NOACTIVATE | SWP_SHOWWINDOW)
                             : (SWP_NOACTIVATE | SWP_NOZORDER | SWP_SHOWWINDOW);
      SetWindowPos(child, latest.flyout ? HWND_TOP : nullptr, latest.x,
                   latest.y, latest.w, latest.h, flags);
    }
    if (!IsWindow(child) || GetParent(child) != parent ||
        IsChildPlacementSeqCurrent(key, target_seq)) {
      return;
    }
  }
}

std::map<uintptr_t, uint64_t>& HostMemberZEpochs() {
  static base::NoDestructor<std::map<uintptr_t, uint64_t>> epochs;
  return *epochs;
}

std::map<uintptr_t, ForwardedChildKeyTracker>& ForwardedChildKeys() {
  static base::NoDestructor<std::map<uintptr_t, ForwardedChildKeyTracker>>
      trackers;
  return *trackers;
}

constexpr UINT_PTR kZanInvarShortcutSubclassId = 0x5A414E53;

HWND ShortcutForwardTarget(HWND hwnd) {
  HWND target = GetAncestor(hwnd, GA_ROOT);
  if (!target || target == hwnd) {
    target = GetParent(hwnd);
  }
  return (target && target != hwnd && IsWindow(target)) ? target : nullptr;
}

LRESULT CALLBACK ZanInvarShortcutSubclassProc(HWND hwnd,
                                              UINT msg,
                                              WPARAM wparam,
                                              LPARAM lparam,
                                              UINT_PTR u_id_subclass,
                                              DWORD_PTR /*dw_ref_data*/) {
  const uintptr_t child_key = reinterpret_cast<uintptr_t>(hwnd);
  if (msg == WM_NCDESTROY) {
    ForwardedChildKeys().erase(child_key);
    RemoveWindowSubclass(hwnd, ZanInvarShortcutSubclassProc, u_id_subclass);
    return DefSubclassProc(hwnd, msg, wparam, lparam);
  }
  if (msg == WM_KILLFOCUS) {
    ForwardedChildKeys().erase(child_key);
    return DefSubclassProc(hwnd, msg, wparam, lparam);
  }
  if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
    const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    const bool alt =
        (GetKeyState(VK_MENU) & 0x8000) != 0 || ((lparam & (1 << 29)) != 0);
    const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    const bool is_syskey = (msg == WM_SYSKEYDOWN);
    const uint32_t vk = static_cast<uint32_t>(wparam);
    if (ShouldForwardChildHwndKeyToParent(vk, ctrl, alt, shift, is_syskey)) {
      if (HWND target = ShortcutForwardTarget(hwnd)) {
        // Record BEFORE SendMessageW so synchronous focus loss inside the
        // forwarded handler (e.g. sidebar collapse/overlay open) clears it
        // cleanly without leaving a stale entry.
        ForwardedChildKeys()[child_key].RecordForwardedDown(vk);
        SendMessageW(target, msg, wparam, lparam);
        return 0;
      }
    }
  } else if (msg == WM_KEYUP || msg == WM_SYSKEYUP) {
    const uint32_t vk = static_cast<uint32_t>(wparam);
    auto& trackers = ForwardedChildKeys();
    auto it = trackers.find(child_key);
    if (it != trackers.end() && it->second.ConsumeForwardedUp(vk)) {
      if (it->second.empty()) {
        trackers.erase(it);
      }
      if (HWND target = ShortcutForwardTarget(hwnd)) {
        SendMessageW(target, msg, wparam, lparam);
        return 0;
      }
    }
  } else if (msg == WM_SYSCHAR) {
    const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    const bool alt =
        (GetKeyState(VK_MENU) & 0x8000) != 0 || ((lparam & (1 << 29)) != 0);
    const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    uint32_t ch = static_cast<uint32_t>(wparam);
    if (ch >= 'a' && ch <= 'z') {
      ch -= ('a' - 'A');
    }
    if (!ctrl && alt &&
        ShouldForwardChildHwndKeyToParent(ch, false, true, shift, true)) {
      return 0;
    }
  }
  return DefSubclassProc(hwnd, msg, wparam, lparam);
}

// Event-driven Win32 Z-order guard for active flyout sidebars: Chromium's
// `LegacyRenderWidgetHostHWND::SetBounds()` calls `SetWindowPos(hwnd, nullptr,
// ..., SWP_NOREDRAW)` (without `SWP_NOZORDER`) on tab switch, async navigation,
// or bounds updates, which elevates the sibling renderer HWND above our
// `WS_CHILD` flyout. Installing a thread-local `EVENT_OBJECT_SHOW..REORDER`
// hook strictly while at least one flyout child is visible immediately raises
// the flyout back to `HWND_TOP` with 0ms latency and unhooks cleanly on hide,
// collapse, dock, or detach.
HWINEVENTHOOK& FlyoutZOrderHookHandle() {
  static HWINEVENTHOOK hook = nullptr;
  return hook;
}

bool& IsRaisingFlyoutZOrder() {
  static bool raising = false;
  return raising;
}

void RaiseVisibleFlyoutsForParent(HWND parent) {
  if (!parent || !IsWindow(parent) || IsRaisingFlyoutZOrder()) {
    return;
  }
  const uintptr_t parent_key = reinterpret_cast<uintptr_t>(parent);
  std::vector<uintptr_t> candidates;
  for (const auto& [child_key, entry] : ChildHwndPlacements()) {
    if (entry.parent_key == parent_key && entry.placement.visible &&
        entry.placement.flyout) {
      candidates.push_back(child_key);
    }
  }
  if (candidates.empty()) {
    return;
  }
  struct ReentryGuard {
    bool& flag;
    ~ReentryGuard() { flag = false; }
  };
  IsRaisingFlyoutZOrder() = true;
  ReentryGuard guard{IsRaisingFlyoutZOrder()};
  for (uintptr_t child_key : candidates) {
    auto& placements = ChildHwndPlacements();
    auto it = placements.find(child_key);
    if (it == placements.end() || it->second.parent_key != parent_key ||
        !it->second.placement.visible || !it->second.placement.flyout) {
      continue;
    }
    HWND child = reinterpret_cast<HWND>(child_key);
    if (!IsWindow(child) || !IsWindow(parent) || GetParent(child) != parent ||
        GetTopWindow(parent) == child) {
      continue;
    }
    SetWindowPos(child, HWND_TOP, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
  }
}

void CALLBACK ZanFlyoutZOrderWinEventProc(HWINEVENTHOOK /*hook*/,
                                         DWORD event,
                                         HWND hwnd,
                                         LONG id_object,
                                         LONG id_child,
                                         DWORD /*event_thread*/,
                                         DWORD /*event_time*/) {
  if (!hwnd || id_child != CHILDID_SELF) {
    return;
  }
  if (event == EVENT_OBJECT_REORDER &&
      (id_object == OBJID_CLIENT || id_object == OBJID_WINDOW)) {
    RaiseVisibleFlyoutsForParent(hwnd);
  } else if (event == EVENT_OBJECT_SHOW && id_object == OBJID_WINDOW) {
    if (HWND parent = GetParent(hwnd)) {
      RaiseVisibleFlyoutsForParent(parent);
    }
  }
}

void SyncFlyoutZOrderWinEventHook() {
  bool any_flyout = false;
  for (const auto& [child_key, entry] : ChildHwndPlacements()) {
    if (entry.placement.visible && entry.placement.flyout) {
      any_flyout = true;
      break;
    }
  }
  HWINEVENTHOOK& hook = FlyoutZOrderHookHandle();
  if (any_flyout && !hook) {
    hook = SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_REORDER, nullptr,
                           &ZanFlyoutZOrderWinEventProc, GetCurrentProcessId(),
                           GetCurrentThreadId(), WINEVENT_OUTOFCONTEXT);
  } else if (!any_flyout && hook) {
    UnhookWinEvent(hook);
    hook = nullptr;
  }
}

// Track ChildHwndPlacements / PositionChildHwnd below.
void PositionChildHwnd(views::NativeViewHost* host,
                       HWND child,
                       int flyout_top_radius_dip,
                       int flyout_bottom_radius_dip,
                       bool flyout_active,
                       bool force_raise) {
  if (!host || !child || !IsWindow(child)) {
    return;
  }
  views::Widget* widget = host->GetWidget();
  HWND parent = widget ? views::HWNDForWidget(widget) : nullptr;
  if (!parent || GetParent(child) != parent) {
    return;
  }
  const uintptr_t key = reinterpret_cast<uintptr_t>(child);
  const uintptr_t parent_key = reinterpret_cast<uintptr_t>(parent);
  const uint64_t seq_before = NextChildPlacementSeq();
  ChildPlacementSeqs()[key] = seq_before;
  auto& placements = ChildHwndPlacements();
  auto pit = placements.find(key);
  const bool has_prev =
      pit != placements.end() && pit->second.parent_key == parent_key;
  const ChildHwndPlacement prev =
      has_prev ? pit->second.placement : ChildHwndPlacement{};

  const auto& epochs = HostMemberZEpochs();
  auto eit = epochs.find(parent_key);
  const uint64_t member_z_epoch = eit != epochs.end() ? eit->second : 0;

  const gfx::Rect dip_bounds = host->ConvertRectToWidget(host->GetLocalBounds());
  ChildHwndPlacement next;
  next.member_z_epoch = member_z_epoch;
  int top_r_px = 0;
  int bottom_r_px = 0;
  if (host->IsDrawn() && !dip_bounds.IsEmpty()) {
    const UINT dpi = GetDpiForWindow(parent);
    const double scale = dpi > 0 ? static_cast<double>(dpi) / 96.0 : 1.0;
    const ScaledPixelRect px = ComputeScaledChildRect(
        dip_bounds.x(), dip_bounds.y(), dip_bounds.width(), dip_bounds.height(),
        scale);
    if (px.w > 0 && px.h > 0) {
      next.visible = true;
      next.flyout = flyout_active || flyout_top_radius_dip > 0 ||
                    flyout_bottom_radius_dip > 0;
      next.x = px.x;
      next.y = px.y;
      next.w = px.w;
      next.h = px.h;
      top_r_px =
          flyout_top_radius_dip > 0
              ? static_cast<int>(std::lround(
                    static_cast<double>(flyout_top_radius_dip) * scale))
              : 0;
      bottom_r_px =
          flyout_bottom_radius_dip > 0
              ? static_cast<int>(std::lround(
                    static_cast<double>(flyout_bottom_radius_dip) * scale))
              : 0;
    }
  }

  if (next.visible) {
    SyncChildFlyoutRegion(child, parent, seq_before, next.w, next.h, top_r_px,
                          bottom_r_px, base::i18n::IsRTL());
    if (!IsChildPlacementSeqCurrent(key, seq_before) || !IsWindow(child) ||
        GetParent(child) != parent) {
      SyncFlyoutZOrderWinEventHook();
      return;
    }
  }

  ChildHwndPlacement effective_prev = prev;
  if (!next.visible && IsWindowVisible(child)) {
    effective_prev.visible = true;
  }
  const bool flyout_not_on_top =
      next.visible && next.flyout && (GetTopWindow(parent) != child);
  const ChildHwndMoveAction action = PlanChildHwndMove(
      has_prev, effective_prev, next, force_raise, flyout_not_on_top);
  switch (action) {
    case ChildHwndMoveAction::kNone:
      CommitChildPlacementIfUnchanged(key, parent_key, child, parent,
                                      seq_before, next);
      SyncFlyoutZOrderWinEventHook();
      return;
    case ChildHwndMoveAction::kHide: {
      ShowWindow(child, SW_HIDE);
      if (IsChildPlacementSeqCurrent(key, seq_before)) {
        CommitChildPlacementIfUnchanged(key, parent_key, child, parent,
                                        seq_before, next);
      } else {
        ReconcileChildHwndIfSuperseded(key, parent_key, child, parent,
                                       seq_before);
      }
      SyncFlyoutZOrderWinEventHook();
      return;
    }
    case ChildHwndMoveAction::kMoveOnly: {
      if (SetWindowPos(child, nullptr, next.x, next.y, next.w, next.h,
                       SWP_NOACTIVATE | SWP_NOZORDER)) {
        if (IsChildPlacementSeqCurrent(key, seq_before)) {
          CommitChildPlacementIfUnchanged(key, parent_key, child, parent,
                                          seq_before, next);
        } else {
          ReconcileChildHwndIfSuperseded(key, parent_key, child, parent,
                                         seq_before);
        }
      }
      SyncFlyoutZOrderWinEventHook();
      return;
    }
    case ChildHwndMoveAction::kShowAndRaise: {
      if (SetWindowPos(child, HWND_TOP, next.x, next.y, next.w, next.h,
                       SWP_NOACTIVATE | SWP_SHOWWINDOW)) {
        if (IsChildPlacementSeqCurrent(key, seq_before)) {
          CommitChildPlacementIfUnchanged(key, parent_key, child, parent,
                                          seq_before, next);
        } else {
          ReconcileChildHwndIfSuperseded(key, parent_key, child, parent,
                                         seq_before);
        }
      }
      SyncFlyoutZOrderWinEventHook();
      return;
    }
  }
}

}  // namespace

void NotifyMemberWindowRaisedPlatform(void* host_hwnd_ptr) {
  HWND host_hwnd = static_cast<HWND>(host_hwnd_ptr);
  if (!host_hwnd) {
    return;
  }
  const uintptr_t host_key = reinterpret_cast<uintptr_t>(host_hwnd);
  const uint64_t next_epoch = ++HostMemberZEpochs()[host_key];
  std::vector<uintptr_t> candidates;
  for (const auto& [child_key, entry] : ChildHwndPlacements()) {
    if (entry.parent_key == host_key && entry.placement.visible &&
        entry.placement.flyout) {
      candidates.push_back(child_key);
    }
  }
  for (uintptr_t child_key : candidates) {
    auto& placements = ChildHwndPlacements();
    auto it = placements.find(child_key);
    if (it == placements.end() || it->second.parent_key != host_key ||
        !it->second.placement.visible || !it->second.placement.flyout) {
      continue;
    }
    HWND child = reinterpret_cast<HWND>(child_key);
    if (!IsWindow(child) || GetParent(child) != host_hwnd) {
      continue;
    }
    // Observe (do NOT advance) the child's placement sequence so we never
    // invalidate an outer in-flight PositionChildHwnd (e.g. flyout -> docked),
    // while still detecting any re-entrant PositionChildHwnd/Detach inside
    // SetWindowPos below.
    const auto seq_it = ChildPlacementSeqs().find(child_key);
    const bool had_seq = (seq_it != ChildPlacementSeqs().end());
    const uint64_t observed_seq = had_seq ? seq_it->second : 0;
    if (GetTopWindow(host_hwnd) == child ||
        SetWindowPos(child, HWND_TOP, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE)) {
      const auto seq_after = ChildPlacementSeqs().find(child_key);
      const bool seq_unchanged =
          had_seq ? (seq_after != ChildPlacementSeqs().end() &&
                     seq_after->second == observed_seq)
                  : (seq_after == ChildPlacementSeqs().end());
      if (seq_unchanged && IsWindow(child) && GetParent(child) == host_hwnd) {
        auto it2 = placements.find(child_key);
        if (it2 != placements.end() && it2->second.parent_key == host_key) {
          it2->second.placement.member_z_epoch = next_epoch;
        }
      }
    }
  }
}

void EnsureFlyoutInvarOnTopPlatform(views::NativeViewHost* host,
                                    void* native_view) {
  if (!host || !native_view) {
    return;
  }
  views::Widget* widget = host->GetWidget();
  HWND host_parent = widget ? views::HWNDForWidget(widget) : nullptr;
  HWND child = static_cast<HWND>(native_view);
  if (!host_parent || !IsWindow(host_parent) || !IsWindow(child)) {
    return;
  }
  const uintptr_t host_parent_key = reinterpret_cast<uintptr_t>(host_parent);
  auto& placements = ChildHwndPlacements();
  auto it = placements.find(reinterpret_cast<uintptr_t>(child));
  if (it == placements.end() || it->second.parent_key != host_parent_key ||
      !it->second.placement.visible || !it->second.placement.flyout) {
    return;
  }
  if (GetParent(child) != host_parent || GetTopWindow(host_parent) == child) {
    return;
  }
  SetWindowPos(child, HWND_TOP, 0, 0, 0, 0,
               SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

bool AttachInvarNativeViewPlatform(views::NativeViewHost* host,
                                   void* native_view,
                                   bool forward_browser_shortcuts) {
  if (!host || !native_view) {
    return false;
  }
  views::Widget* widget = host->GetWidget();
  HWND parent = widget ? views::HWNDForWidget(widget) : nullptr;
  HWND child = static_cast<HWND>(native_view);
  if (!parent || !IsWindow(parent) || !IsWindow(child)) {
    return false;
  }
  SetLastError(0);
  HWND prev = SetParent(child, parent);
  if (!prev && GetLastError() != 0) {
    return false;
  }
  if (GetParent(child) != parent) {
    return false;
  }
  RemoveWindowSubclass(child, ZanInvarShortcutSubclassProc,
                       kZanInvarShortcutSubclassId);
  ForwardedChildKeys().erase(reinterpret_cast<uintptr_t>(child));
  if (forward_browser_shortcuts) {
    SetWindowSubclass(child, ZanInvarShortcutSubclassProc,
                      kZanInvarShortcutSubclassId, 0);
  }
  ChildPlacementSeqs().erase(reinterpret_cast<uintptr_t>(child));
  ChildHwndPlacements().erase(reinterpret_cast<uintptr_t>(child));
  PositionChildHwnd(host, child, /*flyout_top_radius_dip=*/0,
                    /*flyout_bottom_radius_dip=*/0, /*flyout_active=*/false,
                    /*force_raise=*/true);
  return true;
}

void SyncInvarNativeViewBoundsPlatform(views::NativeViewHost* host,
                                       void* native_view,
                                       int flyout_top_radius_dip,
                                       int flyout_bottom_radius_dip,
                                       bool flyout_active) {
  if (!host || !native_view) {
    return;
  }
  PositionChildHwnd(host, static_cast<HWND>(native_view),
                    flyout_top_radius_dip, flyout_bottom_radius_dip,
                    flyout_active);
}

void DetachInvarNativeViewPlatform(views::NativeViewHost* /*host*/,
                                   void* native_view) {
  if (!native_view) {
    return;
  }
  HWND child = static_cast<HWND>(native_view);
  ChildPlacementSeqs().erase(reinterpret_cast<uintptr_t>(child));
  ChildFlyoutRegions().erase(reinterpret_cast<uintptr_t>(child));
  auto& placements = ChildHwndPlacements();
  uintptr_t detached_parent = 0;
  if (auto it = placements.find(reinterpret_cast<uintptr_t>(child));
      it != placements.end()) {
    detached_parent = it->second.parent_key;
    placements.erase(it);
  }
  SyncFlyoutZOrderWinEventHook();
  if (detached_parent != 0) {
    bool parent_still_used = false;
    for (const auto& [k, entry] : placements) {
      if (entry.parent_key == detached_parent) {
        parent_still_used = true;
        break;
      }
    }
    if (!parent_still_used) {
      HostMemberZEpochs().erase(detached_parent);
    }
  }
  ForwardedChildKeys().erase(reinterpret_cast<uintptr_t>(child));
  if (IsWindow(child)) {
    RemoveWindowSubclass(child, ZanInvarShortcutSubclassProc,
                         kZanInvarShortcutSubclassId);
    SetWindowRgn(child, nullptr, FALSE);
  }
  ShowWindow(child, SW_HIDE);
  // Park back on HWND_MESSAGE so parent Chromium Widget teardown never
  // cascades DestroyWindow onto the Invar child HWND before mb_embed_detach.
  SetParent(child, HWND_MESSAGE);
}

void FocusInvarNativeViewPlatform(views::NativeViewHost* /*host*/,
                                  void* native_view) {
  if (!native_view) {
    return;
  }
  HWND child = static_cast<HWND>(native_view);
  if (IsWindow(child) && GetFocus() != child) {
    SetFocus(child);
  }
}

}  // namespace zan
