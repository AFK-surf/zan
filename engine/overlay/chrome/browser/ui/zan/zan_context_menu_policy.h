#ifndef CHROME_BROWSER_UI_ZAN_ZAN_CONTEXT_MENU_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_CONTEXT_MENU_POLICY_H_

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "chrome/browser/ui/zan/zan_little_zan_policy.h"

namespace zan {

// Pure, Chromium-free rules of the web page context menu drawn by Pion +
// Invar (`kind = "context_menu"`, ui/packages/zan_shell/src/page_menu.pion).
// The geometry constants mirror the PAGE_MENU_* constants there.

inline constexpr double kPageMenuShadowPad = 8.0;
inline constexpr double kPageMenuCardPad = 8.0;
inline constexpr double kPageMenuSubOverlap = 4.0;
inline constexpr double kPageMenuRowH = 30.0;
inline constexpr double kPageMenuSepH = 7.0;
inline constexpr double kPageMenuGap = 1.0;
inline constexpr double kPageMenuMinW = 220.0;
inline constexpr double kPageMenuMaxW = 380.0;

// `ui::MenuModel::ItemType` as far as the menu draws it.
enum class PageMenuRowKind {
  kCommand,
  kCheck,
  kRadio,
  kSeparator,
  kSubmenu,
  kTitle,
};

inline const char* PageMenuRowKindName(PageMenuRowKind kind) {
  switch (kind) {
    case PageMenuRowKind::kCheck:
      return "check";
    case PageMenuRowKind::kRadio:
      return "radio";
    case PageMenuRowKind::kSeparator:
      return "separator";
    case PageMenuRowKind::kSubmenu:
      return "submenu";
    case PageMenuRowKind::kTitle:
      return "title";
    case PageMenuRowKind::kCommand:
      break;
  }
  return "command";
}

// ui::MenuModel::ItemType (M160 order: COMMAND, CHECK, RADIO, SEPARATOR,
// BUTTON_ITEM, SUBMENU, ACTIONABLE_SUBMENU, HIGHLIGHTED, TITLE) as a row;
// nullopt for button rows, which the page menu does not draw.
inline std::optional<PageMenuRowKind> PageMenuRowKindForItemType(int type) {
  using K = PageMenuRowKind;
  static constexpr std::array<std::optional<K>, 9> kKinds = {
      K::kCommand, K::kCheck,   K::kRadio,   K::kSeparator, std::nullopt,
      K::kSubmenu, K::kSubmenu, K::kCommand, K::kTitle};
  return type >= 0 && static_cast<size_t>(type) < kKinds.size()
             ? kKinds.at(static_cast<size_t>(type))
             : std::nullopt;
}

// Shell glyph (invar icons) for built-in commands; "" for none.
inline std::string_view GlyphForContextMenuCommand(int command_id) {
  switch (command_id) {
    case 33000:  // IDC_BACK
      return "arrow-left";
    case 33001:  // IDC_FORWARD
      return "arrow-right";
    case 33002:  // IDC_RELOAD
      return "refresh";
    case 35004:  // IDC_SAVE_PAGE
    case 50103:  // IDC_CONTENT_CONTEXT_SAVELINKAS
      return "download";
    case 35003:  // IDC_PRINT
      return "file-text";
    case 35002:  // IDC_VIEW_SOURCE
      return "file-code";
    case 50162:  // IDC_CONTENT_CONTEXT_INSPECTELEMENT
      return "code";
    case 50100:  // IDC_CONTENT_CONTEXT_OPENLINKNEWTAB
      return "plus";
    case 50101:  // IDC_CONTENT_CONTEXT_OPENLINKNEWWINDOW
      return "external-link";
    case 50102:  // IDC_CONTENT_CONTEXT_OPENLINKOFFTHERECORD
      return "eye-off";
    case 50110:  // zan::kZanOpenLinkInPeekCommandId ("Open link in Peek")
      return "eye";
    case kLittleZanCommandId:
      return "zap";
    case 50104:  // IDC_CONTENT_CONTEXT_COPYLINKLOCATION
      return "link";
    default:
      return {};
  }
}

// Which of the visible rows stay once leading, trailing and repeated
// separators are dropped.
inline std::vector<bool> KeepAfterSeparatorCollapse(
    const std::vector<PageMenuRowKind>& kinds) {
  std::vector<bool> keep(kinds.size(), false);
  bool pending_separator = false;
  bool any_kept = false;
  size_t pending_index = 0;
  for (size_t i = 0; i < kinds.size(); ++i) {
    if (kinds.at(i) == PageMenuRowKind::kSeparator) {
      if (any_kept && !pending_separator) {
        pending_separator = true;
        pending_index = i;
      }
      continue;
    }
    if (pending_separator) {
      keep.at(pending_index) = true;
      pending_separator = false;
    }
    keep.at(i) = true;
    any_kept = true;
  }
  return keep;
}

// "&Back" -> "Back", "Save && Close" -> "Save & Close".
inline std::u16string StripMenuMnemonics(std::u16string_view label) {
  std::u16string out;
  out.reserve(label.size());
  for (size_t i = 0; i < label.size(); ++i) {
    if (label.at(i) == u'&') {
      if (i + 1 < label.size() && label.at(i + 1) == u'&') {
        out.push_back(u'&');
        ++i;
      }
      continue;
    }
    out.push_back(label.at(i));
  }
  return out;
}

// --- Index paths -----------------------------------------------------------
// `Node` has `rows`; each row has `kind`, `enabled` and a pointer-like `sub`.
// path[k] is the lit row of level k (-1 for none), as Pion sends it.

template <typename Node>
const Node* PageMenuLevelNode(const Node& root,
                              const std::vector<int>& path,
                              size_t level) {
  const Node* node = &root;
  for (size_t k = 0; k < level; ++k) {
    if (k >= path.size() || path.at(k) < 0 ||
        static_cast<size_t>(path.at(k)) >= node->rows.size()) {
      return nullptr;
    }
    const auto& row = node->rows.at(static_cast<size_t>(path.at(k)));
    if (row.kind != PageMenuRowKind::kSubmenu || !row.enabled || !row.sub) {
      return nullptr;
    }
    node = &*row.sub;
  }
  return node;
}

// How many levels are open (page_menu_depth): the first while it has rows,
// then each level the path reaches through an enabled, non-empty submenu.
template <typename Node>
size_t PageMenuOpenDepth(const Node& root, const std::vector<int>& path) {
  if (root.rows.empty()) {
    return 0;
  }
  size_t depth = 1;
  while (depth < path.size()) {
    const Node* node = PageMenuLevelNode(root, path, depth);
    if (!node || node->rows.empty()) {
      break;
    }
    ++depth;
  }
  return depth;
}

// page_menu_selectable: enabled, not a separator or title, and a submenu only
// with rows.
template <typename Row>
bool PageMenuSelectable(const Row& row) {
  return row.enabled && row.kind != PageMenuRowKind::kSeparator &&
         row.kind != PageMenuRowKind::kTitle &&
         (row.kind != PageMenuRowKind::kSubmenu ||
          (row.sub && !row.sub->rows.empty()));
}

// The node and row a `pageMenuActivate` path names, when that row runs a
// command (selectable and not a submenu).
template <typename Node>
const Node* PageMenuActivationNode(const Node& root,
                                   const std::vector<int>& path,
                                   size_t* row_index) {
  if (path.empty()) {
    return nullptr;
  }
  const Node* node = PageMenuLevelNode(root, path, path.size() - 1);
  const int i = path.back();
  if (!node || i < 0 || static_cast<size_t>(i) >= node->rows.size()) {
    return nullptr;
  }
  const auto& row = node->rows.at(static_cast<size_t>(i));
  if (!PageMenuSelectable(row) || row.kind == PageMenuRowKind::kSubmenu) {
    return nullptr;
  }
  *row_index = static_cast<size_t>(i);
  return node;
}

// --- Keys --------------------------------------------------------------------
// The host's copy of page_menu_key (Chromium's MenuController rules) for when
// the menu windows never take the keyboard focus: the arrows move along the
// deepest open level (wrapping, over rows that are not selectable),
// Right/Enter open a submenu on its first row, Left/Escape close the deepest
// submenu, Escape on the first level cancels, Enter on a command activates.

enum class PageMenuKey { kUp, kDown, kLeft, kRight, kEnter, kEscape };
enum class PageMenuKeyAct { kStay, kActivate, kCancel };

template <typename Node>
int PageMenuNextRow(const Node& node, int from, int step) {
  const int n = static_cast<int>(node.rows.size());
  // Anything outside the rows counts as no row lit (no negative remainder, no
  // overflow at INT_MAX).
  int i = (from >= 0 && from < n) ? from : -1;
  for (int tries = 0; tries < n; ++tries) {
    i = (i < 0 && step < 0) ? n - 1 : (i + step + n) % n;
    if (PageMenuSelectable(node.rows.at(static_cast<size_t>(i)))) {
      return i;
    }
  }
  return -1;
}

template <typename Node>
PageMenuKeyAct PageMenuApplyKey(const Node& root,
                                std::vector<int>& path,
                                PageMenuKey key) {
  const size_t depth = PageMenuOpenDepth(root, path);
  if (depth == 0) {
    return PageMenuKeyAct::kCancel;
  }
  path.resize(depth, -1);
  const size_t lv = depth - 1;
  const Node& node = *PageMenuLevelNode(root, path, lv);
  int& lit = path.at(lv);
  const bool lit_ok = lit >= 0 && static_cast<size_t>(lit) < node.rows.size() &&
                      PageMenuSelectable(node.rows.at(static_cast<size_t>(lit)));
  switch (key) {
    case PageMenuKey::kUp:
    case PageMenuKey::kDown:
      lit = PageMenuNextRow(node, lit, key == PageMenuKey::kDown ? 1 : -1);
      return PageMenuKeyAct::kStay;
    case PageMenuKey::kRight:
    case PageMenuKey::kEnter:
      if (!lit_ok) {
        return PageMenuKeyAct::kStay;
      }
      if (const auto& row = node.rows.at(static_cast<size_t>(lit));
          row.kind == PageMenuRowKind::kSubmenu) {
        path.push_back(PageMenuNextRow(*row.sub, -1, 1));
        return PageMenuKeyAct::kStay;
      }
      return key == PageMenuKey::kEnter ? PageMenuKeyAct::kActivate
                                        : PageMenuKeyAct::kStay;
    case PageMenuKey::kLeft:
    case PageMenuKey::kEscape:
      if (lv > 0) {
        path.pop_back();
        return PageMenuKeyAct::kStay;
      }
      return key == PageMenuKey::kEscape ? PageMenuKeyAct::kCancel
                                         : PageMenuKeyAct::kStay;
  }
  return PageMenuKeyAct::kStay;
}

// Whether the menu's keyboard hook takes a key: modifiers alone pass, and so
// do chords (Shift/Ctrl/Alt/Win held) other than modifier+Enter, as the Pion
// level.
inline bool PageMenuHookTakesKey(bool modifier_key, bool chord, bool enter) {
  return !modifier_key && (!chord || enter);
}

enum class PageMenuOutsideMouseAction {
  kPassThrough,
  kCancelAndEat,
  kCancelAndPassThrough,
};

// Action for a Win32 WH_MOUSE message while the pointer is outside every open
// level's card. Right-button presses cancel and pass through so Chromium opens
// a new context menu at the new click point; all other presses and wheels
// cancel and are eaten so dismissing the menu never clicks through to the page.
inline PageMenuOutsideMouseAction PageMenuOutsideMouseActionForMsg(
    uint32_t msg) {
  switch (msg) {
    case 0x0204:  // WM_RBUTTONDOWN
    case 0x0206:  // WM_RBUTTONDBLCLK
    case 0x00A4:  // WM_NCRBUTTONDOWN
    case 0x00A6:  // WM_NCRBUTTONDBLCLK
      return PageMenuOutsideMouseAction::kCancelAndPassThrough;
    case 0x0201:  // WM_LBUTTONDOWN
    case 0x0207:  // WM_MBUTTONDOWN
    case 0x020B:  // WM_XBUTTONDOWN
    case 0x00A1:  // WM_NCLBUTTONDOWN
    case 0x00A7:  // WM_NCMBUTTONDOWN
    case 0x020A:  // WM_MOUSEWHEEL
    case 0x020E:  // WM_MOUSEHWHEEL
      return PageMenuOutsideMouseAction::kCancelAndEat;
    default:
      return PageMenuOutsideMouseAction::kPassThrough;
  }
}

// Whether a deferred activation still names the item that was chosen: the
// model may have changed between the choice and ActivatedAt().
template <typename Model>
bool PageMenuTargetStillValid(const Model& model, size_t index, int id) {
  return index < model.GetItemCount() && model.GetCommandIdAt(index) == id &&
         model.IsVisibleAt(index) && model.IsEnabledAt(index);
}

// Pion's modifier bits (ui::mod_shift_key 1, mod_ctrl 2, mod_alt 4, mod_cmd 8)
// as ui::EF_* event flags (EF_SHIFT_DOWN 1 << 1, EF_CONTROL_DOWN 1 << 2,
// EF_ALT_DOWN 1 << 3, EF_COMMAND_DOWN 1 << 4).
inline int PageMenuModsToEventFlags(int mods) {
  int flags = 0;
  if (mods & 1) {
    flags |= 1 << 1;
  }
  if (mods & 2) {
    flags |= 1 << 2;
  }
  if (mods & 4) {
    flags |= 1 << 3;
  }
  if (mods & 8) {
    flags |= 1 << 4;
  }
  return flags;
}

// --- Geometry (screen DIPs) ------------------------------------------------

struct PageMenuRect {
  double x = 0;
  double y = 0;
  double w = 0;
  double h = 0;
};

struct PageMenuPoint {
  double x = 0;
  double y = 0;
  bool operator==(const PageMenuPoint&) const = default;
};

// The visible card inside a level's window (excluding the transparent shadow
// pad around all four edges). Width and height clamp to >= 0 for tiny windows.
inline PageMenuRect PageMenuCardRectInScreen(const PageMenuRect& window_bounds) {
  const double w = std::max(0.0, window_bounds.w - 2.0 * kPageMenuShadowPad);
  const double h = std::max(0.0, window_bounds.h - 2.0 * kPageMenuShadowPad);
  return {window_bounds.x + kPageMenuShadowPad,
          window_bounds.y + kPageMenuShadowPad, w, h};
}

// The screen anchor as fractions of the visible card, after flip and clamp.
inline PageMenuPoint PageMenuPivot(double anchor_x,
                                   double anchor_y,
                                   const PageMenuRect& window_bounds) {
  const PageMenuRect card = PageMenuCardRectInScreen(window_bounds);
  auto share = [](double point, double origin, double size) {
    if (size <= 0 || !std::isfinite(size) || !std::isfinite(point) ||
        !std::isfinite(origin)) {
      return 0.0;
    }
    return std::clamp((point - origin) / size, 0.0, 1.0);
  };
  return {share(anchor_x, card.x, card.w), share(anchor_y, card.y, card.h)};
}

// Half-open [x, x + w) x [y, y + h), matching gfx::Rect::Contains(gfx::Point).
inline bool PageMenuPointInCard(const PageMenuRect& window_bounds,
                                double px,
                                double py) {
  const PageMenuRect card = PageMenuCardRectInScreen(window_bounds);
  return card.w > 0.0 && card.h > 0.0 && px >= card.x &&
         px < card.x + card.w && py >= card.y && py < card.y + card.h;
}

// page_menu_place: right of / below `anchor`, flipped to end at `flip_x`
// (the anchor itself when absent) / above when it would cross the work area's
// edge, then held inside it. Any coordinate may be negative (a display left
// of or above the primary one).
inline PageMenuRect PlacePageMenu(double ax,
                                  double ay,
                                  double w,
                                  double h,
                                  const PageMenuRect& work,
                                  std::optional<double> flip_x = std::nullopt,
                                  double row_h = 0.0) {
  const double left_x = flip_x.value_or(ax);
  double x = ax + w <= work.x + work.w ? ax : left_x - w;
  double y = ay + h <= work.y + work.h ? ay : ay + row_h - h;
  x = std::max(work.x, std::min(x, work.x + work.w - w));
  y = std::max(work.y, std::min(y, work.y + work.h - h));
  return {x, y, w, h};
}

// The first level's window for a click at (cx, cy): its card's corner on the
// point (the window leaves the shadow room round the card).
inline PageMenuRect PlaceRootPageMenu(double cx,
                                      double cy,
                                      double w,
                                      double h,
                                      const PageMenuRect& work) {
  return PlacePageMenu(cx - kPageMenuShadowPad, cy - kPageMenuShadowPad, w, h,
                       work, cx + kPageMenuShadowPad,
                       2.0 * kPageMenuShadowPad);
}

// A submenu's window for its parent row: the card overlaps the parent card by
// kPageMenuSubOverlap and its first row lines up with the parent row
// (window y = row.y - card pad - shadow pad); flipped to the parent's left /
// bottom-aligned with the row when it would leave the work area. `row` is in
// the parent window's coordinates.
inline PageMenuRect PlaceSubPageMenu(const PageMenuRect& parent_window,
                                     const PageMenuRect& row,
                                     double w,
                                     double h,
                                     const PageMenuRect& work) {
  const double card_right =
      parent_window.x + row.x + row.w + kPageMenuCardPad;
  const double card_left = parent_window.x + row.x - kPageMenuCardPad;
  const double inset = kPageMenuSubOverlap + kPageMenuShadowPad;
  const double pad = kPageMenuCardPad + kPageMenuShadowPad;
  return PlacePageMenu(card_right - inset, parent_window.y + row.y - pad, w, h,
                       work, card_left + inset, row.h + 2.0 * pad);
}

// Anchor at the facing edge of the parent row. A bottom-aligned submenu
// unfolds from its foot. When clamped, keep the row's center as the anchor.
inline PageMenuPoint PageMenuSubAnchor(const PageMenuRect& parent_window,
                                       const PageMenuRect& row,
                                       const PageMenuRect& sub_window) {
  const double left = parent_window.x + row.x;
  const double top = parent_window.y + row.y;
  const double pad = kPageMenuCardPad + kPageMenuShadowPad;
  const bool opens_right = sub_window.x + kPageMenuShadowPad >= left + row.w;
  const bool opens_up = sub_window.y < top - pad &&
                        sub_window.y + sub_window.h <= top + row.h + pad;
  return {opens_right ? left + row.w : left,
          opens_up ? top + row.h + pad : top + row.h / 2.0};
}

// The open submenu's card in its parent window's coordinates (`subRect`).
inline PageMenuRect PageMenuSubRect(const PageMenuRect& parent_window,
                                    const PageMenuRect& sub_window) {
  return {sub_window.x - parent_window.x + kPageMenuShadowPad,
          sub_window.y - parent_window.y + kPageMenuShadowPad,
          sub_window.w - 2.0 * kPageMenuShadowPad,
          sub_window.h - 2.0 * kPageMenuShadowPad};
}

// Top of row `index` inside its window (page_menu_row_top + shadow room),
// for when Pion has not reported the row yet.
inline double PageMenuRowTop(const std::vector<PageMenuRowKind>& kinds,
                             size_t index) {
  double y = kPageMenuShadowPad + kPageMenuCardPad;
  for (size_t i = 0; i < index && i < kinds.size(); ++i) {
    y += (kinds.at(i) == PageMenuRowKind::kSeparator ? kPageMenuSepH
                                                     : kPageMenuRowH) +
         kPageMenuGap;
  }
  return y;
}

// The window a level wants before Pion measures it: exact height, width from
// the longest label / accelerator (the card clamps to 220..380pt).
inline double EstimatePageMenuHeight(
    const std::vector<PageMenuRowKind>& kinds) {
  if (kinds.empty()) {
    return 2.0 * (kPageMenuShadowPad + kPageMenuCardPad);
  }
  return PageMenuRowTop(kinds, kinds.size()) - kPageMenuGap +
         kPageMenuCardPad + kPageMenuShadowPad;
}

inline double EstimatePageMenuWidth(size_t max_label_chars,
                                    size_t max_accel_chars,
                                    bool icons,
                                    bool submenus) {
  double w = 2.0 * kPageMenuCardPad + 20.0 + 7.0 * max_label_chars;
  if (icons) {
    w += 26.0;
  }
  if (max_accel_chars > 0) {
    w += 14.0 + 6.5 * max_accel_chars;
  }
  if (submenus) {
    w += 22.0;
  }
  w = std::max(kPageMenuMinW, std::min(w, kPageMenuMaxW));
  return w + 2.0 * kPageMenuShadowPad;
}

// --- Level 0 warm-hidden slot & synchronous present policy -----------------

inline constexpr int kPageMenuWarmReclaimSeconds = 30;
inline constexpr int64_t kPageMenuWarmReclaimMs =
    static_cast<int64_t>(kPageMenuWarmReclaimSeconds) * 1000;

enum class PageMenuWarmAcquireResult {
  kMiss,
  kReuseSameParent,
  kEvictDifferentParentAndMiss,
  kEvictLoaderMismatchAndMiss,
};

enum class PageMenuWarmParkResult {
  kParked,
  kReplacedAndParked,
  kRejectedDestroy,
};

// Pure state machine for the single-slot parent-bound warm pool of Level 0
// context menu surfaces (max 1 hidden surface process-wide).
class PageMenuWarmPoolState {
 public:
  bool has_slot() const { return slot_id_ != 0; }
  uint64_t slot_id() const { return slot_id_; }
  uintptr_t parent_key() const { return parent_key_; }
  uintptr_t loader_key() const { return loader_key_; }
  int64_t parked_at_ms() const { return parked_at_ms_; }

  PageMenuWarmAcquireResult TryAcquire(uintptr_t parent_key,
                                       bool parent_alive,
                                       uint64_t* slot_out = nullptr,
                                       uintptr_t loader_key = 0) {
    if (slot_out) {
      *slot_out = 0;
    }
    if (!has_slot()) {
      return PageMenuWarmAcquireResult::kMiss;
    }
    if (!parent_alive || parent_key == 0) {
      return PageMenuWarmAcquireResult::kMiss;
    }
    const uint64_t id = slot_id_;
    const bool same_loader = loader_key_ == loader_key;
    const bool same_parent = parent_key_ == parent_key;
    Clear();
    if (slot_out) {
      *slot_out = id;
    }
    if (!same_loader) {
      return PageMenuWarmAcquireResult::kEvictLoaderMismatchAndMiss;
    }
    return same_parent
               ? PageMenuWarmAcquireResult::kReuseSameParent
               : PageMenuWarmAcquireResult::kEvictDifferentParentAndMiss;
  }

  PageMenuWarmParkResult TryPark(uint64_t slot_id,
                                 uintptr_t parent_key,
                                 bool parent_alive,
                                 bool teardown_now,
                                 bool surface_healthy,
                                 int64_t now_ms,
                                 uint64_t* evicted_slot_out = nullptr,
                                 uintptr_t loader_key = 0) {
    if (evicted_slot_out) {
      *evicted_slot_out = 0;
    }
    if (teardown_now || !parent_alive || parent_key == 0 || slot_id == 0 ||
        !surface_healthy) {
      return PageMenuWarmParkResult::kRejectedDestroy;
    }
    const bool had_old = has_slot();
    if (had_old && evicted_slot_out) {
      *evicted_slot_out = slot_id_;
    }
    slot_id_ = slot_id;
    parent_key_ = parent_key;
    loader_key_ = loader_key;
    parked_at_ms_ = now_ms;
    return had_old ? PageMenuWarmParkResult::kReplacedAndParked
                   : PageMenuWarmParkResult::kParked;
  }

  bool OnParentDestroyed(uintptr_t parent_key,
                         uint64_t* evicted_slot_out = nullptr) {
    if (evicted_slot_out) {
      *evicted_slot_out = 0;
    }
    if (!has_slot() || parent_key == 0 || parent_key_ != parent_key) {
      return false;
    }
    if (evicted_slot_out) {
      *evicted_slot_out = slot_id_;
    }
    Clear();
    return true;
  }

  bool ReclaimOne(uint64_t* evicted_slot_out = nullptr) {
    if (evicted_slot_out) {
      *evicted_slot_out = 0;
    }
    if (!has_slot()) {
      return false;
    }
    if (evicted_slot_out) {
      *evicted_slot_out = slot_id_;
    }
    Clear();
    return true;
  }

  bool ReclaimForLoader(uintptr_t loader_key,
                        uint64_t* evicted_slot_out = nullptr) {
    if (evicted_slot_out) {
      *evicted_slot_out = 0;
    }
    if (!has_slot() || loader_key_ != loader_key) {
      return false;
    }
    if (evicted_slot_out) {
      *evicted_slot_out = slot_id_;
    }
    Clear();
    return true;
  }

 private:
  void Clear() {
    slot_id_ = 0;
    parent_key_ = 0;
    loader_key_ = 0;
    parked_at_ms_ = 0;
  }

  uint64_t slot_id_ = 0;
  uintptr_t parent_key_ = 0;
  uintptr_t loader_key_ = 0;
  int64_t parked_at_ms_ = 0;
};

inline constexpr bool ShouldUsePageMenuLegacyVsyncPump(bool is_remote_loader) {
  return !is_remote_loader;
}

inline constexpr bool ShouldUsePageMenuLegacyPresent(bool is_remote_loader) {
  return !is_remote_loader;
}

// Stale invokes from a closed or parked surface are silently dropped.
inline bool PageMenuShouldDispatchInvoke(bool has_active_owner,
                                         bool owner_open) {
  return has_active_owner && owner_open;
}

struct PageMenuPresentInput {
  bool loader_ready = false;
  bool has_present_now = false;
  int32_t surface_id = -1;
  bool in_present_now = false;
  bool widget_open = false;
  bool bounds_changed = true;
};

enum class PageMenuPresentDecision {
  kPresentNow,
  kDeferAfterPresentNow,
  kFallbackKick,
  kSkip,
};

inline PageMenuPresentDecision DecidePageMenuPresent(
    const PageMenuPresentInput& in) {
  if (!in.widget_open || !in.bounds_changed) {
    return PageMenuPresentDecision::kSkip;
  }
  if (in.in_present_now) {
    return PageMenuPresentDecision::kDeferAfterPresentNow;
  }
  if (!in.loader_ready || !in.has_present_now || in.surface_id <= 0) {
    return PageMenuPresentDecision::kFallbackKick;
  }
  return PageMenuPresentDecision::kPresentNow;
}

// Fail-open: whenever synchronous present_now is unavailable or returns 0,
// fall back to kicking the VSync pump so the menu never stalls invisible.
inline bool PageMenuNeedsKickAfterPresent(PageMenuPresentDecision decision,
                                          bool present_succeeded) {
  return decision == PageMenuPresentDecision::kFallbackKick ||
         (decision == PageMenuPresentDecision::kPresentNow &&
          !present_succeeded);
}

// When a synchronous pageMenuMeasured during the first present_now() resized
// the window, the final present status is solely the second present_now()'s
// outcome: if the second present fails, we must fail-open to KickAll() rather
// than trusting the stale first frame.
inline bool PageMenuPresentedAfterMeasure(bool first_presented,
                                          bool needs_second,
                                          bool second_presented) {
  return needs_second ? second_presented : first_presented;
}

// Pure decision policy for 0-VBlank atomic context-menu reveal:
// Only skip root cloak (`set_root_cloaked`) and pass
// `ZAN_INVAR_PRESENT_NO_DWM_FLUSH` when the visual is guaranteed empty (fresh
// Level 0 or cleared via `clear_visual` on warm park) AND both `clear_visual`
// and `present_now_ex` are exported.
struct PageMenuZeroVblankInput {
  bool visual_is_clean = false;
  bool has_clear_visual = false;
  bool has_present_now_ex = false;
};

inline bool ShouldUsePageMenuZeroVblank(const PageMenuZeroVblankInput& in) {
  return in.visual_is_clean && in.has_clear_visual && in.has_present_now_ex;
}

// Monotonically increasing positive epoch shared across menu instances so a
// reused warm surface never collides with a previous menu's epoch.
inline int NextPageMenuEpoch(int& counter) {
  if (counter <= 0 || counter == std::numeric_limits<int>::max()) {
    counter = 1;
  } else {
    ++counter;
  }
  return counter;
}

// Whether a `pageMenuMeasured` report from Pion should be accepted to resize a
// menu level. Rejects non-finite/non-positive dimensions, stale epochs (when
// `epoch` is provided; absent epoch stays accepted for older Pion DLLs), and
// empty 0-row capsule heights (<= 2 * (shadow + card pad)) when the level has
// rows.
inline bool PageMenuAcceptMeasuredBounds(int current_epoch,
                                         std::optional<int> reported_epoch,
                                         bool level_has_rows,
                                         double w,
                                         double h) {
  if (!std::isfinite(w) || !std::isfinite(h) || w <= 0.0 || h <= 0.0) {
    return false;
  }
  if (reported_epoch.has_value() && *reported_epoch != current_epoch) {
    return false;
  }
  if (level_has_rows && h <= 2.0 * (kPageMenuShadowPad + kPageMenuCardPad)) {
    return false;
  }
  return true;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_CONTEXT_MENU_POLICY_H_
