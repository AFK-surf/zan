#!/usr/bin/env python3
"""Production C++20 test of the sidebar's Space and theme edits.

Extracts and runs the REAL `updateSpace` / `updateSpaceTheme` branch of `ZanInvarSidebar`'s invoke handler and
`MakeCollectionItemPatch` from `zan_invar_sidebar.cc` against a fake `base::Value`, Profile and store, with
ASan/UBSan where available:
  a) a valid theme is written as a patch of the Space's `theme` and `accentColor` only (never an upsert, so a Space
     another window deleted meanwhile is not brought back), its colors made canonical, ints taken as numbers;
  b) an off-the-record or Guest window, or no store, is refused before anything is read or written;
  c) a missing id, another Profile's Space and a Space no longer listed are refused;
  d) a theme that is missing or not an object, has no / four points, a point without x / y / color, a value out of
     0..1, a color that is no #RRGGBB, or an unknown mode is refused with its own code, and nothing is written;
  e) the sidebar gone before the store answers: no reply.
It also checks the wiring the shell relies on: BuildSnapshot passes the Space's `theme` and a valid `icon` through, and
the overlay accepts the `spaceTheme` and `spaceThemeDraft` (Create a Space) intents with the sidebar's anchor.
Evidence tier: Mock host (production code over a fake store and Profile).
"""

from cpp_host_harness import ZAN_DIR, compile_and_run, extract_braced

SIDEBAR_CC = (ZAN_DIR / "zan_invar_sidebar.cc").read_text(encoding="utf-8")
OVERLAY_CC = (ZAN_DIR / "zan_overlay_widget.cc").read_text(encoding="utf-8")

ITEM_PATCH = extract_braced(SIDEBAR_CC, "base::DictValue MakeCollectionItemPatch(")
READ_THEME = extract_braced(SIDEBAR_CC, "std::string ReadSpaceThemeFields(")
READ_EDIT = extract_braced(SIDEBAR_CC, "std::string ReadSpaceEditFields(")
BRANCH = extract_braced(SIDEBAR_CC, '  if (method == "updateSpaceTheme" || method == "updateSpace")')

HARNESS = r"""
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>
#include "chrome/browser/ui/zan/zan_space_theme_policy.h"

namespace base {
struct Value;
struct ListValue {
  std::vector<Value> items;
  void Append(Value v);
  size_t size() const;
  const Value* begin() const;
  const Value* end() const;
};
struct DictValue {
  std::map<std::string, std::shared_ptr<Value>> m;
  const Value* Find(const std::string& k) const {
    auto it = m.find(k);
    return it == m.end() ? nullptr : it->second.get();
  }
  const std::string* FindString(const std::string& k) const;
  const DictValue* FindDict(const std::string& k) const;
  const ListValue* FindList(const std::string& k) const;
  std::optional<double> FindDouble(const std::string& k) const;
  void Set(const std::string& k, Value v);
};
struct Value {
  std::variant<std::monostate, bool, int, double, std::string, DictValue, ListValue> v;
  Value() = default;
  Value(bool b) : v(b) {}
  Value(int i) : v(i) {}
  Value(double d) : v(d) {}
  Value(std::string s) : v(std::move(s)) {}
  Value(const char* s) : v(std::string(s)) {}
  Value(DictValue d) : v(std::move(d)) {}
  Value(ListValue l) : v(std::move(l)) {}
  const DictValue* GetIfDict() const { return std::get_if<DictValue>(&v); }
};
void ListValue::Append(Value v) { items.push_back(std::move(v)); }
size_t ListValue::size() const { return items.size(); }
const Value* ListValue::begin() const { return items.data(); }
const Value* ListValue::end() const { return items.data() + items.size(); }
const std::string* DictValue::FindString(const std::string& k) const {
  const Value* x = Find(k);
  return x ? std::get_if<std::string>(&x->v) : nullptr;
}
const DictValue* DictValue::FindDict(const std::string& k) const {
  const Value* x = Find(k);
  return x ? std::get_if<DictValue>(&x->v) : nullptr;
}
const ListValue* DictValue::FindList(const std::string& k) const {
  const Value* x = Find(k);
  return x ? std::get_if<ListValue>(&x->v) : nullptr;
}
// As Chromium's: an int is a number too.
std::optional<double> DictValue::FindDouble(const std::string& k) const {
  const Value* x = Find(k);
  if (!x) return std::nullopt;
  if (auto* d = std::get_if<double>(&x->v)) return *d;
  if (auto* i = std::get_if<int>(&x->v)) return static_cast<double>(*i);
  return std::nullopt;
}
void DictValue::Set(const std::string& k, Value v) { m[k] = std::make_shared<Value>(std::move(v)); }

template <class T>
struct WeakPtr {
  std::shared_ptr<bool> alive;
  T* p = nullptr;
  explicit operator bool() const { return alive && *alive; }
  T* operator->() const { return p; }
};
template <class F, class... Bound>
auto BindOnce(F f, Bound... bound) {
  return [f, bound...](auto&&... rest) { f(bound..., std::forward<decltype(rest)>(rest)...); };
}
}  // namespace base

namespace zan {

struct Profile {
  bool otr = false;
  bool guest = false;
  bool IsOffTheRecord() const { return otr; }
  bool IsGuestSession() const { return guest; }
};
struct Browser {
  Profile* profile = nullptr;
  Profile* GetProfile() const { return profile; }
};

using WriteCallback = std::function<void(bool, uint64_t, std::string, base::DictValue)>;
struct ZanSharedStore {
  std::vector<base::DictValue> writes;
  std::vector<WriteCallback> pending;
  static ZanSharedStore*& Instance() {
    static ZanSharedStore* s = nullptr;
    return s;
  }
  static ZanSharedStore* GetInstance() { return Instance(); }
  void WriteGlobal(base::DictValue patch, uintptr_t, WriteCallback cb) {
    writes.push_back(std::move(patch));
    pending.push_back(std::move(cb));
  }
};

std::string EffectiveSpaceProfileId(const base::DictValue& sp) {
  const std::string* pid = sp.FindString("profileId");
  return pid && !pid->empty() ? *pid : std::string("Default");
}

ITEM_PATCH_SLOT

struct Reply {
  int32_t sid;
  uint64_t rid;
  bool ok;
  base::Value value;
};

class ZanInvarSidebar;
struct WeakFactory {
  ZanInvarSidebar* self;
  std::shared_ptr<bool> alive = std::make_shared<bool>(true);
  base::WeakPtr<ZanInvarSidebar> GetWeakPtr() { return {alive, self}; }
};

class ZanInvarSidebar {
 public:
  Browser* browser_ = nullptr;
  Browser* active_browser = nullptr;
  int snapshots = 0;
  void ScheduleCoalescedSnapshot() { ++snapshots; }
  base::ListValue cached_spaces_;
  std::string active_pid = "Default";
  std::vector<Reply> replies;
  WeakFactory weak_factory_{this};

  std::string GetActiveProfileId() const { return active_pid; }
  void Reply(int32_t sid, uint64_t rid, bool ok, base::Value value) {
    replies.push_back({sid, rid, ok, std::move(value)});
  }
  void Invoke(const std::string& method, const base::DictValue& params, int32_t reply_surface_id, uint64_t req_id) {
BRANCH_SLOT
  }
};

}  // namespace zan

using namespace zan;

base::DictValue Point(base::Value x, base::Value y, base::Value color) {
  base::DictValue p;
  p.Set("x", std::move(x));
  p.Set("y", std::move(y));
  p.Set("color", std::move(color));
  return p;
}

base::DictValue Theme(int points = 2) {
  base::ListValue pts;
  const char* colors[] = {"#3a6fd8", "#E58FC0", "#00ff00", "#123456"};
  for (int i = 0; i < points; ++i) pts.Append(Point(0.25 * i, 0.5, colors[i]));
  base::DictValue t;
  t.Set("points", std::move(pts));
  t.Set("mode", "dark");
  t.Set("grain", 0.4);
  t.Set("intensity", 1);  // an int: a number all the same
  return t;
}

base::DictValue Params(const char* id, std::optional<base::DictValue> theme) {
  base::DictValue p;
  if (id) p.Set("id", id);
  if (theme) p.Set("theme", std::move(*theme));
  return p;
}

base::DictValue Space(const char* id, const char* pid) {
  base::DictValue sp;
  sp.Set("id", id);
  sp.Set("name", id);
  sp.Set("profileId", pid);
  return sp;
}

struct Case {
  Profile profile;
  Browser browser;
  ZanSharedStore store;
  ZanInvarSidebar sb;
  Case() {
    browser.profile = &profile;
    sb.browser_ = sb.active_browser = &browser;
    sb.cached_spaces_.Append(Space("spA", "Default"));
    sb.cached_spaces_.Append(Space("spB", "Profile 1"));
    ZanSharedStore::Instance() = &store;
  }
  std::string Run(base::DictValue params, const char* method = "updateSpaceTheme") {
    const size_t before = sb.replies.size();
    sb.Invoke(method, params, 7, 42);
    if (sb.replies.size() == before) return "<pending>";
    const Reply& r = sb.replies.back();
    if (r.ok) return "ok";
    const std::string* err = std::get_if<std::string>(&r.value.v);
    return err ? *err : "<odd>";
  }
};

void Check(bool cond, const char* what) {
  if (!cond) {
    std::fprintf(stderr, "FAILED: %s\n", what);
    std::abort();
  }
}

void CheckEdit(const char* name, const char* icon) {
  Case c;
  auto p = Params("spA", Theme());
  p.Set("profileId", "Profile 1");
  p.Set("accentColor", "red");
  if (name) p.Set("name", name);
  if (icon) p.Set("icon", icon);
  Check(c.Run(p, "updateSpace") == "<pending>" && c.store.writes.size() == 1 &&
        !c.sb.snapshots, "one edit waits for commit");
  const auto* op = c.store.writes.front().FindDict("__ops")->FindDict("spaces");
  Check(op && op->m.size() == 2 && *op->FindString("expectedProfileId") == "Default",
        "only a patch and the active Profile guard");
  const auto* patches = op->FindList("patch");
  Check(patches && patches->size() == 1, "one Space");
  const auto* item = patches->begin()->GetIfDict();
  Check(item && *item->FindString("id") == "spA" &&
        item->m.size() == 1u + !!name + !!icon, "no theme, accent or owner in edit");
  if (name) Check(*item->FindString("name") == "Work", "name trimmed");
  if (icon) Check(*item->FindString("icon") == icon, "icon kept or cleared");
  base::ListValue spaces;
  spaces.Append(*item);
  base::DictValue applied;
  applied.Set("spaces", std::move(spaces));
  c.store.pending.front()(true, 1, "", std::move(applied));
  Check(c.sb.snapshots == 1 && c.sb.cached_spaces_.size() == 1 &&
        c.sb.replies.size() == 1 && c.sb.replies.front().ok &&
        std::get<bool>(c.sb.replies.front().value.v), "committed list, snapshot and reply");
}

int main() {
  CheckEdit(nullptr, "icon:heart");
  CheckEdit(nullptr, "");
  CheckEdit(" Work\t", nullptr);
  CheckEdit(" Work ", "\xF0\x9F\x9A\x80");
  {
    Case c;
    auto edit = [&](base::DictValue p) { return c.Run(std::move(p), "updateSpace"); };
    auto p = Params("spA", std::nullopt);
    Check(edit(p) == "missing_fields", "no fields");
    p.Set("name", "Work");
    p.Set("icon", "bad");
    Check(edit(p) == "invalid_icon", "invalid icon rejects both fields");
    p.Set("icon", base::Value());
    Check(edit(p) == "invalid_icon", "null cannot clear icon");
    p.Set("icon", 1);
    Check(edit(p) == "invalid_icon", "numeric icon");
    p.Set("icon", "icon:heart");
    p.Set("name", false);
    Check(edit(p) == "invalid_name", "wrong name type");
    p.Set("name", " \t");
    Check(edit(p) == "missing_name", "empty name rejects both fields");
    p.Set("name", std::string(kMaxSpaceNameCodePoints + 1, 'x'));
    Check(edit(p) == "name_too_long", "long name");
    p.Set("name", "Valid");
    p.m.erase("id");
    Check(edit(p) == "missing_id", "no Space id");
    p.Set("id", "gone");
    Check(edit(p) == "space_not_found", "unknown Space");
    p.Set("id", "spB");
    p.Set("profileId", "Profile 1");
    Check(edit(p) == "space_not_found", "cannot select a different Profile");
    p.Set("id", "spA");
    c.profile.otr = true;
    Check(edit(p) == "global_store_unavailable", "OTR");
    c.profile.otr = false;
    c.profile.guest = true;
    Check(edit(p) == "global_store_unavailable", "Guest");
    c.profile.guest = false;
    Check(c.store.writes.empty() && !c.sb.snapshots, "no rejected edit writes or refreshes");
    Check(edit(p) == "<pending>", "valid request");
    c.store.pending.front()(false, 0, "space_not_found", {});
    Check(!c.sb.snapshots && !c.sb.replies.back().ok &&
          std::get<std::string>(c.sb.replies.back().value.v) == "space_not_found",
          "store refusal returned without refreshing");
  }

  // a) a valid theme: one patch of theme + accentColor, replied once the store answers.
  {
    Case c;
    Check(c.Run(Params("spA", Theme())) == "<pending>", "a: waits for the store");
    Check(c.store.writes.size() == 1, "a: one write");
    const base::DictValue& w = c.store.writes[0];
    const base::DictValue* ops = w.FindDict("__ops");
    const base::DictValue* spaces = ops ? ops->FindDict("spaces") : nullptr;
    Check(spaces && !spaces->Find("upsert") && !spaces->Find("remove"), "a: a patch, never an upsert");
    const base::ListValue* patch = spaces->FindList("patch");
    Check(patch && patch->size() == 1, "a: one item");
    const base::DictValue* item = patch->begin()->GetIfDict();
    Check(item && item->m.size() == 3, "a: id, theme and accentColor only");
    Check(*item->FindString("id") == "spA", "a: the Space");
    Check(*item->FindString("accentColor") == "#3A6FD8", "a: accent is the first color, canonical");
    const base::DictValue* theme = item->FindDict("theme");
    Check(theme && *theme->FindString("mode") == "dark", "a: mode");
    Check(theme->FindDouble("intensity") == 1.0 && theme->FindDouble("grain") == 0.4, "a: grain and intensity");
    const base::ListValue* pts = theme->FindList("points");
    Check(pts && pts->size() == 2, "a: two points");
    const base::DictValue* p1 = (pts->begin() + 1)->GetIfDict();
    Check(*p1->FindString("color") == "#E58FC0" && p1->FindDouble("x") == 0.25, "a: point 2");
    c.store.pending[0](true, 1, "", base::DictValue());
    Check(c.sb.replies.size() == 1 && c.sb.replies[0].ok && c.sb.replies[0].rid == 42, "a: replied ok");
    // The store refusing it is told as it said.
    Check(c.Run(Params("spA", Theme(1))) == "<pending>", "a: one point");
    c.store.pending[1](false, 0, "global_write_failed", base::DictValue());
    Check(c.sb.replies.size() == 2 && !c.sb.replies[1].ok, "a: a failed write is told");
  }
  // b) off the record, Guest, no store: refused, nothing written.
  {
    Case c;
    c.profile.otr = true;
    Check(c.Run(Params("spA", Theme())) == "global_store_unavailable", "b: off the record");
    c.profile.otr = false;
    c.profile.guest = true;
    Check(c.Run(Params("spA", Theme())) == "global_store_unavailable", "b: Guest");
    c.profile.guest = false;
    ZanSharedStore::Instance() = nullptr;
    Check(c.Run(Params("spA", Theme())) == "global_store_unavailable", "b: no store");
    Check(c.store.writes.empty(), "b: nothing written");
  }
  // c) the Space: missing id, another Profile's, deleted meanwhile.
  {
    Case c;
    Check(c.Run(Params(nullptr, Theme())) == "missing_id", "c: no id");
    Check(c.Run(Params("spB", Theme())) == "space_not_found", "c: another Profile's");
    Check(c.Run(Params("gone", Theme())) == "space_not_found", "c: no such Space");
    c.sb.cached_spaces_ = base::ListValue();
    Check(c.Run(Params("spA", Theme())) == "space_not_found", "c: deleted by another window");
    Check(c.store.writes.empty(), "c: nothing written");
  }
  // d) the theme itself.
  {
    Case c;
    Check(c.Run(Params("spA", std::nullopt)) == "invalid_theme", "d: none");
    base::DictValue not_object;
    not_object.Set("id", "spA");
    not_object.Set("theme", "{\"points\":[]}");
    Check(c.Run(std::move(not_object)) == "invalid_theme", "d: a string");
    Check(c.Run(Params("spA", Theme(0))) == "invalid_theme_points", "d: no points");
    Check(c.Run(Params("spA", Theme(4))) == "invalid_theme", "d: four points");
    auto with_point = [](base::DictValue p) {
      base::DictValue t = Theme(1);
      base::ListValue pts;
      pts.Append(std::move(p));
      t.Set("points", std::move(pts));
      return t;
    };
    base::DictValue no_color;
    no_color.Set("x", 0.5);
    no_color.Set("y", 0.5);
    Check(c.Run(Params("spA", with_point(std::move(no_color)))) == "invalid_theme_point", "d: no color");
    Check(c.Run(Params("spA", with_point(Point("0.5", 0.5, "#000000")))) == "invalid_theme_point", "d: x a string");
    Check(c.Run(Params("spA", with_point(Point(1.5, 0.5, "#000000")))) == "invalid_theme_point", "d: x past 1");
    Check(c.Run(Params("spA", with_point(Point(0.5, -0.1, "#000000")))) == "invalid_theme_point", "d: y under 0");
    Check(c.Run(Params("spA", with_point(Point(0.5, 0.5, "red")))) == "invalid_theme_color", "d: color");
    base::DictValue mode = Theme();
    mode.Set("mode", "system");
    Check(c.Run(Params("spA", std::move(mode))) == "invalid_theme_mode", "d: mode");
    base::DictValue grain = Theme();
    grain.Set("grain", -1);
    Check(c.Run(Params("spA", std::move(grain))) == "invalid_theme_grain", "d: grain");
    base::DictValue intensity = Theme();
    intensity.Set("intensity", 2.0);
    Check(c.Run(Params("spA", std::move(intensity))) == "invalid_theme_intensity", "d: intensity");
    base::DictValue no_mode = Theme();
    no_mode.m.erase("mode");
    Check(c.Run(Params("spA", std::move(no_mode))) == "invalid_theme", "d: no mode");
    Check(c.store.writes.empty(), "d: nothing written");
  }
  // e) the sidebar gone before the store answers: no reply.
  {
    Case c;
    c.Run(Params("spA", Theme()));
    *c.sb.weak_factory_.alive = false;
    c.store.pending[0](true, 1, "", base::DictValue());
    Check(c.sb.replies.empty(), "e: no reply after the sidebar went");
  }
  std::puts("SPACE_THEME_HOST_TEST_OK");
  return 0;
}
"""


def main() -> None:
    # The shell reads the Space's theme from the snapshot, and opens the editor through the overlay.
    assert 'caps.Set("updateSpaceV1", true);' in extract_braced(SIDEBAR_CC, "base::DictValue ZanInvarSidebar::BuildSnapshot() const")
    snapshot = extract_braced(SIDEBAR_CC, "base::ListValue spaces_out;\n  for (const base::Value& item : cached_spaces_)")
    assert 'out.Set("theme", theme->Clone());' in snapshot, "BuildSnapshot must pass the Space's theme through"
    assert '!NormalizeSpaceIcon(*icon).empty()) {\n        out.Set("icon", *icon);' in snapshot, "BuildSnapshot passes a valid icon"
    show = extract_braced(OVERLAY_CC, "bool ZanOverlayWidget::ShowFromHost(")
    assert 'intent == "spaceTheme" || intent == "spaceThemeDraft"' in show, "the overlay must accept both theme intents"
    assert "settings\" || space_theme)" in show, "the overlay must keep the theme intents it accepts"
    assert '(intent == "navigate" || space_theme) && invar_sidebar_' in show, "the theme editor opens by the sidebar"
    # Create a Space's editor opens beside the whole sidebar (its capsule hidden), and only it is closed as it is left.
    assert 'intent == "spaceThemeDraft"\n                     ? invar_sidebar_->SidebarAnchorInOverlay()' in show, "draft editor anchors on the sidebar"
    close = extract_braced(SIDEBAR_CC, '  if (method == "closeSpaceThemeDraft")')
    assert 'HideHostIntent(\n                               "spaceThemeDraft")' in close, "closeSpaceThemeDraft hides only the draft editor"
    hide = extract_braced(OVERLAY_CC, "bool ZanOverlayWidget::HideHostIntent(")
    assert 'last_overlay_request_.FindString("intent")' in hide and "*shown == intent && Hide()" in hide, "HideHostIntent checks the intent shown"
    code = HARNESS.replace("ITEM_PATCH_SLOT", "\n".join((READ_EDIT, READ_THEME, ITEM_PATCH))).replace("BRANCH_SLOT", BRANCH)
    compile_and_run(code, "space_theme_host_test")
    print("SPACE_THEME_HOST_TEST_OK")


if __name__ == "__main__":
    main()
