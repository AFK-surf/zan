#!/usr/bin/env python3
"""Offline C++20 sanitizer & Python tests for ADR-012 Windows remote UIA accessibility."""

from __future__ import annotations

import contextlib
import ctypes
import hashlib
import importlib.util
import io
import pathlib
import re
import sys
import tempfile
import types
import unittest

from cpp_host_harness import compile_and_run

ROOT = pathlib.Path(__file__).resolve().parents[2]
ZAN = ROOT / "engine/overlay/chrome/browser/ui/zan"
INPUT_VIEW_CC = (ZAN / "zan_remote_input_view_win.cc").read_text(encoding="utf-8")
INPUT_VIEW_H = (ZAN / "zan_remote_input_view_win.h").read_text(encoding="utf-8")
AX_TREE_H = (ZAN / "zan_remote_ax_tree.h").read_text(encoding="utf-8")
GPU_WIN_CC = (ZAN / "zan_remote_gpu_win.cc").read_text(encoding="utf-8")
BUILD_GN = (ZAN / "BUILD.gn").read_text(encoding="utf-8")
REMOTE_WIN_CPP = (ROOT / "ui/native/zan_remote_win.cpp").read_text(encoding="utf-8")
WINDOWS_PY = ROOT / "ui/scripts/real_browser/windows.py"
PROFILES_PY_PATH = ROOT / "ui/scripts/real_browser/profiles.py"
PROFILES_PY = PROFILES_PY_PATH.read_text(encoding="utf-8")
BROWSER_DESKTOPS_YML = (ROOT / ".github/workflows/browser-desktops.yml").read_text(encoding="utf-8")
RELEASE_YML = (ROOT / ".github/workflows/release.yml").read_text(encoding="utf-8")

CPP_AX_TREE_TEST = r"""
#include <cassert>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "chrome/browser/ui/zan/zan_remote_ax_tree.h"

int main() {
  using zan::MapRemoteAxRole;
  using zan::RemoteAxRole;
  using zan::RemoteAxTree;

  assert(MapRemoteAxRole("Group") == RemoteAxRole::kGroup);
  assert(MapRemoteAxRole("Dialog") == RemoteAxRole::kDialog);
  assert(MapRemoteAxRole("AlertDialog") == RemoteAxRole::kAlertDialog);
  assert(MapRemoteAxRole("TextField") == RemoteAxRole::kTextField);
  assert(MapRemoteAxRole("Toolbar") == RemoteAxRole::kToolbar);
  assert(MapRemoteAxRole("Button") == RemoteAxRole::kButton);
  assert(MapRemoteAxRole("MenuItem") == RemoteAxRole::kMenuItem);
  assert(MapRemoteAxRole("ScrollArea") == RemoteAxRole::kScrollView);
  assert(MapRemoteAxRole("UnknownRole") == RemoteAxRole::kGeneric);

  RemoteAxTree tree;
  assert(!tree.ApplyWireUpdate(""));
  assert(!tree.ApplyWireUpdate("X\x1f" "1\x1f" "0\n"));
  assert(tree.empty());

  const std::string sep(1, '\x1f');
  auto row = [&](std::initializer_list<std::string> cols) {
    std::string out;
    bool first = true;
    for (const auto& c : cols) {
      if (!first) out += sep;
      out += c;
      first = false;
    }
    out += '\n';
    return out;
  };

  std::string wire;
  wire += row({"T", "1", "4"});
  wire += row({"N", "0", "Group", "", "0", "0", "300", "600", "", "", "", "", "", "", "", "0", "1,5"});
  wire += row({"N", "1", "Group", "", "0", "0", "240", "600", "Sidebar", "", "", "", "", "", "", "0", "2"});
  wire += row({"N", "2", "Group", "v", "10", "20", "220", "500", "", "", "", "", "", "", "", "0", "3,4,6"});
  wire += row({"N", "3", "Button", "f", "4", "8", "180", "32", std::string("Create\\nNew") + '\\' + "u001f\\\\Btn", "", "desc", "", "", "", "af", "101", ""});
  wire += row({"N", "4", "TextField", "f", "4", "48", "180", "28", "Address Bar", "https://zan.bz", "", "", "", "", "ft", "102", ""});
  wire += row({"N", "5", "ScrollArea", "", "0", "100", "200", "80", "Tabs", "", "", "", "", "", "", "0", "7,8"});
  wire += row({"N", "6", "Button", "d", "4", "84", "180", "28", "Disabled", "", "", "", "", "", "a", "103", ""});
  wire += row({"N", "7", "Button", "", "10", "10", "100", "24", "Visible Tab", "", "", "", "", "", "a", "104", ""});
  wire += row({"N", "8", "Button", "", "10", "90", "100", "24", "Scrolled Off", "", "", "", "", "", "a", "105", ""});

  assert(tree.ApplyWireUpdate(wire));
  assert(tree.size() == 9);
  assert(tree.EffectiveFocusId() == 4);

  auto top_kids = tree.ShownChildren(0);
  assert((top_kids == std::vector<int32_t>{1, 5}));
  auto sidebar_kids = tree.ShownChildren(1);
  assert((sidebar_kids == std::vector<int32_t>{3, 4, 6}));

  const auto* btn = tree.Find(3);
  assert(btn != nullptr);
  assert(btn->label == std::string("Create\nNew\x1f\\Btn"));
  assert(btn->widget == 101 && btn->HasAction('a') && btn->HasFlag('f'));

  auto b3 = tree.ResolveBounds(3);
  assert(std::fabs(b3.x - 14.0) < 1e-6 && std::fabs(b3.y - 28.0) < 1e-6);
  assert(std::fabs(b3.w - 180.0) < 1e-6 && std::fabs(b3.h - 32.0) < 1e-6);
  assert(!b3.offscreen);

  auto b7 = tree.ResolveBounds(7);
  assert(std::fabs(b7.x - 10.0) < 1e-6 && std::fabs(b7.y - 110.0) < 1e-6);
  assert(!b7.offscreen);

  auto b8 = tree.ResolveBounds(8);
  assert(std::fabs(b8.x - 10.0) < 1e-6 && std::fabs(b8.y - 190.0) < 1e-6);
  assert(b8.offscreen);

  // Incremental update: drop node 6, update node 4 value, add active_descendant on node 1.
  std::string inc;
  inc += row({"T", "0", "1"});
  inc += row({"N", "1", "Group", "", "0", "0", "240", "600", "Sidebar", "", "", "", "", "", "", "0", "2", "", "4"});
  inc += row({"N", "2", "Group", "v", "10", "20", "220", "500", "", "", "", "", "", "", "", "0", "3,4"});
  inc += row({"N", "4", "TextField", "f", "4", "48", "180", "28", "Address Bar", "https://example.com", "", "", "", "", "ft", "102", ""});
  assert(tree.ApplyWireUpdate(inc));
  assert(tree.Find(6) == nullptr);
  assert(tree.Find(4)->value == "https://example.com");
  assert(tree.EffectiveFocusId() == 4);

  // Malformed update leaves existing tree intact.
  assert(!tree.ApplyWireUpdate("BAD\n"));
  assert(tree.Find(4)->value == "https://example.com");

  // Explicit clip rect marks child offscreen.
  std::string clipped;
  clipped += row({"T", "1", "0"});
  clipped += row({"N", "0", "Group", "", "0", "0", "300", "300", "", "", "", "", "", "", "", "0", "1"});
  clipped += row({"N", "1", "Group", "", "0", "0", "300", "300", "Clipped", "", "", "", "", "", "", "0", "2", "", "", "0,0,50,50"});
  clipped += row({"N", "2", "Button", "", "60", "10", "40", "20", "Outside", "", "", "", "", "", "a", "201", ""});
  assert(tree.ApplyWireUpdate(clipped));
  assert(tree.ResolveBounds(2).offscreen);

  // Transparent-node recursion stops at depth 64 while shallower chains still flatten.
  std::string deep;
  deep += row({"T", "1", "0"});
  deep += row({"N", "0", "Group", "", "0", "0", "300", "300", "", "", "", "", "", "", "", "0", "1"});
  for (int i = 1; i <= 70; ++i) {
    deep += row({"N", std::to_string(i), "Group", "v", "0", "0", "300", "300", "", "", "", "", "", "", "", "0",
                 std::to_string(i + 1)});
  }
  deep += row({"N", "71", "Button", "", "0", "0", "80", "24", "TooDeep", "", "", "", "", "", "a", "701", ""});
  assert(tree.ApplyWireUpdate(deep));
  assert(tree.ShownChildren(0).empty());

  std::string shallow;
  shallow += row({"T", "1", "0"});
  shallow += row({"N", "0", "Group", "", "0", "0", "300", "300", "", "", "", "", "", "", "", "0", "1"});
  for (int i = 1; i <= 10; ++i) {
    shallow += row({"N", std::to_string(i), "Group", "v", "0", "0", "300", "300", "", "", "", "", "", "", "", "0",
                    std::to_string(i + 1)});
  }
  shallow += row({"N", "11", "Button", "", "0", "0", "80", "24", "Reachable", "", "", "", "", "", "a", "702", ""});
  assert(tree.ApplyWireUpdate(shallow));
  assert((tree.ShownChildren(0) == std::vector<int32_t>{11}));

  // Action JSON formatting and escaping (including negative tree widget IDs).
  assert(RemoteAxTree::FormatActionJson(2, 0, "activate").empty());
  assert(RemoteAxTree::FormatActionJson(2, 101, "activate") ==
         R"({"id":101,"action":"activate","wid":2})");
  assert(RemoteAxTree::FormatActionJson(1, -1999999992, "activate") ==
         R"({"id":-1999999992,"action":"activate","wid":1})");
  const std::string set_text =
      RemoteAxTree::FormatActionJson(3, 102, "set_text", std::string("a\"b\\c\n\x01"));
  assert(set_text ==
         std::string("{\"id\":102,\"action\":\"set_text\",\"wid\":3,\"text\":\"a\\\"b\\\\c\\n") +
             '\\' + "u0001\"}");
  return 0;
}
"""


def build_mock_view_cpp() -> str:
    start_map = INPUT_VIEW_CC.index("ax::mojom::Role MapChromiumAxRole(")
    end_ns = INPUT_VIEW_CC.index("\n}  // namespace\n", start_map)
    ax_helpers = INPUT_VIEW_CC[start_map:end_ns]
    start_sync = INPUT_VIEW_CC.index("void ZanRemoteInputViewWin::SyncAxTree(")
    end_dispatch = INPUT_VIEW_CC.index("void ZanRemoteInputViewWin::SetImeState(", start_sync)
    sync_methods = INPUT_VIEW_CC[start_sync:end_dispatch]
    start_handle = INPUT_VIEW_CC.index("bool ZanRemoteInputViewWin::HandleAccessibleAction(")
    end_handle = INPUT_VIEW_CC.index("bool ZanRemoteInputViewWin::SkipDefaultKeyEventProcessing(", start_handle)
    handle_action_method = INPUT_VIEW_CC[start_handle:end_handle]
    return (
        r"""
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_remote_ax_tree.h"
#include "chrome/browser/ui/zan/zan_remote_win_api.h"

template <typename T>
class raw_ptr {
 public:
  raw_ptr() = default;
  raw_ptr(T* p) : ptr_(p) {}
  T* get() const { return ptr_; }
  T* operator->() const { return ptr_; }
  T& operator*() const { return *ptr_; }
  explicit operator bool() const { return ptr_ != nullptr; }
  bool operator==(const raw_ptr& o) const { return ptr_ == o.ptr_; }
 private:
  T* ptr_ = nullptr;
};

namespace gfx {
struct RectF {
  float x = 0, y = 0, w = 0, h = 0;
  RectF() = default;
  RectF(float x_, float y_, float w_, float h_) : x(x_), y(y_), w(w_), h(h_) {}
};
using NativeViewAccessible = void*;
}  // namespace gfx

namespace ax::mojom {
enum class Role {
  kGenericContainer, kStaticText, kGroup, kButton, kLink, kCheckBox, kSwitch,
  kRadioButton, kRadioGroup, kSlider, kProgressIndicator, kMeter, kTab, kTabList,
  kTabPanel, kDialog, kAlertDialog, kTooltip, kMenu, kMenuBar, kMenuItem,
  kMenuItemCheckBox, kMenuItemRadio, kListBox, kListBoxOption, kComboBoxSelect,
  kToolbar, kSplitter, kImage, kTextField, kStatus, kRegion, kNavigation,
  kForm, kHeading, kScrollView, kTable, kRow, kColumnHeader, kCell, kList,
  kListItem, kAlert, kTimer, kTree, kTreeItem, kGrid, kRowHeader,
};
enum class Action { kDoDefault, kFocus, kSetValue, kExpand, kCollapse, kIncrement, kDecrement };
enum class CheckedState { kNone, kFalse, kTrue, kMixed };
enum class DefaultActionVerb { kNone, kPress };
enum class Restriction { kNone, kReadOnly, kDisabled };
enum class State { kNone, kEditable, kRichlyEditable };
}  // namespace ax::mojom

namespace ui {
struct AXActionData {
  ax::mojom::Action action = ax::mojom::Action::kDoDefault;
  std::string value;
};
struct AXNodeData {
  ax::mojom::Role role = ax::mojom::Role::kGenericContainer;
  ax::mojom::Restriction restriction = ax::mojom::Restriction::kNone;
  ax::mojom::Restriction GetRestriction() const { return restriction; }
};
inline bool IsReadOnlySupported(ax::mojom::Role role) {
  return role == ax::mojom::Role::kTextField || role == ax::mojom::Role::kComboBoxSelect ||
         role == ax::mojom::Role::kSlider || role == ax::mojom::Role::kCheckBox ||
         role == ax::mojom::Role::kSwitch || role == ax::mojom::Role::kRadioButton;
}
inline bool ShouldHaveReadonlyStateByDefault(ax::mojom::Role role) {
  return role == ax::mojom::Role::kProgressIndicator || role == ax::mojom::Role::kMeter;
}
}  // namespace ui

namespace views {
class AXVirtualView;

class ViewAccessibility {
 public:
  using AXVirtualViews = std::vector<std::unique_ptr<AXVirtualView>>;
  virtual ~ViewAccessibility() = default;
  void SetRole(ax::mojom::Role r) { role_ = r; }
  void SetClassName(const std::string& c) { class_name_ = c; }
  void SetName(std::string_view n) { name_ = std::string(n); }
  void RemoveName() { name_.clear(); }
  void SetDescription(const std::string& d) { desc_ = d; }
  void RemoveDescription() { desc_.clear(); }
  void SetRoleDescription(const std::string& d) { role_desc_ = d; }
  void RemoveRoleDescription() { role_desc_.clear(); }
  void SetIsEditable(bool e) { editable_ = e; }
  void SetValue(const std::string& v) { value_ = v; has_value_ = true; }
  void RemoveValue() { value_.clear(); has_value_ = false; }
  void SetBounds(const gfx::RectF& b) { bounds_ = b; }
  void SetIsEnabled(bool e) { enabled_ = e; }
  bool GetIsEnabled() const { return enabled_; }
  void SetIsSelected(bool s) { selected_ = s; selected_set_ = true; }
  void SetCheckedState(ax::mojom::CheckedState c) { checked_ = c; }
  void RemoveCheckedState() { checked_ = ax::mojom::CheckedState::kNone; }
  void SetIsExpanded() { expanded_ = 1; }
  void SetIsCollapsed() { expanded_ = 0; }
  void RemoveExpandCollapseState() { expanded_ = -1; }
  void SetMinValueForRange(float v) { min_v_ = v; }
  void SetValueForRange(float v) { val_v_ = v; }
  void SetMaxValueForRange(float v) { max_v_ = v; }
  void AddAction(ax::mojom::Action a) { actions_.push_back(a); }
  void SetDefaultActionVerb(ax::mojom::DefaultActionVerb v) { verb_ = v; }
  void RemoveDefaultActionVerb() { verb_ = ax::mojom::DefaultActionVerb::kNone; }
  void SetActiveDescendant(ViewAccessibility& v) {
    active_descendant_ = &v;
    ++set_active_calls_;
  }
  void ClearActiveDescendant() {
    active_descendant_ = nullptr;
    ++clear_active_calls_;
  }
  ViewAccessibility* GetActiveDescendantView() const {
    return active_descendant_;
  }
  virtual ViewAccessibility* GetOwnerAx() { return this; }
  void AddVirtualChildView(std::unique_ptr<AXVirtualView> v) {
    AddVirtualChildViewAt(std::move(v), virtual_children_.size());
  }
  void AddVirtualChildViewAt(std::unique_ptr<AXVirtualView> v, size_t index);
  std::unique_ptr<AXVirtualView> RemoveVirtualChildView(AXVirtualView* v) {
    for (auto it = virtual_children_.begin(); it != virtual_children_.end(); ++it) {
      if (it->get() == v) {
        auto owned = std::move(*it);
        virtual_children_.erase(it);
        return owned;
      }
    }
    return nullptr;
  }
  void RemoveAllVirtualChildViews() {
    ++remove_all_calls_;
    virtual_children_.clear();
  }
  const AXVirtualViews& virtual_children() const { return virtual_children_; }

  ax::mojom::Role role_ = ax::mojom::Role::kGenericContainer;
  std::string class_name_, name_, desc_, role_desc_, value_;
  bool editable_ = false, has_value_ = false, enabled_ = true, selected_ = false;
  bool selected_set_ = false;
  ax::mojom::CheckedState checked_ = ax::mojom::CheckedState::kNone;
  ax::mojom::DefaultActionVerb verb_ = ax::mojom::DefaultActionVerb::kNone;
  int expanded_ = -1;
  float min_v_ = 0, val_v_ = 0, max_v_ = 0;
  gfx::RectF bounds_;
  std::vector<ax::mojom::Action> actions_;
  ViewAccessibility* active_descendant_ = nullptr;
  int set_active_calls_ = 0, clear_active_calls_ = 0;
  int add_child_calls_ = 0, remove_all_calls_ = 0;
  AXVirtualViews virtual_children_;
};

class AXVirtualView : public ViewAccessibility {
 public:
  ViewAccessibility* GetOwnerAx() override { return owner_ax_; }
  void SetOwnerAx(ViewAccessibility* owner) {
    owner_ax_ = owner;
    for (const auto& child : virtual_children_) {
      child->SetOwnerAx(owner);
    }
  }
  bool Contains(const ViewAccessibility* view) const {
    if (!view) return false;
    if (view == this) return true;
    for (const auto& child : virtual_children_) {
      if (child->Contains(view)) return true;
    }
    return false;
  }
  const AXVirtualViews& children() const { return virtual_children_; }
  void AddChildView(std::unique_ptr<AXVirtualView> v) { AddVirtualChildView(std::move(v)); }
  void AddChildViewAt(std::unique_ptr<AXVirtualView> v, size_t index) {
    AddVirtualChildViewAt(std::move(v), index);
  }
  std::unique_ptr<AXVirtualView> RemoveChildView(AXVirtualView* v) {
    bool found = false;
    for (const auto& child : virtual_children_) {
      if (child.get() == v) {
        found = true;
        break;
      }
    }
    if (!found) return nullptr;
    // Mirror Chromium M159 ui/views/accessibility/ax_virtual_view.cc:175:
    // RemoveChildView checks `this->Contains(active_view)` rather than
    // `view->Contains(active_view)`, so removing any sibling under an ancestor
    // container clears owner_view's active descendant.
    if (owner_ax_ && Contains(owner_ax_->GetActiveDescendantView())) {
      owner_ax_->ClearActiveDescendant();
    }
    auto owned = RemoveVirtualChildView(v);
    if (owned) owned->SetOwnerAx(nullptr);
    return owned;
  }
  void ReorderChildView(AXVirtualView* v, size_t index) {
    for (size_t cur = 0; cur < virtual_children_.size(); ++cur) {
      if (virtual_children_[cur].get() == v) {
        if (cur == index) return;
        auto owned = std::move(virtual_children_[cur]);
        virtual_children_.erase(virtual_children_.begin() + static_cast<std::ptrdiff_t>(cur));
        virtual_children_.insert(virtual_children_.begin() + static_cast<std::ptrdiff_t>(index), std::move(owned));
        return;
      }
    }
  }
  void RemoveAllChildViews() { RemoveAllVirtualChildViews(); }
  void ForceSetIsFocusable(bool f) {
    if (!f) forced_unfocusable_ = true;
    focusable_ = f;
  }
  void ResetIsFocusable() { focusable_.reset(); }
  bool parent_view_is_drawn() const { return parent_drawn_; }
  virtual bool IsOffscreen() const { return false; }
  virtual bool IsReadOnlySupported() const { return false; }
  virtual bool IsReadOnlyOrDisabled() const { return false; }
  const ui::AXNodeData& GetData() const {
    cached_data_.role = role_;
    cached_data_.restriction =
        enabled_ ? ax::mojom::Restriction::kNone : ax::mojom::Restriction::kDisabled;
    return cached_data_;
  }
  bool HasState(ax::mojom::State s) const {
    return s == ax::mojom::State::kEditable && editable_;
  }
  virtual gfx::NativeViewAccessible HitTestSync(int, int) const {
    return reinterpret_cast<void*>(0x1234);
  }
  virtual bool HandleAccessibleAction(const ui::AXActionData&) { return false; }

  mutable ui::AXNodeData cached_data_;
  std::optional<bool> focusable_;
  bool forced_unfocusable_ = false;
  bool parent_drawn_ = true;
  ViewAccessibility* owner_ax_ = nullptr;
};

inline void ViewAccessibility::AddVirtualChildViewAt(
    std::unique_ptr<AXVirtualView> v, size_t index) {
  ++add_child_calls_;
  v->SetOwnerAx(GetOwnerAx());
  virtual_children_.insert(
      virtual_children_.begin() + static_cast<std::ptrdiff_t>(index),
      std::move(v));
}
}  // namespace views

namespace base {
struct RepeatingClosure {
  int* calls = nullptr;
  void Run() { if (calls) ++(*calls); }
};
}  // namespace base

namespace zan {
class ZanRemoteInputViewWin {
 public:
  ZanRemoteInputViewWin(int32_t sid, const ZanRemoteWinApi* api, base::RepeatingClosure wake)
      : sid_(sid), api_(api), wake_(wake) {}
  ~ZanRemoteInputViewWin() { ClearAxTree(); }
  views::ViewAccessibility& GetViewAccessibility() { return ax_; }
  bool IsFocusable() const { return focusable_; }
  void RequestFocus() { ++focus_requests_; }
  bool HandleAccessibleAction(const ui::AXActionData& action_data);
  void SyncAxTree(const RemoteAxTree& tree);
  void ClearAxTree();
  bool DispatchAxAction(int32_t widget,
                        std::string_view verb,
                        std::optional<std::string_view> text = std::nullopt);

  bool forward_shortcuts() const { return forward_shortcuts_; }
  int32_t sid_;
  const ZanRemoteWinApi* api_;
  base::RepeatingClosure wake_;
  views::ViewAccessibility ax_;
  std::unordered_map<int32_t, raw_ptr<views::AXVirtualView>> ax_nodes_;
  int32_t focused_ax_id_ = 0;
  bool focusable_ = true;
  bool forward_shortcuts_ = true;
  int focus_requests_ = 0;
};

namespace {
"""
        + ax_helpers
        + r"""
}  // namespace

"""
        + sync_methods
        + "\n"
        + handle_action_method
        + r"""
}  // namespace zan

static int g_action_sid = 0;
static std::string g_action_json;
static void FakeAxAction(int sid, const char* utf8, size_t len) {
  g_action_sid = sid;
  g_action_json.assign(utf8, len);
}

int main() {
  using zan::RemoteAxTree;
  using zan::ZanRemoteInputViewWin;

  const std::string sep(1, '\x1f');
  auto row = [&](std::initializer_list<std::string> cols) {
    std::string out;
    bool first = true;
    for (const auto& c : cols) {
      if (!first) out += sep;
      out += c;
      first = false;
    }
    out += '\n';
    return out;
  };

  int wakes = 0;
  ZanRemoteWinApi api = {};
  api.struct_size = sizeof(ZanRemoteWinApi);
  api.input_ax_action = FakeAxAction;
  ZanRemoteInputViewWin view(5, &api, {&wakes});

  RemoteAxTree tree;
  std::string w1;
  w1 += row({"T", "1", "3"});
  w1 += row({"N", "0", "Group", "", "0", "0", "260", "500", "", "", "", "", "", "", "", "0", "1,4"});
  w1 += row({"N", "1", "Group", "", "0", "0", "260", "500", "Sidebar", "", "", "", "", "", "", "0", "2,3,5,6"});
  w1 += row({"N", "2", "Button", "", "8", "12", "120", "28", "Site Controls", "", "", "", "", "", "a", "-1999999992", ""});
  w1 += row({"N", "3", "TextField", "f", "8", "48", "200", "28", "Address Bar", "https://zan.bz", "", "", "", "", "ft", "22", ""});
  w1 += row({"N", "4", "Dialog", "", "0", "520", "200", "100", "Settings", "", "", "", "", "", "", "0", ""});
  w1 += row({"N", "5", "ProgressBar", "", "8", "84", "200", "10", "Loading", "", "", "", "", "", "", "0", ""});
  w1 += row({"N", "6", "Tab", "s", "8", "100", "120", "28", "Tab 1", "", "", "", "", "", "a", "23", ""});
  assert(tree.ApplyWireUpdate(w1));
  view.SyncAxTree(tree);

  auto& ax = view.GetViewAccessibility();
  assert(ax.virtual_children().size() == 2);
  auto* sidebar = ax.virtual_children()[0].get();
  auto* dialog = ax.virtual_children()[1].get();
  assert(sidebar->role_ == ax::mojom::Role::kGroup && sidebar->name_ == "Sidebar");
  assert(!sidebar->forced_unfocusable_ && !sidebar->selected_set_);
  assert(dialog->role_ == ax::mojom::Role::kDialog && dialog->IsOffscreen());
  assert(dialog->HitTestSync(10, 10) == nullptr);
  assert(sidebar->children().size() == 4);
  auto* btn = sidebar->children()[0].get();
  auto* edit = sidebar->children()[1].get();
  auto* prog = sidebar->children()[2].get();
  auto* tab = sidebar->children()[3].get();
  assert(btn->role_ == ax::mojom::Role::kButton && btn->verb_ == ax::mojom::DefaultActionVerb::kPress);
  assert(!btn->selected_set_);
  assert(!btn->IsReadOnlySupported() && btn->IsReadOnlyOrDisabled());
  assert(edit->role_ == ax::mojom::Role::kTextField && edit->editable_ && edit->value_ == "https://zan.bz");
  assert(edit->IsReadOnlySupported() && !edit->IsReadOnlyOrDisabled());
  assert(!edit->selected_set_);
  assert(prog->role_ == ax::mojom::Role::kProgressIndicator && !prog->selected_set_);
  assert(!prog->IsReadOnlySupported() && prog->IsReadOnlyOrDisabled());
  assert(tab->role_ == ax::mojom::Role::kTab && tab->selected_set_ && tab->selected_);
  assert(ax.active_descendant_ == edit && ax.set_active_calls_ == 1 && ax.clear_active_calls_ == 0);

  // Incremental value update reuses live virtual views with zero focus churn.
  const int adds_before = ax.add_child_calls_;
  const int removes_before = ax.remove_all_calls_;
  std::string w2;
  w2 += row({"T", "0", "3"});
  w2 += row({"N", "3", "TextField", "f", "8", "48", "200", "28", "Address Bar", "https://example.org", "", "", "", "", "ft", "22", ""});
  assert(tree.ApplyWireUpdate(w2));
  view.SyncAxTree(tree);
  assert(ax.add_child_calls_ == adds_before && ax.remove_all_calls_ == removes_before);
  assert(ax.set_active_calls_ == 1 && ax.clear_active_calls_ == 0);
  assert(edit->value_ == "https://example.org");

  // Hover-style sibling insertion & removal preserves existing sibling AXVirtualView pointers.
  std::string w_hover_add;
  w_hover_add += row({"T", "0", "3"});
  w_hover_add += row({"N", "1", "Group", "", "0", "0", "260", "500", "Sidebar", "", "", "", "", "", "", "0", "2,99,3,5,6"});
  w_hover_add += row({"N", "99", "Button", "", "130", "12", "20", "20", "Close Tab", "", "", "", "", "", "a", "99", ""});
  assert(tree.ApplyWireUpdate(w_hover_add));
  view.SyncAxTree(tree);
  assert(sidebar->children().size() == 5);
  assert(sidebar->children()[0].get() == btn);
  assert(sidebar->children()[2].get() == edit);
  assert(sidebar->children()[3].get() == prog);
  assert(sidebar->children()[4].get() == tab);
  assert(ax.active_descendant_ == edit && ax.set_active_calls_ == 1 && ax.clear_active_calls_ == 0);

  std::string w_hover_rm;
  w_hover_rm += row({"T", "0", "3"});
  w_hover_rm += row({"N", "1", "Group", "", "0", "0", "260", "500", "Sidebar", "", "", "", "", "", "", "0", "2,3,5,6"});
  assert(tree.ApplyWireUpdate(w_hover_rm));
  view.SyncAxTree(tree);
  assert(sidebar->children().size() == 4);
  assert(sidebar->children()[0].get() == btn);
  assert(sidebar->children()[1].get() == edit);
  assert(sidebar->children()[2].get() == prog);
  assert(sidebar->children()[3].get() == tab);
  // Chromium clears active_descendant when removing sibling 99 under sidebar;
  // SyncAxTree must re-establish it on the surviving focused `edit` node.
  assert(ax.active_descendant_ == edit && ax.clear_active_calls_ == 1 && ax.set_active_calls_ == 2);

  // Invoke, Focus (TextField requests host focus; sidebar Button does not), and SetValue actions.
  ui::AXActionData act;
  act.action = ax::mojom::Action::kDoDefault;
  assert(btn->HandleAccessibleAction(act));
  assert(g_action_sid == 5 && g_action_json == R"({"id":-1999999992,"action":"activate","wid":5})" && wakes == 1);

  ui::AXActionData focus_act;
  focus_act.action = ax::mojom::Action::kFocus;
  assert(edit->HandleAccessibleAction(focus_act));
  assert(view.focus_requests_ == 1);
  assert(g_action_sid == 5 && g_action_json == R"({"id":22,"action":"focus","wid":5})" && wakes == 2);

  // Sidebar Button with 'f' action must NOT steal host Views focus on UIA SetFocus,
  // matching legacy invar win_a11y.cpp so Zan Menu Invoke -> Esc restores webpage focus.
  std::string w_menu;
  w_menu += row({"T", "0", "3"});
  w_menu += row({"N", "1", "Group", "", "0", "0", "260", "500", "Sidebar", "", "", "", "", "", "", "0", "2,3,5,6,7"});
  w_menu += row({"N", "7", "Button", "f", "8", "140", "32", "32", "Zan Menu", "", "", "", "", "", "af", "24", ""});
  assert(tree.ApplyWireUpdate(w_menu));
  view.SyncAxTree(tree);
  auto* menu_btn = sidebar->children()[4].get();
  assert(menu_btn->HandleAccessibleAction(focus_act));
  assert(view.focus_requests_ == 1);
  assert(g_action_sid == 5 && g_action_json == R"({"id":24,"action":"focus","wid":5})" && wakes == 3);
  // Overlay (`forward_shortcuts_ == false`) Button still requests host Views focus.
  view.forward_shortcuts_ = false;
  assert(menu_btn->HandleAccessibleAction(focus_act));
  assert(view.focus_requests_ == 2);
  view.forward_shortcuts_ = true;

  // Host view HandleAccessibleAction must never synthesize a center click on kDoDefault.
  assert(!view.HandleAccessibleAction(act));
  assert(wakes == 4);
  assert(view.HandleAccessibleAction(focus_act));
  assert(view.focus_requests_ == 3);

  ui::AXActionData setv;
  setv.action = ax::mojom::Action::kSetValue;
  setv.value = "hello \"world\"";
  assert(edit->HandleAccessibleAction(setv));
  assert(g_action_json == R"({"id":22,"action":"set_text","wid":5,"text":"hello \"world\""})" && wakes == 5);

  // Old DLL without input_ax_action returns false safely.
  ZanRemoteWinApi old_api = {};
  old_api.struct_size = offsetof(ZanRemoteWinApi, input_ax_action);
  view.api_ = &old_api;
  assert(!btn->HandleAccessibleAction(act));
  view.api_ = &api;

  // Duplicate child IDs in a malformed wire tree cannot corrupt ax_nodes_ or dangle.
  std::string dup;
  dup += row({"T", "1", "2"});
  dup += row({"N", "0", "Group", "", "0", "0", "300", "300", "", "", "", "", "", "", "", "0", "2,2"});
  dup += row({"N", "2", "Button", "", "0", "0", "50", "20", "Dup", "", "", "", "", "", "a", "21", ""});
  assert(tree.ApplyWireUpdate(dup));
  view.SyncAxTree(tree);
  assert(ax.virtual_children().size() == 1);
  assert(ax.active_descendant_ == ax.virtual_children()[0].get());

  // Deep visible nesting is capped at depth 64 without stack overflow.
  std::string deep_vis;
  deep_vis += row({"T", "1", "0"});
  deep_vis += row({"N", "0", "Group", "", "0", "0", "300", "300", "", "", "", "", "", "", "", "0", "1"});
  for (int i = 1; i <= 70; ++i) {
    deep_vis += row({"N", std::to_string(i), "Group", "", "0", "0", "300", "300",
                     "L" + std::to_string(i), "", "", "", "", "", "", "0",
                     i < 70 ? std::to_string(i + 1) : ""});
  }
  assert(tree.ApplyWireUpdate(deep_vis));
  view.SyncAxTree(tree);
  int depth_seen = 0;
  views::AXVirtualView* cur = ax.virtual_children().empty() ? nullptr : ax.virtual_children()[0].get();
  while (cur) {
    ++depth_seen;
    cur = cur->children().empty() ? nullptr : cur->children()[0].get();
  }
  assert(depth_seen == 65);

  view.ClearAxTree();
  assert(ax.virtual_children().empty() && ax.active_descendant_ == nullptr);
  return 0;
}
"""
    )


def load_windows_module_with_stubs(top_windows, child_map, class_map, uia_surfaces, pid=4242, owner_map=None):
    import _ctypes

    real_com_error = getattr(_ctypes, "COMError", None)
    if real_com_error is not None:
        def make_com_error(hresult):
            return real_com_error(hresult, "transient", (None, None, None, 0, None))
    else:
        class FakeCOMError(Exception):
            def __init__(self, hresult=0):
                super().__init__(f"COMError {hresult:#x}")
                self.hresult = hresult

        real_com_error = FakeCOMError
        def make_com_error(hresult):
            return FakeCOMError(hresult)

    class FakeElementNotFoundError(Exception):
        pass

    descendants_calls = []

    class FakeWrapper:
        def __init__(self, handle, name="", surfaces=None):
            self.handle = handle
            self.name = name
            self._surfaces = surfaces or []

        def descendants(self, **kwargs):
            descendants_calls.append((self.handle, kwargs))
            if kwargs.get("class_name") == "ZanRemoteInputViewWin":
                if isinstance(self._surfaces, tuple) and self._surfaces[0] == "com_error":
                    raise make_com_error(self._surfaces[1])
                if isinstance(self._surfaces, Exception):
                    raise self._surfaces
                return list(self._surfaces)
            return []

    win32gui = types.ModuleType("win32gui")
    win32gui.IsWindowVisible = lambda h: True
    win32gui.GetClassName = lambda h: class_map[h]
    win32gui.EnumWindows = lambda cb, arg: [cb(h, arg) for h in top_windows]
    win32gui.EnumChildWindows = lambda h, cb, arg: [cb(c, arg) for c in child_map.get(h, [])]
    win32gui.IsChild = lambda parent, child: child in child_map.get(parent, [])
    win32gui.GetWindow = lambda h, cmd: (owner_map or {}).get(h, 0) if cmd == 4 else 0

    win32process = types.ModuleType("win32process")
    win32process.GetWindowThreadProcessId = lambda h: (1, pid)

    pywinauto_uia = types.ModuleType("pywinauto.uia_defines")
    pywinauto_uia.NoPatternInterfaceError = type("NoPatternInterfaceError", (Exception,), {})
    pywinauto_elem = types.ModuleType("pywinauto.uia_element_info")
    pywinauto_elem.UIAElementInfo = lambda h: h
    pywinauto_find = types.ModuleType("pywinauto.findwindows")
    pywinauto_find.ElementNotFoundError = FakeElementNotFoundError
    pywinauto_ctrl = types.ModuleType("pywinauto.controls")
    pywinauto_ctrl_uia = types.ModuleType("pywinauto.controls.uiawrapper")
    pywinauto_ctrl_uia.UIAWrapper = lambda info: FakeWrapper(
        info, name=class_map.get(info, ""), surfaces=uia_surfaces.get(info, [])
    )
    pywinauto_ctrl.uiawrapper = pywinauto_ctrl_uia

    pywinauto_mod = types.ModuleType("pywinauto")
    pywinauto_mod.Desktop = lambda backend="uia": object()
    pywinauto_mod.ElementNotFoundError = FakeElementNotFoundError
    pywinauto_mod.controls = pywinauto_ctrl
    pywinauto_mod.uia_element_info = pywinauto_elem
    pywinauto_mod.keyboard = types.SimpleNamespace()
    pywinauto_mod.mouse = types.SimpleNamespace()

    added_windll = False
    added_com_error = False
    saved = {}
    stubs = {
        "pywinauto": pywinauto_mod,
        "pywinauto.uia_defines": pywinauto_uia,
        "pywinauto.uia_element_info": pywinauto_elem,
        "pywinauto.findwindows": pywinauto_find,
        "pywinauto.controls": pywinauto_ctrl,
        "pywinauto.controls.uiawrapper": pywinauto_ctrl_uia,
        "win32gui": win32gui,
        "win32process": win32process,
    }
    try:
        for k, v in stubs.items():
            saved[k] = sys.modules.get(k)
            sys.modules[k] = v
        if not hasattr(ctypes, "windll"):
            ctypes.windll = types.SimpleNamespace(
                user32=types.SimpleNamespace(SetProcessDpiAwarenessContext=lambda _: 1)
            )
            added_windll = True
        if not hasattr(_ctypes, "COMError"):
            _ctypes.COMError = real_com_error
            added_com_error = True
        spec = importlib.util.spec_from_file_location("zan_windows_under_test", WINDOWS_PY)
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)
        return mod, FakeWrapper, real_com_error, descendants_calls
    finally:
        if added_windll:
            delattr(ctypes, "windll")
        if added_com_error:
            delattr(_ctypes, "COMError")
        for k, old in saved.items():
            if old is None:
                sys.modules.pop(k, None)
            else:
                sys.modules[k] = old


class WinRemoteAxTest(unittest.TestCase):
    def test_cpp20_ax_tree_parser_and_bounds(self):
        compile_and_run(CPP_AX_TREE_TEST, "win_remote_ax_tree_runtime", include_overlay=True)

    def test_cpp20_production_input_view_ax_sync_and_actions(self):
        compile_and_run(build_mock_view_cpp(), "win_remote_ax_view_runtime", include_overlay=True)

    def test_wiring_and_workflow_contracts(self):
        self.assertIn('kWinRemoteAxSurfaceClassName[] = "ZanRemoteInputViewWin"', AX_TREE_H)
        self.assertIn("INFRA-WORKAROUND(invar):", AX_TREE_H)
        self.assertIn("METADATA_HEADER(ZanRemoteInputViewWin, views::View)", INPUT_VIEW_H)
        self.assertIn("HandleAccessibleAction(const ui::AXActionData& action_data) override;", INPUT_VIEW_H)
        self.assertIn("kWinRemoteAxSurfaceClassName", INPUT_VIEW_CC)
        self.assertIn("ax::mojom::Role::kProgressIndicator", INPUT_VIEW_CC)
        self.assertNotIn("ax::mojom::Role::kProgressBar", INPUT_VIEW_CC)
        self.assertIn("SyncAxTree", INPUT_VIEW_H)
        self.assertIn("ClearAxTree", INPUT_VIEW_H)
        self.assertIn("DispatchAxAction", INPUT_VIEW_H)
        self.assertIn("&RemoteHostWin::OnSetAxTree", GPU_WIN_CC)
        self.assertIn("ax_trees_", GPU_WIN_CC)
        self.assertIn("loader->detach_ = &DetachWinRemoteSurfaceThunk;", GPU_WIN_CC)
        attach_view_body = GPU_WIN_CC.split("bool AttachView(", 1)[1].split("void SyncViewBounds(", 1)[0]
        self.assertLess(attach_view_body.index("DetachView(sid);"), attach_view_body.index("ax_trees_.find(sid)"))
        self.assertLess(
            attach_view_body.index("input_views_[sid] = host->AddChildView("),
            attach_view_body.index("input_views_[sid]->SyncAxTree(it->second);"),
        )
        detach_view_body = GPU_WIN_CC.split("void DetachView(int32_t sid)", 1)[1].split("void OnSurfaceDetached(", 1)[0]
        self.assertNotIn("ax_trees_.erase(sid)", detach_view_body)
        on_detached_body = GPU_WIN_CC.split("void OnSurfaceDetached(int32_t sid)", 1)[1].split("void SetTopResizePassthroughDip(", 1)[0]
        self.assertIn("DetachView(sid);", on_detached_body)
        self.assertIn("ax_trees_.erase(sid);", on_detached_body)
        self.assertIn("api_->detach(sid);", on_detached_body)
        finish_trip_body = GPU_WIN_CC.split("void FinishTrip()", 1)[1].split("void Rebind(", 1)[0]
        self.assertIn("ax_trees_.clear();", finish_trip_body)
        self.assertIn("iv_remote_input_ax_action", REMOTE_WIN_CPP)
        self.assertIn('REMOTE_SURFACE_CLASS = "ZanRemoteInputViewWin"', WINDOWS_PY.read_text(encoding="utf-8"))
        self.assertIn("allow_remote=win_expected_remote", PROFILES_PY)
        zan_target = BUILD_GN.split('source_set("zan")', 1)[1]
        zan_common_gn = zan_target.split("if (is_mac)", 1)[0]
        win_gn = zan_target.split("} else if (is_win) {", 1)[1].split("} else {", 1)[0]
        self.assertIn("zan_remote_ax_tree.h", win_gn)
        self.assertIn("//ui/accessibility", zan_common_gn)
        self.assertIn("--win-remote-mode", PROFILES_PY)
        self.assertIn("--disable-zan-win-remote-gpu", PROFILES_PY)
        self.assertIn("require_remote=win_expected_remote", PROFILES_PY)
        self.assertIn("browser.desktop.has_remote_root()", PROFILES_PY)
        profiles_main = PROFILES_PY.split("def main():", 1)[1]
        self.assertIn("verify_win_remote_dlls(browser)", profiles_main)
        self.assertIn("win_candidate.candidate", profiles_main)
        self.assertIn("zan_remote.dll", BROWSER_DESKTOPS_YML)
        self.assertIn("zan_invar_gpu.dll", BROWSER_DESKTOPS_YML)
        self.assertIn("--win-remote-mode disable", BROWSER_DESKTOPS_YML)
        bd_win_remote_input = re.split(
            r"\n      (?=\S)",
            BROWSER_DESKTOPS_YML.split("      win_remote_enable:\n", 1)[1],
            maxsplit=1,
        )[0]
        self.assertIn("        type: boolean", bd_win_remote_input)
        self.assertIn("        default: false", bd_win_remote_input)
        self.assertIn("Run layout (remote GPU)", BROWSER_DESKTOPS_YML)
        self.assertIn(
            "if: success() && inputs.version != '' && runner.os == 'Windows' && inputs.win_remote_enable",
            BROWSER_DESKTOPS_YML,
        )
        self.assertIn(
            'python ui/scripts/real_browser/profiles.py --suite layout --win-remote-mode enable "$CANDIDATE_FLAG" "$CANDIDATE"',
            BROWSER_DESKTOPS_YML,
        )
        rel_win_remote_input = re.split(
            r"\n      (?=\S)",
            RELEASE_YML.split("      win_remote_enable:\n", 1)[1],
            maxsplit=1,
        )[0]
        self.assertIn("        type: boolean", rel_win_remote_input)
        self.assertIn("        default: false", rel_win_remote_input)
        browser_mac_job = RELEASE_YML.split("\n  browser-mac:\n", 1)[1].split("\n  browser-win:\n", 1)[0]
        browser_win_job = RELEASE_YML.split("\n  browser-win:\n", 1)[1].split("\n  publish-release:\n", 1)[0]
        self.assertNotIn("win_remote_enable:", browser_mac_job)
        self.assertIn("win_remote_enable: ${{ inputs.win_remote_enable == true }}", browser_win_job)

    def test_windows_py_local_remote_and_mixed_root_discovery(self):
        local_cls = "mb" + "ui"
        # 1. Explicit disable mode (--win-remote-mode disable): 0 UIA walks even on sibling Chrome_WidgetWin_1.
        mod, _, _, calls = load_windows_module_with_stubs(
            top_windows=[100, 200, 300],
            child_map={100: [101], 200: [201], 300: []},
            class_map={
                100: "Chrome_WidgetWin_1",
                101: local_cls,
                200: "Chrome_WidgetWin_1",
                201: local_cls,
                300: "Chrome_WidgetWin_1",
            },
            uia_surfaces={300: ("com_error", -2147467259)},
        )
        d = mod.DesktopInput(4242, allow_remote=False)
        self.assertEqual([r.handle for r in d.roots()], [101, 201])
        self.assertEqual([r.handle for r in d.foreground_roots(100)], [101])
        self.assertEqual([r.handle for r in d.foreground_roots(200)], [201])
        self.assertEqual(calls, [])

        # 2. Local mode with default allow_remote=True: main windows with local child HWNDs do 0 UIA walks,
        #    and an empty helper Chrome_WidgetWin_1 backs off until the injected clock passes 0.5s.
        now = [100.0]
        mod, _, _, calls = load_windows_module_with_stubs(
            top_windows=[100, 300],
            child_map={100: [101], 300: []},
            class_map={100: "Chrome_WidgetWin_1", 101: local_cls, 300: "Chrome_WidgetWin_1"},
            uia_surfaces={100: ["never-walked"], 300: []},
        )
        d = mod.DesktopInput(4242, clock=lambda: now[0])
        self.assertEqual([r.handle for r in d.roots()], [101])
        now[0] = 100.2
        self.assertEqual([r.handle for r in d.roots()], [101])
        self.assertEqual([h for h, _ in calls], [300])
        now[0] = 100.6
        self.assertEqual([r.handle for r in d.roots()], [101])
        self.assertEqual([h for h, _ in calls], [300, 300])

        # 2b. Once an HWND has surfaced remote views, a transient empty result or COMError must NOT
        #     trigger the 0.5s miss backoff (avoids false "disappeared" negatives on subsequent polls).
        now = [200.0]
        live_top = [100]
        s1_live = types.SimpleNamespace(name="sidebar-live", handle=0)
        surfaces_map = {100: [s1_live]}
        mod, _, _, calls = load_windows_module_with_stubs(
            top_windows=live_top,
            child_map={100: []},
            class_map={100: "Chrome_WidgetWin_1"},
            uia_surfaces=surfaces_map,
        )
        d = mod.DesktopInput(4242, clock=lambda: now[0])
        self.assertEqual(d.roots(), [s1_live])
        # Transient empty return on already-seen remote HWND: next poll 10ms later still probes immediately.
        surfaces_map[100] = []
        now[0] = 200.01
        self.assertEqual(d.roots(), [])
        surfaces_map[100] = [s1_live]
        now[0] = 200.02
        self.assertEqual(d.roots(), [s1_live])
        # Transient COMError on already-seen remote HWND: next poll 10ms later still probes immediately.
        surfaces_map[100] = ("com_error", -2147220991)
        now[0] = 200.03
        self.assertEqual(d.roots(), [])
        surfaces_map[100] = [s1_live]
        now[0] = 200.04
        self.assertEqual(d.roots(), [s1_live])
        self.assertEqual([h for h, _ in calls], [100, 100, 100, 100, 100])
        # Closing the window prunes _remote_seen.
        live_top.clear()
        self.assertEqual(d.roots(), [])
        self.assertNotIn(100, d._remote_seen)

        # 3. Remote ADR-012 mode + local popup (context menu / space tip): per-window dispatch keeps
        #    both the main window's remote ZanRemoteInputViewWin surfaces and the local popup root visible.
        s1_sidebar = types.SimpleNamespace(name="sidebar-1", handle=0)
        s1_overlay = types.SimpleNamespace(name="overlay-1", handle=0)
        mod, _, _, calls = load_windows_module_with_stubs(
            top_windows=[100, 200, 300],
            child_map={100: [], 200: [201], 300: []},
            class_map={
                100: "Chrome_WidgetWin_1",
                200: "Chrome_WidgetWin_1",
                201: local_cls,
                300: "OtherClass",
            },
            uia_surfaces={100: [s1_sidebar, s1_overlay], 200: ["never-walked"]},
        )
        d = mod.DesktopInput(4242)
        roots = d.roots()
        self.assertEqual(len(roots), 3)
        self.assertIs(roots[0], s1_sidebar)
        self.assertIs(roots[1], s1_overlay)
        self.assertEqual(roots[2].handle, 201)
        self.assertEqual(d.foreground_roots(100), [s1_sidebar, s1_overlay])
        self.assertEqual([r.handle for r in d.foreground_roots(200)], [201])
        self.assertEqual(d.foreground_roots(0), [])
        self.assertEqual([h for h, _ in calls], [100, 100, 100])
        self.assertTrue(all(kw.get("class_name") == "ZanRemoteInputViewWin" for _, kw in calls))

        # 4. Remote mode skips both transient and non-transient COMError on helper/closing windows.
        s1_remote = types.SimpleNamespace(name="remote-win1", handle=0)
        mod, _, _, _ = load_windows_module_with_stubs(
            top_windows=[100, 200, 300],
            child_map={100: [], 200: [], 300: []},
            class_map={100: "Chrome_WidgetWin_1", 200: "Chrome_WidgetWin_1", 300: "Chrome_WidgetWin_1"},
            uia_surfaces={
                100: [s1_remote],
                200: ("com_error", -2147220991),
                300: ("com_error", -2147467259),
            },
        )
        d = mod.DesktopInput(4242)
        self.assertEqual(d.roots(), [s1_remote])
        self.assertEqual(d.foreground_roots(100), [s1_remote])

        # 5. Owned remote popup UIA surfaces are also returned inside their owner window's
        #    descendants() walk on Windows: deduplicate by runtime_id and bind to the popup HWND.
        s_main = types.SimpleNamespace(
            name="sidebar", element_info=types.SimpleNamespace(runtime_id=(42, 100, 4, 1))
        )
        s_popup_in_popup = types.SimpleNamespace(
            name="settings-own", element_info=types.SimpleNamespace(runtime_id=(42, 200, 4, 1))
        )
        s_popup_in_owner = types.SimpleNamespace(
            name="settings-dup", element_info=types.SimpleNamespace(runtime_id=(42, 200, 4, 1))
        )
        mod, _, _, _ = load_windows_module_with_stubs(
            top_windows=[100, 200],
            child_map={100: [], 200: []},
            class_map={100: "Chrome_WidgetWin_1", 200: "Chrome_WidgetWin_1"},
            uia_surfaces={100: [s_main, s_popup_in_owner], 200: [s_popup_in_popup]},
            owner_map={200: 100},
        )
        d = mod.DesktopInput(4242, require_remote=True)
        self.assertEqual(d.roots(), [s_main, s_popup_in_popup])
        self.assertEqual(d.foreground_roots(100), [s_main])
        self.assertEqual(d.foreground_roots(200), [s_popup_in_popup])

    def test_windows_py_require_remote_anti_fallback_and_has_remote_root(self):
        local_cls = "mb" + "ui"

        # 1. require_remote=True + unowned main window with local child HWND raises RuntimeError (anti-silent-fallback).
        mod, _, _, _ = load_windows_module_with_stubs(
            top_windows=[100],
            child_map={100: [101]},
            class_map={100: "Chrome_WidgetWin_1", 101: local_cls},
            uia_surfaces={},
        )
        d = mod.DesktopInput(4242, require_remote=True)
        with self.assertRaisesRegex(
            RuntimeError,
            r"Silent fallback to legacy local Invar host detected \(top_hwnd=0x64, child_hwnd=0x65\) under --win-remote-mode enable",
        ):
            d.roots()

        # 1b. require_remote=True + remote main window (no owner) + owned local popup (GW_OWNER != 0) succeeds.
        s1_sidebar = types.SimpleNamespace(name="remote-sidebar-owned", handle=0)
        s1_overlay = types.SimpleNamespace(name="remote-overlay-owned", handle=0)
        mod, _, _, _ = load_windows_module_with_stubs(
            top_windows=[100, 200],
            child_map={100: [], 200: [201]},
            class_map={100: "Chrome_WidgetWin_1", 200: "Chrome_WidgetWin_1", 201: local_cls},
            uia_surfaces={100: [s1_sidebar, s1_overlay]},
            owner_map={200: 100},
        )
        d = mod.DesktopInput(4242, require_remote=True)
        roots = d.roots()
        self.assertEqual(len(roots), 3)
        self.assertIs(roots[0], s1_sidebar)
        self.assertIs(roots[1], s1_overlay)
        self.assertEqual(roots[2].handle, 201)
        self.assertTrue(d.has_remote_root())
        self.assertEqual(d.foreground_roots(100), [s1_sidebar, s1_overlay])
        self.assertEqual([r.handle for r in d.foreground_roots(200)], [201])

        # 2. require_remote=True + only ZanRemoteInputViewWin succeeds and sets has_remote_root() == True.
        s1_remote = types.SimpleNamespace(name="remote-sidebar", handle=0)
        mod, _, _, _ = load_windows_module_with_stubs(
            top_windows=[100],
            child_map={100: []},
            class_map={100: "Chrome_WidgetWin_1"},
            uia_surfaces={100: [s1_remote]},
        )
        d = mod.DesktopInput(4242, require_remote=True)
        self.assertFalse(d.has_remote_root())
        self.assertEqual(d.roots(), [s1_remote])
        self.assertTrue(d.has_remote_root())

        # 3. require_remote=True + neither local child HWND nor ZanRemoteInputViewWin keeps has_remote_root() == False.
        mod, _, _, _ = load_windows_module_with_stubs(
            top_windows=[100],
            child_map={100: []},
            class_map={100: "Chrome_WidgetWin_1"},
            uia_surfaces={100: []},
        )
        d = mod.DesktopInput(4242, require_remote=True)
        self.assertEqual(d.roots(), [])
        self.assertFalse(d.has_remote_root())

        # 4. require_remote=True combined with allow_remote=False raises ValueError immediately.
        with self.assertRaisesRegex(ValueError, "require_remote cannot be combined with allow_remote=False"):
            mod.DesktopInput(4242, allow_remote=False, require_remote=True)

    def test_profiles_win_remote_dll_verification(self):
        real_browser_dir = str(PROFILES_PY_PATH.parent)
        optional_stubs = ("websocket", "psutil")
        saved_mods = {name: sys.modules.get(name) for name in optional_stubs}
        added_path = real_browser_dir not in sys.path
        if added_path:
            sys.path.insert(0, real_browser_dir)
        for name, existing in saved_mods.items():
            if existing is None:
                sys.modules[name] = types.ModuleType(name)
        try:
            spec = importlib.util.spec_from_file_location("zan_profiles_under_test", PROFILES_PY_PATH)
            profiles_mod = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(profiles_mod)
        finally:
            if added_path:
                sys.path.remove(real_browser_dir)
            for name, existing in saved_mods.items():
                if existing is None:
                    sys.modules.pop(name, None)
                else:
                    sys.modules[name] = existing

        with tempfile.TemporaryDirectory() as tmp:
            app_dir = pathlib.Path(tmp)
            exe = app_dir / "chrome.exe"
            exe.write_bytes(b"fake-exe")
            payloads = {
                "zan_invar_shell.dll": b"shell-dll-bytes",
                "zan_remote.dll": b"remote-dll-bytes",
                "zan_invar_gpu.dll": b"gpu-dll-bytes",
            }
            for name, data in payloads.items():
                (app_dir / name).write_bytes(data)

            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                digests = profiles_mod.verify_win_remote_dlls(exe)
            for name, data in payloads.items():
                want = hashlib.sha256(data).hexdigest()
                self.assertEqual(digests[name], want)
                self.assertIn(f"{name}={want}", out.getvalue())

            for missing_name in ("zan_remote.dll", "zan_invar_gpu.dll", "zan_invar_shell.dll"):
                target = app_dir / missing_name
                saved_bytes = target.read_bytes()
                target.unlink()
                try:
                    with self.assertRaisesRegex(RuntimeError, missing_name):
                        profiles_mod.verify_win_remote_dlls(exe)
                finally:
                    target.write_bytes(saved_bytes)

            # Verify expected_win_remote_host() host-mode assertion matrix and win_candidate helpers.
            self.assertTrue(profiles_mod.expected_win_remote_host("enable", False))
            self.assertFalse(profiles_mod.expected_win_remote_host("disable", True))
            self.assertTrue(profiles_mod.expected_win_remote_host("default", True, local_lib_override=False))
            self.assertFalse(profiles_mod.expected_win_remote_host("default", True, local_lib_override=True))
            self.assertFalse(profiles_mod.expected_win_remote_host("default", False, local_lib_override=False))

            win_cand = profiles_mod.win_candidate
            self.assertFalse(win_cand.host_defaults_remote(exe))
            (app_dir / "chrome.dll").write_bytes(b"prefix ZAN_WIN_REMOTE_DEFAULT_V1 suffix")
            self.assertTrue(win_cand.host_defaults_remote(exe))

            m25 = app_dir / "manifest-25.json"
            m25.write_text('{"engineVersion":"0.5.25-m159.0.8154.113"}', encoding="utf-8")
            self.assertEqual(win_cand.libraries(m25), ("zan_invar_shell.dll",))
            m26 = app_dir / "manifest-26.json"
            m26.write_text('{"engineVersion":"0.5.26-m159.0.8154.113"}', encoding="utf-8")
            self.assertEqual(win_cand.libraries(m26), ("zan_remote.dll", "zan_invar_gpu.dll", "zan_invar_shell.dll"))

            # A packaged host (no --ui) from 0.5.26 on must carry the marker in default mode; an explicit mode, an
            # earlier manifest, or a host with the marker passes.
            (app_dir / "chrome.dll").write_bytes(b"host-dll-no-marker")
            with self.assertRaisesRegex(RuntimeError, "Manifest 0.5.26-m159.0.8154.113 expects default Windows remote host"):
                profiles_mod.require_win_default_remote_host(m26, exe, "default")
            profiles_mod.require_win_default_remote_host(m26, exe, "enable")
            profiles_mod.require_win_default_remote_host(m26, exe, "disable")
            profiles_mod.require_win_default_remote_host(m25, exe, "default")
            (app_dir / "chrome.dll").write_bytes(b"prefix ZAN_WIN_REMOTE_DEFAULT_V1 suffix")
            profiles_mod.require_win_default_remote_host(m26, exe, "default")

            # N3 guard: staging remote DLLs onto a host WITHOUT ZAN_WIN_REMOTE_DEFAULT_V1
            # must fail loud in default mode, while explicit_remote=True (or a host WITH the
            # marker) succeeds.
            from unittest import mock
            cand_dir = app_dir / "cand"
            cand_dir.mkdir()
            (cand_dir / "zan_remote.dll").write_bytes(b"new-remote-bytes")
            (cand_dir / "zan_invar_gpu.dll").write_bytes(b"new-gpu-bytes")
            (cand_dir / "zan_invar_shell.dll").write_bytes(b"new-shell-bytes")
            host_dir = app_dir / "host_no_marker"
            host_dir.mkdir()
            host_exe = host_dir / "chrome.exe"
            host_exe.write_bytes(b"host-exe")
            (host_dir / "chrome.dll").write_bytes(b"host-dll-no-marker")
            (host_dir / "zan_invar_shell.dll").write_bytes(b"old-shell")
            (host_dir / "zan_remote.dll").write_bytes(b"old-remote")
            (host_dir / "zan_invar_gpu.dll").write_bytes(b"old-gpu")
            with mock.patch.object(win_cand.sys, "platform", "win32"), \
                    mock.patch.object(win_cand, "libraries", return_value=(win_cand.REMOTE, win_cand.GPU, win_cand.LOCAL)):
                with self.assertRaisesRegex(RuntimeError, "ZAN_WIN_REMOTE_DEFAULT_V1"):
                    with win_cand.candidate(host_exe, cand_dir / "zan_remote.dll", explicit_remote=False):
                        pass
                with win_cand.candidate(host_exe, cand_dir / "zan_remote.dll", explicit_remote=True) as (b_exp, ov_exp):
                    self.assertIsNone(ov_exp)
                    self.assertEqual(b_exp.with_name("zan_remote.dll").read_bytes(), b"new-remote-bytes")
                (host_dir / "chrome.dll").write_bytes(b"host-dll ZAN_WIN_REMOTE_DEFAULT_V1 end")
                with win_cand.candidate(host_exe, cand_dir / "zan_remote.dll", explicit_remote=False) as (b_ok, ov_ok):
                    self.assertIsNone(ov_ok)
                    self.assertEqual(b_ok.with_name("zan_remote.dll").read_bytes(), b"new-remote-bytes")
                # A raw host archive carries no UI library: the staged candidate must hold all three an installed
                # Zan has, or the suites stop before the first launch.
                bare_dir = app_dir / "host_bare"
                bare_dir.mkdir()
                (bare_dir / "chrome.exe").write_bytes(b"host-exe")
                (bare_dir / "chrome.dll").write_bytes(b"host-dll ZAN_WIN_REMOTE_DEFAULT_V1 end")
                with win_cand.candidate(bare_dir / "chrome.exe", cand_dir / "zan_remote.dll") as (b_bare, _):
                    profiles_mod.verify_win_remote_dlls(b_bare)
                    self.assertEqual(b_bare.with_name("zan_invar_shell.dll").read_bytes(), b"new-shell-bytes")
                (cand_dir / "zan_invar_shell.dll").unlink()
                with self.assertRaisesRegex(RuntimeError, "Missing Windows candidate library"):
                    with win_cand.candidate(bare_dir / "chrome.exe", cand_dir / "zan_remote.dll"):
                        pass
                (cand_dir / "zan_invar_shell.dll").write_bytes(b"new-shell-bytes")

            # P2: install_libraries retries transient PermissionError on os.replace.
            real_replace = win_cand.os.replace
            attempts = {"n": 0}
            def flaky_replace(src, dst):
                attempts["n"] += 1
                if attempts["n"] == 1:
                    raise PermissionError("transient DLL lock")
                return real_replace(src, dst)
            with mock.patch.object(win_cand.os, "replace", side_effect=flaky_replace), \
                    mock.patch.object(win_cand.time, "sleep", return_value=None):
                win_cand.install_libraries(host_dir, cand_dir / "zan_remote.dll")
            self.assertGreaterEqual(attempts["n"], 3)
            self.assertEqual((host_dir / "zan_remote.dll").read_bytes(), b"new-remote-bytes")


if __name__ == "__main__":
    unittest.main()
