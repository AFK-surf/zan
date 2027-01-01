#ifndef CHROME_BROWSER_UI_ZAN_ZAN_HOOKS_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_HOOKS_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/stack_allocated.h"
#include "chrome/browser/ui/zan/zan_compact_header_policy.h"
#include "chrome/browser/ui/zan/zan_empty_tab_policy.h"
#include "chrome/browser/ui/zan/zan_frame_drag_policy.h"
#include "chrome/browser/ui/zan/zan_frame_theme_policy.h"
#include "chrome/browser/ui/zan/zan_sidebar_mode_policy.h"
#include "chrome/browser/ui/zan/zan_space_shortcut_policy.h"
#include "chrome/browser/ui/zan/zan_tab_undo_policy.h"

class BrowserWindowInterface;
class Profile;
class TabStripModel;

namespace content {
class WebContents;
}  // namespace content

namespace zan {

using ShortcutHandler = base::RepeatingCallback<bool(const std::string& action)>;
using ToastHandler = base::RepeatingCallback<bool(const std::string& message)>;

class ScopedBypassShortcutIntercept {
 public:
  ScopedBypassShortcutIntercept();
  ScopedBypassShortcutIntercept(const ScopedBypassShortcutIntercept&) = delete;
  ScopedBypassShortcutIntercept& operator=(const ScopedBypassShortcutIntercept&) = delete;
  ~ScopedBypassShortcutIntercept();
};

void SetTopToolbarHiddenForBrowser(const BrowserWindowInterface* browser,
                                   bool hidden);
bool IsTopToolbarHiddenForBrowser(const BrowserWindowInterface* browser);
// Per-window preferred top toolbar visibility for non-regular (Incognito/Guest)
// windows so temporary forced-visible states (e.g. right-side sidebar) can
// restore the window's original choice without a persisted Profile pref.
void SetTopToolbarPreferredVisibleForBrowser(
    const BrowserWindowInterface* browser,
    bool visible);
std::optional<bool> TopToolbarPreferredVisibleForBrowser(
    const BrowserWindowInterface* browser);
// Only a successfully attached native surface replaces the Views controls.
void SetNativeTopToolbar(const BrowserWindowInterface* browser, bool active);
bool IsNativeTopToolbarActiveForBrowser(const BrowserWindowInterface* browser);
bool IsViewsToolbarHiddenForBrowser(const BrowserWindowInterface* browser);
void SetCollapsedIconRailPreferredForBrowser(
    const BrowserWindowInterface* browser,
    bool enabled);
bool IsCollapsedIconRailPreferredForBrowser(
    const BrowserWindowInterface* browser);
void SetSidebarSideRightPreferredForBrowser(
    const BrowserWindowInterface* browser,
    bool right);
bool IsSidebarSideRightPreferredForBrowser(
    const BrowserWindowInterface* browser);
void SetSidebarSideRightActiveForBrowser(
    const BrowserWindowInterface* browser,
    bool active);
bool IsSidebarSideRightActiveForBrowser(
    const BrowserWindowInterface* browser);
void ClearTopToolbarStateForBrowser(const BrowserWindowInterface* browser);

// Frame gap (DIP) transferred from MultiContentsView's leading inset to
// VerticalTabStripRegionView while the docked left Arc sidebar owns the seam.
void SetDockedSidebarClaimedGapForBrowser(const BrowserWindowInterface* browser,
                                          int gap_dip);
int DockedSidebarClaimedGapForBrowser(const BrowserWindowInterface* browser);

// Live slide direction ("out"/"in" or empty) and visible right edge (window
// DIP, -1 when inactive) of the docked left sidebar, shared with the top
// toolbar so its nav controls glide seamlessly without jumping at 25% or rest.
struct SidebarSlideState {
  std::string slide;
  int edge_x_dip = -1;
};
void SetSidebarSlideStateForBrowser(const BrowserWindowInterface* browser,
                                    std::string_view slide,
                                    int edge_x_dip);
SidebarSlideState GetSidebarSlideStateForBrowser(
    const BrowserWindowInterface* browser);
// Live query into MultiContentsView::drop_target_view_->GetVisible() (no cached
// visibility flag). Cleared when MultiContentsView or the browser tears down.
void SetDropTargetVisibleQueryForBrowser(
    const BrowserWindowInterface* browser,
    base::RepeatingCallback<bool()> query);
bool IsMultiContentsDropTargetVisibleForBrowser(
    const BrowserWindowInterface* browser);

// Whether the sidebar of `browser` lists its downloads, those held or blocked
// too, so that Chromium's own bubble never opens by itself
// (0015-download-bubble.patch).
bool AnnouncesDownloads(BrowserWindowInterface* browser);

uint64_t RegisterShortcutHandler(const BrowserWindowInterface* browser,
                                 ShortcutHandler handler);
void UnregisterShortcutHandler(const BrowserWindowInterface* browser,
                               uint64_t token);
bool TryHandleBrowserShortcut(const BrowserWindowInterface* browser,
                              int command_id);
// Marks a process-wide native `IDC_RESTORE_TAB` command as active for the
// current UI event-loop turn (cleared via a posted task) so cross-window and
// synchronous tab insertions route through explicit restore instead of passive
// session import. Async first-load `TabRestoreService` restores and direct
// `RestoreEntryById` entries do not pass through `TryHandleBrowserShortcut`;
// within the same run they fall back to local revive state (and after a
// restart they take the passive import path, matching sync behavior).
void NoteNativeRestoreTabCommand();
bool IsNativeRestoreTabCommandActive();
// Dispatches Zan's new-tab / Command Bar action for Windows Jump List "New tab"
// without `block_fallback` swallowing a missing or declining shell handler.
bool TryHandleJumpListNewTabShortcut(const BrowserWindowInterface* browser);
// The keys of the Nth Space (0-based) pressed in `browser`: its shell (its
// host's, for a member) shows that Space. False where no Space answered.
bool TryHandleSpaceShortcut(const BrowserWindowInterface* browser, int index);
// Undoes the latest recorded tab operation (e.g. drag-to-split) for `browser`'s
// active profile in its owning window. False when nothing valid is on the stack.
bool TryHandleTabUndoShortcut(const BrowserWindowInterface* browser);
// Redoes the operation last undone in `browser`'s window (a Space deletion is
// asked again first). False when there is nothing to redo.
bool TryHandleTabRedoShortcut(const BrowserWindowInterface* browser);

uint64_t RegisterToastHandler(const BrowserWindowInterface* browser,
                              ToastHandler handler);
void UnregisterToastHandler(const BrowserWindowInterface* browser,
                            uint64_t token);
bool MaybeShowZanToastForBrowser(const BrowserWindowInterface* browser,
                                 const std::string& message);

// Route D single-window multi-Profile membership tracking.
// Member browsers are reparented as frameless content-area child widgets of a
// host browser; they render no sidebar, no top toolbar, and no OS window chrome.
class ScopedPendingMemberProfile {
  STACK_ALLOCATED();

 public:
  explicit ScopedPendingMemberProfile(const Profile* profile);
  ScopedPendingMemberProfile(const ScopedPendingMemberProfile&) = delete;
  ScopedPendingMemberProfile& operator=(const ScopedPendingMemberProfile&) =
      delete;
  ~ScopedPendingMemberProfile();

 private:
  const Profile* prev_profile_;
};

void RegisterMemberBrowser(const BrowserWindowInterface* browser,
                           const BrowserWindowInterface* host = nullptr);
void UnregisterMemberBrowser(const BrowserWindowInterface* browser);
bool IsMemberBrowser(const BrowserWindowInterface* browser);
// A Route D member hidden behind another profile, not closing. Session restore
// fills it like a visible window but never shows or activates it.
bool IsHiddenLiveMemberBrowser(BrowserWindowInterface* browser);
// A Route D member that is not closing, visible or not.
bool IsLiveMemberBrowser(BrowserWindowInterface* browser);
// A Route D member that may still be shown: not one whose deletion is already
// scheduled (a pending beforeunload prompt keeps it showable).
bool CanShowMemberBrowser(BrowserWindowInterface* browser);
const BrowserWindowInterface* GetHostForMemberBrowser(
    const BrowserWindowInterface* browser);

// Tracks whether a Route D host Browser currently has its content area hidden
// because a member Profile window is active over it. Driven solely by
// `ZanWindowGroup::SetHostContentVisible` and cleared on host teardown.
void SetHostContentHiddenByRouteD(const BrowserWindowInterface* host,
                                  bool hidden);
bool IsHostContentHiddenByRouteD(const BrowserWindowInterface* host);

// Registers a one-shot callback owned by a member Browser's
// VerticalTabStripRegionView that mounts a full ZanShellView sidebar if that
// member must be promoted to a standalone top-level window (e.g. when host
// deletion cannot create a new Browser due to policy).
void RegisterMemberShellPromoter(const BrowserWindowInterface* browser,
                                 base::OnceClosure promoter);
void UnregisterMemberShellPromoter(const BrowserWindowInterface* browser);
bool PromoteMemberShellForBrowser(const BrowserWindowInterface* browser);

// Active Space frame/titlebar background color (0xAARRGGBB, matching SkColor)
// and full-window Space theme (Paper gradient + grain or 1-3 stop gradient +
// grain) synchronized from the native GPU sidebar surface to Chromium's frame
// chrome, MultiContentsBackgroundView, resize strip, and Windows compact topbar.
std::optional<uint32_t> GetFrameColorForBrowser(
    const BrowserWindowInterface* browser);
void SetFrameThemeForBrowser(const BrowserWindowInterface* browser,
                             std::optional<FrameThemeSpec> theme);
std::optional<FrameThemeSpec> GetFrameThemeForBrowser(
    const BrowserWindowInterface* browser);
void NotifyFrameThemeBoundsChanged(const BrowserWindowInterface* browser);
void NotifyFrameThemeChangedForBrowser(const BrowserWindowInterface* browser);
uint64_t RegisterFrameColorChangedCallback(const BrowserWindowInterface* browser,
                                           base::RepeatingClosure callback);
void UnregisterFrameColorChangedCallback(const BrowserWindowInterface* browser,
                                         uint64_t token);

// Tracks native Win32 child HWNDs occupying the top-trailing content region
// (Legacy HWND Empty NTP, Legacy HWND Split Header) so Windows compact mode
// reserves a static 32 DIP controls strip instead of floating a Views layer
// behind a child HWND.
void SetWinChildHwndTopObstruction(const BrowserWindowInterface* browser,
                                   const void* source_key,
                                   bool active);
bool HasWinChildHwndTopObstruction(const BrowserWindowInterface* browser);
void SetWinStaticControlsStripActiveForBrowser(const BrowserWindowInterface* browser, bool active);
bool IsWinStaticControlsStripActiveForBrowser(const BrowserWindowInterface* browser);
using CompactCurtainCallback = base::RepeatingCallback<void(bool, int, double)>;
uint64_t RegisterCompactCurtainHandler(const BrowserWindowInterface* browser, CompactCurtainCallback callback);
void UnregisterCompactCurtainHandler(const BrowserWindowInterface* browser, uint64_t token);
void UpdateCompactCurtainForBrowser(const BrowserWindowInterface* browser, bool compact_active, int edge_y_in_frame, double progress);
// Held, the curtain is off the window's panes (a pane is dragged by its own layer); let go, it is as last asked for.
void HoldCompactCurtainForBrowser(const BrowserWindowInterface* browser, bool hold);
void SetCompactInterceptRectForBrowser(const BrowserWindowInterface* browser, const CompactHeaderRect& rect_in_frame);
bool IsPointInCompactInterceptRectForBrowser(const BrowserWindowInterface* browser, int x_in_frame, int y_in_frame);

// Native MultiContentsView::drop_target_view_ driver for Zen-parity sidebar
// drag-to-split preview (replaces ZanDragOverlayWidget). kCenter: no split
// preview, an accent frame around the whole page (Arc: let go activates).
enum class SplitDropTargetSide {
  kLeft,
  kRight,
  kCenter,
};
using SplitDropTargetCallback = base::RepeatingCallback<void(
    std::optional<SplitDropTargetSide> side,
    bool suppress_animation)>;
uint64_t RegisterSplitDropTargetHandler(const BrowserWindowInterface* browser,
                                        SplitDropTargetCallback callback);
void UnregisterSplitDropTargetHandler(const BrowserWindowInterface* browser,
                                      uint64_t token);
void UpdateMultiContentsDropTarget(const BrowserWindowInterface* browser,
                                   std::optional<SplitDropTargetSide> side,
                                   bool suppress_animation = false);

// Single source of truth for the on-demand invisible empty-window placeholder
// tab (`ZanEmptyTabMarker` attached via `SupportsUserData` before insertion).
void MarkAsEmptyPlaceholderTab(content::WebContents* contents);
bool IsEmptyPlaceholderTab(const content::WebContents* contents);

// Returns true when `TabStripModel::CloseTabs` / `ExecuteCloseTabs` should
// pre-insert an invisible placeholder tab before closing the last real tab(s),
// using production `TabStripModel::closing_all_` and
// `UnloadController::is_attempting_to_close_browser()`.
bool ShouldKeepEmptyWindowOnLastTabClose(const BrowserWindowInterface* browser,
                                         bool closing_all_tabs_for_window_close,
                                         bool closing_whole_strip,
                                         bool has_non_placeholder_target);
bool ShouldSuppressSyntheticStartupNtp();
bool ShouldSkipSyntheticStartupSentinel(const BrowserWindowInterface* browser,
                                        bool is_active_tab_overwrite,
                                        bool tab_url_empty);
bool ShouldUseEmptyPlaceholderForEmptyBrowser(
    const BrowserWindowInterface* browser);

// Full frame-border window drag (HTCAPTION) hit-test hook registered by
// MultiContentsView and queried by BrowserView::NonClientHitTest.
using MultiContentsCaptionHitTestCallback =
    base::RepeatingCallback<bool(int point_x,
                                 int point_y,
                                 bool widget_owned_by_anchor_hit)>;
void SetMultiContentsCaptionHitTestCallback(
    const void* multi_contents_view_key,
    MultiContentsCaptionHitTestCallback callback);
void ClearMultiContentsCaptionHitTestCallback(
    const void* multi_contents_view_key);
bool IsMultiContentsPointInZanWindowCaption(const void* multi_contents_view_key,
                                            int point_x,
                                            int point_y,
                                            bool widget_owned_by_anchor_hit);

// Tracks whether ZanEmptyNtpController currently has a native Invar `ntp`
// surface mounted in a MultiContentsView so frame-drag hit-testing knows
// whether empty-canvas dragging is handled natively inside `start_card_rect`.
void SetEmptyNtpMountedForView(const void* multi_contents_view_key,
                               bool mounted);
void SetEmptyNtpDragRectsForView(const void* key,
                                 std::vector<FrameDragRect> rects);
bool IsPointInEmptyNtpDraggableRegion(const void* key, int x, int y);
bool IsEmptyNtpMountedForView(const void* multi_contents_view_key);

// Mixed DRM Tab lifecycle and command hooks (implemented in
// zan_drm_tab_helper.cc).
void EnsureDrmTabStripObserver(TabStripModel* model);
void NotifyDrmTabBoundsChanged(TabStripModel* model);
std::optional<bool> DrmTabCanGoBack(content::WebContents* web_contents);
bool DrmTabGoBack(content::WebContents* web_contents);
std::optional<bool> DrmTabCanGoForward(content::WebContents* web_contents);
bool DrmTabGoForward(content::WebContents* web_contents);
bool DrmTabReload(content::WebContents* web_contents, bool bypass_cache);
bool DrmTabStop(content::WebContents* web_contents);
void DrmTabFocusPage(content::WebContents* web_contents);
std::optional<std::string> DrmTabVisibleUrl(
    content::WebContents* web_contents);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_HOOKS_H_
