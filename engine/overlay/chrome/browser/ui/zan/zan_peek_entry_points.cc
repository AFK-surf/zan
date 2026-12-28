#include "chrome/browser/ui/zan/zan_peek_entry_points.h"

#include <memory>
#include <optional>

#include "base/time/time.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/navigator/browser_navigator_params.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/zan/zan_invar_split_header.h"
#include "chrome/browser/ui/zan/zan_peek_policy.h"
#include "chrome/browser/ui/zan/zan_peek_widget.h"
#include "chrome/browser/ui/zan/zan_session_placement.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "components/tabs/public/tab_interface.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/navigation_throttle.h"
#include "content/public/browser/navigation_throttle_registry.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/render_process_host.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "content/public/browser/web_contents_user_data.h"
#include "content/public/browser/zan_created_window_info.h"
#include "content/public/common/referrer.h"
#include "net/base/registry_controlled_domains/registry_controlled_domain.h"
#include "third_party/blink/public/common/input/web_input_event.h"
#include "third_party/blink/public/common/input/web_keyboard_event.h"
#include "third_party/blink/public/common/input/web_mouse_event.h"
#include "ui/base/mojom/window_open_disposition.mojom-shared.h"
#include "ui/base/page_transition_types.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/gfx/geometry/point.h"
#include "ui/gfx/geometry/point_conversions.h"
#include "url/gurl.h"
#include "url/origin.h"

namespace zan {

namespace {

bool IsModifierKeyCode(int key_code) {
  switch (key_code) {
    case ui::VKEY_SHIFT:
    case ui::VKEY_LSHIFT:
    case ui::VKEY_RSHIFT:
    case ui::VKEY_CONTROL:
    case ui::VKEY_LCONTROL:
    case ui::VKEY_RCONTROL:
    case ui::VKEY_MENU:
    case ui::VKEY_LMENU:
    case ui::VKEY_RMENU:
    case ui::VKEY_LWIN:
    case ui::VKEY_RWIN:
      return true;
    default:
      return false;
  }
}

PeekInputEvent ToPeekInputEvent(const blink::WebInputEvent& event) {
  PeekInputEvent out;
  const int modifiers = event.GetModifiers();
  out.shift = modifiers & blink::WebInputEvent::kShiftKey;
  // AltGr (Ctrl+Alt on Windows) is text input, never an Alt-only click.
  out.ctrl = modifiers & (blink::WebInputEvent::kControlKey |
                          blink::WebInputEvent::kAltGrKey);
  out.alt = modifiers & blink::WebInputEvent::kAltKey;
  out.meta = modifiers & blink::WebInputEvent::kMetaKey;
  if (event.GetType() == blink::WebInputEvent::Type::kMouseDown) {
    const auto& mouse = static_cast<const blink::WebMouseEvent&>(event);
    out.kind = PeekInputKind::kMouseDown;
    out.click_count = mouse.click_count;
    switch (mouse.button) {
      case blink::WebPointerProperties::Button::kLeft:
        out.button = PeekMouseButton::kLeft;
        break;
      case blink::WebPointerProperties::Button::kMiddle:
        out.button = PeekMouseButton::kMiddle;
        break;
      case blink::WebPointerProperties::Button::kRight:
        out.button = PeekMouseButton::kRight;
        break;
      case blink::WebPointerProperties::Button::kNoButton:
        out.button = PeekMouseButton::kNone;
        break;
      default:
        out.button = PeekMouseButton::kOther;
        break;
    }
  } else if (event.GetType() == blink::WebInputEvent::Type::kRawKeyDown) {
    const auto& key = static_cast<const blink::WebKeyboardEvent&>(event);
    out.kind = PeekInputKind::kRawKeyDown;
    out.is_return_key = key.windows_key_code == ui::VKEY_RETURN;
    // Windows CJK IMEs emit VKEY_PROCESSKEY while Shift is held/repeating.
    out.is_modifier_key =
        IsModifierKeyCode(key.windows_key_code) ||
        (key.windows_key_code == ui::VKEY_PROCESSKEY && out.shift);
  }
  return out;
}

// The Peek that `source` belongs to: the one showing it, or the one of the
// browser window whose tab strip holds it. Route D member windows and app
// windows own no Peek.
ZanPeekWidget* PeekForSource(content::WebContents* source) {
  if (!source) {
    return nullptr;
  }
  if (ZanPeekWidget* peek = ZanPeekWidget::FromContents(source)) {
    return peek;
  }
  tabs::TabInterface* tab = tabs::TabInterface::MaybeGetFromContents(source);
  BrowserWindowInterface* browser =
      tab ? tab->GetBrowserWindowInterface() : nullptr;
  return browser ? ZanPeekWidget::FromBrowser(browser) : nullptr;
}

// Whether `source` is still where the user acted for `peek`: the active tab
// of the window that owns `peek`, or the page of `peek` while it is open.
bool IsSourceActive(content::WebContents* source, ZanPeekWidget* peek) {
  if (!source || !peek || PeekForSource(source) != peek) {
    return false;
  }
  if (ZanPeekWidget::FromContents(source) == peek) {
    return peek->IsOpen();
  }
  tabs::TabInterface* tab = tabs::TabInterface::MaybeGetFromContents(source);
  return tab && tab->IsActivated();
}

// Whether `source` is a Pinned or Favorite (Essential) tab in the browser
// window that owns `peek`. Never true for Peek's own page or for windows
// without a Peek (e.g. Route D member browsers).
bool IsPinnedOrFavoriteTab(content::WebContents* source, ZanPeekWidget* peek) {
  if (!source || !peek || ZanPeekWidget::FromContents(source) != nullptr) {
    return false;
  }
  tabs::TabInterface* tab = tabs::TabInterface::MaybeGetFromContents(source);
  BrowserWindowInterface* browser =
      tab ? tab->GetBrowserWindowInterface() : nullptr;
  if (!browser || ZanPeekWidget::FromBrowser(browser) != peek) {
    return false;
  }
  TabStripModel* model = browser->GetTabStripModel();
  if (!model) {
    return false;
  }
  const int index = model->GetIndexOfWebContents(source);
  return index != TabStripModel::kNoTab &&
         (model->IsTabPinned(index) || IsTabEssential(source));
}

bool IsCrossSiteHttpUrl(const GURL& source_url, const GURL& target_url) {
  if (!IsPeekEligibleScheme(source_url.scheme()) ||
      !IsPeekEligibleScheme(target_url.scheme()) ||
      !source_url.has_host() || !target_url.has_host()) {
    return false;
  }
  return !net::registry_controlled_domains::SameDomainOrHost(
      source_url, target_url,
      net::registry_controlled_domains::INCLUDE_PRIVATE_REGISTRIES);
}

bool IsDirectLinkTransition(ui::PageTransition transition) {
  return ui::PageTransitionCoreTypeIs(transition, ui::PAGE_TRANSITION_LINK) &&
         (transition & (ui::PAGE_TRANSITION_FORWARD_BACK |
                        ui::PAGE_TRANSITION_FROM_ADDRESS_BAR |
                        ui::PAGE_TRANSITION_HOME_PAGE |
                        ui::PAGE_TRANSITION_FROM_API)) == 0;
}

bool IsInitiatedByPrimaryMainFrame(content::NavigationHandle* handle,
                                   content::WebContents* source) {
  if (!handle || !source) {
    return false;
  }
  content::RenderFrameHost* main_frame = source->GetPrimaryMainFrame();
  if (!main_frame || !main_frame->GetProcess()) {
    return false;
  }
  const std::optional<blink::LocalFrameToken>& token =
      handle->GetInitiatorFrameToken();
  return token.has_value() && *token == main_frame->GetFrameToken() &&
         handle->GetInitiatorProcessId() == main_frame->GetProcess()->GetID();
}

int64_t ToUs(base::TimeTicks time) {
  return (time - base::TimeTicks()).InMicroseconds();
}

std::optional<LastPagePress>& LastPress() {
  static std::optional<LastPagePress> press;
  return press;
}

class PeekLinkArm : public content::WebContentsObserver,
                    public content::WebContentsUserData<PeekLinkArm> {
 public:
  PeekLinkArm(const PeekLinkArm&) = delete;
  PeekLinkArm& operator=(const PeekLinkArm&) = delete;
  ~PeekLinkArm() override = default;

  bool Claim(const PeekNavigation& nav, bool active) {
    return tracker_.Claim(nav, ToUs(base::TimeTicks::Now()), active);
  }

  bool ClaimPinnedAutoPeek(const PinnedAutoPeekNavigation& nav, bool active) {
    return tracker_.ClaimPinnedAutoPeek(nav, ToUs(base::TimeTicks::Now()),
                                        active);
  }

  void Invalidate() {
    tracker_.Invalidate();
    arm_point_.reset();
  }

  // Browser input only. Screen DIP covers cross-process frames as well;
  // the Peek root subtracts its content-area origin at the start of motion.
  void DidGetUserInteraction(const blink::WebInputEvent& event) override {
    const auto input = ToPeekInputEvent(event);
    if (input.kind == PeekInputKind::kMouseDown) {
      LastPress() = LastPagePress{
          reinterpret_cast<uintptr_t>(web_contents()->GetBrowserContext()),
          static_cast<const blink::WebMouseEvent&>(event).PositionInScreen(),
          base::TimeTicks::Now()};
    }
    if (input.kind == PeekInputKind::kOther ||
        (input.kind == PeekInputKind::kRawKeyDown && input.is_modifier_key)) {
      return;
    }
    tracker_.OnInput(ToUs(base::TimeTicks::Now()), input);
    arm_point_.reset();
    if (input.kind == PeekInputKind::kMouseDown &&
        (IsPeekArmingInput(input) || IsPlainLinkClickInput(input))) {
      arm_point_ = gfx::ToRoundedPoint(
          static_cast<const blink::WebMouseEvent&>(event).PositionInScreen());
    }
  }

  const std::optional<gfx::Point>& arm_point() const { return arm_point_; }

  // A new primary document: an intent from the previous one is stale.
  void PrimaryPageChanged(content::Page& page) override { Invalidate(); }

 private:
  friend class content::WebContentsUserData<PeekLinkArm>;

  explicit PeekLinkArm(content::WebContents* contents)
      : content::WebContentsObserver(contents),
        content::WebContentsUserData<PeekLinkArm>(*contents) {}

  PeekIntentTracker tracker_;
  std::optional<gfx::Point> arm_point_;
  WEB_CONTENTS_USER_DATA_KEY_DECL();
};

WEB_CONTENTS_USER_DATA_KEY_IMPL(PeekLinkArm);

// Routes plain cross-site link clicks (kCurrentTab) inside an active
// Pinned/Favorite tab into Peek. Only intercepts `WillStartRequest` (never
// `WillRedirectRequest`, so server-side redirects and OAuth SSO flows are
// untouched).
class PinnedAutoPeekNavigationThrottle : public content::NavigationThrottle {
 public:
  explicit PinnedAutoPeekNavigationThrottle(
      content::NavigationThrottleRegistry& registry)
      : content::NavigationThrottle(registry) {}
  PinnedAutoPeekNavigationThrottle(const PinnedAutoPeekNavigationThrottle&) =
      delete;
  PinnedAutoPeekNavigationThrottle& operator=(
      const PinnedAutoPeekNavigationThrottle&) = delete;
  ~PinnedAutoPeekNavigationThrottle() override = default;

  ThrottleCheckResult WillStartRequest() override {
    content::NavigationHandle* handle = navigation_handle();
    if (!IsShellEnabled() || !handle || !handle->IsInPrimaryMainFrame()) {
      return PROCEED;
    }
    content::WebContents* source = handle->GetWebContents();
    PeekLinkArm* arm = source ? PeekLinkArm::FromWebContents(source) : nullptr;
    ZanPeekWidget* peek = PeekForSource(source);
    if (!arm || !peek) {
      return PROCEED;
    }
    const GURL source_url = source->GetLastCommittedURL();
    const GURL target_url = handle->GetURL();
    const ui::PageTransition transition = handle->GetPageTransition();
    const PinnedAutoPeekNavigation nav{
        .source_scheme = source_url.scheme(),
        .target_scheme = target_url.scheme(),
        .disposition = PinnedAutoPeekDisposition::kCurrentTab,
        .source_is_pinned_tab = IsPinnedOrFavoriteTab(source, peek),
        .source_is_peek_contents = ZanPeekWidget::FromContents(source) != nullptr,
        .cross_site = IsCrossSiteHttpUrl(source_url, target_url),
        .user_gesture = handle->HasUserGesture(),
        .renderer_link =
            handle->IsRendererInitiated() && IsDirectLinkTransition(transition),
        .initiated_by_link_click = handle->WasInitiatedByLinkClick(),
        .from_primary_main_frame = IsInitiatedByPrimaryMainFrame(handle, source),
        .redirect = ui::PageTransitionIsRedirect(transition),
        .context_menu = false,
        .inserting_contents = false,
        .opener_suppressed = true,
        .form_submission = handle->IsFormSubmission(),
        .has_popup_features = false,
        .post = handle->IsPost(),
        .service_worker = false,
        .same_document = handle->IsSameDocument(),
    };
    const std::optional<gfx::Point> arm_point = arm->arm_point();
    if (!arm->ClaimPinnedAutoPeek(nav, IsSourceActive(source, peek))) {
      return PROCEED;
    }
    const content::Referrer referrer(handle->GetReferrer());
    const std::optional<url::Origin> initiator_origin =
        handle->GetInitiatorOrigin();
    return peek->Open(target_url, referrer, initiator_origin, arm_point)
               ? CANCEL_AND_IGNORE
               : PROCEED;
  }

  const char* GetNameForLogging() override {
    return "ZanPinnedAutoPeekNavigationThrottle";
  }
};

}  // namespace

bool ShouldOfferPeekForLink(content::WebContents* source,
                            const GURL& link_url) {
  return IsShellEnabled() && ZanPeekWidget::IsAllowedUrl(link_url) &&
         CanDrawPeekHeader() &&
         PeekForSource(source) != nullptr;
}

bool OpenLinkInPeek(content::WebContents* source,
                    const GURL& url,
                    const content::Referrer& referrer,
                    const std::optional<url::Origin>& initiator_origin,
                    const gfx::Point& anchor_in_source) {
  if (!IsShellEnabled()) {
    return false;
  }
  ZanPeekWidget* peek = PeekForSource(source);
  if (!peek) {
    return false;
  }
  std::optional<gfx::Point> anchor;
  if (content::RenderWidgetHostView* view =
          source ? source->GetRenderWidgetHostView() : nullptr) {
    anchor = view->GetViewBounds().origin() + anchor_in_source.OffsetFromOrigin();
  }
  return peek->Open(url, referrer, initiator_origin, anchor,
                    /*reassert_focus=*/true);
}

bool MaybeOpenLinkInPeek(const NavigateParams& params) {
  content::WebContents* source = params.source_contents;
  if (!source || !IsShellEnabled()) {
    return false;
  }
  PeekLinkArm* arm = PeekLinkArm::FromWebContents(source);
  if (!arm) {
    return false;
  }
  ZanPeekWidget* peek = PeekForSource(source);
  const std::optional<gfx::Point> arm_point = arm->arm_point();
  if (params.disposition == ui::mojom::WindowOpenDisposition::kNewWindow) {
    const bool inserting_contents = params.contents_to_insert != nullptr;
    const CreatedWindowInfo* created_info =
        inserting_contents
            ? GetCreatedWindowInfo(params.contents_to_insert.get())
            : nullptr;
    const bool has_opener =
        params.opener != nullptr || params.opened_by_another_window;
    const bool opener_suppressed =
        inserting_contents
            ? (created_info && created_info->opener_suppressed && !has_opener)
            : !has_opener;
    const bool from_primary_main_frame =
        inserting_contents
            ? (created_info && created_info->from_primary_main_frame)
            : true;
    const bool form_submission =
        inserting_contents && created_info && created_info->is_form_submission;
    const bool has_popup_features =
        inserting_contents && created_info && created_info->has_popup_features;
    const bool post =
        params.post_data != nullptr ||
        (inserting_contents && created_info && created_info->has_post_data);
    const bool renderer_link =
        (inserting_contents ? (created_info != nullptr)
                            : params.is_renderer_initiated) &&
        ui::PageTransitionCoreTypeIs(params.transition,
                                     ui::PAGE_TRANSITION_LINK);
    const PeekNavigation nav{
        .scheme = params.url.scheme(),
        .new_window = true,
        .user_gesture = params.user_gesture && params.original_user_gesture,
        .renderer_link = renderer_link,
        .context_menu = params.started_from_context_menu,
        .inserting_contents = inserting_contents || has_opener,
        .post = post,
        .service_worker = params.is_service_worker_open_window,
        .opener_suppressed = opener_suppressed,
        .form_submission = form_submission,
        .has_popup_features = has_popup_features,
        .from_primary_main_frame = from_primary_main_frame,
    };
    const content::Referrer referrer =
        (inserting_contents && created_info) ? created_info->referrer
                                             : params.referrer;
    const std::optional<url::Origin> initiator_origin =
        (inserting_contents && created_info) ? created_info->initiator_origin
                                             : params.initiator_origin;
    return arm->Claim(nav, IsSourceActive(source, peek)) &&
           peek->Open(params.url, referrer, initiator_origin, arm_point);
  }
  if (params.disposition ==
      ui::mojom::WindowOpenDisposition::kNewForegroundTab) {
    const bool inserting_contents = params.contents_to_insert != nullptr;
    const CreatedWindowInfo* created_info =
        inserting_contents
            ? GetCreatedWindowInfo(params.contents_to_insert.get())
            : nullptr;
    const GURL source_url = source->GetLastCommittedURL();
    const bool has_opener =
        params.opener != nullptr || params.opened_by_another_window;
    const bool opener_suppressed =
        inserting_contents
            ? (created_info && created_info->opener_suppressed && !has_opener)
            : !has_opener;
    const bool from_primary_main_frame =
        inserting_contents
            ? (created_info && created_info->from_primary_main_frame)
            : true;
    const bool form_submission =
        inserting_contents && created_info && created_info->is_form_submission;
    const bool has_popup_features =
        inserting_contents && created_info && created_info->has_popup_features;
    const bool post =
        params.post_data != nullptr ||
        (inserting_contents && created_info && created_info->has_post_data);
    const bool renderer_link =
        (inserting_contents ? (created_info != nullptr)
                            : params.is_renderer_initiated) &&
        IsDirectLinkTransition(params.transition);
    const PinnedAutoPeekNavigation nav{
        .source_scheme = source_url.scheme(),
        .target_scheme = params.url.scheme(),
        .disposition = PinnedAutoPeekDisposition::kNewForegroundTab,
        .source_is_pinned_tab = IsPinnedOrFavoriteTab(source, peek),
        .source_is_peek_contents =
            ZanPeekWidget::FromContents(source) != nullptr,
        .cross_site = IsCrossSiteHttpUrl(source_url, params.url),
        .user_gesture = params.user_gesture && params.original_user_gesture,
        .renderer_link = renderer_link,
        .initiated_by_link_click = false,
        .from_primary_main_frame = from_primary_main_frame,
        .redirect = ui::PageTransitionIsRedirect(params.transition),
        .context_menu = params.started_from_context_menu,
        .inserting_contents = inserting_contents,
        .opener_suppressed = opener_suppressed,
        .form_submission = form_submission,
        .has_popup_features = has_popup_features,
        .post = post,
        .service_worker = params.is_service_worker_open_window,
        .same_document = false,
    };
    const content::Referrer referrer =
        (inserting_contents && created_info) ? created_info->referrer
                                             : params.referrer;
    const std::optional<url::Origin> initiator_origin =
        (inserting_contents && created_info) ? created_info->initiator_origin
                                             : params.initiator_origin;
    return arm->ClaimPinnedAutoPeek(nav, IsSourceActive(source, peek)) &&
           peek->Open(params.url, referrer, initiator_origin, arm_point);
  }
  return false;
}

void MaybeAddPinnedAutoPeekNavigationThrottle(
    content::NavigationThrottleRegistry& registry) {
  if (!IsShellEnabled()) {
    return;
  }
  content::NavigationHandle& handle = registry.GetNavigationHandle();
  if (!handle.IsInPrimaryMainFrame()) {
    return;
  }
  content::WebContents* source = handle.GetWebContents();
  ZanPeekWidget* peek = PeekForSource(source);
  if (!IsPinnedOrFavoriteTab(source, peek)) {
    return;
  }
  registry.AddThrottle(
      std::make_unique<PinnedAutoPeekNavigationThrottle>(registry));
}

std::optional<LastPagePress> GetLastPagePress(
    const content::BrowserContext* of) {
  const auto& last = LastPress();
  if (last && last->profile == reinterpret_cast<uintptr_t>(of)) return last;
  return std::nullopt;
}

void AttachPeekLinkArming(content::WebContents* contents) {
  if (contents) {
    PeekLinkArm::CreateForWebContents(contents);
  }
}

void InvalidatePeekLinkArming(content::WebContents* contents) {
  if (PeekLinkArm* arm =
          contents ? PeekLinkArm::FromWebContents(contents) : nullptr) {
    arm->Invalidate();
  }
}

ZanPeekTabArming::ZanPeekTabArming(TabStripModel* model) {
  for (int i = 0; i < model->count(); ++i) {
    AttachPeekLinkArming(model->GetWebContentsAt(i));
  }
  model->AddObserver(this);
}

ZanPeekTabArming::~ZanPeekTabArming() = default;

void ZanPeekTabArming::OnTabStripModelChanged(
    TabStripModel* tab_strip_model,
    const TabStripModelChange& change,
    const TabStripSelectionChange& selection) {
  if (change.type() == TabStripModelChange::kInserted) {
    for (const auto& inserted : change.GetInsert()->contents) {
      AttachPeekLinkArming(inserted.contents);
    }
  } else if (change.type() == TabStripModelChange::kReplaced) {
    AttachPeekLinkArming(change.GetReplace()->new_contents);
  }
  // Switching away from a tab (split pane focus included) ends any
  // Shift+click intent it still had in flight.
  if (selection.active_tab_changed() && selection.old_contents) {
    InvalidatePeekLinkArming(selection.old_contents);
  }
}

}  // namespace zan
