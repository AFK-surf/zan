#include "chrome/browser/ui/zan/zan_peek_widget.h"

#include <algorithm>
#include <optional>
#include <string>
#include <utility>

#include "base/auto_reset.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/no_destructor.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "build/build_config.h"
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
#include "chrome/browser/ui/zan/zan_peek_entry_points.h"
#include "components/javascript_dialogs/app_modal_dialog_manager.h"
#include "components/split_tabs/split_tab_id.h"
#include "components/split_tabs/split_tab_visual_data.h"
#include "content/public/browser/file_select_listener.h"
#include "content/public/browser/invalidate_type.h"
#include "content/public/browser/javascript_dialog_manager.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/page_navigator.h"
#include "content/public/browser/web_contents.h"
#include "content/public/common/referrer.h"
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
#include "url/origin.h"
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

// Every live Peek (one per browser window), for the entry points that start
// from a WebContents.
std::vector<ZanPeekWidget*>& PeekRegistry() {
  static base::NoDestructor<std::vector<ZanPeekWidget*>> registry;
  return *registry;
}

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

class ZanPeekWidget::PageDialogManager : public content::JavaScriptDialogManager {
 public:
  explicit PageDialogManager(base::WeakPtr<ZanPeekWidget> owner)
      : owner_(std::move(owner)) {}

  void RunJavaScriptDialog(content::WebContents* web_contents,
                           content::RenderFrameHost* render_frame_host,
                           content::JavaScriptDialogType dialog_type,
                           const std::u16string& message_text,
                           const std::u16string& default_prompt_text,
                           DialogClosedCallback callback,
                           bool* did_suppress_message) override {
    Opened();
    javascript_dialogs::AppModalDialogManager::GetInstance()
        ->RunJavaScriptDialog(web_contents, render_frame_host, dialog_type,
                              message_text, default_prompt_text,
                              Wrap(std::move(callback)), did_suppress_message);
    if (did_suppress_message && *did_suppress_message) {
      Closed();
    }
  }

  void RunBeforeUnloadDialog(content::WebContents* web_contents,
                             content::RenderFrameHost* render_frame_host,
                             bool is_reload,
                             DialogClosedCallback callback) override {
    Opened();
    javascript_dialogs::AppModalDialogManager::GetInstance()
        ->RunBeforeUnloadDialog(web_contents, render_frame_host, is_reload,
                                Wrap(std::move(callback)));
  }

  bool HandleJavaScriptDialog(content::WebContents* web_contents,
                              bool accept,
                              const std::u16string* prompt_override) override {
    return javascript_dialogs::AppModalDialogManager::GetInstance()
        ->HandleJavaScriptDialog(web_contents, accept, prompt_override);
  }

  void CancelDialogs(content::WebContents* web_contents,
                     bool reset_state) override {
    javascript_dialogs::AppModalDialogManager::GetInstance()->CancelDialogs(
        web_contents, reset_state);
  }

 private:
  void Opened() {
    if (owner_) {
      ++owner_->open_page_dialogs_;
    }
  }
  void Closed() {
    if (owner_ && owner_->open_page_dialogs_ > 0) {
      --owner_->open_page_dialogs_;
      owner_->OnPageDialogClosed();
    }
  }
  // Every run's callback is called exactly once (answered, cancelled or the
  // WebContents torn down), so the count can not leak.
  DialogClosedCallback Wrap(DialogClosedCallback callback) {
    return base::BindOnce(
        [](base::WeakPtr<PageDialogManager> self, DialogClosedCallback inner,
           bool success, const std::u16string& user_input) {
          if (self) {
            self->Closed();
          }
          std::move(inner).Run(success, user_input);
        },
        weak_factory_.GetWeakPtr(), std::move(callback));
  }

  base::WeakPtr<ZanPeekWidget> owner_;
  base::WeakPtrFactory<PageDialogManager> weak_factory_{this};
};

ZanPeekWidget::ZanPeekWidget(views::View* anchor_view,
                             BrowserWindowInterface* browser)
    : anchor_view_(anchor_view), browser_(browser) {
  PeekRegistry().push_back(this);
  if (TabStripModel* model = browser_ ? browser_->GetTabStripModel() : nullptr) {
    tab_arming_ = std::make_unique<ZanPeekTabArming>(model);
  }
}

ZanPeekWidget::~ZanPeekWidget() {
  std::erase(PeekRegistry(), this);
  tab_arming_.reset();
  widget_observations_.RemoveAllObservations();
  browser_widget_ = nullptr;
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
    CancelPageDialogs();
    if (contents_) {
      contents_->SetDelegate(nullptr);
    }
  }
  contents_.reset();
  pending_contents_.clear();
}

// static
bool ZanPeekWidget::IsAllowedUrl(const GURL& url) {
  return url.is_valid() &&
         (url.SchemeIs(url::kHttpsScheme) || url.SchemeIs(url::kHttpScheme));
}

// static
ZanPeekWidget* ZanPeekWidget::FromBrowser(
    const BrowserWindowInterface* browser) {
  if (!browser) {
    return nullptr;
  }
  for (ZanPeekWidget* peek : PeekRegistry()) {
    if (peek->browser_ == browser) {
      return peek;
    }
  }
  return nullptr;
}

// static
ZanPeekWidget* ZanPeekWidget::FromContents(
    const content::WebContents* contents) {
  if (!contents) {
    return nullptr;
  }
  for (ZanPeekWidget* peek : PeekRegistry()) {
    if (peek->contents_.get() == contents) {
      return peek;
    }
  }
  return nullptr;
}

views::Widget* ZanPeekWidget::GetBrowserWidget() const {
  views::Widget* widget = anchor_view_ ? anchor_view_->GetWidget() : nullptr;
  return widget ? widget->GetTopLevelWidget() : nullptr;
}

gfx::Rect ZanPeekWidget::GetContentAreaInScreen() const {
  gfx::Rect area;
  if (TabStripModel* model = browser_ ? browser_->GetTabStripModel() : nullptr) {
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
  return Open(url, content::Referrer(), std::nullopt);
}

bool ZanPeekWidget::Open(const GURL& url,
                         const content::Referrer& referrer,
                         const std::optional<url::Origin>& initiator_origin) {
  if (!IsAllowedUrl(url) || !browser_) {
    return false;
  }
  views::Widget* browser_widget = GetBrowserWidget();
  Profile* profile = browser_->GetProfile();
  if (!browser_widget || !browser_widget->IsVisible() || !profile) {
    return false;
  }

  if (!contents_) {
    contents_ = content::WebContents::Create(
        content::WebContents::CreateParams(profile));
    ++contents_generation_;
    contents_->SetDelegate(this);
    // Alt/Option+click inside Peek re-navigates this Peek.
    AttachPeekLinkArming(contents_.get());
    if (TabStripModel* strip = browser_->GetTabStripModel()) {
      strip->zan_lifecycle().RememberPreview(contents_.get(),
                                             strip->GetActiveTab());
    }
  }
  if (!EnsureWidget()) {
    return false;
  }

  content::NavigationController::LoadURLParams load_params(url);
  load_params.transition_type = ui::PAGE_TRANSITION_LINK;
  load_params.referrer = referrer;
  load_params.initiator_origin = initiator_origin;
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
#if BUILDFLAG(IS_WIN)
  params.dont_show_in_taskbar = true;
#endif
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

void ZanPeekWidget::CancelPageDialogs() {
  if (!contents_ || cancelling_page_dialogs_) {
    return;
  }
  base::AutoReset<bool> cancelling(&cancelling_page_dialogs_, true);
  // WebContentsImpl only cancels (and resets the per-WebContents suppression
  // state of) dialogs through its delegate's manager; once the delegate is
  // detached it skips that, and the app-modal manager's table keyed by the raw
  // WebContents* would outlive the page. Dialog callbacks may run
  // synchronously and re-enter (e.g. Close()).
  javascript_dialogs::AppModalDialogManager::GetInstance()->CancelDialogs(
      contents_.get(), /*reset_state=*/true);
}

std::unique_ptr<content::WebContents> ZanPeekWidget::TakeContents() {
  CancelPageDialogs();
  if (web_view_) {
    web_view_->SetWebContents(nullptr);
  }
  if (contents_) {
    // An Alt+click intent of this page must not open the next Peek page.
    InvalidatePeekLinkArming(contents_.get());
    contents_->SetDelegate(nullptr);
  }
  // A late dialog callback of the old page no longer holds Peek open.
  open_page_dialogs_ = 0;
  ++contents_generation_;
  return std::move(contents_);
}

bool ZanPeekWidget::Close() {
  if (!widget_ && !contents_) {
    return false;
  }
  paint_as_active_lock_.reset();
  if (widget_) {
    widget_observations_.RemoveObservation(widget_.get());
    widget_->Hide();
  }
  if (browser_widget_) {
    widget_observations_.RemoveObservation(browser_widget_);
    browser_widget_ = nullptr;
  }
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
  TabStripModel* model = browser_ ? browser_->GetTabStripModel() : nullptr;
  if (!contents_ || !model) {
    return false;
  }
  const int active = model->active_index();
  const int index =
      active == TabStripModel::kNoTab ? TabStripModel::kNoTab : active + 1;
  std::unique_ptr<content::WebContents> contents = TakeContents();
  if (!contents) {
    // A dialog callback re-entered and already discarded the page.
    Close();
    return false;
  }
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
  if (browser_ && contents_ && contents_->NeedToFireBeforeUnload()) {
    // Promote to an active real tab and close that exact promoted WebContents
    // so Chromium's UnloadController shows the standard beforeunload
    // confirmation dialog without ever closing another active or selected tab
    // if focus or selection changes before the posted task runs.
    base::WeakPtr<content::WebContents> promoted = contents_->GetWeakPtr();
    if (PromoteToTab(/*activate=*/true)) {
      base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE,
          base::BindOnce(
              [](base::WeakPtr<ZanPeekWidget> self,
                 base::WeakPtr<content::WebContents> promoted_contents) {
                if (!self || !self->browser_ || !promoted_contents) {
                  return;
                }
                TabStripModel* model = self->browser_->GetTabStripModel();
                if (!model) {
                  return;
                }
                const int index =
                    model->GetIndexOfWebContents(promoted_contents.get());
                if (index == TabStripModel::kNoTab) {
                  return;
                }
                model->CloseWebContentsAt(
                    index, TabCloseTypes::CLOSE_USER_GESTURE |
                               TabCloseTypes::CLOSE_CREATE_HISTORICAL_TAB);
              },
              weak_factory_.GetWeakPtr(), std::move(promoted)));
      return true;
    }
  }
  return Close();
}

ZanPeekWidget::PromoteResult ZanPeekWidget::PromoteToSplit() {
  TabStripModel* model = browser_ ? browser_->GetTabStripModel() : nullptr;
  if (!contents_ || !model) {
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
  if (!contents) {
    Close();
    return PromoteResult::kNotOpen;
  }
  const int inserted = model->InsertWebContentsAt(
      active + 1, std::move(contents), AddTabTypes::ADD_FORCE_INDEX);
  Close();
  // AddToNewSplit() pairs the active tab with `inserted`.
  if (inserted != TabStripModel::kNoTab && inserted != model->active_index()) {
    // Peek's own bar button; split_tab_metrics.h has no Peek-specific source.
    model->AddToNewSplit({inserted}, split_tabs::SplitTabVisualData(),
                         split_tabs::SplitTabCreatedSource::kToolbarButton);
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

base::WeakPtr<ZanPeekWidget> ZanPeekWidget::GetWeakPtr() {
  return weak_factory_.GetWeakPtr();
}

void ZanPeekWidget::NotifyStateChanged() {
  if (root_view_ && contents_) {
    root_view_->SetTitle(contents_->GetTitle());
  }
  UpdateControls();
  state_changed_callbacks_.Notify();
}

bool ZanPeekWidget::CanPromoteToSplit() const {
  TabStripModel* model = browser_ ? browser_->GetTabStripModel() : nullptr;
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
  if (!IsOpen() || widget_->IsActive() || open_page_dialogs_ > 0) {
    return;
  }
  // Switching to another application keeps Peek; clicking back into this
  // browser window (sidebar, toolbar, another pane) dismisses it like Arc.
  // If the page has an active beforeunload handler (unsaved form/editor),
  // preserve it as a background tab instead of silently discarding user input.
  if (views::Widget* browser_widget = GetBrowserWidget();
      browser_widget && browser_widget->IsActive()) {
    if (contents_ && contents_->NeedToFireBeforeUnload()) {
      PromoteToTab(/*activate=*/false);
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
  if (!browser_ ||
      (params.disposition != WindowOpenDisposition::kNewForegroundTab &&
       params.disposition != WindowOpenDisposition::kNewBackgroundTab &&
       params.disposition != WindowOpenDisposition::kNewPopup)) {
    return nullptr;
  }
  // FillNavigateParamsFromOpenURLParams() keeps the renderer context
  // (initiator origin/frame/process, referrer, is_renderer_initiated, user
  // gesture, post data, source SiteInstance) exactly as Chrome's own tab
  // delegate does, instead of a browser-initiated OpenGURL().
  NavigateParams nav_params(browser_.get(), params.url, params.transition);
  nav_params.FillNavigateParamsFromOpenURLParams(params);
  // Keep the preview as the navigation source. The navigator resolves its
  // parent only when it chooses a tab-strip position and a UI owner.
  nav_params.source_contents = source;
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
  // window.open()/target=_blank, and hand them to the browser as real tabs.
  if (!user_gesture || !browser_) {
    if (was_blocked) {
      *was_blocked = true;
    }
    return nullptr;
  }
  return chrome::AddWebContents(browser_.get(), source, std::move(new_contents),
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

content::JavaScriptDialogManager* ZanPeekWidget::GetJavaScriptDialogManager(
    content::WebContents* source) {
  // Peek pages have no TabModalDialogManager (that is a tab helper attached by
  // TabFeatures), so use the app-modal manager DevTools windows use too.
  // Without a manager alert()/confirm()/prompt() are silently suppressed.
  if (!dialog_manager_) {
    dialog_manager_ =
        std::make_unique<PageDialogManager>(weak_factory_.GetWeakPtr());
  }
  return dialog_manager_.get();
}

void ZanPeekWidget::OnPageDialogClosed() {
  if (open_page_dialogs_ > 0) {
    return;
  }
  // The dialog's window gives activation back to its parent (the browser
  // window) only after the callback; take it back once that settled.
  // Bound to this page: if Peek was closed or reopened on another page in
  // between, the focus grab is stale.
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(
                     [](base::WeakPtr<ZanPeekWidget> self,
                        uint64_t generation) {
                       if (self && self->IsOpen() &&
                           self->contents_generation_ == generation &&
                           self->open_page_dialogs_ == 0) {
                         self->ShowAndFocus();
                       }
                     },
                     weak_factory_.GetWeakPtr(), contents_generation_));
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
  if (widget == browser_widget_ && IsOpen()) {
    SyncBounds();
  }
}

void ZanPeekWidget::OnWidgetActivationChanged(views::Widget* widget,
                                              bool active) {
  if (widget != widget_.get() || active) {
    return;
  }
  base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE,
      base::BindOnce(&ZanPeekWidget::CloseIfFocusMovedToBrowser,
                     weak_factory_.GetWeakPtr()),
      kDeactivationSettleDelay);
}

void ZanPeekWidget::OnWidgetDestroying(views::Widget* widget) {
  if (widget == browser_widget_ || widget == widget_.get()) {
    // Either the browser window is closing (tear Peek down with it) or the
    // Peek window was closed natively; both end Peek.
    Close();
  }
}

}  // namespace zan
