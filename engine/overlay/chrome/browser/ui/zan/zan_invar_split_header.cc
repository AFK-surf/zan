#include "chrome/browser/ui/zan/zan_invar_split_header.h"

#include <algorithm>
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
#include "base/task/sequenced_task_runner.h"
#include "base/values.h"
#include "build/build_config.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/tabs/tab_enums.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "chrome/browser/ui/zan/zan_pane_drag.h"
#include "chrome/browser/ui/zan/zan_split_header_policy.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "chrome/browser/ui/zan/zan_top_toolbar_host_policy.h"
#include "components/sessions/content/session_tab_helper.h"
#include "components/tabs/public/split_tab_data.h"
#include "components/tabs/public/tab_interface.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/web_contents.h"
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
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/zan/zan_overlay_widget.h"
#include "chrome/browser/ui/zan/zan_remote_gpu_win.h"
#include "chrome/browser/ui/zan/zan_vsync_pump.h"
#include "ui/views/window/non_client_view.h"
#endif

namespace zan {
namespace {

constexpr int kSplitHeaderId = 0x5A414E53;
constexpr char kKind[] = "split_header";

class ZanInvarSplitHeader;
std::vector<ZanInvarSplitHeader*>& LiveHeaders() {
  static base::NoDestructor<std::vector<ZanInvarSplitHeader*>> headers;
  return *headers;
}

class ZanInvarSplitHeader final : public views::View {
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

  bool mounted() const { return surface_ > 0; }
  BrowserWindowInterface* browser() const { return browser_.get(); }

  bool UpdateState(content::WebContents* wc, bool is_in_split, bool is_active) {
    const bool was_visible = GetVisible() && mounted();
    if (wc != web_contents_.get()) EndPaneDrag();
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
    Push();
    return !was_visible;
  }

  void ApplyThemeAndRefresh(base::WeakPtr<ZanInvarSidebar> sidebar,
                            bool dark_mode, bool is_private) {
    sidebar_ = std::move(sidebar);
    dark_mode_ = dark_mode;
    is_private_ = is_private;
    if (mounted() && GetVisible()) Push();
  }

  void SetTopCorners(const gfx::RoundedCornersF& top_radii) {
    top_radii_ = top_radii;
    stand_in_->layer()->SetRoundedCornerRadius(top_radii);
    if (!mounted()) return;
    host_->SetNativeViewCornerRadii(top_radii_);
#if BUILDFLAG(IS_MAC)
    if (host_->layer()) host_->layer()->SetRoundedCornerRadius(top_radii_);
#endif
    Push();
  }

  void Sync() {
    if (!mounted() || !GetWidget()) return;
    auto weak = weak_.GetWeakPtr();
    stand_in_->SetBoundsRect(GetLocalBounds());
    if (carried_ && !composited()) return;
    host_->SetBoundsRect(GetLocalBounds());
    if (!weak) return;
    SyncInvarNativeViewBoundsPlatform(host_, loader_->native_view()(surface_),
                                      0, 0, false, false, false, 0, kSplitHeaderHeight);
    if (!weak) return;
    SetTopCorners(top_radii_);
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
    SyncRemoteLayer(loader_, surface_, host_, 0);
#endif
    Push();
  }

  void RemovedFromWidget() override { Release(); views::View::RemovedFromWidget(); }
  void VisibilityChanged(views::View* from, bool visible) override {
    views::View::VisibilityChanged(from, visible);
    if (visible) Sync();
  }
  void Layout(PassKey) override { LayoutSuperclass<views::View>(this); Sync(); }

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
  // Whether the header is drawn by the browser's own compositor, and so moves
  // with its pane's layer; else it is a native child above every layer.
  bool composited() const {
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
    return loader_ && loader_ == ZanInvarLoader::RemoteIfLoaded();
#else
    return false;
#endif
  }

  ZanInvarSplitHeader* Sibling() const {
    for (ZanInvarSplitHeader* h : LiveHeaders()) {
      if (h != this && h->browser() == browser() && h->mounted() &&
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
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
    loader_ = ZanInvarLoader::ForSurface(kKind);
#else
    loader_ = ZanInvarLoader::Get();
#endif
    if (!loader_->EnsureLoaded() || !loader_->attach_ex() ||
        !UseNativeSplitHeader(loader_->capabilities(), IsShellEnabled(), true))
      return false;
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
#if BUILDFLAG(IS_MAC)
    if (remote) {
      if (!host_->layer()) host_->SetPaintToLayer();
      host_->layer()->SetFillsBoundsOpaquely(false);
    }
#elif BUILDFLAG(IS_WIN)
    ZanWinVsyncPump::Get()->RegisterSurface(Key(), GetWidget());
    if (remote) {
      remote_fallback_sub_ = RegisterWinRemoteFallbackCallback(
          base::BindRepeating(&ZanInvarSplitHeader::OnWinRemoteFallback,
                              weak_.GetWeakPtr()));
    } else if (browser_) {
      const BrowserWindowInterface* bwi = browser_.get();
      obstruction_browser_key_ = reinterpret_cast<uintptr_t>(bwi);
      SetWinChildHwndTopObstruction(bwi, this, true);
      if (views::Widget* w = GetWidget()) {
        if (BrowserView* bv = BrowserView::GetBrowserViewForNativeWindow(
                w->GetNativeWindow())) {
          bv->InvalidateLayout();
        }
        if (w->non_client_view()) {
          w->non_client_view()->InvalidateLayout();
        }
      }
    }
#endif
    SetTopCorners(top_radii_);
    stand_in_->SetVisible(!composited());
    return true;
  }

  void Release() {
    EndPaneDrag();
    if (!mounted()) return;
    carried_ = false;
    const int id = std::exchange(surface_, -1);
    weak_.InvalidateWeakPtrs();
    last_.clear();
#if BUILDFLAG(IS_WIN)
    remote_fallback_sub_ = {};
    if (obstruction_browser_key_) {
      SetWinChildHwndTopObstruction(
          reinterpret_cast<const BrowserWindowInterface*>(
              obstruction_browser_key_),
          this, false);
      obstruction_browser_key_ = 0;
      if (views::Widget* w = GetWidget()) {
        if (BrowserView* bv = BrowserView::GetBrowserViewForNativeWindow(
                w->GetNativeWindow())) {
          bv->InvalidateLayout();
        }
        if (w->non_client_view()) {
          w->non_client_view()->InvalidateLayout();
        }
      }
    }
    ZanWinVsyncPump::Get()->UnregisterSurface(Key());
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
    const bool was_visible = GetVisible();
    Release();
    if (was_visible && Mount()) {
      Sync();
      Push();
    } else {
      SetVisible(false);
    }
  }
#endif

  void Push() {
    if (!mounted() || !browser_ || !GetWidget()) return;
    base::DictValue snap;
    content::WebContents* wc = web_contents_.get();
    const GURL url = (wc && !IsEmptyPlaceholderTab(wc)) ? wc->GetVisibleURL() : GURL();
    snap.Set("url", url.spec());
    snap.Set("host", url.has_port() ? url.GetHost() + ":" + url.GetPort() : url.GetHost());
    snap.Set("title", wc ? base::UTF16ToUTF8(wc->GetTitle()) : std::string());
    snap.Set("canGoBack", wc && wc->GetController().CanGoBack());
    snap.Set("canGoForward", wc && wc->GetController().CanGoForward());
    snap.Set("loading", wc && wc->IsLoading());
    snap.Set("isSecure", !url.SchemeIs("http"));
    snap.Set("active", is_active_);
    snap.Set("darkMode", dark_mode_);
    snap.Set("isPrivate", is_private_);
    snap.Set("paneDragV1", true);
    snap.Set("cornerRadius", static_cast<double>(
        top_radii_.upper_left() > 0.0f ? top_radii_.upper_left() : 8.0f));
    if (wc && browser_->GetTabStripModel()) {
      const int idx = browser_->GetTabStripModel()->GetIndexOfWebContents(wc);
      if (idx != TabStripModel::kNoTab) {
        if (auto* tab = browser_->GetTabStripModel()->GetTabAtIndex(idx))
          snap.Set("tabId", static_cast<int>(tab->GetHandle().raw_value()));
      }
    }
    stand_in_->layer()->AsSolidColor()->SetColor(SkColor4f::FromColor(
        SplitHeaderGround(is_active_, dark_mode_, is_private_)));
    auto json = base::WriteJson(snap);
    if (!json || *json == last_) return;
    last_ = *json;
#if BUILDFLAG(IS_WIN)
    ZanWinVsyncPump::Get()->Kick(Key());
#endif
    loader_->push_snapshot()(surface_, json->data(), json->size());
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
    const int idx = model->GetIndexOfWebContents(wc);
    if (idx == TabStripModel::kNoTab) return false;
    const SplitHeaderAnchor r{args->FindInt("x").value_or(-1), args->FindInt("y").value_or(-1),
                              args->FindInt("w").value_or(-1), args->FindInt("h").value_or(-1)};
    const auto intent = SplitHeaderRoute(method, args->size(), r, width());
    if (!intent) return false;
    auto weak = weak_.GetWeakPtr();
    auto restore_active_focus = [&] {
#if BUILDFLAG(IS_WIN)
      if (weak && sidebar_) {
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
        if (wc->GetController().CanGoBack()) wc->GetController().GoBack();
        restore_active_focus();
        return true;
      case SplitHeaderIntent::kForward:
        if (wc->GetController().CanGoForward()) wc->GetController().GoForward();
        restore_active_focus();
        return true;
      case SplitHeaderIntent::kReload:
        wc->GetController().Reload(content::ReloadType::NORMAL, true);
        restore_active_focus();
        return true;
      case SplitHeaderIntent::kStop:
        wc->Stop();
        restore_active_focus();
        return true;
      case SplitHeaderIntent::kCopy: {
        const GURL url = wc->GetVisibleURL();
        if (url.is_empty() || IsEmptyPlaceholderTab(wc)) return false;
        ui::ScopedClipboardWriter(ui::ClipboardBuffer::kCopyPaste).WriteText(base::UTF8ToUTF16(url.spec()));
        restore_active_focus();
        return true;
      }
      case SplitHeaderIntent::kClose:
        model->CloseWebContentsAt(idx, TabCloseTypes::CLOSE_USER_GESTURE |
                                           TabCloseTypes::CLOSE_CREATE_HISTORICAL_TAB);
        return true;
      case SplitHeaderIntent::kBeginPaneDrag:
        return BeginPaneDrag(gfx::Point(r.x, r.y));
      case SplitHeaderIntent::kEndPaneDrag:
      case SplitHeaderIntent::kCancelPaneDrag:
        return true;  // (over already: above)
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
    }
  }

  base::WeakPtr<BrowserWindowInterface> browser_;
  base::WeakPtr<ZanInvarSidebar> sidebar_;
  base::WeakPtr<content::WebContents> web_contents_;
  // Under a native header: its ground, for while it is away (SetCarried).
  raw_ptr<views::View> stand_in_;
  raw_ptr<views::NativeViewHost> host_;
  raw_ptr<views::View> anchor_;
  raw_ptr<ZanInvarLoader> loader_ = nullptr;
#if BUILDFLAG(IS_WIN)
  base::CallbackListSubscription remote_fallback_sub_;
  uintptr_t obstruction_browser_key_ = 0;
#endif
  int surface_ = -1;
  bool is_active_ = true, dark_mode_ = false, is_private_ = false;
  gfx::RoundedCornersF top_radii_;
  // The pane drag this header's grip began, and whether its pane is part of one.
  std::unique_ptr<ZanPaneDrag> drag_;
  bool carried_ = false;
  int drag_tab_id_ = -1;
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

}  // namespace zan
