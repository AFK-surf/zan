#ifndef CHROME_BROWSER_UI_ZAN_ZAN_LIVE_FOLDER_SYNC_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_LIVE_FOLDER_SYNC_POLICY_H_

#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace zan {

struct LiveFolderSyncDefinition {
  std::string_view type;
  std::string_view url;

  bool operator==(const LiveFolderSyncDefinition&) const = default;
};

inline std::optional<LiveFolderSyncDefinition> LiveFolderDefinitionForSync(
    std::string_view type,
    std::string_view url) {
  if (type == "github") return LiveFolderSyncDefinition{type, {}};
  if (type == "rss" && !url.empty()) {
    return LiveFolderSyncDefinition{type, url};
  }
  return std::nullopt;
}

// A GitHub dismissal ID includes the repository name and pull request number.
inline constexpr const char* kLiveFolderLocalFields[] = {
    "items", "liveState", "liveDismissed"};

inline void StripLiveFolderLocalFields(bool is_live, auto remove) {
  if (!is_live) return;
  for (const char* field : kLiveFolderLocalFields) remove(field);
}

inline void RestoreLiveFolderLocalFields(
    std::optional<LiveFolderSyncDefinition> local,
    std::optional<LiveFolderSyncDefinition> incoming,
    auto copy) {
  if (!local || local != incoming) return;
  for (const char* field : kLiveFolderLocalFields) copy(field);
}

template <class Dict>
std::optional<LiveFolderSyncDefinition> ReadLiveFolderSyncDefinition(
    const Dict& folder) {
  const Dict* live = folder.FindDict("live");
  if (!live) return std::nullopt;
  const auto* type = live->FindString("type");
  const auto* url = live->FindString("url");
  return LiveFolderDefinitionForSync(type ? std::string_view(*type) : "",
                                     url ? std::string_view(*url) : "");
}

// Used at both wire boundaries. Static folders can have user-saved items.
template <class Dict>
void SanitizeSyncedFolder(Dict& folder) {
  const auto definition = ReadLiveFolderSyncDefinition(folder);
  StripLiveFolderLocalFields(definition.has_value(),
                             [&](const char* field) { folder.Remove(field); });
  if (definition) {
    Dict live;
    live.Set("type", std::string(definition->type));
    if (!definition->url.empty()) {
      live.Set("url", std::string(definition->url));
    }
    folder.Set("live", std::move(live));
  }
}

template <class Dict>
void KeepLocalLiveFolderCache(const Dict& local, Dict& incoming) {
  RestoreLiveFolderLocalFields(
      ReadLiveFolderSyncDefinition(local), ReadLiveFolderSyncDefinition(incoming),
      [&](const char* field) {
        if (const auto* value = local.Find(field)) {
          incoming.Set(field, value->Clone());
        }
      });
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_LIVE_FOLDER_SYNC_POLICY_H_
