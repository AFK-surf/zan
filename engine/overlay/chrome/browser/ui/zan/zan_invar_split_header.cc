#include "chrome/browser/ui/zan/zan_invar_split_header.h"

#include <algorithm>
#include <array>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/memory/raw_ptr.h"
#include "base/no_destructor.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/bind_post_task.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "base/values.h"
#include "build/build_config.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/tabs/tab_enums.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/zan/zan_copy_url_policy.h"
#include "chrome/browser/ui/zan/zan_drm_tab_helper.h"
#include "chrome/browser/ui/zan/zan_drm_w2_policy.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "chrome/browser/ui/zan/zan_live_pages_pool.h"
#include "chrome/browser/ui/zan/zan_pane_drag.h"
#include "chrome/browser/ui/zan/zan_peek_motion_policy.h"
#include "chrome/browser/ui/zan/zan_peek_widget.h"
#include "chrome/browser/ui/zan/zan_split_header_color_policy.h"
#include "chrome/browser/ui/zan/zan_split_header_policy.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "chrome/browser/ui/zan/zan_top_toolbar_host_policy.h"
#include "components/sessions/content/session_tab_helper.h"
#include "components/tabs/public/split_tab_data.h"
#include "components/tabs/public/tab_interface.h"
#include "components/viz/common/frame_sinks/copy_output_result.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/render_widget_host.h"
#include "content/public/browser/render_widget_host_observer.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "third_party/blink/public/common/input/web_input_event.h"
#include "third_party/blink/public/common/input/web_keyboard_event.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "ui/base/clipboard/clipboard_buffer.h"
#include "ui/base/clipboard/scoped_clipboard_writer.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/compositor/layer.h"
#include "ui/compositor/layer_solid_color.h"
#include "ui/compositor/layer_type.h"
#include "ui/gfx/geometry/rounded_corners_f.h"
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/widget/widget.h"
#include "url/gurl.h"

#if BUILDFLAG(IS_MAC)
#include "chrome/browser/ui/zan/zan_overlay_widget.h"
#include "chrome/browser/ui/zan/zan_remote_gpu_mac.h"
#elif BUILDFLAG(IS_WIN)
#include "chrome/browser/ui/zan/zan_overlay_widget.h"
#include "chrome/browser/ui/zan/zan_remote_gpu_win.h"
#endif

namespace zan {
namespace {

constexpr int kSplitHeaderId = 0x5A414E53;
constexpr char kKind[] = "split_header";
constexpr base::TimeDelta kPeekHeaderColorDeadline = base::Milliseconds(400);
constexpr base::TimeDelta kPeekHeaderDrawDeadline = base::Milliseconds(250);

class ZanInvarSplitHeader;
std::vector<ZanInvarSplitHeader*>& LiveHeaders() {
  static base::NoDestructor<std::vector<ZanInvarSplitHeader*>> headers;
  return *headers;
}

class ZanInvarSplitHeader final
    : public views::View,
      public content::WebContentsObserver,
      public content::RenderWidgetHost::InputEventObserver,
      public content::RenderWidgetHostObserver {
  METADATA_HEADER(ZanInvarSplitHeader, views::View)

 public:
  explicit ZanInvarSplitHeader(BrowserWindowInterface* browser)
      : browser_(browser->GetWeakPtr()) {
    SetID(kSplitHeaderId);
    SetVisible(false);
    stand_in_ = AddChildView(std::make_unique<views::View>());
    stand_in_->SetCanProcessEventsWithinSubtree(false);
    stand_in_->SetPaintToLayer(ui::LAYER_SOLID_COLOR);
    stand_in_->SetVisible(false);
    host_ = AddChildView(std::make_unique<views::NativeViewHost>());
    anchor_ = AddChildView(std::make_unique<views::View>());
    anchor_->SetCanProcessEventsWithinSubtree(false);
    LiveHeaders().push_back(this);
  }
  ~ZanInvarSplitHeader() override {
    Release();
    std::erase(LiveHeaders(), this);
  }

  // The UI library that draws the header, as Peek has it too; null for none.
  static ZanInvarLoader* LoaderThatDraws(bool on_peek) {
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
    ZanInvarLoader* const loader = ZanInvarLoader::ForSurface(kKind);
#else
    ZanInvarLoader* const loader = ZanInvarLoader::Get();
#endif
    return loader->EnsureLoaded() && loader->attach_ex() &&
                   UseNativeSplitHeader(loader->capabilities(), IsShellEnabled(), true) &&
                   (!on_peek || (loader->capabilities() & ZAN_INVAR_CAP_PEEK_BAR))
               ? loader
               : nullptr;
  }

  bool mounted() const { return surface_ > 0; }
  const content::WebContents* page() const { return web_contents_.get(); }
  SkColor ground() const {
    return sampled_bg_ ? (0xFF000000u | *sampled_bg_)
                       : SplitHeaderGround(is_active_, dark_mode_, is_private_);
  }
  // Whether the header is drawn by the browser's own compositor, and so moves
  // with its pane's layer; else it is a native child above every layer.
  bool composited() const {
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
    return loader_ && loader_ == ZanInvarLoader::RemoteIfLoaded();
#else
    return false;
#endif
  }

  // Whether it was drawn: its first frame is on its layer, seen with the next
  // one of the window (never known for a native child).
  bool presented() const {
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
    return mounted() && !awaits_color_ &&
           (!composited() || (on_peek() ? drawn_ : RemoteLayerWidth(loader_, surface_) > 0));
#else
    return mounted();
#endif
  }

  int width_on_screen() const {
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
    return composited() && mounted() ? RemoteLayerWidth(loader_, surface_) : 0;
#else
    return 0;
#endif
  }

  // On the Peek card (CreatePeekHeader).
  void BecomePeek(base::RepeatingCallback<bool(SplitHeaderIntent)> takes) {
    on_peek_ = true;
    takes_ = std::move(takes);
    awaits_color_ = true;
    color_deadline_.Start(FROM_HERE, kPeekHeaderColorDeadline,
                          base::BindOnce(&ZanInvarSplitHeader::StopAwaitingColor,
                                         base::Unretained(this)));
    SetPaintToLayer(ui::LAYER_NOT_DRAWN);
    layer()->SetMasksToBounds(true);
    for (const ZanInvarSplitHeader* h : LiveHeaders()) {
      if (h != this && h->browser() == browser()) {
        sidebar_ = h->sidebar_;
        dark_mode_ = h->dark_mode_;
        is_private_ = h->is_private_;
        break;
      }
    }
  }
  // On the Live Pages floating card (CreateLivePageHeader).
  void BecomeLivePage(base::RepeatingCallback<bool(SplitHeaderIntent)> takes) {
    live_page_ = true;
    takes_ = std::move(takes);
  }
  bool on_peek() const { return on_peek_; }
  bool on_live_page() const { return live_page_; }
  int UpdateLivePage(const LivePageHeaderLook& look) {
    live_look_ = look;
    dark_mode_ = look.dark;
    is_active_ = true;
    is_private_ = false;
    top_radii_ = gfx::RoundedCornersF(look.corner_radius, look.corner_radius, 0.0f, 0.0f);
    if (!browser_ || !IsShellEnabled() || !GetWidget()) {
      Release();
      SetVisible(false);
      return 0;
    }
    if (!mounted() && !Mount()) {
      SetVisible(false);
      return 0;
    }
    SetVisible(true);
    SetTopCorners(top_radii_);
    Push();
    return kSplitHeaderHeight;
  }
  void ReleaseLivePage() {
    Release();
    SetVisible(false);
  }
  // Drawn, or in a moment: a page that is drawn says its color then, one still
  // on its way may take any time.
  bool presents_soon() const {
    return !presented() && sampled_bg_.has_value();
  }
  bool awaits_color() const { return awaits_color_ && composited(); }
  void OnColorSettled(base::OnceClosure settled) { color_settled_ = std::move(settled); }
  // Known, or waited for long enough.
  void SettleColor() {
    if (std::exchange(awaits_color_, false) && color_settled_) std::move(color_settled_).Run();
  }
  void StopAwaitingColor() {
    SettleColor();
    Push();
  }
  // What is drawn takes the place of the plain ground, of the same color.
  void Reveal() {
    drawn_ = true;
    color_deadline_.Stop();
    if (host_->layer()) host_->layer()->SetOpacity(1);
  }
  void UpdatePeek(content::WebContents* wc, const PeekHeaderLook& look) {
    look_ = look;
    UpdateState(wc, /*is_in_split=*/true, look.active);
  }
  void SetDrawnWidth(int width) {
    if (drawn_width_ == width) return;
    drawn_width_ = width;
    Sync();
  }
  void SetAtRest(bool at_rest) {
    if (at_rest_ == at_rest) return;
    at_rest_ = at_rest;
    SetCarried(!at_rest_ || aside_);
    // (a native view is placed through its ancestors' transforms)
    if (at_rest) host_->InvalidateLayout();
  }
  void SetAside(bool aside) {
    aside_ = aside;
    SetCarried(!at_rest_ || aside_);
  }
  BrowserWindowInterface* browser() const { return browser_.get(); }

  bool UpdateState(content::WebContents* wc, bool is_in_split, bool is_active) {
    const bool was_visible = GetVisible() && mounted();
    const bool wc_changed = web_contents_.get() != wc;
    if (wc_changed) EndPaneDrag();
    web_contents_ = wc ? wc->GetWeakPtr() : nullptr;
    is_active_ = is_active;
    if (!browser_ || !is_in_split || !IsShellEnabled() || !GetWidget()) {
      Release();
      SetVisible(false);
      return was_visible;
    }
    if (!mounted() && !Mount()) {
      SetVisible(false);
      return was_visible;
    }
    SetVisible(true);
    if (wc_changed || web_contents() != wc) {
      BindWebContentsForSampling(wc);
    }
    Push();
    return !was_visible;
  }

  void ApplyThemeAndRefresh(base::WeakPtr<ZanInvarSidebar> sidebar,
                            bool dark_mode, bool is_private) {
    if (on_live_page()) return;
    const bool dark_changed = dark_mode_ != dark_mode;
    sidebar_ = std::move(sidebar);
    dark_mode_ = dark_mode;
    is_private_ = is_private;
    if (mounted() && GetVisible()) {
      Push();
      if (dark_changed) ScheduleSample(kSplitHeaderNavSampleMs);
    }
  }

  void SetTopCorners(const gfx::RoundedCornersF& top_radii) {
    top_radii_ = top_radii;
    stand_in_->layer()->SetRoundedCornerRadius(top_radii);
    if (!mounted()) return;
    if (on_peek() && composited()) {
      // (cut here, not where it is drawn: that is another width on the way)
      layer()->SetRoundedCornerRadius(top_radii_);
      Push();
      return;
    }
    host_->SetNativeViewCornerRadii(top_radii_);
#if BUILDFLAG(IS_MAC)
    if (host_->layer()) host_->layer()->SetRoundedCornerRadius(top_radii_);
#endif
    Push();
  }
  float top_corner_radius_dip() const { return top_radii_.upper_left(); }

  void Sync() {
    if (!mounted() || !GetWidget()) return;
    auto weak = weak_.GetWeakPtr();
    stand_in_->SetBoundsRect(GetLocalBounds());
    if (carried_ && !composited()) return;
    gfx::Rect drawn = GetLocalBounds();
    if (drawn_width_ > 0) drawn.set_width(drawn_width_);
    host_->SetBoundsRect(drawn);
    if (!weak) return;
    SyncInvarNativeViewBoundsPlatform(host_, loader_->native_view()(surface_),
                                      0, 0, false, false, false, 0, kSplitHeaderHeight);
    if (!weak) return;
    SetTopCorners(top_radii_);
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
    SyncRemoteLayer(loader_, surface_, host_, 0);
    if (on_peek() && composited() && !drawn_ && host_->layer()) {
      host_->layer()->SetOpacity(static_cast<float>(peek_motion::kUnseen));  // (till Reveal)
    }
#endif
    synced_ = true;
    Push();
  }

  void RemovedFromWidget() override { Release(); views::View::RemovedFromWidget(); }
  void VisibilityChanged(views::View* from, bool visible) override {
    views::View::VisibilityChanged(from, visible);
    if (visible) {
      Sync();
      if (mounted() && !on_live_page() && (!sampled_bg_.has_value() || sample_dirty_)) {
        ScheduleSample(kSplitHeaderThemeSampleMs);
      }
    } else {
      CancelSampling();
    }
  }
  void Layout(PassKey) override {
    LayoutSuperclass<views::View>(this);
    const gfx::Size sz = size();
    const bool resized = sz != last_layout_size_;
    last_layout_size_ = sz;
    Sync();
    if (resized && mounted() && !on_live_page() && GetVisible() && !sz.IsEmpty()) {
      ScheduleSample(kSplitHeaderResizeSettleMs);
    }
  }

  // content::WebContentsObserver (pure event-driven triggers; zero polling):
  void DidFirstVisuallyNonEmptyPaint() override { ScheduleSample(0); }
  void DidFinishLoad(content::RenderFrameHost* rfh, const GURL&) override {
    if (rfh && rfh->IsInPrimaryMainFrame()) {
      ScheduleSample(kSplitHeaderLoadSettleMs);
    }
  }
  void DidFinishNavigation(content::NavigationHandle* handle) override {
    if (handle && handle->IsInPrimaryMainFrame() && handle->HasCommitted()) {
      ScheduleSample(kSplitHeaderNavSampleMs);
    }
  }
  void DidChangeThemeColor() override { ScheduleSample(kSplitHeaderThemeSampleMs); }
  void OnBackgroundColorChanged() override {
    if (GuessGround()) Push();
    ScheduleSample(kSplitHeaderThemeSampleMs);
  }
  void DidChangeVerticalScrollDirection(viz::VerticalScrollDirection) override {
    ScheduleSample(kSplitHeaderScrollSettleMs);
  }
  void RenderFrameHostChanged(content::RenderFrameHost*,
                              content::RenderFrameHost*) override {
    RebindRwhObserver();
  }
  void RenderViewReady() override { RebindRwhObserver(); }
  void WebContentsDestroyed() override {
    DetachRwhObserver();
    CancelSampling();
    sampled_bg_.reset();
  }

  // content::RenderWidgetHost::InputEventObserver:
  void OnInputEvent(const content::RenderWidgetHost&,
                    const blink::WebInputEvent& event,
                    InputEventSource) override {
    switch (event.GetType()) {
      case blink::WebInputEvent::Type::kMouseWheel:
      case blink::WebInputEvent::Type::kGestureScrollUpdate:
      case blink::WebInputEvent::Type::kGestureScrollEnd:
        ScheduleSample(kSplitHeaderScrollSettleMs);
        break;
      case blink::WebInputEvent::Type::kGestureFlingStart:
        ScheduleSample(kSplitHeaderSmoothScrollSettleMs);
        break;
      case blink::WebInputEvent::Type::kMouseUp:
        // Covers scrollbar release, in-page anchor jumps, SPA theme toggles, and
        // click-triggered smooth scrolls with zero idle/video overhead.
        ScheduleSample(kSplitHeaderSmoothScrollSettleMs);
        break;
      case blink::WebInputEvent::Type::kRawKeyDown:
      case blink::WebInputEvent::Type::kKeyDown:
        if (IsSplitHeaderScrollKeyCode(
                static_cast<const blink::WebKeyboardEvent&>(event)
                    .windows_key_code)) {
          ScheduleSample(kSplitHeaderSmoothScrollSettleMs);
        }
        break;
      default:
        break;
    }
  }

  // content::RenderWidgetHostObserver:
  void RenderWidgetHostDestroyed(content::RenderWidgetHost* rwh) override {
    if (rwh == observed_rwh_) DetachRwhObserver();
  }

  // The held pane's tab leaves the Split View next: the pane that stays is the
  // one to show then.
  bool AnswerPaneDrag(pane_drag::Answer answer) {
    if (!drag_) return false;
    auto weak = weak_.GetWeakPtr();
    ZanInvarSplitHeader* sibling =
        answer == pane_drag::Answer::kLeaves ? Sibling() : nullptr;
    auto* model = browser_ ? browser_->GetTabStripModel() : nullptr;
    if (sibling && model) {
      const int idx = model->GetIndexOfWebContents(sibling->web_contents_.get());
      if (idx != TabStripModel::kNoTab && idx != model->active_index())
        model->ActivateTabAt(idx);
    }
    if (weak && drag_) drag_->OnSidebarAnswer(answer);
    return true;
  }

 private:
  ZanInvarSplitHeader* Sibling() const {
    for (ZanInvarSplitHeader* h : LiveHeaders()) {
      if (h != this && !h->on_live_page() && h->browser() == browser() && h->mounted() &&
          h->GetVisible() && h->parent() && parent() &&
          h->parent()->parent() == parent()->parent())
        return h;
    }
    return nullptr;
  }

  bool BeginPaneDrag(const gfx::Point& at) {
    ZanInvarSplitHeader* sibling = Sibling();
    content::WebContents* wc = web_contents_.get();
    if (drag_ || !sibling || sibling->drag_ || !sidebar_ || !wc) return false;
    // (the sidebar's own id for a tab, not the handle this header is told; kept,
    // so the sidebar is told of the end even when the page went first)
    drag_tab_id_ = sessions::SessionTabHelper::IdForTab(wc).id();
    gfx::Point grab = at;
    views::View::ConvertPointToTarget(this, parent(), &grab);
    ZanPaneDrag::Callbacks callbacks;
    callbacks.over_sidebar = base::BindRepeating(
        [](base::WeakPtr<ZanInvarSidebar> sidebar, const gfx::Point& at) {
          return sidebar && sidebar->TakesPaneAt(at);
        },
        sidebar_);
    callbacks.tell_sidebar = base::BindRepeating(
        &ZanInvarSplitHeader::TellSidebar, base::Unretained(this));
    callbacks.finished = base::BindOnce(&ZanInvarSplitHeader::OnPaneDragFinished,
                                        weak_.GetWeakPtr());
    // (the compact header's curtain has layers of its own on the panes)
    HoldCompactCurtainForBrowser(browser(), true);
    // (before the panes are scaled: a native header is moved in window terms)
    SetCarried(true);
    sibling->SetCarried(true);
    drag_ = std::make_unique<ZanPaneDrag>(
        parent(), sibling->parent(), grab,
        top_radii_.upper_left() > 0.0f ? top_radii_.upper_left() : 8.0f,
        std::move(callbacks));
    if (!drag_->Start()) {
      EndPaneDrag();
      return false;
    }
    return true;
  }

  void TellSidebar(ZanPaneDrag::Phase phase, const gfx::Point& at) {
    if (!sidebar_) return;
    sidebar_->PushPaneDrag(drag_tab_id_,
                           phase == ZanPaneDrag::Phase::kMove   ? "move"
                           : phase == ZanPaneDrag::Phase::kDrop ? "drop"
                                                                : "leave",
                           at);
  }

  void OnPaneDragFinished(bool trade) {
    EndPaneDrag();
    auto* model = browser_ ? browser_->GetTabStripModel() : nullptr;
    content::WebContents* wc = web_contents_.get();
    if (!trade || !model || !wc || !parent() || !parent()->parent()) return;
    const int idx = model->GetIndexOfWebContents(wc);
    const auto split = idx == TabStripModel::kNoTab ? std::nullopt
                                                    : model->GetSplitForTab(idx);
    if (!split) return;
    auto weak = weak_.GetWeakPtr();
    // Each pane keeps its size, so neither page is laid out again.
    model->UpdateSplitRatio(
        *split, 1.0 - model->GetSplitData(*split)->visual_data()->split_ratio());
    if (!weak || !model->ContainsSplit(*split)) return;
    model->ReverseTabsInSplit(*split);
    if (!weak || !parent() || !parent()->parent()) return;
    parent()->parent()->InvalidateLayout();
    if (GetWidget()) GetWidget()->LayoutRootViewIfNecessary();
  }

  // Off at once, wherever it is; nothing when there is none.
  // Either pane's header may ask: the one held, or its sibling.
  void EndPaneDrag() {
    if (!drag_) {
      if (!carried_) return;
      for (ZanInvarSplitHeader* h : LiveHeaders()) {
        if (h->drag_ && h->browser() == browser()) {
          h->EndPaneDrag();
          return;
        }
      }
      return;
    }
    const bool sidebar_holds = drag_->sidebar_holds();
    drag_.reset();
    for (ZanInvarSplitHeader* h : LiveHeaders()) {
      if (h->browser() == browser()) h->SetCarried(false);
    }
    HoldCompactCurtainForBrowser(browser(), false);
    if (sidebar_holds) TellSidebar(ZanPaneDrag::Phase::kLeave, gfx::Point());
  }

  void SetCarried(bool carried) {
    if (carried_ == carried) return;
    carried_ = carried;
    if (!mounted() || !GetWidget() || composited()) return;
    if (!carried) {
      Sync();
      return;
    }
    // A native header would stay behind, above both panes: it waits out of the
    // window (never hidden, it has the mouse), its ground alone seen in its place.
    gfx::Rect away = GetLocalBounds();
    away.Offset(0, -2 * GetWidget()->GetWindowBoundsInScreen().height());
    host_->SetBoundsRect(away);
    SyncInvarNativeViewBoundsPlatform(host_, loader_->native_view()(surface_),
                                      0, 0, false, false, false, 0, kSplitHeaderHeight);
  }

  uint64_t Key() const { return reinterpret_cast<uint64_t>(this); }

  bool Mount() {
    loader_ = LoaderThatDraws(on_peek() || on_live_page());
    if (!loader_) return false;
    static constexpr ZanInvarHostVtable kHost = {sizeof(ZanInvarHostVtable), 0, &Invoke, nullptr, nullptr};
    const auto attach = [&] {
      return loader_->attach_ex()(kKind, sizeof(kKind) - 1, /*clear_bg=*/1, 0, &kHost, this);
    };
    int id = attach();
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
    const bool remote = loader_ == ZanInvarLoader::RemoteIfLoaded();
    while (id <= 0 && remote && ZanOverlayWidget::ReclaimHiddenFor(loader_)) id = attach();
#endif
    if (id <= 0) return false;
    if (!AttachInvarNativeViewPlatform(host_, loader_->native_view()(id), true, Key())) {
      loader_->detach()(id);
      return false;
    }
    surface_ = id;
    synced_ = watched_ = drawn_ = false;
#if BUILDFLAG(IS_MAC)
    if (remote) {
      if (!host_->layer()) host_->SetPaintToLayer();
      host_->layer()->SetFillsBoundsOpaquely(false);
    }
#elif BUILDFLAG(IS_WIN)
    if (remote) {
      remote_fallback_sub_ = RegisterWinRemoteFallbackCallback(
          base::BindRepeating(&ZanInvarSplitHeader::OnWinRemoteFallback,
                              weak_.GetWeakPtr()));
    }
#endif
    SetTopCorners(top_radii_);
    // (Peek's card shows before the header's first frame)
    stand_in_->SetVisible(!composited() || on_peek());
    return true;
  }

  void Release() {
    EndPaneDrag();
    ResetSampling();
    if (!mounted()) return;
    carried_ = false;
    const int id = std::exchange(surface_, -1);
    weak_.InvalidateWeakPtrs();
    last_.clear();
#if BUILDFLAG(IS_WIN)
    remote_fallback_sub_ = {};
#endif
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
    SyncRemoteLayer(loader_, id, nullptr, 0);
#endif
    ZanInvarLoader* owner = loader_.get();
    loader_ = nullptr;
    DetachInvarNativeViewPlatform(host_, owner->native_view()(id));
    owner->detach()(id);
  }

#if BUILDFLAG(IS_WIN)
  void OnWinRemoteFallback() {
    remote_fallback_sub_ = {};
    if (!mounted() || !loader_ || loader_ == ZanInvarLoader::Get()) return;
    Release();
    SetVisible(false);
  }
#endif

  void Push() {
    if (!mounted() || !browser_ || !GetWidget()) return;
    if (on_live_page()) {
      base::DictValue snap;
      snap.Set("livePage", true);
      snap.Set("title", live_look_.title);
      snap.Set("dark", live_look_.dark);
      snap.Set("darkMode", live_look_.dark);
      snap.Set("active", true);
      snap.Set("isPrivate", false);
      snap.Set("railOnRight", live_look_.rail_on_right);
      snap.Set("canSplit", live_look_.can_split);
      snap.Set("pinDisabledReason", live_look_.pin_disabled_reason);
      snap.Set("canReload", live_look_.can_reload);
      snap.Set("canOpenAsTab", live_look_.can_open_as_tab);
      snap.Set("canClose", live_look_.can_close);
      snap.Set("cornerRadius", static_cast<double>(live_look_.corner_radius));
      stand_in_->layer()->AsSolidColor()->SetColor(
          SkColor4f::FromColor(ground()));
      auto json = base::WriteJson(snap);
      if (json && *json != last_) {
        last_ = *json;
        loader_->push_snapshot()(surface_, json->data(), json->size());
      }
      return;
    }
    content::WebContents* wc = web_contents_.get();
    // (first with the page's color, bound after the mount: else drawn without, it fades to it)
    if (web_contents() != wc) return;
    base::DictValue snap;
    GURL url = (wc && !IsEmptyPlaceholderTab(wc)) ? wc->GetVisibleURL() : GURL();
    std::string title = wc ? base::UTF16ToUTF8(wc->GetTitle()) : std::string();
    bool can_back = wc && wc->GetController().CanGoBack();
    bool can_forward = wc && wc->GetController().CanGoForward();
    bool loading = wc && wc->IsLoading();
    auto* drm = wc ? ZanDrmTabHelper::FromWebContents(wc) : nullptr;
    if (drm && drm->snapshot().in_container) {
      DrmEffectiveTabFields base_fields;
      base_fields.url = url.spec();
      base_fields.title = title;
      base_fields.can_go_back = can_back;
      base_fields.can_go_forward = can_forward;
      base_fields.is_loading = loading;
      const DrmEffectiveTabFields merged = MergeDrmTabDisplayFields(
          base_fields, drm->snapshot(), drm->user_muted());
      if (!merged.url.empty()) {
        url = GURL(merged.url);
      }
      title = merged.title;
      can_back = merged.can_go_back;
      can_forward = merged.can_go_forward;
      loading = merged.is_loading;
    }
    if (drm && !on_peek()) {  // (its card is the sidebar's, for a tab)
      snap.Set("drm", BuildDrmSnapshotDict(drm->snapshot()));
    }
    snap.Set("url", url.spec());
    snap.Set("host", url.has_port() ? url.GetHost() + ":" + url.GetPort() : url.GetHost());
    snap.Set("title", title);
    snap.Set("canGoBack", can_back);
    snap.Set("canGoForward", can_forward);
    snap.Set("loading", loading);
    snap.Set("isSecure", !url.SchemeIs("http"));
    snap.Set("active", is_active_);
    snap.Set("darkMode", dark_mode_);
    snap.Set("isPrivate", is_private_);
    const bool peek = on_peek() && look_.peek;
    snap.Set("paneDragV1", !peek);
    if (peek) {
      snap.Set("peek", true);
      snap.Set("canSplit", look_.can_split);
    } else {
      snap.Set("canPeek", ZanPeekWidget::CanReturn(browser_.get(), wc));
    }
    snap.Set("cornerRadius", static_cast<double>(
        top_radii_.upper_left() > 0.0f ? top_radii_.upper_left() : 8.0f));
    if (sampled_bg_.has_value()) {
      snap.Set("pageBg", static_cast<int>(*sampled_bg_));
    }
    if (wc && browser_->GetTabStripModel()) {
      const int idx = browser_->GetTabStripModel()->GetIndexOfWebContents(wc);
      if (idx != TabStripModel::kNoTab) {
        if (auto* tab = browser_->GetTabStripModel()->GetTabAtIndex(idx))
          snap.Set("tabId", static_cast<int>(tab->GetHandle().raw_value()));
      }
    }
    stand_in_->layer()->AsSolidColor()->SetColor(
        SkColor4f::FromColor(ground()));
    if (awaits_color_ && !sampled_bg_) return;
    SettleColor();
    auto json = base::WriteJson(snap);
    if (json && *json != last_) {
      last_ = *json;
      loader_->push_snapshot()(surface_, json->data(), json->size());
    }
    WatchDraw();
  }
  // Till what was first pushed to Peek's header is on screen.
  void WatchDraw() {
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
    if (!on_peek() || !composited() || !synced_ || std::exchange(watched_, true)) return;
    WatchRemotePresentation(
        loader_, surface_,
        base::BindRepeating(
            [](base::WeakPtr<ZanInvarSplitHeader> self) {
              if (self && self->mounted() && RemoteLayerPresented(self->loader_, self->surface_)) {
                self->Reveal();
                // (or each new width would take its texture for a new receipt)
                WatchRemotePresentation(self->loader_, self->surface_, {});
              }
            },
            weak_.GetWeakPtr()));
    // (seen by then, whatever became of it)
    color_deadline_.Start(FROM_HERE, kPeekHeaderDrawDeadline,
                          base::BindOnce(&ZanInvarSplitHeader::Reveal, base::Unretained(this)));
#endif
  }

  static void Invoke(void* ctx, uint64_t req, const char* method, uint32_t len,
                     const char* json, uint32_t size) {
    auto* self = static_cast<ZanInvarSplitHeader*>(ctx);
    if (!self->mounted()) return;
    const bool valid = method && json && len <= 64 && size <= 1024;
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&ZanInvarSplitHeader::Dispatch, self->weak_.GetWeakPtr(), req,
                                  valid ? std::string(method, len) : "",
                                  valid ? std::string(json, size) : ""));
  }

  void Dispatch(uint64_t req, std::string method, std::string json) {
    auto weak = weak_.GetWeakPtr();
    const bool ok = RunIntent(method, json);
    if (weak && req) loader_->invoke_reply()(surface_, req, ok, ok ? "true" : "false", ok ? 4 : 5);
  }

  bool RunIntent(const std::string& method, const std::string& json) {
    auto args = base::JSONReader::ReadDict(json, base::JSON_PARSE_RFC);
    if (on_live_page()) {
      if (!IsDrawn() || !args) return false;
      const SplitHeaderAnchor r{args->FindInt("x").value_or(-1), args->FindInt("y").value_or(-1),
                                args->FindInt("w").value_or(-1), args->FindInt("h").value_or(-1)};
      const auto intent = SplitHeaderRoute(method, args->size(), r, width());
      if (!intent) return false;
      return !takes_.is_null() && takes_.Run(*intent);
    }
    // (a drag ends however it finds the window: hidden, it would hang on)
    if (drag_ && args && args->empty()) {
      if (method == "endPaneDrag") {
        drag_->Release();
        return true;
      }
      if (method == "cancelPaneDrag") {
        drag_->Cancel();
        return true;
      }
    }
    auto* model = browser_ ? browser_->GetTabStripModel() : nullptr;
    content::WebContents* wc = web_contents_.get();
    if (!model || !wc || !IsDrawn() || !args) return false;
    // (Peek's page is in no tab)
    const int idx = model->GetIndexOfWebContents(wc);
    if (idx == TabStripModel::kNoTab && !on_peek()) return false;
    const SplitHeaderAnchor r{args->FindInt("x").value_or(-1), args->FindInt("y").value_or(-1),
                              args->FindInt("w").value_or(-1), args->FindInt("h").value_or(-1)};
    const auto intent = SplitHeaderRoute(method, args->size(), r, width());
    if (!intent) return false;
    if (on_peek() && takes_.Run(*intent)) return true;  // (this may be gone)
    auto weak = weak_.GetWeakPtr();
    auto restore_active_focus = [&] {
#if BUILDFLAG(IS_WIN)
      if (weak && sidebar_ && !on_peek()) {
        sidebar_->RestoreWinFocusAfterChromeAction();
      }
#endif
    };
    switch (*intent) {
      case SplitHeaderIntent::kActivate:
        if (model->active_index() != idx) model->ActivateTabAt(idx);
        restore_active_focus();
        return true;
      case SplitHeaderIntent::kBack:
        if (!DrmTabGoBack(wc) && wc->GetController().CanGoBack()) {
          wc->GetController().GoBack();
        }
        restore_active_focus();
        return true;
      case SplitHeaderIntent::kForward:
        switch (ResolveSplitHeaderForwardAction(
            DrmTabCanGoForward(wc), wc->GetController().CanGoForward())) {
          case SplitHeaderForwardAction::kDrmContainer:
            DrmTabGoForward(wc);
            break;
          case SplitHeaderForwardAction::kChromium:
            if (!DrmTabGoForward(wc)) {
              wc->GetController().GoForward();
            }
            break;
          case SplitHeaderForwardAction::kNone:
            break;
        }
        restore_active_focus();
        return true;
      case SplitHeaderIntent::kReload:
        if (!DrmTabReload(wc, /*bypass_cache=*/false)) {
          wc->GetController().Reload(content::ReloadType::NORMAL, true);
        }
        restore_active_focus();
        return true;
      case SplitHeaderIntent::kStop:
        if (!DrmTabStop(wc)) {
          wc->Stop();
        }
        restore_active_focus();
        return true;
      case SplitHeaderIntent::kCopy: {
        if (IsEmptyPlaceholderTab(wc)) return false;
        const std::optional<std::string> drm_url = DrmTabVisibleUrl(wc);
        const std::string visible_spec = wc->GetVisibleURL().is_valid()
                                             ? wc->GetVisibleURL().spec()
                                             : std::string();
        const std::string committed_spec = wc->GetLastCommittedURL().spec();
        const GURL url(ResolveDrmCopyUrl(
            drm_url ? std::optional<std::string_view>(*drm_url) : std::nullopt,
            visible_spec, committed_spec));
        if (!url.is_valid() || url.is_empty()) return false;
        ui::ScopedClipboardWriter(ui::ClipboardBuffer::kCopyPaste)
            .WriteText(base::UTF8ToUTF16(StripTrackingParams(url.spec())));
        restore_active_focus();
        return true;
      }
      case SplitHeaderIntent::kClose:
        if (CloseLivePageCompanionTab(browser_.get(), model, idx)) {
          return true;
        }
        model->CloseWebContentsAt(idx, TabCloseTypes::CLOSE_USER_GESTURE |
                                           TabCloseTypes::CLOSE_CREATE_HISTORICAL_TAB);
        return true;
      case SplitHeaderIntent::kBeginPaneDrag:
        return BeginPaneDrag(gfx::Point(r.x, r.y));
      case SplitHeaderIntent::kEndPaneDrag:
      case SplitHeaderIntent::kCancelPaneDrag:
        return true;  // (over already: above)
      case SplitHeaderIntent::kOpenAsTab:
        return false;  // (Peek's: above)
      case SplitHeaderIntent::kReturnToPeek:
        if (auto* peek = ZanPeekWidget::FromBrowser(browser_.get()))
          return peek->ReturnFromSplit(wc);
        return false;
      case SplitHeaderIntent::kSplit:
        if (!sidebar_) return false;
        if (model->active_index() != idx) model->ActivateTabAt(idx);
        return sidebar_->RunTopToolbarIntent(ToolbarIntent::kSplit, "", anchor_, gfx::Rect());
      case SplitHeaderIntent::kAddress:
      case SplitHeaderIntent::kSite: {
        if (!sidebar_ || !GetWidget()) return false;
        if (model->active_index() != idx) model->ActivateTabAt(idx);
        gfx::Rect rect(r.x, r.y, r.w, r.h);
        anchor_->SetBoundsRect(GetMirroredRect(rect));
        rect.Offset(GetBoundsInScreen().origin() - GetWidget()->GetClientAreaBoundsInScreen().origin());
        return sidebar_->RunTopToolbarIntent(
            *intent == SplitHeaderIntent::kAddress ? ToolbarIntent::kAddress : ToolbarIntent::kSite,
            "", anchor_, rect);
      }
      case SplitHeaderIntent::kDrmCard: {
        if (!sidebar_ || !GetWidget()) return false;
        gfx::Rect rect(r.x, r.y, r.w, r.h);
        anchor_->SetBoundsRect(GetMirroredRect(rect));
        rect.Offset(GetBoundsInScreen().origin() - GetWidget()->GetClientAreaBoundsInScreen().origin());
        const std::string tab_id =
            std::to_string(sessions::SessionTabHelper::IdForTab(wc).id());
        return sidebar_->RunTopToolbarIntent(ToolbarIntent::kDrmCard, tab_id,
                                             anchor_, rect);
      }
    }
  }

  void ResetSampling() {
    DetachRwhObserver();
    Observe(nullptr);
    CancelSampling();
    sampled_bg_.reset();
    last_layout_size_ = gfx::Size();
  }

  void BindWebContentsForSampling(content::WebContents* wc) {
    DetachRwhObserver();
    CancelSampling();
    sampled_bg_.reset();
    // A page going between Peek and a pane keeps its color.
    for (const ZanInvarSplitHeader* h : LiveHeaders()) {
      if (wc && h != this && h->page() == wc && h->sampled_bg_) {
        sampled_bg_ = h->sampled_bg_;
        guessed_ = h->guessed_;
      }
    }
    GuessGround();
    Observe(wc);
    RebindRwhObserver();
    if (wc && mounted() && GetVisible()) {
      ScheduleSample(kSplitHeaderThemeSampleMs);
    }
  }

  // Peek opens with a page never drawn: what the page says of its background,
  // till a picture of it can be sampled.
  bool GuessGround() {
    if (!on_peek() || !web_contents_ || (sampled_bg_ && !guessed_)) return false;
    const std::optional<SkColor> color = web_contents_->GetBackgroundColor();
    guessed_ = color && SkColorGetA(*color) == SK_AlphaOPAQUE;
    if (guessed_) sampled_bg_ = *color & 0xFFFFFFu;
    return guessed_;
  }

  void DetachRwhObserver() {
    if (!observed_rwh_) return;
    observed_rwh_->RemoveInputEventObserver(this);
    observed_rwh_->RemoveObserver(this);
    observed_rwh_ = nullptr;
  }

  void RebindRwhObserver() {
    DetachRwhObserver();
    content::WebContents* wc = web_contents();
    if (!wc || wc->IsBeingDestroyed()) return;
    content::RenderWidgetHostView* view = wc->GetRenderWidgetHostView();
    content::RenderWidgetHost* rwh = view ? view->GetRenderWidgetHost() : nullptr;
    if (!rwh) return;
    observed_rwh_ = rwh;
    observed_rwh_->AddInputEventObserver(this);
    observed_rwh_->AddObserver(this);
  }

  void CancelSampling() {
    sample_timer_.Stop();
    ++sample_seq_;
    sample_in_flight_ = false;
  }

  void ScheduleSample(int delay_ms) {
    if (!mounted() || !GetVisible()) {
      sample_dirty_ = true;
      return;
    }
    if (!observed_rwh_) RebindRwhObserver();
    const int64_t now_ms =
        (base::TimeTicks::Now() - base::TimeTicks()).InMilliseconds();
    const int64_t last_ms =
        last_sample_time_.is_null()
            ? 0
            : (last_sample_time_ - base::TimeTicks()).InMilliseconds();
    const int effective_ms =
        PlanSplitHeaderSampleDelayMs(now_ms, last_ms, delay_ms);
    sample_dirty_ = false;
    sample_timer_.Start(
        FROM_HERE, base::Milliseconds(effective_ms),
        base::BindOnce(&ZanInvarSplitHeader::RunSample, weak_.GetWeakPtr()));
  }

  void RunSample() {
    if (sample_in_flight_) {
      if (!last_sample_time_.is_null() &&
          (base::TimeTicks::Now() - last_sample_time_).InMilliseconds() >=
              kSplitHeaderInFlightStaleMs) {
        sample_in_flight_ = false;
        ++sample_seq_;
      } else {
        sample_dirty_ = true;
        return;
      }
    }
    content::WebContents* wc = web_contents();
    views::Widget* widget = GetWidget();
    const bool has_wc = wc && !wc->IsBeingDestroyed();
    const bool ok = ShouldSampleSplitHeader(
        mounted(), GetVisible(), widget && widget->IsVisible(),
        widget && widget->IsMinimized(), has_wc,
        has_wc && IsEmptyPlaceholderTab(wc),
        has_wc && wc->WasDiscarded(),
        has_wc && wc->IsCrashed(), sample_in_flight_);
    if (!ok) return;

    content::RenderWidgetHostView* view = wc->GetRenderWidgetHostView();
    if (!view || !view->IsSurfaceAvailableForCopy()) return;
    const gfx::Rect bounds = view->GetViewBounds();
    const SplitHeaderSampleRect plan =
        PlanSplitHeaderSampleRect(bounds.width(), bounds.height());
    if (plan.empty()) return;

    sample_in_flight_ = true;
    last_sample_time_ = base::TimeTicks::Now();
    const uint64_t seq = ++sample_seq_;
    view->CopyFromSurface(
        gfx::Rect(plan.x, plan.y, plan.w, plan.h),
        gfx::Size(kSplitHeaderSampleWidth, kSplitHeaderSampleHeight),
        base::Milliseconds(kSplitHeaderCaptureTimeoutMs),
        base::BindPostTaskToCurrentDefault(base::BindOnce(
            &ZanInvarSplitHeader::OnSampled, weak_.GetWeakPtr(), seq)));
  }

  void OnSampled(uint64_t seq, const content::CopyFromSurfaceResult& result) {
    if (seq != sample_seq_) return;
    sample_in_flight_ = false;
    const bool rerun = std::exchange(sample_dirty_, false);
    if (result.has_value()) {
      const SkBitmap& bmp = result->bitmap;
      if (!bmp.drawsNothing() && bmp.width() > 0 && bmp.height() > 0 &&
          bmp.width() <= kSplitHeaderSampleWidth * 2 &&
          bmp.height() <= kSplitHeaderSampleHeight * 2) {
        std::array<uint32_t, kSplitHeaderSampleMaxPixels> pixels{};
        size_t count = 0;
        for (int y = 0; y < bmp.height() && count < pixels.size(); ++y) {
          for (int x = 0; x < bmp.width() && count < pixels.size(); ++x) {
            pixels[count++] = static_cast<uint32_t>(bmp.getColor(x, y));
          }
        }
        const auto color = ExtractSplitHeaderColor(
            std::span<const uint32_t>(pixels.data(), count));
        if (color.has_value() && ShouldAcceptSampledColor(sampled_bg_, *color)) {
          sampled_bg_ = *color;
          guessed_ = false;
          Push();
        }
      }
    }
    if (rerun && mounted() && GetVisible()) {
      ScheduleSample(kSplitHeaderScrollSettleMs);
    }
  }

  base::WeakPtr<BrowserWindowInterface> browser_;
  base::WeakPtr<ZanInvarSidebar> sidebar_;
  base::WeakPtr<content::WebContents> web_contents_;
  // Under a native header: its ground, for while it is away (SetCarried).
  raw_ptr<views::View> stand_in_;
  raw_ptr<content::RenderWidgetHost> observed_rwh_ = nullptr;
  raw_ptr<views::NativeViewHost> host_;
  raw_ptr<views::View> anchor_;
  raw_ptr<ZanInvarLoader> loader_ = nullptr;
#if BUILDFLAG(IS_WIN)
  base::CallbackListSubscription remote_fallback_sub_;
#endif
  int surface_ = -1;
  bool is_active_ = true, dark_mode_ = false, is_private_ = false;
  bool sample_in_flight_ = false, sample_dirty_ = false;
  uint64_t sample_seq_ = 0;
  base::TimeTicks last_sample_time_;
  base::OneShotTimer sample_timer_;
  std::optional<uint32_t> sampled_bg_;
  bool guessed_ = false;  // `sampled_bg_`, by GuessGround()
  gfx::Size last_layout_size_;
  gfx::RoundedCornersF top_radii_;
  // The pane drag this header's grip began, and whether its pane is part of one.
  std::unique_ptr<ZanPaneDrag> drag_;
  bool carried_ = false;
  int drag_tab_id_ = -1;
  // On the Peek / Live Page card: what sees its buttons first, and what it is drawn as.
  bool on_peek_ = false;
  bool live_page_ = false;
  base::RepeatingCallback<bool(SplitHeaderIntent)> takes_;
  PeekHeaderLook look_;
  LivePageHeaderLook live_look_;
  bool at_rest_ = true;
  bool aside_ = false;
  // Not drawn yet, for the page's color: drawn without, it is dark over a light
  // page for some frames. Till then its plain ground is seen, of that color as
  // soon as it is known.
  bool awaits_color_ = false;
  base::OnceClosure color_settled_;
  base::OneShotTimer color_deadline_;
  bool synced_ = false, watched_ = false, drawn_ = false;  // (WatchDraw)
  int drawn_width_ = 0;
  std::string last_;
  base::WeakPtrFactory<ZanInvarSplitHeader> weak_{this};
};

BEGIN_METADATA(ZanInvarSplitHeader)
END_METADATA

const ZanInvarSplitHeader* FindConst(const views::View* c) {
  if (!c) return nullptr;
  for (const views::View* ch : c->children()) {
    if (ch->GetID() == kSplitHeaderId) return static_cast<const ZanInvarSplitHeader*>(ch);
  }
  return nullptr;
}
ZanInvarSplitHeader* Find(views::View* c) { return const_cast<ZanInvarSplitHeader*>(FindConst(c)); }

const ZanInvarSplitHeader* PaneHeader(BrowserWindowInterface* browser, const content::WebContents* wc) {
  for (const ZanInvarSplitHeader* h : LiveHeaders()) {
    if (wc && h->page() == wc && h->browser() == browser && !h->on_peek() && !h->on_live_page() && h->parent()) return h;
  }
  return nullptr;
}
const ZanInvarSplitHeader* AsPeek(const views::View* v) { return static_cast<const ZanInvarSplitHeader*>(v); }
ZanInvarSplitHeader* AsPeek(views::View* v) { return static_cast<ZanInvarSplitHeader*>(v); }

}  // namespace

void InstallSplitHeader(views::View* container, BrowserWindowInterface* browser) {
  if (container && browser && IsShellEnabled() &&
      browser->GetType() == BrowserWindowInterface::TYPE_NORMAL)
    container->AddChildView(std::make_unique<ZanInvarSplitHeader>(browser));
}
bool UpdateSplitHeaderState(views::View* c, content::WebContents* wc, bool in_split, bool active) {
  return Find(c) ? Find(c)->UpdateState(wc, in_split, active) : false;
}
int SplitHeaderHeight(const views::View* c) {
  const auto* h = FindConst(c);
  return h && h->mounted() && h->GetVisible() ? kSplitHeaderHeight : 0;
}
views::View* SplitHeaderView(const views::View* c) { return const_cast<ZanInvarSplitHeader*>(FindConst(c)); }
void SetSplitHeaderRoundedCorners(views::View* c, const gfx::RoundedCornersF& r) {
  if (auto* h = Find(c)) h->SetTopCorners(r);
}
float SplitHeaderCornerRadiusDip(const views::View* c) {
  const auto* h = FindConst(c);
  return (h && h->mounted() && h->GetVisible()) ? h->top_corner_radius_dip()
                                                : 0.0f;
}
void UpdateSplitHeadersForBrowser(BrowserWindowInterface* browser, base::WeakPtr<ZanInvarSidebar> sidebar,
                                  bool dark_mode, bool is_private) {
  if (!browser) return;
  for (ZanInvarSplitHeader* h : LiveHeaders()) {
    if (h->browser() == browser) h->ApplyThemeAndRefresh(sidebar, dark_mode, is_private);
  }
}
void AnswerPaneDrag(BrowserWindowInterface* browser, pane_drag::Answer answer) {
  for (ZanInvarSplitHeader* h : LiveHeaders()) {
    // (activating a tab may change the headers: stop at the one that answers)
    if (h->browser() == browser && h->AnswerPaneDrag(answer)) return;
  }
}

bool CanDrawPeekHeader() { return ZanInvarSplitHeader::LoaderThatDraws(/*on_peek=*/true); }
std::unique_ptr<views::View> CreatePeekHeader(
    BrowserWindowInterface* browser, base::RepeatingCallback<bool(SplitHeaderIntent)> takes) {
  auto header = std::make_unique<ZanInvarSplitHeader>(browser);
  header->BecomePeek(std::move(takes));
  return header;
}
int UpdatePeekHeader(views::View* header, content::WebContents* wc, const PeekHeaderLook& look) {
  AsPeek(header)->UpdatePeek(wc, look);
  return AsPeek(header)->mounted() ? kSplitHeaderHeight : 0;
}
void SetPeekHeaderCorners(views::View* header, float radius) {
  AsPeek(header)->SetTopCorners(gfx::RoundedCornersF(radius, radius, 0, 0));
}
void SetPeekHeaderDrawnWidth(views::View* header, int width) { AsPeek(header)->SetDrawnWidth(width); }
void SetPeekHeaderAtRest(views::View* header, bool at_rest) { AsPeek(header)->SetAtRest(at_rest); }
void SetPeekHeaderAside(views::View* header, bool aside) { AsPeek(header)->SetAside(aside); }
bool PeekHeaderTakesViews(const views::View* header) { return AsPeek(header)->composited(); }
int PeekHeaderWidthOnScreen(const views::View* header) { return AsPeek(header)->width_on_screen(); }
bool PeekHeaderPresented(const views::View* header) { return AsPeek(header)->presented(); }
bool PeekHeaderAwaitsColor(const views::View* header) { return AsPeek(header)->awaits_color(); }
void OnPeekHeaderColorSettled(views::View* header, base::OnceClosure settled) { AsPeek(header)->OnColorSettled(std::move(settled)); }
bool PeekHeaderPresentsSoon(const views::View* header) { return AsPeek(header)->presents_soon(); }
SkColor PeekHeaderGround(const views::View* header) { return AsPeek(header)->ground(); }

std::unique_ptr<views::View> CreateLivePageHeader(
    BrowserWindowInterface* browser,
    base::RepeatingCallback<bool(SplitHeaderIntent)> takes) {
  auto header = std::make_unique<ZanInvarSplitHeader>(browser);
  header->BecomeLivePage(std::move(takes));
  return header;
}
int UpdateLivePageHeader(views::View* header, const LivePageHeaderLook& look) {
  return header ? AsPeek(header)->UpdateLivePage(look) : 0;
}
void ReleaseLivePageHeader(views::View* header) {
  if (header) AsPeek(header)->ReleaseLivePage();
}

gfx::Rect SplitPaneBoundsInScreen(BrowserWindowInterface* browser, const content::WebContents* wc) {
  const ZanInvarSplitHeader* h = PaneHeader(browser, wc);
  return h && h->mounted() && h->GetVisible() ? h->parent()->GetBoundsInScreen() : gfx::Rect();
}
bool SplitPaneHeaderPresented(BrowserWindowInterface* browser, const content::WebContents* wc) {
  const ZanInvarSplitHeader* h = PaneHeader(browser, wc);
  return h && h->presented();
}

}  // namespace zan
