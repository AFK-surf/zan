// Offline C++20 header-compatibility guard for all pure-policy import headers.
// Ensures every `zan_arc_import*_policy.h` can coexist in a single translation unit
// without symbol redefinitions, macro leaks, or overload ambiguities.

#include "chrome/browser/ui/zan/zan_arc_import_autofill_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_cookies_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_extdata_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_extra_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_firefox_passwords_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_firefox_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_firefox_sitedata_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_form_history_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_indexeddb_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_localstorage_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_open_tabs_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_passwords_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_proprietary_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_safari_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_site_permissions_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_zen_policy.h"

#include <cassert>
#include <cstdio>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace zan::arc;

Json MakeStr(std::string s) {
  Json j;
  j.type = Json::Type::kString;
  j.string = std::move(s);
  return j;
}

Json MakeDict(std::vector<std::pair<std::string, Json>> fields) {
  Json j;
  j.type = Json::Type::kDict;
  for (auto& [k, v] : fields) {
    j.keys.push_back(std::move(k));
    j.items.push_back(std::move(v));
  }
  return j;
}

Json MakeList(std::vector<Json> elems) {
  Json j;
  j.type = Json::Type::kList;
  j.items = std::move(elems);
  return j;
}

void TestMozLz4NoCollision() {
  static_assert(kMozLz4Magic.size() == 8);
  assert(kMozLz4Magic == std::string_view("mozLz40\0", 8));

  // Minimal valid mozLz4 block: 3-byte literal "hi!" (token 0x30).
  std::string payload(kMozLz4Magic);
  payload.append("\x03\x00\x00\x00\x30hi!", 8);

  std::string zen_out;
  assert(DecompressMozLz4(payload, zen_out));
  assert(zen_out == "hi!");
  assert(!DecompressMozLz4("bad", zen_out));

  std::string tabs_out;
  assert(DecompressOpenTabsMozLz4(payload, tabs_out) == OpenTabsStatus::kOk);
  assert(tabs_out == "hi!");
  assert(DecompressOpenTabsMozLz4("bad", tabs_out) == OpenTabsStatus::kReadFailed);
}

void TestSafariBookmarksEntry() {
  std::vector<std::pair<std::string, Json>> uri_dict_fields;
  uri_dict_fields.emplace_back("title", MakeStr("Example"));

  std::vector<std::pair<std::string, Json>> leaf_fields;
  leaf_fields.emplace_back("WebBookmarkType", MakeStr(std::string(kSafariTypeLeaf)));
  leaf_fields.emplace_back("URLString", MakeStr("https://example.com/"));
  leaf_fields.emplace_back("URIDictionary", MakeDict(std::move(uri_dict_fields)));

  std::vector<Json> bar_children;
  bar_children.push_back(MakeDict(std::move(leaf_fields)));

  std::vector<std::pair<std::string, Json>> bar_fields;
  bar_fields.emplace_back("WebBookmarkType", MakeStr(std::string(kSafariTypeList)));
  bar_fields.emplace_back("Title", MakeStr(std::string(kSafariBookmarksBarTitle)));
  bar_fields.emplace_back("Children", MakeList(std::move(bar_children)));

  std::vector<Json> top_children;
  top_children.push_back(MakeDict(std::move(bar_fields)));

  std::vector<std::pair<std::string, Json>> root_fields;
  root_fields.emplace_back("Children", MakeList(std::move(top_children)));
  Json root = MakeDict(std::move(root_fields));

  std::set<std::string> seen;
  std::vector<Bookmark> out;
  AddSafariBookmarks(root, seen, out);
  assert(out.size() == 1);
  assert(out[0].path == std::vector<std::string>({"Bookmarks Bar"}));
  assert(out[0].title == "Example");
  assert(out[0].url == "https://example.com/");

  assert(!ParseSafariBinaryCookies("bad").ok);
  assert(ParseSafariOriginFile("bad").kind == SafariOriginKind::kInvalid);
  LocalStorageEntry ls_entry;
  assert(DecodeSafariLsEntry("k", std::string("a\x00", 2), ls_entry));
}

}  // namespace

int main() {
  TestMozLz4NoCollision();
  TestSafariBookmarksEntry();
  std::puts("arc_import_headers_compat_test: OK");
  return 0;
}
