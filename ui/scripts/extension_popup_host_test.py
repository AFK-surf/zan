#!/usr/bin/env python3
"""Compile the real `zan_extension_actions.cc` against M160-shaped stubs and drive TriggerAction.

Checks that an extension action popup gets the Zan floating frame after
`ExtensionPopup::ShowPopup` (12pt rounded frame + clipped web contents,
elevation-16 shadow, explicit 1px stroke), the vertical-inset fallback when the
platform cannot clip the native view, null-safety for every optional piece,
and that clicking the same action again still toggles the popup closed.
The views/bubble signatures mirror Chromium M160 (`5a8465c2f0d8`):
`DialogDelegate::{set_use_round_corners,set_corner_radius,GetBubbleFrameView}`,
`BubbleFrameView::{bubble_border,SetRoundedCorners}`,
`BubbleBorder::{set_md_shadow_elevation,set_draw_border_stroke(std::optional<bool>)}`,
`NativeViewHost::SetNativeViewCornerRadii`, `WebView::holder`, `views::AsViewClass`.
Evidence label: Mock host (M160 stubs), not Real Chromium.
"""

import sys

from cpp_host_harness import ZAN_DIR, compile_and_run
import chromium_test_stubs as stubs

WORLD = r"""
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#define BUILDFLAG(flag) (BUILDFLAG_INTERNAL_##flag())
#define BUILDFLAG_INTERNAL_ENABLE_EXTENSIONS() (1)

template <typename T>
using raw_ptr = T*;

namespace base {
template <typename Sig>
class OnceCallback;
template <typename R, typename... Args>
class OnceCallback<R(Args...)> {
 public:
  OnceCallback() = default;
  template <typename F>
  OnceCallback(F&& fn) : fn_(std::forward<F>(fn)) {}
  explicit operator bool() const { return static_cast<bool>(fn_); }
  R Run(Args... args) && {
    auto f = std::move(fn_);
    fn_ = nullptr;
    return f(std::forward<Args>(args)...);
  }
 private:
  std::function<R(Args...)> fn_;
};
template <typename Sig>
class RepeatingCallback;
template <typename R, typename... Args>
class RepeatingCallback<R(Args...)> {
 public:
  RepeatingCallback() = default;
  template <typename F>
  RepeatingCallback(F&& fn) : fn_(std::forward<F>(fn)) {}
  explicit operator bool() const { return static_cast<bool>(fn_); }
  R Run(Args... args) const { return fn_(std::forward<Args>(args)...); }
 private:
  std::function<R(Args...)> fn_;
};
using OnceClosure = OnceCallback<void()>;
using RepeatingClosure = RepeatingCallback<void()>;
""" + stubs.BASE_WEAK_PTR + stubs.BASE_SCOPED_OBSERVATION + r"""
template <typename F, typename... Bound>
auto BindOnce(F fn, Bound... bound) {
  return [fn, bound...](auto&&... args) mutable {
    return fn(bound..., std::forward<decltype(args)>(args)...);
  };
}
template <typename C, typename Arg>
RepeatingClosure BindRepeating(void (C::*method)(const std::string&), WeakPtr<C> self, Arg arg) {
  return RepeatingClosure([method, self, arg]() {
    if (self) ((*self.operator->()).*method)(arg);
  });
}

struct Value {
  std::variant<std::monostate, bool, std::string> v;
  Value() = default;
  Value(bool b) : v(b) {}
  Value(std::string s) : v(std::move(s)) {}
  Value(const char* s) : v(std::string(s)) {}
};
struct DictValue {
  std::map<std::string, Value> m;
  void Set(const std::string& k, Value v) { m[k] = std::move(v); }
};
struct ListValue {
  std::vector<DictValue> items;
  void Append(DictValue d) { items.push_back(std::move(d)); }
  size_t size() const { return items.size(); }
};
}  // namespace base

class GURL {
 public:
  GURL() = default;
  explicit GURL(std::string s) : spec_(std::move(s)) {}
  bool is_valid() const { return !spec_.empty(); }
 private:
  std::string spec_;
};

class SkBitmap {
 public:
  uint32_t getGenerationID() const { return 1; }
  bool drawsNothing() const { return true; }
};

namespace gfx {
class Image {
 public:
  bool IsEmpty() const { return true; }
  SkBitmap AsBitmap() const { return SkBitmap(); }
};
class Insets {
 public:
  static constexpr Insets TLBR(int top, int left, int bottom, int right) {
    Insets i;
    i.top_ = top; i.left_ = left; i.bottom_ = bottom; i.right_ = right;
    return i;
  }
  constexpr int top() const { return top_; }
  constexpr int left() const { return left_; }
  constexpr int bottom() const { return bottom_; }
  constexpr int right() const { return right_; }
 private:
  int top_ = 0, left_ = 0, bottom_ = 0, right_ = 0;
};
class RoundedCornersF {
 public:
  constexpr RoundedCornersF() : RoundedCornersF(0.0f) {}
  constexpr explicit RoundedCornersF(float all) : RoundedCornersF(all, all, all, all) {}
  constexpr RoundedCornersF(float ul, float ur, float lr, float ll)
      : ul_(ul), ur_(ur), lr_(lr), ll_(ll) {}
  constexpr float upper_left() const { return ul_; }
  constexpr float upper_right() const { return ur_; }
  constexpr float lower_right() const { return lr_; }
  constexpr float lower_left() const { return ll_; }
 private:
  float ul_, ur_, lr_, ll_;
};
}  // namespace gfx

// Ordered record of every frame mutation the code under test makes.
inline std::vector<std::string>& Log() {
  static std::vector<std::string> log;
  return log;
}

class Profile;
class ProfileObserver {
 public:
  virtual ~ProfileObserver() = default;
  virtual void OnProfileWillBeDestroyed(Profile* profile) = 0;
};
class Profile {
 public:
  bool IsOffTheRecord() const { return false; }
  void AddObserver(ProfileObserver* o) { observers.insert(o); }
  void RemoveObserver(ProfileObserver* o) { observers.erase(o); }
  std::set<ProfileObserver*> observers;
};

class ToolbarActionsModel {
 public:
  using ActionId = std::string;
  class Observer {
   public:
    virtual ~Observer() = default;
    virtual void OnToolbarActionAdded(const ActionId& id) = 0;
    virtual void OnToolbarActionRemoved(const ActionId& id) = 0;
    virtual void OnToolbarActionUpdated(const ActionId& id) = 0;
    virtual void OnToolbarModelInitialized() = 0;
    virtual void OnToolbarPinnedActionsChanged() = 0;
    virtual void OnToolbarActionsModelShutdown() = 0;
  };
  static ToolbarActionsModel* Get(Profile*);
  const std::set<ActionId>& action_ids() const { return ids; }
  const std::vector<ActionId>& pinned_action_ids() const { return pinned; }
  bool IsActionPinned(const ActionId&) const { return false; }
  bool IsActionForcePinned(const ActionId&) const { return false; }
  void SetActionVisibility(const ActionId&, bool) {}
  void AddObserver(Observer* o) { observers.insert(o); }
  void RemoveObserver(Observer* o) { observers.erase(o); }
  std::set<ActionId> ids;
  std::vector<ActionId> pinned;
  std::set<Observer*> observers;
};

namespace content {
class WebContents {};
}  // namespace content

class TabStripModel {
 public:
  content::WebContents* GetActiveWebContents() const { return active; }
  content::WebContents* active = nullptr;
};

class BrowserWindowInterface {
 public:
  Profile* GetProfile() { return profile; }
  TabStripModel* GetTabStripModel() { return &tabs; }
  Profile* profile = nullptr;
  TabStripModel tabs;
};

namespace sessions {
class SessionID {
 public:
  explicit SessionID(int id) : id_(id) {}
  int id() const { return id_; }
 private:
  int id_;
};
class SessionTabHelper {
 public:
  static SessionID IdForTab(const content::WebContents*) { return SessionID(7); }
};
}  // namespace sessions

namespace extensions {
class Extension {
 public:
  explicit Extension(std::string id) : id_(std::move(id)) {}
  const std::string& id() const { return id_; }
  const std::string& name() const { return id_; }
 private:
  std::string id_;
};
class ExtensionAction {
 public:
  static constexpr int kDefaultTabId = -1;
  enum class ShowAction { kNone, kShowPopup, kToggleSidePanel };
  bool GetIsVisible(int) const { return true; }
  std::string GetTitle(int) const { return "title"; }
  std::string GetDisplayBadgeText(int) const { return ""; }
  GURL GetPopupUrl(int) const { return GURL("chrome-extension://ext/popup.html"); }
};
class ExtensionSet {
 public:
  const Extension* GetByID(const std::string& id) const {
    auto it = by_id.find(id);
    return it == by_id.end() ? nullptr : it->second;
  }
  std::map<std::string, const Extension*> by_id;
};
class ExtensionRegistry {
 public:
  static ExtensionRegistry* Get(Profile*);
  const ExtensionSet& enabled_extensions() const { return enabled; }
  ExtensionSet enabled;
};
class ExtensionActionManager {
 public:
  static ExtensionActionManager* Get(Profile*);
  ExtensionAction* GetExtensionAction(const Extension& ext) {
    auto it = actions.find(ext.id());
    return it == actions.end() ? nullptr : it->second;
  }
  std::map<std::string, ExtensionAction*> actions;
};
class ExtensionActionIconFactory {
 public:
  class Observer {
   public:
    virtual ~Observer() = default;
    virtual void OnIconUpdated() = 0;
  };
  ExtensionActionIconFactory(const Extension*, ExtensionAction*, Observer*) {}
  gfx::Image GetIcon(int) { return gfx::Image(); }
};
class SitePermissionsHelper {
 public:
  enum class SiteInteraction { kNone, kWithheld, kActiveTab, kGranted };
  explicit SitePermissionsHelper(Profile*) {}
  SiteInteraction GetSiteInteraction(const Extension&, content::WebContents*) const {
    return SiteInteraction::kNone;
  }
};
class SidePanelService {
 public:
  static SidePanelService* Get(Profile*) { return nullptr; }
  bool HasSidePanelActionForTab(const Extension&, int) const { return false; }
};
class ExtensionActionRunner {
 public:
  static ExtensionActionRunner* GetForWebContents(content::WebContents*);
  ExtensionAction::ShowAction RunAction(const Extension*, bool) {
    return ExtensionAction::ShowAction::kShowPopup;
  }
};
class ExtensionHost {
 public:
  virtual ~ExtensionHost() = default;
};
class ExtensionViewHost : public ExtensionHost {};
class ExtensionViewHostFactory {
 public:
  static std::unique_ptr<ExtensionViewHost> CreatePopupHost(const Extension&, const GURL&,
                                                            BrowserWindowInterface*) {
    return std::make_unique<ExtensionViewHost>();
  }
};
namespace side_panel_util {
inline void ToggleExtensionSidePanel(BrowserWindowInterface*, const std::string&) {}
}  // namespace side_panel_util
}  // namespace extensions

enum class PopupShowAction { kShow, kShowAndInspect };
using ShowPopupCallback = base::OnceCallback<void(extensions::ExtensionHost*)>;

namespace views {
class Border {
 public:
  explicit Border(const gfx::Insets& insets) : insets_(insets) {}
  const gfx::Insets& GetInsets() const { return insets_; }
 private:
  gfx::Insets insets_;
};
inline std::unique_ptr<Border> CreateEmptyBorder(const gfx::Insets& insets) {
  return std::make_unique<Border>(insets);
}

class View {
 public:
  virtual ~View() = default;
  void SetBorder(std::unique_ptr<Border> b) {
    Log().push_back("contents.SetBorder");
    border_ = std::move(b);
  }
  Border* GetBorder() const { return border_.get(); }
  void InvalidateLayout() { Log().push_back(log_name + ".InvalidateLayout"); }
  std::string log_name = "view";
 private:
  std::unique_ptr<Border> border_;
};

template <typename V>
bool IsViewClass(const View* view) {
  return dynamic_cast<const V*>(view) != nullptr;
}
template <typename V>
V* AsViewClass(View* view) {
  return IsViewClass<V>(view) ? static_cast<V*>(view) : nullptr;
}

class NativeViewHost : public View {
 public:
  bool SetNativeViewCornerRadii(const gfx::RoundedCornersF& corner_radii) {
    Log().push_back("holder.SetNativeViewCornerRadii");
    radii = corner_radii;
    return supports_clip;
  }
  gfx::RoundedCornersF radii;
  bool supports_clip = true;
};

class WebView : public View {
 public:
  NativeViewHost* holder() { return holder_; }
  NativeViewHost* holder_ = nullptr;
};

class BubbleBorder {
 public:
  enum Arrow { TOP_LEFT, TOP_RIGHT, BOTTOM_LEFT, BOTTOM_RIGHT, NONE };
  void set_md_shadow_elevation(int shadow_elevation) {
    Log().push_back("border.set_md_shadow_elevation");
    md_shadow_elevation = shadow_elevation;
  }
  void set_draw_border_stroke(std::optional<bool> draw_border_stroke) {
    Log().push_back("border.set_draw_border_stroke");
    draw_stroke = draw_border_stroke;
  }
  void set_rounded_corners(const gfx::RoundedCornersF& radii) { rounded_corners = radii; }
  std::optional<int> md_shadow_elevation;
  std::optional<bool> draw_stroke;
  gfx::RoundedCornersF rounded_corners;
};

class BubbleFrameView : public View {
 public:
  BubbleBorder* bubble_border() const { return bubble_border_; }
  void SetRoundedCorners(const gfx::RoundedCornersF& radii) {
    Log().push_back("frame.SetRoundedCorners");
    bubble_border_->set_rounded_corners(radii);  // M160 dereferences unchecked.
  }
  BubbleBorder* bubble_border_ = nullptr;
};

class Widget {
 public:
  explicit Widget(std::function<void()> on_close) : on_close_(std::move(on_close)) {}
  void Close() {
    if (auto f = std::move(on_close_)) {
      on_close_ = nullptr;
      f();
    }
  }
 private:
  std::function<void()> on_close_;
};

class BubbleAnchor {
 public:
  BubbleAnchor(View* view) : view_(view) {}
  View* view() const { return view_; }
 private:
  View* view_;
};

class BubbleDialogDelegate {
 public:
  virtual ~BubbleDialogDelegate() = default;
  static BubbleDialogDelegate* GetAnchoredDialog(BubbleAnchor anchor);
  void set_use_round_corners(bool round) { round_corners = round; }
  void set_corner_radius(int radius) { corner_radius = radius; }
  BubbleFrameView* GetBubbleFrameView() const { return frame; }
  virtual View* GetInitiallyFocusedView() { return focused; }
  virtual View* GetContentsView() { return contents; }
  Widget* GetWidget() { return widget.get(); }
  void SizeToContents() { Log().push_back("bubble.SizeToContents"); }

  bool round_corners = true;
  std::optional<int> corner_radius;
  BubbleFrameView* frame = nullptr;
  View* focused = nullptr;
  View* contents = nullptr;
  std::unique_ptr<Widget> widget;
};
class BubbleDialogDelegateView : public BubbleDialogDelegate, public View {};
}  // namespace views

class ExtensionPopup : public views::BubbleDialogDelegateView {
 public:
  static void ShowPopup(BrowserWindowInterface* browser,
                        std::unique_ptr<extensions::ExtensionViewHost> host,
                        views::BubbleAnchor anchor,
                        views::BubbleBorder::Arrow arrow,
                        PopupShowAction show_action,
                        ShowPopupCallback callback);
};

namespace zan {
inline bool IsEmptyPlaceholderTab(const content::WebContents*) { return false; }
inline bool IsFaviconHostCached(const std::string&, const std::string&) { return false; }
inline bool PushFaviconBitmapIfChanged(const std::string&, const std::string&, const SkBitmap&,
                                       uintptr_t = 0, bool = true) {
  return false;
}
}  // namespace zan
"""

STUB_PATHS = (
    "base/functional/bind.h",
    "base/functional/callback.h",
    "base/memory/raw_ptr.h",
    "base/memory/weak_ptr.h",
    "base/scoped_observation.h",
    "base/values.h",
    "chrome/browser/extensions/api/side_panel/side_panel_service.h",
    "chrome/browser/extensions/extension_action_runner.h",
    "chrome/browser/extensions/extension_view_host.h",
    "chrome/browser/extensions/extension_view_host_factory.h",
    "chrome/browser/profiles/profile.h",
    "chrome/browser/profiles/profile_observer.h",
    "chrome/browser/ui/browser_window/public/browser_window_interface.h",
    "chrome/browser/ui/extensions/extension_popup_types.h",
    "chrome/browser/ui/extensions/extension_side_panel_utils.h",
    "chrome/browser/ui/tabs/tab_strip_model.h",
    "chrome/browser/ui/toolbar/toolbar_actions_model.h",
    "chrome/browser/ui/views/extensions/extension_popup.h",
    "chrome/browser/ui/zan/zan_hooks.h",
    "chrome/browser/ui/zan/zan_tab_meta.h",
    "components/sessions/content/session_tab_helper.h",
    "extensions/browser/extension_action.h",
    "extensions/browser/extension_action_icon_factory.h",
    "extensions/browser/extension_action_manager.h",
    "extensions/browser/extension_registry.h",
    "extensions/browser/permissions/site_permissions_helper.h",
    "extensions/buildflags/buildflags.h",
    "extensions/common/extension.h",
    "third_party/skia/include/core/SkBitmap.h",
    "ui/gfx/geometry/insets.h",
    "ui/gfx/geometry/rounded_corners_f.h",
    "ui/gfx/image/image.h",
    "ui/views/border.h",
    "ui/views/bubble/bubble_border.h",
    "ui/views/bubble/bubble_dialog_delegate_view.h",
    "ui/views/bubble/bubble_frame_view.h",
    "ui/views/controls/native/native_view_host.h",
    "ui/views/controls/webview/webview.h",
    "ui/views/view.h",
    "ui/views/view_utils.h",
    "ui/views/widget/widget.h",
    "url/gurl.h",
)

STUBS = {"zan_stub_world.h": WORLD}
STUBS.update({path: '#pragma once\n#include "zan_stub_world.h"\n' for path in STUB_PATHS})

HARNESS = stubs.STD_INCLUDES + r"""
#include "chrome/browser/ui/zan/zan_extension_actions.h"
#include "chrome/browser/ui/zan/zan_extensions_policy.h"
#include "zan_stub_world.h"

namespace {
""" + stubs.checker("EXTENSION_POPUP_HOST_FAIL") + r"""

// What the next ExtensionPopup::ShowPopup builds (each piece can be missing).
struct Scenario {
  bool close_synchronously = false;
  bool has_frame = true;
  bool has_border = true;
  enum class Focus { kWebView, kWebViewNoHolder, kPlainView, kNone } focus = Focus::kWebView;
  bool supports_clip = true;
};

struct FakePopup {
  views::BubbleDialogDelegateView bubble;
  views::BubbleFrameView frame;
  views::BubbleBorder border;
  views::WebView web_view;
  views::NativeViewHost holder;
  views::View plain;
  ShowPopupCallback callback;
  bool closed = false;
};

Scenario g_scenario;
int g_show_calls = 0;
std::map<views::View*, FakePopup*> g_anchored;
std::vector<std::unique_ptr<FakePopup>> g_popups;
Profile g_profile;
ToolbarActionsModel g_model;
extensions::ExtensionRegistry g_registry;
extensions::ExtensionActionManager g_action_manager;
extensions::ExtensionActionRunner g_runner;

void ClosePopup(views::View* anchor, FakePopup* popup) {
  popup->closed = true;
  g_anchored.erase(anchor);
  if (popup->callback) {
    std::move(popup->callback).Run(nullptr);
  }
}

}  // namespace

ToolbarActionsModel* ToolbarActionsModel::Get(Profile*) { return &g_model; }
extensions::ExtensionRegistry* extensions::ExtensionRegistry::Get(Profile*) { return &g_registry; }
extensions::ExtensionActionManager* extensions::ExtensionActionManager::Get(Profile*) {
  return &g_action_manager;
}
extensions::ExtensionActionRunner* extensions::ExtensionActionRunner::GetForWebContents(
    content::WebContents*) {
  return &g_runner;
}

views::BubbleDialogDelegate* views::BubbleDialogDelegate::GetAnchoredDialog(BubbleAnchor anchor) {
  auto it = g_anchored.find(anchor.view());
  return it == g_anchored.end() ? nullptr : &it->second->bubble;
}

void ExtensionPopup::ShowPopup(BrowserWindowInterface*,
                               std::unique_ptr<extensions::ExtensionViewHost> host,
                               views::BubbleAnchor anchor,
                               views::BubbleBorder::Arrow arrow,
                               PopupShowAction,
                               ShowPopupCallback callback) {
  ++g_show_calls;
  Check(host != nullptr, "ShowPopup receives the popup host");
  Check(arrow == views::BubbleBorder::TOP_LEFT, "ShowPopup keeps the TOP_LEFT kMirror arrow");
  auto owned = std::make_unique<FakePopup>();
  FakePopup* p = owned.get();
  g_popups.push_back(std::move(owned));
  p->callback = std::move(callback);
  // ExtensionPopup's constructor turns rounded corners off.
  p->bubble.set_use_round_corners(false);
  p->bubble.contents = &p->bubble;
  p->frame.log_name = "frame";
  p->frame.bubble_border_ = g_scenario.has_border ? &p->border : nullptr;
  p->bubble.frame = g_scenario.has_frame ? &p->frame : nullptr;
  p->holder.supports_clip = g_scenario.supports_clip;
  p->web_view.holder_ = &p->holder;
  switch (g_scenario.focus) {
    case Scenario::Focus::kWebView: p->bubble.focused = &p->web_view; break;
    case Scenario::Focus::kWebViewNoHolder:
      p->web_view.holder_ = nullptr;
      p->bubble.focused = &p->web_view;
      break;
    case Scenario::Focus::kPlainView: p->bubble.focused = &p->plain; break;
    case Scenario::Focus::kNone: p->bubble.focused = nullptr; break;
  }
  views::View* anchor_view = anchor.view();
  p->bubble.widget = std::make_unique<views::Widget>([anchor_view, p]() { ClosePopup(anchor_view, p); });
  g_anchored[anchor_view] = p;
  if (g_scenario.close_synchronously) {
    p->bubble.GetWidget()->Close();
  }
}

namespace {

bool HasLog(const std::string& entry) {
  for (const auto& e : Log()) {
    if (e == entry) return true;
  }
  return false;
}

size_t LogIndex(const std::string& entry) {
  for (size_t i = 0; i < Log().size(); ++i) {
    if (Log()[i] == entry) return i;
  }
  return Log().size();
}

bool AllRadii(const gfx::RoundedCornersF& r, float v) {
  return r.upper_left() == v && r.upper_right() == v && r.lower_right() == v && r.lower_left() == v;
}

FakePopup* Trigger(zan::ZanExtensionsBridge& bridge, BrowserWindowInterface& browser,
                   views::View& anchor, const std::string& id, const Scenario& scenario) {
  g_scenario = scenario;
  Log().clear();
  const int before = g_show_calls;
  Check(bridge.TriggerAction(&browser, id, &anchor), "TriggerAction accepts an enabled popup action");
  Check(g_show_calls == before + 1, "TriggerAction shows exactly one popup");
  return g_popups.back().get();
}

}  // namespace

int main() {
  constexpr zan::ExtensionPopupStyle kStyle = zan::GetExtensionPopupStyle();
  static_assert(kStyle.corner_radius_dip == 12 && kStyle.shadow_elevation == 16 && kStyle.draw_border_stroke);

  extensions::Extension ext_a("ext-a");
  extensions::Extension ext_b("ext-b");
  extensions::ExtensionAction action_a;
  extensions::ExtensionAction action_b;
  g_model.ids = {"ext-a", "ext-b"};
  g_registry.enabled.by_id = {{"ext-a", &ext_a}, {"ext-b", &ext_b}};
  g_action_manager.actions = {{"ext-a", &action_a}, {"ext-b", &action_b}};
  content::WebContents tab;
  BrowserWindowInterface browser;
  browser.profile = &g_profile;
  browser.tabs.active = &tab;
  views::View anchor;
  int changed = 0;
  zan::ZanExtensionsBridge bridge([&changed]() { ++changed; });
  bridge.SetProfile(&g_profile, "scope", "win-1");

  // a. Normal open: rounded frame, shadow, stroke, clipped web contents.
  {
    FakePopup* p = Trigger(bridge, browser, anchor, "ext-a", Scenario{});
    Check(!p->closed, "a: popup stays open");
    Check(p->bubble.round_corners, "a: use_round_corners restored to true");
    Check(p->bubble.corner_radius == 12, "a: corner_radius == 12");
    Check(AllRadii(p->border.rounded_corners, 12.0f), "a: frame SetRoundedCorners({12,12,12,12})");
    Check(p->border.md_shadow_elevation == 16, "a: md_shadow_elevation == 16");
    Check(p->border.draw_stroke == std::optional<bool>(true), "a: draw_border_stroke == true");
    Check(AllRadii(p->holder.radii, 12.0f), "a: SetNativeViewCornerRadii({12,12,12,12})");
    Check(p->bubble.GetBorder() == nullptr && !HasLog("contents.SetBorder"),
          "a: no contents inset border when the native view clips");
    Check(HasLog("frame.InvalidateLayout"), "a: frame InvalidateLayout()");
    Check(HasLog("bubble.SizeToContents"), "a: SizeToContents()");
    Check(LogIndex("border.set_md_shadow_elevation") < LogIndex("frame.SetRoundedCorners") &&
              LogIndex("border.set_draw_border_stroke") < LogIndex("frame.SetRoundedCorners"),
          "a: SetRoundedCorners runs after the border is configured");
    Check(LogIndex("frame.SetRoundedCorners") < LogIndex("holder.SetNativeViewCornerRadii") &&
              LogIndex("holder.SetNativeViewCornerRadii") < LogIndex("bubble.SizeToContents"),
          "a: frame, then web contents clip, then SizeToContents");

    // e. Clicking the same action again toggles it closed without reopening.
    Log().clear();
    const int shows = g_show_calls;
    Check(bridge.TriggerAction(&browser, "ext-a", &anchor), "e: second click on same action handled");
    Check(p->closed && g_show_calls == shows, "e: same action toggles the popup closed");
    Check(views::BubbleDialogDelegate::GetAnchoredDialog(views::BubbleAnchor(&anchor)) == nullptr,
          "e: nothing left anchored after toggle-close");
    Check(Log().empty(), "e: toggle-close does not restyle anything");
  }

  // e. A different action replaces the open popup and is styled too.
  {
    FakePopup* first = Trigger(bridge, browser, anchor, "ext-a", Scenario{});
    FakePopup* second = Trigger(bridge, browser, anchor, "ext-b", Scenario{});
    Check(first->closed && !second->closed, "e: switching actions closes the first popup");
    Check(second->border.md_shadow_elevation == 16 && AllRadii(second->holder.radii, 12.0f),
          "e: replacement popup gets the Zan frame");
    bridge.CloseActivePopup(&anchor);
    Check(second->closed, "e: CloseActivePopup closes it");
  }

  // b. Platform cannot clip the native view: vertical 12pt inset fallback.
  {
    Scenario s;
    s.supports_clip = false;
    FakePopup* p = Trigger(bridge, browser, anchor, "ext-a", s);
    const views::Border* b = p->bubble.GetBorder();
    Check(b && b->GetInsets().top() == 12 && b->GetInsets().bottom() == 12 &&
              b->GetInsets().left() == 0 && b->GetInsets().right() == 0,
          "b: contents gets TLBR(12, 0, 12, 0) fallback border");
    Check(p->border.md_shadow_elevation == 16 && AllRadii(p->border.rounded_corners, 12.0f),
          "b: frame still rounded with shadow");
    bridge.CloseActivePopup(&anchor);
  }

  // c. ShowPopup closed the popup synchronously: nothing anchored, no crash.
  {
    Scenario s;
    s.close_synchronously = true;
    FakePopup* p = Trigger(bridge, browser, anchor, "ext-a", s);
    Check(p->closed, "c: popup closed during ShowPopup");
    Check(Log().empty(), "c: closed popup is not styled");
  }

  // d. Missing pieces: each absent part is skipped, the rest still applies.
  {
    Scenario s;
    s.has_frame = false;
    FakePopup* p = Trigger(bridge, browser, anchor, "ext-a", s);
    Check(!HasLog("frame.SetRoundedCorners") && !HasLog("frame.InvalidateLayout"),
          "d: no frame view -> frame untouched");
    Check(p->bubble.round_corners && p->bubble.corner_radius == 12 &&
              AllRadii(p->holder.radii, 12.0f) && HasLog("bubble.SizeToContents"),
          "d: no frame view -> delegate radius, clip and size still applied");
    bridge.CloseActivePopup(&anchor);
  }
  {
    Scenario s;
    s.has_border = false;
    FakePopup* p = Trigger(bridge, browser, anchor, "ext-a", s);
    Check(!HasLog("frame.SetRoundedCorners") && !HasLog("border.set_md_shadow_elevation"),
          "d: null bubble_border -> SetRoundedCorners never dereferences it");
    Check(AllRadii(p->holder.radii, 12.0f) && HasLog("bubble.SizeToContents"),
          "d: null bubble_border -> clip and size still applied");
    bridge.CloseActivePopup(&anchor);
  }
  for (auto focus : {Scenario::Focus::kNone, Scenario::Focus::kPlainView,
                     Scenario::Focus::kWebViewNoHolder}) {
    Scenario s;
    s.focus = focus;
    FakePopup* p = Trigger(bridge, browser, anchor, "ext-a", s);
    Check(!HasLog("holder.SetNativeViewCornerRadii") && !HasLog("contents.SetBorder"),
          "d: no WebView holder -> no clip and no fallback border");
    Check(p->border.md_shadow_elevation == 16 && AllRadii(p->border.rounded_corners, 12.0f) &&
              HasLog("bubble.SizeToContents"),
          "d: no WebView holder -> frame still styled and sized");
    bridge.CloseActivePopup(&anchor);
  }

  bridge.Reset();
  Check(g_model.observers.empty() && g_profile.observers.empty(), "Reset drops every observation");
  std::printf("EXTENSION_POPUP_HOST_PASS checks=%d\n", g_checks);
  return 0;
}
"""


def main() -> int:
    compile_and_run(
        HARNESS,
        "extension_popup_host",
        extra_sources=[ZAN_DIR / "zan_extension_actions.cc"],
        mock_headers=STUBS,
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
