// Only the desktop collaborators are mocked. The dispatcher, close logic and
// expression supplied to native Widget::SetBounds come from the shipping file.
#include <algorithm>
#include <cassert>
#include <limits>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#define BUILDFLAG(x) (x)
#define IS_MAC 1
#include "chrome/browser/ui/zan/zan_overlay_floating_policy.h"
#include "chrome/browser/ui/zan/zan_popup.h"
#include "chrome/browser/ui/zan/zan_tab_batch_policy.h"
#include "chrome/browser/ui/zan/zan_win_layout_policy.h"
namespace gfx {
struct Point {
  int a, b;
  int x() const { return a; } int y() const { return b; }
};
struct Rect {
  int a=0, b=0, width_=0, height_=0;
  int x() const { return a; } int y() const { return b; }
  int width() const { return width_; } int height() const { return height_; }
  Point origin() const { return {a,b}; } bool IsEmpty() const { return width_ <= 0 || height_ <= 0; }
  void Offset(int x, int y) { a += x; b += y; }
  void Intersect(const Rect& r) {
    int right = std::min(a+width_,r.a+r.width_);
    int bottom = std::min(b+height_,r.b+r.height_);
    a = std::max(a,r.a); b = std::max(b,r.b);
    width_ = std::max(0,right-a); height_ = std::max(0,bottom-b);
  }
  bool operator==(const Rect&) const = default;
};
}
namespace base {
template<class T> using WeakPtr = T*;
template<class... Args> int BindOnce(Args&&...) { return 0; }
template<class T> std::function<void()> BindOnce(void (T::*method)(bool), T* self, bool arg) {
  return [=] { (self->*method)(arg); };
}
struct ScopedClosureRunner {
  std::function<void()> cleanup;
  ScopedClosureRunner() = default;
  explicit ScopedClosureRunner(std::function<void()> f) : cleanup(std::move(f)) {}
  ScopedClosureRunner(ScopedClosureRunner&& other) : cleanup(std::exchange(other.cleanup, {})) {}
  ScopedClosureRunner& operator=(ScopedClosureRunner&& other) {
    RunAndReset(); cleanup = std::exchange(other.cleanup, {}); return *this;
  }
  ~ScopedClosureRunner() { RunAndReset(); }
  explicit operator bool() const { return !!cleanup; }
  void RunAndReset() { if (auto f = std::exchange(cleanup, {})) f(); }
};
struct SequencedTaskRunner {
  static inline int scheduled = 0;
  static SequencedTaskRunner* GetCurrentDefault() { static SequencedTaskRunner runner; return &runner; }
  void PostDelayedTask(int, int, int) { ++scheduled; }
};
struct DictValue {
  std::map<std::string,std::string> strings;
  std::map<std::string,int> ints;
  std::map<std::string,DictValue> dicts;
  void Set(std::string k, std::string v) { strings[k] = v; }
  void Set(std::string k, int v) { ints[k] = v; }
  void Set(std::string k, DictValue v) { dicts[k] = std::move(v); }
  const std::string* FindString(std::string k) const {
    auto it=strings.find(k); return it==strings.end()?nullptr:&it->second;
  }
  const DictValue* FindDict(std::string k) const {
    auto it=dicts.find(k); return it==dicts.end()?nullptr:&it->second;
  }
  std::optional<int> FindInt(std::string k) const {
    auto it=ints.find(k); return it==ints.end()?std::nullopt:std::optional(it->second);
  }
  const std::string* FindStringByDottedPath(std::string k) const {
    const auto dot=k.find('.');
    auto* child=FindDict(k.substr(0,dot));
    return child ? child->FindString(k.substr(dot+1)) : nullptr;
  }
  DictValue Clone() const { return *this; }
};
static DictValue last_encoded;
std::optional<std::string> WriteJson(const DictValue& d) { last_encoded=d; return "{}"; }
struct Value {
  int value=0;
  std::optional<DictValue> dict;
  std::string str;
  Value() = default;
  explicit Value(DictValue v) : dict(std::move(v)) {}
  explicit Value(int v) : value(v) {}
  explicit Value(std::string v) : str(std::move(v)) {}
};
}
namespace zan {
#define FROM_HERE 0
constexpr int kDeactivationSettleDelay = 1;
struct Widget {
  const uint64_t* revision = nullptr;
  Widget* overlay() { return this; }
  uint64_t root_revision() const { return *revision; }
  std::function<void()> on_focus;
  bool wants_to_be_visible = false;
  int hide_calls = 0;
  std::function<void()> on_hide;
  void Hide() { ++hide_calls; wants_to_be_visible = false; on_hide(); }
  std::function<void()> refresh;
  void RefreshPopupMouseAccess() { refresh(); }
  bool focused=true;
  gfx::Rect client{100,200,1200,800};
  bool IsVisible() const { return true; } bool IsActive() const { return focused; } bool IsDrawn() const { return true; }
  std::unique_ptr<int> LockPaintAsActive() { return std::make_unique<int>(1); }
  Widget* GetWidget() { return this; }
  Widget* GetTopLevelWidget() { return this; }
  void Activate() { focused=true; }
  gfx::Rect GetClientAreaBoundsInScreen() const { return client; }
};
bool CanFocusPopupWindowPlatform(Widget* w) { return w && w->focused; }
namespace views { using Widget = zan::Widget; }
struct ZanWindowGroupManager {
  static ZanWindowGroupManager* GetInstance() { static ZanWindowGroupManager mgr; return &mgr; }
  ZanWindowGroupManager* GetGroupForHost(void*) { return this; }
  Widget* member = nullptr;
  Widget* GetActiveMemberWidget() { return member; }
};
static Widget* dispatch_window = nullptr;
static std::function<void()> end_dispatch;
struct PopupMouseDispatch {
  ~PopupMouseDispatch() { end_dispatch={}; }
  bool RetainForOwner(Widget* owner, std::function<void()> done) {
    if (!dispatch_window || dispatch_window != owner) return false;
    end_dispatch = std::move(done);
    return true;
  }
};
auto ObservePopupMouseDispatch() { return std::make_unique<PopupMouseDispatch>(); }
struct TabStripModel {
  struct Tab { int first_click_leases = 0; };
  static constexpr int kNoTab = -1;
  Tab panes[3];
  int selected=0, partner=1;
  int active_index() const { return selected; }
  int count() const { return 3; }
  Tab* GetTabAtIndex(int i) { return &panes[i]; }
  std::optional<int> GetSplitForTab(int i) const {
    return i == 0 || i == partner ? std::optional(5) : std::nullopt;
  }
  TabStripModel* GetTabStripModel() { return this; }
  TabStripModel* GetActiveWebContents() { return this; }
  void Focus() {}
};
namespace tabs {
struct ScopedAcceptMouseEventsWhileWindowInactive {
  explicit ScopedAcceptMouseEventsWhileWindowInactive(int& n) : count(n) { ++count; }
  ~ScopedAcceptMouseEventsWhileWindowInactive() { --count; }
  int& count;
};
struct InactiveWindowMouseEventController {
  static InactiveWindowMouseEventController* From(TabStripModel::Tab* tab) {
    static InactiveWindowMouseEventController c;
    c.counter = &tab->first_click_leases;
    return &c;
  }
  std::unique_ptr<ScopedAcceptMouseEventsWhileWindowInactive> AcceptMouseEventsWhileWindowInactive() {
    return std::make_unique<ScopedAcceptMouseEventsWhileWindowInactive>(*counter);
  }
  int* counter=nullptr;
};
}
struct WeakFactory { bool GetWeakPtr() const { return true; } };
struct ZanInvarLoader {
  static inline int delivered = 0;
  static inline bool focused = true;
  static inline int native = 1;
  static ZanInvarLoader* ForSidebar() { return Get(); }
  static ZanInvarLoader* Get() { static ZanInvarLoader self; return &self; }
  bool is_loaded() const { return true; }
  auto native_view() { return [](int) -> void* { return &native; }; }
  auto push_snapshot() { return [](int, const char*, size_t) { ++delivered; }; }
};
ZanInvarLoader* OverlayLoader() { return ZanInvarLoader::Get(); }
bool FinishPopupPointerPlatform(void*, bool) { return true; }
bool PointerStartedInSidebarPlatform(void* native, bool keyboard) {
  return keyboard || (native && ZanInvarLoader::focused);
}
void FocusInvarNativeViewPlatform(Widget* host, void*) { if (host->on_focus) host->on_focus(); }
bool InvarNativeViewHasFocusPlatform(void* native) { return native && ZanInvarLoader::focused; }
struct TabStripModelChange {};
struct TabStripSelectionChange {
  void* old_contents = nullptr;
  void* new_contents = nullptr;
  bool active_tab_changed() const { return false; }
};
struct SplitTabChange {};
struct Sidebar {
  static ZanInvarLoader* SurfaceLoader() { return ZanInvarLoader::ForSidebar(); }
  void SyncDrmCommandStateForStrip(TabStripModel*, void*, void*) {}
  void OnTabStripModelChanged(TabStripModel*, const TabStripModelChange&, const TabStripSelectionChange&);
  void OnSplitTabChanged(const SplitTabChange&);
  void PushSnapshot() {}
  void StopOmniboxSession() {}
  PopupOrigin origin{"one","Profile",{1,1}};
  PopupOrigin CurrentPopupOrigin() const { return origin; }
  std::string GetActiveProfileId() const { return origin.profile; }
  TabStripModel model;
  TabStripModel* GetActiveBrowser() { return &model; }
  Widget host;
  Widget* host_view_=&host;
  Widget* shell_view_=&host;
  bool attached_to_host_view_=true;
  int surface_id_=1;
  zan::SnapshotCounters snapshot_counters_;
  zan::ZanSnapshotGate snapshot_gate_;
  WeakFactory weak_factory_;
  base::DictValue BuildSnapshot(const void* = nullptr) const { return {}; } void CommitTabAudioBaseline(const std::vector<std::pair<uintptr_t, uint8_t>>&) {}
  void* NativePopupOpenerView(bool require_drawn=true) const;
  bool PointerStartedInSidebar(bool) const;
  void FinishPopupPointer(const PopupOrigin&,bool);
  void PreparePopupEscapeFocus(const PopupOrigin&);
  void PopupClosed(const PopupOrigin&, uint64_t, base::DictValue, PopupFocusReturn);
  const base::DictValue& receipt() const { return *base::last_encoded.FindDict("popupClosed"); }
  bool restored() const { return receipt().FindInt("restoreFocus").value_or(0); }
};
void FinishLivePagesRailPopupPointer(const PopupOrigin&, bool) {}
void PrepareLivePagesRailPopupEscapeFocus(const PopupOrigin&) {}
void NotifyLivePagesRailPopupClosed(const void*, const PopupOrigin&, uint64_t, base::DictValue&, PopupFocusReturn) {}
#include "receipt.inc"
#include "observers.inc"
struct ZanOverlayWidget {
  ZanOverlayWidget() {
    widget_->on_hide = [this] {
      visible = false;
      OnWidgetVisibilityChanged(widget_.get(), false);
    };
    sidebar.host.revision = &root_revision_;
    sidebar.host.refresh = [this] { RefreshPopupMouseAccess(); };
  }
  void OnWidgetVisibilityChanged(Widget*, bool);
  void OnWidgetVisibilityOnScreenChanged(Widget*, bool);
  void OnWidgetActivationChanged(Widget*, bool);
  void HideIfFocusMovedToBrowser(uint64_t) {}
  void FocusInvarSurface(bool) {}
  void KickVsyncPump() {}
  void MaybeRefreshDefaultBrowserStatus() {}
  base::Value HandlePopup(const std::string&, const base::DictValue&, PopupSurface, const PopupOrigin&, const gfx::Rect&, const gfx::Point&);
  bool ClosePopup(const std::string&, bool = false);
  void DismissPopup();
  uint64_t surface_instance_ = 1;
  PopupSurface surface() const { return {invar_surface_id_, surface_instance_}; }
  void InvalidatePopupSurface();
  void RefreshPopupMouseAccess(bool key_window = true);
  std::vector<std::unique_ptr<tabs::ScopedAcceptMouseEventsWhileWindowInactive>> popup_mouse_access_;
  bool CanPresentPopup() const { return browser.focused || widget_->focused; }
  int transfers=0;
  bool keys_to_sidebar=false;
  void ReleasePopupKeyboard(bool to_sidebar) { ++transfers; keys_to_sidebar=to_sidebar; }
  std::string window_id_="one";
  int invar_surface_id_=2;
  uint64_t overlay_open_seq_=0, root_revision_=0;
  bool visible=false;
  bool attach_ok=true;
  std::string draft;
  bool composing=false;
  Widget browser;
  void* browser_ = nullptr;
  std::unique_ptr<PopupMouseDispatch> popup_mouse_dispatch_;
  Widget* browser_widget_ = &browser;
  std::unique_ptr<Widget> widget_=std::make_unique<Widget>();
  Sidebar sidebar;
  Sidebar* invar_sidebar_=&sidebar;
  struct MruSwitcherStub { void OnPreemptedByOverlay() {} } *mru_switcher_ = nullptr;
  PopupOwner popup_owner_;
  gfx::Rect popup_screen_bounds_, actual_bounds;
  gfx::Rect stage_screen_bounds_;
  bool stage_ = false;
  void EndStage(bool = false, bool = false) { stage_ = false; }
  base::DictValue last_overlay_request_;
  std::string floating_boost_profile_id_;
  std::unique_ptr<int> paint_as_active_lock_;
  struct { ZanOverlayWidget* self; auto GetWeakPtr() { return self; } } weak_factory_{this};
  Widget* GetBrowserWidget() { return &browser; }
  bool IsShowing() const { return visible; }
  bool IsFloatingBoost() const {
    if (popup_owner_.generation != 0) return false;
    const auto* intent = last_overlay_request_.FindString("intent");
    return intent && *intent == "boost";
  }
  bool IsMruSwitcher() const {
    if (popup_owner_.generation != 0 || stage_) return false;
    const auto* intent = last_overlay_request_.FindString("intent");
    return intent && *intent == "mruSwitcher";
  }
  static gfx::Rect FloatingBoostBoundsFor(const gfx::Rect& client, const void* = nullptr) {
    const FloatingOverlayRect b = ComputeFloatingBoostBounds(
        {client.x(), client.y(), client.width(), client.height()});
    return gfx::Rect{b.x, b.y, b.width, b.height};
  }
  gfx::Rect MruSwitcherBoundsFor(Widget* browser_widget) const {
    return browser_widget->GetClientAreaBoundsInScreen();
  }
  std::vector<std::string> update_trace;
  std::function<void()> on_push_delta;
  void SyncBounds() {
    update_trace.emplace_back("SyncBounds");
    auto* browser_widget=GetBrowserWidget();
    actual_bounds =
#include "bounds.inc"
    ;
  }
  bool Show(base::DictValue request) {
    if (!attach_ok) return false;
    widget_->wants_to_be_visible = true;
    visible=true; ++overlay_open_seq_; ++root_revision_;
    last_overlay_request_=std::move(request);
    SyncBounds();
    RefreshPopupMouseAccess();
    return true;
  }
  int hidden_cleanups=0;
  int parks=0;
  struct RawLoaderPtr {
    ZanInvarLoader* p = nullptr;
    ZanInvarLoader* get() const { return p; }
    explicit operator bool() const { return p != nullptr; }
  };
  RawLoaderPtr owner_;
  ZanInvarLoader* SurfaceLoader() const;
  void ParkRemoteLayer(ZanInvarLoader* loader, int id) {
    assert(loader == OverlayLoader() && id == invar_surface_id_);
    ++parks;
  }
  void SetWindowGlassRegionPlatform(Widget*, int, int, int, int, int, bool, double) {}
  void OnRemoteFrameHidden() {}
  bool HideInternal(bool, bool externally_hidden = false) {
#include "native_hide.inc"
    paint_as_active_lock_.reset();
    floating_boost_profile_id_.clear();
    last_overlay_request_ = {};
    RefreshPopupMouseAccess(false);
    assert(parks == hidden_cleanups + 1);
    ++hidden_cleanups;
    draft.clear();
    composing=false;
    return true;
  }
  void PushInvarOverlayDeltaOnly(const base::DictValue&, bool) {
    update_trace.emplace_back("PushDelta");
    if (auto cb = on_push_delta) cb();
  }
};
bool IsLivePagesRailPopupOriginCurrent(const PopupOrigin&) { return false; }
std::optional<bool> LivePagesRailPointerStarted(const PopupOrigin&, bool) {
  return std::nullopt;
}
#include "dispatcher.inc"
#include "visibility.inc"
void Run() {
  static_assert(!OverlayAddress::IsOverlay(1));
  static_assert(OverlayAddress::ForInstance(0) == -1);
  static_assert(OverlayAddress::ForInstance(1u << 30) == -1);
  PopupSurface sidebar{1,1};
  PopupCaller overlay{{OverlayAddress::ForInstance(1),1},false};
  assert(OverlayAddress::IsOverlay(overlay.surface.slot));
  assert(overlay.surface.slot != sidebar.slot);
  assert(overlay.IsLive(sidebar,overlay.surface));
  assert(!overlay.IsLive(sidebar,{OverlayAddress::ForInstance(2),2}));
  for (auto kind : {"tab","folder"}) for (auto source : {"pointer","keyboard"}) {
    ZanOverlayWidget w, other;
    other.window_id_=other.sidebar.origin.window="two";
    gfx::Rect area{-10,-20,1200,800};
    gfx::Point sidebar_origin{110,220};
    base::DictValue p;
    p.Set("popupId", "first"); p.Set("openerToken", "row42");
    p.Set("inputSource", source); p.Set("payload", kind);
    p.Set("anchorLocalDip", RectDict({225,110,0,0}));
    p.Set("boundsLocalDip", RectDict({225,110,212,124}));
    auto invoke=[&](auto& window, std::string method, int caller) {
      return window.HandlePopup(method,p,{caller,1},window.sidebar.origin,area,sidebar_origin);
    };
    assert(invoke(w,"popupGeometry",1).dict->FindInt("x")==-10);
    assert(!invoke(w,"popupOpen",2).value);
    // Cocoa leaves the parent's responder in place while the popup owns keys.
    // A right-click from the page must never redirect keys after page focusin.
    p.Set("windowId",w.window_id_);
    for (bool started_in_sidebar : {false, true}) {
      bool sidebar_keys = started_in_sidebar;
      ZanInvarLoader::focused=started_in_sidebar;
      w.sidebar.host.on_focus=[&] { sidebar_keys=true; ZanInvarLoader::focused=true; };
      auto original_hide=w.widget_->on_hide;
      bool page_focusin=false;
      w.widget_->on_hide=[&] { page_focusin=!sidebar_keys; original_hide(); };
      int issued=invoke(w,"popupOpen",1).value;
      p.Set("generation",issued); p.Set("reason","escape");
      assert(issued && invoke(w,"popupClose",2).value);
      bool expect_sidebar=started_in_sidebar || std::string_view(source)=="keyboard";
      assert(sidebar_keys==expect_sidebar && w.sidebar.restored()==expect_sidebar);
      assert(page_focusin==!sidebar_keys);
      w.widget_->on_hide=original_hide; w.sidebar.host.on_focus={};
    }
    ZanInvarLoader::focused=true;
    w.attach_ok=false;
    assert(!invoke(w,"popupOpen",1).value && !w.visible);
    w.attach_ok=true;
    p.Set("payload",std::string(8193,'a'));
    assert(!invoke(w,"popupOpen",1).value);
    p.Set("payload",std::string(8192,'a'));
    int gen=invoke(w,"popupOpen",1).value;
    assert(gen > 0 && w.visible && w.actual_bounds==gfx::Rect(335,330,212,124));
    assert(w.sidebar.model.panes[0].first_click_leases==1 &&
           w.sidebar.model.panes[1].first_click_leases==1 &&
           w.sidebar.model.panes[2].first_click_leases==0);
    w.sidebar.model.selected=2;
    w.sidebar.OnTabStripModelChanged(&w.sidebar.model,{},{});
    assert(w.sidebar.model.panes[0].first_click_leases==0 &&
           w.sidebar.model.panes[1].first_click_leases==0 &&
           w.sidebar.model.panes[2].first_click_leases==1);
    w.sidebar.model.partner=2;
    w.sidebar.OnSplitTabChanged({});
    assert(w.sidebar.model.panes[0].first_click_leases==1 &&
           w.sidebar.model.panes[1].first_click_leases==0 &&
           w.sidebar.model.panes[2].first_click_leases==1);
    // AppKit changes the key window inside the original down dispatch. Its
    // subsequent first-mouse query must still see the originating tab's lease.
    for (bool grouped : {false, true}) {
      auto* manager = ZanWindowGroupManager::GetInstance();
      manager->member = grouped ? &other.browser : nullptr;
      dispatch_window = grouped ? &other.browser : &w.browser;
      w.widget_->focused=false;
      w.OnWidgetActivationChanged(w.widget_.get(), false);
      assert(end_dispatch && w.sidebar.model.panes[2].first_click_leases==1);
      auto dispatched = end_dispatch;
      dispatched();
      assert(!end_dispatch && w.sidebar.model.panes[2].first_click_leases==0);
      // A mouse-down delivered to any other window expires immediately.
      dispatch_window = grouped ? &w.browser : &other.browser;
      w.widget_->focused=true; w.RefreshPopupMouseAccess();
      w.widget_->focused=false; w.OnWidgetActivationChanged(w.widget_.get(), false);
      assert(!end_dispatch && w.popup_mouse_access_.empty());
      w.widget_->focused=true; w.RefreshPopupMouseAccess();
    }
    ZanWindowGroupManager::GetInstance()->member=nullptr;
    dispatch_window=nullptr;
    w.OnWidgetActivationChanged(w.widget_.get(), false);
    assert(w.popup_mouse_access_.empty());
    w.widget_->focused=false; w.RefreshPopupMouseAccess();
    assert(w.popup_mouse_access_.empty());
    w.widget_->focused=true; w.RefreshPopupMouseAccess();
    assert(invoke(other,"popupOpen",1).value>0);
    p.Set("windowId","one"); p.Set("generation",gen); p.Set("reason","escape");
    assert(!invoke(other,"popupClose",2).value && other.visible);
    p.Set("boundsLocalDip",RectDict({1090,710,210,140}));
    w.update_trace.clear();
    assert(invoke(w,"popupUpdate",2).value==gen);
    assert((w.update_trace==std::vector<std::string>{"PushDelta","SyncBounds"}));
    assert(w.actual_bounds==gfx::Rect(1200,930,100,70));
    // Reentrancy during PushInvarOverlayDeltaOnly that invalidates generation must skip SyncBounds.
    {
      const auto saved_owner = w.popup_owner_;
      const auto saved_bounds = w.actual_bounds;
      w.update_trace.clear();
      w.on_push_delta = [&] { w.popup_owner_.generation = 0; };
      assert(!invoke(w,"popupUpdate",2).value);
      assert((w.update_trace==std::vector<std::string>{"PushDelta"}));
      assert(w.actual_bounds==saved_bounds);
      w.on_push_delta = {};
      w.popup_owner_ = saved_owner;
    }
    const auto* anchor=w.last_overlay_request_.FindDict("popup")->FindDict("anchorInOverlayDip");
    assert(anchor && anchor->FindInt("x")==-865 && anchor->FindInt("y")==-600);
    p.Set("popupId","wrong");
    assert(!invoke(w,"popupClose",2).value && w.visible);
    p.Set("popupId","first");
    w.sidebar.origin.profile="Other";
    assert(!invoke(w,"popupUpdate",2).value && w.visible);
    w.sidebar.origin.profile="Profile";
    // A -> B -> A restored the name and still occupies the same ABI slot.
    w.sidebar.origin.profile_revision+=2;
    assert(!invoke(w,"popupUpdate",2).value && w.visible);
    w.sidebar.origin.profile_revision-=2;
    ++w.sidebar.origin.surface.instance;
    assert(!invoke(w,"popupUpdate",2).value && w.visible);
    --w.sidebar.origin.surface.instance;
    assert(!invoke(w,"popupClose",7).value && w.visible);
    // Cocoa returns key to the parent while Hide is on the stack. If the
    // page is still its first responder then the page receives a focusin.
    bool sidebar_responder = false;
    int page_focusins = 0;
    w.sidebar.host.on_focus = [&] { sidebar_responder = true; };
    auto normal_hide = w.widget_->on_hide;
    w.widget_->on_hide = [&] {
      if (!sidebar_responder) ++page_focusins;
      normal_hide();
    };
    assert(invoke(w,"popupClose",2).value && w.sidebar.restored() && !w.visible);
    assert(sidebar_responder && page_focusins == 0);
    w.widget_->on_hide = normal_hide;
    w.sidebar.host.on_focus = {};

    assert(w.sidebar.receipt().FindString("openerToken") &&
           *w.sidebar.receipt().FindString("openerToken")=="row42");
    assert(w.popup_mouse_access_.empty());
    const auto before=ZanInvarLoader::delivered;
    const auto old_origin=w.sidebar.origin;
    assert(w.sidebar.snapshot_gate_.ShouldPush("{\"tabs\":2}") && !w.sidebar.snapshot_gate_.ShouldPush("{\"tabs\":2}"));
    w.sidebar.origin.profile="Other";
    w.sidebar.PopupClosed(old_origin,w.root_revision_,{},PopupFocusReturn::kSidebar);
    assert(ZanInvarLoader::delivered==before && !w.sidebar.snapshot_gate_.ShouldPush("{\"tabs\":2}"));
    w.sidebar.origin.profile="Profile";
    w.sidebar.PopupClosed(old_origin,w.root_revision_,{},PopupFocusReturn::kSidebar);
    assert(ZanInvarLoader::delivered==before+1 && w.sidebar.snapshot_gate_.ShouldPush("{\"tabs\":2}"));
    PopupCaller old_call{other.surface(),false};
    assert(old_call.IsLive(other.sidebar.origin.surface,other.surface()));
    // A reused popup ID at a fresh generation, then a different root with
    // an uncommitted draft. Neither may be closed by the old message.
    int next=invoke(w,"popupOpen",1).value;
    assert(next>gen && !invoke(w,"popupClose",2).value && w.visible);
    p.Set("generation",next);
    w.widget_->focused=false;
    assert(invoke(w,"popupClose",2).value && !w.sidebar.restored());
    w.visible=true; w.draft="漢"; w.composing=true;
    assert(!invoke(w,"popupClose",2).value && w.visible && w.draft=="漢" && w.composing);

    w.visible=false;
    for (auto reason : {"outside","action"}) {
      w.widget_->focused=true;
      p.Set("generation",invoke(w,"popupOpen",1).value);
      p.Set("reason",reason);
      const auto transfers=w.transfers;
      assert(invoke(w,"popupClose",2).value && !w.sidebar.restored() && w.transfers==transfers+1);
    }
    // A row that opened a field in the sidebar closes its menu with the keys
    // going there, wherever they were before the menu. Only its own close
    // may ask: a press outside the menu leaves them where they fall.
    for (auto reason : {"action","outside"}) for (bool started_in_sidebar : {false, true}) {
      const bool row = std::string_view(reason)=="action";
      bool sidebar_keys=false, page_focusin=false;
      ZanInvarLoader::focused=started_in_sidebar;
      w.sidebar.host.on_focus=[&] { sidebar_keys=true; ZanInvarLoader::focused=true; };
      auto original_hide=w.widget_->on_hide;
      w.widget_->on_hide=[&] { page_focusin=!sidebar_keys; original_hide(); };
      w.widget_->focused=true;
      p.Set("generation",invoke(w,"popupOpen",1).value);
      p.Set("reason",reason); p.Set("focus","sidebar");
      assert(invoke(w,"popupClose",2).value && !w.visible);
      assert(sidebar_keys==row && w.sidebar.restored()==row && w.keys_to_sidebar==row);
      assert(page_focusin==!row);
      w.widget_->on_hide=original_hide; w.sidebar.host.on_focus={};
      p.strings.erase("focus");
    }
    ZanInvarLoader::focused=true;
    p.Set("generation",invoke(w,"popupOpen",1).value);
    p.Set("boundsLocalDip",RectDict({12,13,0,0}));
    assert(!invoke(w,"popupUpdate",2).value && !w.visible && !w.sidebar.restored());
    // Cocoa may order out the child with its parent; deactivation may be
    // the first observer notification after Widget::IsVisible() turns false.
    for (int path = 0; path < 5; ++path) {
      p.Set("boundsLocalDip",RectDict({225,110,212,124}));
      int opened=invoke(w,"popupOpen",1).value;
      assert(opened && !w.popup_mouse_access_.empty());
      dispatch_window=&w.browser;
      w.widget_->focused=false;
      w.OnWidgetActivationChanged(w.widget_.get(),false);
      assert(end_dispatch && !w.popup_mouse_access_.empty());
      dispatch_window=nullptr;
      const int cleanups=w.hidden_cleanups;
      Widget* observed = path == 1 || path == 3 ? &w.browser : w.widget_.get();
      if (path == 4) {
        w.visible=false;
        w.OnWidgetActivationChanged(observed,false);
      } else if (path < 2) {
        w.OnWidgetVisibilityChanged(observed,false);
      } else {
        w.OnWidgetVisibilityOnScreenChanged(observed,false);
      }
      assert(w.popup_mouse_access_.empty() && w.sidebar.model.panes[0].first_click_leases==0 &&
             w.sidebar.model.panes[1].first_click_leases==0 && w.sidebar.model.panes[2].first_click_leases==0 && !w.popup_owner_.generation && !w.visible);
      const auto sent=ZanInvarLoader::delivered;
      w.OnWidgetActivationChanged(observed,false);
      w.OnWidgetVisibilityChanged(observed,false);
      assert(!end_dispatch && ZanInvarLoader::delivered==sent && w.hidden_cleanups==cleanups+1);
      w.widget_->focused=true;
    }
    // The parent orders out its child without clearing Cocoa's request to
    // show it. Restore the parent before the warm widget is reclaimed.
    int before_hide=invoke(w,"popupOpen",1).value;
    assert(before_hide && w.widget_->wants_to_be_visible);
    const int hide_calls=w.widget_->hide_calls;
    w.visible=false;
    w.OnWidgetVisibilityChanged(&w.browser,false);
    w.visible=w.widget_->wants_to_be_visible;  // Cocoa OrderChildren()
    assert(!w.visible && w.widget_->hide_calls==hide_calls+1);
    int page_clicks=0, overlay_clicks=0;
    (w.visible ? overlay_clicks : page_clicks)++;  // hit in the old menu rect
    assert(page_clicks==1 && overlay_clicks==0);
    int reopened=invoke(w,"popupOpen",1).value;
    assert(reopened>before_hide && w.visible);
    p.Set("generation",reopened);
    assert(invoke(w,"popupClose",2).value);

    p.Set("reason","escape");
    p.Set("generation",invoke(w,"popupOpen",1).value);
    const auto before_reentry=ZanInvarLoader::delivered;
    for (int replace_when : {1, 2}) {
      int focus_requests = 0;
      w.sidebar.host.on_focus=[&] {
        if (++focus_requests == replace_when) {
          ++w.root_revision_; w.visible=true; w.draft="new command";
        }
      };
      assert(invoke(w,"popupClose",2).value && w.visible && w.draft=="new command");
      assert(ZanInvarLoader::delivered==before_reentry);
      w.visible=false;
      if (replace_when==1) p.Set("generation",invoke(w,"popupOpen",1).value);
    }
    for (bool lose_window : {true,false}) {
      p.Set("generation",invoke(w,"popupOpen",1).value);
      int focus_requests = 0;
      w.sidebar.host.on_focus=[&] {
        if (++focus_requests == 1) return;  // before Hide, not receipt publication
        if (lose_window) w.sidebar.host.focused=false;
        else ZanInvarLoader::focused=false;
      };
      assert(invoke(w,"popupClose",2).value && !w.sidebar.restored());
      w.sidebar.host.focused=ZanInvarLoader::focused=true;
    }
    w.sidebar.host.on_focus={};
    const auto revision=other.root_revision_;
    const auto caller=other.surface();
    other.InvalidatePopupSurface();
    other.visible=false;
    assert(other.root_revision_!=revision && other.surface()!=caller && other.popup_mouse_access_.empty());
    assert(!old_call.IsLive(other.sidebar.origin.surface,other.surface()));
    p.Set("windowId","two"); p.Set("generation",1);
    assert(!invoke(other,"popupUpdate",1).value);
  }
  // Display work area larger than the browser client area: a popup placed past
  // the browser window's right/bottom edges stays unclipped until the display
  // edge and lands at exact screen coordinates via sidebar_origin_in_screen.
  {
    ZanOverlayWidget w;
    w.browser.client = gfx::Rect{100, 200, 320, 400};
    gfx::Point sidebar_origin{110, 220};
    // Display work area (0, 25, 1728, 1092) in sidebar-local DIP:
    gfx::Rect display_area{-110, -195, 1728, 1092};
    base::DictValue p;
    p.Set("popupId", "outside-window");
    p.Set("openerToken", "space-row");
    p.Set("inputSource", "pointer");
    p.Set("payload", "space");
    p.Set("anchorLocalDip", RectDict({225, 360, 0, 0}));
    // Extends past both browser right (310 local) and browser bottom (380 local),
    // but fits inside display work area (right 1618, bottom 897).
    p.Set("boundsLocalDip", RectDict({225, 360, 220, 240}));
    int gen = w.HandlePopup("popupOpen", p, {1, 1}, w.sidebar.origin,
                            display_area, sidebar_origin).value;
    assert(gen > 0 && w.visible);
    assert(w.actual_bounds == gfx::Rect(335, 580, 220, 240));
    // Past the display bottom (897 local -> 1117 screen): host clips to display edge.
    p.Set("windowId", w.window_id_);
    p.Set("generation", gen);
    p.Set("boundsLocalDip", RectDict({225, 800, 220, 200}));
    assert(w.HandlePopup("popupUpdate", p, {2, 1}, w.sidebar.origin,
                         display_area, sidebar_origin).value == gen);
    assert(w.actual_bounds == gfx::Rect(335, 1020, 220, 97));
  }
  // Floating Boost lifecycle: holds first-click mouse lease while active;
  // external hide (IsShowing() -> false) + deactivation must release all
  // leases, observers, and paint_as_active_lock_; profile switch while hidden
  // must auto-close upon visibility restore.
  {
    ZanOverlayWidget w;
    w.sidebar.origin.profile = "p1";
    base::DictValue boost_req;
    boost_req.Set("intent", "boost");
    assert(w.Show(std::move(boost_req)));
    w.floating_boost_profile_id_ = "p1";
    w.paint_as_active_lock_ = w.browser.LockPaintAsActive();
    w.RefreshPopupMouseAccess(true);
    assert(w.IsFloatingBoost());
    assert(!w.popup_mouse_access_.empty() && w.popup_mouse_dispatch_ != nullptr);
    assert(w.paint_as_active_lock_ != nullptr);
    assert(w.sidebar.model.panes[0].first_click_leases == 1);
    assert(w.sidebar.model.panes[1].first_click_leases == 1);
    // External hide (e.g. AppKit ordering out child with minimized parent):
    // IsShowing() becomes false before OnWidgetVisibilityChanged / deactivation.
    w.visible = false;
    w.OnWidgetVisibilityChanged(w.widget_.get(), false);
    assert(w.popup_mouse_access_.empty() && !w.popup_mouse_dispatch_);
    assert(!w.paint_as_active_lock_);
    assert(w.sidebar.model.panes[0].first_click_leases == 0);
    assert(w.sidebar.model.panes[1].first_click_leases == 0);
    // Deactivation while externally hidden keeps 0 leases and 0 observers.
    w.widget_->focused = false;
    w.OnWidgetActivationChanged(w.widget_.get(), false);
    assert(w.popup_mouse_access_.empty() && !w.popup_mouse_dispatch_);
    assert(!w.paint_as_active_lock_);
    // Switch profile while externally hidden, then restore visibility:
    // Boost must auto-close rather than appearing over Profile B.
    w.sidebar.origin.profile = "p2";
    w.visible = true;
    w.OnWidgetVisibilityChanged(w.widget_.get(), true);
    assert(!w.visible && !w.IsFloatingBoost());
    assert(w.floating_boost_profile_id_.empty());
    assert(w.hidden_cleanups == 1);
    assert(w.popup_mouse_access_.empty() && !w.popup_mouse_dispatch_);
  }
}
}
int main() { zan::Run(); }
