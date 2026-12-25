#ifndef CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_AX_TREE_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_AX_TREE_H_

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace zan {

// INFRA-WORKAROUND(invar): Invar's Windows remote host (`remote_win.cpp`) emits
// raw `ivr_ax_tree` UTF-8 wire lines via `set_ax_tree` without exposing a C
// parser/action-JSON header; keep this parser until Invar exports a reusable C
// a11y wire codec in `packages/host_remote/native`.
inline constexpr char kWinRemoteAxSurfaceClassName[] = "ZanRemoteInputViewWin";

enum class RemoteAxRole {
  kGeneric = 0,
  kStaticText,
  kGroup,
  kButton,
  kLink,
  kCheckBox,
  kSwitch,
  kRadioButton,
  kRadioGroup,
  kSlider,
  kProgressBar,
  kMeter,
  kTab,
  kTabList,
  kTabPanel,
  kDialog,
  kAlertDialog,
  kTooltip,
  kMenu,
  kMenuBar,
  kMenuItem,
  kMenuItemCheckBox,
  kMenuItemRadio,
  kListBox,
  kListBoxOption,
  kComboBox,
  kToolbar,
  kSplitter,
  kImage,
  kTextField,
  kStatus,
  kRegion,
  kNavigation,
  kForm,
  kHeading,
  kScrollView,
  kTable,
  kRow,
  kColumnHeader,
  kCell,
  kList,
  kListItem,
  kAlert,
  kTimer,
  kTree,
  kTreeItem,
  kGrid,
  kRowHeader,
};

inline RemoteAxRole MapRemoteAxRole(std::string_view role) {
  if (role == "Text") return RemoteAxRole::kStaticText;
  if (role == "Group") return RemoteAxRole::kGroup;
  if (role == "Button") return RemoteAxRole::kButton;
  if (role == "Link") return RemoteAxRole::kLink;
  if (role == "Checkbox") return RemoteAxRole::kCheckBox;
  if (role == "Switch") return RemoteAxRole::kSwitch;
  if (role == "Radio") return RemoteAxRole::kRadioButton;
  if (role == "RadioGroup") return RemoteAxRole::kRadioGroup;
  if (role == "Slider") return RemoteAxRole::kSlider;
  if (role == "ProgressBar") return RemoteAxRole::kProgressBar;
  if (role == "Meter") return RemoteAxRole::kMeter;
  if (role == "Tab") return RemoteAxRole::kTab;
  if (role == "TabList") return RemoteAxRole::kTabList;
  if (role == "TabPanel") return RemoteAxRole::kTabPanel;
  if (role == "Dialog") return RemoteAxRole::kDialog;
  if (role == "AlertDialog") return RemoteAxRole::kAlertDialog;
  if (role == "Tooltip") return RemoteAxRole::kTooltip;
  if (role == "Menu") return RemoteAxRole::kMenu;
  if (role == "MenuBar") return RemoteAxRole::kMenuBar;
  if (role == "MenuItem") return RemoteAxRole::kMenuItem;
  if (role == "MenuItemCheckbox") return RemoteAxRole::kMenuItemCheckBox;
  if (role == "MenuItemRadio") return RemoteAxRole::kMenuItemRadio;
  if (role == "Listbox") return RemoteAxRole::kListBox;
  if (role == "Option") return RemoteAxRole::kListBoxOption;
  if (role == "Combobox") return RemoteAxRole::kComboBox;
  if (role == "Toolbar") return RemoteAxRole::kToolbar;
  if (role == "Separator") return RemoteAxRole::kSplitter;
  if (role == "Image") return RemoteAxRole::kImage;
  if (role == "TextField") return RemoteAxRole::kTextField;
  if (role == "Status") return RemoteAxRole::kStatus;
  if (role == "Region") return RemoteAxRole::kRegion;
  if (role == "Navigation") return RemoteAxRole::kNavigation;
  if (role == "Form") return RemoteAxRole::kForm;
  if (role == "Heading") return RemoteAxRole::kHeading;
  if (role == "ScrollArea") return RemoteAxRole::kScrollView;
  if (role == "Table") return RemoteAxRole::kTable;
  if (role == "Row") return RemoteAxRole::kRow;
  if (role == "ColumnHeader") return RemoteAxRole::kColumnHeader;
  if (role == "Cell") return RemoteAxRole::kCell;
  if (role == "List") return RemoteAxRole::kList;
  if (role == "ListItem") return RemoteAxRole::kListItem;
  if (role == "Alert") return RemoteAxRole::kAlert;
  if (role == "Timer") return RemoteAxRole::kTimer;
  if (role == "Tree") return RemoteAxRole::kTree;
  if (role == "TreeItem") return RemoteAxRole::kTreeItem;
  if (role == "Grid") return RemoteAxRole::kGrid;
  if (role == "GridCell") return RemoteAxRole::kCell;
  if (role == "RowHeader") return RemoteAxRole::kRowHeader;
  return RemoteAxRole::kGeneric;
}

struct RemoteAxNode {
  int32_t id = 0;
  int32_t parent = 0;
  int32_t widget = 0;
  int32_t controls = 0;
  int32_t active_descendant = 0;
  std::string role;
  std::string flags;
  std::string label;
  std::string value;
  std::string description;
  std::string actions;
  std::string role_description;
  std::string current;
  std::string haspopup;
  double x = 0.0;
  double y = 0.0;
  double w = 0.0;
  double h = 0.0;
  bool has_clip = false;
  double clip_x = 0.0;
  double clip_y = 0.0;
  double clip_w = 0.0;
  double clip_h = 0.0;
  bool has_range = false;
  double low = 0.0;
  double at = 0.0;
  double high = 0.0;
  std::vector<int32_t> kids;

  bool HasFlag(char flag) const { return flags.find(flag) != std::string::npos; }
  bool HasAction(char action) const {
    return actions.find(action) != std::string::npos;
  }
};

struct RemoteAxResolvedBounds {
  double x = 0.0;
  double y = 0.0;
  double w = 0.0;
  double h = 0.0;
  bool offscreen = true;
};

class RemoteAxTree {
 public:
  bool ApplyWireUpdate(std::string_view wire) {
    bool head = false;
    bool full = false;
    int32_t focus = 0;
    std::vector<RemoteAxNode> told;

    size_t pos = 0;
    while (pos < wire.size()) {
      size_t end = wire.find('\n', pos);
      if (end == std::string_view::npos) end = wire.size();
      std::string_view line = wire.substr(pos, end - pos);
      pos = end < wire.size() ? end + 1 : wire.size();
      if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
      auto fields = SplitFields(line);
      if (!head) {
        if (fields.size() < 3 || fields[0] != "T") return false;
        head = true;
        full = fields[1] == "1";
        focus = ParseInt(fields[2]);
        continue;
      }
      if (fields.size() < 17 || fields[0] != "N") continue;
      RemoteAxNode n;
      n.id = ParseInt(fields[1]);
      n.role = std::string(fields[2]);
      n.flags = std::string(fields[3]);
      n.x = ParseDouble(fields[4]);
      n.y = ParseDouble(fields[5]);
      n.w = ParseDouble(fields[6]);
      n.h = ParseDouble(fields[7]);
      n.label = Unescape(fields[8]);
      n.value = Unescape(fields[9]);
      n.description = Unescape(fields[10]);
      n.has_range = !fields[12].empty();
      n.low = ParseDouble(fields[11]);
      n.at = ParseDouble(fields[12]);
      n.high = ParseDouble(fields[13]);
      n.actions = std::string(fields[14]);
      n.widget = ParseInt(fields[15]);
      ParseIntCsv(fields[16], n.kids);
      if (fields.size() > 17 && !fields[17].empty()) n.controls = ParseInt(fields[17]);
      if (fields.size() > 18 && !fields[18].empty())
        n.active_descendant = ParseInt(fields[18]);
      if (fields.size() > 19 && !fields[19].empty()) {
        double vals[4] = {0.0, 0.0, 0.0, 0.0};
        const int vi = ParseDoubleCsv4(fields[19], vals);
        n.has_clip = true;
        if (vi == 4 && std::isfinite(vals[0]) && std::isfinite(vals[1]) &&
            std::isfinite(vals[2]) && std::isfinite(vals[3]) &&
            vals[2] >= 0.0 && vals[3] >= 0.0) {
          n.clip_x = vals[0];
          n.clip_y = vals[1];
          n.clip_w = vals[2];
          n.clip_h = vals[3];
        }
      }
      if (fields.size() > 20) n.role_description = Unescape(fields[20]);
      if (fields.size() > 21) n.current = std::string(fields[21]);
      if (fields.size() > 22) n.haspopup = std::string(fields[22]);
      told.push_back(std::move(n));
    }
    if (!head) return false;

    if (full) nodes_.clear();
    std::unordered_set<int32_t> held;
    std::vector<int32_t> let_go;
    for (RemoteAxNode& n : told) {
      for (int32_t k : n.kids) held.insert(k);
      auto it = nodes_.find(n.id);
      if (it != nodes_.end()) {
        n.parent = it->second.parent;
        for (int32_t old_k : it->second.kids) {
          if (std::find(n.kids.begin(), n.kids.end(), old_k) == n.kids.end())
            let_go.push_back(old_k);
        }
      }
      nodes_[n.id] = std::move(n);
    }
    for (const auto& kv : nodes_) {
      for (int32_t k : kv.second.kids) {
        auto c = nodes_.find(k);
        if (c != nodes_.end()) c->second.parent = kv.first;
      }
    }
    std::unordered_set<int32_t> pruned;
    while (!let_go.empty()) {
      const int32_t k = let_go.back();
      let_go.pop_back();
      if (held.count(k) || !pruned.insert(k).second) continue;
      auto it = nodes_.find(k);
      if (it == nodes_.end()) continue;
      let_go.insert(let_go.end(), it->second.kids.begin(), it->second.kids.end());
      nodes_.erase(it);
    }
    focused_id_ = focus;
    return true;
  }

  void Clear() {
    nodes_.clear();
    focused_id_ = 0;
  }

  bool empty() const { return nodes_.empty(); }
  size_t size() const { return nodes_.size(); }
  int32_t focused_id() const { return focused_id_; }

  const RemoteAxNode* Find(int32_t id) const {
    auto it = nodes_.find(id);
    return it == nodes_.end() ? nullptr : &it->second;
  }

  int32_t EffectiveFocusId() const {
    if (!focused_id_) return 0;
    const RemoteAxNode* f = Find(focused_id_);
    if (!f) return 0;
    if (f->active_descendant > 0 && Find(f->active_descendant))
      return f->active_descendant;
    return focused_id_;
  }

  std::vector<int32_t> ShownChildren(int32_t id) const {
    std::vector<int32_t> out;
    std::unordered_set<int32_t> visiting;
    CollectShownChildren(id, 0, visiting, out);
    return out;
  }

  RemoteAxResolvedBounds ResolveBounds(int32_t id) const {
    RemoteAxResolvedBounds out;
    const RemoteAxNode* n = Find(id);
    if (!n) return out;
    out.w = n->w;
    out.h = n->h;

    std::vector<const RemoteAxNode*> chain;
    std::unordered_set<int32_t> seen;
    const RemoteAxNode* cur = n;
    while (cur && chain.size() < nodes_.size() && seen.insert(cur->id).second) {
      chain.push_back(cur);
      if (cur->id == 0) break;
      cur = Find(cur->parent);
    }
    const bool rooted = !Find(0) || (!chain.empty() && chain.back()->id == 0);

    double ox = 0.0;
    double oy = 0.0;
    bool has_clip = false;
    bool clipped_empty = !rooted || !(n->w > 0.0 && n->h > 0.0);
    double cx0 = 0.0, cy0 = 0.0, cx1 = 0.0, cy1 = 0.0;
    for (size_t i = chain.size(); i-- > 0;) {
      const RemoteAxNode* p = chain[i];
      const double px = p->id ? ox + p->x : 0.0;
      const double py = p->id ? oy + p->y : 0.0;
      if (!clipped_empty) {
        if (p->id == 0) {
          if (!IntersectClip(has_clip, cx0, cy0, cx1, cy1, 0.0, 0.0, p->w, p->h))
            clipped_empty = true;
        }
        if (!clipped_empty && p->has_clip) {
          if (!IntersectClip(has_clip, cx0, cy0, cx1, cy1, p->clip_x, p->clip_y,
                             p->clip_x + p->clip_w, p->clip_y + p->clip_h)) {
            clipped_empty = true;
          }
        } else if (!clipped_empty && p->id != 0 && p->role == "ScrollArea" &&
                   !p->HasFlag('v')) {
          if (!IntersectClip(has_clip, cx0, cy0, cx1, cy1, px, py, px + p->w,
                             py + p->h)) {
            clipped_empty = true;
          }
        }
      }
      ox = px;
      oy = py;
    }
    out.x = ox;
    out.y = oy;
    if (!clipped_empty) {
      clipped_empty = !IntersectClip(has_clip, cx0, cy0, cx1, cy1, ox, oy,
                                     ox + n->w, oy + n->h);
    }
    out.offscreen = clipped_empty;
    return out;
  }

  static char ActionCharForVerb(std::string_view verb) {
    if (verb == "activate") return 'a';
    if (verb == "focus") return 'f';
    if (verb == "set_text") return 't';
    if (verb == "expand") return 'e';
    if (verb == "collapse") return 'c';
    if (verb == "increment") return 'i';
    if (verb == "decrement") return 'd';
    if (verb == "dismiss") return 'x';
    return '\0';
  }

  static std::string FormatActionJson(
      int32_t sid,
      int32_t widget,
      std::string_view verb,
      std::optional<std::string_view> text = std::nullopt) {
    if (widget == 0 || verb.empty()) return {};
    std::string out = "{\"id\":";
    out += std::to_string(widget);
    out += ",\"action\":\"";
    AppendJsonEscaped(out, verb);
    out += "\"";
    if (sid > 0) {
      out += ",\"wid\":";
      out += std::to_string(sid);
    }
    if (text.has_value()) {
      out += ",\"text\":\"";
      AppendJsonEscaped(out, *text);
      out += "\"";
    }
    out += "}";
    return out;
  }

 private:
  static std::vector<std::string_view> SplitFields(std::string_view line) {
    std::vector<std::string_view> out;
    size_t start = 0;
    while (start <= line.size()) {
      size_t sep = line.find('\x1f', start);
      if (sep == std::string_view::npos) {
        out.push_back(line.substr(start));
        break;
      }
      out.push_back(line.substr(start, sep - start));
      start = sep + 1;
    }
    return out;
  }

  static int32_t ParseInt(std::string_view s) {
    if (s.empty()) return 0;
    std::string tmp(s);
    return static_cast<int32_t>(std::strtol(tmp.c_str(), nullptr, 10));
  }

  static double ParseDouble(std::string_view s) {
    if (s.empty()) return 0.0;
    std::string tmp(s);
    const double v = std::strtod(tmp.c_str(), nullptr);
    return std::isfinite(v) ? v : 0.0;
  }

  static void ParseIntCsv(std::string_view s, std::vector<int32_t>& out) {
    size_t pos = 0;
    while (pos < s.size()) {
      size_t comma = s.find(',', pos);
      if (comma == std::string_view::npos) comma = s.size();
      if (comma > pos) out.push_back(ParseInt(s.substr(pos, comma - pos)));
      pos = comma < s.size() ? comma + 1 : s.size();
    }
  }

  static int ParseDoubleCsv4(std::string_view s, double vals[4]) {
    int count = 0;
    size_t pos = 0;
    while (pos < s.size() && count < 4) {
      size_t comma = s.find(',', pos);
      if (comma == std::string_view::npos) comma = s.size();
      vals[count++] = ParseDouble(s.substr(pos, comma - pos));
      pos = comma < s.size() ? comma + 1 : s.size();
    }
    return count;
  }

  static std::string Unescape(std::string_view s) {
    if (s.find('\\') == std::string_view::npos) return std::string(s);
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
      if (s[i] == '\\' && i + 1 < s.size()) {
        const char nxt = s[i + 1];
        if (nxt == '\\') {
          out.push_back('\\');
          ++i;
          continue;
        }
        if (nxt == 'n') {
          out.push_back('\n');
          ++i;
          continue;
        }
        if (nxt == 'r') {
          out.push_back('\r');
          ++i;
          continue;
        }
        if (nxt == 'u' && i + 5 < s.size() && s[i + 2] == '0' &&
            s[i + 3] == '0' && s[i + 4] == '1' &&
            (s[i + 5] == 'f' || s[i + 5] == 'F')) {
          out.push_back('\x1f');
          i += 5;
          continue;
        }
      }
      out.push_back(s[i]);
    }
    return out;
  }

  static void AppendJsonEscaped(std::string& out, std::string_view s) {
    for (unsigned char c : s) {
      switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
          if (c < 0x20) {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "%c%c%04x", '\\', 'u',
                          static_cast<unsigned>(c));
            out += buf;
          } else {
            out.push_back(static_cast<char>(c));
          }
      }
    }
  }

  static bool IntersectClip(bool& has_clip,
                            double& cx0,
                            double& cy0,
                            double& cx1,
                            double& cy1,
                            double rx0,
                            double ry0,
                            double rx1,
                            double ry1) {
    if (!(rx1 > rx0 && ry1 > ry0)) return false;
    if (has_clip) {
      cx0 = (std::max)(cx0, rx0);
      cy0 = (std::max)(cy0, ry0);
      cx1 = (std::min)(cx1, rx1);
      cy1 = (std::min)(cy1, ry1);
    } else {
      has_clip = true;
      cx0 = rx0;
      cy0 = ry0;
      cx1 = rx1;
      cy1 = ry1;
    }
    return cx1 > cx0 && cy1 > cy0;
  }

  void CollectShownChildren(int32_t id,
                            size_t depth,
                            std::unordered_set<int32_t>& visiting,
                            std::vector<int32_t>& out) const {
    if (depth >= 64 || depth >= nodes_.size() || !visiting.insert(id).second) return;
    const RemoteAxNode* n = Find(id);
    if (!n) {
      visiting.erase(id);
      return;
    }
    for (int32_t k : n->kids) {
      const RemoteAxNode* c = Find(k);
      if (!c) continue;
      if (c->HasFlag('v')) {
        CollectShownChildren(k, depth + 1, visiting, out);
      } else {
        out.push_back(k);
      }
    }
    visiting.erase(id);
  }

  std::unordered_map<int32_t, RemoteAxNode> nodes_;
  int32_t focused_id_ = 0;
};

// Whether a Windows remote surface's AX tree can be pushed immediately to its
// ZanRemoteInputViewWin, or must be deferred while the surface is unbound,
// rebinding (`NeedsBind()`), or parked.
inline bool CanSyncRemoteAxTreeNow(bool has_surface,
                                   bool needs_bind,
                                   bool parked) {
  return has_surface && !needs_bind && !parked;
}

struct RemoteAxExistingChild {
  int32_t id = 0;
  bool matches_shape = false;
};

struct RemoteAxChildMove {
  int32_t id = 0;
  size_t to_index = 0;
};

struct RemoteAxChildInsert {
  int32_t id = 0;
  size_t at_index = 0;
};

struct RemoteAxChildDiffPlan {
  // Indices in `current` to remove, in descending index order.
  std::vector<size_t> remove_indices;
  // Minimal moves among surviving children (applied after removals, before
  // inserts). Each `to_index` uses AXVirtualView::ReorderChildView semantics:
  // erase from current index, then insert at `to_index`.
  std::vector<RemoteAxChildMove> moves;
  // New children to insert (applied after moves), in ascending `at_index` order.
  std::vector<RemoteAxChildInsert> inserts;
};

inline RemoteAxChildDiffPlan PlanRemoteAxChildDiff(
    const std::vector<RemoteAxExistingChild>& current,
    const std::vector<int32_t>& desired) {
  RemoteAxChildDiffPlan plan;
  std::unordered_map<int32_t, size_t> desired_pos;
  desired_pos.reserve(desired.size());
  for (size_t i = 0; i < desired.size(); ++i) {
    desired_pos.emplace(desired[i], i);
  }

  std::unordered_set<int32_t> kept_ids;
  kept_ids.reserve(current.size());
  std::vector<int32_t> live;
  live.reserve(current.size());
  std::vector<size_t> live_ranks;
  live_ranks.reserve(current.size());

  for (size_t i = 0; i < current.size(); ++i) {
    const auto& entry = current[i];
    auto it = desired_pos.find(entry.id);
    if (it != desired_pos.end() && entry.matches_shape &&
        kept_ids.insert(entry.id).second) {
      live.push_back(entry.id);
      live_ranks.push_back(it->second);
    } else {
      plan.remove_indices.push_back(i);
    }
  }
  std::reverse(plan.remove_indices.begin(), plan.remove_indices.end());

  const size_t m = live.size();
  if (m > 1) {
    // Longest Increasing Subsequence (LIS) of `live_ranks` identifies the
    // largest subset of surviving siblings that can stay in place untouched.
    std::vector<size_t> tail_indices;
    tail_indices.reserve(m);
    std::vector<size_t> prev_index(m, m);
    for (size_t i = 0; i < m; ++i) {
      size_t lo = 0;
      size_t hi = tail_indices.size();
      while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (live_ranks[tail_indices[mid]] < live_ranks[i]) {
          lo = mid + 1;
        } else {
          hi = mid;
        }
      }
      if (lo > 0) prev_index[i] = tail_indices[lo - 1];
      if (lo == tail_indices.size()) {
        tail_indices.push_back(i);
      } else {
        tail_indices[lo] = i;
      }
    }
    std::unordered_set<int32_t> in_lis;
    in_lis.reserve(tail_indices.size());
    for (size_t idx = tail_indices.back(); idx < m; idx = prev_index[idx]) {
      in_lis.insert(live[idx]);
      if (prev_index[idx] == m) break;
    }

    if (in_lis.size() < m) {
      std::vector<int32_t> sorted_survivors;
      sorted_survivors.reserve(m);
      for (int32_t id : desired) {
        if (kept_ids.count(id)) sorted_survivors.push_back(id);
      }
      for (size_t r = sorted_survivors.size(); r-- > 0;) {
        const int32_t id = sorted_survivors[r];
        if (in_lis.count(id)) continue;
        size_t cur = 0;
        while (cur < live.size() && live[cur] != id) ++cur;
        if (cur >= live.size()) continue;
        size_t target = 0;
        if (r + 1 == sorted_survivors.size()) {
          target = live.size() - 1;
        } else {
          const int32_t next_id = sorted_survivors[r + 1];
          size_t next_pos = 0;
          while (next_pos < live.size() && live[next_pos] != next_id) {
            ++next_pos;
          }
          target = cur < next_pos ? next_pos - 1 : next_pos;
        }
        if (cur != target) {
          plan.moves.push_back({id, target});
          live.erase(live.begin() + static_cast<std::ptrdiff_t>(cur));
          live.insert(live.begin() + static_cast<std::ptrdiff_t>(target), id);
        }
      }
    }
  }

  for (size_t i = 0; i < desired.size(); ++i) {
    if (!kept_ids.count(desired[i])) {
      plan.inserts.push_back({desired[i], i});
    }
  }
  return plan;
}

// Whether a UIA SetFocus (`ax::mojom::Action::kFocus`) on a virtual child
// should also move Chromium Views focus to the host `ZanRemoteInputViewWin`.
// Overlays/dialogs (`!forward_shortcuts`) and editable text fields require
// Views/IME focus; non-editable controls inside a sidebar
// (`forward_shortcuts == true`) match legacy `invar` (`win_a11y.cpp`) by
// forwarding `"focus"` to the remote tree without stealing Views focus from
// the active webpage.
inline constexpr bool ShouldRequestHostFocusOnRemoteAxFocus(
    bool forward_shortcuts,
    RemoteAxRole role) {
  return !forward_shortcuts || role == RemoteAxRole::kTextField;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_AX_TREE_H_
