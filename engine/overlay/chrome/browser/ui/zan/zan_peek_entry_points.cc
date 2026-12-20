#include "chrome/browser/ui/zan/zan_peek_entry_points.h"

#include <optional>

#include "base/time/time.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/navigator/browser_navigator_params.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/zan/zan_peek_policy.h"
#include "chrome/browser/ui/zan/zan_peek_widget.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "components/tabs/public/tab_interface.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "content/public/browser/web_contents_user_data.h"
#include "content/public/common/referrer.h"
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
    out.is_modifier_key = IsModifierKeyCode(key.windows_key_code);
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

int64_t ToUs(base::TimeTicks time) {
  return (time - base::TimeTicks()).InMicroseconds();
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

  void Invalidate() {
    tracker_.Invalidate();
    arm_point_.reset();
  }

  // Browser input only. Screen DIP covers cross-process frames as well;
  // the Peek root subtracts its content-area origin at the start of motion.
  void DidGetUserInteraction(const blink::WebInputEvent& event) override {
    const auto input = ToPeekInputEvent(event);
    if (input.kind == PeekInputKind::kOther ||
        (input.kind == PeekInputKind::kRawKeyDown && input.is_modifier_key)) {
      return;
    }
    tracker_.OnInput(ToUs(base::TimeTicks::Now()), input);
    arm_point_.reset();
    if (input.kind == PeekInputKind::kMouseDown && IsPeekArmingInput(input)) {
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

}  // namespace

bool ShouldOfferPeekForLink(content::WebContents* source,
                            const GURL& link_url) {
  return IsShellEnabled() && ZanPeekWidget::IsAllowedUrl(link_url) &&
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

bool MaybeOpenShiftLinkInPeek(const NavigateParams& params) {
  content::WebContents* source = params.source_contents;
  if (!source || !IsShellEnabled()) {
    return false;
  }
  PeekLinkArm* arm = PeekLinkArm::FromWebContents(source);
  if (!arm) {
    return false;
  }
  const PeekNavigation nav{
      .scheme = params.url.scheme(),
      .new_window = params.disposition ==
                    ui::mojom::WindowOpenDisposition::kNewWindow,
      .user_gesture = params.user_gesture && params.original_user_gesture,
      .renderer_link = params.is_renderer_initiated &&
                       ui::PageTransitionCoreTypeIs(params.transition,
                                                    ui::PAGE_TRANSITION_LINK),
      .context_menu = params.started_from_context_menu,
      .inserting_contents = params.contents_to_insert || params.opener ||
                            params.opened_by_another_window,
      .post = params.post_data != nullptr,
      .service_worker = params.is_service_worker_open_window,
  };
  ZanPeekWidget* peek = PeekForSource(source);
  return arm->Claim(nav, IsSourceActive(source, peek)) &&
         peek->Open(params.url, params.referrer, params.initiator_origin,
                    arm->arm_point());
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
