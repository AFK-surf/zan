#include "chrome/browser/ui/zan/zan_peek_widget.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

#include "base/auto_reset.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/memory/raw_ref.h"
#include "base/no_destructor.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "build/build_config.h"
#include "cc/paint/paint_flags.h"
#include "chrome/app/vector_icons/vector_icons.h"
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
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_inset_corner_policy.h"
#include "chrome/browser/ui/zan/zan_peek_entry_points.h"
#include "chrome/browser/ui/zan/zan_peek_motion_policy.h"
#include "components/javascript_dialogs/app_modal_dialog_manager.h"
#include "components/split_tabs/split_tab_id.h"
#include "components/split_tabs/split_tab_visual_data.h"
#include "components/vector_icons/vector_icons.h"
#include "content/public/browser/file_select_listener.h"
#include "content/public/browser/invalidate_type.h"
#include "content/public/browser/javascript_dialog_manager.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/page_navigator.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "content/public/common/referrer.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/accessibility/ax_enums.mojom.h"
#include "ui/base/accelerators/accelerator.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/base/models/image_model.h"
#include "ui/base/page_transition_types.h"
#include "ui/base/window_open_disposition.h"
#include "ui/color/color_id.h"
#include "ui/color/color_provider.h"
#include "ui/compositor/compositor.h"
#include "ui/compositor/compositor_animation_observer.h"
#include "ui/events/event.h"
#include "ui/events/event_constants.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/gfx/canvas.h"
#include "ui/gfx/color_utils.h"
#include "ui/gfx/font.h"
#include "ui/gfx/font_list.h"
#include "ui/gfx/geometry/insets.h"
#include "ui/gfx/geometry/rect_conversions.h"
#include "ui/gfx/geometry/rounded_corners_f.h"
#include "ui/gfx/geometry/vector2d.h"
#include "ui/gfx/shadow_value.h"
#include "ui/gfx/skia_paint_util.h"
#include "ui/gfx/text_constants.h"
#include "ui/gfx/text_utils.h"
#include "ui/views/accessibility/view_accessibility.h"
#include "ui/views/background.h"
#include "ui/views/border.h"
#include "ui/views/controls/button/label_button.h"
#include "ui/views/controls/label.h"
#include "ui/views/controls/highlight_path_generator.h"
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/controls/webview/webview.h"
#include "ui/views/view.h"
#include "url/gurl.h"
#include "url/origin.h"
#include "url/url_constants.h"

namespace zan {

namespace {

namespace pm = peek_motion;

constexpr float kCardRadius = kZanInsetCornerRadius;
constexpr SkColor kVeilColor = SkColorSetARGB(0x47, 0x0A, 0x0E, 0x18);
constexpr SkColor kConfirmColor = SkColorSetRGB(220, 53, 69);
constexpr base::TimeDelta kDeactivationSettleDelay = base::Milliseconds(120);
// The longest an opening or a close may take before it ends by itself (no
// frame ever drawing its motion, the compositor gone).
constexpr base::TimeDelta kMotionDeadline = base::Milliseconds(1000);
constexpr char16_t kConfirmLabel[] = u"Confirm";
constexpr char16_t kCloseTooltip[] = u"Close Peek (Esc)";
constexpr char16_t kOpenAsTabTooltip[] = u"Open this page as a tab";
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

// A side button (Close, Open as Tab, Split View): a stock icon button in
// Zen's colors; Close turns, while confirming, into a red pill reading
// "Confirm" (its glyph, `gap`, then its words cut by its width).
class ZanPeekRailButton : public views::LabelButton {
  METADATA_HEADER(ZanPeekRailButton, views::LabelButton)

 public:
  ZanPeekRailButton(PressedCallback callback,
                    const gfx::VectorIcon& icon,
                    std::u16string_view name)
      : views::LabelButton(std::move(callback)), icon_(icon) {
    SetName(name);
    SetBorder(views::CreateEmptyBorder(
        gfx::Insets((pm::kRailButtonSize - pm::kRailIconSize) / 2)));
    SetHorizontalAlignment(gfx::ALIGN_LEFT);
    label()->SetFontList(LabelFont());
    label()->SetElideBehavior(gfx::NO_ELIDE);
    label()->SetAutoColorReadabilityEnabled(false);
    views::InstallPillHighlightPathGenerator(this);
  }

  // The words' font, and so the width measured for them.
  static gfx::FontList LabelFont() {
    const gfx::FontList base;
    return base.Derive(12 - base.GetFontSize(), gfx::Font::NORMAL,
                       gfx::Font::Weight::MEDIUM);
  }

  void SetName(std::u16string_view name) {
    SetTooltipText(std::u16string(name));
    GetViewAccessibility().SetName(std::u16string(name));
  }

  void SetLook(SkColor fill, SkColor ink, bool confirming, int gap, bool words) {
    const SkColor glyph = confirming ? SK_ColorWHITE : ink;
    SetImageModel(STATE_NORMAL, ui::ImageModel::FromVectorIcon(
                                    *icon_, glyph, pm::kRailIconSize));
    SetImageModel(STATE_DISABLED,
                  ui::ImageModel::FromVectorIcon(
                      *icon_, SkColorSetA(glyph, 0x80), pm::kRailIconSize));
    SetBackground(views::CreateRoundedRectBackground(
        confirming ? kConfirmColor : fill, pm::kRailButtonSize / 2.0f));
    SetText(words ? kConfirmLabel : u"");
    SetEnabledTextColors(glyph);
    SetImageLabelSpacing(gap);
  }

 private:
  const raw_ref<const gfx::VectorIcon> icon_;
};

BEGIN_METADATA(ZanPeekRailButton)
END_METADATA

// Veil, card and side buttons, all laid out from one physical layout
// (pm::LayOutRail): the root is never mirrored, so in RTL too the buttons sit
// right of the card, where the room for them is kept.
class ZanPeekRootView : public views::View,
                        public ui::CompositorAnimationObserver {
  METADATA_HEADER(ZanPeekRootView, views::View)

 public:
  struct Callbacks {
    base::RepeatingClosure close, open_as_tab, split, escape;
  };

  ZanPeekRootView(std::unique_ptr<views::WebView> web_view, Callbacks callbacks)
      : callbacks_(std::move(callbacks)),
        label_width_(gfx::GetStringWidthF(kConfirmLabel,
                                          ZanPeekRailButton::LabelFont())),
        room_(pm::RightRoom(label_width_)) {
    SetMirrored(false);
    GetViewAccessibility().SetRole(ax::mojom::Role::kDialog);
    SetTitle({});
    card_ = AddChildView(std::make_unique<views::View>());
    card_->SetBackground(views::CreateRoundedRectBackground(
        ui::kColorDialogBackground, kCardRadius));
    web_view_ = card_->AddChildView(std::move(web_view));
    const std::array<std::u16string_view, 3> names = {
        kCloseTooltip, kOpenAsTabTooltip, kSplitTooltip};
    const std::array<base::RepeatingClosure, 3> presses = {
        callbacks_.close, callbacks_.open_as_tab, callbacks_.split};
    const std::array<const gfx::VectorIcon*, 3> icons = {
        &vector_icons::kCloseIcon, &kOpenInFullIcon, &kSplitSceneIcon};
    for (size_t i = 0; i < buttons_.size(); ++i) {
      buttons_[i] = AddChildView(std::make_unique<ZanPeekRailButton>(
          presses[i], *icons[i], names[i]));
    }
    AddAccelerator(ui::Accelerator(ui::VKEY_ESCAPE, ui::EF_NONE));
  }
  ZanPeekRootView(const ZanPeekRootView&) = delete;
  ZanPeekRootView& operator=(const ZanPeekRootView&) = delete;
  ~ZanPeekRootView() override { StopAnimating(); }

  views::WebView* web_view() { return web_view_; }

  // Gives back, at once, whatever of the pages behind this Peek's motion has
  // changed (nothing yet: no motion moves them), before the next Peek reads
  // them; called as every close ends, and as the widget goes.
  void ReleaseLayers() {}

  // The page title names the dialog (Peek has no visible title bar).
  void SetTitle(std::u16string_view title) {
    GetViewAccessibility().SetName(title.empty() ? std::u16string(u"Peek")
                                                 : std::u16string(title));
  }

  // A tab can only belong to one split, so the button is disabled (with an
  // explanation) instead of failing silently when the active tab is split.
  void SetSplitEnabled(bool enabled) {
    buttons_[2]->SetEnabled(enabled);
    buttons_[2]->SetName(enabled ? kSplitTooltip : kSplitDisabledTooltip);
  }

  // NativeViewHost can only clip once its native view is attached to the
  // widget (before that SetNativeViewCornerRadii() returns false), so this is
  // called after the widget is shown with the WebContents attached.
  void ApplyWebViewCornerRadii() {
    web_view_->holder()->SetNativeViewCornerRadii(
        gfx::RoundedCornersF(kCardRadius));
  }

  void SetFrameColor(SkColor frame_color) {
    dark_ = color_utils::IsDark(frame_color);
    SyncRail();
  }

  bool IsConfirmingClose() const { return confirming_; }
  // Esc with a focused field: Close turns into "Confirm" for 3 s.
  void ShowCloseConfirmation() {
    SetConfirming(true);
    confirm_timer_.Start(FROM_HERE, base::Milliseconds(pm::kConfirmWindowMs),
                         base::BindOnce(&ZanPeekRootView::LapseConfirmation,
                                        base::Unretained(this),
                                        confirm_generation_));
  }
  // A new page in Peek (another document in its main frame, or Peek opened
  // again on a link) asks anew: what was asked of the last one goes at once,
  // its timer with it, and nothing it left behind can touch the new one.
  void ClearCloseConfirmation() {
    confirm_timer_.Stop();
    ++confirm_generation_;
    StopAnimating();
    if (!confirming_ && pill_start_.is_null()) {
      return;
    }
    confirming_ = false;
    pill_start_ = base::TimeTicks();
    buttons_[0]->SetName(kCloseTooltip);
    SyncRail();
  }

  // Lays the side buttons out and gives them their look, from the one layout:
  // on resize, on every step of the Confirm pill and on a change of theme.
  void SyncRail() {
    const pm::Pill pill = pm::ConfirmPill(PillProgress(), label_width_);
    const pm::RailLayout layout = CurrentLayout(pill.extra());
    const SkColor accent = Accent();
    const SkColor fill = color_utils::AlphaBlend(
        dark_ ? SkColorSetRGB(0xE2, 0xE2, 0xE2) : SkColorSetRGB(0x1C, 0x1C, 0x1C),
        accent, 0.96f);
    for (size_t i = 0; i < buttons_.size(); ++i) {
      const pm::IntRect& b = layout.buttons[i];
      buttons_[i]->SetBoundsRect(gfx::Rect(b.x, b.y, b.w, b.h));
      // One the content area is too low for: not drawn, pressed, tabbed to
      // nor read out.
      buttons_[i]->SetVisible(static_cast<int>(i) < layout.shown);
      const bool close = i == 0;
      buttons_[i]->SetLook(fill, accent, close && confirming_,
                           close ? static_cast<int>(std::lround(pill.gap)) : 0,
                           close && pill.label > 0);
    }
  }

  // views::View:
  void Layout(PassKey) override {
    const gfx::Rect card = CardBounds();
    card_->SetBoundsRect(card);
    web_view_->SetBoundsRect(gfx::Rect(card.size()));
    SyncRail();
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
    canvas->DrawRoundRect(CardBounds(), kCardRadius, shadow);
  }

  bool OnMousePressed(const ui::MouseEvent& event) override {
    // Clicking the veil (anywhere but the card and the buttons) dismisses Peek.
    if (!CardBounds().Contains(event.location())) {
      callbacks_.close.Run();
      return true;
    }
    return false;
  }

  bool AcceleratorPressed(const ui::Accelerator& accelerator) override {
    if (accelerator.key_code() == ui::VKEY_ESCAPE) {
      callbacks_.escape.Run();
      return true;
    }
    return views::View::AcceleratorPressed(accelerator);
  }

  void OnThemeChanged() override {
    views::View::OnThemeChanged();
    SyncRail();
  }

  // ui::CompositorAnimationObserver (the Confirm pill's slide):
  void OnAnimationStep(base::TimeTicks timestamp) override {
    SyncRail();
    if (PillProgress(timestamp) == (confirming_ ? 1.0 : 0.0)) {
      StopAnimating();
    }
  }
  void OnCompositingShuttingDown(ui::Compositor* compositor) override {
    StopAnimating();
    pill_start_ = base::TimeTicks();  // no frames: the pill is where it goes
    SyncRail();
  }

 private:
  pm::RailLayout CurrentLayout(double close_extra) const {
    return pm::LayOutRail(width(), height(), room_, close_extra);
  }
  gfx::Rect CardBounds() const {
    const pm::IntRect c = CurrentLayout(0).card;
    return gfx::Rect(c.x, c.y, c.w, c.h);
  }

  SkColor Accent() const {
    const ui::ColorProvider* provider = GetColorProvider();
    return provider ? provider->GetColor(ui::kColorAccent) : SK_ColorBLUE;
  }

  // The pill's eased progress (Zen: CSS `ease` over 200 ms, from wherever it
  // was), now or at `at`.
  double PillProgress(base::TimeTicks at = base::TimeTicks::Now()) const {
    const double target = confirming_ ? 1 : 0;
    if (pill_start_.is_null()) {
      return target;
    }
    const double t = (at - pill_start_).InMillisecondsF() / pm::kConfirmLabelMs;
    return t >= 1 ? target : pill_from_ + (target - pill_from_) * pm::Ease(t);
  }

  void LapseConfirmation(uint64_t generation) {
    if (generation == confirm_generation_) {
      SetConfirming(false);
    }
  }

  void SetConfirming(bool confirming) {
    if (confirming == confirming_) {
      return;
    }
    pill_from_ = PillProgress();
    confirming_ = confirming;
    pill_start_ = base::TimeTicks::Now();
    buttons_[0]->SetName(confirming ? kConfirmLabel : kCloseTooltip);
    ui::Compositor* compositor =
        GetWidget() ? GetWidget()->GetCompositor() : nullptr;
    if (!compositor) {
      pill_start_ = base::TimeTicks();
    } else if (!compositor_) {
      compositor_ = compositor;
      compositor_->AddAnimationObserver(this);
    }
    SyncRail();
  }

  void StopAnimating() {
    if (compositor_) {
      compositor_->RemoveAnimationObserver(this);
      compositor_ = nullptr;
    }
  }

  Callbacks callbacks_;
  const double label_width_;
  // Kept right of the card for the rail and the whole pill, fixed while open.
  const double room_;
  raw_ptr<views::View> card_ = nullptr;
  raw_ptr<views::WebView> web_view_ = nullptr;
  std::array<raw_ptr<ZanPeekRailButton>, 3> buttons_{};
  bool dark_ = false;
  bool confirming_ = false;
  base::OneShotTimer confirm_timer_;
  // Bumped when a new page clears the confirmation: an older lapse is not its.
  uint64_t confirm_generation_ = 0;
  base::TimeTicks pill_start_;
  double pill_from_ = 0;
  raw_ptr<ui::Compositor> compositor_ = nullptr;
};

BEGIN_METADATA(ZanPeekRootView)
END_METADATA

// An opening: the page takes no input till it lands.
struct ZanPeekWidget::Opening {
  uint64_t generation = 0;
  std::optional<content::WebContents::ScopedIgnoreInputEvents> no_input;
};

// A closed Peek's widget and page until the close ends: shown, but silent and
// taking no input.
// (Members in this order so they go root, widget, input lock, page.)
struct ZanPeekWidget::Closing {
  std::unique_ptr<content::WebContents> contents;
  std::optional<content::WebContents::ScopedIgnoreInputEvents> no_input;
  std::unique_ptr<views::Widget> widget;
  raw_ptr<ZanPeekRootView> root = nullptr;
};

// Peek's page now another document in its main frame: a cross-document
// commit however started (a link, a script, Peek opened again, reload,
// back/forward, a cache restore or prerender activation); not a subframe's
// nor a same-document (anchor, pushState) one.
class ZanPeekWidget::PageObserver : public content::WebContentsObserver {
 public:
  PageObserver(content::WebContents* contents, base::RepeatingClosure changed)
      : content::WebContentsObserver(contents), changed_(std::move(changed)) {}

  // content::WebContentsObserver:
  void PrimaryPageChanged(content::Page&) override { changed_.Run(); }

 private:
  base::RepeatingClosure changed_;
};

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
  widget_observations_.RemoveAllObservations();
  CancelOpening();
  FinishClosing(closing_generation_, ClosingEnd::kOwnerGone);
  tab_arming_.reset();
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

  // A close still under way ends before a Peek opens (its layers back first).
  FinishClosing(closing_generation_);
  const bool shown = widget_ != nullptr;
  if (!contents_) {
    contents_ = content::WebContents::Create(
        content::WebContents::CreateParams(profile));
    ++contents_generation_;
    contents_->SetDelegate(this);
    if (web_view_) {
      web_view_->SetWebContents(contents_.get());
    }
    page_observer_ = std::make_unique<PageObserver>(
        contents_.get(),
        base::BindRepeating(&ZanPeekWidget::OnPrimaryPageChanged,
                            base::Unretained(this)));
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
  if (root_view_) {
    root_view_->ClearCloseConfirmation();
  }
  contents_->GetController().LoadURLWithParams(load_params);
  if (!widget_ || !contents_) {
    return false;  // the load closed Peek, or took its page, re-entrantly
  }
  DidOpen(shown);
  return true;
}

void ZanPeekWidget::DidOpen(bool was_shown) {
  ++open_generation_;
  ShowAndFocus();
  if (!widget_ || !contents_) {
    return;  // closed, or its page taken, re-entrantly: nothing to open
  }
  if (!was_shown) {
    BeginOpening();
  }
  NotifyStateChanged();
}

void ZanPeekWidget::BeginOpening() {
  const uint64_t generation = ++landing_generation_;
  opening_ = std::make_unique<Opening>();
  opening_->generation = generation;
  if (contents_) {
    opening_->no_input.emplace(contents_->IgnoreInputEvents(std::nullopt));
  }
  landing_deadline_.Start(
      FROM_HERE, kMotionDeadline,
      base::BindOnce(&ZanPeekWidget::OnLanded, weak_factory_.GetWeakPtr(),
                     generation));
  // Nothing moves yet: it lands at once.
  OnLanded(generation);
}

void ZanPeekWidget::OnLanded(uint64_t generation) {
  if (!opening_ || opening_->generation != generation) {
    return;
  }
  CancelOpening();
}

void ZanPeekWidget::CancelOpening() {
  landing_deadline_.Stop();
  opening_.reset();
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
  ZanPeekRootView::Callbacks callbacks;
  callbacks.close = base::BindRepeating(
      [](base::WeakPtr<ZanPeekWidget> self) {
        if (self) {
          self->RequestClose();
        }
      },
      weak);
  callbacks.open_as_tab = base::BindRepeating(
      [](base::WeakPtr<ZanPeekWidget> self) {
        if (self) {
          self->PromoteToTab();
        }
      },
      weak);
  callbacks.split = base::BindRepeating(
      [](base::WeakPtr<ZanPeekWidget> self) {
        if (self) {
          self->PromoteToSplit();
        }
      },
      weak);
  callbacks.escape = base::BindRepeating(&ZanPeekWidget::OnEscape, weak);
  auto root =
      std::make_unique<ZanPeekRootView>(std::move(web_view), std::move(callbacks));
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
    root_view_->SetFrameColor(
        static_cast<SkColor>(GetFrameColorForBrowser(browser_).value_or(
            SK_ColorWHITE)));
  }
  if (web_view_) {
    web_view_->RequestFocus();
  }
  if (contents_) {
    contents_->Focus();
  }
}

void ZanPeekWidget::OnPrimaryPageChanged() {
  if (root_view_) {
    root_view_->ClearCloseConfirmation();
  }
}

void ZanPeekWidget::OnEscape() {
  // Esc while typing in the page asks once more before discarding Peek.
  if (root_view_ && contents_ && !root_view_->IsConfirmingClose() &&
      contents_->IsFocusedElementEditable()) {
    root_view_->ShowCloseConfirmation();
    return;
  }
  RequestClose();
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

std::unique_ptr<content::WebContents> ZanPeekWidget::TakeContents(
    bool detach_view,
    bool cancel_dialogs) {
  page_observer_.reset();
  if (cancel_dialogs) {
    CancelPageDialogs();
  }
  // Its input back before the page leaves (for a tab, before it is shown).
  CancelOpening();
  if (web_view_ && detach_view) {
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
  return CloseInternal(/*torn_down=*/false);
}

bool ZanPeekWidget::CloseInternal(bool torn_down) {
  if (!widget_ && !contents_) {
    return false;
  }
  if (closing_open_generation_ == open_generation_) {
    return false;  // this Peek's close is under way further up the stack
  }
  // Cancelling the page's dialogs may run their callbacks, which may close
  // Peek or open it again (on another page, or this one taken elsewhere): go
  // on only with the very Peek this began with. Its dialogs are cancelled
  // here only, once.
  views::Widget* const widget = widget_.get();
  const uint64_t generation = open_generation_;
  {
    base::AutoReset<std::optional<uint64_t>> closing(&closing_open_generation_,
                                                     generation);
    CancelPageDialogs();
  }
  if (widget_.get() != widget || open_generation_ != generation) {
    return !IsOpen();
  }
  CancelOpening();
  paint_as_active_lock_.reset();
  if (browser_widget_) {
    widget_observations_.RemoveObservation(browser_widget_);
    browser_widget_ = nullptr;
  }
  FinishClosing(closing_generation_);
  // Discarded now, but shown, silent and untouchable till the close ends (a
  // page already handed to the tab strip is not held: there is none).
  auto closing = std::make_unique<Closing>();
  closing->contents =
      TakeContents(/*detach_view=*/false, /*cancel_dialogs=*/false);
  if (closing->contents) {
    closing->contents->SetAudioMuted(true);
    closing->no_input.emplace(
        closing->contents->IgnoreInputEvents(std::nullopt));
  }
  closing->widget = std::move(widget_);
  closing->root = root_view_;
  if (closing->root) {
    closing->root->ClearCloseConfirmation();
    closing->root->SetCanProcessEventsWithinSubtree(false);
  }
  root_view_ = nullptr;
  web_view_ = nullptr;
  closing_ = std::move(closing);
  const uint64_t closing_generation = ++closing_generation_;
  closing_deadline_.Start(
      FROM_HERE, kMotionDeadline,
      base::BindOnce(&ZanPeekWidget::FinishClosing, weak_factory_.GetWeakPtr(),
                     closing_generation, ClosingEnd::kHide));
  // Nothing moves yet: every close ends here, at once. One torn down
  // natively always will (it never moves), its widget not hidden while it is
  // being destroyed.
  FinishClosing(closing_generation,
                torn_down ? ClosingEnd::kTornDown : ClosingEnd::kHide);
  NotifyStateChanged();
  return true;
}

void ZanPeekWidget::FinishClosing(uint64_t generation, ClosingEnd end) {
  if (!closing_ || generation != closing_generation_) {
    return;
  }
  closing_deadline_.Stop();
  std::unique_ptr<Closing> closing = std::move(closing_);
  if (closing->root) {
    closing->root->ReleaseLayers();
    closing->root->web_view()->SetWebContents(nullptr);
    closing->root = nullptr;
  }
  // Close() may run inside a callback of the very objects being discarded
  // (a button press in the widget, a WebContentsDelegate call such as
  // CloseContents()/HandleKeyboardEvent(), or a widget activation change), so
  // destroy them only after unwinding. Owning them here (instead of
  // DeleteSoon) still destroys them if the message loop stops first.
  if (closing->widget) {
    if (widget_observations_.IsObservingSource(closing->widget.get())) {
      widget_observations_.RemoveObservation(closing->widget.get());
    }
    // Never Hide() a widget being destroyed (macOS OnWindowWillClose,
    // Windows HandleDestroying).
    if (end == ClosingEnd::kHide) {
      closing->widget->Hide();
    }
    pending_widgets_.push_back(std::move(closing->widget));
  }
  // Input back before the page goes (it stays muted: it is discarded).
  closing->no_input.reset();
  if (closing->contents) {
    pending_contents_.push_back(std::move(closing->contents));
  }
  if (end != ClosingEnd::kOwnerGone) {
    PostDeletePending();  // (the owner's destructor deletes them itself)
  }
}

void ZanPeekWidget::PostDeletePending() {
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(&ZanPeekWidget::DeletePending,
                                weak_factory_.GetWeakPtr()));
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
  if (closing_ && widget == closing_->widget.get()) {
    // Torn down natively while closing: the close ends now.
    FinishClosing(closing_generation_, ClosingEnd::kTornDown);
    return;
  }
  if (widget == widget_.get()) {
    // The Peek window closed natively: Peek ends at once, never hidden nor
    // moved while its widget is destroyed.
    CloseInternal(/*torn_down=*/true);
  } else if (widget == browser_widget_) {
    Close();  // the browser window is closing: Peek goes with it
  }
}

}  // namespace zan
