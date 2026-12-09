#include "chrome/browser/ui/zan/zan_peek_widget.h"

#include <algorithm>
#include <optional>
#include <string>
#include <utility>

#include "base/functional/bind.h"
#include "base/location.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "cc/paint/paint_flags.h"
#include "chrome/browser/file_select_helper.h"
#include "chrome/browser/media/webrtc/media_capture_devices_dispatcher.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_tabstrip.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/navigator/browser_navigator.h"
#include "chrome/browser/ui/navigator/browser_navigator_params.h"
#include "chrome/browser/ui/tabs/split_tab_metrics.h"
#include "chrome/browser/ui/tabs/tab_enums.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/zan/zan_window_group.h"
#include "components/sessions/core/session_id.h"
#include "components/split_tabs/split_tab_id.h"
#include "components/split_tabs/split_tab_visual_data.h"
#include "content/public/browser/file_select_listener.h"
#include "content/public/browser/invalidate_type.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/page_navigator.h"
#include "content/public/browser/web_contents.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/base/accelerators/accelerator.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/base/page_transition_types.h"
#include "ui/base/window_open_disposition.h"
#include "ui/color/color_id.h"
#include "ui/events/event.h"
#include "ui/events/event_constants.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/gfx/canvas.h"
#include "ui/gfx/geometry/insets.h"
#include "ui/gfx/geometry/rounded_corners_f.h"
#include "ui/gfx/geometry/vector2d.h"
#include "ui/gfx/shadow_value.h"
#include "ui/gfx/skia_paint_util.h"
#include "ui/gfx/text_constants.h"
#include "ui/views/background.h"
#include "ui/views/border.h"
#include "ui/views/controls/button/md_text_button.h"
#include "ui/views/controls/label.h"
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/controls/webview/webview.h"
#include "ui/views/view.h"
#include "url/gurl.h"
#include "url/url_constants.h"

namespace zan {

namespace {

constexpr float kCardFraction = 0.84f;
constexpr int kCardMinMargin = 16;
constexpr int kCardCornerRadius = 12;
constexpr int kBarHeight = 40;
constexpr int kBarHorizontalPadding = 12;
constexpr int kBarButtonSpacing = 6;
constexpr SkColor kVeilColor = SkColorSetARGB(0x47, 0x0A, 0x0E, 0x18);
constexpr base::TimeDelta kDeactivationSettleDelay = base::Milliseconds(120);
constexpr char16_t kSplitTooltip[] = u"Open next to the current tab in Split View";
constexpr char16_t kSplitDisabledTooltip[] =
    u"Current tab is already in Split View";

}  // namespace

// Veil + card. Painted entirely with Views so it behaves the same on macOS
// (NativeWidgetMac) and Windows (NativeWidgetAura / DesktopNativeWidgetAura).
class ZanPeekRootView : public views::View {
  METADATA_HEADER(ZanPeekRootView, views::View)

 public:
  ZanPeekRootView(std::unique_ptr<views::WebView> web_view,
                  base::RepeatingClosure on_close,
                  base::RepeatingClosure on_open_as_tab,
                  base::RepeatingClosure on_split)
      : on_close_(std::move(on_close)) {
    card_ = AddChildView(std::make_unique<views::View>());
    card_->SetBackground(views::CreateRoundedRectBackground(
        ui::kColorDialogBackground, kCardCornerRadius));
    card_->SetBorder(views::CreateRoundedRectBorder(1, kCardCornerRadius,
                                                    ui::kColorSeparator));

    title_ = card_->AddChildView(std::make_unique<views::Label>());
    title_->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    title_->SetElideBehavior(gfx::ELIDE_TAIL);

    open_as_tab_ = card_->AddChildView(std::make_unique<views::MdTextButton>(
        std::move(on_open_as_tab), u"Open as Tab"));
    open_as_tab_->SetTooltipText(u"Open this page as a tab");
    split_ = card_->AddChildView(std::make_unique<views::MdTextButton>(
        std::move(on_split), u"Split View"));
    split_->SetTooltipText(kSplitTooltip);
    close_ = card_->AddChildView(
        std::make_unique<views::MdTextButton>(on_close_, u"Close"));
    close_->SetTooltipText(u"Close Peek (Esc)");

    web_view_ = card_->AddChildView(std::move(web_view));

    AddAccelerator(ui::Accelerator(ui::VKEY_ESCAPE, ui::EF_NONE));
  }
  ZanPeekRootView(const ZanPeekRootView&) = delete;
  ZanPeekRootView& operator=(const ZanPeekRootView&) = delete;
  ~ZanPeekRootView() override = default;

  views::WebView* web_view() { return web_view_; }

  void SetTitle(std::u16string_view title) { title_->SetText(title); }

  // A tab can only belong to one split, so the button is disabled (with an
  // explanation) instead of failing silently when the active tab is split.
  void SetSplitEnabled(bool enabled) {
    split_->SetEnabled(enabled);
    split_->SetTooltipText(enabled ? kSplitTooltip : kSplitDisabledTooltip);
  }

  // NativeViewHost can only clip once its native view is attached to the
  // widget (before that SetNativeViewCornerRadii() returns false), so this is
  // called after the widget is shown with the WebContents attached.
  void ApplyWebViewCornerRadii() {
    web_view_->holder()->SetNativeViewCornerRadii(gfx::RoundedCornersF(
        0, 0, kCardCornerRadius - 1, kCardCornerRadius - 1));
  }

  // views::View:
  void Layout(PassKey) override {
    const gfx::Rect card = GetCardBounds();
    card_->SetBoundsRect(card);

    const int inner_w = card.width();
    int right = inner_w - kBarHorizontalPadding;
    for (views::MdTextButton* button : {close_.get(), split_.get(),
                                        open_as_tab_.get()}) {
      const gfx::Size size = button->GetPreferredSize();
      const int h = std::min(size.height(), kBarHeight - 8);
      right -= size.width();
      button->SetBounds(right, (kBarHeight - h) / 2, size.width(), h);
      right -= kBarButtonSpacing;
    }
    const int title_x = kBarHorizontalPadding;
    title_->SetBounds(title_x, 0, std::max(0, right - title_x), kBarHeight);

    // Inset by the 1px border so the rounded card outline stays visible.
    web_view_->SetBounds(1, kBarHeight, std::max(0, inner_w - 2),
                         std::max(0, card.height() - kBarHeight - 1));
  }

  void OnPaint(gfx::Canvas* canvas) override {
    canvas->DrawColor(kVeilColor);
    // Soft drop shadow under the card; the card paints its own background.
    cc::PaintFlags shadow;
    shadow.setAntiAlias(true);
    shadow.setLooper(gfx::CreateShadowDrawLooper(
        {gfx::ShadowValue(gfx::Vector2d(0, 12), 48,
                          SkColorSetA(SK_ColorBLACK, 0x5C)),
         gfx::ShadowValue(gfx::Vector2d(0, 2), 8,
                          SkColorSetA(SK_ColorBLACK, 0x2E))}));
    // Near-transparent fill: only the looper's shadow passes are visible.
    shadow.setColor(SkColorSetA(SK_ColorBLACK, 0x01));
    canvas->DrawRoundRect(GetCardBounds(), kCardCornerRadius, shadow);
  }

  bool OnMousePressed(const ui::MouseEvent& event) override {
    // Clicking the veil (anywhere outside the card) dismisses Peek.
    if (!GetCardBounds().Contains(event.location())) {
      on_close_.Run();
      return true;
    }
    return false;
  }

  bool AcceleratorPressed(const ui::Accelerator& accelerator) override {
    if (accelerator.key_code() == ui::VKEY_ESCAPE) {
      on_close_.Run();
      return true;
    }
    return views::View::AcceleratorPressed(accelerator);
  }

 private:
  gfx::Rect GetCardBounds() const {
    const gfx::Rect bounds = GetLocalBounds();
    const int w = std::max(
        0, std::min(static_cast<int>(bounds.width() * kCardFraction),
                    bounds.width() - 2 * kCardMinMargin));
    const int h = std::max(
        0, std::min(static_cast<int>(bounds.height() * kCardFraction),
                    bounds.height() - 2 * kCardMinMargin));
    return gfx::Rect(bounds.x() + (bounds.width() - w) / 2,
                     bounds.y() + (bounds.height() - h) / 2, w, h);
  }

  base::RepeatingClosure on_close_;
  raw_ptr<views::View> card_ = nullptr;
  raw_ptr<views::Label> title_ = nullptr;
  raw_ptr<views::MdTextButton> open_as_tab_ = nullptr;
  raw_ptr<views::MdTextButton> split_ = nullptr;
  raw_ptr<views::MdTextButton> close_ = nullptr;
  raw_ptr<views::WebView> web_view_ = nullptr;
};

BEGIN_METADATA(ZanPeekRootView)
END_METADATA

ZanPeekWidget::ZanPeekWidget(views::View* anchor_view,
                             BrowserWindowInterface* browser)
    : anchor_view_(anchor_view), browser_(browser) {
  if (auto* mgr = ZanWindowGroupManager::GetInstance()) {
    window_group_subscription_ = mgr->RegisterActiveProfileChangedCallback(
        base::BindRepeating(&ZanPeekWidget::OnActiveProfileChanged,
                            base::Unretained(this)));
  }
  if (auto* collection = GlobalBrowserCollection::GetInstance()) {
    browser_collection_observation_.Observe(collection);
  }
}

ZanPeekWidget::~ZanPeekWidget() {
  window_group_subscription_ = {};
  browser_collection_observation_.Reset();
  widget_observations_.RemoveAllObservations();
  browser_widget_ = nullptr;
  target_widget_ = nullptr;
  target_browser_ = nullptr;
  paint_as_active_lock_.reset();
  root_view_ = nullptr;
  if (web_view_) {
    web_view_->SetWebContents(nullptr);
    web_view_ = nullptr;
  }
  // Widgets before WebContents: a WebView must never point at a destroyed
  // WebContents.
  widget_.reset();
  pending_widgets_.clear();
  if (contents_) {
    contents_->SetDelegate(nullptr);
  }
  contents_.reset();
  pending_contents_.clear();
}

// static
bool ZanPeekWidget::IsAllowedUrl(const GURL& url) {
  return url.is_valid() &&
         (url.SchemeIs(url::kHttpsScheme) || url.SchemeIs(url::kHttpScheme));
}

BrowserWindowInterface* ZanPeekWidget::ResolveActiveBrowser() const {
  if (!browser_) {
    return nullptr;
  }
  if (auto* mgr = ZanWindowGroupManager::GetInstance()) {
    if (ZanWindowGroup* group = mgr->GetGroupForHost(browser_)) {
      if (BrowserWindowInterface* member = group->active_member()) {
        return member;
      }
    }
  }
  return browser_;
}

BrowserWindowInterface* ZanPeekWidget::GetTargetBrowser() const {
  if (target_browser_) {
    return target_browser_;
  }
  return ResolveActiveBrowser();
}

views::Widget* ZanPeekWidget::GetBrowserWidget() const {
  views::Widget* widget = anchor_view_ ? anchor_view_->GetWidget() : nullptr;
  return widget ? widget->GetTopLevelWidget() : nullptr;
}

views::Widget* ZanPeekWidget::GetActiveMemberWidget() const {
  if (!browser_) {
    return nullptr;
  }
  if (auto* mgr = ZanWindowGroupManager::GetInstance()) {
    if (ZanWindowGroup* group = mgr->GetGroupForHost(browser_)) {
      return group->GetActiveMemberWidget();
    }
  }
  return nullptr;
}

void ZanPeekWidget::OnActiveProfileChanged(BrowserWindowInterface* host,
                                           Profile* /*active_profile*/) {
  if (host != browser_ || (!contents_ && !widget_)) {
    return;
  }
  if (target_browser_ && ResolveActiveBrowser() != target_browser_) {
    if (contents_ && contents_->NeedToFireBeforeUnload() &&
        !target_browser_->IsDeleteScheduled() &&
        target_browser_->GetTabStripModel() &&
        !target_browser_->GetTabStripModel()->empty()) {
      if (PromoteToTab(/*activate=*/false)) {
        return;
      }
    }
    Close();
  }
}

gfx::Rect ZanPeekWidget::GetContentAreaInScreen() const {
  gfx::Rect area;
  BrowserWindowInterface* target = GetTargetBrowser();
  if (TabStripModel* model = target ? target->GetTabStripModel() : nullptr) {
    const int active = model->active_index();
    if (active != TabStripModel::kNoTab) {
      // Cover the whole visible page area, i.e. both panes of a split.
      const std::optional<split_tabs::SplitTabId> split =
          model->GetSplitForTab(active);
      for (int i = 0; i < model->count(); ++i) {
        if (i != active && (!split || model->GetSplitForTab(i) != split)) {
          continue;
        }
        if (content::WebContents* wc = model->GetWebContentsAt(i)) {
          const gfx::Rect bounds = wc->GetContainerBounds();
          if (!bounds.IsEmpty()) {
            area.Union(bounds);
          }
        }
      }
    }
  }
  if (!area.IsEmpty()) {
    return area;
  }
  if (target_widget_ && target_widget_->IsVisible()) {
    area = target_widget_->GetClientAreaBoundsInScreen();
    if (!area.IsEmpty()) {
      return area;
    }
  }
  // Fallback: the client area to the right of the sidebar.
  views::Widget* browser_widget = GetBrowserWidget();
  if (!browser_widget) {
    return area;
  }
  area = browser_widget->GetClientAreaBoundsInScreen();
  if (anchor_view_ && anchor_view_->GetVisible()) {
    const gfx::Rect sidebar = anchor_view_->GetBoundsInScreen();
    if (sidebar.x() <= area.x() + 1 && sidebar.right() < area.right()) {
      area.Inset(gfx::Insets::TLBR(0, sidebar.right() - area.x(), 0, 0));
    }
  }
  return area;
}

bool ZanPeekWidget::Open(const GURL& url) {
  if (!IsAllowedUrl(url) || !browser_) {
    return false;
  }
  views::Widget* browser_widget = GetBrowserWidget();
  BrowserWindowInterface* active = ResolveActiveBrowser();
  Profile* profile = active ? active->GetProfile() : nullptr;
  if (!browser_widget || !browser_widget->IsVisible() || !active || !profile) {
    return false;
  }

  // Never reuse an existing Peek WebContents across Profiles/Members. If the
  // previous Peek (even while temporarily hidden with its parent) holds an
  // unsaved beforeunload page on a live owning browser, preserve it as a
  // background tab in that owning Profile before opening the new Peek.
  if (contents_ &&
      (target_browser_ != active || contents_->GetBrowserContext() != profile)) {
    if (contents_->NeedToFireBeforeUnload() && target_browser_ &&
        !target_browser_->IsDeleteScheduled() &&
        target_browser_->GetTabStripModel() &&
        !target_browser_->GetTabStripModel()->empty()) {
      if (!PromoteToTab(/*activate=*/false)) {
        Close();
      }
    } else {
      Close();
    }
  }

  target_browser_ = active;
  if (!contents_) {
    contents_ = content::WebContents::Create(
        content::WebContents::CreateParams(profile));
    contents_->SetDelegate(this);
  }
  if (!EnsureWidget()) {
    Close();
    return false;
  }

  content::NavigationController::LoadURLParams load_params(url);
  load_params.transition_type = ui::PAGE_TRANSITION_LINK;
  contents_->GetController().LoadURLWithParams(load_params);

  ShowAndFocus();
  NotifyStateChanged();
  return true;
}

bool ZanPeekWidget::EnsureWidget() {
  if (widget_) {
    return true;
  }
  views::Widget* browser_widget = GetBrowserWidget();
  if (!browser_widget || !contents_) {
    return false;
  }

  widget_ = std::make_unique<views::Widget>();
  views::Widget::InitParams params(
      views::Widget::InitParams::CLIENT_OWNS_WIDGET,
      views::Widget::InitParams::TYPE_WINDOW_FRAMELESS);
  params.name = "ZanPeekWidget";
  params.parent = browser_widget->GetNativeView();
  params.context = browser_widget->GetNativeWindow();
  params.opacity = views::Widget::InitParams::WindowOpacity::kTranslucent;
  params.activatable = views::Widget::InitParams::Activatable::kYes;
  params.shadow_type = views::Widget::InitParams::ShadowType::kNone;
  widget_->Init(std::move(params));
  widget_->SetVisibilityChangedAnimationsEnabled(false);

  auto web_view = std::make_unique<views::WebView>(contents_->GetBrowserContext());
  web_view->SetWebContents(contents_.get());
  auto weak = weak_factory_.GetWeakPtr();
  auto root = std::make_unique<ZanPeekRootView>(
      std::move(web_view),
      base::BindRepeating(
          [](base::WeakPtr<ZanPeekWidget> self) {
            if (self) {
              self->RequestClose();
            }
          },
          weak),
      base::BindRepeating(
          [](base::WeakPtr<ZanPeekWidget> self) {
            if (self) {
              self->PromoteToTab();
            }
          },
          weak),
      base::BindRepeating(
          [](base::WeakPtr<ZanPeekWidget> self) {
            if (self) {
              self->PromoteToSplit();
            }
          },
          weak));
  root_view_ = root.get();
  web_view_ = root->web_view();
  widget_->SetContentsView(std::move(root));

  widget_observations_.AddObservation(widget_.get());
  if (!widget_observations_.IsObservingSource(browser_widget)) {
    browser_widget_ = browser_widget;
    widget_observations_.AddObservation(browser_widget);
  }
  if (target_browser_ && target_browser_ != browser_) {
    if (views::Widget* member_widget = GetActiveMemberWidget();
        member_widget && member_widget != browser_widget &&
        !widget_observations_.IsObservingSource(member_widget)) {
      target_widget_ = member_widget;
      widget_observations_.AddObservation(member_widget);
    }
  }
  return true;
}

void ZanPeekWidget::SyncBounds() {
  if (!widget_) {
    return;
  }
  const gfx::Rect area = GetContentAreaInScreen();
  if (!area.IsEmpty()) {
    widget_->SetBounds(area);
  }
}

void ZanPeekWidget::ShowAndFocus() {
  if (!widget_) {
    return;
  }
  if (views::Widget* browser_widget = GetBrowserWidget();
      browser_widget && !paint_as_active_lock_) {
    paint_as_active_lock_ = browser_widget->LockPaintAsActive();
  }
  SyncBounds();
  UpdateControls();
  widget_->Show();
  widget_->StackAtTop();
  widget_->Activate();
  if (root_view_) {
    root_view_->ApplyWebViewCornerRadii();
  }
  if (web_view_) {
    web_view_->RequestFocus();
  }
  if (contents_) {
    contents_->Focus();
  }
}

std::unique_ptr<content::WebContents> ZanPeekWidget::TakeContents() {
  if (web_view_) {
    web_view_->SetWebContents(nullptr);
  }
  if (contents_) {
    contents_->SetDelegate(nullptr);
  }
  return std::move(contents_);
}

bool ZanPeekWidget::Close() {
  if (!widget_ && !contents_) {
    return false;
  }
  paint_as_active_lock_.reset();
  if (widget_) {
    if (widget_observations_.IsObservingSource(widget_.get())) {
      widget_observations_.RemoveObservation(widget_.get());
    }
    widget_->Hide();
  }
  if (browser_widget_) {
    if (widget_observations_.IsObservingSource(browser_widget_)) {
      widget_observations_.RemoveObservation(browser_widget_);
    }
    browser_widget_ = nullptr;
  }
  if (target_widget_) {
    if (widget_observations_.IsObservingSource(target_widget_)) {
      widget_observations_.RemoveObservation(target_widget_);
    }
    target_widget_ = nullptr;
  }
  target_browser_ = nullptr;
  std::unique_ptr<content::WebContents> contents = TakeContents();
  root_view_ = nullptr;
  web_view_ = nullptr;

  // Close() may run inside a callback of the very objects being discarded
  // (a button press in the widget, a WebContentsDelegate call such as
  // CloseContents()/HandleKeyboardEvent(), or a widget activation change), so
  // destroy them only after unwinding. Owning them here (instead of
  // DeleteSoon) still destroys them if the message loop stops first.
  if (widget_) {
    pending_widgets_.push_back(std::move(widget_));
  }
  if (contents) {
    pending_contents_.push_back(std::move(contents));
  }
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(&ZanPeekWidget::DeletePending,
                                weak_factory_.GetWeakPtr()));
  NotifyStateChanged();
  return true;
}

void ZanPeekWidget::DeletePending() {
  std::vector<std::unique_ptr<views::Widget>> widgets;
  widgets.swap(pending_widgets_);
  widgets.clear();
  std::vector<std::unique_ptr<content::WebContents>> contents;
  contents.swap(pending_contents_);
}

bool ZanPeekWidget::PromoteToTab(bool activate) {
  BrowserWindowInterface* target = GetTargetBrowser();
  TabStripModel* model = target ? target->GetTabStripModel() : nullptr;
  if (!contents_ || !target || target->IsDeleteScheduled() || !model) {
    return false;
  }
  const int active = model->active_index();
  const int index =
      active == TabStripModel::kNoTab ? TabStripModel::kNoTab : active + 1;
  std::unique_ptr<content::WebContents> contents = TakeContents();
  // Wrapping into a TabModel runs TabFeatures::Init, which attaches every tab
  // helper (autofill, password manager, extensions, find, sessions, ...).
  int add_types = AddTabTypes::ADD_FORCE_INDEX;
  if (activate) {
    add_types |= AddTabTypes::ADD_ACTIVE;
  }
  model->AddWebContents(std::move(contents), index, ui::PAGE_TRANSITION_LINK,
                        add_types);
  Close();
  return true;
}

bool ZanPeekWidget::RequestClose() {
  if (!widget_ && !contents_) {
    return false;
  }
  BrowserWindowInterface* target = GetTargetBrowser();
  if (target && !target->IsDeleteScheduled() && contents_ &&
      contents_->NeedToFireBeforeUnload()) {
    // Promote to an active real tab and close THAT specific WebContents via
    // TabStripModel so Chromium's UnloadController shows the native
    // beforeunload dialog without risking closing an unrelated tab if focus or
    // tab selection changes before the posted task runs.
    const SessionID target_session_id = target->GetSessionID();
    base::WeakPtr<content::WebContents> promoted_wc = contents_->GetWeakPtr();
    if (PromoteToTab(/*activate=*/true)) {
      base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE,
          base::BindOnce(
              [](base::WeakPtr<ZanPeekWidget> self,
                 SessionID session_id,
                 base::WeakPtr<content::WebContents> wc) {
                if (!self || !session_id.is_valid() || !wc) {
                  return;
                }
                BrowserWindowInterface* live = nullptr;
                if (auto* collection = GlobalBrowserCollection::GetInstance()) {
                  collection->ForEach(
                      [&](BrowserWindowInterface* b) {
                        if (b && b->GetSessionID() == session_id) {
                          live = b;
                          return false;
                        }
                        return true;
                      },
                      BrowserCollection::Order::kActivation);
                }
                if (!live || live->IsDeleteScheduled()) {
                  return;
                }
                if (TabStripModel* model = live->GetTabStripModel()) {
                  const int idx = model->GetIndexOfWebContents(wc.get());
                  if (idx != TabStripModel::kNoTab) {
                    model->CloseWebContentsAt(
                        idx, TabCloseTypes::CLOSE_USER_GESTURE |
                                 TabCloseTypes::CLOSE_CREATE_HISTORICAL_TAB);
                  }
                }
              },
              weak_factory_.GetWeakPtr(), target_session_id,
              std::move(promoted_wc)));
      return true;
    }
  }
  return Close();
}

ZanPeekWidget::PromoteResult ZanPeekWidget::PromoteToSplit() {
  BrowserWindowInterface* target = GetTargetBrowser();
  TabStripModel* model = target ? target->GetTabStripModel() : nullptr;
  if (!contents_ || !target || target->IsDeleteScheduled() || !model) {
    return PromoteResult::kNotOpen;
  }
  const int active = model->active_index();
  if (active == TabStripModel::kNoTab) {
    return PromoteResult::kNoActiveTab;
  }
  if (model->GetSplitForTab(active).has_value()) {
    // A tab can only belong to one split; leave Peek open so the shell can
    // explain instead of silently replacing the existing split.
    return PromoteResult::kActiveTabAlreadySplit;
  }
  std::unique_ptr<content::WebContents> contents = TakeContents();
  const int inserted = model->InsertWebContentsAt(
      active + 1, std::move(contents), AddTabTypes::ADD_FORCE_INDEX);
  Close();
  // AddToNewSplit() pairs the active tab with `inserted`.
  if (inserted != TabStripModel::kNoTab && inserted != model->active_index()) {
    model->AddToNewSplit({inserted}, split_tabs::SplitTabVisualData(),
                         split_tabs::SplitTabCreatedSource::kLinkContextMenu);
  }
  return PromoteResult::kOk;
}

bool ZanPeekWidget::IsOpen() const {
  return contents_ && widget_ && widget_->IsVisible();
}

bool ZanPeekWidget::IsActive() const {
  return IsOpen() && widget_->IsActive();
}

base::DictValue ZanPeekWidget::SerializeState() {
  base::DictValue dict;
  const bool open = IsOpen();
  dict.Set("open", open);
  dict.Set("url", open ? contents_->GetVisibleURL().spec() : std::string());
  dict.Set("title", open ? base::UTF16ToUTF8(contents_->GetTitle())
                         : std::string());
  dict.Set("loading", open && contents_->IsLoading());
  return dict;
}

base::CallbackListSubscription ZanPeekWidget::RegisterStateChangedCallback(
    base::RepeatingClosure callback) {
  return state_changed_callbacks_.Add(std::move(callback));
}

void ZanPeekWidget::NotifyStateChanged() {
  if (root_view_ && contents_) {
    root_view_->SetTitle(contents_->GetTitle());
  }
  UpdateControls();
  state_changed_callbacks_.Notify();
}

bool ZanPeekWidget::CanPromoteToSplit() const {
  BrowserWindowInterface* target = GetTargetBrowser();
  TabStripModel* model = target ? target->GetTabStripModel() : nullptr;
  if (!model) {
    return false;
  }
  const int active = model->active_index();
  return active != TabStripModel::kNoTab &&
         !model->GetSplitForTab(active).has_value();
}

void ZanPeekWidget::UpdateControls() {
  if (root_view_) {
    root_view_->SetSplitEnabled(CanPromoteToSplit());
  }
}

void ZanPeekWidget::CloseIfFocusMovedToBrowser() {
  if (!IsOpen() || widget_->IsActive()) {
    return;
  }
  // Switching to another application keeps Peek; clicking back into this
  // browser window (host sidebar/toolbar or active Route D member pane)
  // dismisses it like Arc. If the page has an active beforeunload handler
  // (unsaved form/editor), preserve it as a background tab in its own browser.
  views::Widget* browser_widget = GetBrowserWidget();
  views::Widget* member_widget = GetActiveMemberWidget();
  const bool browser_active = browser_widget && browser_widget->IsActive();
  const bool member_active = member_widget && member_widget->IsActive();
  if (browser_active || member_active) {
    if (contents_ && contents_->NeedToFireBeforeUnload() &&
        PromoteToTab(/*activate=*/false)) {
      return;
    }
    Close();
  }
}

content::WebContents* ZanPeekWidget::OpenURLFromTab(
    content::WebContents* source,
    const content::OpenURLParams& params,
    base::OnceCallback<void(content::NavigationHandle&)>
        navigation_handle_callback) {
  // Same trust boundary as Open(): a Peek page may only reach http(s), in
  // place or in any other disposition.
  if (source != contents_.get() || !IsAllowedUrl(params.url)) {
    return nullptr;
  }
  if (params.disposition == WindowOpenDisposition::kCurrentTab) {
    content::NavigationController::LoadURLParams load_params(params);
    base::WeakPtr<content::NavigationHandle> handle =
        source->GetController().LoadURLWithParams(load_params);
    if (handle && navigation_handle_callback) {
      std::move(navigation_handle_callback).Run(*handle);
    }
    return source;
  }
  // Cmd/Ctrl+click, middle click and window.open-style navigations open as
  // real tabs/popups of this browser window. Everything else (new window, off
  // the record, save-to-disk, ...) is refused.
  BrowserWindowInterface* target = GetTargetBrowser();
  if (!target ||
      (params.disposition != WindowOpenDisposition::kNewForegroundTab &&
       params.disposition != WindowOpenDisposition::kNewBackgroundTab &&
       params.disposition != WindowOpenDisposition::kNewPopup)) {
    return nullptr;
  }
  // FillNavigateParamsFromOpenURLParams() keeps the renderer context
  // (initiator origin/frame/process, referrer, is_renderer_initiated, user
  // gesture, post data, source SiteInstance) exactly as Chrome's own tab
  // delegate does, instead of a browser-initiated OpenGURL().
  NavigateParams nav_params(target, params.url, params.transition);
  nav_params.FillNavigateParamsFromOpenURLParams(params);
  // The Peek WebContents is not a tab of this window; don't let the navigator
  // treat it as the source tab for placement/opener bookkeeping.
  nav_params.source_contents = nullptr;
  base::WeakPtr<content::NavigationHandle> handle = ::Navigate(&nav_params);
  if (handle && navigation_handle_callback) {
    std::move(navigation_handle_callback).Run(*handle);
  }
  return nav_params.navigated_or_inserted_contents;
}

content::WebContents* ZanPeekWidget::AddNewContents(
    content::WebContents* source,
    std::unique_ptr<content::WebContents> new_contents,
    const GURL& target_url,
    WindowOpenDisposition disposition,
    const blink::mojom::WindowFeatures& window_features,
    bool user_gesture,
    bool* was_blocked) {
  // Peek has no popup-blocker tab helper, so only honor user-initiated
  // window.open()/target=_blank, and hand them to the owning browser as real tabs.
  BrowserWindowInterface* target = GetTargetBrowser();
  if (!user_gesture || !target) {
    if (was_blocked) {
      *was_blocked = true;
    }
    return nullptr;
  }
  return chrome::AddWebContents(target, source, std::move(new_contents),
                                target_url, disposition, window_features);
}

void ZanPeekWidget::NavigationStateChanged(
    content::WebContents* source,
    content::InvalidateTypes changed_flags) {
  if (source == contents_.get() &&
      (changed_flags &
       (content::INVALIDATE_TYPE_URL | content::INVALIDATE_TYPE_TITLE))) {
    NotifyStateChanged();
  }
}

void ZanPeekWidget::LoadingStateChanged(content::WebContents* source,
                                        bool should_show_loading_ui) {
  if (source == contents_.get()) {
    NotifyStateChanged();
  }
}

void ZanPeekWidget::CloseContents(content::WebContents* source) {
  if (source == contents_.get()) {
    Close();
  }
}

bool ZanPeekWidget::HandleKeyboardEvent(
    content::WebContents* source,
    const input::NativeWebKeyboardEvent& event) {
  // Unhandled keys go through the Peek widget's FocusManager, where the root
  // view's Esc accelerator closes Peek.
  if (!widget_) {
    return false;
  }
  return unhandled_keyboard_event_handler_.HandleKeyboardEvent(
      event, widget_->GetFocusManager());
}

void ZanPeekWidget::RunFileChooser(
    content::RenderFrameHost* render_frame_host,
    scoped_refptr<content::FileSelectListener> listener,
    const blink::mojom::FileChooserParams& params) {
  if (!render_frame_host ||
      content::WebContents::FromRenderFrameHost(render_frame_host) !=
          contents_.get()) {
    if (listener) {
      listener->FileSelectionCanceled();
    }
    return;
  }
  // Promote the live WebContents to a real tab first so OS file sheets never
  // trigger Peek blur-dismissal and the full Browser delegate owns the tab.
  if (!PromoteToTab(/*activate=*/true)) {
    if (listener) {
      listener->FileSelectionCanceled();
    }
    return;
  }
  FileSelectHelper::RunFileChooser(render_frame_host, std::move(listener),
                                   params);
}

void ZanPeekWidget::EnumerateDirectory(
    content::WebContents* web_contents,
    scoped_refptr<content::FileSelectListener> listener,
    const base::FilePath& path) {
  if (!web_contents || web_contents != contents_.get()) {
    if (listener) {
      listener->FileSelectionCanceled();
    }
    return;
  }
  if (!PromoteToTab(/*activate=*/true)) {
    if (listener) {
      listener->FileSelectionCanceled();
    }
    return;
  }
  FileSelectHelper::EnumerateDirectory(web_contents, std::move(listener), path);
}

void ZanPeekWidget::RequestMediaAccessPermission(
    content::WebContents* web_contents,
    const content::MediaStreamRequest& request,
    content::MediaResponseCallback callback) {
  if (!web_contents || web_contents != contents_.get()) {
    MediaCaptureDevicesDispatcher::GetInstance()->ProcessMediaAccessRequest(
        web_contents, request, std::move(callback));
    return;
  }
  // Promoting into TabStripModel runs TabFeatures::Init, attaching the
  // PermissionRequestManager needed for native camera/mic permission prompts.
  PromoteToTab(/*activate=*/true);
  MediaCaptureDevicesDispatcher::GetInstance()->ProcessMediaAccessRequest(
      web_contents, request, std::move(callback));
}

bool ZanPeekWidget::CheckMediaAccessPermission(
    content::RenderFrameHost* render_frame_host,
    const url::Origin& security_origin,
    blink::mojom::MediaStreamType type) {
  return MediaCaptureDevicesDispatcher::GetInstance()
      ->CheckMediaAccessPermission(render_frame_host, security_origin, type);
}

void ZanPeekWidget::OnWidgetBoundsChanged(views::Widget* widget,
                                          const gfx::Rect& new_bounds) {
  if ((widget == browser_widget_ || widget == target_widget_) && IsOpen()) {
    SyncBounds();
  }
}

void ZanPeekWidget::OnWidgetActivationChanged(views::Widget* widget,
                                              bool active) {
  if (widget == widget_.get() && !active) {
    base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE,
        base::BindOnce(&ZanPeekWidget::CloseIfFocusMovedToBrowser,
                       weak_factory_.GetWeakPtr()),
        kDeactivationSettleDelay);
    return;
  }
  // Returning from another application directly to the Host or Member window
  // after the initial deactivation settle delay expired must also dismiss Peek
  // (while focusing Command Bar or another app keeps Peek open).
  if ((widget == browser_widget_ || widget == target_widget_) && active &&
      IsOpen() && !widget_->IsActive()) {
    base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE,
        base::BindOnce(&ZanPeekWidget::CloseIfFocusMovedToBrowser,
                       weak_factory_.GetWeakPtr()),
        kDeactivationSettleDelay);
  }
}

void ZanPeekWidget::OnWidgetDestroying(views::Widget* widget) {
  if (widget == browser_widget_ || widget == target_widget_ ||
      widget == widget_.get()) {
    // Either the browser/member window is closing (tear Peek down with it) or
    // the Peek window was closed natively; both end Peek.
    Close();
  }
}

void ZanPeekWidget::OnBrowserClosed(BrowserWindowInterface* browser) {
  bool matched = false;
  if (browser == target_browser_) {
    target_browser_ = nullptr;
    matched = true;
  }
  if (browser == browser_) {
    browser_ = nullptr;
    target_browser_ = nullptr;
    matched = true;
  }
  if (matched) {
    Close();
  }
}

}  // namespace zan
