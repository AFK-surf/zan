#include "chrome/browser/ui/zan/zan_bubble_anchor_policy.h"

#include <cmath>
#include <optional>

#include "base/i18n/rtl.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "chrome/browser/ui/zan/zan_invar_split_header.h"
#include "chrome/browser/ui/zan/zan_invar_top_toolbar.h"
#include "chrome/browser/ui/zan/zan_live_pages_overlay.h"
#include "chrome/browser/ui/zan/zan_peek_widget.h"
#include "chrome/browser/ui/zan/zan_prompt_widget.h"
#include "chrome/browser/ui/zan/zan_split_header_policy.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "content/public/browser/web_contents.h"
#include "ui/display/screen.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/views/widget/widget.h"

namespace zan {

// Implemented in zan_little_zan.cc backed by live Little Zan windows.
std::optional<LittleZanBubbleAnchorSnapshot> LittleZanBubbleAnchorForContents(
    const content::WebContents* web_contents);

namespace {

BubbleRect ToBubbleRect(const gfx::Rect& r) {
  return BubbleRect{r.x(), r.y(), r.width(), r.height()};
}

BubbleAnchorResult ResolveAnchor(BrowserWindowInterface* browser,
                                 content::WebContents* web_contents) {
  if (!IsShellEnabled()) {
    return {};
  }

  BubbleAnchorInput input;
  input.is_rtl = base::i18n::IsRTL();

  if (web_contents) {
    if (ZanPeekWidget* peek = ZanPeekWidget::FromContents(web_contents);
        peek && peek->IsOpen()) {
      const gfx::Rect wc_bounds = web_contents->GetContainerBounds();
      if (!wc_bounds.IsEmpty()) {
        input.peek_or_little_zan_address =
            ComputePeekAddressRect(ToBubbleRect(wc_bounds), kSplitHeaderHeight);
        input.page_bounds = ToBubbleRect(wc_bounds);
      }
      return ResolveBubbleAnchor(input);
    }

    if (ZanLivePagesOverlay* lp =
            ZanLivePagesOverlay::FromContents(web_contents);
        lp && lp->IsOpen()) {
      const gfx::Rect wc_bounds = web_contents->GetContainerBounds();
      if (!wc_bounds.IsEmpty()) {
        input.peek_or_little_zan_address =
            ComputePeekAddressRect(ToBubbleRect(wc_bounds), kSplitHeaderHeight);
        input.page_bounds = ToBubbleRect(wc_bounds);
      }
      return ResolveBubbleAnchor(input);
    }

    if (auto lz = LittleZanBubbleAnchorForContents(web_contents)) {
      input.peek_or_little_zan_address =
          ComputeLittleZanAddressRect(lz->geometry);
      input.back_button_rect = ComputeLittleZanBackButtonRect(lz->geometry);
      input.page_bounds = lz->page_bounds;
      return ResolveBubbleAnchor(input);
    }
  }

  if (!browser) {
    return {};
  }

  // Non-tab WebContents inside a browser window (e.g. embedded WebUI) must
  // fall back to Chromium upstream rather than anchoring to tab chrome.
  if (web_contents) {
    TabStripModel* tab_strip = browser->GetTabStripModel();
    if (!tab_strip ||
        tab_strip->GetIndexOfWebContents(web_contents) ==
            TabStripModel::kNoTab) {
      return {};
    }
  }

  // Multi-Profile Route D member browsers share the host window's sidebar and
  // top toolbar; resolve shell chrome from `shell_browser`, while keeping
  // split-pane and page bounds on the requesting `browser` / `web_contents`.
  const BrowserWindowInterface* host = GetHostForMemberBrowser(browser);
  BrowserWindowInterface* shell_browser =
      host ? const_cast<BrowserWindowInterface*>(host) : browser;
  if (shell_browser->GetType() != BrowserWindowInterface::TYPE_NORMAL) {
    return {};
  }
  BrowserView* shell_view = BrowserView::GetBrowserViewForBrowser(shell_browser);
  if (!shell_view) {
    return {};
  }
  BrowserView* content_view =
      (shell_browser == browser)
          ? shell_view
          : BrowserView::GetBrowserViewForBrowser(browser);

  input.sidebar_on_right = IsSidebarSideRightActiveForBrowser(shell_browser);

  content::WebContents* target_wc = web_contents;
  if (!target_wc && browser->GetTabStripModel()) {
    target_wc = browser->GetTabStripModel()->GetActiveWebContents();
  }

  if (target_wc) {
    const gfx::Rect pane_bounds = SplitPaneBoundsInScreen(browser, target_wc);
    if (!pane_bounds.IsEmpty()) {
      input.split_pane_header = ComputeSplitHeaderAddressRect(
          ToBubbleRect(pane_bounds), kSplitHeaderHeight, input.is_rtl);
    }
  }

  if (auto tb = TopToolbarBubbleAnchor(shell_browser)) {
    TopToolbarGeometryInput tb_in;
    tb_in.toolbar_bounds = ToBubbleRect(tb->toolbar_bounds_in_screen);
    tb_in.leading_caption_inset = tb->leading_caption_inset;
    tb_in.trailing_caption_inset = tb->trailing_caption_inset;
    tb_in.leading_seam_inset = tb->leading_seam_inset;
    tb_in.sidebar_visible = tb->sidebar_visible;
    tb_in.spans_window = tb->spans_window;
    tb_in.is_mac = tb->is_mac;
    tb_in.nav_gap_dip = tb->nav_gap_dip;
    tb_in.has_sidebar_edge = tb->has_sidebar_edge;
    tb_in.drm_badge_w_dip = tb->drm_badge_w_dip;
    tb_in.drm_may_expand = tb->drm_may_expand;
    tb_in.drm_pill_extra_w_dip = tb->drm_pill_extra_w_dip;
    tb_in.extension_count = tb->extension_count;
    input.top_toolbar_address = ComputeTopToolbarAddressRect(tb_in);
    input.back_button_rect = ComputeTopToolbarBackButtonRect(tb_in);
  }

  if (ZanInvarSidebar* sidebar = ZanInvarSidebar::ForMenuBar(shell_browser)) {
    if (auto capsule = sidebar->AddressAnchorInOverlay()) {
      if (views::Widget* widget = shell_view->GetWidget()) {
        const gfx::Point origin =
            widget->GetClientAreaBoundsInScreen().origin();
        const BubbleRect capsule_in_host{
            static_cast<int>(std::lround(capsule->x)),
            static_cast<int>(std::lround(capsule->y)),
            static_cast<int>(std::lround(capsule->w)),
            static_cast<int>(std::lround(capsule->h)),
        };
        input.sidebar_address_capsule =
            SidebarCapsuleInScreen(capsule_in_host, origin.x(), origin.y());
      }
    }
  }

  gfx::Rect page_bounds =
      target_wc ? target_wc->GetContainerBounds() : gfx::Rect();
  if (page_bounds.IsEmpty()) {
    page_bounds = content_view ? content_view->GetBoundsInScreen()
                               : shell_view->GetBoundsInScreen();
  }
  input.page_bounds = ToBubbleRect(page_bounds);

  return ResolveBubbleAnchor(input);
}

}  // namespace

std::optional<gfx::Rect> ResolveZanPageInfoAnchorRect(
    BrowserWindowInterface* browser) {
  const BubbleAnchorResult result = ResolveAnchor(browser, nullptr);
  if (!result.IsValid()) {
    return std::nullopt;
  }
  return gfx::Rect(result.anchor_rect.x, result.anchor_rect.y,
                   result.anchor_rect.w, result.anchor_rect.h);
}

std::optional<gfx::Rect> ResolveZanPermissionAnchorRect(
    BrowserWindowInterface* browser,
    content::WebContents* web_contents) {
  if (!web_contents) {
    return std::nullopt;
  }
  const BubbleAnchorResult result = ResolveAnchor(browser, web_contents);
  if (!result.IsValid()) {
    return std::nullopt;
  }
  return gfx::Rect(result.anchor_rect.x, result.anchor_rect.y,
                   result.anchor_rect.w, result.anchor_rect.h);
}

bool ShouldUseZanTrailingBubbleArrow(BrowserWindowInterface* browser,
                                     content::WebContents* web_contents) {
  const BubbleAnchorResult result = ResolveAnchor(browser, web_contents);
  return result.IsValid() &&
         result.alignment == BubbleAnchorAlignment::kTrailing;
}

ZanPromptAnchorSnapshot ResolveZanPromptAnchor(
    BrowserWindowInterface* browser,
    content::WebContents* web_contents) {
  ZanPromptAnchorSnapshot out;
  const BubbleAnchorResult result = ResolveAnchor(browser, web_contents);
  if (!result.IsValid()) return out;
  auto to_pr = [](const BubbleRect& r) { return PermissionRect{r.x, r.y, r.w, r.h}; };
  auto gfx_pr = [](const gfx::Rect& r) { return PermissionRect{r.x(), r.y(), r.width(), r.height()}; };

  out.valid = true;
  out.anchor_rect = to_pr(result.anchor_rect);
  out.align_trailing = (result.alignment == BubbleAnchorAlignment::kTrailing);

  views::Widget* parent = nullptr;
  gfx::Rect page = web_contents ? web_contents->GetContainerBounds() : gfx::Rect();
  bool sidebar_right = false;
  if (web_contents) {
    if (auto* peek = ZanPeekWidget::FromContents(web_contents); peek && peek->IsOpen()) {
      parent = views::Widget::GetTopLevelWidgetForNativeView(web_contents->GetNativeView());
    } else if (auto* lp = ZanLivePagesOverlay::FromContents(web_contents);
               lp && lp->IsOpen()) {
      parent = views::Widget::GetTopLevelWidgetForNativeView(
          web_contents->GetNativeView());
    } else if (auto lz = LittleZanBubbleAnchorForContents(web_contents)) {
      out.back_button_rect = to_pr(ComputeLittleZanBackButtonRect(lz->geometry));
      if (page.IsEmpty()) page = {lz->page_bounds.x, lz->page_bounds.y, lz->page_bounds.w, lz->page_bounds.h};
      parent = views::Widget::GetTopLevelWidgetForNativeView(web_contents->GetNativeView());
    }
  }
  if (!parent && browser) {
    const auto* host = GetHostForMemberBrowser(browser);
    auto* shell = host ? const_cast<BrowserWindowInterface*>(host) : browser;
    sidebar_right = IsSidebarSideRightActiveForBrowser(shell);
    if (auto* bv = BrowserView::GetBrowserViewForBrowser(shell)) {
      parent = bv->GetWidget();
      if (page.IsEmpty()) page = bv->GetBoundsInScreen();
    }
    if (auto tb = TopToolbarBubbleAnchor(shell)) {
      TopToolbarGeometryInput in{ToBubbleRect(tb->toolbar_bounds_in_screen),
                                 tb->leading_caption_inset, tb->trailing_caption_inset,
                                 tb->leading_seam_inset, tb->sidebar_visible,
                                 tb->spans_window, tb->is_mac, tb->nav_gap_dip,
                                 tb->has_sidebar_edge, tb->drm_badge_w_dip};
      out.back_button_rect = to_pr(ComputeTopToolbarBackButtonRect(in));
    }
  }
  out.anchor_kind =
      result.source == BubbleAnchorSource::kPeekOrLittleZan ? PermissionAnchorKind::kPeekOrLittleZan :
      result.source == BubbleAnchorSource::kSplitHeader ? PermissionAnchorKind::kSplitHeader :
      result.source == BubbleAnchorSource::kTopToolbar ? PermissionAnchorKind::kTopToolbar :
      result.source == BubbleAnchorSource::kSidebarCapsule
          ? (sidebar_right ? PermissionAnchorKind::kSidebarRight : PermissionAnchorKind::kSidebarLeft)
          : PermissionAnchorKind::kPageCorner;
  out.parent_widget = parent;
  out.page_bounds = gfx_pr(page);
  if (auto* s = display::Screen::Get(); s && !page.IsEmpty()) {
    out.viewport_bounds = gfx_pr(s->GetDisplayMatching(page).work_area());
  } else {
    out.viewport_bounds = parent ? gfx_pr(parent->GetWorkAreaBoundsInScreen()) : out.page_bounds;
  }
  return out;
}

}  // namespace zan
