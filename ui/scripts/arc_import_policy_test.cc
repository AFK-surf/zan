// Offline ASan/UBSan test of zan_arc_import_policy.h: StorableSidebar.json /
// StorableArchiveItems.json / Bookmarks / Preferences shaped as Arc writes them
// on macOS and Windows, nested folders, cycles, broken input, unsafe URLs,
// several Arc profiles and repeated imports.
#include <cassert>
#include <cmath>
#include <limits>
#include <cstdio>
#include <sstream>
#include <optional>
#include <string>
#include <string_view>

#include "chrome/browser/ui/zan/zan_arc_import_policy.h"

using zan::SpaceTheme;
using zan::ValidateSpaceTheme;
using zan::arc::Json;

namespace {

// A small strict JSON reader for the fixtures (production uses Chromium's
// base::JSONReader and converts its result; see zan_arc_import.cc).
class Reader {
 public:
  explicit Reader(std::string_view s) : s_(s) {}
  std::optional<Json> Document() {
    std::optional<Json> v = Value(0);
    Space();
    if (!v || pos_ != s_.size()) {
      return std::nullopt;
    }
    return v;
  }

 private:
  void Space() {
    while (pos_ < s_.size() && std::string_view(" \t\r\n").find(s_.at(pos_)) !=
                                   std::string_view::npos) {
      ++pos_;
    }
  }
  bool Eat(char c) {
    Space();
    if (pos_ < s_.size() && s_.at(pos_) == c) {
      ++pos_;
      return true;
    }
    return false;
  }
  bool Literal(std::string_view word) {
    if (s_.substr(pos_, word.size()) == word) {
      pos_ += word.size();
      return true;
    }
    return false;
  }
  static void PutUtf8(std::string& out, unsigned cp) {
    if (cp < 0x80) {
      out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
      out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
      out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
      out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
  }
  std::optional<unsigned> Hex4() {
    if (pos_ + 4 > s_.size()) {
      return std::nullopt;
    }
    unsigned v = 0;
    for (int i = 0; i < 4; ++i) {
      const char c = s_.at(pos_++);
      v <<= 4;
      if (c >= '0' && c <= '9') v |= static_cast<unsigned>(c - '0');
      else if (c >= 'a' && c <= 'f') v |= static_cast<unsigned>(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F') v |= static_cast<unsigned>(c - 'A' + 10);
      else return std::nullopt;
    }
    return v;
  }
  std::optional<std::string> String() {
    if (!Eat('"')) {
      return std::nullopt;
    }
    std::string out;
    while (pos_ < s_.size()) {
      const char c = s_.at(pos_++);
      if (c == '"') {
        return out;
      }
      if (static_cast<unsigned char>(c) < 0x20) {
        return std::nullopt;
      }
      if (c != '\\') {
        out.push_back(c);
        continue;
      }
      if (pos_ >= s_.size()) {
        return std::nullopt;
      }
      const char e = s_.at(pos_++);
      switch (e) {
        case '"': case '\\': case '/': out.push_back(e); break;
        case 'b': out.push_back('\b'); break;
        case 'f': out.push_back('\f'); break;
        case 'n': out.push_back('\n'); break;
        case 'r': out.push_back('\r'); break;
        case 't': out.push_back('\t'); break;
        case 'u': {
          std::optional<unsigned> cp = Hex4();
          if (!cp) return std::nullopt;
          if (*cp >= 0xD800 && *cp < 0xDC00 && Literal("\\u")) {
            std::optional<unsigned> lo = Hex4();
            if (!lo || *lo < 0xDC00 || *lo > 0xDFFF) return std::nullopt;
            *cp = 0x10000 + ((*cp - 0xD800) << 10) + (*lo - 0xDC00);
          }
          PutUtf8(out, *cp);
          break;
        }
        default:
          return std::nullopt;
      }
    }
    return std::nullopt;
  }
  std::optional<Json> Value(size_t depth) {
    if (depth > zan::arc::kMaxJsonDepth) {
      return std::nullopt;
    }
    Space();
    Json j;
    if (pos_ >= s_.size()) {
      return std::nullopt;
    }
    const char c = s_.at(pos_);
    if (c == '{') {
      ++pos_;
      j.type = Json::Type::kDict;
      if (Eat('}')) return j;
      do {
        std::optional<std::string> k = String();
        if (!k || !Eat(':')) return std::nullopt;
        std::optional<Json> v = Value(depth + 1);
        if (!v) return std::nullopt;
        j.keys.push_back(*k);
        j.items.push_back(std::move(*v));
      } while (Eat(','));
      return Eat('}') ? std::optional<Json>(std::move(j)) : std::nullopt;
    }
    if (c == '[') {
      ++pos_;
      j.type = Json::Type::kList;
      if (Eat(']')) return j;
      do {
        std::optional<Json> v = Value(depth + 1);
        if (!v) return std::nullopt;
        j.items.push_back(std::move(*v));
      } while (Eat(','));
      return Eat(']') ? std::optional<Json>(std::move(j)) : std::nullopt;
    }
    if (c == '"') {
      std::optional<std::string> s = String();
      if (!s) return std::nullopt;
      j.type = Json::Type::kString;
      j.string = *s;
      return j;
    }
    if (Literal("true") || Literal("false")) {
      j.type = Json::Type::kBool;
      j.boolean = s_.at(pos_ - 1) == 'e' && s_.at(pos_ - 2) == 'u';
      return j;
    }
    if (Literal("null")) {
      return j;
    }
    const size_t start = pos_;
    while (pos_ < s_.size() &&
           std::string_view("+-0123456789.eE").find(s_.at(pos_)) != std::string_view::npos) {
      ++pos_;
    }
    if (pos_ == start) {
      return std::nullopt;
    }
    j.type = Json::Type::kNumber;
    std::istringstream number(std::string(s_.substr(start, pos_ - start)));
    if (!(number >> j.number) || !number.eof()) return std::nullopt;
    return j;
  }

  std::string_view s_;
  size_t pos_ = 0;
};

Json Parse(std::string_view text) {
  std::optional<Json> j = Reader(text).Document();
  assert(j);
  return std::move(*j);
}

// Arc 1.170 on macOS: main sidebar after the `global` marker, a Little Arc
// container before it, favorites for two Arc profiles, a space with a nested
// folder, a split view, a renamed tab, a tab with child tabs, unsafe URLs, a
// cycle, and Today tabs; a second space of a custom profile with emoji icon.
constexpr char kMacSidebar[] = R"JSON({
 "sidebarSyncState": {"container": {"value": {"topAppsContainerIDs": []}}},
 "sidebar": {"containers": [
  {"littleBrowser": {}},
  {"spaces": ["L1", {"id": "L1", "title": "Little", "containerIDs": ["unpinned", "LU"]}],
   "items": ["LU", {"id": "LU", "childrenIds": ["LT"], "data": {"itemContainer": {}}},
             "LT", {"id": "LT", "parentID": "LU", "childrenIds": [], "data": {"tab": {"savedURL": "https://little.example/"}}}]},
  {"global": {}},
  {"spaces": [
     "thebrowser.company.defaultPersonalSpaceID",
     {"id": "thebrowser.company.defaultPersonalSpaceID", "title": "",
      "profile": {"default": true},
      "containerIDs": ["pinned", "P1", "unpinned", "U1"],
      "customInfo": {"iconType": {"emoji_v2": "🏠"}, "windowTheme": {"background": {}}}},
     "S2",
     {"id": "S2", "title": "  Work\u0007 ",
      "profile": {"custom": {"_0": {"directoryBasename": "Profile 1", "machineID": "x"}}},
      "newContainerIDs": [{"unpinned": {"_0": {"shared": {}}}}, "U2", {"pinned": {}}, "P2"],
      "customInfo": {"windowTheme": {"background": {"single": {"_0": {"style": {"color": {"_0": {"blendedGradient": {"_0": {
        "baseColors": [{"red": 1.2, "green": 0.2, "blue": 0.2, "alpha": 1}, {"red": 0.2, "green": 0.4, "blue": 1, "alpha": 1}],
        "overlayColors": [{"red": 1.2, "green": 0.2, "blue": 0.2, "alpha": 1}, {"red": 0, "green": 0, "blue": 0, "alpha": 0}],
        "modifiers": {"intensityFactor": 0.7, "noiseFactor": 0.3}}}}}}}}}}}}],
   "topAppsContainerIDs": [{"default": true}, "TA", {"custom": {"_0": {"directoryBasename": "Profile 1"}}}, "TB"],
   "items": [
     "TA", {"id": "TA", "childrenIds": ["F1", "F2", "F3"], "data": {"itemContainer": {"containerType": {"topApps": {"_0": {"default": true}}}}}},
     "F1", {"id": "F1", "parentID": "TA", "title": null, "data": {"tab": {"savedURL": "https://mail.example.com/", "savedTitle": "Mail"}}},
     "F2", {"id": "F2", "parentID": "TA", "data": {"tab": {"savedURL": "javascript:alert(1)", "savedTitle": "Evil"}}},
     "F3", {"id": "F3", "parentID": "TA", "data": {"tab": {"savedURL": "https://cal.example.com/", "savedTitle": "Calendar"}}},
     "TB", {"id": "TB", "childrenIds": ["F4", "F5"], "data": {"itemContainer": {}}},
     "F4", {"id": "F4", "parentID": "TB", "data": {"tab": {"savedURL": "https://mail.example.com/", "savedTitle": "Mail again"}}},
     "F5", {"id": "F5", "parentID": "TB", "data": {"tab": {"savedURL": "", "currentURL": "https://docs.example.com/x", "savedTitle": "Docs"}}},
     "P1", {"id": "P1", "childrenIds": ["T1", "D1", "SV", "T9"], "data": {"itemContainer": {}}},
     "T1", {"id": "T1", "parentID": "P1", "title": "My Inbox", "childrenIds": ["T1c"], "data": {"tab": {"savedURL": "https://inbox.example.com/", "savedTitle": "Inbox (3)"}}},
     "T1c", {"id": "T1c", "parentID": "T1", "data": {"tab": {"savedURL": "https://inbox.example.com/thread", "savedTitle": "Thread"}}},
     "D1", {"id": "D1", "parentID": "P1", "title": "Reading", "childrenIds": ["D2", "T2"], "data": {"list": {}}},
     "D2", {"id": "D2", "parentID": "D1", "title": "Papers", "childrenIds": ["T3", "D1"], "data": {"list": {}}},
     "T2", {"id": "T2", "parentID": "D1", "data": {"tab": {"savedURL": "https://read.example.com/a", "savedTitle": "Article"}}},
     "T3", {"id": "T3", "parentID": "D2", "data": {"tab": {"savedURL": "file:///etc/passwd", "savedTitle": "Passwd"}}},
     "SV", {"id": "SV", "parentID": "P1", "childrenIds": ["T4", "T5"], "data": {"splitView": {"layoutOrientation": "horizontal"}}},
     "T4", {"id": "T4", "parentID": "SV", "data": {"tab": {"savedURL": "https://left.example.com/", "savedTitle": "Left"}}},
     "T5", {"id": "T5", "parentID": "SV", "data": {"tab": {"savedURL": "data:text/html,hi", "savedTitle": "Data"}}},
     "T9", {"id": "T9", "parentID": "P1", "data": {"tab": {"savedURL": "chrome://settings", "savedTitle": "Settings"}}},
     "U1", {"id": "U1", "childrenIds": ["T6"], "data": {"itemContainer": {}}},
     "T6", {"id": "T6", "parentID": "U1", "data": {"tab": {"savedURL": "https://today.example.com/", "savedTitle": "Today", "timeLastActiveAt": 787000000}}},
     "P2", {"id": "P2", "data": {"itemContainer": {}}},
     "T7", {"id": "T7", "parentID": "P2", "data": {"tab": {"savedURL": "https://work.example.com/", "savedTitle": "Work"}}},
     "U2", {"id": "U2", "childrenIds": [], "data": {"itemContainer": {}}}
   ]}
 ]}
})JSON";

// Arc on Windows (TheBrowserCompany.Arc_*): the same shape, spaces and items
// keyed by id in objects rather than flat lists.
constexpr char kWinSidebar[] = R"JSON({"sidebar": {"containers": [{"global": {}}, {
  "spaces": {"W1": {"id": "W1", "title": "Home", "containerIDs": ["pinned", "WP", "unpinned", "WU"],
    "customInfo": {"windowTheme": {"background": {"single": {"_0": {"style": {"color": {"_0": {"blendedSingleColor": {"_0": {
      "color": {"red": 0.5, "green": 0.5, "blue": 0.5}, "modifiers": {"intensityFactor": 2}}}}}}}}}}}}},
  "items": {"WP": {"id": "WP", "childrenIds": ["WT"]},
            "WT": {"id": "WT", "parentID": "WP", "data": {"tab": {"savedURL": "https://win.example.com/", "savedTitle": "Win"}}}},
  "topAppsContainerIDs": []}]}})JSON";

constexpr char kArchive[] = R"JSON({"items": [
  "A1", {"id": "A1", "archivedAt": 787000000.5, "reason": {"auto": {}},
         "source": {"space": {"_0": "S2"}},
         "sidebarItem": {"id": "X1", "title": null, "data": {"tab": {"savedURL": "https://old.example.com/", "savedTitle": "Old"}}}},
  "A2", {"id": "A2", "archivedAt": 787000001, "source": {"littleBrowser": {}},
         "sidebarItem": {"data": {"tab": {"savedURL": "https://little.example.com/"}}}},
  "A3", {"id": "A3", "archivedAt": 787000002, "source": {"space": {"_0": "S2"}},
         "sidebarItem": {"data": {"tab": {"savedURL": "javascript:void(0)"}}}},
  "A4", {"id": "A4", "archivedAt": 787000003, "source": {"littleArc": {}},
         "sidebarItem": {"data": {"tab": {"savedURL": "https://little-arc.example.com/", "savedTitle": "Little"}}}},
  "A5", {"id": "A5", "archivedAt": -1, "source": {"littleArc": {}},
         "sidebarItem": {"data": {"tab": {"savedURL": "https://no-time.example.com/"}}}},
  "A6", {"id": "A6", "archivedAt": 787000004, "source": {"littleArc": {}},
         "sidebarItem": {"data": {"tab": {"savedURL": "file:///etc/hosts"}}}}]})JSON";

constexpr char kBookmarks[] = R"JSON({"checksum": "x", "version": 1, "roots": {
  "bookmark_bar": {"type": "folder", "name": "Bookmarks bar", "children": [
     {"type": "url", "name": "Example", "url": "https://example.com/"},
     {"type": "folder", "name": "Dev", "children": [
        {"type": "url", "name": "Repo", "url": "https://git.example.com/"},
        {"type": "url", "name": "Bad", "url": "javascript:alert(1)"}]}]},
  "other": {"type": "folder", "name": "Other bookmarks", "children": [
     {"type": "url", "name": "", "url": "https://other.example.com/"}]},
  "synced": {"type": "folder", "name": "Mobile bookmarks", "children": []}}})JSON";

constexpr char kPreferences[] = R"JSON({
  "download": {"default_directory": "/Users/lin/Downloads/Arc", "prompt_for_download": true},
  "intl": {"accept_languages": "en-US,zh-CN,fr"},
  "spellcheck": {"dictionaries": ["en-US", "fr"]},
  "browser": {"enable_spellchecking": false, "theme": {"color": 3}},
  "translate": {"enabled": "yes"},
  "enable_do_not_track": true,
  "webkit": {"webprefs": {"default_font_size": 18, "default_fixed_font_size": 300}},
  "default_search_provider_data": {"template_url_data": {"url": "https://evil.example/?q={searchTerms}"}},
  "profile": {"password_manager_enabled": true}})JSON";

}  // namespace

int main() {
  using namespace zan::arc;

  // 1. macOS StorableSidebar.json.
  const Json mac = Parse(kMacSidebar);
  const Plan plan = ParseSidebar(mac);
  assert(plan.spaces.size() == 2);  // Little Arc skipped
  const Space& home = plan.spaces.at(0);
  assert(home.id == "arc-thebrowser.company.defaultPersonalSpaceID");
  assert(home.name == "Personal");
  // Loose pinned tabs (a tab's child follows it; split view inlined) in
  // "Pinned", then nested folders keeping their own name and parent_id.
  assert(home.folders.size() == 2);
  const Folder& pinned = home.folders.at(0);
  assert(pinned.name == "Pinned" && pinned.parent_id.empty() &&
         pinned.id == "arc-pinned-thebrowser.company.defaultPersonalSpaceID");
  assert(pinned.tabs.size() == 3);
  assert(pinned.tabs.at(0).title == "My Inbox" && pinned.tabs.at(0).url == "https://inbox.example.com/");
  assert(pinned.tabs.at(0).id == "arc-T1");
  assert(pinned.tabs.at(1).url == "https://inbox.example.com/thread");
  assert(pinned.tabs.at(2).url == "https://left.example.com/");
  const Folder& reading = home.folders.at(1);
  assert(reading.name == "Reading" && reading.parent_id.empty() && reading.id == "arc-D1");
  assert(reading.tabs.size() == 1 && reading.tabs.at(0).title == "Article");
  // Empty leaf subfolder "Papers" held only an unsafe file: URL and a cycle back to D1: dropped.
  assert(home.today.size() == 1 && home.today.at(0).url == "https://today.example.com/");
  assert(home.today.at(0).at_ms == (787000000.0 + kCocoaEpochSeconds) * 1000.0);
  const Space& work = plan.spaces.at(1);
  assert(work.name == "Work");  // control char and spaces cleaned
  assert(work.folders.size() == 1 && work.folders.at(0).tabs.at(0).url == "https://work.example.com/");  // parentID fallback
  assert(work.today.empty());
  assert(plan.pinned == 5 && plan.today == 1);
  // Favorites of both Arc profiles, deduplicated by URL, unsafe one dropped,
  // currentURL used when savedURL is empty.
  assert(plan.favorites.size() == 3);
  assert(plan.favorites.at(0).title == "Mail" && plan.favorites.at(1).title == "Calendar");
  assert(plan.favorites.at(2).url == "https://docs.example.com/x");

  // Times: Foundation seconds to ms since 1970; not finite, negative or past 2102: none.
  const Json times = Parse(R"({"a": 787000000, "b": -1, "c": 1e300, "d": "x"})");
  assert(CocoaMs(times.Get("a")) == (787000000.0 + kCocoaEpochSeconds) * 1000.0);
  assert(CocoaMs(times.Get("b")) == 0 && CocoaMs(times.Get("c")) == 0 && CocoaMs(times.Get("d")) == 0 && CocoaMs(nullptr) == 0);
  Json inf;
  inf.type = Json::Type::kNumber;
  inf.number = std::numeric_limits<double>::infinity();
  assert(CocoaMs(&inf) == 0);

  // Space colors: Arc's gradient (a repeated and a transparent color left out)
  // and its intensity and noise, as a Zan Space theme; no colors, no theme.
  assert(home.theme.points.empty());
  const SpaceTheme& theme = work.theme;
  assert(theme.points.size() == 2 && theme.mode == "auto");
  assert(theme.points.at(0).color == "#FF3333" && theme.points.at(1).color == "#3366FF");
  assert(theme.points.at(0).x == 0 && std::abs(theme.points.at(0).y - 0.3 / 0.56) < 1e-9);
  assert(std::abs(theme.points.at(1).x - 0.625) < 1e-9);
  SpaceTheme copy = theme;
  assert(theme.intensity == 0.7 && theme.grain == 0.3 && ValidateSpaceTheme(copy).empty());

  // 2. Windows: objects keyed by id.
  const Plan win = ParseSidebar(Parse(kWinSidebar));
  assert(win.spaces.size() == 1 && win.spaces.at(0).name == "Home");
  assert(win.spaces.at(0).folders.at(0).tabs.at(0).url == "https://win.example.com/");
  const SpaceTheme& gray = win.spaces.at(0).theme;  // one color; intensity clamped
  assert(gray.points.size() == 1 && gray.points.at(0).color == "#808080" && gray.intensity == 1);

  // 3. Broken or foreign input yields an empty plan, never a crash.
  assert(ParseSidebar(Json{}).spaces.empty());
  assert(ParseSidebar(Parse(R"({"sidebar": {"containers": [{"global": {}}]}})")).spaces.empty());
  assert(ParseSidebar(Parse(R"({"sidebar": {"containers": [{"global": {}}, {"spaces": 3, "items": "x"}]}})")).spaces.empty());
  assert(ParseSidebar(Parse(R"({"sidebar": {"containers": [{"global": {}}, {"spaces": ["S", {"title": "no id"}, "T", {"id": "T", "containerIDs": ["pinned"]}], "items": [1, null]}]}})")).spaces.size() == 1);
  assert(!Reader(R"({"sidebar": )").Document());
  assert(!Reader(std::string(200, '[')).Document());

  // 4. Deep nesting is cut at kMaxTreeDepth; a self-parented item is walked once.
  std::string deep = R"({"sidebar": {"containers": [{"global": {}}, {"spaces": ["S", {"id": "S", "containerIDs": ["pinned", "N0"]}], "items": [)";
  for (int i = 0; i < 40; ++i) {
    deep += "\"N" + std::to_string(i) + "\", {\"id\": \"N" + std::to_string(i) + "\", \"childrenIds\": [\"N" +
            std::to_string(i + 1) + "\"], \"data\": {\"list\": {}}, \"title\": \"L\"},";
  }
  deep += R"("N40", {"id": "N40", "data": {"tab": {"savedURL": "https://deep.example.com/"}}},
             "Z", {"id": "Z", "parentID": "Z", "childrenIds": ["Z"], "data": {"list": {}}}]}]}})";
  const Plan deep_plan = ParseSidebar(Parse(deep));
  assert(deep_plan.pinned == 0);

  // 5. Archive: only spaces that were imported, safe URLs, Cocoa time to ms.
  Plan with_archive = plan;
  AddArchive(Parse(kArchive), with_archive);
  assert(with_archive.archived.size() == 2);
  const Tab& old = with_archive.archived.at(0);
  assert(old.url == "https://old.example.com/" && old.title == "Old" && old.space_id == "arc-S2");
  assert(old.at_ms == (787000000.5 + kCocoaEpochSeconds) * 1000.0);
  assert(old.id.rfind("arc-a-", 0) == 0 && old.id.size() == 22);
  // Little Arc's archive (in no Space); its time and URL held to the same checks.
  const Tab& little = with_archive.archived.at(1);
  assert(little.url == "https://little-arc.example.com/" && little.title == "Little" && little.space_id.empty());
  assert(little.at_ms == (787000003 + kCocoaEpochSeconds) * 1000.0);

  // 6. Bookmarks from two Arc profiles: folders kept, URLs deduplicated.
  std::set<std::string> seen;
  std::vector<Bookmark> marks;
  AddBookmarks(Parse(kBookmarks), seen, marks);
  assert(marks.size() == 3);
  assert(marks.at(0).path == std::vector<std::string>{"Bookmarks bar"} && marks.at(0).title == "Example");
  assert((marks.at(1).path == std::vector<std::string>{"Bookmarks bar", "Dev"}));
  assert(marks.at(2).title == "https://other.example.com/");
  AddBookmarks(Parse(kBookmarks), seen, marks);  // the same file again (a second profile)
  assert(marks.size() == 3);
  AddBookmarks(Parse(R"({"roots": 5})"), seen, marks);
  AddBookmarks(Json{}, seen, marks);
  assert(marks.size() == 3);

  // 7. Preferences: the allow-list only, each value checked.
  const std::vector<Pref> prefs = ParsePreferences(Parse(kPreferences));
  std::vector<std::string> paths;
  for (const Pref& p : prefs) {
    paths.push_back(p.path);
  }
  assert((paths == std::vector<std::string>{
                       "download.default_directory", "download.prompt_for_download",
                       "intl.accept_languages", "spellcheck.dictionaries",
                       "browser.enable_spellchecking", "enable_do_not_track",
                       "webkit.webprefs.default_font_size"}));
  assert(prefs.at(6).value.number == 18);
  const std::vector<Pref> bad = ParsePreferences(Parse(R"({
    "download": {"default_directory": "relative/dir"},
    "intl": {"accept_languages": "en-US,<script>"},
    "spellcheck": {"dictionaries": ["en-US", 7]},
    "webkit": {"webprefs": {"default_font_size": 12.5}}})"));
  assert(bad.empty());
  assert(ParsePreferences(Parse(R"({"download": {"default_directory": "C:\\Users\\lin\\Downloads"}})")).size() == 1);
  // Never a network share (an SMB/NTLM reach-out on Windows), a ".." step or a control character.
  for (const char* dir : {R"("//attacker/share")", R"("/\\attacker/share")", R"("\\/attacker/share")", R"("\\\\attacker\\share")", R"("/Users/lin/../../etc")",
                          R"("C:\\Users\\..\\Windows")", R"("../escape")", R"("/tmp/a\u0007b")", R"("/tmp/..")"}) {
    assert(ParsePreferences(Parse(std::string(R"({"download": {"default_directory": )") + dir + "}}")).empty());
  }
  assert(ParsePreferences(Parse(R"({"download": {"default_directory": "/Users/lin/My..Files"}})")).size() == 1);
  assert(ParsePreferences(Parse(R"({"intl": {"accept_languages": "en-US,"}})")).empty());
  assert(ParsePreferences(Json{}).empty());

  // 8. Stable ids and titles.
  assert(StableId("arc-", "ABC-def_1.2") == "arc-ABC-def_1.2");
  assert(StableId("arc-", "a/b") == StableId("arc-", "a/b") && StableId("arc-", "a/b").size() == 20);
  assert(StableId("arc-", "a/b") != StableId("arc-", "a/c"));
  assert(CleanTitle("  \tHi\n ") == "Hi");
  const std::string long_title = CleanTitle(std::string(kMaxTitleBytes - 1, 'a') + "\xE4\xBD\xA0");
  assert(long_title.size() == kMaxTitleBytes - 1);

  // 9. Importing twice changes nothing: same plan, same ids; favorites that
  // already sit in Zan update in place, new ones only fill free slots.
  const Plan again = ParseSidebar(Parse(kMacSidebar));
  assert(again.spaces.size() == plan.spaces.size());
  for (size_t i = 0; i < plan.spaces.size(); ++i) {
    assert(again.spaces.at(i).id == plan.spaces.at(i).id);
    assert(again.spaces.at(i).folders.size() == plan.spaces.at(i).folders.size());
    for (size_t f = 0; f < plan.spaces.at(i).folders.size(); ++f) {
      assert(again.spaces.at(i).folders.at(f).id == plan.spaces.at(i).folders.at(f).id);
    }
  }
  // Markers: a custom profile's directory, a tagged object's tag, a string.
  const Json custom = Parse(R"({"custom": {"_0": {"directoryBasename": "Profile 1"}}})");
  const Json tagged = Parse(R"({"default": true})");
  const Json word = Parse(R"("pinned")");
  const Json odd = Parse("[1]");
  assert(MarkerKey(&custom) == "Profile 1" && MarkerKey(&tagged) == "default" && MarkerKey(&word) == "pinned");
  assert(MarkerKey(nullptr).empty() && MarkerKey(&odd).empty());
  // A favorite's id: "fav-" + 16 hex digits of the URL's FNV-1a, as zan_invar_sidebar.cc's FavoriteIdForUrl.
  assert(StableId("fav-", "https://mail.example.com/").size() == 20);
  assert(StableId("fav-", "") == "fav-cbf29ce484222325");  // FNV-1a offset basis

  // 10. Only the kinds switched on: bookmarks alone touch nothing else; archive without Spaces names no Space.
  {
    Plan only = ParseSidebar(Parse(kMacSidebar));
    AddArchive(Parse(kArchive), only);
    std::vector<Bookmark> keep = marks;
    std::vector<Pref> no_prefs = ParsePreferences(Parse(kPreferences));
    KeepOnly(Kinds{false, false, true, false, false}, only, keep, no_prefs);
    assert(only.spaces.empty() && only.favorites.empty() && only.archived.empty() && no_prefs.empty());
    assert(keep.size() == marks.size());
    Plan arch = ParseSidebar(Parse(kMacSidebar));
    AddArchive(Parse(kArchive), arch);
    std::vector<Bookmark> none_marks = marks;
    std::vector<Pref> some = ParsePreferences(Parse(kPreferences));
    KeepOnly(Kinds{false, true, false, true, true}, arch, none_marks, some);
    assert(arch.spaces.empty() && none_marks.empty() && arch.favorites.size() == 3 && some.size() == 7);
    assert(arch.archived.size() == 3);  // Arc's archive, Little Arc's and the Today tab, under no Space
    for (const Tab& t : arch.archived) assert(t.space_id.empty());
    Plan all = ParseSidebar(Parse(kMacSidebar));
    std::vector<Bookmark> m2 = marks;
    std::vector<Pref> p2;
    KeepOnly(Kinds{}, all, m2, p2);
    assert(all.spaces.size() == 2 && all.spaces.at(0).today.empty() && all.archived.size() == 1 &&
           all.archived.at(0).space_id == "arc-thebrowser.company.defaultPersonalSpaceID");
  }

  // 11. Nested folders preserve parent_id and original names (no "Parent / Child" flattening);
  // an empty parent with non-empty descendants is kept, while an empty leaf folder is pruned.
  {
    const char* kNestedSidebar = R"({
      "sidebar": {
        "containers": [
          {"global": {}},
          {
            "spaces": [
              {"id": "S1", "title": "Dev", "containerIDs": ["pinned", "P1", "unpinned", "U1"]}
            ],
            "items": [
              "P1", {"id": "P1", "childrenIds": ["F_ROOT"]},
              "F_ROOT", {"id": "F_ROOT", "parentID": "P1", "title": "Swift Refs", "data": {"list": {}}, "childrenIds": ["F_BLOGS", "F_EMPTY", "F_REPOS"]},
              "F_BLOGS", {"id": "F_BLOGS", "parentID": "F_ROOT", "title": "blogs", "data": {"list": {}}, "childrenIds": ["F_DEEP", "T_B1"]},
              "F_DEEP", {"id": "F_DEEP", "parentID": "F_BLOGS", "title": "2026", "data": {"list": {}}, "childrenIds": ["T_D1"]},
              "F_EMPTY", {"id": "F_EMPTY", "parentID": "F_ROOT", "title": "Empty", "data": {"list": {}}, "childrenIds": []},
              "F_REPOS", {"id": "F_REPOS", "parentID": "F_ROOT", "title": "Reference Repos", "data": {"list": {}}, "childrenIds": ["T_R1"]},
              "T_B1", {"id": "T_B1", "parentID": "F_BLOGS", "title": "Swift Blog", "data": {"tab": {"savedURL": "https://swift.org/blog/"}}},
              "T_D1", {"id": "T_D1", "parentID": "F_DEEP", "title": "Deep Post", "data": {"tab": {"savedURL": "https://swift.org/2026/"}}},
              "T_R1", {"id": "T_R1", "parentID": "F_REPOS", "title": "Swift Repo", "data": {"tab": {"savedURL": "https://github.com/swiftlang/swift"}}}
            ]
          }
        ]
      }
    })";
    const Plan nested = ParseSidebar(Parse(kNestedSidebar));
    assert(nested.spaces.size() == 1);
    const auto& fs = nested.spaces.at(0).folders;
    assert(fs.size() == 4);  // Swift Refs (kept for descendants), blogs, 2026, Reference Repos; Empty & Pinned dropped
    assert(fs.at(0).id == "arc-F_ROOT" && fs.at(0).name == "Swift Refs" && fs.at(0).parent_id.empty() && fs.at(0).tabs.empty());
    assert(fs.at(1).id == "arc-F_BLOGS" && fs.at(1).name == "blogs" && fs.at(1).parent_id == "arc-F_ROOT" && fs.at(1).tabs.size() == 1);
    assert(fs.at(2).id == "arc-F_DEEP" && fs.at(2).name == "2026" && fs.at(2).parent_id == "arc-F_BLOGS" && fs.at(2).tabs.size() == 1);
    assert(fs.at(3).id == "arc-F_REPOS" && fs.at(3).name == "Reference Repos" && fs.at(3).parent_id == "arc-F_ROOT" && fs.at(3).tabs.size() == 1);
    assert(nested.pinned == 3);
  }

  std::puts("arc_import_policy_test: all assertions passed");
  return 0;
}
