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
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/bind_post_task.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "build/build_config.h"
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
#include "chrome/browser/ui/views/frame/shadow_frame_view.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_inset_corner_policy.h"
#include "chrome/browser/ui/zan/zan_peek_entry_points.h"
#include "chrome/browser/ui/zan/zan_peek_motion_policy.h"
#include "chrome/browser/ui/zan/zan_peek_rail_policy.h"
#include "chrome/browser/ui/zan/zan_peek_rail_widget.h"
#include "chrome/common/chrome_isolated_world_ids.h"
#include "components/javascript_dialogs/app_modal_dialog_manager.h"
#include "components/split_tabs/split_tab_id.h"
#include "components/split_tabs/split_tab_visual_data.h"
#include "components/vector_icons/vector_icons.h"
#include "components/viz/common/frame_sinks/copy_output_result.h"
#include "content/public/browser/file_select_listener.h"
#include "content/public/browser/invalidate_type.h"
#include "content/public/browser/javascript_dialog_manager.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/page_navigator.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/browser/visibility.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "content/public/common/referrer.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/accessibility/ax_action_data.h"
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
#include "ui/compositor/layer.h"
#include "ui/compositor/layer_observer.h"
#include "ui/display/display.h"
#include "ui/display/screen.h"
#include "ui/events/event.h"
#include "ui/events/event_constants.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/gfx/animation/animation.h"
#include "ui/gfx/color_utils.h"
#include "ui/gfx/font.h"
#include "ui/gfx/font_list.h"
#include "ui/gfx/geometry/insets.h"
#include "ui/gfx/geometry/rect_conversions.h"
#include "ui/gfx/geometry/rounded_corners_f.h"
#include "ui/gfx/geometry/point_conversions.h"
#include "ui/gfx/geometry/transform.h"
#include "ui/gfx/geometry/transform_util.h"
#include "ui/gfx/geometry/vector2d_conversions.h"
#include "ui/gfx/text_constants.h"
#include "ui/gfx/text_utils.h"
#include "ui/views/accessibility/view_accessibility.h"
#include "ui/views/background.h"
#include "ui/views/border.h"
#include "ui/views/controls/button/label_button.h"
#include "ui/views/controls/label.h"
#include "ui/views/controls/highlight_path_generator.h"
#include "ui/views/controls/image_view.h"
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/controls/webview/webview.h"
#include "ui/views/view.h"
#include "ui/views/view_utils.h"
#include "url/gurl.h"
#include "url/origin.h"
#include "url/url_constants.h"

namespace zan {

namespace {

namespace pm = peek_motion;

constexpr float kCardRadius = kZanInsetCornerRadius;
constexpr SkColor kConfirmColor = SkColorSetRGB(220, 53, 69);
constexpr base::TimeDelta kDeactivationSettleDelay = base::Milliseconds(120);
// The longest an opening or a close may take before it ends by itself (no
// frame ever drawing its motion, the compositor gone).
constexpr base::TimeDelta kMotionDeadline = base::Milliseconds(1000);
// How long an opening waits for the clicked element and a picture of it.
constexpr base::TimeDelta kSnapshotTimeout = base::Milliseconds(100);
constexpr char16_t kConfirmLabel[] = u"Confirm";
constexpr char16_t kCloseTooltip[] = u"Close Peek (Esc)";
constexpr char16_t kOpenAsTabTooltip[] = u"Open this page as a tab";
constexpr char16_t kSplitTooltip[] = u"Open next to the current tab in Split View";
constexpr char16_t kSplitDisabledTooltip[] =
    u"Current tab is already in Split View";
// shell_ui PEEK_* flags of a side button's state.
constexpr int kRailHover = 1, kRailPress = 2, kRailFocus = 4, kRailOff = 8;

double ArgbToRgba(SkColor c) {
  return static_cast<double>((static_cast<uint64_t>(c & 0xFFFFFF) << 8) |
                             (c >> 24));
}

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
gfx::Transform CardTransform(const pm::ArcFrame& frame,
                             const pm::Rect& card,
                             const gfx::PointF& origin) {
  gfx::Transform t;
  t.Translate(static_cast<float>(frame.x + frame.sx * (origin.x() - card.x) -
                                 origin.x()),
              static_cast<float>(frame.y + frame.sy * (origin.y() - card.y) -
                                 origin.y()));
  t.Scale(static_cast<float>(frame.sx), static_cast<float>(frame.sy));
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

// The page's picture: its pixels and how many make a DIP (none: empty).
std::pair<SkBitmap, float> BitmapFromCopy(
    const content::CopyFromSurfaceResult& result,
    int dip_width) {
  if (!result.has_value() || result->bitmap.drawsNothing() || dip_width <= 0) {
    return {};
  }
  return {result->bitmap,
          static_cast<float>(result->bitmap.width()) / dip_width};
}

// The part `dip` of a page's `picture` (`scale` pixels a DIP), copied out so
// the whole page's pixels can go.
gfx::ImageSkia CopySubset(const SkBitmap& picture,
                          float scale,
                          const gfx::Rect& dip) {
  if (picture.drawsNothing() || !(scale > 0) || dip.IsEmpty()) {
    return {};
  }
  SkBitmap part;
  const auto px = [scale](int v) {
    return static_cast<int>(std::lround(v * scale));
  };
  const SkIRect pixels =
      SkIRect::MakeXYWH(px(dip.x()), px(dip.y()), std::max(1, px(dip.width())),
                        std::max(1, px(dip.height())));
  SkBitmap copy;
  if (!picture.extractSubset(&part, pixels) ||
      !copy.tryAllocPixels(part.info()) ||
      !part.readPixels(copy.pixmap())) {
    return {};
  }
  copy.setImmutable();
  return gfx::ImageSkia::CreateFromBitmap(copy, scale);
}

// Bounds of the link (or of the clicked element when larger) at `point` of a
// page's main frame, all in DIP. Runs in an isolated world, read only; frames
// and plugins answer null, so Peek opens from the point instead.
std::u16string ElementRectScript(const gfx::Point& point, float dsf) {
  return base::StrCat(
      {u"(() => { const z = devicePixelRatio / ", base::NumberToString16(dsf),
       u"; const t = document.elementFromPoint(",
       base::NumberToString16(point.x()), u" / z, ",
       base::NumberToString16(point.y()),
       u" / z); if (!t || /^(IFRAME|FRAME|OBJECT|EMBED)$/.test(t.tagName))"
       u" return null; const a = t.closest('a[href],area[href]');"
       u" let r = (a || t).getBoundingClientRect();"
       u" const o = t.getBoundingClientRect();"
       u" if (o.width * o.height > r.width * r.height) r = o;"
       u" return [r.left * z, r.top * z, r.width * z, r.height * z]; })()"});
}

std::optional<gfx::RectF> RectFromScript(const base::Value& value) {
  if (!value.is_list() || value.GetList().size() != 4) {
    return std::nullopt;
  }
  std::vector<float> v;
  for (const base::Value& item : value.GetList()) {
    if (!item.is_double() && !item.is_int()) {
      return std::nullopt;
    }
    const double d = item.GetDouble();
    if (!std::isfinite(d) || std::abs(d) > 1e6) {
      return std::nullopt;
    }
    v.push_back(static_cast<float>(d));
  }
  if (!(v[2] > 0) || !(v[3] > 0)) {
    return std::nullopt;
  }
  return gfx::RectF(v[0], v[1], v[2], v[3]);
}

}  // namespace

// A layer Peek moves or dims (a page behind, a tab pulsing), put back exactly
// as it was found (transform, opacity, corners) as this goes, unless the layer
// went first.
class PeekLayerTouch : public ui::LayerObserver {
 public:
  explicit PeekLayerTouch(ui::Layer* layer)
      : layer_(layer),
        transform_(layer->transform()),
        opacity_(layer->opacity()),
        radii_(layer->rounded_corner_radii()) {
    layer_->AddObserver(this);
  }
  PeekLayerTouch(const PeekLayerTouch&) = delete;
  PeekLayerTouch& operator=(const PeekLayerTouch&) = delete;
  ~PeekLayerTouch() override {
    if (layer_) {
      layer_->RemoveObserver(this);
      layer_->SetTransform(transform_);
      layer_->SetOpacity(opacity_);
      if (touched_radii_) {
        layer_->SetRoundedCornerRadius(radii_);
      }
    }
  }

  // Scaled about its middle and faded (from what it was found as, never from
  // what was set last), its corners rounded as it shrinks.
  void Set(double scale, double opacity, bool round) {
    if (!layer_) {
      return;
    }
    const gfx::Size size = layer_->bounds().size();
    layer_->SetTransform(
        transform_ * gfx::TransformAboutPivot(
                         gfx::PointF(size.width() / 2.0f, size.height() / 2.0f),
                         gfx::Transform::MakeScale(static_cast<float>(scale))));
    layer_->SetOpacity(opacity_ * static_cast<float>(opacity));
    // Its corners only once rounded here: never written over otherwise (the
    // window's own, which may change meanwhile).
    if (round || touched_radii_) {
      layer_->SetRoundedCornerRadius(round ? gfx::RoundedCornersF(kCardRadius)
                                           : radii_);
      touched_radii_ = round;
    }
  }

  // ui::LayerObserver:
  void LayerDestroyed(ui::Layer* layer) override { layer_ = nullptr; }

 private:
  raw_ptr<ui::Layer> layer_;
  const gfx::Transform transform_;
  const float opacity_;
  const gfx::RoundedCornersF radii_;
  bool touched_radii_ = false;
};

// A Peek's motion (zan_peek_motion_policy.h) stepped on its widget's
// compositor and handed to `apply` each frame, the pages behind dimmed and
// shrunk as it goes and put back as it goes away. With no frames to come (no
// compositor, the compositor going, reduced motion) it lands, or ends, at
// once: it never leaves the page locked or the pages behind dimmed. Any of its
// callbacks may destroy it: nothing of it is touched after one that did.
class PeekMotion : public ui::CompositorAnimationObserver {
 public:
  struct Callbacks {
    base::RepeatingCallback<void(const pm::Frame&)> apply;
    base::RepeatingClosure landed;    // the card reached its place: once
    base::RepeatingClosure finished;  // the close ended: once
  };

  PeekMotion(const pm::Rect& panel,
             double viewport_h,
             double room,
             const std::vector<ui::Layer*>& behind,
             bool round,
             Callbacks callbacks)
      : motion_(panel.w, panel.h, viewport_h, room),
        panel_(panel),
        viewport_h_(viewport_h),
        room_(room),
        round_(round),
        callbacks_(std::move(callbacks)) {
    for (ui::Layer* layer : behind) {
      behind_.push_back(std::make_unique<PeekLayerTouch>(layer));
    }
  }
  PeekMotion(const PeekMotion&) = delete;
  PeekMotion& operator=(const PeekMotion&) = delete;
  ~PeekMotion() override { Stop(); }

  // Asked to open: nothing moves till StartArc(); with reduced motion the
  // card is in place at once.
  void BeginOpen(ui::Compositor* compositor, bool reduced) {
    if (reduced) {
      motion_.StartArc(-1e6, Final(), /*has_preview=*/false);
    } else {
      motion_.BeginOpen(NowMs());
    }
    Run(compositor);
  }
  void StartArc(ui::Compositor* compositor,
                const pm::Rect& origin,
                bool has_preview) {
    if (motion_.started()) {
      return;
    }
    motion_.StartArc(NowMs(), origin, has_preview);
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
  void Resize(ui::Compositor* compositor,
              const pm::Rect& panel,
              double viewport_h) {
    panel_ = panel;
    viewport_h_ = viewport_h;
    motion_.Resize(NowMs(), panel.w, panel.h, viewport_h);
    Run(compositor);
  }
  // Ends any motion now: an opening (even one not started) lands, a close
  // ends.
  void Settle() {
    Stop();
    if (!motion_.started()) {
      motion_.StartArc(-1e6, Final(), /*has_preview=*/false);
    } else {
      motion_.Resize(NowMs(), panel_.w, panel_.h, viewport_h_);
    }
    pm::Frame frame;
    Step(NowMs(), &frame);
  }
  pm::Frame Current() const { return motion_.At(NowMs()); }
  bool landed() const { return landed_; }
  bool closing() const { return motion_.closing(); }

  // ui::CompositorAnimationObserver:
  void OnAnimationStep(base::TimeTicks timestamp) override {
    pm::Frame frame;
    if (Step(Ms(timestamp), &frame) && frame.settled) {
      Stop();
    }
  }
  void OnCompositingShuttingDown(ui::Compositor* compositor) override {
    Settle();
  }

 private:
  static double NowMs() { return Ms(base::TimeTicks::Now()); }
  pm::Rect Final() const { return pm::FinalCard(panel_.w, panel_.h, room_); }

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
    }
  }
  void Stop() {
    if (compositor_) {
      compositor_->RemoveAnimationObserver(this);
      compositor_ = nullptr;
    }
  }
  // One frame at `now` into `frame`; false when a callback destroyed this.
  bool Step(double now, pm::Frame* frame) {
    *frame = motion_.At(now);
    for (const auto& touch : behind_) {
      touch->Set(frame->background_scale, frame->background_opacity,
                 round_ && frame->background_scale < 1);
    }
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
  double viewport_h_;
  const double room_;
  const bool round_;
  Callbacks callbacks_;
  std::vector<std::unique_ptr<PeekLayerTouch>> behind_;
  raw_ptr<ui::Compositor> compositor_ = nullptr;
  bool landed_ = false;
  bool finished_ = false;
  base::WeakPtrFactory<PeekMotion> weak_factory_{this};
};

// What Peek's side buttons are drawn as, for each of them.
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

// A side button (Close, Open as Tab, Split View). Drawn by Invar
// (ZanPeekRailWidget), it is a transparent stand-in taking the pointer, the
// keyboard and accessibility, and tells what it is doing; else a stock icon
// button in Zen's colors, Close turning, while confirming, into a red pill
// reading "Confirm" (its glyph, `gap`, then its words cut by its width). A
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

  // Invar draws it: nothing of its own shows, focus ring included.
  void SetTransparent() {
    if (transparent_) {
      return;
    }
    transparent_ = true;
    look_.reset();
    SetImageModel(STATE_NORMAL, ui::ImageModel());
    SetImageModel(STATE_DISABLED, ui::ImageModel());
    SetBackground(nullptr);
    SetText(u"");
    SetInstallFocusRingOnFocus(false);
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

  void SetLook(SkColor fill, SkColor ink, bool confirming, int gap, bool words) {
    // (every frame of a motion asks: only a change is made)
    const Look look{fill, ink, confirming, gap, words};
    if (look_ == look) {
      return;
    }
    look_ = look;
    if (transparent_) {
      transparent_ = false;
      SetInstallFocusRingOnFocus(true);
    }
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
  struct Look {
    SkColor fill, ink;
    bool confirming;
    int gap;
    bool words;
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

  const raw_ref<const gfx::VectorIcon> icon_;
  base::WeakPtr<PeekRailHost> rail_;
  std::optional<Look> look_;
  bool transparent_ = false;
  PeekGesture gesture_;
};

BEGIN_METADATA(ZanPeekRailButton)
END_METADATA

// Card and side buttons, all laid out from one physical layout
// (pm::LayOutRail): the root is never mirrored, so in RTL too the buttons sit
// right of the card, where the room for them is kept. Nothing here is painted
// but the buttons: the card (the clicked element's picture, its shadow, the
// live page) and the pages behind move as compositor layers (PeekMotion).
class ZanPeekRootView : public views::View,
                        public ui::CompositorAnimationObserver,
                        public PeekRailHost {
  METADATA_HEADER(ZanPeekRootView, views::View)

 public:
  struct Callbacks {
    base::RepeatingClosure close, open_as_tab, split, escape;
    base::RepeatingClosure landed;  // the card reached its place
    // The motion back of the close with this generation ended.
    base::RepeatingCallback<void(uint64_t)> closed;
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
    card_->SetPaintToLayer(ui::LAYER_NOT_DRAWN);
    card_->layer()->SetOpacity(0);  // nothing shows before the card moves
    preview_ = card_->AddChildView(std::make_unique<views::ImageView>());
    preview_->SetPaintToLayer();
    preview_->layer()->SetFillsBoundsOpaquely(false);
    preview_->layer()->SetRoundedCornerRadius(
        gfx::RoundedCornersF(kCardRadius));
    preview_->layer()->SetMasksToBounds(true);
    preview_->SetVisible(false);
    content_ = card_->AddChildView(std::make_unique<views::View>());
    content_->SetPaintToLayer(ui::LAYER_NOT_DRAWN);
    // Glance's card shadow (0 3px 8px, 24% black) as a stock shadow box.
    shadow_ = content_->AddChildView(std::make_unique<ShadowFrameView>(
        4, ShadowFrameView::ShadowAlpha{0.24, 0.0, 0.40, 0.0}));
    shadow_->SetShadowCornerRadius(static_cast<int>(kCardRadius));
    shadow_->SetShadowVisible(true);  // (no shadow is made before)
    web_view_ = content_->AddChildView(std::move(web_view));
    const std::array<std::u16string_view, 3> names = {
        kCloseTooltip, kOpenAsTabTooltip, kSplitTooltip};
    const std::array<base::RepeatingClosure, 3> presses = {
        callbacks_.close, callbacks_.open_as_tab, callbacks_.split};
    const std::array<const gfx::VectorIcon*, 3> icons = {
        &vector_icons::kCloseIcon, &kOpenInFullIcon, &kSplitSceneIcon};
    for (size_t i = 0; i < buttons_.size(); ++i) {
      buttons_[i] = AddChildView(std::make_unique<ZanPeekRailButton>(
          presses[i], *icons[i], names[i], GetRailWeakPtr()));
      // (faded in and out with the card's motion)
      buttons_[i]->SetPaintToLayer();
      buttons_[i]->layer()->SetFillsBoundsOpaquely(false);
    }
    AddAccelerator(ui::Accelerator(ui::VKEY_ESCAPE, ui::EF_NONE));
  }
  ZanPeekRootView(const ZanPeekRootView&) = delete;
  ZanPeekRootView& operator=(const ZanPeekRootView&) = delete;
  ~ZanPeekRootView() override {
    StopAnimating();
    motion_.reset();
    ReleaseRail();
  }

  views::WebView* web_view() { return web_view_; }
  bool landed() const { return !motion_ || motion_->landed(); }
  bool can_animate_close() const { return motion_ && !motion_->closing(); }

  // Gives back, at once, everything of the pages behind this Peek's motion
  // changed, before the next Peek reads them; called as every close ends, and
  // as the widget goes.
  void ReleaseLayers() {
    motion_.reset();
    ReleaseRail();
  }

  // Peek asked to open (`behind`: the layers of the pages behind; `round`
  // rounds their corners as they shrink): nothing moves till StartArc().
  void BeginOpen(const std::vector<ui::Layer*>& behind,
                 bool round,
                 int viewport_height,
                 bool reduced) {
    viewport_height_ = viewport_height;
    motion_size_ = size();
    PeekMotion::Callbacks callbacks;
    callbacks.apply = base::BindRepeating(&ZanPeekRootView::ApplyFrame,
                                          base::Unretained(this));
    callbacks.landed = base::BindRepeating(&ZanPeekRootView::OnMotionLanded,
                                           base::Unretained(this));
    callbacks.finished = base::BindRepeating(
        &ZanPeekRootView::OnMotionFinished, base::Unretained(this));
    motion_ = std::make_unique<PeekMotion>(Panel(), viewport_height_, room_,
                                           behind, round, std::move(callbacks));
    motion_->BeginOpen(Compositor(), reduced);
  }

  // The card leaves `origin`; `preview` (may be null) is the clicked element.
  void StartArc(const gfx::RectF& origin, gfx::ImageSkia preview) {
    if (!motion_) {
      return;
    }
    if (!preview.isNull()) {
      preview_->SetImage(ui::ImageModel::FromImageSkia(preview));
    }
    motion_->StartArc(Compositor(),
                      {origin.x(), origin.y(), origin.width(), origin.height()},
                      !preview.isNull());
  }

  // Moves back for the close with `generation`; false when it cannot (the
  // caller ends the close at once).
  bool BeginClose(uint64_t generation) {
    close_generation_ = generation;
    return motion_ && motion_->BeginClose(Compositor());
  }

  // Ends any motion now (an opening lands, a close ends).
  void Settle() {
    if (motion_) {
      motion_->Settle();
    }
  }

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

  // Shown: the side buttons are drawn by Invar where the loaded library can
  // (stock till its first frame is presented; stock again, till Peek hides,
  // once its surface is lost).
  void SetFrameColor(SkColor frame_color) {
    dark_ = color_utils::IsDark(frame_color);
    if (!rail_ && mode_.ShouldAttach() && GetWidget() &&
        ZanPeekRailWidget::IsAvailable()) {
      rail_ = std::make_unique<ZanPeekRailWidget>(
          GetWidget(),
          base::BindOnce(&ZanPeekRootView::SyncRailNow,
                         weak_factory_.GetWeakPtr()),
          base::BindOnce(&ZanPeekRootView::OnRailDrawn,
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
    for (ZanPeekRailButton* button : buttons_) {
      button->CancelGesture();  // nothing pressed carries to the new page
    }
    if (!confirming_ && pill_start_.is_null()) {
      return;
    }
    confirming_ = false;
    pill_start_ = base::TimeTicks();
    buttons_[0]->SetName(kCloseTooltip);
    SyncRail();
  }

  // Lays the side buttons out and gives them their look, from the one layout:
  // on resize, on every step of the Confirm pill and of the card's motion and
  // on a change of theme. They ride on the card (moved, not scaled) and fade
  // with it; hidden, they take no click, focus or accessibility action.
  void SyncRail() {
    SyncRail(motion_ ? motion_->Current() : AwaitingFrame());
  }
  void SyncRail(const pm::Frame& frame) {
    bool lost = false;
    const bool invar = mode_.Sync(RailDrawing(), &lost);
    if (lost) {
      OnRailLost();
    }
    const pm::Pill pill = pm::ConfirmPill(PillProgress(), label_width_);
    const pm::RailLayout layout = CurrentLayout(pill.extra());
    const SkColor accent = Accent();
    const SkColor fill = color_utils::AlphaBlend(
        dark_ ? SkColorSetRGB(0xE2, 0xE2, 0xE2) : SkColorSetRGB(0x1C, 0x1C, 0x1C),
        accent, 0.96f);
    const gfx::PointF column(layout.column.x, layout.column.y);
    const gfx::Vector2d ride = gfx::ToRoundedVector2d(
        CardTransform(frame.card, Final(), gfx::PointF())
            .MapPoint(column + gfx::Vector2dF(frame.rail_offset_x, 0)) -
        column);
    for (size_t i = 0; i < buttons_.size(); ++i) {
      const pm::IntRect& b = layout.buttons[i];
      buttons_[i]->SetBoundsRect(gfx::Rect(b.x, b.y, b.w, b.h) + ride);
      // One the content area is too low for, or the motion hides: not drawn,
      // pressed, tabbed to nor read out.
      buttons_[i]->SetVisible(static_cast<int>(i) < layout.shown &&
                              frame.rail_input);
      buttons_[i]->layer()->SetOpacity(static_cast<float>(frame.rail_opacity));
      const bool close = i == 0;
      if (invar) {
        buttons_[i]->SetTransparent();
      } else {
        buttons_[i]->SetLook(fill, accent, close && confirming_,
                             close ? static_cast<int>(std::lround(pill.gap)) : 0,
                             close && pill.label > 0);
      }
    }
    if (rail_ && GetWidget()) {
      PushRail(frame, layout, pill, accent, ride);
    }
  }

  // views::View:
  void Layout(PassKey) override {
    const gfx::Rect card = CardBounds();
    card_->SetBoundsRect(card);
    preview_->SetBoundsRect(gfx::Rect(card.size()));
    preview_->SetImageSize(card.size());
    content_->SetBoundsRect(gfx::Rect(card.size()));
    shadow_->SetBoundsRect(gfx::Rect(card.size()));
    web_view_->SetBoundsRect(gfx::Rect(card.size()));
    if (motion_ && size() != motion_size_) {
      // A motion under way settles at the new size; a later close starts
      // from the new card.
      motion_size_ = size();
      motion_->Resize(Compositor(), Panel(), viewport_height_);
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
  pm::Rect Panel() const {
    return {0, 0, static_cast<double>(width()), static_cast<double>(height())};
  }
  pm::Rect Final() const { return pm::FinalCard(width(), height(), room_); }
  ui::Compositor* Compositor() {
    return GetWidget() ? GetWidget()->GetCompositor() : nullptr;
  }
  // Before any motion (shown, its opening not begun yet), and after it went:
  // nothing of the card nor its buttons shows or takes input.
  pm::Frame AwaitingFrame() const {
    pm::Frame frame;
    const pm::Rect card = Final();
    frame.card = {card.x, card.y, 1, 1};
    return frame;
  }

  // One frame of the motion on the card, its picture and the side buttons.
  void ApplyFrame(const pm::Frame& frame) {
    card_->SetTransform(
        CardTransform(frame.card, Final(), gfx::PointF(card_->origin())));
    card_->layer()->SetOpacity(frame.background_active ? 1.0f : 0.0f);
    content_->layer()->SetOpacity(static_cast<float>(frame.content_opacity));
    preview_->SetVisible(frame.background_active && !frame.at_rest);
    SyncRail(frame);
  }
  // Invar's surface: where the buttons are (physical screen coordinates, as
  // the root is never mirrored), as faded, and the very gap and words they
  // are as wide as.
  void PushRail(const pm::Frame& frame,
                const pm::RailLayout& layout,
                const pm::Pill& pill,
                SkColor accent,
                const gfx::Vector2d& ride) {
    const bool shown = layout.shown > 0 && frame.rail_input;
    rail_->SetOpacity(shown ? static_cast<float>(frame.rail_opacity) : 0);
    if (!shown) {
      base::DictValue none;
      none.Set("shown", 0);
      rail_->Push(std::move(none), false);
      return;
    }
    const pm::IntRect& s = layout.surface;
    rail_->SetBoundsInScreen(
        gfx::Rect(s.x, s.y, s.w, s.h) + ride +
        GetWidget()->GetWindowBoundsInScreen().OffsetFromOrigin());
    base::DictValue state;
    state.Set("close", buttons_[0]->flags());
    state.Set("expand", buttons_[1]->flags());
    state.Set("split", buttons_[2]->flags());
    state.Set("confirming", confirming_);
    state.Set("pillGap", pill.gap);
    state.Set("pillLabel", pill.label);
    state.Set("pillWords",
              std::min<double>(label_width_, pm::kConfirmLabelMaxWidth));
    // Where the first button is in the surface and how far apart they are:
    // drawn where they are pressed.
    state.Set("left", layout.buttons[0].x - s.x);
    state.Set("top", layout.buttons[0].y - s.y);
    state.Set("gap", layout.gap);
    state.Set("shown", layout.shown);
    state.Set("dark", dark_);
    state.Set("accent", ArgbToRgba(accent));
    state.Set("label", kConfirmLabel);
    rail_->Push(std::move(state), true);
  }

  void SyncRailNow() { SyncRail(); }
  void OnRailDrawn() {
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
  raw_ptr<views::ImageView> preview_ = nullptr;
  raw_ptr<views::View> content_ = nullptr;
  raw_ptr<ShadowFrameView> shadow_ = nullptr;
  raw_ptr<views::WebView> web_view_ = nullptr;
  std::array<raw_ptr<ZanPeekRailButton>, 3> buttons_{};
  std::unique_ptr<PeekMotion> motion_;
  gfx::Size motion_size_;
  int viewport_height_ = 0;
  uint64_t close_generation_ = 0;
  bool dark_ = false;
  bool confirming_ = false;
  base::OneShotTimer confirm_timer_;
  // Bumped when a new page clears the confirmation: an older lapse is not its.
  uint64_t confirm_generation_ = 0;
  base::TimeTicks pill_start_;
  double pill_from_ = 0;
  raw_ptr<ui::Compositor> compositor_ = nullptr;
  std::unique_ptr<ZanPeekRailWidget> rail_;
  base::RepeatingTimer rail_watch_;
  PeekRailMode mode_;
  base::WeakPtrFactory<ZanPeekRootView> weak_factory_{this};
};

BEGIN_METADATA(ZanPeekRootView)
END_METADATA

// An opening: the page takes no input till it lands; first the clicked
// element's bounds and a picture of it are collected (the card grows out of
// it).
struct ZanPeekWidget::Opening {
  uint64_t generation = 0;
  std::optional<content::WebContents::ScopedIgnoreInputEvents> no_input;
  int pending = 0;
  std::optional<gfx::Point> anchor;  // Peek widget coordinates
  gfx::Rect pane;                    // the page clicked in, same coordinates
  std::optional<gfx::RectF> element;
  SkBitmap picture;  // that page, `picture_scale` pixels a DIP
  float picture_scale = 0;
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
      touch_.Set(drop.scale, drop.opacity, false);
    } else {
      touch_.Set(pm::ExpandPulse(t), 1, false);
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
                         std::optional<gfx::Point> anchor_in_screen) {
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
  DidOpen(shown, anchor_in_screen);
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
  }
}

void ZanPeekWidget::DidOpen(bool was_shown,
                            std::optional<gfx::Point> anchor_in_screen) {
  ++open_generation_;
  ShowAndFocus();
  if (!widget_ || !contents_) {
    return;  // closed, or its page taken, re-entrantly: nothing to open
  }
  if (!was_shown) {
    BeginOpening(anchor_in_screen);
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
  // The pages behind dim and shrink live, as compositor layers.
  views::Widget* browser_widget = GetBrowserWidget();
  const std::vector<content::WebContents*> panes = GetVisiblePanes();
  std::vector<ui::Layer*> behind;
  for (content::WebContents* pane : panes) {
    if (ui::Layer* layer = PageLayer(
            browser_widget ? FindWebView(browser_widget->GetRootView(), pane)
                           : nullptr)) {
      behind.push_back(layer);
    }
  }
  const bool reduced = gfx::Animation::PrefersReducedMotion();
  root_view_->BeginOpen(
      behind, /*round=*/!BUILDFLAG(IS_MAC),
      browser_widget ? browser_widget->GetClientAreaBoundsInScreen().height()
                     : 0,
      reduced);
  // Landed already (reduced motion, no compositor): nothing to collect.
  if (opening_ && opening_->generation == generation && widget_) {
    CollectOrigin(generation, anchor_in_screen, panes);
  }
}

void ZanPeekWidget::CollectOrigin(
    uint64_t generation,
    std::optional<gfx::Point> anchor_in_screen,
    const std::vector<content::WebContents*>& panes) {
  // Find the clicked element (the card grows out of it) and take a picture of
  // its page before the card moves.
  auto weak = weak_factory_.GetWeakPtr();
  const gfx::Vector2d origin =
      widget_->GetWindowBoundsInScreen().OffsetFromOrigin();
  if (anchor_in_screen) {
    opening_->anchor = *anchor_in_screen - origin;
  }
  for (content::WebContents* pane : panes) {
    content::RenderWidgetHostView* view = pane->GetRenderWidgetHostView();
    const gfx::Rect bounds = view ? view->GetViewBounds() : gfx::Rect();
    content::RenderFrameHost* frame_host = pane->GetPrimaryMainFrame();
    if (!anchor_in_screen || !bounds.Contains(*anchor_in_screen) ||
        !frame_host->IsRenderFrameLive()) {
      continue;
    }
    opening_->pane = bounds - origin;
    const display::Screen* screen = display::Screen::Get();
    float dsf = screen ? screen->GetDisplayNearestView(pane->GetNativeView())
                             .device_scale_factor()
                       : 1.0f;
    dsf = std::isfinite(dsf) && dsf > 0 ? dsf : 1.0f;
    opening_->pending = 2;
    frame_host->ExecuteJavaScriptInIsolatedWorld(
        ElementRectScript(*anchor_in_screen - bounds.OffsetFromOrigin(), dsf),
        base::BindOnce(
            [](base::WeakPtr<ZanPeekWidget> self, uint64_t gen,
               base::Value value) {
              if (self) {
                self->OnElementFound(gen, RectFromScript(value));
              }
            },
            weak, generation),
        ISOLATED_WORLD_ID_CHROME_INTERNAL);
    view->CopyFromSurface(
        gfx::Rect(), gfx::Size(), kSnapshotTimeout,
        base::BindPostTaskToCurrentDefault(base::BindOnce(
            [](base::WeakPtr<ZanPeekWidget> self, uint64_t gen, int dip_width,
               const content::CopyFromSurfaceResult& result) {
              if (self) {
                auto [picture, scale] = BitmapFromCopy(result, dip_width);
                self->OnPaneCaptured(gen, std::move(picture), scale);
              }
            },
            weak, generation, bounds.width())));
    break;
  }
  if (opening_ && opening_->generation == generation &&
      opening_->pending > 0) {
    opening_deadline_.Start(
        FROM_HERE, kSnapshotTimeout,
        base::BindOnce(&ZanPeekWidget::StartOpeningArc, weak, generation));
  } else {
    StartOpeningArc(generation);
  }
}

void ZanPeekWidget::OnPaneCaptured(uint64_t generation,
                                   SkBitmap picture,
                                   float scale) {
  if (!opening_ || opening_->generation != generation ||
      opening_->pending <= 0) {
    return;
  }
  opening_->picture = std::move(picture);
  opening_->picture_scale = scale;
  if (--opening_->pending == 0) {
    StartOpeningArc(generation);
  }
}

void ZanPeekWidget::OnElementFound(uint64_t generation,
                                   std::optional<gfx::RectF> rect_in_pane) {
  if (!opening_ || opening_->generation != generation ||
      opening_->pending <= 0) {
    return;
  }
  if (rect_in_pane) {
    rect_in_pane->Offset(opening_->pane.x(), opening_->pane.y());
    opening_->element = rect_in_pane;
  }
  if (--opening_->pending == 0) {
    StartOpeningArc(generation);
  }
}

void ZanPeekWidget::StartOpeningArc(uint64_t generation) {
  if (!opening_ || opening_->generation != generation || !root_view_) {
    return;
  }
  opening_deadline_.Stop();
  opening_->pending = 0;
  // From the element (its picture under the page as it fades in), else from
  // the point, else from the middle.
  gfx::RectF origin(root_view_->width() / 2.0f, root_view_->height() / 2.0f,
                    0, 0);
  if (opening_->anchor) {
    origin = gfx::RectF(gfx::PointF(*opening_->anchor), gfx::SizeF());
  }
  gfx::ImageSkia preview;
  if (opening_->element) {
    // Only what of it is in the page clicked in (a page's script may say
    // anything): none, and the card grows out of the point.
    gfx::RectF element = *opening_->element;
    element.Intersect(gfx::RectF(opening_->pane));
    if (!element.IsEmpty()) {
      origin = element;
      gfx::Rect src = gfx::ToEnclosingRect(element);
      src.Offset(-opening_->pane.x(), -opening_->pane.y());
      src.Intersect(gfx::Rect(opening_->pane.size()));
      preview = CopySubset(opening_->picture, opening_->picture_scale, src);
    }
  }
  opening_->picture.reset();  // the whole page's pixels go now
  root_view_->StartArc(origin, std::move(preview));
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
    web_view_->RequestFocus();
    contents_->Focus();
  }
}

void ZanPeekWidget::CancelOpening() {
  landing_deadline_.Stop();
  opening_deadline_.Stop();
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
  callbacks.escape = base::BindRepeating(&ZanPeekWidget::OnEscape, weak);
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

void ZanPeekWidget::PromoteFromButton(bool split) {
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
    CloseInternal(CloseKind::kTornDown);
  } else if (widget == browser_widget_) {
    // The browser window is closing, its compositor with it: Peek goes at
    // once, nothing moving on it any more.
    ++afterglow_generation_;
    afterglow_deadline_.Stop();
    afterglow_.reset();
    CloseInternal(CloseKind::kAtOnce);
  }
}

}  // namespace zan
