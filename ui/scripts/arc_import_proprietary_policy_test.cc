// Offline C++20 gate for the policy used by the Chromium importer.
#include "chrome/browser/ui/zan/zan_arc_import_extra_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_proprietary_policy.h"

#include <cassert>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <random>

namespace {
using zan::arc::Json;
using namespace zan::arc::assets;
using Type = Json::Type;
Json S(std::string s) {
  Json j;
  j.type = Type::kString;
  j.string = std::move(s);
  return j;
}
Json B(bool b) {
  Json j;
  j.type = Type::kBool;
  j.boolean = b;
  return j;
}
Json N(double n) {
  Json j;
  j.type = Type::kNumber;
  j.number = n;
  return j;
}
Json L(std::initializer_list<Json> items) {
  Json j;
  j.type = Type::kList;
  j.items = items;
  return j;
}
Json D(std::initializer_list<std::pair<std::string, Json>> fields) {
  Json j;
  j.type = Type::kDict;
  for (auto& [key, value] : fields) {
    j.keys.push_back(key);
    j.items.push_back(value);
  }
  return j;
}

void BoostCases() {
  namespace fs = std::filesystem;
  assert(!BoostFile("styles.css", false, kMaxBoostFile + 1));
  assert(!BoostFile("../styles.css", false, 10));
  assert(!BoostFile("background.js", false, 10));
  assert(!BoostFile("content.js", false, 10));
  assert(BoostFile("styles.css", false, kMaxBoostFile));
  const auto dir = fs::temp_directory_path() / ("zan-css-" + std::to_string(std::random_device{}()));
  assert(fs::create_directory(dir));
  std::ofstream(dir / "content.js") << "alert(1)";
  std::error_code ec;
  fs::create_symlink(dir / "content.js", dir / "styles.css", ec);
#if defined(_WIN32)
  if (ec) assert(!BoostFile("styles.css", true, 8));  // unprivileged runners
  else
#endif
  {
    assert(!ec && !BoostFile("styles.css", fs::is_symlink(dir / "styles.css"), 8));
  }
  fs::remove_all(dir);
  auto config = [](std::string path, bool enabled, bool style) {
    return D({{"extensionEnabled", B(enabled)},
              {"components", D({{"contentStylesheet", D({{"enabled", B(style)}, {"path", S(path)}})}})}});
  };
  auto entry = [](std::string file, std::string match) {
    return D({{"css", L({S(file)})}, {"matches", L({S(match)})}, {"js", L({S("content.js")})}});
  };
  auto m = D({{"content_scripts", L({entry("styles.css", "https://EXAMPLE.org/*"),
                                      entry("styles.css", "http://example.org/"),
                                      entry("styles.css", "https://*/*"),
                                      entry("styles.css", "ftp://x.test/*"),
                                      entry("content.js", "https://js.test/*")})}});
  Boosts boosts;
  size_t bytes = 0;
  for (auto path : {"content.js", "../styles.css", "/styles.css"})
    AddBoost(config(path, true, true), m, "invalid", boosts, bytes);
  assert(boosts.empty());
  std::string css(zan::kMaxBoostCustomCssBytes - 1, 'a');
  css += "🌈";
  AddBoost(config("styles.css", true, false), m, css, boosts, bytes);
  AddBoost(config("styles.css", true, true), m, "again", boosts, bytes);
  assert(boosts.size() == 1 && !boosts.at("example.org").enabled);
  assert(bytes == zan::kMaxBoostCustomCssBytes - 1 && boosts.begin()->second.custom_css.size() == bytes);
  boosts.clear();
  AddBoost(config("./styles.css", true, true), m, std::string("a\0b", 3), boosts, bytes);
  assert(boosts.begin()->second.enabled && boosts.begin()->second.custom_css == "ab");
  boosts.clear();
  AddBoost(config("styles.css", false, true), m, std::string(65536, 'a'), boosts, bytes);
  assert(!boosts.begin()->second.enabled && boosts.begin()->second.custom_css.size() == 32768);
  assert(BoostHost("example.org").empty() && BoostHost("https://a@b.test/").empty());
  assert(BoostHost("javascript://bad/").empty());
  assert(BoostHost("*://EXAMPLE.org/*") == "example.org");
  for (auto match : {"<all_urls>", "*://*/*", "*://*.site.test/*", "https://*.site.test/*"})
    assert(BoostHost(match).empty());
}

void RoutingCases() {
  auto component = [](std::string op, std::string pattern) {
    Json match = D({{"_0", D({{op, D({})}})}, {"_1", S(pattern)}});
    return D({{"id", S("c1")}, {"componentType", D({{"urlMatch", match}})}});
  };
  auto rule = [](std::string id, Json src) {
    Json nested = D({{"space", D({{"_0", S("A")}})}});
    Json destination = D({{"space", D({{"_0", nested}})}});
    return D({{"id", S(id)}, {"destination", destination}, {"sourceComponents", src}});
  };
  Json good = component("contains", "example.org");
  Json r = rule("abc", L({good}));
  Json root = D({{"rules", L({r, r, rule("", L({good})), rule("2", L({good, component("other", "x")})),
                                rule("3", L({component("contains", "x\ny")})), rule("4", L({}))})}});
  auto rules = Routes(root);
  assert(rules.size() == 1 && rules.front().id == "arc-atc-abc" && rules.front().space == "arc-A");
  assert(rules.front().components.front().pattern == "example.org");
  assert(Routes(root).front().id == rules.front().id && Routes(Json{}).empty());
}

void SearchCases() {
  auto cache = D({{"Profile 1", D({})}, {"Default", D({})}, {"../bad", D({})},
                  {"..", D({})}, {"C:bad", D({})}, {"x\\bad", D({})}, {"dir/file", D({})}});
  auto state = D({{"profile", D({{"info_cache", cache}})}});
  assert(Profiles(&state) == (std::set<std::string>{"Default", "Profile 1"}));
  assert(Profiles(nullptr) == std::set<std::string>{"Default"});
  Engine e{"Go", "Go", "https://example.org/?q={searchTerms}"};
  assert(CustomSearch(0, e, 1) && !CustomSearch(1, e, 1));
  assert(!CustomSearch(0, e, 0) && !CustomSearch(0, e, 2));
  assert(SearchUrlTemplate("https://github.com/search?q=%s") == "https://github.com/search?q={searchTerms}");
  assert(SearchUrlTemplate("https://x.test/%s/%s") == "https://x.test/{searchTerms}/{searchTerms}");
  assert(SearchUrlTemplate(e.url) == e.url && SearchUrlTemplate("https://x.test/a%20b") == "https://x.test/a%20b");
  assert(SearchUrlTemplate("https://x.test/%s?q={searchTerms}") == "https://x.test/%s?q={searchTerms}");
  assert(CanAddSearch(499, false) && !CanAddSearch(500, false) && !CanAddSearch(0, true));
  for (auto key : {"", " ", "go\r", "a\tb", "x\177"})
    assert(!CustomSearch(0, {key, "", e.url}, 1));
  for (auto url : {"https://", "file:///etc", "javascript:evil", "https:///x", "http://u:p@x", "http://x\ny"})
    assert(!CustomSearch(0, {"safe", "", url}, 1));
}

void SpaceCases() {
  auto icon = [](std::string emoji, std::string name) {
    Json type = D({{"emoji_v2", S(emoji)}, {"emoji", N(12)}, {"icon", S(name)}});
    return D({{"id", S("A")}, {"customInfo", D({{"iconType", type}})}});
  };
  assert(SpaceIcon(icon("👩🏽‍💻", "house")) == "👩🏽‍💻");
  assert(SpaceIcon(icon("", "house.circle.fill")) == "icon:home");
  assert(SpaceIcon(icon("", "bolt")) == "icon:zap");
  assert(SpaceIcon(icon("", "paintbrush")) == "icon:palette");
  assert(SpaceIcon(icon("", "music.note")).empty());
  assert(SpaceIcon(icon("", "ellipse")).empty());  // Arc default dot
  assert(Emoji("1️⃣") && Emoji("❤️") && Emoji("🌍") && Emoji("🇨🇳"));
  for (auto bad : {"", "1", "icon:home", "abc", "👍👍", "🌍 ", "🌍\u2066", "🌍\u200d", "\xc0\x80",
                   "\xed\xa0\x80", "\xf4\x90\x80\x80", "\xf0\x9f"}) assert(!Emoji(bad));
  assert(!Emoji(std::string(65, 'a')));
  Json list = L({D({{"global", D({})}}), D({{"spaces", L({S("A"), icon("⭐", "")})}})});
  assert(Icons(D({{"sidebar", D({{"containers", list}})}})).at("A") == "⭐");
  auto width = [](double v) {
    Json prefs = D({{"sidebarWidth", N(v)}, {"sidebarMode", S("noChrome")}});
    return Width(L({D({{"sidebarViewPreferences", prefs}})}), 126, 400);
  };
  assert(width(235) == 235 && width(-1) == 126 && width(403) == 400 && width(420) == 400);
  assert(!width(std::numeric_limits<double>::quiet_NaN()) && !Width(Json{}, 126, 400));
}
}  // namespace

int main() {
  const auto legacy = zan::arc::Select([](const char*) { return std::optional<bool>(); });
  assert(legacy.core.spaces && legacy.core.settings && !legacy.core.boosts &&
         !legacy.core.atc_rules && !legacy.core.search_engines && !legacy.history && !legacy.passwords);
  const auto selected = zan::arc::Select([](std::string_view k) {
    return std::optional<bool>(k == "boosts" || k == "atcRules" || k == "searchEngines" || k == "history");
  });
  assert(selected.core.boosts && selected.core.atc_rules && selected.core.search_engines &&
         selected.history && !selected.passwords && !selected.core.settings && !selected.core.spaces);
  BoostCases();
  RoutingCases();
  SearchCases();
  SpaceCases();
  std::puts("Arc proprietary import policy passed");
}
