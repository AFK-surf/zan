#include "chrome/browser/ui/zan/zan_peek_entry_points.h"

#include <optional>
#include <utility>

#include "base/functional/bind.h"
#include "base/location.h"
#include "base/memory/weak_ptr.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/zan/zan_peek_policy.h"
#include "chrome/browser/ui/zan/zan_peek_widget.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "components/download/public/common/download_source.h"
#include "components/download/public/common/download_url_parameters.h"
#include "components/tabs/public/tab_interface.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "content/public/browser/web_contents_user_data.h"
#include "content/public/common/referrer.h"
#include "net/url_request/referrer_policy.h"
#include "services/network/public/mojom/referrer_policy.mojom-shared.h"
#include "services/network/public/mojom/url_request.mojom-shared.h"
#include "third_party/blink/public/common/input/web_input_event.h"
#include "third_party/blink/public/common/input/web_keyboard_event.h"
#include "third_party/blink/public/common/input/web_mouse_event.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/gfx/geometry/point.h"
#include "ui/gfx/geometry/point_conversions.h"
#include "url/gurl.h"
#include "url/origin.h"

namespace zan {

namespace {

// Maps the URLRequest referrer policy carried by `DownloadUrlParameters` back
// to the policy the renderer used, so Peek re-sends exactly the referrer Blink
// computed for the link (it already honors rel=noreferrer / referrerpolicy).
network::mojom::ReferrerPolicy ToMojoReferrerPolicy(net::ReferrerPolicy policy) {
  using Mojo = network::mojom::ReferrerPolicy;
  switch (policy) {
    case net::ReferrerPolicy::CLEAR_ON_TRANSITION_FROM_SECURE_TO_INSECURE:
      return Mojo::kNoReferrerWhenDowngrade;
    case net::ReferrerPolicy::REDUCE_GRANULARITY_ON_TRANSITION_CROSS_ORIGIN:
      return Mojo::kStrictOriginWhenCrossOrigin;
    case net::ReferrerPolicy::ORIGIN_ONLY_ON_TRANSITION_CROSS_ORIGIN:
      return Mojo::kOriginWhenCrossOrigin;
    case net::ReferrerPolicy::NEVER_CLEAR:
      return Mojo::kAlways;
    case net::ReferrerPolicy::ORIGIN:
      return Mojo::kOrigin;
    case net::ReferrerPolicy::CLEAR_ON_TRANSITION_CROSS_ORIGIN:
      return Mojo::kSameOrigin;
    case net::ReferrerPolicy::ORIGIN_CLEAR_ON_TRANSITION_FROM_SECURE_TO_INSECURE:
      return Mojo::kStrictOrigin;
    case net::ReferrerPolicy::NO_REFERRER:
      return Mojo::kNever;
  }
  return Mojo::kNever;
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

struct PendingPeek {
  GURL url;
  content::Referrer referrer;
  std::optional<url::Origin> initiator_origin;
  // kPeek: open Peek (if still current) and deny; kSwallow: deny only.
  PeekClaimKind kind = PeekClaimKind::kNone;
  // PeekIntentTracker generation a kPeek claim is bound to.
  uint64_t token = 0;
  // Where the arming Alt+press was, in screen DIP (none for Alt+Return).
  std::optional<gfx::Point> anchor_in_screen;
};

// Per-source (tab or Peek page) record of the last trusted Alt-only
// activation and of the download request it was matched with.
class PeekLinkArm : public content::WebContentsObserver,
                    public content::WebContentsUserData<PeekLinkArm> {
 public:
  PeekLinkArm(const PeekLinkArm&) = delete;
  PeekLinkArm& operator=(const PeekLinkArm&) = delete;
  ~PeekLinkArm() override = default;

  // Consumes the arm for one download request; see PeekIntentTracker::Claim.
  PeekClaim Claim(base::TimeTicks input_start, bool source_active) {
    return tracker_.Claim(ToUs(input_start), ToUs(base::TimeTicks::Now()),
                          source_active);
  }

  bool IsCurrent(uint64_t token, bool source_active) const {
    return tracker_.IsCurrent(token, source_active);
  }

  // Tab switched away, Peek closed or handed off, or a new primary page: a
  // live arm becomes a swallow-only intent and a posted open dies.
  void Invalidate() {
    tracker_.Invalidate();
    claim_.reset();
  }

  void SetClaim(PendingPeek claim) { claim_ = std::move(claim); }

  std::optional<PendingPeek> TakeClaim(const GURL& url) {
    std::optional<PendingPeek> claim = std::move(claim_);
    claim_.reset();
    if (!claim || claim->url != url) {
      return std::nullopt;
    }
    return claim;
  }

  base::WeakPtr<PeekLinkArm> GetWeakPtr() { return weak_factory_.GetWeakPtr(); }

  // content::WebContentsObserver:
  // Fires for mouse-down and raw-key-down events routed to any widget of the
  // primary frame tree (OOPIFs included). Script-dispatched DOM events never
  // get here.
  void DidGetUserInteraction(const blink::WebInputEvent& event) override {
    // Other key presses are not recorded: holding Alt auto-repeats raw key
    // downs while Blink delays the navigation.
    const bool alt_arming = IsPeekArmingInput(ToPeekInputEvent(event));
    if (alt_arming ||
        event.GetType() == blink::WebInputEvent::Type::kMouseDown) {
      tracker_.OnInput(ToUs(event.TimeStamp()), alt_arming);
      // The press itself, not the pointer when Peek opens (Blink follows an
      // Alt+click link 500 ms later): Peek grows out of where it was.
      arm_point_.reset();
      if (alt_arming &&
          event.GetType() == blink::WebInputEvent::Type::kMouseDown) {
        arm_point_ = gfx::ToRoundedPoint(
            static_cast<const blink::WebMouseEvent&>(event).PositionInScreen());
      }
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
  std::optional<PendingPeek> claim_;
  base::WeakPtrFactory<PeekLinkArm> weak_factory_{this};

  WEB_CONTENTS_USER_DATA_KEY_DECL();
};

WEB_CONTENTS_USER_DATA_KEY_IMPL(PeekLinkArm);

// Runs after the download manager unwound; a stale intent opens nothing.
void OpenPendingPeek(base::WeakPtr<PeekLinkArm> arm,
                     base::WeakPtr<ZanPeekWidget> peek,
                     PendingPeek pending) {
  if (!arm || !peek || !IsShellEnabled() ||
      !arm->IsCurrent(pending.token,
                      IsSourceActive(arm->web_contents(), peek.get()))) {
    return;
  }
  peek->Open(pending.url, pending.referrer, pending.initiator_origin,
             pending.anchor_in_screen);
}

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
  return peek->Open(url, referrer, initiator_origin, anchor);
}

void ClaimDownloadForPeek(const download::DownloadUrlParameters& params) {
  if (!IsShellEnabled()) {
    return;
  }
  const PeekDownloadRequest request{
      .scheme = params.url().scheme(),
      .method = params.method(),
      .content_initiated = params.content_initiated(),
      .from_renderer =
          params.download_source() == download::DownloadSource::FROM_RENDERER,
      .follows_cross_origin_redirects =
          params.cross_origin_redirects() ==
          network::mojom::RedirectMode::kFollow,
      .has_suggested_name = !params.suggested_name().empty(),
      .is_hyperlink_navigation = params.is_hyperlink_navigation(),
  };
  if (!IsPeekCandidateDownload(request)) {
    return;
  }
  content::RenderFrameHost* rfh = content::RenderFrameHost::FromID(
      params.render_process_host_id(), params.render_frame_host_routing_id());
  content::WebContents* contents =
      rfh ? content::WebContents::FromRenderFrameHost(rfh) : nullptr;
  PeekLinkArm* arm = contents ? PeekLinkArm::FromWebContents(contents) : nullptr;
  if (!arm) {
    return;
  }
  // A Peek page that was just closed has no Peek any more; its in-flight
  // Alt+click is still swallowed.
  ZanPeekWidget* peek = PeekForSource(contents);
  const PeekClaim claim =
      arm->Claim(params.input_start(), IsSourceActive(contents, peek));
  if (claim.kind == PeekClaimKind::kNone) {
    return;
  }
  arm->SetClaim(PendingPeek{
      .url = params.url(),
      .referrer = content::Referrer::SanitizeForRequest(
          params.url(),
          content::Referrer(params.referrer(),
                            ToMojoReferrerPolicy(params.referrer_policy()))),
      .initiator_origin = params.initiator(),
      .kind = claim.kind,
      .token = claim.token,
      .anchor_in_screen = arm->arm_point(),
  });
}

bool TakeDownloadForPeek(content::WebContents* web_contents, const GURL& url) {
  PeekLinkArm* arm =
      web_contents ? PeekLinkArm::FromWebContents(web_contents) : nullptr;
  if (!arm) {
    return false;
  }
  std::optional<PendingPeek> pending = arm->TakeClaim(url);
  if (!pending) {
    return false;
  }
  // Denied whatever happens next: the user asked for Peek, never for a file.
  // Swallowed (stale) intents and intents that turn stale open nothing.
  ZanPeekWidget* peek = PeekForSource(web_contents);
  if (pending->kind == PeekClaimKind::kPeek && peek && IsShellEnabled() &&
      arm->IsCurrent(pending->token, IsSourceActive(web_contents, peek))) {
    // Open after unwinding the download manager's call stack; re-checked
    // there.
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&OpenPendingPeek, arm->GetWeakPtr(),
                                  peek->GetWeakPtr(), std::move(*pending)));
  }
  return true;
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
  // Alt+click intent it still had in flight.
  if (selection.active_tab_changed() && selection.old_contents) {
    InvalidatePeekLinkArming(selection.old_contents);
  }
}

}  // namespace zan
