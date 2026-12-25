#include "chrome/browser/ui/zan/zan_peek_widget.h"

#include <algorithm>
#include <array>
#include <cmath>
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
#include "chrome/app/vector_icons/vector_icons.h"
#include "chrome/browser/file_select_helper.h"
#include "chrome/browser/media/webrtc/media_capture_devices_dispatcher.h"
#include "chrome/browser/picture_in_picture/picture_in_picture_window_manager.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_tabstrip.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/navigator/browser_navigator.h"
#include "chrome/browser/ui/navigator/browser_navigator_params.h"
#include "chrome/browser/ui/tabs/split_tab_metrics.h"
#include "chrome/browser/ui/tabs/tab_enums.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/tabs/tab_strip_model_delegate.h"
#include "chrome/browser/ui/views/frame/shadow_frame_view.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_peek_backdrop.h"
#include "chrome/browser/ui/zan/zan_peek_entry_points.h"
#include "chrome/browser/ui/zan/zan_peek_motion_policy.h"
#include "chrome/browser/ui/zan/zan_peek_policy.h"
#include "chrome/browser/ui/zan/zan_peek_rail_policy.h"
#include "chrome/browser/ui/zan/zan_peek_rail_widget.h"
#include "chrome/browser/ui/zan/zan_standalone_web_contents_host.h"
#include "chrome/browser/ui/zan/zan_toast_widget.h"
#include "chrome/common/pref_names.h"
#include "components/input/native_web_keyboard_event.h"
#include "components/javascript_dialogs/app_modal_dialog_manager.h"
#include "components/prefs/pref_service.h"
#include "components/split_tabs/split_tab_id.h"
#include "components/split_tabs/split_tab_visual_data.h"
#include "components/vector_icons/vector_icons.h"
#include "components/zoom/page_zoom.h"
#include "content/public/browser/file_select_listener.h"
#include "content/public/browser/keyboard_event_processing_result.h"
#include "content/public/browser/media_stream_request.h"
#include "content/public/browser/invalidate_type.h"
#include "content/public/browser/javascript_dialog_manager.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/page_navigator.h"
#include "content/public/browser/reload_type.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/visibility.h"
#include "content/public/browser/weak_document_ptr.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "content/public/common/page_zoom.h"
#include "content/public/common/referrer.h"
#include "third_party/blink/public/common/input/web_input_event.h"
#include "third_party/blink/public/mojom/frame/fullscreen.mojom.h"
#include "third_party/blink/public/mojom/mediastream/media_stream.mojom.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/accessibility/ax_action_data.h"
#include "ui/accessibility/ax_enums.mojom.h"
#include "ui/base/accelerators/accelerator.h"
#include "ui/base/accelerators/accelerator_manager.h"
#include "ui/base/clipboard/clipboard.h"
#include "ui/base/clipboard/scoped_clipboard_writer.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/base/models/image_model.h"
#include "ui/base/page_transition_types.h"
#include "ui/base/window_open_disposition.h"
#include "ui/color/color_id.h"
#include "ui/color/color_provider.h"
#include "ui/compositor/compositor.h"
#include "ui/compositor/compositor_animation_observer.h"
#include "ui/compositor/layer.h"
#include "ui/compositor/layer_observer.h"
#include "ui/compositor/layer_solid_color.h"
#include "ui/content_accelerators/accelerator_util.h"
#include "ui/events/event.h"
#include "ui/events/event_constants.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/gfx/animation/animation.h"
#include "ui/gfx/color_utils.h"
#include "ui/gfx/geometry/insets.h"
#include "ui/gfx/geometry/rounded_corners_f.h"
#include "ui/gfx/geometry/transform.h"
#include "ui/gfx/geometry/transform_util.h"
#include "ui/views/accessibility/view_accessibility.h"
#include "ui/views/animation/ink_drop.h"
#include "ui/views/animation/ink_drop_host.h"
#include "ui/views/background.h"
#include "ui/views/border.h"
#include "ui/views/controls/button/label_button.h"
#include "ui/views/controls/highlight_path_generator.h"
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/controls/webview/webview.h"
#include "ui/views/focus/focus_manager.h"
#include "ui/views/view.h"
#include "ui/views/view_tracker.h"
#include "ui/views/view_utils.h"
#include "url/gurl.h"
#include "url/origin.h"
#include "url/url_constants.h"

namespace zan {

#if BUILDFLAG(IS_MAC)
void InstallPeekMacCommands(views::Widget* widget);
#endif

namespace {

namespace pm = peek_motion;

constexpr float kCardRadius = 12;
constexpr base::TimeDelta kDeactivationSettleDelay = base::Milliseconds(120);
// The longest an opening or a close may take before it ends by itself (no
// frame ever drawing its motion, the compositor gone).
constexpr base::TimeDelta kMotionDeadline = base::Milliseconds(1000);
// The longest an opening waits for its window to be on screen.
constexpr base::TimeDelta kShownDeadline = base::Milliseconds(250);
constexpr char16_t kCloseTooltip[] = u"Close Peek (Esc)";
constexpr char16_t kOpenAsTabTooltip[] = u"Open this page as a tab";
constexpr char16_t kSplitTooltip[] = u"Open next to the current tab in Split View";
// shell_ui PEEK_* flags of a rail button's state.
constexpr int kRailHover = 1, kRailPress = 2, kRailFocus = 4, kRailOff = 8;

// Whether `view` and all it is in take events.
bool TakesEvents(const views::View* view) {
  for (; view; view = view->parent()) {
    if (!view->GetCanProcessEventsWithinSubtree()) {
      return false;
    }
  }
  return true;
}

// Every live Peek (one per browser window), for the entry points that start
// from a WebContents.
std::vector<ZanPeekWidget*>& PeekRegistry() {
  static base::NoDestructor<std::vector<ZanPeekWidget*>> registry;
  return *registry;
}

double Ms(base::TimeTicks t) {
  return (t - base::TimeTicks()).InMillisecondsF();
}

// The transform that moves a layer whose top-left is at `origin` (the Peek
// widget's coordinates) with the card from `card` to `frame`.
gfx::Transform CardTransform(const pm::Frame& motion, const gfx::Point& origin) {
  gfx::Transform t;
  const auto& frame = motion.card;
  t.Translate(static_cast<float>(frame.x - origin.x()),
              static_cast<float>(frame.y - origin.y()));
  t.Scale(static_cast<float>(frame.scale), static_cast<float>(frame.scale));
  return t;
}

// The one layer Peek moves for a page: its WebView's own (ContentsWebView's
// opaque backing, under which its NativeViewHost and the page lie, so the
// page and what is behind it move and fade as one), else its NativeViewHost's
// (under which the page's own layer is parented on macOS by
// WebContentsViewMac and on Aura by NativeViewHostAura). Never the page's own
// layer too: it would move twice.
ui::Layer* PageLayer(views::WebView* web_view) {
  if (!web_view) {
    return nullptr;
  }
  return web_view->layer() ? web_view->layer() : web_view->holder()->layer();
}

views::WebView* FindWebView(views::View* view, content::WebContents* contents) {
  if (auto* web_view = views::AsViewClass<views::WebView>(view);
      web_view && web_view->web_contents() == contents) {
    return web_view;
  }
  for (views::View* child : view->children()) {
    if (views::WebView* found = FindWebView(child, contents)) {
      return found;
    }
  }
  return nullptr;
}

}  // namespace

// Only a page already handed to a tab or split receives a promotion effect.
class PeekLayerTouch : public ui::LayerObserver {
 public:
  explicit PeekLayerTouch(ui::Layer* layer)
      : layer_(layer),
        transform_(layer->transform()),
        opacity_(layer->opacity()) {
    layer_->AddObserver(this);
  }
  PeekLayerTouch(const PeekLayerTouch&) = delete;
  PeekLayerTouch& operator=(const PeekLayerTouch&) = delete;
  ~PeekLayerTouch() override {
    if (layer_) {
      layer_->RemoveObserver(this);
      layer_->SetTransform(transform_);
      layer_->SetOpacity(opacity_);
    }
  }

  // Scaled about its middle and faded (from what it was found as, never from
  // what was set last).
  void Set(double scale, double opacity) {
    if (!layer_) {
      return;
    }
    const gfx::Size size = layer_->bounds().size();
    layer_->SetTransform(
        transform_ * gfx::TransformAboutPivot(
                         gfx::PointF(size.width() / 2.0f, size.height() / 2.0f),
                         gfx::Transform::MakeScale(static_cast<float>(scale))));
    layer_->SetOpacity(opacity_ * static_cast<float>(opacity));
  }

  // ui::LayerObserver:
  void LayerDestroyed(ui::Layer* layer) override { layer_ = nullptr; }

 private:
  raw_ptr<ui::Layer> layer_;
  const gfx::Transform transform_;
  const float opacity_;
};

// Compositor-driven card and backdrop. Callbacks may synchronously destroy us.
class PeekMotion : public ui::CompositorAnimationObserver {
 public:
  struct Callbacks {
    base::RepeatingCallback<void(const pm::Frame&)> apply;
    base::RepeatingClosure landed;    // the card reached its place: once
    base::RepeatingClosure finished;  // the close ended: once
  };

  PeekMotion(const pm::Rect& panel, Callbacks callbacks)
      : motion_(panel.w, panel.h),
        panel_(panel),
        callbacks_(std::move(callbacks)) {}
  PeekMotion(const PeekMotion&) = delete;
  PeekMotion& operator=(const PeekMotion&) = delete;
  ~PeekMotion() override { Stop(); }

  // Asked to open: nothing moves till StartArc(); with reduced motion the
  // card is in place at once.
  void BeginOpen(ui::Compositor* compositor, bool reduced) {
    if (reduced) {
      motion_.StartArc(-1e6, Final());
    }
    Run(compositor);
  }
  void StartArc(ui::Compositor* compositor, const pm::Rect& origin) {
    if (motion_.started()) {
      return;
    }
    last_step_ = RealMs();
    motion_.StartArc(NowMs(), origin);
    Run(compositor);
  }
  // Moves back on `compositor`; false when it cannot (none, or nothing shown
  // yet): the caller ends the close at once.
  bool BeginClose(ui::Compositor* compositor) {
    if (!compositor || !motion_.started() || motion_.closing()) {
      return false;
    }
    motion_.BeginClose(NowMs());
    base::WeakPtr<PeekMotion> self = weak_factory_.GetWeakPtr();
    Run(compositor);
    return self && !finished_;
  }
  void Resize(ui::Compositor* compositor, const pm::Rect& panel) {
    panel_ = panel;
    motion_.Resize(NowMs(), panel.w, panel.h);
    Run(compositor);
  }
  // Ends any motion now: an opening (even one not started) lands, a close
  // ends.
  void Settle() {
    Stop();
    if (!motion_.started()) {
      motion_.StartArc(-1e6, Final());
    } else {
      motion_.Resize(NowMs(), panel_.w, panel_.h);
    }
    pm::Frame frame;
    Step(NowMs(), &frame);
  }
  pm::Frame Current() const { return motion_.At(NowMs()); }
  bool landed() const { return landed_; }
  bool closing() const { return motion_.closing(); }

  // ui::CompositorAnimationObserver:
  void OnAnimationStep(base::TimeTicks timestamp) override {
    const double real = Ms(timestamp);
    if (last_step_) {
      lag_ += (std::max)(0.0, real - *last_step_ - pm::kMaxStepMs);
    }
    last_step_ = (std::max)(real, last_step_.value_or(real));
    pm::Frame frame;
    if (Step(real - lag_, &frame) && frame.settled) {
      Stop();
    }
  }
  void OnCompositingShuttingDown(ui::Compositor* compositor) override {
    Settle();
  }

 private:
  static double RealMs() { return Ms(base::TimeTicks::Now()); }
  // The motion's clock: real time less what late frames took, and never past
  // where the next frame may take it.
  double NowMs() const {
    const double real = RealMs();
    return (last_step_ ? (std::min)(real, *last_step_ + pm::kMaxStepMs) : real) -
           lag_;
  }
  pm::Rect Final() const { return pm::FinalCard(panel_.w, panel_.h); }

  // Steps now, then on `compositor` every frame till it settles; with no
  // compositor, settles at once.
  void Run(ui::Compositor* compositor) {
    pm::Frame frame;
    if (!Step(NowMs(), &frame)) {
      return;  // destroyed by a callback
    }
    if (frame.settled) {
      Stop();
      return;
    }
    if (!compositor) {
      Settle();
      return;
    }
    if (compositor_ != compositor) {
      Stop();
      compositor_ = compositor;
      compositor_->AddAnimationObserver(this);
      last_step_ = RealMs();
    }
  }
  void Stop() {
    last_step_.reset();
    if (compositor_) {
      compositor_->RemoveAnimationObserver(this);
      compositor_ = nullptr;
    }
  }
  // One frame at `now` into `frame`; false when a callback destroyed this.
  bool Step(double now, pm::Frame* frame) {
    *frame = motion_.At(now);
    base::WeakPtr<PeekMotion> self = weak_factory_.GetWeakPtr();
    callbacks_.apply.Run(*frame);
    if (!self) {
      return false;
    }
    if (!motion_.closing() && frame->at_rest && !landed_) {
      landed_ = true;
      if (frame->settled) {
        Stop();
      }
      callbacks_.landed.Run();
      if (!self) {
        return false;
      }
    }
    if (frame->finished && !finished_) {
      finished_ = true;
      Stop();
      callbacks_.finished.Run();
      if (!self) {
        return false;
      }
    }
    return true;
  }

  pm::Motion motion_;
  pm::Rect panel_;
  Callbacks callbacks_;
  raw_ptr<ui::Compositor> compositor_ = nullptr;
  std::optional<double> last_step_;  // while stepping, in real time
  double lag_ = 0;
  bool landed_ = false;
  bool finished_ = false;
  base::WeakPtrFactory<PeekMotion> weak_factory_{this};
};

// What Peek's floating rail buttons are drawn as, for each of them.
class PeekRailHost {
 public:
  virtual const PeekRailMode& RailMode() const = 0;
  // Whether Invar's surface still draws them.
  virtual bool RailDrawing() const = 0;
  // A button's state changed: the rail syncs what it shows.
  virtual void RailChanged() = 0;
  // (gone before the views in it, as it goes: none of them calls it then)
  base::WeakPtr<PeekRailHost> GetRailWeakPtr() {
    return rail_weak_factory_.GetWeakPtr();
  }

 protected:
  virtual ~PeekRailHost() = default;

 private:
  base::WeakPtrFactory<PeekRailHost> rail_weak_factory_{this};
};

// A floating action button (Close, Open as Tab, Split View). Drawn by Invar
// (ZanPeekRailWidget), it is a transparent stand-in taking the pointer, the
// keyboard and accessibility, and tells what it is doing; else a stock dark
// translucent circle with a 1pt light hairline rim and crisp white glyph. A
// press acts only as PeekGesture says: on what showed all along.
class ZanPeekRailButton : public views::LabelButton {
  METADATA_HEADER(ZanPeekRailButton, views::LabelButton)

 public:
  ZanPeekRailButton(PressedCallback callback,
                    const gfx::VectorIcon& icon,
                    std::u16string_view name,
                    base::WeakPtr<PeekRailHost> rail)
      : views::LabelButton(std::move(callback)),
        icon_(icon),
        rail_(std::move(rail)) {
    SetName(name);
    SetBorder(views::CreateEmptyBorder(
        gfx::Insets((pm::kRailButtonSize - pm::kRailIconSize) / 2)));
    views::InstallPillHighlightPathGenerator(this);
  }

  void SetName(std::u16string_view name) {
    SetTooltipText(std::u16string(name));
    GetViewAccessibility().SetName(std::u16string(name));
  }

  // Invar draws it: nothing of its own shows, focus ring and ink drop included.
  void SetTransparent() {
    if (transparent_) {
      return;
    }
    transparent_ = true;
    look_.reset();
    SetImageModel(STATE_NORMAL, ui::ImageModel());
    SetImageModel(STATE_DISABLED, ui::ImageModel());
    SetBackground(nullptr);
    SetBorder(views::CreateEmptyBorder(
        gfx::Insets((pm::kRailButtonSize - pm::kRailIconSize) / 2)));
    SetInstallFocusRingOnFocus(false);
    if (auto* ink_drop = views::InkDrop::Get(this)) {
      ink_drop->SetMode(views::InkDropHost::InkDropMode::OFF);
    }
  }

  // What it is doing, as Invar draws it.
  int flags() const {
    const ButtonState state = GetState();
    return (state == STATE_HOVERED ? kRailHover : 0) |
           (state == STATE_PRESSED ? kRailPress | kRailHover : 0) |
           (HasFocus() ? kRailFocus : 0) | (GetEnabled() ? 0 : kRailOff);
  }

  void CancelGesture() { gesture_.Cancel(); }

  // views::Button:
  void StateChanged(ButtonState old_state) override {
    views::LabelButton::StateChanged(old_state);
    Changed();
  }
  void OnFocus() override {
    views::LabelButton::OnFocus();
    Changed();
  }
  void OnBlur() override {
    gesture_.Cancel();
    views::LabelButton::OnBlur();
    Changed();
  }
  bool OnMousePressed(const ui::MouseEvent& event) override {
    Begin(PeekGesture::Source::kPointer, 0);
    return views::LabelButton::OnMousePressed(event);
  }
  void OnMouseCaptureLost() override {
    gesture_.Cancel();
    views::LabelButton::OnMouseCaptureLost();
  }
  void OnGestureEvent(ui::GestureEvent* event) override {
    if (event->type() == ui::EventType::kGestureTapDown) {
      Begin(PeekGesture::Source::kTouch, 0);
    } else if (event->type() == ui::EventType::kGestureTapCancel ||
               event->type() == ui::EventType::kGestureEnd) {
      gesture_.Cancel();
    }
    views::LabelButton::OnGestureEvent(event);
  }
  bool OnKeyPressed(const ui::KeyEvent& event) override {
    if (GetKeyClickActionForEvent(event) != KeyClickAction::kNone) {
      if (event.is_repeat()) {
        return true;  // one action per press
      }
      Begin(PeekGesture::Source::kKey, event.key_code());
    }
    return views::LabelButton::OnKeyPressed(event);
  }
  void OnClickCanceled(const ui::Event& event) override {
    gesture_.Cancel();
    views::LabelButton::OnClickCanceled(event);
  }
  void VisibilityChanged(views::View* starting_from, bool is_visible) override {
    gesture_.Cancel();
    views::LabelButton::VisibilityChanged(starting_from, is_visible);
  }
  void OnEnabledChanged() override {
    gesture_.Cancel();
    views::LabelButton::OnEnabledChanged();
  }
  void NotifyClick(const ui::Event& event) override {
    // A synthesized click (views' own) is no gesture: refused, leaving a real
    // press under way armed.
    if (event.flags() & ui::EF_IS_SYNTHESIZED) {
      return;
    }
    const PeekGesture::Source source =
        event.IsKeyEvent()       ? PeekGesture::Source::kKey
        : event.IsGestureEvent() ? PeekGesture::Source::kTouch
                                 : PeekGesture::Source::kPointer;
    const int key = event.IsKeyEvent() ? event.AsKeyEvent()->key_code() : 0;
    Changed();
    if (rail_ && gesture_.Acts(source, key, rail_->RailMode(),
                               rail_->RailDrawing(),
                               GetVisible() && GetEnabled())) {
      views::LabelButton::NotifyClick(event);
    }
  }
  // A screen reader's default action: taken here, once (never views' press
  // and release of it), whether Invar draws the button or not.
  bool HandleAccessibleAction(const ui::AXActionData& action_data) override {
    if (action_data.action != ax::mojom::Action::kDoDefault) {
      return views::LabelButton::HandleAccessibleAction(action_data);
    }
    gesture_.Cancel();
    if (AccessibleDefaultActs(TakesEvents(this), IsDrawn(),
                              !size().IsEmpty(),
                              GetEnabledInViewsSubtree())) {
      views::LabelButton::NotifyClick(ui::KeyEvent(
          ui::EventType::kKeyPressed, ui::VKEY_SPACE, ui::EF_NONE));
    }
    return true;
  }

  void SetLook(SkColor fill, SkColor rim, SkColor ink) {
    // (every frame of a motion asks: only a change is made)
    const Look look{fill, rim, ink};
    if (look_ == look) {
      return;
    }
    look_ = look;
    if (transparent_) {
      transparent_ = false;
      SetInstallFocusRingOnFocus(true);
      if (auto* ink_drop = views::InkDrop::Get(this)) {
        ink_drop->SetMode(views::InkDropHost::InkDropMode::ON);
      }
    }
    SetImageModel(STATE_NORMAL, ui::ImageModel::FromVectorIcon(
                                    *icon_, ink, pm::kRailIconSize));
    SetImageModel(STATE_DISABLED,
                  ui::ImageModel::FromVectorIcon(
                      *icon_, SkColorSetA(ink, 0x66), pm::kRailIconSize));
    SetBackground(views::CreateRoundedRectBackground(
        fill, pm::kRailButtonSize / 2.0f));
    SetBorder(views::CreatePaddedBorder(
        views::CreateRoundedRectBorder(1, pm::kRailButtonSize / 2.0f, rim),
        gfx::Insets((pm::kRailButtonSize - pm::kRailIconSize) / 2 - 1)));
  }

 private:
  struct Look {
    SkColor fill, rim, ink;
    bool operator==(const Look&) const = default;
  };

  // A gesture begun on a button that can be pressed now: laid out, enabled,
  // of the Peek shown now.
  void Begin(PeekGesture::Source source, int key) {
    Changed();
    if (!rail_) {
      gesture_.Cancel();
      return;
    }
    gesture_.Begin(source, key, rail_->RailMode(), rail_->RailDrawing(),
                   GetVisible() && GetEnabled() && IsDrawn() &&
                       TakesEvents(this));
  }
  void Changed() {
    if (rail_) {
      rail_->RailChanged();
    }
  }

  raw_ref<const gfx::VectorIcon> icon_;
  base::WeakPtr<PeekRailHost> rail_;
  std::optional<Look> look_;
  bool transparent_ = false;
  PeekGesture gesture_;
};

BEGIN_METADATA(ZanPeekRailButton)
END_METADATA

// Floating action hit targets and the popup share physical coordinates in both
// writing directions. Only the card and the pages behind animate.
class ZanPeekRootView : public views::View, public PeekRailHost {
  METADATA_HEADER(ZanPeekRootView, views::View)

 public:
  struct Callbacks {
    base::RepeatingClosure close, open_as_tab, split;
    base::RepeatingClosure landed;  // the card reached its place
    // The motion back of the close with this generation ended.
    base::RepeatingCallback<void(uint64_t)> closed;
  };

  ZanPeekRootView(std::unique_ptr<views::WebView> web_view, Callbacks callbacks)
      : callbacks_(std::move(callbacks)) {
    SetMirrored(false);
    SetFocusBehavior(FocusBehavior::ALWAYS);
    GetViewAccessibility().SetRole(ax::mojom::Role::kDialog);
    SetTitle({});
    // Unseen, but never fully clear: a window drawn in software on Windows
    // lets clicks through where it is, and a click beside the card is Peek's.
    hit_area_ = AddChildView(std::make_unique<views::View>());
    hit_area_->SetPaintToLayer(ui::LAYER_SOLID_COLOR);
    hit_area_->layer()->AsSolidColor()->SetColor(
        SkColor4f{0, 0, 0, 1 / 255.0f});
    hit_area_->layer()->SetFillsBoundsOpaquely(false);
    hit_area_->SetCanProcessEventsWithinSubtree(false);
    card_ = AddChildView(std::make_unique<views::View>());
    card_->SetPaintToLayer(ui::LAYER_NOT_DRAWN);
    card_->layer()->SetOpacity(0);  // nothing shows before the card moves
    content_ = card_->AddChildView(std::make_unique<views::View>());
    card_->SetMirrored(false);
    shadow_ = content_->AddChildView(std::make_unique<ShadowFrameView>(
        16, ShadowFrameView::ShadowAlpha{0.12, 0.08, 0.25, 0.18}));
    shadow_->GetViewAccessibility().SetIsInvisible(true);
    shadow_->GetViewAccessibility().SetIsIgnored(true);
    shadow_->SetShadowCornerRadius(static_cast<int>(kCardRadius));
    shadow_->SetShadowVisible(true);  // (no shadow is made before)
    // The page may not have a frame yet. Only the page fades in over the
    // opaque card. On close the whole stack fades out as one.
    backing_ = content_->AddChildView(std::make_unique<views::View>());
    backing_->SetPaintToLayer(ui::LAYER_SOLID_COLOR);
    backing_->layer()->SetRoundedCornerRadius(gfx::RoundedCornersF(kCardRadius));
    web_view_ = content_->AddChildView(std::move(web_view));
    web_view_->SetPaintToLayer();
    web_view_->layer()->SetFillsBoundsOpaquely(false);
    web_view_->layer()->SetRoundedCornerRadius(
        gfx::RoundedCornersF(kCardRadius));
    outline_ = card_->AddChildView(std::make_unique<views::View>());
    outline_->SetCanProcessEventsWithinSubtree(false);
    outline_->SetPaintToLayer();
    outline_->layer()->SetFillsBoundsOpaquely(false);
    const std::array<std::u16string_view, pm::kCount> names = {
        kCloseTooltip, kOpenAsTabTooltip, kSplitTooltip};
    const std::array<base::RepeatingClosure, pm::kCount> presses = {
        callbacks_.close, callbacks_.open_as_tab, callbacks_.split};
    const std::array<const gfx::VectorIcon*, pm::kCount> icons = {
        &vector_icons::kCloseIcon, &kOpenInFullIcon, &kSplitSceneIcon};
    for (size_t i = 0; i < buttons_.size(); ++i) {
      buttons_[i] = AddChildView(std::make_unique<ZanPeekRailButton>(
          presses[i], *icons[i], names[i], GetRailWeakPtr()));
      buttons_[i]->SetVisible(false);
      buttons_[i]->SetCanProcessEventsWithinSubtree(false);
    }
  }
  ZanPeekRootView(const ZanPeekRootView&) = delete;
  ZanPeekRootView& operator=(const ZanPeekRootView&) = delete;
  ~ZanPeekRootView() override {
    motion_.reset();
    ReleaseRail();
  }

  views::WebView* web_view() { return web_view_; }
  bool landed() const { return !motion_ || motion_->landed(); }
  bool can_animate_close() const { return motion_ && !motion_->closing(); }

  // The pages behind as they were, at once.
  void ReleasePages() { backdrop_.reset(); }

  void ReleaseLayers() {
    motion_.reset();
    ReleasePages();
    ReleaseRail();
  }

  // The view of the pages behind, which recede while Peek is up.
  void SetPages(views::View* pages) { pages_.SetView(pages); }

  void BeginOpen(bool reduced) {
    motion_size_ = size();
    backdrop_ = std::make_unique<ZanPeekBackdrop>(pages_.view());
    PeekMotion::Callbacks callbacks;
    callbacks.apply = base::BindRepeating(&ZanPeekRootView::ApplyFrame,
                                          base::Unretained(this));
    callbacks.landed = base::BindRepeating(&ZanPeekRootView::OnMotionLanded,
                                           base::Unretained(this));
    callbacks.finished = base::BindRepeating(
        &ZanPeekRootView::OnMotionFinished, base::Unretained(this));
    motion_ = std::make_unique<PeekMotion>(Panel(), std::move(callbacks));
    motion_->BeginOpen(Compositor(), reduced);
  }

  // Hides the Invar rail popup immediately without tearing down its lease yet.
  void HideRail() {
    if (rail_) {
      rail_->Hide();
    }
  }

  // The card expands from a uniform scale centered at `anchor`, once its
  // window is on screen: macOS keeps a new window invisible till its first
  // frame is drawn, and most of the way would be over by then.
  void StartArc(std::optional<gfx::Point> anchor) {
    if (!motion_ || motion_->landed()) {
      return;
    }
    anchor_ = anchor;
    ui::Compositor* const compositor = Compositor();
    if (!compositor) {
      OnShown();
      return;
    }
    shown_deadline_.Start(FROM_HERE, kShownDeadline,
                          base::BindOnce(&ZanPeekRootView::OnShown,
                                         base::Unretained(this)));
    compositor->RequestSuccessfulPresentationTimeForNextFrame(
        base::BindOnce(&ZanPeekRootView::OnFirstFrame,
                       weak_factory_.GetWeakPtr()));
    compositor->ScheduleFullRedraw();
  }
  void OnFirstFrame(const viz::FrameTimingDetails&) { OnShown(); }
  void OnShown() {
    shown_deadline_.Stop();
    if (!motion_) {
      return;
    }
    const std::optional<gfx::Point>& anchor = anchor_;
    const pm::Rect origin = pm::UniformOrigin(
        Final(), anchor ? anchor->x() : 0.0, anchor ? anchor->y() : 0.0,
        anchor.has_value());
    motion_->StartArc(Compositor(), origin);
  }

  // Moves back for the close with `generation`; false when it cannot (the
  // caller ends the close at once).
  bool BeginClose(uint64_t generation) {
    close_generation_ = generation;
    HideRail();
    return motion_ && motion_->BeginClose(Compositor());
  }

  // Ends any motion now (an opening lands, a close ends).
  void Settle() {
    if (motion_) {
      motion_->Settle();
    }
  }

  // The page title names the dialog.
  void SetTitle(std::u16string_view title) {
    GetViewAccessibility().SetName(title.empty() ? std::u16string(u"Peek")
                                                 : std::u16string(title));
  }

  void SetSplitEnabled(bool split_enabled) {
    split_enabled_ = split_enabled;
    buttons_[pm::kSplit]->SetEnabled(split_enabled);
    SyncRail();
  }

  // NativeViewHost can only clip once its native view is attached to the
  // widget (before that SetNativeViewCornerRadii() returns false), so this is
  // called after the widget is shown with the WebContents attached.
  void ApplyWebViewCornerRadii() {
    web_view_->holder()->SetNativeViewCornerRadii(
        gfx::RoundedCornersF(kCardRadius));
  }

  // Shown: the floating rail buttons are drawn by Invar where the loaded
  // library can (stock till its first frame is presented; stock again, till
  // Peek hides, once its surface is lost).
  void SetFrameColor(SkColor frame_color) {
    dark_ = color_utils::IsDark(frame_color);
    UpdateCardColor();
    if (!rail_ && mode_.ShouldAttach() && GetWidget() &&
        ZanPeekRailWidget::IsAvailable()) {
      rail_ = std::make_unique<ZanPeekRailWidget>(
          GetWidget(),
          base::BindOnce(&ZanPeekRootView::SyncRailNow,
                         weak_factory_.GetWeakPtr()),
          base::BindRepeating(&ZanPeekRootView::OnRailDrawn,
                              weak_factory_.GetWeakPtr()));
      if (rail_->Attach()) {
        mode_.OnAttached();
        // Its view can go or move while the popup stays: looked at on every
        // sync and every press, and once a second meanwhile.
        rail_watch_.Start(FROM_HERE, base::Seconds(1),
                          base::BindRepeating(&ZanPeekRootView::WatchRail,
                                              base::Unretained(this)));
      } else {
        rail_.reset();
      }
    }
    SyncRail();
  }

  // PeekRailHost:
  const PeekRailMode& RailMode() const override { return mode_; }
  bool RailDrawing() const override { return rail_ && rail_->drawing(); }
  void RailChanged() override {
    if (buttons_.back()) {  // (all made)
      SyncRail();
    }
  }

  void CancelButtonGestures() {
    for (ZanPeekRailButton* button : buttons_) {
      button->CancelGesture();
    }
  }

  void SyncRail() {
    SyncRail(motion_ ? motion_->Current() : AwaitingFrame());
  }
  void SyncRail(const pm::Frame& frame) {
    const pm::RailLayout layout = CurrentLayout();
    const bool active = frame.at_rest && !close_generation_;
    const bool present = active && layout.shown > 0;
    bool lost = false;
    if (rail_ && rail_->remote())
      mode_.SetRemotePresented(rail_->remote_presented());
    const bool invar = mode_.Sync(RailDrawing(), &lost, present);
    if (lost) {
      OnRailLost();
    }
    const SkColor fill = dark_ ? SkColorSetARGB(0xE0, 0x28, 0x28, 0x2C)
                               : SkColorSetARGB(0xD6, 0x1A, 0x1A, 0x1E);
    const SkColor rim = dark_ ? SkColorSetARGB(0x24, 0xFF, 0xFF, 0xFF)
                              : SkColorSetARGB(0x1A, 0xFF, 0xFF, 0xFF);
    const SkColor ink = dark_ ? SkColorSetRGB(0xF5, 0xF5, 0xF7)
                              : SkColorSetARGB(0xF5, 0xFF, 0xFF, 0xFF);
    for (size_t i = 0; i < buttons_.size(); ++i) {
      const pm::IntRect& b = layout.buttons[i];
      const bool visible = active && b.w > 0;
      buttons_[i]->SetBoundsRect(gfx::Rect(b.x, b.y, b.w, b.h));
      buttons_[i]->SetVisible(visible);
      buttons_[i]->SetCanProcessEventsWithinSubtree(visible);
      if (invar) {
        buttons_[i]->SetTransparent();
      } else {
        buttons_[i]->SetLook(fill, rim, ink);
      }
    }
    if (rail_ && GetWidget() && !mode_.lost()) {
      if (!present) {
        rail_->Hide();
        return;
      }
      PushRail(layout);
      rail_->SetOpacity(invar ? 1.0f : 0.0f);
    }
  }

  // views::View:
  void Layout(PassKey) override {
    const gfx::Rect card = CardBounds();
    hit_area_->SetBoundsRect(GetLocalBounds());
    card_->SetBoundsRect(card);
    content_->SetBoundsRect(gfx::Rect(card.size()));
    shadow_->SetBoundsRect(gfx::Rect(card.size()));
    backing_->SetBoundsRect(gfx::Rect(card.size()));
    outline_->SetBoundsRect(gfx::Rect(card.size()));
    web_view_->SetBoundsRect(gfx::Rect(card.size()));
    if (motion_ && size() != motion_size_) {
      // A motion under way settles at the new size; a later close starts
      // from the new card.
      motion_size_ = size();
      motion_->Resize(Compositor(), Panel());
      return;
    }
    ApplyFrame(motion_ ? motion_->Current() : AwaitingFrame());
  }

  bool OnMousePressed(const ui::MouseEvent& event) override {
    // Clicking the backdrop (anywhere but the card and the buttons) dismisses
    // Peek.
    if (!CardBounds().Contains(event.location())) {
      callbacks_.close.Run();
      return true;
    }
    return false;
  }

  void OnThemeChanged() override {
    views::View::OnThemeChanged();
    UpdateCardColor();
    SyncRail();
  }

 private:
  pm::Rect Panel() const {
    return {0, 0, static_cast<double>(width()), static_cast<double>(height())};
  }
  pm::Rect Final() const { return pm::FinalCard(width(), height()); }
  ui::Compositor* Compositor() {
    return GetWidget() ? GetWidget()->GetCompositor() : nullptr;
  }
  // Before any motion (shown, its opening not begun yet), and after it went:
  // nothing of the card nor its buttons shows or takes input.
  pm::Frame AwaitingFrame() const {
    pm::Frame frame;
    const pm::Rect card = Final();
    frame.card = {card.x, card.y, 1};
    return frame;
  }

  // One frame of the motion on the card and the floating rail buttons.
  void ApplyFrame(const pm::Frame& frame) {
    if (backdrop_) {
      backdrop_->Set(frame.backdrop, GetBoundsInScreen().CenterPoint());
    }
    card_->SetTransform(CardTransform(frame, card_->origin()));
    card_->layer()->SetOpacity(static_cast<float>(frame.card_opacity));
    web_view_->layer()->SetOpacity(static_cast<float>(frame.content_opacity));
    SyncRail(frame);
  }
  // Stock controls appear once at rest. The popup only draws at rest, after
  // presenting its first frame for this lease.
  void PushRail(const pm::RailLayout& layout) {
    const auto& s = layout.rail_surface;
    rail_->SetBoundsInScreen(
        gfx::Rect(s.x, s.y, s.w, s.h) +
        GetWidget()->GetWindowBoundsInScreen().OffsetFromOrigin());
    base::DictValue state;
    state.Set("mode", "rail");
    state.Set("buttonSize", static_cast<double>(pm::kRailButtonSize));
    state.Set("left", static_cast<double>(layout.inset_left));
    state.Set("top", static_cast<double>(layout.inset_top));
    state.Set("gap", static_cast<double>(layout.gap));
    state.Set("shown", layout.shown);
    state.Set("close", buttons_[pm::kClose]->flags());
    state.Set("expand", buttons_[pm::kExpand]->flags());
    state.Set("split", buttons_[pm::kSplit]->flags());
    state.Set("confirming", false);
    state.Set("dark", dark_);
    state.Set("accent", static_cast<double>(ArgbToRgba(Accent())));
    rail_->Push(std::move(state), layout.shown > 0);
  }

  void SyncRailNow() { SyncRail(); }
  void OnRailDrawn() {
    if (rail_ && !rail_->remote())
      mode_.OnDrawn();
    SyncRail();
  }
  void WatchRail() {
    if (mode_.transparent() && !RailDrawing()) {
      SyncRail();
    }
  }
  // Its surface no longer draws: watched no more, let go of after this call
  // stack (it may be what is being destroyed).
  void OnRailLost() {
    rail_watch_.Stop();
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&ZanPeekRootView::DropLostRail,
                                  weak_factory_.GetWeakPtr()));
  }
  void DropLostRail() {
    if (mode_.lost()) {
      rail_.reset();
      mode_.OnDropped();
    }
  }
  // Peek hidden or going: the surface goes with it (shown again, it is
  // attached anew), unseen at once and destroyed after this call stack.
  void ReleaseRail() {
    rail_watch_.Stop();
    mode_.Reset();
    if (rail_) {
      rail_->Hide();
      base::SequencedTaskRunner::GetCurrentDefault()->DeleteSoon(
          FROM_HERE, std::move(rail_));
    }
  }

  void OnMotionLanded() { callbacks_.landed.Run(); }
  void OnMotionFinished() { callbacks_.closed.Run(close_generation_); }
  pm::RailLayout CurrentLayout() const {
    return pm::LayOutRail(width(), height(), split_enabled_);
  }
  gfx::Rect CardBounds() const {
    const auto c = CurrentLayout().card;
    return gfx::Rect(c.x, c.y, c.w, c.h);
  }

  void UpdateCardColor() {
    const SkColor color = dark_ ? SkColorSetRGB(0x1B, 0x1D, 0x1F) : SK_ColorWHITE;
    backing_->layer()->AsSolidColor()->SetColor(SkColor4f::FromColor(color));
    outline_->SetBorder(views::CreateRoundedRectBorder(
        1, kCardRadius, dark_ ? SkColorSetA(SK_ColorWHITE, 31)
                             : SkColorSetRGB(0xD1, 0xD7, 0xDC)));
  }

  SkColor Accent() const {
    const ui::ColorProvider* provider = GetColorProvider();
    return provider ? provider->GetColor(ui::kColorAccent) : SK_ColorBLUE;
  }

  Callbacks callbacks_;
  raw_ptr<views::View> hit_area_ = nullptr;
  raw_ptr<views::View> outline_ = nullptr;
  bool split_enabled_ = false;
  raw_ptr<views::View> card_ = nullptr;
  raw_ptr<views::View> content_ = nullptr;
  raw_ptr<views::View> backing_ = nullptr;
  raw_ptr<ShadowFrameView> shadow_ = nullptr;
  raw_ptr<views::WebView> web_view_ = nullptr;
  std::array<raw_ptr<ZanPeekRailButton>, pm::kCount> buttons_{};
  views::ViewTracker pages_;
  std::unique_ptr<ZanPeekBackdrop> backdrop_;
  std::unique_ptr<PeekMotion> motion_;
  std::optional<gfx::Point> anchor_;
  base::OneShotTimer shown_deadline_;
  gfx::Size motion_size_;
  uint64_t close_generation_ = 0;
  bool dark_ = false;
  std::unique_ptr<ZanPeekRailWidget> rail_;
  base::RepeatingTimer rail_watch_;
  PeekRailMode mode_;
  base::WeakPtrFactory<ZanPeekRootView> weak_factory_{this};
};

BEGIN_METADATA(ZanPeekRootView)
END_METADATA

// An opening: the page takes no input till it lands.
struct ZanPeekWidget::Opening {
  uint64_t generation = 0;
  std::optional<content::WebContents::ScopedIgnoreInputEvents> no_input;
};

// After Open as Tab or Split View from its button: the page, now a tab,
// pulses or drops in (Zen's full-open pulse and split drop) on the browser's
// compositor, its layer put back as this goes. It stops at once if its page
// goes or is hidden (another tab shown) or the compositor goes.
class ZanPeekWidget::Afterglow : public ui::CompositorAnimationObserver,
                                 public content::WebContentsObserver {
 public:
  Afterglow(content::WebContents* page,
            ui::Layer* layer,
            ui::Compositor* compositor,
            bool split,
            base::OnceClosure done)
      : content::WebContentsObserver(page),
        touch_(layer),
        compositor_(compositor),
        split_(split),
        start_(Ms(base::TimeTicks::Now())),
        done_(std::move(done)) {
    compositor_->AddAnimationObserver(this);
    Step(start_);
  }
  Afterglow(const Afterglow&) = delete;
  Afterglow& operator=(const Afterglow&) = delete;
  ~Afterglow() override { Stop(); }

  // ui::CompositorAnimationObserver:
  void OnAnimationStep(base::TimeTicks timestamp) override {
    Step(Ms(timestamp));
  }
  void OnCompositingShuttingDown(ui::Compositor* compositor) override {
    Finish();
  }

  // content::WebContentsObserver:
  void WebContentsDestroyed() override { Finish(); }
  void OnVisibilityChanged(content::Visibility visibility) override {
    if (visibility == content::Visibility::HIDDEN) {
      Finish();
    }
  }

 private:
  void Step(double now) {
    const double t = now - start_;
    if (split_) {
      const pm::Drop drop = pm::SplitDrop(t);
      touch_.Set(drop.scale, drop.opacity);
    } else {
      touch_.Set(pm::ExpandPulse(t), 1);
    }
    if (t >= (split_ ? pm::kSplitDropDelayMs + pm::kSplitDropMs
                     : pm::kExpandPulseMs)) {
      Finish();
    }
  }
  void Stop() {
    if (compositor_) {
      compositor_->RemoveAnimationObserver(this);
      compositor_ = nullptr;
    }
  }
  // Stops; its owner lets it go (the layer put back) after this call.
  void Finish() {
    Stop();
    if (done_) {
      base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE, std::move(done_));
    }
  }

  PeekLayerTouch touch_;
  raw_ptr<ui::Compositor> compositor_;
  const bool split_;
  const double start_;
  base::OnceClosure done_;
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
  PageObserver(content::WebContents* contents, base::RepeatingClosure changed,
               base::RepeatingClosure refresh)
      : content::WebContentsObserver(contents),
        changed_(std::move(changed)),
        refresh_(std::move(refresh)) {}

  void PrimaryPageChanged(content::Page&) override { changed_.Run(); }
  void DidStartNavigation(content::NavigationHandle* handle) override {
    if (handle->IsInPrimaryMainFrame()) {
      refresh_.Run();
    }
  }
  void DidFinishNavigation(content::NavigationHandle* handle) override {
    if (handle->IsInPrimaryMainFrame()) {
      refresh_.Run();
    }
  }

 private:
  base::RepeatingClosure changed_;
  base::RepeatingClosure refresh_;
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
  page_observer_.reset();
  std::erase(PeekRegistry(), this);
  UnregisterAcceleratorsFrom(widget_.get());
  UnregisterAcceleratorsFrom(browser_widget_);
  widget_observations_.RemoveAllObservations();
  afterglow_deadline_.Stop();
  afterglow_.reset();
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
  if (toast_) {
    toast_->Dismiss();
    toast_.reset();
  }
  DetachStandaloneHost();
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

std::vector<content::WebContents*> ZanPeekWidget::GetVisiblePanes() const {
  std::vector<content::WebContents*> panes;
  TabStripModel* model = browser_ ? browser_->GetTabStripModel() : nullptr;
  const int active = model ? model->active_index() : TabStripModel::kNoTab;
  if (active == TabStripModel::kNoTab) {
    return panes;
  }
  // The whole visible page area, i.e. both panes of a split.
  const std::optional<split_tabs::SplitTabId> split =
      model->GetSplitForTab(active);
  for (int i = 0; i < model->count(); ++i) {
    if (i != active && (!split || model->GetSplitForTab(i) != split)) {
      continue;
    }
    content::WebContents* wc = model->GetWebContentsAt(i);
    if (wc && !wc->GetContainerBounds().IsEmpty()) {
      panes.push_back(wc);
    }
  }
  return panes;
}

gfx::Rect ZanPeekWidget::GetContentAreaInScreen() const {
  gfx::Rect area;
  for (content::WebContents* pane : GetVisiblePanes()) {
    area.Union(pane->GetContainerBounds());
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
                         const std::optional<url::Origin>& initiator_origin,
                         std::optional<gfx::Point> anchor_in_screen,
                         bool reassert_focus) {
  if (!IsAllowedUrl(url) || !browser_) {
    return false;
  }
  views::Widget* browser_widget = GetBrowserWidget();
  Profile* profile = browser_->GetProfile();
  if (!browser_widget || !browser_widget->IsVisible() || !profile) {
    return false;
  }

  const bool shown = widget_ != nullptr;
  EndMotionsBeforeOpen(shown);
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
                            base::Unretained(this)),
        base::BindRepeating(&ZanPeekWidget::UpdateControls,
                            base::Unretained(this)));
    // Shift+click inside Peek re-navigates this Peek.
    AttachPeekLinkArming(contents_.get());
    if (TabStripModel* strip = browser_->GetTabStripModel()) {
      strip->zan_lifecycle().RememberPreview(contents_.get(),
                                             strip->GetActiveTab());
    }
  }
  if (!EnsureWidget()) {
    return false;
  }
  AttachStandaloneHost();

  content::NavigationController::LoadURLParams load_params(url);
  load_params.transition_type = ui::PAGE_TRANSITION_LINK;
  load_params.referrer = referrer;
  load_params.initiator_origin = initiator_origin;
  if (root_view_) {
    root_view_->CancelButtonGestures();
  }
  contents_->GetController().LoadURLWithParams(load_params);
  if (!widget_ || !contents_) {
    return false;  // the load closed Peek, or took its page, re-entrantly
  }
  DidOpen(shown, anchor_in_screen, reassert_focus);
  return true;
}

void ZanPeekWidget::EndMotionsBeforeOpen(bool shown) {
  // A close still under way ends before a Peek opens, and (for a Peek shown
  // anew) a tab still pulsing stops: their layers are back as they were
  // before this one reads them.
  FinishClosing(closing_generation_);
  if (!shown) {
    ++afterglow_generation_;
    afterglow_deadline_.Stop();
    afterglow_.reset();
    // So does a dropped tab's split preview, still sliding back.
    UpdateMultiContentsDropTarget(browser_, std::nullopt,
                                  /*suppress_animation=*/true);
  }
}

void ZanPeekWidget::DidOpen(bool was_shown,
                            std::optional<gfx::Point> anchor_in_screen,
                            bool reassert_focus) {
  beforeunload_pending_ = false;
  ++open_generation_;
  ShowAndFocus(/*focus_contents=*/was_shown);
  if (!widget_ || !contents_) {
    return;  // closed, or its page taken, re-entrantly: nothing to open
  }
  if (!was_shown) {
    BeginOpening(anchor_in_screen);
  }
  if (reassert_focus) {
    // Defend against Windows context menu teardown handing focus back to the
    // parent browser window right after ExecuteCommand() returns.
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(&ZanPeekWidget::ReassertFocusIfBrowserTookIt,
                       weak_factory_.GetWeakPtr(), open_generation_));
  }
  NotifyStateChanged();
}

void ZanPeekWidget::BeginOpening(
    std::optional<gfx::Point> anchor_in_screen) {
  const uint64_t generation = ++landing_generation_;
  opening_ = std::make_unique<Opening>();
  opening_->generation = generation;
  if (contents_) {
    opening_->no_input.emplace(contents_->IgnoreInputEvents(std::nullopt));
  }
  auto weak = weak_factory_.GetWeakPtr();
  // However the motion goes (no frame ever drawn), it lands by then.
  landing_deadline_.Start(
      FROM_HERE, kMotionDeadline,
      base::BindOnce(&ZanPeekWidget::OnLandingDeadline, weak, generation));
  root_view_->BeginOpen(gfx::Animation::PrefersReducedMotion());
  // Landed already (reduced motion, no compositor): nothing to start.
  if (opening_ && opening_->generation == generation && widget_ && root_view_) {
    std::optional<gfx::Point> anchor;
    const gfx::Rect bounds = widget_->GetWindowBoundsInScreen();
    if (anchor_in_screen && bounds.Contains(*anchor_in_screen)) {
      anchor = *anchor_in_screen - bounds.OffsetFromOrigin();
    }
    root_view_->StartArc(anchor);
  }
}

void ZanPeekWidget::OnLandingDeadline(uint64_t generation) {
  if (!opening_ || opening_->generation != generation) {
    return;
  }
  // No frame ever drew the card's way in: it lands now.
  if (root_view_) {
    root_view_->Settle();
  }
  OnLanded(generation);
}

void ZanPeekWidget::OnLanded(uint64_t generation) {
  if (!opening_ || opening_->generation != generation) {
    return;
  }
  CancelOpening();
  // The page takes input again, and the focus (which it ignored meanwhile).
  if (web_view_ && contents_) {
    // NativeViewHost samples ancestor transforms during layout. The final
    // compositor transform alone leaves Aura at the entry scale and offset.
    web_view_->holder()->InvalidateLayout();
    web_view_->RequestFocus();
    contents_->Focus();
  }
}

void ZanPeekWidget::CancelOpening() {
  landing_deadline_.Stop();
  opening_.reset();
}

void ZanPeekWidget::SetPagesView(views::View* pages) {
  pages_.SetView(pages);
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
          self->PromoteFromButton(/*split=*/false);
        }
      },
      weak);
  callbacks.split = base::BindRepeating(
      [](base::WeakPtr<ZanPeekWidget> self) {
        if (self) {
          self->PromoteFromButton(/*split=*/true);
        }
      },
      weak);
  callbacks.landed = base::BindRepeating(
      [](base::WeakPtr<ZanPeekWidget> self) {
        if (self && self->opening_) {
          self->OnLanded(self->opening_->generation);
        }
      },
      weak);
  // Carries the generation of the close that ended (a late one never ends the
  // next), and ends it after the frame that ended it (that frame's motion
  // goes with it).
  callbacks.closed = base::BindRepeating(
      [](base::WeakPtr<ZanPeekWidget> self, uint64_t generation) {
        base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
            FROM_HERE,
            base::BindOnce(&ZanPeekWidget::FinishClosing, self, generation,
                           ClosingEnd::kHide));
      },
      weak);
  auto root =
      std::make_unique<ZanPeekRootView>(std::move(web_view), std::move(callbacks));
  root_view_ = root.get();
  web_view_ = root->web_view();
  root_view_->SetPages(pages_.view());
  widget_->SetContentsView(std::move(root));
#if BUILDFLAG(IS_MAC)
  InstallPeekMacCommands(widget_.get());
#endif
  RegisterAcceleratorsOn(widget_.get(), /*include_window_commands=*/true);
  RegisterAcceleratorsOn(browser_widget, /*include_window_commands=*/false);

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

void ZanPeekWidget::ShowAndFocus(bool focus_contents) {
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
  if (focus_contents && !opening_) {
    if (web_view_) {
      web_view_->RequestFocus();
    }
    if (contents_) {
      contents_->Focus();
    }
  } else if (root_view_) {
    // Keep focus on the root view while the opening animation locks web input
    // so high-priority Esc / Cmd+W / Cmd+O still reach FocusManager.
    root_view_->RequestFocus();
  }
}

void ZanPeekWidget::RegisterAcceleratorsOn(views::Widget* target,
                                           bool include_window_commands) {
  views::FocusManager* focus = target ? target->GetFocusManager() : nullptr;
  if (!focus) {
    return;
  }
  focus->UnregisterAccelerators(this);
  focus->RegisterAccelerator(
      ui::Accelerator(ui::VKEY_ESCAPE, ui::EF_NONE),
      ui::AcceleratorManager::kHighPriority, this);
  if (include_window_commands) {
    static_assert(ui::VKEY_C == kStandaloneKeyC &&
                  ui::VKEY_D == kStandaloneKeyD &&
                  ui::VKEY_L == kStandaloneKeyL &&
                  ui::VKEY_O == kStandaloneKeyO &&
                  ui::VKEY_R == kStandaloneKeyR &&
                  ui::VKEY_W == kStandaloneKeyW &&
                  ui::VKEY_0 == kStandaloneKey0 &&
                  ui::VKEY_NUMPAD0 == kStandaloneKeyNumpad0 &&
                  ui::VKEY_ADD == kStandaloneKeyAdd &&
                  ui::VKEY_SUBTRACT == kStandaloneKeySubtract &&
                  ui::VKEY_F5 == kStandaloneKeyF5 &&
                  ui::VKEY_OEM_PLUS == kStandaloneKeyOemPlus &&
                  ui::VKEY_OEM_MINUS == kStandaloneKeyOemMinus &&
                  ui::VKEY_OEM_4 == kStandaloneKeyOem4 &&
                  ui::VKEY_OEM_6 == kStandaloneKeyOem6 &&
                  ui::VKEY_LEFT == kStandaloneKeyLeft &&
                  ui::VKEY_RIGHT == kStandaloneKeyRight &&
                  ui::VKEY_ESCAPE == kStandaloneKeyEscape);
    for (const ui::Accelerator& accel :
         {ui::Accelerator(ui::VKEY_W, ui::EF_PLATFORM_ACCELERATOR),
          ui::Accelerator(ui::VKEY_O, ui::EF_PLATFORM_ACCELERATOR),
          ui::Accelerator(ui::VKEY_OEM_4, ui::EF_PLATFORM_ACCELERATOR),
          ui::Accelerator(ui::VKEY_OEM_6, ui::EF_PLATFORM_ACCELERATOR),
          ui::Accelerator(ui::VKEY_R, ui::EF_PLATFORM_ACCELERATOR),
          ui::Accelerator(ui::VKEY_R,
                          ui::EF_PLATFORM_ACCELERATOR | ui::EF_SHIFT_DOWN),
          ui::Accelerator(ui::VKEY_C,
                          ui::EF_PLATFORM_ACCELERATOR | ui::EF_SHIFT_DOWN),
          ui::Accelerator(ui::VKEY_OEM_PLUS, ui::EF_PLATFORM_ACCELERATOR),
          ui::Accelerator(ui::VKEY_OEM_PLUS,
                          ui::EF_PLATFORM_ACCELERATOR | ui::EF_SHIFT_DOWN),
          ui::Accelerator(ui::VKEY_OEM_MINUS, ui::EF_PLATFORM_ACCELERATOR),
          ui::Accelerator(ui::VKEY_OEM_MINUS,
                          ui::EF_PLATFORM_ACCELERATOR | ui::EF_SHIFT_DOWN),
          ui::Accelerator(ui::VKEY_ADD, ui::EF_PLATFORM_ACCELERATOR),
          ui::Accelerator(ui::VKEY_SUBTRACT, ui::EF_PLATFORM_ACCELERATOR),
          ui::Accelerator(ui::VKEY_0, ui::EF_PLATFORM_ACCELERATOR),
          ui::Accelerator(ui::VKEY_NUMPAD0, ui::EF_PLATFORM_ACCELERATOR)}) {
      focus->RegisterAccelerator(accel, ui::AcceleratorManager::kHighPriority,
                                 this);
    }
#if !BUILDFLAG(IS_MAC)
    for (const ui::Accelerator& accel :
         {ui::Accelerator(ui::VKEY_F5, ui::EF_NONE),
          ui::Accelerator(ui::VKEY_F5, ui::EF_PLATFORM_ACCELERATOR),
          ui::Accelerator(ui::VKEY_LEFT, ui::EF_ALT_DOWN),
          ui::Accelerator(ui::VKEY_RIGHT, ui::EF_ALT_DOWN)}) {
      focus->RegisterAccelerator(accel, ui::AcceleratorManager::kHighPriority,
                                 this);
    }
#endif
  }
}

void ZanPeekWidget::UnregisterAcceleratorsFrom(views::Widget* target) {
  if (views::FocusManager* focus =
          target ? target->GetFocusManager() : nullptr) {
    focus->UnregisterAccelerators(this);
  }
}

void ZanPeekWidget::ReassertFocusIfBrowserTookIt(uint64_t generation) {
  if (!IsOpen() || open_generation_ != generation || widget_->IsActive() ||
      open_page_dialogs_ > 0 || beforeunload_pending_ ||
      HasActiveStandaloneModalDialog()) {
    return;
  }
  views::Widget* browser_widget = GetBrowserWidget();
  if (!browser_widget || !browser_widget->IsActive()) {
    return;
  }
  widget_->Activate();
  if (opening_) {
    if (root_view_) {
      root_view_->RequestFocus();
    }
  } else {
    if (web_view_) {
      web_view_->RequestFocus();
    }
    if (contents_) {
      contents_->Focus();
    }
  }
}

void ZanPeekWidget::OnPrimaryPageChanged() {
  beforeunload_pending_ = false;
  if (root_view_) {
    root_view_->CancelButtonGestures();
  }
}

void ZanPeekWidget::OnEscape() {
  RequestClose();
}

void ZanPeekWidget::CopyCurrentUrl() {
  if (!CanRunPeekPageShortcut(IsOpen(), contents_ != nullptr,
                              beforeunload_pending_) ||
      !browser_) {
    return;
  }
#if !BUILDFLAG(IS_ANDROID) && !BUILDFLAG(IS_CHROMEOS)
  Profile* profile = browser_->GetProfile();
  const PrefService* prefs = profile ? profile->GetPrefs() : nullptr;
  if (!prefs || !prefs->GetBoolean(prefs::kDesktopSharingHubEnabled)) {
    return;
  }
#endif
  const GURL& visible = contents_->GetVisibleURL();
  const GURL& committed = contents_->GetLastCommittedURL();
  const std::string_view resolved = ResolveStandaloneCopyUrl(
      /*sharing_hub_enabled=*/true, visible.spec(), visible.is_valid(),
      committed.spec(), committed.is_valid());
  if (resolved.empty()) {
    return;
  }
  ui::Clipboard* clipboard = ui::Clipboard::GetForCurrentThread();
  if (!clipboard) {
    return;
  }
  const std::u16string expected = base::UTF8ToUTF16(resolved);
  const ui::ClipboardSequenceNumberToken before =
      clipboard->GetSequenceNumber(ui::ClipboardBuffer::kCopyPaste);
  {
    ui::ScopedClipboardWriter writer(ui::ClipboardBuffer::kCopyPaste);
    writer.WriteText(expected);
  }
  if (clipboard->GetSequenceNumber(ui::ClipboardBuffer::kCopyPaste) == before) {
    return;
  }
  clipboard->ReadText(
      ui::ClipboardBuffer::kCopyPaste, std::nullopt,
      base::BindOnce(&ZanPeekWidget::OnCopyCurrentUrlVerified,
                     weak_factory_.GetWeakPtr(), contents_generation_,
                     expected));
}

void ZanPeekWidget::OnCopyCurrentUrlVerified(uint64_t contents_generation,
                                             std::u16string expected,
                                             std::u16string actual) {
  if (!CanRunPeekPageShortcut(IsOpen(), contents_ != nullptr,
                              beforeunload_pending_) ||
      contents_generation_ != contents_generation) {
    return;
  }
  const std::string expected_utf8 = base::UTF16ToUTF8(expected);
  const std::string actual_utf8 = base::UTF16ToUTF8(actual);
  if (ShouldShowVerifiedCopyUrlToast(/*seq_changed=*/true, expected_utf8,
                                     actual_utf8)) {
    ShowToast(std::string(kZanCopyUrlToastMessage));
  }
}

void ZanPeekWidget::ShowToast(const std::string& message) {
  if (!IsOpen() || !widget_ || widget_->IsClosed() || message.empty()) {
    return;
  }
  if (!toast_) {
    toast_ = std::make_unique<ZanToastWidget>();
  }
  toast_->Show(widget_.get(), message, GetFrameColorForBrowser(browser_),
               /*top_inset_dip=*/0);
}

void ZanPeekWidget::ReloadPage(bool bypass_cache) {
  if (!CanRunPeekPageShortcut(IsOpen(), contents_ != nullptr,
                              beforeunload_pending_)) {
    return;
  }
  contents_->GetController().Reload(
      bypass_cache ? content::ReloadType::BYPASSING_CACHE
                   : content::ReloadType::NORMAL,
      /*check_for_repost=*/true);
}

void ZanPeekWidget::GoHistory(int step) {
  if (!CanRunPeekPageShortcut(IsOpen(), contents_ != nullptr,
                              beforeunload_pending_)) {
    return;
  }
  auto& history = contents_->GetController();
  if (step < 0) {
    if (history.CanGoBack()) {
      history.GoBack();
    }
  } else if (step > 0) {
    if (history.CanGoForward()) {
      history.GoForward();
    }
  }
}

void ZanPeekWidget::ZoomPage(content::PageZoom zoom) {
  if (!CanRunPeekPageShortcut(IsOpen(), contents_ != nullptr,
                              beforeunload_pending_)) {
    return;
  }
  zoom::PageZoom::Zoom(contents_.get(), zoom);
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

void ZanPeekWidget::AttachStandaloneHost() {
  if (!contents_ || !widget_ || !browser_) {
    return;
  }
  Profile* profile = browser_->GetProfile();
  if (!profile) {
    return;
  }
  if (!standalone_host_) {
    standalone_host_ = std::make_unique<ZanStandaloneWebContentsHost>();
  }
  standalone_host_->Attach(
      contents_.get(), profile, widget_.get(), web_view_,
      base::BindRepeating(&ZanPeekWidget::OnStandaloneModalBlockedChanged,
                          weak_factory_.GetWeakPtr()));
}

void ZanPeekWidget::DetachStandaloneHost(bool for_promote) {
  if (standalone_host_) {
    standalone_host_->DetachForPromoteOrDestroy(for_promote);
  }
}

bool ZanPeekWidget::HasActiveStandaloneModalDialog() const {
  return standalone_host_ && standalone_host_->IsModalDialogActive();
}

void ZanPeekWidget::OnStandaloneModalBlockedChanged(bool blocked) {
  if (!blocked) {
    OnPageDialogClosed();
  }
}

std::unique_ptr<content::WebContents> ZanPeekWidget::TakeContents(
    bool detach_view,
    bool cancel_dialogs,
    bool for_promote) {
  beforeunload_pending_ = false;
  page_observer_.reset();
  if (cancel_dialogs) {
    CancelPageDialogs();
  }
  DetachStandaloneHost(for_promote);
  // Its input back before the page leaves (for a tab, before it is shown).
  CancelOpening();
  if (for_promote && root_view_) {
    // Before the tab strip moves panes about.
    root_view_->ReleasePages();
  }
  if (web_view_ && detach_view) {
    web_view_->SetWebContents(nullptr);
  }
  if (contents_) {
    // A Shift+click intent of this page must not open the next Peek page.
    InvalidatePeekLinkArming(contents_.get());
    contents_->SetDelegate(nullptr);
  }
  // A late dialog callback of the old page no longer holds Peek open.
  open_page_dialogs_ = 0;
  ++contents_generation_;
  return std::move(contents_);
}

bool ZanPeekWidget::Close() {
  return CloseInternal(CloseKind::kMoving);
}

bool ZanPeekWidget::CloseInternal(CloseKind kind) {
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
  if (toast_) {
    toast_->Dismiss();
    toast_.reset();
  }
  CancelOpening();
  UnregisterAcceleratorsFrom(widget_.get());
  UnregisterAcceleratorsFrom(browser_widget_);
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
    closing->root->CancelButtonGestures();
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
  // The card moves back only with a page it still holds, on a live, shown
  // widget with a compositor, motion allowed; else (and when it cannot start)
  // the close ends here, at once. One torn down natively never moves, its
  // widget not hidden while it is being destroyed.
  Closing* const c = closing_.get();
  const bool moves =
      kind == CloseKind::kMoving && c->contents && c->widget &&
      !c->widget->IsClosed() && c->widget->IsVisible() && c->root &&
      c->root->can_animate_close() &&
      !gfx::Animation::PrefersReducedMotion() &&
      c->widget->GetCompositor() && c->root->BeginClose(closing_generation);
  if (!moves) {
    FinishClosing(closing_generation, kind == CloseKind::kTornDown
                                          ? ClosingEnd::kTornDown
                                          : ClosingEnd::kHide);
  }
  NotifyStateChanged();
  return true;
}

void ZanPeekWidget::FinishClosing(uint64_t generation, ClosingEnd end) {
  if (!closing_ || generation != closing_generation_) {
    return;
  }
  closing_deadline_.Stop();
  std::unique_ptr<Closing> closing = std::move(closing_);
  if (end == ClosingEnd::kHide && closing->root) {
    closing->root->HideRail();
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
    // Windows HandleDestroying). Hide before detaching WebContents and
    // releasing layers so Windows never repaints a blank white frame.
    if (end == ClosingEnd::kHide) {
      closing->widget->SetOpacity(0.0f);
      closing->widget->Hide();
    }
  }
  if (closing->root) {
    closing->root->ReleaseLayers();
    closing->root->web_view()->SetWebContents(nullptr);
    closing->root = nullptr;
  }
  if (closing->widget) {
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

void ZanPeekWidget::PromoteFromButton(bool split) {
  // The beforeunload ACK must return to Peek, never a new tab's delegate.
  if (beforeunload_pending_) {
    return;
  }
  base::WeakPtr<content::WebContents> page =
      contents_ ? contents_->GetWeakPtr() : nullptr;
  const bool done = split ? PromoteToSplit() == PromoteResult::kOk
                          : PromoteToTab(/*activate=*/true);
  if (!done || !page || gfx::Animation::PrefersReducedMotion()) {
    return;
  }
  // The tab lays its page out after this; then it pulses or drops in, unless
  // a newer Peek or promotion came first.
  afterglow_deadline_.Stop();
  afterglow_.reset();
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(&ZanPeekWidget::StartAfterglow,
                                weak_factory_.GetWeakPtr(), std::move(page),
                                split, ++afterglow_generation_));
}

void ZanPeekWidget::StartAfterglow(base::WeakPtr<content::WebContents> page,
                                   bool split,
                                   uint64_t generation) {
  views::Widget* browser_widget = GetBrowserWidget();
  if (generation != afterglow_generation_ || !page || !browser_widget ||
      browser_widget->IsClosed() || !browser_widget->GetCompositor()) {
    return;
  }
  ui::Layer* layer =
      PageLayer(FindWebView(browser_widget->GetRootView(), page.get()));
  if (!layer) {
    return;
  }
  auto done = base::BindRepeating(&ZanPeekWidget::OnAfterglowDone,
                                  weak_factory_.GetWeakPtr(), generation);
  afterglow_ = std::make_unique<Afterglow>(page.get(), layer,
                                           browser_widget->GetCompositor(),
                                           split, base::OnceClosure(done));
  // Without frames (a hidden window) it ends anyway: no page left see-through.
  afterglow_deadline_.Start(FROM_HERE, kMotionDeadline,
                            base::OnceClosure(done));
}

void ZanPeekWidget::OnAfterglowDone(uint64_t generation) {
  if (generation == afterglow_generation_) {
    afterglow_deadline_.Stop();
    afterglow_.reset();
  }
}

bool ZanPeekWidget::PromoteToTab(bool activate) {
  TabStripModel* model = browser_ ? browser_->GetTabStripModel() : nullptr;
  if (!contents_ || !model) {
    return false;
  }
  const int active = model->active_index();
  const int index =
      active == TabStripModel::kNoTab ? TabStripModel::kNoTab : active + 1;
  std::unique_ptr<content::WebContents> contents =
      TakeContents(/*detach_view=*/true, /*cancel_dialogs=*/true,
                   /*for_promote=*/true);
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
  if (beforeunload_pending_) {
    return true;
  }
  if (contents_ && contents_->NeedToFireBeforeUnload()) {
    beforeunload_pending_ = true;
    contents_->DispatchBeforeUnload(/*auto_cancel=*/false);
    return true;
  }
  return Close();
}

void ZanPeekWidget::BeforeUnloadFired(content::WebContents* source,
                                      bool proceed,
                                      bool* proceed_to_fire_unload) {
  // Keep the renderer alive for the moving close. Peek owns its page and
  // releases it at the end of the animation, without a TabStripModel close.
  *proceed_to_fire_unload = false;
  if (source != contents_.get() || !beforeunload_pending_) {
    return;
  }
  beforeunload_pending_ = false;
  if (proceed) {
    Close();
  }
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
  std::unique_ptr<content::WebContents> contents =
      TakeContents(/*detach_view=*/true, /*cancel_dialogs=*/true,
                   /*for_promote=*/true);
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
  dict.Set("loading", open && contents_->ShouldShowLoadingUI());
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

void ZanPeekWidget::CloseIfFocusMovedToBrowser(uint64_t generation) {
  if (!IsOpen() || open_generation_ != generation || widget_->IsActive() ||
      open_page_dialogs_ > 0 || beforeunload_pending_ ||
      HasActiveStandaloneModalDialog()) {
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
  if (source != contents_.get()) {
    return nullptr;
  }
  if (ZanStandaloneWebContentsHost::MaybeLaunchExternalProtocol(
          source, params.url, params.transition, params.user_gesture,
          params.initiator_origin, content::WeakDocumentPtr())) {
    return nullptr;
  }
  // Same trust boundary as Open(): a Peek page may only reach http(s), in
  // place or in any other disposition.
  if (!IsAllowedUrl(params.url)) {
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
  // real tabs/popups of this browser window. Everything else (off
  // the record, save-to-disk, ...) is refused.
  if (!browser_ ||
      (params.disposition != WindowOpenDisposition::kNewForegroundTab &&
       params.disposition != WindowOpenDisposition::kNewBackgroundTab &&
       params.disposition != WindowOpenDisposition::kNewWindow &&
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
  if (source == contents_.get() &&
      ZanStandaloneWebContentsHost::MaybeLaunchExternalProtocol(
          source, target_url, ui::PAGE_TRANSITION_LINK, user_gesture,
          std::nullopt, content::WeakDocumentPtr())) {
    if (was_blocked) {
      *was_blocked = true;
    }
    return nullptr;
  }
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
  if (open_page_dialogs_ > 0 || HasActiveStandaloneModalDialog()) {
    return;
  }
  // The dialog's window gives activation back to its parent (the browser
  // window) only after the callback; take it back once that settled.
  // Bound to this page and open generation: if Peek was closed, reopened, or
  // another modal dialog opened in between, the focus grab is stale.
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(
                     [](base::WeakPtr<ZanPeekWidget> self,
                        uint64_t contents_generation,
                        uint64_t open_generation) {
                       if (self && self->IsOpen() &&
                           self->contents_generation_ == contents_generation &&
                           self->open_generation_ == open_generation &&
                           self->open_page_dialogs_ == 0 &&
                           !self->HasActiveStandaloneModalDialog()) {
                         self->ShowAndFocus();
                       }
                     },
                     weak_factory_.GetWeakPtr(), contents_generation_,
                     open_generation_));
}

bool ZanPeekWidget::CanHandleAccelerators() const {
  return IsOpen();
}

bool ZanPeekWidget::AcceleratorPressed(const ui::Accelerator& accelerator) {
  if (accelerator.IsRepeat()) {
    return true;
  }
  const int mods = ui::Accelerator::MaskOutKeyEventFlags(accelerator.modifiers());
  const bool command = (mods & ui::EF_PLATFORM_ACCELERATOR) != 0;
  const bool shift = (mods & ui::EF_SHIFT_DOWN) != 0;
  const bool alt = (mods & ui::EF_ALT_DOWN) != 0;
  const int other_mask =
      BUILDFLAG(IS_MAC) ? ui::EF_CONTROL_DOWN : ui::EF_COMMAND_DOWN;
  const bool other_mod = (mods & other_mask) != 0;
  if (accelerator.key_code() == ui::VKEY_ESCAPE && !command && !shift && !alt &&
      !other_mod) {
    OnEscape();
    return true;
  }
  const StandaloneShortcutAction act = ResolveStandaloneShortcut(
      accelerator.key_code(), command, shift, alt, other_mod, BUILDFLAG(IS_MAC),
      /*allow_focus_url=*/false);
  switch (act) {
    case StandaloneShortcutAction::kNone:
    case StandaloneShortcutAction::kFocusUrl:
      return false;
    case StandaloneShortcutAction::kClose:
      RequestClose();
      return true;
    case StandaloneShortcutAction::kPromote:
      PromoteFromButton(/*split=*/false);
      return true;
    case StandaloneShortcutAction::kCopyUrl:
      CopyCurrentUrl();
      return true;
    case StandaloneShortcutAction::kBack:
      GoHistory(-1);
      return true;
    case StandaloneShortcutAction::kForward:
      GoHistory(1);
      return true;
    case StandaloneShortcutAction::kReload:
      ReloadPage(false);
      return true;
    case StandaloneShortcutAction::kReloadBypassCache:
      ReloadPage(true);
      return true;
    case StandaloneShortcutAction::kZoomIn:
      ZoomPage(content::PAGE_ZOOM_IN);
      return true;
    case StandaloneShortcutAction::kZoomOut:
      ZoomPage(content::PAGE_ZOOM_OUT);
      return true;
    case StandaloneShortcutAction::kZoomReset:
      ZoomPage(content::PAGE_ZOOM_RESET);
      return true;
  }
}

content::KeyboardEventProcessingResult ZanPeekWidget::PreHandleKeyboardEvent(
    content::WebContents* source,
    const input::NativeWebKeyboardEvent& event) {
  using Result = content::KeyboardEventProcessingResult;
  const auto type = event.GetType();
  if (source != contents_.get() || !widget_ ||
      (type != blink::WebInputEvent::Type::kRawKeyDown &&
       type != blink::WebInputEvent::Type::kKeyDown)) {
    return Result::NOT_HANDLED;
  }
  const ui::Accelerator key =
      ui::GetAcceleratorFromNativeWebKeyboardEvent(event);
  if (key.key_code() == ui::VKEY_ESCAPE &&
      ui::Accelerator::MaskOutKeyEventFlags(key.modifiers()) == ui::EF_NONE) {
    if (!key.IsRepeat()) {
      OnEscape();
    }
    return Result::HANDLED;
  }
  views::FocusManager* focus = widget_->GetFocusManager();
  if (focus && focus->HasPriorityHandler(key) &&
      focus->ProcessAccelerator(key)) {
    return Result::HANDLED;
  }
  return Result::NOT_HANDLED;
}

bool ZanPeekWidget::HandleKeyboardEvent(
    content::WebContents* source,
    const input::NativeWebKeyboardEvent& event) {
  // Unhandled keys go through the Peek widget's FocusManager, where the
  // high-priority Esc / Cmd+W / Cmd+O accelerators handle Peek commands.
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
  if (beforeunload_pending_ || !render_frame_host ||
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
  if (beforeunload_pending_ || !web_contents ||
      web_contents != contents_.get()) {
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
  if (beforeunload_pending_) {
    std::move(callback).Run(blink::mojom::StreamDevicesSet(),
                            blink::mojom::MediaStreamRequestResult::INVALID_STATE,
                            nullptr);
    return;
  }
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

bool ZanPeekWidget::CanEnterFullscreenModeForTab(
    content::RenderFrameHost* requesting_frame) {
  if (beforeunload_pending_ || !contents_ || !browser_ || !requesting_frame ||
      !requesting_frame->IsActive() ||
      content::WebContents::FromRenderFrameHost(requesting_frame) !=
          contents_.get()) {
    return false;
  }
  TabStripModel* model = browser_->GetTabStripModel();
  if (!model || model->closing_all() || !model->delegate() ||
      !model->delegate()->IsTabStripEditable()) {
    return false;
  }
  views::Widget* host_widget = GetBrowserWidget();
  if (!host_widget || host_widget->IsClosed()) {
    return false;
  }
#if !BUILDFLAG(IS_MAC)
  Profile* profile =
      Profile::FromBrowserContext(contents_->GetBrowserContext());
  if (!profile ||
      !profile->GetPrefs()->GetBoolean(prefs::kFullscreenAllowed)) {
    return false;
  }
#endif
  return true;
}

void ZanPeekWidget::EnterFullscreenModeForTab(
    content::RenderFrameHost* requesting_frame,
    const blink::mojom::FullscreenOptions& options) {
  if (!CanEnterFullscreenModeForTab(requesting_frame)) {
    return;
  }
  const content::WeakDocumentPtr weak_doc =
      requesting_frame->GetWeakDocumentPtr();
  base::WeakPtr<content::WebContents> wc = contents_->GetWeakPtr();
  auto exit_soon = [](base::WeakPtr<content::WebContents> weak_wc,
                      content::WeakDocumentPtr origin_doc) {
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(
            [](base::WeakPtr<content::WebContents> target,
               content::WeakDocumentPtr doc) {
              if (!target || target->IsFullscreen()) {
                return;
              }
              content::RenderFrameHost* origin_rfh =
                  doc.AsRenderFrameHostIfValid();
              if (!origin_rfh || !origin_rfh->IsActive() ||
                  content::WebContents::FromRenderFrameHost(origin_rfh) !=
                      target.get()) {
                return;
              }
              target->ExitFullscreen(/*will_cause_resize=*/false);
            },
            std::move(weak_wc), std::move(origin_doc)));
  };
  // Promote the live WebContents to a real tab so the Browser delegate handles
  // HTML5 fullscreen cleanly without Peek's floating card clipping or blurring.
  if (!PromoteToTab(/*activate=*/true)) {
    if (wc) {
      exit_soon(std::move(wc), weak_doc);
    }
    return;
  }
  if (!wc) {
    return;
  }
  content::RenderFrameHost* rfh = weak_doc.AsRenderFrameHostIfValid();
  content::WebContentsDelegate* new_delegate = wc->GetDelegate();
  if (rfh && rfh->IsActive() &&
      content::WebContents::FromRenderFrameHost(rfh) == wc.get() &&
      new_delegate && new_delegate != this &&
      new_delegate->CanEnterFullscreenModeForTab(rfh)) {
    new_delegate->EnterFullscreenModeForTab(rfh, options);
    return;
  }
  exit_soon(std::move(wc), weak_doc);
}

void ZanPeekWidget::ExitFullscreenModeForTab(
    content::WebContents* /*web_contents*/) {}

bool ZanPeekWidget::IsFullscreenForTabOrPending(
    const content::WebContents* /*web_contents*/) {
  return false;
}

content::PictureInPictureResult ZanPeekWidget::EnterPictureInPicture(
    content::WebContents* web_contents) {
  if (beforeunload_pending_ || !web_contents ||
      web_contents != contents_.get()) {
    return content::PictureInPictureResult::kNotSupported;
  }
  base::WeakPtr<content::WebContents> wc = contents_->GetWeakPtr();
  if (!PromoteToTab(/*activate=*/true) || !wc) {
    return content::PictureInPictureResult::kNotSupported;
  }
  if (content::WebContentsDelegate* new_delegate = wc->GetDelegate();
      new_delegate && new_delegate != this) {
    return new_delegate->EnterPictureInPicture(wc.get());
  }
  return content::PictureInPictureResult::kNotSupported;
}

void ZanPeekWidget::ExitPictureInPicture() {
  PictureInPictureWindowManager::GetInstance()->ExitPictureInPicture();
}

void ZanPeekWidget::OnWidgetBoundsChanged(views::Widget* widget,
                                          const gfx::Rect& new_bounds) {
  if (widget == browser_widget_ && IsOpen()) {
    SyncBounds();
  } else if (widget == widget_.get() && root_view_) {
    root_view_->SyncRail();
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
                     weak_factory_.GetWeakPtr(), open_generation_),
      kDeactivationSettleDelay);
}

void ZanPeekWidget::OnWidgetDestroying(views::Widget* widget) {
  if (closing_ && widget == closing_->widget.get()) {
    // Torn down natively while closing: the close ends now.
    FinishClosing(closing_generation_, ClosingEnd::kTornDown);
    return;
  }
  if (widget == widget_.get()) {
    UnregisterAcceleratorsFrom(widget);
    // The Peek window closed natively: Peek ends at once, never hidden nor
    // moved while its widget is destroyed.
    CloseInternal(CloseKind::kTornDown);
  } else if (widget == browser_widget_) {
    UnregisterAcceleratorsFrom(widget);
    // The browser window is closing, its compositor with it: Peek goes at
    // once, nothing moving on it any more.
    ++afterglow_generation_;
    afterglow_deadline_.Stop();
    afterglow_.reset();
    CloseInternal(CloseKind::kAtOnce);
  }
}

}  // namespace zan
