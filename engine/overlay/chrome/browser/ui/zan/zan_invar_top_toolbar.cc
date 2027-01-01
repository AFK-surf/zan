#include "chrome/browser/ui/zan/zan_invar_top_toolbar.h"

#include <algorithm>
#include <memory>
#include <string>
#include <utility>

#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/i18n/rtl.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/memory/raw_ptr.h"
#include "base/strings/stringprintf.h"
#include "base/task/sequenced_task_runner.h"
#include "build/build_config.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/views/toolbar/toolbar_view.h"
#include "chrome/browser/ui/zan/zan_frame_theme_view.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "chrome/browser/ui/zan/zan_rail_in_place_policy.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "chrome/browser/ui/zan/zan_top_toolbar.h"
#include "chrome/browser/ui/zan/zan_top_toolbar_host_policy.h"
#include "chrome/browser/ui/zan/zan_top_toolbar_span_policy.h"
#include "chrome/browser/ui/zan/zan_window_backdrop.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/widget/widget.h"
#include "ui/views/window/non_client_view.h"
#include "url/gurl.h"

#if BUILDFLAG(IS_MAC)
#include "chrome/browser/ui/views/frame/browser_frame_view.h"
#include "chrome/browser/ui/zan/zan_overlay_widget.h"
#include "chrome/browser/ui/zan/zan_remote_gpu_mac.h"
#include "ui/compositor/layer.h"
#elif BUILDFLAG(IS_WIN)
#include "chrome/browser/ui/zan/zan_overlay_widget.h"
#include "chrome/browser/ui/zan/zan_remote_gpu_win.h"
#endif

namespace zan {
namespace {

constexpr int kToolbarId = 0x5A414E54;
constexpr char kKind[] = "top_toolbar";

std::string Field(const base::DictValue& dict, std::string_view name) {
  const auto* value = dict.FindString(name);
  return value ? *value : std::string();
}

// Reuse the sidebar's observed active browser, security state, Space and
// extension models. Keep only the visible tab and the pinned actions.
base::DictValue ToolbarSnapshot(const base::DictValue& src) {
  base::DictValue out;
  for (const auto* key :
       {"activeTabId", "canGoBack", "canGoForward", "darkMode", "splitActive",
        "activeDrm", "faviconScope", "isOffTheRecord",
        "windowTranslucent"}) {
    if (auto* value = src.Find(key))
      out.Set(key, value->Clone());
  }
  out.Set("isMac", !!BUILDFLAG(IS_MAC));
  out.Set("sidebarVisible", src.FindInt("sidebarWidth").value_or(0) > 0);
  const bool spans_window = src.FindBool("spansWindow").value_or(false);
  if (spans_window)
    out.Set("spansWindow", true);
  if (ShouldForwardTopToolbarUpdateStatus(spans_window)) {
    if (const auto* update_status = src.FindDict("updateStatus")) {
      if (const auto* state = update_status->FindString("state")) {
        base::DictValue minimal_update;
        minimal_update.Set("state", *state);
        out.Set("updateStatus", std::move(minimal_update));
      }
    }
  }
  const bool placeholder = src.FindBool("activeIsPlaceholder").value_or(false);
  const GURL url(placeholder ? std::string() : Field(src, "activeUrl"));
  out.Set("url", url.spec());
  std::string host = url.GetHost();
  if (url.has_port())
    host += ":" + url.GetPort();
  out.Set("host", host);
  out.Set("path", url.has_host() ? url.PathForRequest() : std::string());
  const auto* security = src.FindDict("activeSiteSecurity");
  const bool insecure = url.SchemeIsHTTPOrHTTPS() &&
                        (!security || Field(*security, "state") != "secure");
  out.Set("isSecure", !insecure);

  int count = 0;
  bool loading = false;
  if (const auto* tabs = src.FindList("tabs")) {
    for (const auto& tab : *tabs) {
      const auto& active = tab.GetDict();
      if (active.FindInt("id") != src.FindInt("activeTabId"))
        continue;
      loading = active.FindBool("loading").value_or(false);
      out.Set("title", Field(active, "title"));
      if (const auto* split = active.FindString("splitId")) {
        for (const auto& other : *tabs)
          count += Field(other.GetDict(), "splitId") == *split;
      }
      break;
    }
  }
  out.Set("loading", loading);
  out.Set("splitCount", count);
  base::ListValue pinned;
  if (auto* extensions = src.FindList("extensions")) {
    for (const auto& item : *extensions) {
      if (item.GetDict().FindBool("pinned").value_or(false))
        pinned.Append(item.Clone());
    }
  }
  out.Set("extensions", std::move(pinned));
  if (auto* spaces = src.FindList("spaces")) {
    const auto id = Field(src, "activeSpaceId");
    for (const auto& item : *spaces) {
      const auto& space = item.GetDict();
      if (Field(space, "id") != id)
        continue;
      if (auto* theme = space.FindDict("theme")) {
        out.Set("spaceTheme", theme->Clone());
        if (const auto* points = theme->FindList("points");
            points && !points->empty()) {
          if (const auto* first = points->front().GetIfDict())
            out.Set("accentHex", Field(*first, "color"));
        }
      }
      break;
    }
  }
  return out;
}

// setFrameColor supplies the already tinted stops, including live drafts.
// Do not tint them a second time or let the saved accent replace Paper.
void ApplyFrameTheme(base::DictValue& snapshot, const FrameThemeSpec& theme) {
  const auto hex = [](uint32_t argb) {
    return base::StringPrintf("#%06x", argb & 0xffffffu);
  };
  base::ListValue points;
  for (size_t i = 0; i < theme.stop_count && i < theme.stops.size(); ++i)
    points.Append(base::DictValue().Set("color", hex(theme.stops[i])));
  base::DictValue live;
  live.Set("points", std::move(points));
  live.Set("mode", theme.dark ? "dark" : "light");
  live.Set("grain", theme.grain);
  snapshot.Set("spaceTheme", std::move(live));
  snapshot.Set("frameResolved", true);
  snapshot.Set("darkMode", theme.dark);
  snapshot.Set("isPaper", theme.paper);
  snapshot.Set("paperNoise", theme.paper || theme.HasCustomGrain());
  snapshot.Set("translucent", theme.IsTranslucent());
  snapshot.Set("frameBg", theme.HasGradient() ? "" : hex(theme.solid_argb));
  snapshot.Remove("accentHex");
}

class ZanInvarTopToolbar final : public views::View {
  METADATA_HEADER(ZanInvarTopToolbar, views::View)

 public:
  explicit ZanInvarTopToolbar(BrowserWindowInterface* browser)
      : browser_(browser->GetWeakPtr()) {
    SetID(kToolbarId);
    SetVisible(false);
    host_ = AddChildView(std::make_unique<views::NativeViewHost>());
    anchor_ = AddChildView(std::make_unique<views::View>());
    anchor_->SetCanProcessEventsWithinSubtree(false);
  }
  ~ZanInvarTopToolbar() override { Release(); }

  bool mounted() const { return surface_ > 0; }
  views::View* anchor() const { return anchor_; }

  std::optional<TopToolbarBubbleAnchorInfo> BubbleAnchorInfo() const {
    if (!mounted() || !IsDrawn() || !browser_) {
      return std::nullopt;
    }
    const gfx::Rect bounds = GetBoundsInScreen();
    if (bounds.IsEmpty()) {
      return std::nullopt;
    }
    TopToolbarBubbleAnchorInfo info;
    info.toolbar_bounds_in_screen = bounds;
    info.leading_caption_inset = insets_.left;
    info.trailing_caption_inset = insets_.right;
    info.spans_window = state_.FindBool("spansWindow").value_or(false);
    const int nav_edge = info.spans_window
                             ? TopToolbarNavEdgeForBrowser(browser_.get())
                             : -1;
    info.has_sidebar_edge = info.spans_window && nav_edge >= 0;
    info.leading_seam_inset =
        info.has_sidebar_edge
            ? 0
            : DockedSidebarClaimedGapForBrowser(browser_.get());
    info.sidebar_visible = state_.FindBool("sidebarVisible").value_or(false);
    info.is_mac = state_.FindBool("isMac").value_or(!!BUILDFLAG(IS_MAC));
    if (info.has_sidebar_edge) {
      const bool in_split =
          state_.FindBool("splitActive").value_or(false) ||
          state_.FindInt("splitCount").value_or(0) > 1;
      const auto* drm = state_.FindDict("activeDrm");
      const auto* prompt = drm ? drm->FindDict("prompt") : nullptr;
      const double prompt_id =
          prompt ? prompt->FindDouble("id").value_or(0.0) : 0.0;
      const std::string* remembered =
          drm ? drm->FindString("remembered") : nullptr;
      const bool in_container =
          drm && drm->FindBool("inContainer").value_or(false);
      const bool activating =
          drm && drm->FindBool("activating").value_or(false);
      const bool has_drm = IsTopToolbarDrmBadgeVisible(
          in_split, in_container, activating, prompt_id,
          drm && drm->FindBool("canReenter").value_or(false),
          remembered ? std::string_view(*remembered) : std::string_view{});
      info.drm_badge_w_dip = has_drm ? 26 : 0;
      info.drm_may_expand =
          !in_split && prompt_id <= 0.0 && (activating || in_container);
      info.drm_pill_extra_w_dip = has_drm ? drm_pill_extra_w_dip_ : 0;
      const auto* exts = state_.FindList("extensions");
      info.extension_count = exts ? static_cast<int>(exts->size()) : 0;
      const int lead = (std::max)(8, info.leading_caption_inset);
      const int trail = (std::max)(8, info.trailing_caption_inset);
      const int leading_fixed_w = (info.is_mac ? 1 : 2) * 32;
      const int ext_cap = (std::min)(6, info.extension_count);
      const int pref_content_w =
          (6 + ext_cap) * 32 + 6 + info.drm_badge_w_dip + 88 + 8;
      info.nav_gap_dip = ComputeSpanningTopToolbarNavGapDip(
          nav_edge, lead, leading_fixed_w, trail, bounds.width(),
          pref_content_w);
    }
    return info;
  }

  void Update(base::WeakPtr<ZanInvarSidebar> sidebar,
              const base::DictValue& src) {
    const bool bound = !!sidebar_;
    sidebar_ = std::move(sidebar);
    if (!bound && sidebar_ && parent())
      parent()->InvalidateLayout();
    if (src.FindBool("topToolbarVisible").value_or(false)) {
      state_ = ToolbarSnapshot(src);
      Push();
    } else {
      state_.clear();
      drm_pill_extra_w_dip_ = 0;
      ++drm_pill_gen_;
    }
  }

  bool Prepare(bool vertical,
               bool visible,
               bool fullscreen,
               ToolbarInsets insets,
               bool defer_insets = false) {
    if (!browser_ || !sidebar_ || !sidebar_->IsAttached() || !GetWidget() ||
        !UseToolbarFrame(vertical, visible, fullscreen)) {
      Release(/*relayout=*/vertical && !fullscreen);
      return false;
    }
    if (mounted()) {
      if (!defer_insets &&
          (insets_.left != insets.left || insets_.right != insets.right)) {
        insets_ = insets;
        Sync();
      }
      return true;
    }
    insets_ = insets;
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
    loader_ = ZanInvarLoader::ForSurface(kKind);
#else
    loader_ = ZanInvarLoader::Get();
#endif
    if (!loader_->EnsureLoaded() || !loader_->attach_ex() ||
        !UseNativeTopToolbar(loader_->capabilities(), vertical, visible,
                             fullscreen))
      return false;
    static constexpr ZanInvarHostVtable kHost = {sizeof(ZanInvarHostVtable), 0,
                                                 &Invoke, &DragRects, nullptr};
    const auto attach = [&] {
      return loader_->attach_ex()(kKind, sizeof(kKind) - 1, /*clear_bg=*/1,
                                  /*flags=*/0, &kHost, this);
    };
    int id = attach();
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
    const bool remote = loader_ == ZanInvarLoader::RemoteIfLoaded();
    while (id <= 0 && remote && ZanOverlayWidget::ReclaimHiddenFor(loader_))
      id = attach();
#endif
    if (id <= 0)
      return false;
    if (!AttachInvarNativeViewPlatform(host_, loader_->native_view()(id),
                                       /*forward_browser_shortcuts=*/true,
                                       Key())) {
      loader_->detach()(id);
      return false;
    }
    surface_ = id;
    SetNativeTopToolbar(browser_.get(), true);
    if (sidebar_)
      sidebar_->ScheduleCoalescedSnapshot();
#if BUILDFLAG(IS_MAC)
    if (remote) {
      if (!host_->layer())
        host_->SetPaintToLayer();
      host_->layer()->SetFillsBoundsOpaquely(false);
    }
#elif BUILDFLAG(IS_WIN)
    if (remote) {
      remote_fallback_sub_ = RegisterWinRemoteFallbackCallback(
          base::BindRepeating(&ZanInvarTopToolbar::OnWinRemoteFallback,
                              alive_weak_.GetWeakPtr()));
    }
#endif
    ScheduleFrameRelayout();
    auto weak = weak_.GetWeakPtr();
    state_ = ToolbarSnapshot(sidebar_->InitialToolbarSnapshot());
    Push();
    return weak && mounted();
  }

  void UpdateInsets(ToolbarInsets insets) {
    if (!mounted())
      return;
    if (insets_.left != insets.left || insets_.right != insets.right) {
      insets_ = insets;
      Sync();
    }
  }

  void Sync() {
    if (!mounted() || !GetWidget())
      return;
    auto weak = weak_.GetWeakPtr();
    host_->SetBoundsRect(GetLocalBounds());
    if (!weak)
      return;
    // A positive width excludes the physical right edge, negative the left.
    SyncInvarNativeViewBoundsPlatform(
        host_, loader_->native_view()(surface_), 0, 0, false, false, false,
        insets_.right ? insets_.right : -insets_.left, kTopToolbarHeight);
    if (!weak)
      return;
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
    SyncRemoteLayer(loader_, surface_, host_, 0);
#endif
    Push();
  }

  void RemovedFromWidget() override {
    Release();
    views::View::RemovedFromWidget();
  }
  void VisibilityChanged(views::View* from, bool visible) override {
    views::View::VisibilityChanged(from, visible);
    Sync();
  }
  void Layout(PassKey) override {
    LayoutSuperclass<views::View>(this);
    Sync();
  }

  std::optional<ToolbarHit> Hit(views::View* source, int x, int y) const {
    if (!mounted() || !IsDrawn())
      return std::nullopt;
    const auto p = ConvertPointToTarget(source, this, gfx::Point(x, y));
    return TopToolbarHitAt(*this, drag_, insets_, p.x(), p.y());
  }

 private:
  uint64_t Key() const { return reinterpret_cast<uint64_t>(this); }

  // The current layout already measured the previous toolbar. AppKit can
  // reenter layout, so remeasure only after the mount transition settles.
  void ScheduleFrameRelayout() {
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&ZanInvarTopToolbar::RelayoutFrame,
                                  weak_.GetWeakPtr(), mounted()));
  }

  void RelayoutFrame(bool expected_mounted) {
    auto* widget = GetWidget();
    if (mounted() != expected_mounted || !widget || !widget->non_client_view())
      return;
    widget->non_client_view()->InvalidateLayout();
#if BUILDFLAG(IS_MAC)
    if (!browser_ || widget->IsClosed() || widget->IsFullscreen() ||
        IsMemberBrowser(browser_.get()))
      return;
    auto* view = BrowserView::GetBrowserViewForBrowser(browser_.get());
    if (!view || view->browser_widget() != widget)
      return;
    // Chromium uses this hook to make AppKit reposition the caption buttons
    // when the height reported by GetFrameElementInfo() changes.
    if (auto* frame = view->browser_widget()->GetFrameView())
      frame->OnTabStripStateChanged();
#elif BUILDFLAG(IS_WIN)
    if (auto* frame = widget->non_client_view()->frame_view())
      frame->InvalidateLayout();
#endif
  }

  void Release(bool relayout = false) {
    if (!mounted())
      return;
    const int id = std::exchange(surface_, -1);
    weak_.InvalidateWeakPtrs();
    drag_ = {};
    last_.clear();
    drm_pill_extra_w_dip_ = 0;
    ++drm_pill_gen_;
    if (browser_)
      SetNativeTopToolbar(browser_.get(), false);
    if ((BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)) && relayout)
      ScheduleFrameRelayout();
#if BUILDFLAG(IS_WIN)
    remote_fallback_sub_ = {};
#endif
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
    SyncRemoteLayer(loader_, id, nullptr, 0);
#endif
    auto weak = weak_.GetWeakPtr();
    ZanInvarLoader* owner = loader_.get();
    loader_ = nullptr;
    DetachInvarNativeViewPlatform(host_, owner->native_view()(id));
    owner->detach()(id);
    if (weak)
      SetVisible(false);
    if (weak && sidebar_) {
      sidebar_->ScheduleCoalescedSnapshot();
      sidebar_->CloseTopToolbarPopups(anchor_);
    }
  }

  void Push() {
    if (!mounted() || !browser_ || !GetWidget() || state_.empty())
      return;
    gfx::Point origin;
    gfx::Size size;
    GetViewWindowCoordinates(this, &origin, &size);
    auto snapshot = state_.Clone();
    snapshot.Set("originX", origin.x());
    snapshot.Set("originY", origin.y());
    snapshot.Set("windowWidth", size.width());
    snapshot.Set("windowHeight", size.height());
    snapshot.Set("leadingCaptionInset", insets_.left);
    snapshot.Set("trailingCaptionInset", insets_.right);
    const int nav_edge = TopToolbarNavEdgeForBrowser(browser_.get());
    const bool span_edge =
        state_.FindBool("spansWindow").value_or(false) && nav_edge >= 0;
    const int seam_gap =
        span_edge ? 0 : DockedSidebarClaimedGapForBrowser(browser_.get());
    snapshot.Set("leadingSeamInset", seam_gap);
    snapshot.Set("windowTranslucent",
                 IsWindowBackdropTranslucent(browser_.get()));
    if (nav_edge >= 0) {
      snapshot.Set("sidebarEdgeX", nav_edge);
    } else {
      snapshot.Remove("sidebarEdgeX");
    }
    if (auto theme = GetFrameThemeForBrowser(browser_.get()))
      ApplyFrameTheme(snapshot, *theme);
    auto json = base::WriteJson(snapshot);
    if (!json || *json == last_)
      return;
    last_ = *json;
    loader_->push_snapshot()(surface_, json->data(), json->size());
  }

  static void DragRects(void* ctx, const ZanInvarRect* rects, uint32_t count) {
    auto& drag = static_cast<ZanInvarTopToolbar*>(ctx)->drag_;
    drag = {};
    if (!rects || count > drag.size())
      return;
    // SAFETY: zan_bridge_set_drag_rects2 lends count initialized entries
    // through the synchronous callback. Copy before returning to Invar.
    auto span = UNSAFE_BUFFERS(base::span<const ZanInvarRect>(rects, count));
    std::ranges::copy(span, drag.begin());
  }

  static void Invoke(void* ctx,
                     uint64_t request,
                     const char* method,
                     uint32_t length,
                     const char* json,
                     uint32_t size) {
    auto* self = static_cast<ZanInvarTopToolbar*>(ctx);
    if (!self->mounted())
      return;
    const bool valid = method && json && length <= 64 && size <= 1024;
    // Dispatch outside the C ABI stack. Release cancels even if the next
    // attach reuses the same guest slot.
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(&ZanInvarTopToolbar::Dispatch, self->weak_.GetWeakPtr(),
                       request, self->drm_pill_gen_,
                       valid ? std::string(method, length) : "",
                       valid ? std::string(json, size) : ""));
  }

  void Dispatch(uint64_t request,
                uint64_t drm_pill_gen,
                std::string method,
                std::string json) {
    auto weak = weak_.GetWeakPtr();
    const bool ok = RunIntent(drm_pill_gen, method, json);
    if (weak && request) {
      loader_->invoke_reply()(surface_, request, ok, ok ? "true" : "false",
                              ok ? 4 : 5);
    }
  }

  bool RunIntent(uint64_t drm_pill_gen,
                 const std::string& method,
                 const std::string& json) {
    auto args = base::JSONReader::ReadDict(json, base::JSON_PARSE_RFC);
    if (!sidebar_ || !browser_ || !IsDrawn() || state_.empty() || !args ||
        sidebar_->GetActiveBrowser() != browser_.get())
      return false;
    if (method == "reportDrmPillWidth") {
      if (drm_pill_gen != drm_pill_gen_ || args->size() != 1)
        return false;
      const std::optional<int> w = args->FindInt("w");
      if (!w || *w < 0 || *w > 98)
        return false;
      drm_pill_extra_w_dip_ = *w;
      return true;
    }
    const auto number = [&](const char* key) {
      return args->FindInt(key).value_or(-1);
    };
    const ToolbarAnchor r{number("x"), number("y"), number("w"), number("h")};
    const auto id = Field(*args, "id");
    const auto intent =
        TopToolbarRoute(method, args->size(), r, id, width(), insets_);
    if (!intent)
      return false;
    if (intent == ToolbarIntent::kExtension) {
      const auto* pinned = state_.FindList("extensions");
      if (!pinned || !std::ranges::any_of(*pinned, [&](const auto& item) {
            return Field(item.GetDict(), "id") == id &&
                   item.GetDict().FindBool("enabled").value_or(false);
          }))
        return false;
    }
    gfx::Rect rect;
    if (r.w > 0) {
      rect = gfx::Rect(r.x, r.y, r.w, r.h);
      anchor_->SetBoundsRect(GetMirroredRect(rect));
      rect.Offset(GetBoundsInScreen().origin() -
                  GetWidget()->GetClientAreaBoundsInScreen().origin());
    }
    return sidebar_->RunTopToolbarIntent(*intent, id, anchor_, rect);
  }

#if BUILDFLAG(IS_WIN)
  void OnWinRemoteFallback() {
    remote_fallback_sub_ = {};
    if (!mounted() || !loader_ || loader_ == ZanInvarLoader::Get()) {
      return;
    }
    auto alive = alive_weak_.GetWeakPtr();
    Release(/*relayout=*/false);
    if (!alive) {
      return;
    }
    if (parent()) {
      parent()->InvalidateLayout();
    }
    if (browser_) {
      RefreshTopToolbar(browser_.get());
    }
  }
#endif

  base::WeakPtr<BrowserWindowInterface> browser_;
  base::WeakPtr<ZanInvarSidebar> sidebar_;
  raw_ptr<views::NativeViewHost> host_;
  raw_ptr<views::View> anchor_;
  raw_ptr<ZanInvarLoader> loader_ = nullptr;
#if BUILDFLAG(IS_WIN)
  base::CallbackListSubscription remote_fallback_sub_;
#endif
  int surface_ = -1;
  ToolbarInsets insets_;
  ToolbarDragRects drag_{};
  base::DictValue state_;
  std::string last_;
  int drm_pill_extra_w_dip_ = 0;
  uint64_t drm_pill_gen_ = 0;
  base::WeakPtrFactory<ZanInvarTopToolbar> weak_{this};
  base::WeakPtrFactory<ZanInvarTopToolbar> alive_weak_{this};
};

BEGIN_METADATA(ZanInvarTopToolbar)
END_METADATA

ZanInvarTopToolbar* Find(views::View* container) {
  if (container) {
    for (views::View* child : container->children()) {
      if (child->GetID() == kToolbarId)
        return static_cast<ZanInvarTopToolbar*>(child);
    }
  }
  return nullptr;
}

ZanInvarTopToolbar* ForBrowser(BrowserWindowInterface* browser) {
  auto* view =
      browser ? BrowserView::GetBrowserViewForBrowser(browser) : nullptr;
  return view && view->toolbar() ? Find(view->toolbar()->parent()) : nullptr;
}

}  // namespace

void InstallTopToolbar(views::View* container,
                       BrowserWindowInterface* browser) {
  if (IsShellEnabled() &&
      browser->GetType() == BrowserWindowInterface::TYPE_NORMAL)
    container->AddChildView(std::make_unique<ZanInvarTopToolbar>(browser));
}

views::View* PrepareTopToolbar(views::View* container,
                               bool vertical,
                               bool visible,
                               bool fullscreen,
                               int leading,
                               int trailing,
                               bool defer_insets) {
  auto* bar = Find(container);
  if (bar &&
      bar->Prepare(vertical, visible, fullscreen,
                   TopToolbarInsets(leading, trailing, base::i18n::IsRTL()),
                   defer_insets))
    return bar;
  return nullptr;
}

views::View* AdjustTopToolbarForCollapsedLeading(views::View* container,
                                                 int browser_leading,
                                                 int browser_trailing) {
  auto* bar = Find(container);
  if (!bar || !bar->mounted())
    return nullptr;
  bar->UpdateInsets(
      TopToolbarInsets(browser_leading, browser_trailing, base::i18n::IsRTL()));
  return bar;
}

int TopToolbarHeight(views::View* container, int fallback) {
  auto* bar = Find(container);
  return bar && bar->mounted() ? kTopToolbarHeight : fallback;
}

std::optional<ToolbarHit> TopToolbarNonClientHitTest(
    views::View* container, views::View* source, int x, int y) {
  auto* bar = Find(container);
  return bar ? bar->Hit(source, x, y) : std::nullopt;
}

void UpdateTopToolbar(BrowserWindowInterface* browser,
                      base::WeakPtr<ZanInvarSidebar> sidebar,
                      const base::DictValue& snapshot) {
  if (auto* bar = ForBrowser(browser))
    bar->Update(std::move(sidebar), snapshot);
}

void RefreshTopToolbar(BrowserWindowInterface* browser) {
  if (auto* bar = ForBrowser(browser))
    bar->Sync();
}

views::View* TopToolbarPopupAnchor(BrowserWindowInterface* browser) {
  auto* bar = ForBrowser(browser);
  return bar && bar->mounted() ? bar->anchor() : nullptr;
}

std::optional<TopToolbarBubbleAnchorInfo> TopToolbarBubbleAnchor(
    BrowserWindowInterface* browser) {
  auto* bar = ForBrowser(browser);
  return bar ? bar->BubbleAnchorInfo() : std::nullopt;
}

}  // namespace zan
