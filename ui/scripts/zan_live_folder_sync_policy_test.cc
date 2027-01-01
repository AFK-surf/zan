#include "chrome/browser/ui/zan/zan_live_folder_sync_policy.h"

#include <cassert>
#include <map>
#include <string>

namespace {

using Fields = std::map<std::string, std::string>;

void TestWireProjection() {
  const Fields folder = {{"id", "folder"},
                         {"items", "Fetched pull requests"},
                         {"liveState", "Fetch timestamp and status"},
                         {"liveDismissed", "example/repo#1"}};
  auto wire = folder;
  zan::StripLiveFolderLocalFields(
      true, [&](const char* field) { wire.erase(field); });
  const Fields expected = {{"id", "folder"}};
  assert(wire == expected);

  const auto rss =
      zan::LiveFolderDefinitionForSync("rss", "https://example.com/feed");
  assert(rss && rss->type == "rss" && rss->url == "https://example.com/feed");
  const auto github =
      zan::LiveFolderDefinitionForSync("github", "https://example.com/ignored");
  assert(github && github->type == "github" && github->url.empty());
  assert(!zan::LiveFolderDefinitionForSync("rss", ""));
  assert(!zan::LiveFolderDefinitionForSync("unknown", "https://example.com"));

  Fields static_folder = {{"items", "Saved links"}};
  zan::StripLiveFolderLocalFields(
      false, [&](const char* field) { static_folder.erase(field); });
  assert(static_folder.at("items") == "Saved links");
}

void TestCacheFollowsOnlyTheSameSource() {
  const auto rss =
      zan::LiveFolderDefinitionForSync("rss", "https://example.com/feed");
  const auto other =
      zan::LiveFolderDefinitionForSync("rss", "https://example.com/other");
  const auto github = zan::LiveFolderDefinitionForSync("github", "");
  const Fields local = {{"items", "Latest fetch"},
                        {"liveState", "Latest status"},
                        {"liveDismissed", "hidden"},
                        {"title", "Old title"}};
  auto merge = [&](auto local_definition, auto incoming_definition) {
    Fields winning = {{"title", "Renamed on another device"}};
    zan::RestoreLiveFolderLocalFields(
        local_definition, incoming_definition,
        [&](const char* field) { winning[field] = local.at(field); });
    return winning;
  };
  const Fields unchanged = merge(rss, rss);
  assert(unchanged.at("items") == "Latest fetch");
  assert(unchanged.at("liveState") == "Latest status");
  assert(unchanged.at("liveDismissed") == "hidden");
  assert(unchanged.at("title") == "Renamed on another device");
  assert(merge(rss, other).size() == 1);
  assert(merge(rss, github).size() == 1);
  assert(merge(rss, std::nullopt).size() == 1);
  assert(merge(std::nullopt, github).size() == 1);
  assert(merge(github, github).at("items") == "Latest fetch");
}

}  // namespace

int main() {
  TestWireProjection();
  TestCacheFollowsOnlyTheSameSource();
}
