// Offline tests of Arc selection, history, extensions and completion policy.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "chrome/browser/ui/zan/zan_arc_import_extra_policy.h"

using zan::arc::Json;

namespace {
// --- JSON fixtures --------------------------------------------------------------------
struct Parse {
  std::string_view s;
  size_t i = 0;
  void Ws() {
    while (i < s.size() && (s[i] == ' ' || s[i] == '\n')) ++i;
  }
  std::string Str() {
    std::string out;
    for (++i; s[i] != '"'; ++i) out.push_back(s[i]);
    ++i;
    return out;
  }
  Json Value() {
    Ws();
    Json j;
    if (s[i] == '{' || s[i] == '[') {
      const bool dict = s[i] == '{';
      j.type = dict ? Json::Type::kDict : Json::Type::kList;
      for (++i, Ws(); s[i] != (dict ? '}' : ']'); Ws()) {
        if (dict) {
          j.keys.push_back(Str());
          Ws();
          ++i;  // ':'
        }
        j.items.push_back(Value());
        Ws();
        if (s[i] == ',') ++i;
      }
      ++i;
    } else if (s[i] == '"') {
      j.type = Json::Type::kString;
      j.string = Str();
    } else if (s.substr(i, 4) == "true" || s.substr(i, 5) == "false") {
      j.type = Json::Type::kBool;
      j.boolean = s[i] == 't';
      i += j.boolean ? 4 : 5;
    } else {
      j.type = Json::Type::kNumber;
      size_t used = 0;
      j.number = std::stod(std::string(s.substr(i)), &used);
      i += used;
    }
    return j;
  }
};
Json J(std::string_view s) {
  return Parse{s}.Value();
}

void TestExtensions() {
  const char* kA = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
  std::vector<zan::arc::Extension> list;
  // Arc's Secure Preferences as found on a real Mac: `state` missing on enabled ones, `active_bit` false, `{}` left
  // behind by uninstalls, the name in the manifest (or a __MSG_ key).
  zan::arc::AddExtensions(J(R"({"extensions": {"settings": {
    "cjpalhdlnbpafiamejdnhcphjbkeiagm": {"location": 1, "from_webstore": true, "active_bit": false,
      "was_installed_by_default": false, "was_installed_by_oem": false,
      "manifest": {"name": "uBlock Origin", "update_url": "https://clients2.google.com/service/update2/crx"},
      "path": "cjpalhdlnbpafiamejdnhcphjbkeiagm/1.60_0"},
    "aapbdbdomjkkjkaonfhkkikfgjllcleb": {"location": 1, "from_webstore": true, "active_bit": false,
      "manifest": {"name": "__MSG_appName__", "update_url": "https://clients2.google.com/service/update2/crx"},
      "path": "aapbdbdomjkkjkaonfhkkikfgjllcleb/2.0.16_0"},
    "eimadpbcbfnmbkopoojfekhnkhdbieeh": {"location": 1, "creation_flags": 9, "disable_reasons": [], "state": 1,
      "manifest": {"name": "Dark Reader", "update_url": "http://clients2.google.com/service/update2/crx"}},
    "dhdgffkkebhmkfjojejmpbldmpobfkfo": {"location": 1, "from_webstore": true, "disable_reasons": [1],
      "manifest": {"name": "Disabled", "update_url": "https://clients2.google.com/service/update2/crx"}},
    "gighmmpiobklfepjocnamgkkbiglidom": {"location": 1, "from_webstore": true, "state": 0,
      "manifest": {"name": "Old off", "update_url": "https://clients2.google.com/service/update2/crx"}},
    "fhbjgbiflinjbdggehcddcbncdddomop": {"location": 1, "from_webstore": true, "disable_reasons": 0,
      "manifest": {"name": "Postman", "update_url": "https://clients2.google.com/service/update2/crx"}},
    "mhjfbmdgcfjbbpaeojofohoefgiehjai": {"location": 5, "from_webstore": true,
      "manifest": {"name": "Component", "update_url": "https://clients2.google.com/service/update2/crx"}},
    "ghbmnnjooekpmoecnnnilnnbdlolhkhi": {"location": 1, "from_webstore": true, "was_installed_by_default": true,
      "manifest": {"name": "By default", "update_url": "https://clients2.google.com/service/update2/crx"}},
    "nmmhkkegccagdldgiimedpiccmgmieda": {"location": 1, "creation_flags": 136,
      "manifest": {"name": "Default by flag", "update_url": "https://clients2.google.com/service/update2/crx"}},
    "pkedcjkdefgpdelpbcmbmeomcjbeemfm": {"location": 4, "manifest": {"name": "Unpacked"}},
    "fmkadmapgofadopljbjfkapdkoienihi": {"location": 1, "from_webstore": false,
      "manifest": {"name": "Sideloaded", "update_url": "https://clients2.google.com/service/update2/crx"}},
    "bmnlcjabgnpnenekpadlanbbkooimhnj": {"location": 1, "from_webstore": true,
      "manifest": {"name": "Other store", "update_url": "https://edge.microsoft.com/extensionwebstorebase/v1/crx"}},
    "hdokiejnpimakedhajhdlcegeplioahd": {"location": 7, "from_webstore": true,
      "manifest": {"name": "Policy", "update_url": "https://clients2.google.com/service/update2/crx"}},
    "lpcaedmchfhocbbapmcbpinfpgnhiddi": {},
    "NOT-AN-ID": {"location": 1, "from_webstore": true,
      "manifest": {"name": "Bad id", "update_url": "https://clients2.google.com/service/update2/crx"}},
    "qqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqq": {"location": 1, "from_webstore": true,
      "manifest": {"name": "Bad letters", "update_url": "https://clients2.google.com/service/update2/crx"}},
    "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa": "not a dict",
    "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb": {"location": 1e300, "creation_flags": -1e300, "state": 1e300}
  }}})"),
                          list);
  // Then Preferences: one already seen keeps its first entry.
  zan::arc::AddExtensions(J(R"({"extensions": {"settings": {"eimadpbcbfnmbkopoojfekhnkhdbieeh":
    {"location": 1, "from_webstore": true, "manifest": {"name": "Dark Reader copy",
     "update_url": "https://clients2.google.com/service/update2/crx"}}}}})"),
                          list);
  zan::arc::AddExtensions(J(R"({"extensions": 3})"), list);
  zan::arc::AddExtensions(J(R"([])"), list);
  assert(list.size() == 5);
  assert(list[1].name.empty() && list[1].path == "aapbdbdomjkkjkaonfhkkikfgjllcleb/2.0.16_0");
  // Its manifest's __MSG_ name, looked up case-insensitively.
  const Json messages = J(R"({"other": {"message": "x"}, "APPNAME": {"message": " Google Translate "}})");
  assert(zan::arc::LocalizedName(J(R"({"name": "__MSG_appName__"})"), nullptr).empty());
  assert(zan::arc::LocalizedName(J(R"({"name": "__MSG_missing__"})"), &messages).empty());
  list[1].name = zan::arc::LocalizedName(J(R"({"name": "__MSG_appName__"})"), &messages);
  assert(list[1].name == "Google Translate");
  assert(zan::arc::LocalizedName(J(R"({"name": "Plain"})"), nullptr) == "Plain");
  assert(zan::arc::LocalizedName(J(R"({"name": "__MSG___"})"), &messages) == "__MSG___");
  list.push_back({kA, "", ""});
  list.push_back({kA, "second", ""});
  const std::vector<zan::arc::Extension> done = zan::arc::FinishExtensions(list);
  std::vector<std::string> names;
  for (const auto& e : done) names.push_back(e.name);
  assert((names == std::vector<std::string>{kA, "Dark Reader", "Google Translate", "Postman", "uBlock Origin"}));
  assert(done[1].id == "eimadpbcbfnmbkopoojfekhnkhdbieeh");

  // Profiles from Local State; "Default" alone without one.
  auto dirs = zan::arc::ProfileDirs(nullptr);
  assert((dirs == std::vector<std::string>{"Default"}));
  const Json state = J(R"({"profile": {"info_cache": {"Profile 1": {}, "Default": {}, "../x": {}, ".hidden": {},
                         "a/b": {}, "": {}, "Profile 2": {"name": "Work"}}}})");
  dirs = zan::arc::ProfileDirs(&state);
  assert((dirs == std::vector<std::string>{"Default", "Profile 1", "Profile 2"}));
  const Json empty_cache = J(R"({"profile": {"info_cache": {}}})");
  assert((zan::arc::ProfileDirs(&empty_cache) == std::vector<std::string>{"Default"}));
  std::vector<zan::arc::Extension> many;
  for (int i = 0; i < 300; ++i) {
    std::string id(32, 'a');
    id[0] = static_cast<char>('a' + i % 16), id[1] = static_cast<char>('a' + i / 16 % 16);
    id[2] = static_cast<char>('a' + i / 256);
    many.push_back({id, "n" + std::to_string(1000 + i), ""});
  }
  assert(zan::arc::FinishExtensions(many).size() == zan::arc::kMaxExtensions);
  assert(zan::arc::IsLocaleDir("en") && zan::arc::IsLocaleDir("pt_BR") && !zan::arc::IsLocaleDir("..") &&
         !zan::arc::IsLocaleDir("e") && !zan::arc::IsLocaleDir("en/../x"));

  std::vector<std::string> ids = {kA, kA, "cjpalhdlnbpafiamejdnhcphjbkeiagm"};
  assert(zan::arc::CheckInstallIds(ids).empty() && ids.size() == 2);
  ids = {kA, "cjpalhdlnbpafiamejdnhcphjbkeiagq"};
  assert(zan::arc::CheckInstallIds(ids) == "invalid_extension_id");
  ids = {std::string(31, 'a')};
  assert(zan::arc::CheckInstallIds(ids) == "invalid_extension_id");
  ids.clear();
  assert(zan::arc::CheckInstallIds(ids).empty() && ids.empty());
  for (const auto& e : many) ids.push_back(e.id);
  assert(zan::arc::CheckInstallIds(ids) == "too_many_extensions");
  ids.resize(50);
  assert(zan::arc::CheckInstallIds(ids).empty());
}

void TestHistory() {
  using zan::arc::kDayUs;
  const int64_t now = zan::arc::kUnixEpochUs + 1'765'000'000'000'000;  // late 2025
  auto v = zan::arc::TakeVisit("https://example.com/a", " Title\n", 3, 1, now - kDayUs, now);
  assert(v && v->url == "https://example.com/a" && v->title == "Title" && v->visits == 3 && v->typed == 1 &&
         v->time_us == now - kDayUs);
  v = zan::arc::TakeVisit("http://x.test/", "", 0, -4, now, now);
  assert(v && v->title == "http://x.test/" && v->visits == 1 && v->typed == 0);
  v = zan::arc::TakeVisit("https://y.test/", "t", INT64_MAX, INT64_MAX, now, now);
  assert(v && v->visits == 1'000'000 && v->typed == 1'000'000);
  assert(zan::arc::TakeVisit("https://y.test/", "t", 1, 0, now - 90 * kDayUs, now));
  for (const int64_t t : {now - 91 * kDayUs, now + 2 * kDayUs, int64_t{0}, int64_t{-1}, INT64_MIN, INT64_MAX}) {
    assert(!zan::arc::TakeVisit("https://y.test/", "t", 1, 0, t, now));
  }
  for (const char* url : {"javascript:alert(1)", "file:///etc/passwd", "chrome://settings", "data:text/html,x", ""}) {
    assert(!zan::arc::TakeVisit(url, "t", 1, 0, now, now));
  }
  assert(!zan::arc::TakeVisit("https://y.test/", "t", 1, 0, now, 0));  // no clock, nothing
}

void TestSelection() {
  auto select = [](std::string_view input) {
    const Json params = J(input);
    return zan::arc::Select([&](const char* key) -> std::optional<bool> {
      const Json* v = params.Get(key);
      if (!v || v->type != Json::Type::kBool) return std::nullopt;
      return v->boolean;
    });
  };
  const auto legacy = select(R"({"spaces":true,"favorites":false,"bookmarks":false,"archive":true,"settings":true})");
  assert(legacy.core.spaces && !legacy.core.favorites && !legacy.core.bookmarks && legacy.core.archive &&
         legacy.core.settings && !legacy.history && !legacy.passwords);
  for (const auto* json : {"{}", R"({"history":"true","passwords":1})", R"({"history":[],"passwords":{}})",
                           R"({"history":false,"passwords":false})"}) {
    const auto x = select(json);
    assert(x.core.spaces && x.core.favorites && x.core.bookmarks && x.core.archive && x.core.settings);
    assert(!x.history && !x.passwords);
  }
  const auto both = select(R"({"history":true,"passwords":true})");
  assert(both.history && both.passwords);
  assert(!select(R"({"history":true})").passwords && !select(R"({"passwords":true})").history);
}

void TestReplyOwnership() {
  struct Profile {
    bool closing = false;
    bool ShutdownStarted() const { return closing; }
  };
  auto a = std::make_shared<Profile>();
  auto b = std::make_shared<Profile>();
  std::weak_ptr<Profile> active = a, source = a, target = a;
  auto can_reply = [&](bool run) {
    return zan::arc::CanReply(run, active.lock().get(), source.lock().get(), target.lock().get());
  };
  assert(can_reply(true) && can_reply(false));
  active = b;
  source.reset();
  assert(!can_reply(true) && !can_reply(false));
  active = a;
  assert(can_reply(true) && !can_reply(false));  // the run survives, the preview does not
  a->closing = true;
  assert(!can_reply(true));
  a.reset();
  active = a = std::make_shared<Profile>();
  assert(!can_reply(true));  // same ID, original instance destroyed
  source = a;
  assert(can_reply(false) && !can_reply(true));  // next scan
  target = a;
  assert(can_reply(true));  // next run
  active.reset();
  assert(!can_reply(true) && !can_reply(false));
}

void TestRead() {
  using zan::arc::QueryResult;
  auto test = [](QueryResult first, bool copy_ok, QueryResult fallback, bool expected, int copies) {
    int copied = 0, runs = 0;
    const bool ok = zan::arc::ReadWithFallback(
        [&](bool retry) {
          ++runs;
          return retry ? fallback : first;
        },
        [&] {
          ++copied;
          return copy_ok;
        });
    assert(ok == expected && copied == copies && runs == 1 + (copies && copy_ok));
  };
  constexpr QueryResult empty{true, 0, 0}, full{true, 3, 0}, aborted{false, 1, 9};
  test(empty, true, full, true, 0);
  test(full, true, full, true, 0);
  test(aborted, true, full, false, 0);
  test({false, 0, 11}, true, full, false, 0);  // corrupt
  for (int code : {5, 6, 261, 262}) {
    test({false, 0, code}, true, full, true, 1);
    test({false, 0, code}, false, full, false, 1);
    test({false, 0, code}, true, aborted, false, 1);
    test({false, 1, code}, true, full, false, 0);
  }
}

void TestVisitWatermark() {
  struct Row {
    std::string url;
    int64_t time;
    int64_t last_visit() const { return time; }
  };
  using Rows = std::vector<Row>;
  using Profile = std::map<std::string, std::vector<int64_t>>;
  Profile a, b;
  auto run = [](Profile& dest, const Rows& rows, std::string& error) {
    return zan::arc::ImportVisits(
        rows,
        [&](const Row& r) -> std::optional<int64_t> {
          if (r.url == "lookup-error") return std::nullopt;
          return dest[r.url].empty() ? 0 : dest[r.url].back();
        },
        [&](const Rows& batch) {
          for (const auto& row : batch)
            if (row.url != "write-error") dest[row.url].push_back(row.time);
        },
        error);
  };
  std::string error;
  Rows rows{{"https://a.test/", 11}, {"https://b.test/", 11}};
  assert(run(a, rows, error) == 2 && run(a, rows, error) == 0);
  assert(run(b, rows, error) == 2);
  rows.front().time = 12;
  assert(run(a, rows, error) == 1 && run(a, rows, error) == 0);
  rows.front().time = 10;
  assert(run(a, rows, error) == 0 && a.at(rows.front().url).size() == 2 && b.at(rows.front().url).size() == 1);
  assert(error.empty());
  assert(run(a, {{"lookup-error", 15}}, error) == 0 && error == "history_lookup_failed");
  assert(run(a, {{"write-error", 20}, {"https://b.test/", 20}}, error) == 1 && error == "history_write_failed");
}

void TestPreviewAndOutcome() {
  using namespace zan::arc;
  std::vector<Extension> input, out;
  for (size_t i = 0; i < 500; ++i) {
    std::string id(32, 'a');
    id[0] += i % 16;
    id[1] += i / 16 % 16;
    id[2] += i / 256;
    input.push_back({id, "", "dir"});
    input.push_back({id, "", "dir"});
  }
  size_t reads = 0;
  for (int i = 0; i < 32; ++i) AppendUnique(input, out, [&](Extension&) { ++reads; });
  assert(out.size() == kMaxExtensions && reads == kMaxExtensions);
  const auto first = out.front().id, last = out.back().id;
  assert(Offered({first, last}, {first}));
  assert(!Offered({first}, {first, last}) && !Offered({}, {first}));
  Outcome all;
  all.Record("skipped", 0);
  assert(!all.Dismiss() && !all.failed && !all.Partial());
  all.Record("error", 0);
  assert(!all.Dismiss() && all.failed && !all.Partial());
  all.Record("done", 1);
  assert(!all.Dismiss() && all.Partial());
  Outcome partial;
  partial.Record("error", 2);
  assert(partial.failed && partial.Partial() && !partial.Dismiss());
  Outcome good;
  good.Record("done", 0);
  good.Record("skipped", 0);
  assert(good.Dismiss() && !good.failed && !good.Partial());
}

void TestMissingTerminalCategories() {
  using namespace zan::arc;
  assert(IsTerminalProgressStatus("done"));
  assert(IsTerminalProgressStatus("error"));
  assert(IsTerminalProgressStatus("skipped"));
  assert(IsTerminalProgressStatus("denied"));
  assert(!IsTerminalProgressStatus(""));
  assert(!IsTerminalProgressStatus("running"));

  const std::vector<std::string_view> expected = {
      "bookmarks", "history", "passwords", "cookies", "localStorage",
      "indexedDb", "sitePermissions", "addresses", "formHistory", "openTabs",
  };
  std::map<std::string, std::string> all_done;
  for (std::string_view c : expected) all_done[std::string(c)] = "done";
  assert(MissingTerminalCategories(expected, all_done).empty());

  // Simulates early exit after Secrets(): downstream checked categories have no entry,
  // and one category is still "running".
  const std::map<std::string, std::string> partial = {
      {"bookmarks", "error"},
      {"history", "running"},
      {"passwords", "error"},
      {"cookies", "denied"},
      {"localStorage", "skipped"},
  };
  const std::vector<std::string_view> missing = MissingTerminalCategories(expected, partial);
  const std::vector<std::string_view> want = {
      "history", "indexedDb", "sitePermissions", "addresses", "formHistory", "openTabs",
  };
  assert(missing == want);
}
}  // namespace

int main() {
  TestExtensions();
  TestHistory();
  TestSelection();
  TestReplyOwnership();
  TestRead();
  TestVisitWatermark();
  TestPreviewAndOutcome();
  TestMissingTerminalCategories();
  std::puts("arc_import_extra_policy_test: all assertions passed");
}
