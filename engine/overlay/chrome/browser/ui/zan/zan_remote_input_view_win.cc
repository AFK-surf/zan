#include "chrome/browser/ui/zan/zan_remote_input_view_win.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <climits>
#include <cstddef>
#include <memory>
#include <unordered_set>
#include <utility>

#include "base/functional/bind.h"
#include "base/location.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "chrome/browser/ui/zan/zan_custom_shortcuts.h"
#include "chrome/browser/ui/zan/zan_remote_pointer_policy.h"
#include "ui/accessibility/ax_action_data.h"
#include "ui/accessibility/ax_enums.mojom.h"
#include "ui/accessibility/ax_role_properties.h"
#include "ui/base/accelerators/accelerator.h"
#include "ui/base/clipboard/clipboard.h"
#include "ui/base/cursor/cursor.h"
#include "ui/base/cursor/mojom/cursor_type.mojom-shared.h"
#include "ui/base/ime/input_method.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/events/event.h"
#include "ui/events/event_constants.h"
#include "ui/gfx/geometry/point.h"
#include "ui/gfx/geometry/rect_f.h"
#include "ui/views/accessibility/ax_virtual_view.h"
#include "ui/views/accessibility/view_accessibility.h"
#include "ui/views/focus/focus_manager.h"
#include "ui/views/view_targeter.h"
#include "ui/views/widget/widget.h"
#include "ui/views/widget/widget_delegate.h"
#include "ui/views/win/hwnd_util.h"

namespace zan {
namespace {

double NowMs() {
  return (base::TimeTicks::Now() - base::TimeTicks()).InMillisecondsF();
}

int EventMods(const ui::Event& event) {
  return TextureKeyMods(event.IsShiftDown(), event.IsControlDown(),
                        event.IsAltDown(), event.IsCommandDown());
}

int MapMouseButton(const ui::MouseEvent& event) {
  const int f = event.changed_button_flags();
  if (f & ui::EF_RIGHT_MOUSE_BUTTON) return 2;
  if (f & ui::EF_MIDDLE_MOUSE_BUTTON) return 3;
  return 0;
}

ui::mojom::CursorType MapRemoteCursor(int kind) {
  switch (NormalizeInvarCursorKind(kind)) {
    case kInvarCursorHand: return ui::mojom::CursorType::kHand;
    case kInvarCursorIBeam: return ui::mojom::CursorType::kIBeam;
    case kInvarCursorSizeWE: return ui::mojom::CursorType::kEastWestResize;
    case kInvarCursorSizeNS: return ui::mojom::CursorType::kNorthSouthResize;
    case kInvarCursorSizeAll:
    case kInvarCursorGrabbing: return ui::mojom::CursorType::kMove;
    case kInvarCursorCross: return ui::mojom::CursorType::kCross;
    case kInvarCursorNotAllowed: return ui::mojom::CursorType::kNotAllowed;
    case kInvarCursorSizeNWSE: return ui::mojom::CursorType::kNorthWestSouthEastResize;
    case kInvarCursorSizeNESW: return ui::mojom::CursorType::kNorthEastSouthWestResize;
    default: return ui::mojom::CursorType::kPointer;
  }
}

ax::mojom::Role MapChromiumAxRole(RemoteAxRole role) {
  switch (role) {
    case RemoteAxRole::kStaticText: return ax::mojom::Role::kStaticText;
    case RemoteAxRole::kGroup: return ax::mojom::Role::kGroup;
    case RemoteAxRole::kButton: return ax::mojom::Role::kButton;
    case RemoteAxRole::kLink: return ax::mojom::Role::kLink;
    case RemoteAxRole::kCheckBox: return ax::mojom::Role::kCheckBox;
    case RemoteAxRole::kSwitch: return ax::mojom::Role::kSwitch;
    case RemoteAxRole::kRadioButton: return ax::mojom::Role::kRadioButton;
    case RemoteAxRole::kRadioGroup: return ax::mojom::Role::kRadioGroup;
    case RemoteAxRole::kSlider: return ax::mojom::Role::kSlider;
    case RemoteAxRole::kProgressBar: return ax::mojom::Role::kProgressIndicator;
    case RemoteAxRole::kMeter: return ax::mojom::Role::kMeter;
    case RemoteAxRole::kTab: return ax::mojom::Role::kTab;
    case RemoteAxRole::kTabList: return ax::mojom::Role::kTabList;
    case RemoteAxRole::kTabPanel: return ax::mojom::Role::kTabPanel;
    case RemoteAxRole::kDialog: return ax::mojom::Role::kDialog;
    case RemoteAxRole::kAlertDialog: return ax::mojom::Role::kAlertDialog;
    case RemoteAxRole::kTooltip: return ax::mojom::Role::kTooltip;
    case RemoteAxRole::kMenu: return ax::mojom::Role::kMenu;
    case RemoteAxRole::kMenuBar: return ax::mojom::Role::kMenuBar;
    case RemoteAxRole::kMenuItem: return ax::mojom::Role::kMenuItem;
    case RemoteAxRole::kMenuItemCheckBox: return ax::mojom::Role::kMenuItemCheckBox;
    case RemoteAxRole::kMenuItemRadio: return ax::mojom::Role::kMenuItemRadio;
    case RemoteAxRole::kListBox: return ax::mojom::Role::kListBox;
    case RemoteAxRole::kListBoxOption: return ax::mojom::Role::kListBoxOption;
    case RemoteAxRole::kComboBox: return ax::mojom::Role::kComboBoxSelect;
    case RemoteAxRole::kToolbar: return ax::mojom::Role::kToolbar;
    case RemoteAxRole::kSplitter: return ax::mojom::Role::kSplitter;
    case RemoteAxRole::kImage: return ax::mojom::Role::kImage;
    case RemoteAxRole::kTextField: return ax::mojom::Role::kTextField;
    case RemoteAxRole::kStatus: return ax::mojom::Role::kStatus;
    case RemoteAxRole::kRegion: return ax::mojom::Role::kRegion;
    case RemoteAxRole::kNavigation: return ax::mojom::Role::kNavigation;
    case RemoteAxRole::kForm: return ax::mojom::Role::kForm;
    case RemoteAxRole::kHeading: return ax::mojom::Role::kHeading;
    case RemoteAxRole::kScrollView: return ax::mojom::Role::kScrollView;
    case RemoteAxRole::kTable: return ax::mojom::Role::kTable;
    case RemoteAxRole::kRow: return ax::mojom::Role::kRow;
    case RemoteAxRole::kColumnHeader: return ax::mojom::Role::kColumnHeader;
    case RemoteAxRole::kCell: return ax::mojom::Role::kCell;
    case RemoteAxRole::kList: return ax::mojom::Role::kList;
    case RemoteAxRole::kListItem: return ax::mojom::Role::kListItem;
    case RemoteAxRole::kAlert: return ax::mojom::Role::kAlert;
    case RemoteAxRole::kTimer: return ax::mojom::Role::kTimer;
    case RemoteAxRole::kTree: return ax::mojom::Role::kTree;
    case RemoteAxRole::kTreeItem: return ax::mojom::Role::kTreeItem;
    case RemoteAxRole::kGrid: return ax::mojom::Role::kGrid;
    case RemoteAxRole::kRowHeader: return ax::mojom::Role::kRowHeader;
    default: return ax::mojom::Role::kGenericContainer;
  }
}

bool IsSelectableAxRole(ax::mojom::Role role) {
  return role == ax::mojom::Role::kTab ||
         role == ax::mojom::Role::kListBoxOption ||
         role == ax::mojom::Role::kRadioButton ||
         role == ax::mojom::Role::kTreeItem ||
         role == ax::mojom::Role::kMenuItemRadio;
}

class RemoteAxVirtualView final : public views::AXVirtualView {
 public:
  RemoteAxVirtualView(ZanRemoteInputViewWin* owner,
                      int32_t node_id,
                      std::string role,
                      std::string actions,
                      bool has_selected_attr)
      : owner_(owner),
        node_id_(node_id),
        role_key_(std::move(role)),
        actions_(std::move(actions)),
        has_selected_attr_(has_selected_attr) {}

  int32_t node_id() const { return node_id_; }
  bool MatchesShape(const RemoteAxNode& node) const {
    const ax::mojom::Role ax_role = MapChromiumAxRole(MapRemoteAxRole(node.role));
    const bool wants_selected = IsSelectableAxRole(ax_role) || node.HasFlag('s');
    return node_id_ == node.id && role_key_ == node.role &&
           actions_ == node.actions && has_selected_attr_ == wants_selected;
  }

  void SyncFromNode(const RemoteAxNode& node,
                    const RemoteAxResolvedBounds& resolved) {
    widget_id_ = node.widget;
    offscreen_ = resolved.offscreen;
    const ax::mojom::Role ax_role = MapChromiumAxRole(MapRemoteAxRole(node.role));
    SetRole(ax_role);
    if (!node.label.empty()) SetName(node.label);
    else RemoveName();
    if (!node.description.empty()) SetDescription(node.description);
    else RemoveDescription();
    if (!node.role_description.empty()) SetRoleDescription(node.role_description);
    else RemoveRoleDescription();
    const bool editable = ax_role == ax::mojom::Role::kTextField;
    SetIsEditable(editable);
    if (editable || !node.value.empty()) SetValue(node.value);
    else RemoveValue();
    SetBounds(gfx::RectF(static_cast<float>(resolved.x),
                         static_cast<float>(resolved.y),
                         static_cast<float>(resolved.w),
                         static_cast<float>(resolved.h)));
    SetIsEnabled(!node.HasFlag('d'));
    if (has_selected_attr_) SetIsSelected(node.HasFlag('s'));
    if (node.HasFlag('c')) {
      SetCheckedState(node.HasFlag('C')   ? ax::mojom::CheckedState::kTrue
                      : node.HasFlag('M') ? ax::mojom::CheckedState::kMixed
                                          : ax::mojom::CheckedState::kFalse);
    } else {
      RemoveCheckedState();
    }
    if (node.HasFlag('e')) {
      if (node.HasFlag('E')) SetIsExpanded();
      else SetIsCollapsed();
    } else {
      RemoveExpandCollapseState();
    }
    if (node.has_range) {
      SetMinValueForRange(static_cast<float>(node.low));
      SetValueForRange(static_cast<float>(node.at));
      SetMaxValueForRange(static_cast<float>(node.high));
    }
    // Never call ForceSetIsFocusable(false): under a focusable owner view,
    // AXVirtualView::UpdateIgnoredState marks explicitly unfocusable children ignored.
    if (node.HasAction('f')) ForceSetIsFocusable(true);
    else ResetIsFocusable();
    if (node.HasAction('a')) {
      AddAction(ax::mojom::Action::kDoDefault);
      SetDefaultActionVerb(ax::mojom::DefaultActionVerb::kPress);
    } else {
      RemoveDefaultActionVerb();
    }
    if (node.HasAction('f')) AddAction(ax::mojom::Action::kFocus);
    if (node.HasAction('t')) AddAction(ax::mojom::Action::kSetValue);
    if (node.HasAction('e')) AddAction(ax::mojom::Action::kExpand);
    if (node.HasAction('c')) AddAction(ax::mojom::Action::kCollapse);
    if (node.HasAction('i')) AddAction(ax::mojom::Action::kIncrement);
    if (node.HasAction('d')) AddAction(ax::mojom::Action::kDecrement);
  }

  bool IsOffscreen() const override {
    return offscreen_ || !parent_view_is_drawn();
  }

  // views::AXVirtualView inherits AXPlatformNodeDelegate without an AXNode, so
  // base IsReadOnlySupported() always returns false and suppresses UIA
  // ValuePattern on TextFields. Match ViewAXPlatformNodeDelegate so edit fields
  // expose IValueProvider to Narrator and UIA automation.
  bool IsReadOnlySupported() const override {
    return ui::IsReadOnlySupported(GetData().role);
  }

  bool IsReadOnlyOrDisabled() const override {
    switch (GetData().GetRestriction()) {
      case ax::mojom::Restriction::kReadOnly:
      case ax::mojom::Restriction::kDisabled:
        return true;
      case ax::mojom::Restriction::kNone:
        if (HasState(ax::mojom::State::kEditable) ||
            HasState(ax::mojom::State::kRichlyEditable)) {
          return false;
        }
        if (ui::ShouldHaveReadonlyStateByDefault(GetData().role)) {
          return true;
        }
        return !IsReadOnlySupported();
    }
  }

  gfx::NativeViewAccessible HitTestSync(int screen_x, int screen_y) const override {
    if (offscreen_) return gfx::NativeViewAccessible();
    return views::AXVirtualView::HitTestSync(screen_x, screen_y);
  }

  bool HandleAccessibleAction(const ui::AXActionData& action_data) override {
    if (!owner_ || widget_id_ == 0 || !GetIsEnabled()) return false;
    switch (action_data.action) {
      case ax::mojom::Action::kDoDefault:
        return actions_.find('a') != std::string::npos &&
               owner_->DispatchAxAction(widget_id_, "activate");
      case ax::mojom::Action::kFocus:
        if (actions_.find('f') == std::string::npos) return false;
        if (owner_->IsFocusable() &&
            ShouldRequestHostFocusOnRemoteAxFocus(
                owner_->forward_shortcuts(), MapRemoteAxRole(role_key_))) {
          owner_->RequestFocus();
        }
        return owner_->DispatchAxAction(widget_id_, "focus");
      case ax::mojom::Action::kSetValue:
        return actions_.find('t') != std::string::npos &&
               owner_->DispatchAxAction(widget_id_, "set_text", action_data.value);
      case ax::mojom::Action::kExpand:
        if (actions_.find('e') != std::string::npos)
          return owner_->DispatchAxAction(widget_id_, "expand");
        return actions_.find('a') != std::string::npos &&
               owner_->DispatchAxAction(widget_id_, "activate");
      case ax::mojom::Action::kCollapse:
        if (actions_.find('c') != std::string::npos)
          return owner_->DispatchAxAction(widget_id_, "collapse");
        return actions_.find('a') != std::string::npos &&
               owner_->DispatchAxAction(widget_id_, "activate");
      case ax::mojom::Action::kIncrement:
        return actions_.find('i') != std::string::npos &&
               owner_->DispatchAxAction(widget_id_, "increment");
      case ax::mojom::Action::kDecrement:
        return actions_.find('d') != std::string::npos &&
               owner_->DispatchAxAction(widget_id_, "decrement");
      default:
        return views::AXVirtualView::HandleAccessibleAction(action_data);
    }
  }

 private:
  raw_ptr<ZanRemoteInputViewWin> owner_ = nullptr;
  int32_t node_id_ = 0;
  int32_t widget_id_ = 0;
  std::string role_key_;
  std::string actions_;
  bool has_selected_attr_ = false;
  bool offscreen_ = false;
};

void EraseSubtreeIds(
    const views::AXVirtualView& view,
    std::unordered_map<int32_t, raw_ptr<views::AXVirtualView>>& index,
    views::ViewAccessibility& owner_ax,
    int32_t& focused_ax_id) {
  for (const auto& child : view.children()) {
    EraseSubtreeIds(*child, index, owner_ax, focused_ax_id);
  }
  const int32_t id = static_cast<const RemoteAxVirtualView&>(view).node_id();
  if (focused_ax_id == id) {
    owner_ax.ClearActiveDescendant();
    focused_ax_id = 0;
  }
  auto it = index.find(id);
  if (it != index.end() && it->second.get() == &view) index.erase(it);
}

void SyncVirtualChildren(
    ZanRemoteInputViewWin* owner,
    views::ViewAccessibility* real_parent,
    RemoteAxVirtualView* virtual_parent,
    const RemoteAxTree& tree,
    int32_t parent_id,
    std::unordered_map<int32_t, raw_ptr<views::AXVirtualView>>& index,
    std::unordered_set<int32_t>& placed,
    int32_t& focused_ax_id,
    int depth) {
  if (depth > 64) return;
  std::vector<int32_t> desired;
  for (int32_t child_id : tree.ShownChildren(parent_id)) {
    if (tree.Find(child_id) && placed.insert(child_id).second) {
      desired.push_back(child_id);
    }
  }
  const auto& current =
      real_parent ? real_parent->virtual_children() : virtual_parent->children();
  std::vector<RemoteAxExistingChild> current_desc;
  current_desc.reserve(current.size());
  for (const auto& child : current) {
    const auto* existing =
        static_cast<const RemoteAxVirtualView*>(child.get());
    const RemoteAxNode* node = tree.Find(existing->node_id());
    current_desc.push_back(
        {existing->node_id(), node && existing->MatchesShape(*node)});
  }

  const RemoteAxChildDiffPlan plan =
      PlanRemoteAxChildDiff(current_desc, desired);

  auto& owner_ax = owner->GetViewAccessibility();
  for (size_t remove_idx : plan.remove_indices) {
    views::AXVirtualView* victim = current[remove_idx].get();
    EraseSubtreeIds(*victim, index, owner_ax, focused_ax_id);
    if (real_parent) real_parent->RemoveVirtualChildView(victim);
    else virtual_parent->RemoveChildView(victim);
  }

  for (const auto& mv : plan.moves) {
    views::AXVirtualView* target = nullptr;
    for (const auto& child : current) {
      if (static_cast<const RemoteAxVirtualView*>(child.get())->node_id() ==
          mv.id) {
        target = child.get();
        break;
      }
    }
    if (!target) continue;
    if (real_parent) {
      // ViewAccessibility::RemoveVirtualChildView clears kActivedescendantId
      // when the moved subtree contains it; reset focused_ax_id_ so SyncAxTree
      // re-establishes active descendant after reconciliation.
      if (focused_ax_id != 0) focused_ax_id = 0;
      auto owned = real_parent->RemoveVirtualChildView(target);
      if (owned) real_parent->AddVirtualChildViewAt(std::move(owned), mv.to_index);
    } else {
      virtual_parent->ReorderChildView(target, mv.to_index);
    }
  }

  for (const auto& ins : plan.inserts) {
    const RemoteAxNode* node = tree.Find(ins.id);
    if (!node) continue;
    const ax::mojom::Role ax_role = MapChromiumAxRole(MapRemoteAxRole(node->role));
    const bool has_selected_attr =
        IsSelectableAxRole(ax_role) || node->HasFlag('s');
    auto vv = std::make_unique<RemoteAxVirtualView>(
        owner, node->id, node->role, node->actions, has_selected_attr);
    RemoteAxVirtualView* raw = vv.get();
    if (real_parent) real_parent->AddVirtualChildViewAt(std::move(vv), ins.at_index);
    else virtual_parent->AddChildViewAt(std::move(vv), ins.at_index);
    index[node->id] = raw;
  }

  for (size_t i = 0; i < desired.size() && i < current.size(); ++i) {
    const RemoteAxNode* node = tree.Find(desired[i]);
    if (!node) continue;
    auto* raw = static_cast<RemoteAxVirtualView*>(current[i].get());
    raw->SyncFromNode(*node, tree.ResolveBounds(node->id));
    SyncVirtualChildren(owner, nullptr, raw, tree, node->id, index, placed,
                        focused_ax_id, depth + 1);
  }
}

}  // namespace

ZanRemoteInputViewWin::ZanRemoteInputViewWin(int32_t sid,
                                             const ZanRemoteWinApi* api,
                                             bool forward_shortcuts,
                                             base::RepeatingClosure wake)
    : sid_(sid),
      api_(api),
      forward_shortcuts_(forward_shortcuts),
      wake_(std::move(wake)) {
  SetFocusBehavior(FocusBehavior::ALWAYS);
  SetEventTargeter(std::make_unique<views::ViewTargeter>(this));
  GetViewAccessibility().SetRole(ax::mojom::Role::kGroup);
  GetViewAccessibility().SetClassName(kWinRemoteAxSurfaceClassName);
}

ZanRemoteInputViewWin::~ZanRemoteInputViewWin() {
  if (pointer_gesture_cb_) {
    auto cb = pointer_gesture_cb_;
    cb.Run(false);
  }
  ClearAxTree();
  EndInput();
}

void ZanRemoteInputViewWin::SyncAxTree(const RemoteAxTree& tree) {
  auto& ax = GetViewAccessibility();
  views::AXVirtualView* prev_focus = nullptr;
  if (focused_ax_id_ > 0) {
    auto it = ax_nodes_.find(focused_ax_id_);
    if (it != ax_nodes_.end()) prev_focus = it->second.get();
  }
  std::unordered_set<int32_t> placed;
  placed.insert(0);
  SyncVirtualChildren(this, &ax, nullptr, tree, 0, ax_nodes_, placed,
                      focused_ax_id_, 0);
  const int32_t next_focus = tree.EffectiveFocusId();
  views::AXVirtualView* next_vv = nullptr;
  if (next_focus > 0) {
    auto it = ax_nodes_.find(next_focus);
    if (it != ax_nodes_.end()) next_vv = it->second.get();
  }
  if (next_vv) {
    // Chromium's AXVirtualView::RemoveChildView clears active_descendant on
    // owner_view whenever `this->Contains(active_view)` is true, even when only
    // a sibling of the focused virtual view is removed. Check Chromium's live
    // active descendant so we always re-establish it.
    if (ax.GetActiveDescendantView() != next_vv ||
        next_vv != prev_focus ||
        focused_ax_id_ != next_focus) {
      ax.SetActiveDescendant(*next_vv);
      focused_ax_id_ = next_focus;
    }
  } else if (focused_ax_id_ != 0 || ax.GetActiveDescendantView() != nullptr) {
    ax.ClearActiveDescendant();
    focused_ax_id_ = 0;
  }
}

void ZanRemoteInputViewWin::ClearAxTree() {
  auto& ax = GetViewAccessibility();
  if (focused_ax_id_ != 0 || ax.GetActiveDescendantView() != nullptr) {
    ax.ClearActiveDescendant();
    focused_ax_id_ = 0;
  }
  ax_nodes_.clear();
  ax.RemoveAllVirtualChildViews();
}

bool ZanRemoteInputViewWin::DispatchAxAction(
    int32_t widget,
    std::string_view verb,
    std::optional<std::string_view> text) {
  if (!api_ ||
      api_->struct_size <
          offsetof(ZanRemoteWinApi, input_ax_action) +
              sizeof(api_->input_ax_action) ||
      !api_->input_ax_action) {
    return false;
  }
  const std::string json =
      RemoteAxTree::FormatActionJson(sid_, widget, verb, text);
  if (json.empty()) return false;
  api_->input_ax_action(sid_, json.data(), json.size());
  wake_.Run();
  return true;
}

void ZanRemoteInputViewWin::SetImeState(bool active, double x, double y, double w, double h) {
  const bool was_active = remote_ime_.active;
  remote_ime_ = {active, x, y, w, h};
  if (!active)
    pending_ime_focus_on_activate_ = false;
  if (forward_shortcuts_ && active && !was_active) {
    if (HasFocus() && focus_acquired_for_drag_) {
      focus_acquired_for_ime_ = true;
    } else if (!HasFocus() && AcquireTemporaryFocus(/*for_ime=*/true)) {
      if (ime_.focused)
        ApplyRemoteImeState(/*notify_input_method=*/true);
      return;
    }
  }
  ApplyRemoteImeState(/*notify_input_method=*/true);
  if (forward_shortcuts_ && !active && was_active && focus_acquired_for_ime_) {
    focus_acquired_for_ime_ = false;
    ReleaseTemporaryFocus();
  }
}

bool ZanRemoteInputViewWin::AcquireTemporaryFocus(bool for_ime) {
  if (!forward_shortcuts_ || !IsFocusable() || HasFocus())
    return false;
  views::Widget* widget = GetWidget();
  if (!widget || !widget->IsActive()) {
    if (for_ime)
      pending_ime_focus_on_activate_ = true;
    return false;
  }
  auto weak = weak_factory_.GetWeakPtr();
  if (!focus_acquired_for_ime_ && !focus_acquired_for_drag_) {
    if (views::FocusManager* fm = GetFocusManager()) {
      pre_temp_focus_view_.SetView(fm->GetFocusedView());
    }
  }
  if (for_ime) {
    focus_acquired_for_ime_ = true;
    pending_ime_focus_on_activate_ = false;
  } else {
    focus_acquired_for_drag_ = true;
  }
  RequestFocus();
  if (!weak)
    return false;
  if (!HasFocus()) {
    if (for_ime)
      focus_acquired_for_ime_ = false;
    else
      focus_acquired_for_drag_ = false;
    if (!focus_acquired_for_ime_ && !focus_acquired_for_drag_)
      pre_temp_focus_view_.SetView(nullptr);
    return false;
  }
  return true;
}

void ZanRemoteInputViewWin::ReleaseTemporaryFocus() {
  if (focus_acquired_for_ime_ || focus_acquired_for_drag_)
    return;
  views::View* restore = pre_temp_focus_view_.view();
  pre_temp_focus_view_.SetView(nullptr);
  if (!HasFocus())
    return;
  if (views::FocusManager* fm = GetFocusManager()) {
    if (restore && restore != this && restore->IsFocusable() &&
        restore->GetWidget() == GetWidget()) {
      fm->SetFocusedView(restore);
    } else if (fallback_focus_) {
      auto cb = fallback_focus_;
      cb.Run();
    } else {
      fm->ClearFocus();
    }
  }
}

void ZanRemoteInputViewWin::FocusForTemporaryIme() {
  if (forward_shortcuts_ && !HasFocus()) {
    AcquireTemporaryFocus(/*for_ime=*/true);
  } else if (IsFocusable()) {
    RequestFocus();
  }
}

void ZanRemoteInputViewWin::ApplyRemoteImeState(bool notify_input_method) {
  gfx::Point origin;
  if (remote_ime_.active && GetWidget())
    views::View::ConvertPointToScreen(this, &origin);
  const auto changes = ime_.Update(
      remote_ime_.active,
      TextureScreenCaret(origin.x(), origin.y(), remote_ime_.x, remote_ime_.y,
                         remote_ime_.w, remote_ime_.h),
      kInvarImeActionNone);
  if (changes.canceled_composition) {
    ime_.TakeComposition();
    if (api_ && api_->input_text_utf16)
      api_->input_text_utf16(sid_, 1, nullptr, 0, 0, 0);
  }
  if (!notify_input_method || !ime_.focused || (!changes.type && !changes.bounds))
    return;
  auto* input = GetInputMethod();
  if (!input || input->GetTextInputClient() != this)
    return;
  auto weak = weak_factory_.GetWeakPtr();
  if (changes.type) {
    ++input_generation_;
    input->OnTextInputTypeChanged(this);
  }
  if (weak && changes.bounds && ime_.focused && GetInputMethod() == input &&
      input->GetTextInputClient() == this) {
    input->OnCaretBoundsChanged(this);
  }
}

void ZanRemoteInputViewWin::RequestNativeDrag() {
  views::Widget* widget = GetWidget();
  HWND root = widget ? views::HWNDForWidget(widget) : nullptr;
  if (!root || !::IsWindow(root))
    return;
  ::ReleaseCapture();
  ::SendMessageW(root, WM_SYSCOMMAND, SC_MOVE | HTCAPTION, 0);
}

bool ZanRemoteInputViewWin::CanAcceptEvent(const ui::Event& event) {
  if (views::View::CanAcceptEvent(event))
    return true;
  if (!GetCanProcessEventsWithinSubtree() || !event.IsMouseEvent())
    return false;
  const ui::MouseEvent* mouse = event.AsMouseEvent();
  constexpr int kMouseButtons = ui::EF_LEFT_MOUSE_BUTTON |
                                ui::EF_RIGHT_MOUSE_BUTTON |
                                ui::EF_MIDDLE_MOUSE_BUTTON;
  const bool is_drag_or_release =
      mouse->type() == ui::EventType::kMouseDragged ||
      mouse->type() == ui::EventType::kMouseReleased ||
      (mouse->type() == ui::EventType::kMouseMoved &&
       (mouse->flags() & kMouseButtons) != 0);
  const views::Widget* widget = GetWidget();
  const bool widget_visible =
      widget && !widget->IsClosed() && widget->IsVisible();
  return ShouldAcceptHiddenRemotePointerEvent(
      pointer_focus_.pressed.has_value(), has_dragged_, forward_shortcuts_,
      is_drag_or_release, widget_visible);
}

bool ZanRemoteInputViewWin::DoesIntersectRect(const views::View* target,
                                              const gfx::Rect& rect) const {
  if (!views::ViewTargeterDelegate::DoesIntersectRect(target, rect))
    return false;
  const gfx::Point c = rect.CenterPoint();
  if (top_resize_passthrough_dip_ > 0 && c.y() >= 0 &&
      c.y() < top_resize_passthrough_dip_) {
    if (const views::Widget* widget = GetWidget();
        widget && !widget->IsMaximized() && !widget->IsFullscreen() &&
        widget->widget_delegate() && widget->widget_delegate()->CanResize()) {
      return false;
    }
  }
  if (!api_ || !api_->hit_test)
    return true;
  return api_->hit_test(sid_, c.x(), c.y()) != 0;
}

void ZanRemoteInputViewWin::OnMouseEvent(ui::MouseEvent* event) {
  constexpr int kMouseButtons = ui::EF_LEFT_MOUSE_BUTTON |
                                ui::EF_RIGHT_MOUSE_BUTTON |
                                ui::EF_MIDDLE_MOUSE_BUTTON;
  const ui::EventType type = event->type();
  if (pointer_gesture_cb_) {
    if (type == ui::EventType::kMousePressed) {
      auto cb = pointer_gesture_cb_;
      cb.Run(event->IsOnlyLeftMouseButton());
    } else if (type == ui::EventType::kMouseReleased) {
      auto cb = pointer_gesture_cb_;
      cb.Run(false);
    }
  }
  const bool is_drag = type == ui::EventType::kMouseDragged ||
                       (type == ui::EventType::kMouseMoved &&
                        (event->flags() & kMouseButtons) != 0);
  const bool is_release = type == ui::EventType::kMouseReleased;
  const bool drawn = IsDrawn();
  const uint32_t remaining_buttons =
      is_release ? static_cast<uint32_t>((event->flags() & kMouseButtons) &
                                         ~event->changed_button_flags())
                 : 0u;
  const gfx::Rect local_bounds = GetLocalBounds();
  if (drawn && !local_bounds.IsEmpty()) {
    last_drawn_bounds_ = local_bounds;
  }
  if (type == ui::EventType::kMousePressed) {
    has_dragged_ = false;
  } else if (is_drag && pointer_focus_.pressed.has_value()) {
    has_dragged_ = true;
  }
  const gfx::Rect surface_bounds =
      !local_bounds.IsEmpty() ? local_bounds : last_drawn_bounds_;
  const bool point_inside_surface = surface_bounds.Contains(event->location());
  if (ShouldRewriteHiddenRemotePointerLocation(drawn, is_drag || is_release,
                                               point_inside_surface)) {
    event->set_location(
        gfx::Point(kHiddenRemotePointerCoord, kHiddenRemotePointerCoord));
  }
  auto weak = weak_factory_.GetWeakPtr();
  views::View::OnMouseEvent(event);
  if (!weak)
    return;
  if (is_release) {
    has_dragged_ = false;
    if (ShouldCancelRemainingButtonsOnHiddenRelease(drawn, remaining_buttons)) {
      OnMouseCaptureLost();
    }
  }
}

bool ZanRemoteInputViewWin::OnMousePressed(const ui::MouseEvent& event) {
  if (!api_ || !api_->input_pointer)
    return false;
  pointer_focus_.Begin(HasFocus());
  ++input_generation_;
  if (!forward_shortcuts_ && IsFocusable())
    RequestFocus();
  auto weak = weak_factory_.GetWeakPtr();
  api_->input_pointer(sid_, ZAN_REMOTE_WIN_POINTER_DOWN, event.x(), event.y(),
                      MapMouseButton(event), EventMods(event), NowMs());
  if (!weak)
    return true;
  wake_.Run();
  if (weak && forward_shortcuts_ && remote_ime_.active && !HasFocus())
    AcquireTemporaryFocus(/*for_ime=*/true);
  return true;
}

bool ZanRemoteInputViewWin::OnMouseDragged(const ui::MouseEvent& event) {
  if (!api_ || !api_->input_pointer)
    return false;
  if (forward_shortcuts_ && !HasFocus() && !focus_acquired_for_drag_)
    AcquireTemporaryFocus(/*for_ime=*/false);
  api_->input_pointer(sid_, ZAN_REMOTE_WIN_POINTER_MOVE, event.x(), event.y(),
                      MapMouseButton(event), EventMods(event), NowMs());
  wake_.Run();
  return true;
}

void ZanRemoteInputViewWin::OnMouseReleased(const ui::MouseEvent& event) {
  if (!api_ || !api_->input_pointer)
    return;
  auto weak = weak_factory_.GetWeakPtr();
  api_->input_pointer(sid_, ZAN_REMOTE_WIN_POINTER_UP, event.x(), event.y(),
                      MapMouseButton(event), EventMods(event), NowMs());
  if (!weak)
    return;
  pointer_focus_.pressed.reset();
  wake_.Run();
  if (weak && focus_acquired_for_drag_) {
    focus_acquired_for_drag_ = false;
    ReleaseTemporaryFocus();
  }
}

void ZanRemoteInputViewWin::OnMouseMoved(const ui::MouseEvent& event) {
  if (!api_ || !api_->input_pointer)
    return;
  api_->input_pointer(sid_, ZAN_REMOTE_WIN_POINTER_MOVE, event.x(), event.y(),
                      0, EventMods(event), NowMs());
  wake_.Run();
}

void ZanRemoteInputViewWin::OnMouseExited(const ui::MouseEvent& event) {
  if (!api_ || !api_->input_pointer)
    return;
  api_->input_pointer(sid_, ZAN_REMOTE_WIN_POINTER_LEAVE, -1, -1, 0,
                      EventMods(event), NowMs());
  wake_.Run();
}

void ZanRemoteInputViewWin::OnMouseCaptureLost() {
  auto weak = weak_factory_.GetWeakPtr();
  if (pointer_gesture_cb_) {
    auto cb = pointer_gesture_cb_;
    cb.Run(false);
    if (!weak)
      return;
  }
  pointer_focus_.pressed.reset();
  if (api_ &&
      api_->struct_size >=
          offsetof(ZanRemoteWinApi, input_capture_lost) +
              sizeof(api_->input_capture_lost) &&
      api_->input_capture_lost) {
    api_->input_capture_lost(sid_);
    if (!weak)
      return;
    wake_.Run();
  }
  if (weak && focus_acquired_for_drag_) {
    focus_acquired_for_drag_ = false;
    ReleaseTemporaryFocus();
  }
}

bool ZanRemoteInputViewWin::OnMouseWheel(const ui::MouseWheelEvent& event) {
  if (!api_ || !api_->input_wheel)
    return false;
  UINT scroll_lines = 3;
  ::SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &scroll_lines, 0);
  const InvarWheelParams w = TranslateWheelEventToInvar(
      event.x_offset(), event.y_offset(), event.IsShiftDown(),
      event.IsControlDown(), event.IsAltDown(),
      static_cast<uint32_t>(scroll_lines));
  api_->input_wheel(sid_, event.x(), event.y(), w.dx, w.dy, /*phase=*/4,
                    EventMods(event), NowMs());
  wake_.Run();
  return true;
}

ui::Cursor ZanRemoteInputViewWin::GetCursor(const ui::MouseEvent&) {
  return ui::Cursor(MapRemoteCursor(cursor_kind_));
}

void ZanRemoteInputViewWin::VisibilityChanged(views::View* starting_from,
                                              bool is_visible) {
  views::View::VisibilityChanged(starting_from, is_visible);
  if (IsDrawn())
    return;
  if (!pointer_focus_.pressed.has_value()) {
    has_dragged_ = false;
    return;
  }
  const views::Widget* widget = GetWidget();
  const bool widget_visible =
      widget && !widget->IsClosed() && widget->IsVisible();
  switch (DecideHiddenRemotePointerAction(
      /*has_active_press=*/true, has_dragged_, forward_shortcuts_,
      widget_visible)) {
    case HiddenRemotePointerAction::kContinueHiddenGesture:
      base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
          FROM_HERE,
          base::BindOnce(&ZanRemoteInputViewWin::SyncHiddenPointerAfterCollapse,
                         weak_factory_.GetWeakPtr()),
          base::Milliseconds(kHiddenRemotePointerSyncDelayMs));
      break;
    case HiddenRemotePointerAction::kCancelCapture:
      has_dragged_ = false;
      OnMouseCaptureLost();
      break;
    case HiddenRemotePointerAction::kNone:
      break;
  }
}

void ZanRemoteInputViewWin::SyncHiddenPointerAfterCollapse() {
  const views::Widget* widget = GetWidget();
  const bool widget_visible =
      widget && !widget->IsClosed() && widget->IsVisible();
  if (IsDrawn() ||
      DecideHiddenRemotePointerAction(pointer_focus_.pressed.has_value(),
                                      has_dragged_, forward_shortcuts_,
                                      widget_visible) !=
          HiddenRemotePointerAction::kContinueHiddenGesture ||
      !api_ || !api_->input_pointer) {
    return;
  }
  api_->input_pointer(sid_, ZAN_REMOTE_WIN_POINTER_MOVE,
                      kHiddenRemotePointerCoord, kHiddenRemotePointerCoord, 0,
                      0, NowMs());
  wake_.Run();
}

void ZanRemoteInputViewWin::OnFocus() {
  views::View::OnFocus();
  if (ime_.focused || !api_ || !api_->input_focus)
    return;
  auto weak = weak_factory_.GetWeakPtr();
  ime_.focused = true;
  api_->input_focus(sid_, 1);
  if (!weak || !ime_.focused)
    return;
  if (auto* input = GetInputMethod())
    input->SetFocusedTextInputClient(this);
  if (!weak || !ime_.focused)
    return;
  ApplyRemoteImeState(/*notify_input_method=*/true);
  if (weak)
    wake_.Run();
}

void ZanRemoteInputViewWin::OnBlur() {
  auto weak = weak_factory_.GetWeakPtr();
  if (pointer_gesture_cb_) {
    auto cb = pointer_gesture_cb_;
    cb.Run(false);
    if (!weak)
      return;
  }
  focus_acquired_for_ime_ = false;
  focus_acquired_for_drag_ = false;
  pending_ime_focus_on_activate_ = false;
  pre_temp_focus_view_.SetView(nullptr);
  const bool was_focused = ime_.focused;
  EndInput();
  views::View::OnBlur();
  if (was_focused && blur_) {
    auto cb = blur_;
    cb.Run();
  }
}

void ZanRemoteInputViewWin::AddedToWidget() {
  views::View::AddedToWidget();
  widget_observation_.Reset();
  if (views::Widget* w = GetWidget())
    widget_observation_.Observe(w);
}

void ZanRemoteInputViewWin::RemovedFromWidget() {
  widget_observation_.Reset();
  views::View::RemovedFromWidget();
  if (pointer_focus_.pressed.has_value()) {
    has_dragged_ = false;
    OnMouseCaptureLost();
  }
}

void ZanRemoteInputViewWin::OnWidgetActivationChanged(views::Widget*,
                                                      bool active) {
  if (active && pending_ime_focus_on_activate_) {
    pending_ime_focus_on_activate_ = false;
    if (forward_shortcuts_ && remote_ime_.active && !HasFocus())
      AcquireTemporaryFocus(/*for_ime=*/true);
  }
}

void ZanRemoteInputViewWin::OnWidgetVisibilityChanged(views::Widget*,
                                                      bool visible) {
  if (!visible && pointer_focus_.pressed.has_value()) {
    has_dragged_ = false;
    OnMouseCaptureLost();
  }
}

void ZanRemoteInputViewWin::OnWidgetDestroying(views::Widget*) {
  widget_observation_.Reset();
  if (pointer_focus_.pressed.has_value()) {
    has_dragged_ = false;
    OnMouseCaptureLost();
  }
}

bool ZanRemoteInputViewWin::HandleAccessibleAction(
    const ui::AXActionData& action_data) {
  if (action_data.action == ax::mojom::Action::kFocus) {
    if (IsFocusable()) RequestFocus();
    return true;
  }
  // Never delegate to views::View::HandleAccessibleAction, which synthesizes a
  // center mouse click into OnMousePressed/input_pointer on kDoDefault.
  return false;
}

bool ZanRemoteInputViewWin::SkipDefaultKeyEventProcessing(const ui::KeyEvent& event) {
  if (!ime_.focused) {
    return false;
  }
  if (zan::IsShortcutRecordingActive()) {
    return true;
  }
  if (forward_shortcuts_ && !popup_target_ && !event.IsUnicodeKeyCode()) {
    const auto custom = zan::ResolveCustomShortcutKeyEvent(
        static_cast<int>(event.key_code()), event.IsShiftDown(),
        event.IsControlDown(), event.IsAltDown(), /*cmd=*/false);
    if (custom.kind == zan::CustomShortcutResolutionKind::kExecute) {
      return false;
    }
    if (custom.kind == zan::CustomShortcutResolutionKind::kSuppress) {
      return true;
    }
  }
  return event.IsUnicodeKeyCode() ||
         KeyForEvent(event).SkipDefault(ime_.active, HasCompositionText(),
                                        event.IsAltGrDown());
}

void ZanRemoteInputViewWin::OnKeyEvent(ui::KeyEvent* event) {
  if (!ime_.focused || !api_ || !api_->input_key || event->is_char() ||
      event->IsUnicodeKeyCode()) {
    return;
  }
  const auto vk = static_cast<unsigned>(event->key_code());
  if (vk == 0u || vk > 0xFEu)
    return;
  const bool up = event->type() == ui::EventType::kKeyReleased;
  const int mods = EventMods(*event);
  if (!up && (forward_shortcuts_ || popup_target_) &&
      !zan::IsShortcutRecordingActive()) {
    const auto custom = zan::ResolveCustomShortcutKeyEvent(
        static_cast<int>(vk), event->IsShiftDown(), event->IsControlDown(),
        event->IsAltDown(), /*cmd=*/false);
    if (custom.kind == zan::CustomShortcutResolutionKind::kExecute) {
      if (popup_target_) {
        HWND target = static_cast<HWND>(popup_target_.Run());
        if (target && ::IsWindow(target))
          ::SendMessageW(target, WM_KEYDOWN, vk, 0);
        event->SetHandled();
      } else if (views::FocusManager* fm = GetFocusManager()) {
        if (fm->ProcessAccelerator(ui::Accelerator(*event))) {
          event->SetHandled();
        }
      }
      return;
    }
    if (custom.kind == zan::CustomShortcutResolutionKind::kSuppress) {
      return;
    }
    if (ShouldForwardChildHwndKeyToParent(vk, event->IsControlDown(),
                                          event->IsAltDown(),
                                          event->IsShiftDown(), false)) {
      if (popup_target_) {
        HWND target = static_cast<HWND>(popup_target_.Run());
        if (target && ::IsWindow(target))
          ::SendMessageW(target, WM_KEYDOWN, vk, 0);
        event->SetHandled();
      }
      return;
    }
  }
  const TextureKey key = KeyForEvent(*event);
  using R = TextureKeyRoute;
  int code = key.code;
  if (up && key.route != R::kModifier) {
    code = std::exchange(ime_.held[vk], 0);
    if (!code)
      return;
  } else if (key.route == R::kBrowser || key.route == R::kIgnore ||
             key.route == R::kCharacter) {
    if (key.route == R::kCharacter && HasCompositionText())
      event->SetHandled();
    return;
  } else if (key.route == R::kPaste) {
    event->SetHandled();
    if (auto* clipboard = ui::Clipboard::GetForCurrentThread()) {
      clipboard->ReadText(
          ui::ClipboardBuffer::kCopyPaste, std::nullopt,
          base::BindOnce(&ZanRemoteInputViewWin::PasteText,
                         weak_factory_.GetWeakPtr(), input_generation_));
    }
    return;
  }
  if (!up)
    ime_.held[vk] = code;
  if (api_->input_key(sid_, up ? 0 : 1, code,
                      up ? mods : key.InjectionMods(mods), NowMs())) {
    event->SetHandled();
  }
  wake_.Run();
}

base::WeakPtr<ui::TextInputClient> ZanRemoteInputViewWin::AsWeakPtr() {
  return weak_factory_.GetWeakPtr();
}

void ZanRemoteInputViewWin::SetCompositionText(const ui::CompositionText& c) {
  if (!ime_.AllowsImeComposition() || c.text.size() > INT_MAX)
    return;
  const auto sel = ime_.Mark(c.text, c.selection.start(), c.selection.end());
  composition_selection_ = gfx::Range(sel.start, sel.start + sel.length);
  SendText(1, c.text, sel.start, sel.length);
}

size_t ZanRemoteInputViewWin::ConfirmCompositionText(bool) {
  auto text = ime_.TakeComposition();
  if (!text.empty())
    SendText(0, text);
  return text.size();
}

void ZanRemoteInputViewWin::ClearCompositionText() {
  if (!ime_.TakeComposition().empty())
    SendText(1, {});
}

void ZanRemoteInputViewWin::InsertText(const std::u16string& text,
                                       InsertTextCursorBehavior) {
  if (!ime_.active)
    return;
  if (text.empty()) {
    ClearCompositionText();
    return;
  }
  ime_.TakeComposition();
  SendText(0, text);
}

void ZanRemoteInputViewWin::InsertChar(const ui::KeyEvent& event) {
  if (!ShouldInsertTextureChar(event.IsAltDown(), event.IsControlDown(),
                               event.IsCommandDown(), event.IsAltGrDown())) {
    return;
  }
  auto text = ime_.Character(event.GetCharacter());
  if (!text.empty())
    InsertText(text, InsertTextCursorBehavior::kMoveCursorAfterText);
}

gfx::Rect ZanRemoteInputViewWin::GetCaretBounds() const {
  const auto& r = ime_.caret;
  return gfx::Rect(r.x, r.y, r.w, r.h);
}

bool ZanRemoteInputViewWin::GetCompositionCharacterBounds(size_t index,
                                                          gfx::Rect* rect) const {
  if (!ime_.HasCompositionAnchor(index))
    return false;
  *rect = GetCaretBounds();
  rect->set_width(0);
  return true;
}

bool ZanRemoteInputViewWin::GetTextRange(gfx::Range* range) const {
  if (!ime_.active)
    return false;
  *range = gfx::Range(0, ime_.marked.size());
  return true;
}

bool ZanRemoteInputViewWin::GetCompositionTextRange(gfx::Range* range) const {
  return HasCompositionText() && GetTextRange(range);
}

bool ZanRemoteInputViewWin::GetEditableSelectionRange(gfx::Range* range) const {
  if (!ime_.active)
    return false;
  *range = HasCompositionText() ? composition_selection_ : gfx::Range(0);
  return true;
}

bool ZanRemoteInputViewWin::GetTextFromRange(const gfx::Range& range,
                                             std::u16string* text) const {
  gfx::Range available;
  if (!GetTextRange(&available) || !range.IsBoundedBy(available))
    return false;
  *text = ime_.marked.substr(range.GetMin(), range.length());
  return true;
}

void ZanRemoteInputViewWin::GetActiveTextInputControlLayoutBounds(
    std::optional<gfx::Rect>* control,
    std::optional<gfx::Rect>* selection) {
  control->reset();
  selection->reset();
  if (ime_.active) {
    *control = GetBoundsInScreen();
    *selection = GetCaretBounds();
  }
}

void ZanRemoteInputViewWin::EndInput() {
  if (!ime_.focused)
    return;
  ++input_generation_;
  ime_.Detach(GetInputMethod(), this);
  if (api_ && api_->input_focus) {
    api_->input_focus(sid_, 0);
    wake_.Run();
  }
}

TextureKey ZanRemoteInputViewWin::KeyForEvent(const ui::KeyEvent& event) const {
  const auto vk = static_cast<unsigned>(event.key_code());
  if (vk >= ime_.held.size() || event.is_char())
    return {TextureKeyRoute::kIgnore};
  return RouteTextureKey(vk, EventMods(event), ime_.active,
                         HasCompositionText(), event.IsAltGrDown(),
                         ::MapVirtualKeyW(vk, MAPVK_VK_TO_CHAR) & 0x7fff,
                         zan::IsShortcutRecordingActive());
}

void ZanRemoteInputViewWin::SendText(int kind, const std::u16string& text,
                                     int start, int length) {
  if (!ime_.focused || !api_ || !api_->input_text_utf16)
    return;
  api_->input_text_utf16(sid_, kind,
                         reinterpret_cast<const uint16_t*>(text.data()),
                         text.size(), start, length);
  wake_.Run();
}

void ZanRemoteInputViewWin::PasteText(uint64_t generation, std::u16string text) {
  if (generation != input_generation_ || !ime_.focused || text.empty())
    return;
  SendText(8, NormalizeTexturePaste(std::move(text)));
}

BEGIN_METADATA(ZanRemoteInputViewWin)
END_METADATA

}  // namespace zan
