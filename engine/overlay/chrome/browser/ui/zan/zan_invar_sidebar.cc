#include "chrome/browser/ui/zan/zan_invar_sidebar.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <memory>
#include <set>
#include <utility>

#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/logging.h"
#include "base/no_destructor.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "base/uuid.h"
#include "build/build_config.h"
#include "chrome/app/chrome_command_ids.h"
#include "chrome/browser/autocomplete/autocomplete_classifier_factory.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/favicon/favicon_service_factory.h"
#include "chrome/browser/profiles/delete_profile_helper.h"
#include "chrome/browser/profiles/nuke_profile_directory_utils.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_attributes_entry.h"
#include "chrome/browser/profiles/profile_attributes_storage.h"
#include "chrome/browser/profiles/profile_avatar_icon_util.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/profiles/profile_metrics.h"
#include "chrome/browser/profiles/profiles_state.h"
#include "chrome/browser/sessions/session_restore.h"
#include "chrome/browser/ui/browser_commands.h"
#include "chrome/browser/ui/browser_tabstrip.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/global_browser_collection.h"
#include "chrome/browser/ui/tabs/split_tab_metrics.h"
#include "chrome/browser/ui/tabs/tab_enums.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/tabs/vertical_tab_strip_state_controller.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_extension_actions.h"
#include "chrome/browser/ui/zan/zan_favicon_policy.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "chrome/browser/ui/zan/zan_omnibox_policy.h"
#include "chrome/browser/ui/zan/zan_omnibox_session.h"
#include "chrome/browser/ui/zan/zan_overlay_widget.h"
#include "chrome/browser/ui/zan/zan_profile_gate.h"
#include "chrome/browser/ui/zan/zan_session_placement.h"
#include "chrome/browser/ui/zan/zan_shared_store.h"
#include "chrome/browser/ui/zan/zan_shell_view.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "chrome/browser/ui/zan/zan_tab_meta.h"
#include "chrome/browser/ui/zan/zan_toast_policy.h"
#include "chrome/browser/ui/zan/zan_toast_widget.h"
#include "chrome/browser/ui/zan/zan_updater_bridge.h"
#include "chrome/browser/ui/zan/zan_window_bridge.h"
#include "chrome/browser/ui/zan/zan_window_group.h"
#if BUILDFLAG(IS_WIN)
#include "chrome/browser/ui/zan/zan_vsync_pump.h"
#endif
#include "components/favicon/core/favicon_service.h"
#include "components/favicon_base/favicon_types.h"
#include "components/keyed_service/core/service_access_type.h"
#include "components/omnibox/browser/autocomplete_classifier.h"
#include "components/omnibox/browser/autocomplete_match.h"
#include "components/services/storage/public/mojom/local_storage_control.mojom.h"
#include "components/sessions/content/session_tab_helper.h"
#include "components/split_tabs/split_tab_visual_data.h"
#include "components/tabs/public/tab_interface.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/storage_partition.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "third_party/blink/public/common/storage_key/storage_key.h"
#include "third_party/blink/public/mojom/dom_storage/storage_area.mojom.h"
#include "third_party/metrics_proto/omnibox_event.pb.h"
#include "third_party/skia/include/core/SkColor.h"
#include "third_party/skia/include/core/SkRect.h"
#include "third_party/skia/include/core/SkRegion.h"
#include "ui/base/clipboard/scoped_clipboard_writer.h"
#include "ui/base/page_transition_types.h"
#include "ui/color/color_id.h"
#include "ui/color/color_provider.h"
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/widget/widget.h"
#include "url/gurl.h"
#include "url/origin.h"

namespace zan {

namespace {

struct ResolvedNav {
  GURL url;
  ui::PageTransition transition = ui::PAGE_TRANSITION_TYPED;
};

ResolvedNav ResolveNavUrl(Profile* profile, const std::string& raw) {
  std::string trimmed;
  base::TrimWhitespaceASCII(raw, base::TRIM_ALL, &trimmed);
  if (trimmed.empty()) {
    return {GURL("chrome://newtab/"), ui::PAGE_TRANSITION_TYPED};
  }
  if (profile) {
    if (AutocompleteClassifier* classifier =
            AutocompleteClassifierFactory::GetForProfile(profile)) {
      AutocompleteMatch match;
      classifier->Classify(base::UTF8ToUTF16(trimmed),
                           /*in_keyword_mode=*/false,
                           /*allow_exact_keyword_match=*/true,
                           metrics::OmniboxEventProto::OTHER, &match,
                           /*alternate_nav_url=*/nullptr);
      if (match.destination_url.is_valid()) {
        return {match.destination_url, match.transition};
      }
    }
  }
  GURL parsed(trimmed);
  if (parsed.is_valid() && parsed.has_scheme()) {
    return {parsed, ui::PAGE_TRANSITION_TYPED};
  }
  if (trimmed.find(' ') == std::string::npos &&
      trimmed.find('.') != std::string::npos) {
    return {GURL("https://" + trimmed), ui::PAGE_TRANSITION_TYPED};
  }
  return {GURL("https://www.google.com/search?q=" + trimmed),
          ui::PAGE_TRANSITION_GENERATED};
}

int ResolveCommandId(const std::string& command) {
  if (command == "back") return IDC_BACK;
  if (command == "forward") return IDC_FORWARD;
  if (command == "reload") return IDC_RELOAD;
  if (command == "stop") return IDC_STOP;
  if (command == "newTab") return IDC_NEW_TAB;
  if (command == "closeTab") return IDC_CLOSE_TAB;
  if (command == "restoreTab") return IDC_RESTORE_TAB;
  if (command == "toggleDevTools") return IDC_DEV_TOOLS;
  if (command == "openSettings") return IDC_OPTIONS;
  if (command == "openExtensions") return IDC_MANAGE_EXTENSIONS;
  if (command == "openDownloads") return IDC_SHOW_DOWNLOADS;
  if (command == "openBookmarks") return IDC_SHOW_BOOKMARK_MANAGER;
  if (command == "openHistory") return IDC_SHOW_HISTORY;
  if (command == "find") return IDC_FIND;
  if (command == "savePage") return IDC_SAVE_PAGE;
  return 0;
}

ProfileAttributesEntry* FindProfileEntryById(ProfileManager* pm,
                                             const std::string& id) {
  if (!pm || id.empty()) {
    return nullptr;
  }
  for (ProfileAttributesEntry* entry :
       pm->GetProfileAttributesStorage().GetAllProfilesAttributes()) {
    if (entry && entry->GetPath().BaseName().AsUTF8Unsafe() == id) {
      return entry;
    }
  }
  return nullptr;
}

std::string ProfileIdFor(Profile* profile) {
  if (!profile) {
    return std::string();
  }
  return profile->GetPath().BaseName().AsUTF8Unsafe();
}

std::string EffectiveSpaceProfileId(const base::DictValue& sp) {
  if (const std::string* pid = sp.FindString("profileId");
      pid && !pid->empty()) {
    return *pid;
  }
  return "Default";
}

base::DictValue MakeCollectionUpsertPatch(const std::string& field,
                                          base::DictValue item) {
  base::ListValue upserts;
  upserts.Append(std::move(item));
  base::DictValue op;
  op.Set("upsert", std::move(upserts));
  base::DictValue ops;
  ops.Set(field, std::move(op));
  base::DictValue patch;
  patch.Set("__ops", std::move(ops));
  return patch;
}

base::DictValue MakeCollectionRemovePatch(const std::string& field,
                                          const std::string& id) {
  base::ListValue removes;
  removes.Append(id);
  base::DictValue op;
  op.Set("remove", std::move(removes));
  base::DictValue ops;
  ops.Set(field, std::move(op));
  base::DictValue patch;
  patch.Set("__ops", std::move(ops));
  return patch;
}

// Update-only partial field patch: mutates ONLY the given field on an existing
// item on disk (never resurrects a deleted item or clobbers concurrent updates
// to sibling fields such as DeleteSpace re-homing).
base::DictValue MakeCollectionFieldPatch(const std::string& field,
                                         const std::string& id,
                                         const std::string& prop_name,
                                         base::Value prop_value) {
  base::DictValue item_patch;
  item_patch.Set("id", id);
  item_patch.Set(prop_name, std::move(prop_value));
  base::ListValue patches;
  patches.Append(std::move(item_patch));
  base::DictValue op;
  op.Set("patch", std::move(patches));
  base::DictValue ops;
  ops.Set(field, std::move(op));
  base::DictValue patch;
  patch.Set("__ops", std::move(ops));
  return patch;
}

bool IsBlankOrInternalNewTab(const std::string& url) {
  return url.empty() || url == "about:blank" || url == "chrome://newtab/" ||
         url == "chrome://newtab";
}

// Deterministic FNV-1a 64-bit ID for Favorites keyed by URL so rapid double-clicks
// before an async read resolves converge to a single record in ZanSharedStore.
std::string FavoriteIdForUrl(const std::string& url) {
  uint64_t h = 14695981039346656037ULL;
  for (unsigned char c : url) {
    h ^= static_cast<uint64_t>(c);
    h *= 1099511628211ULL;
  }
  std::array<uint8_t, 8> bytes{};
  for (size_t i = 0; i < bytes.size(); ++i) {
    bytes[i] = static_cast<uint8_t>((h >> ((7u - i) * 8u)) & 0xFFu);
  }
  return "fav-" + base::ToLowerASCII(base::HexEncode(bytes));
}

// Decodes Chromium LocalStorage blink::mojom::KeyValue byte arrays
// (StorageFormat::UTF16 = 0, StorageFormat::Latin1 = 1).
std::string DecodeLocalStorageBytes(const std::vector<uint8_t>& raw) {
  if (raw.empty()) {
    return std::string();
  }
  const uint8_t tag = raw[0];
  if (tag == 0u && ((raw.size() - 1u) % 2u) == 0u) {
    if (raw.size() == 1u) {
      return std::string();
    }
    std::u16string u16;
    u16.reserve((raw.size() - 1u) / 2u);
    for (size_t i = 1u; i + 1u < raw.size(); i += 2u) {
      char16_t ch = static_cast<char16_t>(
          static_cast<uint16_t>(raw[i]) |
          (static_cast<uint16_t>(raw[i + 1u]) << 8));
      u16.push_back(ch);
    }
    return base::UTF16ToUTF8(u16);
  }
  if (tag == 1u) {
    std::string out;
    out.reserve(raw.size() - 1u);
    for (size_t i = 1u; i < raw.size(); ++i) {
      const uint8_t b = raw[i];
      if (b < 0x80u) {
        out.push_back(static_cast<char>(b));
      } else {
        out.push_back(static_cast<char>(0xC0u | (b >> 6)));
        out.push_back(static_cast<char>(0x80u | (b & 0x3Fu)));
      }
    }
    return out;
  }
  return std::string(raw.begin(), raw.end());
}

// Finds any live TYPE_NORMAL browser belonging to `profile` (for safe async
// rollback/restore even if the originating sidebar switched Profiles or closed).
BrowserWindowInterface* FindLiveBrowserForProfile(Profile* profile) {
  if (!profile) {
    return nullptr;
  }
  BrowserWindowInterface* found = nullptr;
  if (auto* collection = GlobalBrowserCollection::GetInstance()) {
    collection->ForEach(
        [&found, profile](BrowserWindowInterface* b) {
          if (b && b->GetProfile() == profile &&
              b->GetType() == BrowserWindowInterface::TYPE_NORMAL) {
            found = b;
            return false;
          }
          return true;
        },
        BrowserCollection::Order::kActivation);
  }
  return found;
}

base::flat_map<BrowserWindowInterface*, ZanInvarSidebar*>&
LiveSidebarsByHost() {
  static base::NoDestructor<
      base::flat_map<BrowserWindowInterface*, ZanInvarSidebar*>>
      map;
  return *map;
}

ZanInvarSidebar* FindSidebarForBrowser(BrowserWindowInterface* browser) {
  if (!browser) {
    return nullptr;
  }
  auto& map = LiveSidebarsByHost();
  if (auto it = map.find(browser); it != map.end()) {
    return it->second;
  }
  if (auto* mgr = ZanWindowGroupManager::GetInstance()) {
    for (const auto& [host, sidebar] : map) {
      if (ZanWindowGroup* group = mgr->GetGroupForHost(host);
          group && group->active_member() == browser) {
        return sidebar;
      }
    }
  }
  return nullptr;
}

// Reopens a URL in `profile`, preferring `preferred_browser` when alive and
// matching `profile`, else any live browser for `profile`, else activating
// `profile` in an open Zan host window. Returns (WebContents*, target_browser).
std::pair<content::WebContents*, BrowserWindowInterface*> ReopenUrlInProfile(
    Profile* profile,
    const std::string& url,
    bool foreground,
    BrowserWindowInterface* preferred_browser = nullptr) {
  if (!profile) {
    return {nullptr, nullptr};
  }
  const GURL resolved = ResolveNavUrl(profile, url).url;
  BrowserWindowInterface* target = nullptr;
  if (preferred_browser && preferred_browser->GetProfile() == profile &&
      preferred_browser->GetType() == BrowserWindowInterface::TYPE_NORMAL) {
    target = preferred_browser;
  } else {
    target = FindLiveBrowserForProfile(profile);
  }
  if (target) {
    return {chrome::AddAndReturnTabAt(target, resolved, -1, foreground),
            target};
  }
  if (auto* collection = GlobalBrowserCollection::GetInstance()) {
    BrowserWindowInterface* any_host = nullptr;
    collection->ForEach(
        [&any_host](BrowserWindowInterface* b) {
          if (b && b->GetType() == BrowserWindowInterface::TYPE_NORMAL &&
              !IsMemberBrowser(b)) {
            any_host = b;
            return false;
          }
          return true;
        },
        BrowserCollection::Order::kActivation);
    if (any_host) {
      if (auto* mgr = ZanWindowGroupManager::GetInstance()) {
        if (ZanWindowGroup* group = mgr->GetOrCreateGroup(any_host)) {
          if (group->ShowProfile(profile, resolved)) {
            BrowserWindowInterface* active =
                group->active_member() ? group->active_member() : any_host;
            content::WebContents* wc =
                (active && active->GetTabStripModel())
                    ? active->GetTabStripModel()->GetActiveWebContents()
                    : nullptr;
            return {wc, active};
          }
        }
      }
    }
  }
  return {nullptr, nullptr};
}

void OnDeleteProfileSurvivorLoaded(std::string deleted_pid,
                                   bool had_open_host,
                                   Profile* survivor) {
  if (had_open_host) {
    EnsureSurvivingHostWindowForProfile(deleted_pid, survivor);
  }
}

void StartLegacyLocalStorageMigration(Profile* profile,
                                      const std::string& profile_id,
                                      uint64_t migration_token,
                                      bool use_fallback_origin);

void OnLegacyLocalStorageLoaded(
    std::string profile_id,
    uint64_t migration_token,
    bool use_fallback_origin,
    std::shared_ptr<bool> settled,
    std::unique_ptr<mojo::Remote<blink::mojom::StorageArea>> /*area*/,
    std::vector<blink::mojom::KeyValuePtr> data) {
  if (*settled) {
    return;
  }
  *settled = true;
  if (!GlobalProfileMigrationGate().IsMigrationTokenActive(profile_id,
                                                           migration_token)) {
    return;
  }
  auto* store = ZanSharedStore::GetInstance();
  if (!store || !ZanSharedStore::IsSafeProfileId(profile_id)) {
    GlobalProfileMigrationGate().OnMigrationFinished(profile_id, false,
                                                     migration_token);
    return;
  }
  std::string raw_json;
  for (const auto& kv : data) {
    if (!kv) {
      continue;
    }
    if (DecodeLocalStorageBytes(kv->key) == "zan.shell.v1") {
      raw_json = DecodeLocalStorageBytes(kv->value);
      break;
    }
  }
  if (raw_json.empty()) {
    if (!use_fallback_origin) {
      Profile* loaded_match = nullptr;
      if (g_browser_process && g_browser_process->profile_manager()) {
        for (Profile* loaded :
             g_browser_process->profile_manager()->GetLoadedProfiles()) {
          if (loaded && ProfileIdFor(loaded) == profile_id) {
            loaded_match = loaded;
            break;
          }
        }
      }
      if (loaded_match) {
        StartLegacyLocalStorageMigration(loaded_match, profile_id,
                                         migration_token,
                                         /*use_fallback_origin=*/true);
      } else {
        GlobalProfileMigrationGate().OnMigrationFinished(profile_id, false,
                                                         migration_token);
      }
      return;
    }
    // Neither primary nor fallback origin holds legacy zan.shell.v1 data:
    // genuine fresh Profile, transition kMigrating -> kReady cleanly.
    GlobalProfileMigrationGate().OnNoLegacyData(profile_id, migration_token);
    return;
  }
  std::optional<base::DictValue> parsed = base::JSONReader::ReadDict(
      raw_json, base::JSON_PARSE_CHROMIUM_EXTENSIONS);
  if (!parsed) {
    GlobalProfileMigrationGate().OnMigrationFinished(profile_id, false,
                                                     migration_token);
    return;
  }

  base::DictValue global_patch;
  base::flat_map<std::string, std::string> space_id_remap;
  auto remap_space_ref = [&space_id_remap, &profile_id](
                             const std::string& old_sid) -> std::string {
    if (old_sid.empty()) {
      return std::string();
    }
    if (auto it = space_id_remap.find(old_sid); it != space_id_remap.end()) {
      return it->second;
    }
    return RemapLegacySpaceId(profile_id, old_sid);
  };
  if (const base::ListValue* spaces = parsed->FindList("spaces")) {
    base::ListValue migrated_spaces;
    for (const base::Value& item : *spaces) {
      const base::DictValue* sp = item.GetIfDict();
      if (!sp) {
        continue;
      }
      base::DictValue copy = sp->Clone();
      if (const std::string* old_id = copy.FindString("id");
          old_id && !old_id->empty()) {
        const std::string new_id = RemapLegacySpaceId(profile_id, *old_id);
        space_id_remap[*old_id] = new_id;
        copy.Set("id", new_id);
      }
      if (!copy.FindString("profileId") ||
          copy.FindString("profileId")->empty()) {
        copy.Set("profileId", profile_id);
      }
      migrated_spaces.Append(std::move(copy));
    }
    if (!migrated_spaces.empty()) {
      global_patch.Set("spaces", std::move(migrated_spaces));
      global_patch.Set("__mergeSpaces", true);
    }
  }
  if (const base::ListValue* atc = parsed->FindList("atcRules");
      atc && !atc->empty()) {
    base::ListValue migrated_atc;
    for (const base::Value& item : *atc) {
      const base::DictValue* rule = item.GetIfDict();
      if (!rule) {
        continue;
      }
      base::DictValue copy = rule->Clone();
      if (const std::string* old_id = copy.FindString("id");
          old_id && !old_id->empty()) {
        copy.Set("id", RemapLegacySpaceId(profile_id, *old_id));
      }
      const std::string* existing_target_pid =
          copy.FindString("targetProfileId");
      const std::string target_pid =
          (existing_target_pid && !existing_target_pid->empty())
              ? *existing_target_pid
              : profile_id;
      copy.Set("targetProfileId", target_pid);
      if (const std::string* old_sp = copy.FindString("targetSpaceId");
          old_sp && !old_sp->empty()) {
        copy.Set("targetSpaceId",
                 target_pid == profile_id
                     ? remap_space_ref(*old_sp)
                     : RemapLegacySpaceId(target_pid, *old_sp));
      }
      migrated_atc.Append(std::move(copy));
    }
    if (!migrated_atc.empty()) {
      base::DictValue atc_op;
      atc_op.Set("upsert", std::move(migrated_atc));
      base::DictValue ops;
      ops.Set("atcRules", std::move(atc_op));
      global_patch.Set("__ops", std::move(ops));
    }
  }

  base::DictValue profile_patch;
  if (const base::ListValue* favs = parsed->FindList("favorites")) {
    profile_patch.Set("favorites", favs->Clone());
  } else {
    profile_patch.Set("favorites", base::ListValue());
  }
  if (const base::ListValue* folders = parsed->FindList("folders")) {
    base::ListValue migrated_folders;
    for (const base::Value& item : *folders) {
      const base::DictValue* fd = item.GetIfDict();
      if (!fd) {
        continue;
      }
      base::DictValue copy = fd->Clone();
      if (const std::string* sp = copy.FindString("spaceId");
          sp && !sp->empty()) {
        copy.Set("spaceId", remap_space_ref(*sp));
      }
      migrated_folders.Append(std::move(copy));
    }
    profile_patch.Set("folders", std::move(migrated_folders));
  } else {
    profile_patch.Set("folders", base::ListValue());
  }
  if (const base::ListValue* archived = parsed->FindList("archivedTabs")) {
    base::ListValue migrated_archived;
    for (const base::Value& item : *archived) {
      const base::DictValue* ad = item.GetIfDict();
      if (!ad) {
        continue;
      }
      base::DictValue copy = ad->Clone();
      if (const std::string* sp = copy.FindString("spaceId");
          sp && !sp->empty()) {
        copy.Set("spaceId", remap_space_ref(*sp));
      }
      migrated_archived.Append(std::move(copy));
    }
    profile_patch.Set("archivedTabs", std::move(migrated_archived));
  } else {
    profile_patch.Set("archivedTabs", base::ListValue());
  }
  if (const base::DictValue* meta = parsed->FindDict("tabMetaByUrl")) {
    base::DictValue migrated_meta;
    for (const auto [url_key, mv] : *meta) {
      if (const base::DictValue* md = mv.GetIfDict()) {
        base::DictValue copy = md->Clone();
        if (const std::string* sp = copy.FindString("spaceId");
            sp && !sp->empty()) {
          copy.Set("spaceId", remap_space_ref(*sp));
        }
        migrated_meta.Set(url_key, std::move(copy));
      }
    }
    profile_patch.Set("tabMetaByUrl", std::move(migrated_meta));
  } else {
    profile_patch.Set("tabMetaByUrl", base::DictValue());
  }
  if (const base::ListValue* boosts = parsed->FindList("boosts")) {
    profile_patch.Set("boosts", boosts->Clone());
  }
  // Preserve legacy v0.3.3 per-Profile preferences losslessly on migration.
  if (const base::Value* appearance = parsed->Find("appearanceOverride");
      appearance && !appearance->is_none()) {
    profile_patch.Set("appearanceOverride", appearance->Clone());
  }
  if (const base::Value* auto_archive = parsed->Find("autoArchiveHours");
      auto_archive && !auto_archive->is_none()) {
    profile_patch.Set("autoArchiveHours", auto_archive->Clone());
  }
  if (const base::DictValue* zoom_by_host = parsed->FindDict("pageZoomByHost")) {
    profile_patch.Set("pageZoomByHost", zoom_by_host->Clone());
  }
  profile_patch.Set("migratedFromLegacyLocalStorage", true);

  auto write_profile_step = base::BindOnce(
      [](std::string pid, uint64_t tok, base::DictValue p_patch, bool global_ok,
         uint64_t /*ver*/, std::string /*err*/, base::DictValue /*applied*/) {
        if (!GlobalProfileMigrationGate().IsMigrationTokenActive(pid, tok)) {
          return;
        }
        if (!global_ok) {
          GlobalProfileMigrationGate().OnMigrationFinished(pid, false, tok);
          return;
        }
        auto* s = ZanSharedStore::GetInstance();
        if (!s) {
          GlobalProfileMigrationGate().OnMigrationFinished(pid, false, tok);
          return;
        }
        s->WriteProfile(
            pid, std::move(p_patch), /*origin_id=*/0,
            base::BindOnce(
                [](std::string inner_pid, uint64_t inner_tok, bool prof_ok,
                   uint64_t /*ver*/, std::string /*err*/,
                   base::DictValue /*applied*/) {
                  GlobalProfileMigrationGate().OnMigrationFinished(
                      inner_pid, prof_ok, inner_tok);
                },
                pid, tok));
      },
      profile_id, migration_token, std::move(profile_patch));

  if (!GlobalProfileMigrationGate().IsMigrationTokenActive(profile_id,
                                                           migration_token)) {
    return;
  }
  if (!global_patch.empty()) {
    store->WriteGlobal(std::move(global_patch), /*origin_id=*/0,
                       std::move(write_profile_step));
  } else {
    std::move(write_profile_step)
        .Run(true, 0, std::string(), base::DictValue());
  }
}

void StartLegacyLocalStorageMigration(Profile* profile,
                                      const std::string& profile_id,
                                      uint64_t migration_token,
                                      bool use_fallback_origin) {
  if (!GlobalProfileMigrationGate().IsMigrationTokenActive(profile_id,
                                                           migration_token)) {
    return;
  }
  if (!profile || profile->IsOffTheRecord() || profile->IsGuestSession() ||
      !ZanSharedStore::IsSafeProfileId(profile_id)) {
    GlobalProfileMigrationGate().OnMigrationFinished(profile_id, false,
                                                     migration_token);
    return;
  }
  content::StoragePartition* partition = profile->GetDefaultStoragePartition();
  storage::mojom::LocalStorageControl* control =
      partition ? partition->GetLocalStorageControl() : nullptr;
  if (!control) {
    GlobalProfileMigrationGate().OnMigrationFinished(profile_id, false,
                                                     migration_token);
    return;
  }
  auto area = std::make_unique<mojo::Remote<blink::mojom::StorageArea>>();
  auto* raw_area = area.get();
  auto settled = std::make_shared<bool>(false);
  // Real v0.3.3 / M159 Zan sidebar WebUI uses kZanShellUrl
  // ("chrome://zan-shell.top-chrome/"). Fall back once to "chrome://zan-shell/"
  // only if no zan.shell.v1 record exists under the primary origin.
  const GURL origin_url =
      use_fallback_origin ? GURL("chrome://zan-shell/") : GURL(kZanShellUrl);
  const blink::StorageKey key =
      blink::StorageKey::CreateFirstParty(url::Origin::Create(origin_url));
  control->BindStorageArea(key, raw_area->BindNewPipeAndPassReceiver());
  raw_area->set_disconnect_handler(base::BindOnce(
      [](std::string pid, uint64_t tok, std::shared_ptr<bool> done) {
        if (*done) {
          return;
        }
        *done = true;
        GlobalProfileMigrationGate().OnMigrationFinished(pid, false, tok);
      },
      profile_id, migration_token, settled));
  (*raw_area)->GetAll(
      mojo::NullRemote(),
      base::BindOnce(&OnLegacyLocalStorageLoaded, profile_id, migration_token,
                     use_fallback_origin, settled, std::move(area)));
}

}  // namespace

class ZanInvarSidebar::PendingArchiveObserver
    : public content::WebContentsObserver {
 public:
  PendingArchiveObserver(content::WebContents* wc,
                         ZanInvarSidebar* owner,
                         int tab_id)
      : content::WebContentsObserver(wc), owner_(owner), tab_id_(tab_id) {}

  void BeforeUnloadFired(bool proceed) override {
    if (!proceed && owner_) {
      owner_->CancelPendingArchive(tab_id_);
    }
  }

  void BeforeUnloadDialogCancelled() override {
    if (owner_) {
      owner_->CancelPendingArchive(tab_id_);
    }
  }

 private:
  raw_ptr<ZanInvarSidebar> owner_;
  int tab_id_;
};

class ZanInvarSidebar::ActiveSecurityObserver
    : public content::WebContentsObserver {
 public:
  ActiveSecurityObserver(content::WebContents* wc, ZanInvarSidebar* owner)
      : content::WebContentsObserver(wc), owner_(owner) {}

  void DidChangeVisibleSecurityState() override {
    if (owner_) {
      owner_->ScheduleCoalescedSnapshot();
    }
  }

  void WebContentsDestroyed() override { Observe(nullptr); }

 private:
  raw_ptr<ZanInvarSidebar> owner_;
};

ZanInvarSidebar::PendingArchive::PendingArchive() = default;
ZanInvarSidebar::PendingArchive::PendingArchive(PendingArchive&&) = default;
ZanInvarSidebar::PendingArchive& ZanInvarSidebar::PendingArchive::operator=(
    PendingArchive&&) = default;
ZanInvarSidebar::PendingArchive::~PendingArchive() = default;

// static
const ZanInvarHostVtable& ZanInvarSidebar::GetHostVtable() {
  static constexpr ZanInvarHostVtable kVtable = {
      sizeof(ZanInvarHostVtable),
      0u,
      &ZanInvarSidebar::OnInvokeJsonThunk,
      &ZanInvarSidebar::OnSetDragRectsThunk,
      &ZanInvarSidebar::OnUnhandledKeyThunk,
  };
  return kVtable;
}

ZanInvarSidebar::ZanInvarSidebar(
    ZanShellView* shell_view,
    BrowserWindowInterface* browser,
    tabs::VerticalTabStripStateController* state_controller,
    views::NativeViewHost* host_view,
    std::string window_id)
    : shell_view_(shell_view),
      browser_(browser),
      state_controller_(state_controller),
      host_view_(host_view),
      window_id_(std::move(window_id)) {
  if (browser_) {
    LiveSidebarsByHost()[browser_] = this;
  }
}

ZanInvarSidebar::~ZanInvarSidebar() {
  if (browser_) {
    LiveSidebarsByHost().erase(browser_);
  }
  profile_storage_observation_.Reset();
  profile_manager_observation_.Reset();
  active_security_observer_.reset();
  if (observed_model_) {
    observed_model_->RemoveObserver(this);
    observed_model_ = nullptr;
  }
  if (omnibox_session_) {
    omnibox_session_->Reset();
  }
  if (extensions_bridge_) {
    extensions_bridge_->CloseActivePopup(
        shell_view_ ? shell_view_->GetExtensionPopupAnchor() : nullptr);
    extensions_bridge_->Reset();
  }
  cached_omnibox_profile_id_.clear();
  cached_omnibox_seq_ = 0;
  cached_omnibox_query_.clear();
  cached_omnibox_matches_.clear();
  snapshot_coalesce_timer_.Stop();
  collapse_subscription_ = {};
  window_group_subscription_ = {};
  shared_store_subscription_ = {};
  DetachSurface();
}

BrowserWindowInterface* ZanInvarSidebar::GetActiveBrowser() const {
  if (!browser_) {
    return nullptr;
  }
  if (auto* mgr = ZanWindowGroupManager::GetInstance()) {
    if (ZanWindowGroup* group = mgr->GetGroupForHost(browser_)) {
      if (BrowserWindowInterface* member = group->active_member()) {
        return member;
      }
    }
  }
  return browser_;
}

std::string ZanInvarSidebar::GetActiveProfileId() const {
  BrowserWindowInterface* active = GetActiveBrowser();
  if (!active) {
    return std::string();
  }
  return ProfileIdFor(active->GetProfile());
}

void ZanInvarSidebar::StashTabPlacementsForRescue(
    BrowserWindowInterface* host,
    const std::string& profile_id,
    BrowserWindowInterface* member) {
  if (!host || profile_id.empty()) {
    return;
  }
  auto& map = LiveSidebarsByHost();
  auto sit = map.find(host);
  if (sit == map.end() || !sit->second) {
    return;
  }
  ZanInvarSidebar* src = sit->second;
  // Determine effective fallback Space for tabs that do not yet have an
  // explicit map entry (matching BuildSnapshot's active-Space fallback).
  std::string fallback_space_id;
  if (src->GetActiveProfileId() == profile_id && !src->active_space_id_.empty()) {
    fallback_space_id = src->active_space_id_;
  } else {
    for (const base::Value& sp_item : src->cached_spaces_) {
      const base::DictValue* sp = sp_item.GetIfDict();
      if (!sp || EffectiveSpaceProfileId(*sp) != profile_id) {
        continue;
      }
      if (const std::string* sid = sp->FindString("id"); sid && !sid->empty()) {
        fallback_space_id = *sid;
        break;
      }
    }
  }

  auto& by_prof = src->tab_placements_by_profile_;
  auto pit = by_prof.find(profile_id);
  auto& handoff = GlobalTabPlacementHandoff();
  if (member && member->GetTabStripModel()) {
    TabStripModel* model = member->GetTabStripModel();
    for (int i = 0; i < model->count(); ++i) {
      content::WebContents* wc = model->GetWebContentsAt(i);
      if (!wc) {
        continue;
      }
      const int tid = sessions::SessionTabHelper::IdForTab(wc).id();
      if (tid <= 0) {
        continue;
      }
      std::string space_id = fallback_space_id;
      std::string folder_id;
      if (pit != by_prof.end()) {
        if (auto tit = pit->second.find(tid); tit != pit->second.end()) {
          if (!tit->second.space_id.empty()) {
            space_id = tit->second.space_id;
          }
          folder_id = tit->second.folder_id;
        }
      }
      if (!space_id.empty() || !folder_id.empty()) {
        handoff.Stash(profile_id, tid, std::move(space_id),
                      std::move(folder_id));
      }
    }
    return;
  }
  if (pit != by_prof.end()) {
    for (const auto& [tid, pl] : pit->second) {
      if (tid > 0 && (!pl.space_id.empty() || !pl.folder_id.empty())) {
        handoff.Stash(profile_id, tid, pl.space_id, pl.folder_id);
      }
    }
  }
}

void ZanInvarSidebar::ApplyTransferredPlacementOrDefault(
    const std::string& profile_id,
    int tab_id) {
  if (tab_id <= 0 || profile_id.empty()) {
    return;
  }
  auto& placements = tab_placements_by_profile_[profile_id];
  if (placements.contains(tab_id)) {
    return;
  }
  std::string space_id;
  std::string folder_id;
  if (GlobalTabPlacementHandoff().Take(profile_id, tab_id, &space_id,
                                       &folder_id)) {
    placements[tab_id] =
        TabPlacement{std::move(space_id), std::move(folder_id)};
  } else {
    placements[tab_id] = TabPlacement{active_space_id_, std::string()};
  }
}

void ZanInvarSidebar::RebindActiveTabStripObserver() {
  BrowserWindowInterface* active = GetActiveBrowser();
  TabStripModel* next_model = active ? active->GetTabStripModel() : nullptr;
  if (observed_model_ == next_model) {
    RebindActiveSecurityObserver();
    return;
  }
  if (observed_model_) {
    observed_model_->RemoveObserver(this);
    observed_model_ = nullptr;
  }
  active_security_observer_.reset();
  if (next_model) {
    observed_model_ = next_model;
    observed_model_->AddObserver(this);
    RebindActiveSecurityObserver();
    const std::string pid = GetActiveProfileId();
    if (!pid.empty()) {
      for (int i = 0; i < observed_model_->count(); ++i) {
        if (content::WebContents* wc = observed_model_->GetWebContentsAt(i)) {
          const int tid = sessions::SessionTabHelper::IdForTab(wc).id();
          if (tid > 0 && !tab_placements_by_profile_[pid].contains(tid)) {
            std::string space_id;
            std::string folder_id;
            if (GlobalTabPlacementHandoff().Take(pid, tid, &space_id,
                                                 &folder_id)) {
              tab_placements_by_profile_[pid][tid] =
                  TabPlacement{std::move(space_id), std::move(folder_id)};
            }
          }
        }
      }
    }
  }
}

void ZanInvarSidebar::MaybeReconcileOrphanedProfiles() {
  if (!OrphanReconcileNeeded()) {
    return;
  }
  ProfileManager* pm =
      g_browser_process ? g_browser_process->profile_manager() : nullptr;
  auto* store = ZanSharedStore::GetInstance();
  if (!pm || !store) {
    return;
  }
  const base::FilePath guest_path = ProfileManager::GetGuestProfilePath();
  std::set<std::string> live_ids;
  std::string fallback_pid;
  auto consider_fallback = [&](const base::FilePath& cand) {
    if (!fallback_pid.empty() || cand.empty() || cand == guest_path) {
      return;
    }
    ProfileAttributesEntry* e =
        pm->GetProfileAttributesStorage().GetProfileAttributesWithPath(cand);
    if (!e || e->IsOmitted()) {
      return;
    }
    const std::string cid = cand.BaseName().AsUTF8Unsafe();
    if (!ZanSharedStore::IsSafeProfileId(cid) ||
        GlobalProfileMigrationGate().state(cid) ==
            ProfileMigrationState::kDeleting ||
        IsProfileDirectoryMarkedForDeletion(cand)) {
      return;
    }
    fallback_pid = cid;
  };
  consider_fallback(pm->GetLastUsedProfileDir());
  for (ProfileAttributesEntry* entry :
       pm->GetProfileAttributesStorage().GetAllProfilesAttributes()) {
    if (!entry) {
      continue;
    }
    const base::FilePath p = entry->GetPath();
    const std::string pid = p.BaseName().AsUTF8Unsafe();
    if (pid.empty() || !ZanSharedStore::IsSafeProfileId(pid) ||
        GlobalProfileMigrationGate().state(pid) ==
            ProfileMigrationState::kDeleting ||
        IsProfileDirectoryMarkedForDeletion(p)) {
      continue;
    }
    // Retain ALL registered Profiles (including IsOmitted() system/ephemeral
    // entries) so startup orphan cleanup never deletes live non-visible data.
    live_ids.insert(pid);
    if (!entry->IsOmitted()) {
      consider_fallback(p);
    }
  }
  if (live_ids.empty()) {
    return;
  }
  OrphanReconcileNeeded() = false;
  store->ReconcileOrphanedProfiles(
      std::move(live_ids), std::move(fallback_pid), /*origin_id=*/0,
      base::BindOnce([](bool ok, uint64_t, std::string, base::DictValue) {
        if (!ok) {
          OrphanReconcileNeeded() = true;
        }
      }));
}

void ZanInvarSidebar::RefreshSharedStoreState() {
  MaybeReconcileOrphanedProfiles();
  BrowserWindowInterface* active = GetActiveBrowser();
  Profile* prof = active ? active->GetProfile() : nullptr;
  if (!prof || prof->IsOffTheRecord() || prof->IsGuestSession()) {
    cached_favorites_.clear();
    cached_folders_.clear();
    cached_archived_tabs_.clear();
    cached_tab_meta_by_url_.clear();
    cached_favorites_profile_id_.clear();
    return;
  }
  const std::string pid = ProfileIdFor(prof);
  if (pid.empty() || !ZanSharedStore::IsSafeProfileId(pid)) {
    return;
  }
  auto* store = ZanSharedStore::GetInstance();
  if (!store) {
    return;
  }
  const uint64_t seq = ++shared_read_seq_;
  store->ReadState(
      pid, base::BindOnce(&ZanInvarSidebar::OnSharedStoreRead,
                          weak_factory_.GetWeakPtr(), seq, pid));
}

void ZanInvarSidebar::ImportSessionPlacements() {
  auto* browser = GetActiveBrowser();
  if (!browser || !browser->GetProfile()->IsRegularProfile()) {
    return;
  }
  const auto profile_id = GetActiveProfileId();
  auto* model = browser->GetTabStripModel();
  for (int index = 0; index < model->count(); ++index) {
    ImportSessionTab(model->GetWebContentsAt(index), profile_id);
  }
  if (auto space = TakeRestoredWindowSpace(browser)) {
    active_space_id_ = std::move(*space);
  }
}

void ZanInvarSidebar::ImportSessionTab(content::WebContents* tab,
                                       const std::string& profile_id) {
  if (auto saved = TakeRestoredPlacement(tab)) {
    const int id = sessions::SessionTabHelper::IdForTab(tab).id();
    tab_placements_by_profile_[profile_id][id] =
        TabPlacement{std::move(saved->space_id), std::move(saved->folder_id)};
  }
}

void ZanInvarSidebar::SaveSessionTab(content::WebContents* tab) {
  auto* browser = GetActiveBrowser();
  if (!browser || !tab || browser->GetProfile() != tab->GetBrowserContext() ||
      !browser->GetProfile()->IsRegularProfile()) {
    return;
  }
  const int id = sessions::SessionTabHelper::IdForTab(tab).id();
  if (id <= 0) {
    return;
  }
  auto& placement = tab_placements_by_profile_[GetActiveProfileId()][id];
  if (placement.space_id.empty() && placement.folder_id.empty()) {
    placement.space_id = active_space_id_;
  }
  SaveTabPlacement(browser, tab, {placement.space_id, placement.folder_id});
}

void ZanInvarSidebar::SaveSessionPlacements() {
  auto* browser = GetActiveBrowser();
  if (!browser || !browser->GetProfile()->IsRegularProfile()) {
    return;
  }
  SaveWindowSpace(browser, active_space_id_);
  auto* model = browser->GetTabStripModel();
  for (int index = 0; index < model->count(); ++index) {
    SaveSessionTab(model->GetWebContentsAt(index));
  }
}

void ZanInvarSidebar::OnSessionRestored(Profile* profile, int tab_count) {
  auto* browser = GetActiveBrowser();
  if (tab_count > 0 && browser && profile == browser->GetProfile()) {
    ImportSessionPlacements();
    RefreshSharedStoreState();
    PushSnapshot();
  }
}

void ZanInvarSidebar::OnSharedStoreRead(uint64_t seq,
                                        std::string profile_id,
                                        base::DictValue state) {
  if (seq != shared_read_seq_) {
    return;
  }
  ImportSessionPlacements();
  const std::string* raw_global_status = state.FindString("globalStatus");
  const std::string global_status =
      raw_global_status ? *raw_global_status : std::string("error");
  const std::string* raw_profile_status = state.FindString("profileStatus");
  const std::string profile_status =
      raw_profile_status ? *raw_profile_status : std::string("error");

  if (global_status == "ok" || global_status == "not_found") {
    if (const base::DictValue* global = state.FindDict("global")) {
      if (const base::ListValue* spaces = global->FindList("spaces")) {
        cached_spaces_ = spaces->Clone();
      } else {
        cached_spaces_.clear();
      }
    }
  }
  // Only apply per-Profile collections if this read still matches the active
  // Profile so switching Profiles never flashes stale items from the old Profile.
  if (profile_id == GetActiveProfileId()) {
    cached_favorites_profile_id_ = profile_id;
    if (const base::DictValue* prof = state.FindDict("profile")) {
      if (const base::ListValue* favs = prof->FindList("favorites")) {
        cached_favorites_ = favs->Clone();
      } else {
        cached_favorites_.clear();
      }
      if (const base::ListValue* folders = prof->FindList("folders")) {
        cached_folders_ = folders->Clone();
      } else {
        cached_folders_.clear();
      }
      if (const base::ListValue* archived = prof->FindList("archivedTabs")) {
        cached_archived_tabs_ = archived->Clone();
      } else {
        cached_archived_tabs_.clear();
      }
      if (const base::DictValue* meta = prof->FindDict("tabMetaByUrl")) {
        cached_tab_meta_by_url_ = meta->Clone();
      } else {
        cached_tab_meta_by_url_.clear();
      }
    } else {
      cached_favorites_.clear();
      cached_folders_.clear();
      cached_archived_tabs_.clear();
      cached_tab_meta_by_url_.clear();
    }

    const StoreReadAction action = GlobalProfileMigrationGate().OnStoreRead(
        profile_id, global_status, profile_status);
    PrefetchStoredFavicons();
    if (action == StoreReadAction::kStartLegacyMigration) {
      const uint64_t migration_token =
          GlobalProfileMigrationGate().current_migration_token(profile_id);
      if (BrowserWindowInterface* active = GetActiveBrowser();
          active && active->GetProfile()) {
        StartLegacyLocalStorageMigration(active->GetProfile(), profile_id,
                                         migration_token,
                                         /*use_fallback_origin=*/false);
      } else {
        GlobalProfileMigrationGate().OnMigrationFinished(profile_id, false,
                                                         migration_token);
      }
    }

    if (profile_status == "ok" ||
        GlobalProfileMigrationGate().IsWritable(profile_id)) {
      std::map<std::string, std::string> folder_spaces;
      for (const base::Value& item : cached_folders_) {
        if (const base::DictValue* fd = item.GetIfDict()) {
          if (const std::string* fid = fd->FindString("id");
              fid && !fid->empty()) {
            const auto* space = fd->FindString("spaceId");
            folder_spaces[*fid] = space ? *space : std::string();
          }
        }
      }
      std::set<std::string> valid_space_ids;
      std::string first_profile_space;
      if (global_status == "ok" || global_status == "not_found") {
        for (const base::Value& sp_item : cached_spaces_) {
          const base::DictValue* sp = sp_item.GetIfDict();
          if (!sp || EffectiveSpaceProfileId(*sp) != profile_id) {
            continue;
          }
          if (const std::string* sid = sp->FindString("id");
              sid && !sid->empty()) {
            if (first_profile_space.empty()) {
              first_profile_space = *sid;
            }
            valid_space_ids.insert(*sid);
          }
        }
      }
      if (auto p_it = tab_placements_by_profile_.find(profile_id);
          p_it != tab_placements_by_profile_.end()) {
        for (auto& [tid, pl] : p_it->second) {
          if ((global_status == "ok" || global_status == "not_found") &&
              (!pl.space_id.empty() || pl.folder_id.empty()) &&
              !valid_space_ids.contains(pl.space_id)) {
            pl.space_id = first_profile_space;
          }
          if (!pl.folder_id.empty()) {
            auto folder = folder_spaces.find(pl.folder_id);
            if (folder == folder_spaces.end() ||
                (!folder->second.empty() && folder->second != pl.space_id)) {
              pl.folder_id.clear();
            }
          }
        }
      }
    }
  }
  if (global_status == "ok" || global_status == "not_found") {
    ReconcileActiveSpaceId();
    SaveSessionPlacements();
  }
  PushSnapshot();
}

void ZanInvarSidebar::OnCopyCurrentUrlFinished(int32_t reply_surface_id,
                                               uint64_t req_id,
                                               bool copied) {
  Reply(reply_surface_id, req_id, copied, base::Value(copied));
}

void ZanInvarSidebar::CancelPendingArchive(int tab_id) {
  auto it = pending_archives_.find(tab_id);
  if (it == pending_archives_.end()) {
    return;
  }
  PendingArchive pending = std::move(it->second);
  pending_archives_.erase(it);
  // User cancelled beforeunload: never write a ghost archive record, and clear
  // pending entry so a later unrelated close will not archive it either.
  Reply(pending.reply_surface_id, pending.req_id, false,
        base::Value("tab_close_cancelled"));
}

void ZanInvarSidebar::ReconcileActiveSpaceId() {
  const std::string active_pid = GetActiveProfileId();
  if (active_pid.empty()) {
    return;
  }
  std::string first_matching;
  bool current_matches = false;
  for (const base::Value& item : cached_spaces_) {
    const base::DictValue* sp = item.GetIfDict();
    if (!sp) {
      continue;
    }
    const std::string* sid = sp->FindString("id");
    if (!sid || sid->empty()) {
      continue;
    }
    if (EffectiveSpaceProfileId(*sp) == active_pid) {
      if (first_matching.empty()) {
        first_matching = *sid;
      }
      if (*sid == active_space_id_) {
        current_matches = true;
      }
    }
  }
  if (!current_matches) {
    active_space_id_ = first_matching;
  }
}

void ZanInvarSidebar::OnActiveProfileChanged(BrowserWindowInterface* host,
                                             Profile* /*active_profile*/) {
  if (host != browser_) {
    return;
  }
  RebindActiveTabStripObserver();
  // Clear cached per-Profile collections from previous Profile immediately
  // until the new Profile's ZanSharedStore read resolves, preventing bleed.
  // Keep `tab_placements_by_profile_` intact so live tabs in still-open
  // member Browsers retain their Space/Folder across A -> B -> A switches.
  if (cached_favorites_profile_id_ != GetActiveProfileId()) {
    cached_favorites_.clear();
    cached_folders_.clear();
    cached_archived_tabs_.clear();
    cached_tab_meta_by_url_.clear();
    restoring_archive_ids_.clear();
    cached_favorites_profile_id_.clear();
    favicon_task_tracker_.TryCancelAll();
    requested_favicon_hosts_.clear();
  }
  if (omnibox_session_) {
    omnibox_session_->Reset();
  }
  cached_omnibox_profile_id_.clear();
  cached_omnibox_seq_ = 0;
  cached_omnibox_query_.clear();
  cached_omnibox_matches_.clear();
  if (auto* active = GetActiveBrowser()) {
    active_space_id_ = WindowSpace(active);
  }
  ImportSessionPlacements();
  // Validate restored selection against the fresh catalog when the read returns.
  if (active_space_id_.empty()) {
    ReconcileActiveSpaceId();
  }
  RefreshSharedStoreState();
  SyncAllOpenTabFavicons();
  SyncExtensionsBridge();
  PushSnapshot();
}

bool ZanInvarSidebar::Init() {
  ZanInvarLoader* loader = ZanInvarLoader::Get();
  if (!loader->EnsureLoaded()) {
    return false;
  }

  constexpr char kKind[] = "sidebar";
  surface_id_ = loader->attach()(kKind, sizeof(kKind) - 1, /*clear_bg=*/0,
                                 &GetHostVtable(), this);
  while (surface_id_ <= 0 && (ZanOverlayWidget::ReclaimOneHiddenOverlay() ||
                              ZanToastWidget::ReclaimOneToast())) {
    surface_id_ = loader->attach()(kKind, sizeof(kKind) - 1, /*clear_bg=*/0,
                                   &GetHostVtable(), this);
  }
  if (surface_id_ <= 0) {
    LOG(ERROR) << "[zan-invar] zan_invar_attach failed for window "
               << window_id_;
    return false;
  }

  if (browser_) {
    session_restored_subscription_ = SessionRestore::RegisterOnSessionRestoredCallback(
        base::BindRepeating(&ZanInvarSidebar::OnSessionRestored, weak_factory_.GetWeakPtr()));
    RebindActiveTabStripObserver();
    ImportSessionPlacements();
    if (auto* mgr = ZanWindowGroupManager::GetInstance()) {
      window_group_subscription_ = mgr->RegisterActiveProfileChangedCallback(
          base::BindRepeating(&ZanInvarSidebar::OnActiveProfileChanged,
                              weak_factory_.GetWeakPtr()));
    }
    if (auto* store = ZanSharedStore::GetInstance()) {
      shared_store_subscription_ = store->RegisterChangeCallback(
          base::BindRepeating(
              [](base::WeakPtr<ZanInvarSidebar> self, uintptr_t /*origin_id*/,
                 const base::DictValue& payload) {
                if (!self) {
                  return;
                }
                const std::string* scope = payload.FindString("scope");
                const std::string* changed_pid =
                    payload.FindString("profileId");
                if (scope && *scope == "deleteSpace") {
                  if (const base::DictValue* data = payload.FindDict("data")) {
                    if (const base::ListValue* remaining_spaces =
                            data->FindList("spaces")) {
                      self->cached_spaces_ = remaining_spaces->Clone();
                    }
                    const std::string* del_sid =
                        data->FindString("deletedSpaceId");
                    const std::string* fb_sid =
                        data->FindString("fallbackSpaceId");
                    if (del_sid && fb_sid && !del_sid->empty()) {
                      if (self->active_space_id_ == *del_sid) {
                        self->active_space_id_ = *fb_sid;
                      }
                      for (auto& [pid_key, pmap] :
                           self->tab_placements_by_profile_) {
                        for (auto& [tid, pl] : pmap) {
                          if (pl.space_id == *del_sid) {
                            pl.space_id = *fb_sid;
                          }
                        }
                      }
                    }
                  }
                }
                if (scope && *scope == "profile" && changed_pid &&
                    *changed_pid != self->GetActiveProfileId()) {
                  return;
                }
                if (scope && *scope == "deleteProfile") {
                  if (changed_pid && !changed_pid->empty()) {
                    self->tab_placements_by_profile_.erase(*changed_pid);
                    const bool permanent =
                        payload.FindBool("permanent").value_or(false);
                    if (permanent) {
                      ProfileManager* pm =
                          g_browser_process
                              ? g_browser_process->profile_manager()
                              : nullptr;
                      ProfileAttributesEntry* live_entry =
                          FindProfileEntryById(pm, *changed_pid);
                      if (!live_entry || live_entry->IsOmitted() ||
                          IsProfileDirectoryMarkedForDeletion(
                              live_entry->GetPath())) {
                        GlobalProfileMigrationGate().MarkDeleting(*changed_pid);
                      }
                    } else {
                      GlobalProfileMigrationGate().ResetProfile(*changed_pid);
                    }
                    if (*changed_pid == self->GetActiveProfileId()) {
                      self->cached_favorites_.clear();
                      self->cached_folders_.clear();
                      self->cached_archived_tabs_.clear();
                      self->cached_tab_meta_by_url_.clear();
                      self->cached_favorites_profile_id_.clear();
                    }
                  }
                }
                self->RefreshSharedStoreState();
              },
              weak_factory_.GetWeakPtr()));
    }
    if (ProfileManager* pm = g_browser_process
                                 ? g_browser_process->profile_manager()
                                 : nullptr) {
      profile_manager_observation_.Observe(pm);
      profile_storage_observation_.Observe(&pm->GetProfileAttributesStorage());
    }
    if (auto* mgr = ZanWindowGroupManager::GetInstance()) {
      mgr->EnsureProfileManagerObserved();
    }
    RefreshSharedStoreState();
  }

  if (state_controller_) {
    collapse_subscription_ = state_controller_->RegisterOnCollapseChanged(
        base::BindRepeating(
            [](base::WeakPtr<ZanInvarSidebar> self,
               tabs::VerticalTabStripCollapseState /*state*/) {
              if (self) {
                self->PushSnapshot();
              }
            },
            weak_factory_.GetWeakPtr()));
  }

  snapshot_gate_.Reset();
  loader->set_insets()(surface_id_, top_inset_, leading_inset_);
  SyncAllOpenTabFavicons();
  PrefetchStoredFavicons();
  SyncExtensionsBridge();
  RefreshUpdateStatusAsync();
  update_status_poll_timer_.Start(
      FROM_HERE, base::Minutes(5),
      base::BindRepeating(&ZanInvarSidebar::RefreshUpdateStatusAsync,
                          weak_factory_.GetWeakPtr()));
  PushSnapshot();
  return true;
}

bool ZanInvarSidebar::OnAddedToWidget() {
  if (surface_id_ <= 0 || !host_view_) {
    return false;
  }
  if (attached_to_host_view_) {
    return true;
  }
  ZanInvarLoader* loader = ZanInvarLoader::Get();
  if (!loader->is_loaded()) {
    return false;
  }
  void* native_view = loader->native_view()(surface_id_);
  if (!native_view) {
    LOG(ERROR) << "[zan-invar] zan_invar_native_view returned null for surface "
               << surface_id_;
    return false;
  }
  if (!AttachInvarNativeViewPlatform(host_view_, native_view,
                                     /*forward_browser_shortcuts=*/true,
                                     reinterpret_cast<uint64_t>(this))) {
    LOG(ERROR) << "[zan-invar] platform attach failed for sidebar surface "
               << surface_id_;
    return false;
  }
  attached_to_host_view_ = true;
#if BUILDFLAG(IS_WIN)
  if (views::Widget* w = host_view_->GetWidget()) {
    ZanWinVsyncPump::Get()->RegisterSurface(reinterpret_cast<uint64_t>(this),
                                            w);
    ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(this));
  }
#endif
  OnHostBoundsChanged();
  snapshot_gate_.Reset();
  loader->set_insets()(surface_id_, top_inset_, leading_inset_);
  SyncAllOpenTabFavicons();
  PrefetchStoredFavicons();
  SyncExtensionsBridge();
  PushSnapshot();
  return true;
}

void ZanInvarSidebar::OnRemovedFromWidget() {
  if (extensions_bridge_) {
    extensions_bridge_->CloseActivePopup(
        shell_view_ ? shell_view_->GetExtensionPopupAnchor() : nullptr);
  }
#if BUILDFLAG(IS_WIN)
  ZanWinVsyncPump::Get()->UnregisterSurface(reinterpret_cast<uint64_t>(this));
#endif
  if (attached_to_host_view_ && host_view_) {
    void* native_view =
        (surface_id_ > 0 && ZanInvarLoader::Get()->is_loaded())
            ? ZanInvarLoader::Get()->native_view()(surface_id_)
            : nullptr;
    DetachInvarNativeViewPlatform(host_view_, native_view);
    attached_to_host_view_ = false;
  }
}

void ZanInvarSidebar::OnHostBoundsChanged() {
  if (!attached_to_host_view_ || !host_view_ || surface_id_ <= 0 ||
      !ZanInvarLoader::Get()->is_loaded()) {
    return;
  }
  void* native_view = ZanInvarLoader::Get()->native_view()(surface_id_);
  if (native_view) {
    const bool flyout_layout = shell_view_ && shell_view_->flyout_layout_active();
    const bool flyout_active =
        flyout_layout ||
        (state_controller_ && state_controller_->IsCollapsed()) ||
        flyout_top_corner_radius_dip_ > 0 ||
        flyout_bottom_corner_radius_dip_ > 0;
    SyncInvarNativeViewBoundsPlatform(host_view_, native_view,
                                      flyout_top_corner_radius_dip_,
                                      flyout_bottom_corner_radius_dip_,
                                      flyout_active);
#if BUILDFLAG(IS_WIN)
    ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(this));
#endif
  }
}

void ZanInvarSidebar::SetFlyoutCornerRadii(int top_radius_dip,
                                           int bottom_radius_dip) {
  const int clamped_top = top_radius_dip > 0 ? top_radius_dip : 0;
  const int clamped_bottom = bottom_radius_dip > 0 ? bottom_radius_dip : 0;
  if (flyout_top_corner_radius_dip_ == clamped_top &&
      flyout_bottom_corner_radius_dip_ == clamped_bottom) {
    return;
  }
  flyout_top_corner_radius_dip_ = clamped_top;
  flyout_bottom_corner_radius_dip_ = clamped_bottom;
  OnHostBoundsChanged();
}

// static
base::DictValue ZanInvarSidebar::BuildOverlayPayloadDict(
    const base::DictValue& overlay_request,
    bool open,
    int seq) {
  base::DictValue ov;
  ov.Set("open", open);
  if (const std::string* intent = overlay_request.FindString("intent")) {
    ov.Set("intent", *intent);
  } else {
    ov.Set("intent", "command");
  }
  if (const std::string* scope = overlay_request.FindString("scope")) {
    ov.Set("scope", *scope);
  } else {
    ov.Set("scope", "all");
  }
  if (const std::string* q = overlay_request.FindString("initialQuery")) {
    ov.Set("initialQuery", *q);
  } else {
    ov.Set("initialQuery", "");
  }
  ov.Set("seq", seq);
  return ov;
}

base::DictValue ZanInvarSidebar::AttachOverlayToSnapshot(
    base::DictValue base_snapshot,
    const base::DictValue& overlay_request,
    bool open,
    int seq) const {
  base_snapshot.Set("overlay",
                    BuildOverlayPayloadDict(overlay_request, open, seq));
  return base_snapshot;
}

void ZanInvarSidebar::StopOmniboxSession() {
  if (omnibox_session_) {
    omnibox_session_->Stop();
  }
  cached_omnibox_profile_id_.clear();
  cached_omnibox_seq_ = 0;
  cached_omnibox_query_.clear();
  cached_omnibox_matches_.clear();
}

base::DictValue ZanInvarSidebar::FlushAndBuildOverlaySnapshot(
    const base::DictValue& overlay_request,
    bool open,
    int seq) {
  StopOmniboxSession();
  snapshot_coalesce_timer_.Stop();
  snapshot_gate_.ClearPending();
  base::DictValue snap = BuildSnapshot();
  if (surface_id_ > 0 && ZanInvarLoader::Get()->is_loaded()) {
    if (std::optional<std::string> encoded = base::WriteJson(snap);
        encoded && snapshot_gate_.ShouldPush(*encoded)) {
      ZanInvarLoader::Get()->push_snapshot()(
          surface_id_, encoded->data(), static_cast<uint32_t>(encoded->size()));
    }
  }
  return AttachOverlayToSnapshot(std::move(snap), overlay_request, open, seq);
}

void ZanInvarSidebar::HandleOverlayInvokeJson(uint64_t req_id,
                                              int32_t reply_surface_id,
                                              const std::string& method,
                                              const std::string& params_json) {
  HandleInvokeJson(req_id, reply_surface_id, method, params_json);
}

void ZanInvarSidebar::SetInsets(int top_inset, int leading_inset) {
  top_inset_ = top_inset;
  leading_inset_ = leading_inset;
  if (surface_id_ > 0 && ZanInvarLoader::Get()->is_loaded()) {
    ZanInvarLoader::Get()->set_insets()(surface_id_, top_inset_,
                                        leading_inset_);
  }
}

void ZanInvarSidebar::PushSnapshot() {
  snapshot_coalesce_timer_.Stop();
  snapshot_gate_.ClearPending();
  if (surface_id_ <= 0 || !ZanInvarLoader::Get()->is_loaded()) {
    return;
  }
  base::DictValue snap = BuildSnapshot();
  std::optional<std::string> encoded = base::WriteJson(snap);
  if (!encoded) {
    return;
  }
  if (!snapshot_gate_.ShouldPush(*encoded)) {
    return;
  }
  ZanInvarLoader::Get()->push_snapshot()(
      surface_id_, encoded->data(), static_cast<uint32_t>(encoded->size()));
#if BUILDFLAG(IS_WIN)
  ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(this));
#endif
  if (shell_view_) {
    shell_view_->NotifyOverlaySnapshotUpdated(snap);
  }
}

std::string ZanInvarSidebar::GetFaviconScopeKey() const {
  BrowserWindowInterface* active = GetActiveBrowser();
  Profile* profile = active ? active->GetProfile()
                            : (browser_ ? browser_->GetProfile() : nullptr);
  if (profile && (profile->IsOffTheRecord() || profile->IsGuestSession())) {
    return "otr:" + window_id_;
  }
  const std::string active_pid = GetActiveProfileId();
  return active_pid.empty() ? std::string("p:default") : ("p:" + active_pid);
}

void ZanInvarSidebar::SyncAllOpenTabFavicons() {
  if (surface_id_ <= 0 || !ZanInvarLoader::Get()->is_loaded() ||
      !ZanInvarLoader::Get()->put_site_icon()) {
    return;
  }
  BrowserWindowInterface* active = GetActiveBrowser();
  TabStripModel* model = active ? active->GetTabStripModel() : nullptr;
  if (!model) {
    return;
  }
  const std::string scope = GetFaviconScopeKey();
  bool any_pushed = false;
  for (int i = 0; i < model->count(); ++i) {
    if (SyncFaviconForWebContents(model->GetWebContentsAt(i), scope)) {
      any_pushed = true;
    }
  }
#if BUILDFLAG(IS_WIN)
  if (any_pushed) {
    ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(this));
  }
#else
  (void)any_pushed;
#endif
}

void ZanInvarSidebar::PrefetchStoredFavicons() {
  if (surface_id_ <= 0) {
    return;
  }
  BrowserWindowInterface* active = GetActiveBrowser();
  Profile* profile = active ? active->GetProfile() : nullptr;
  if (!profile || profile->IsOffTheRecord() || profile->IsGuestSession()) {
    return;
  }
  ZanInvarLoader* loader = ZanInvarLoader::Get();
  if (!loader->is_loaded() || !loader->put_site_icon()) {
    return;
  }
  favicon::FaviconService* svc = FaviconServiceFactory::GetForProfile(
      profile, ServiceAccessType::EXPLICIT_ACCESS);
  if (!svc) {
    return;
  }
  const std::string scope = GetFaviconScopeKey();
  auto request_url = [&](const std::string* url_str) {
    if (!url_str || url_str->empty()) {
      return;
    }
    GURL url(*url_str);
    if (!url.is_valid() || !url.SchemeIsHTTPOrHTTPS()) {
      return;
    }
    const std::string host_key = NormalizeFaviconHostKey(url.spec());
    if (host_key.empty() || IsFaviconHostCached(scope, host_key) ||
        requested_favicon_hosts_.contains(host_key)) {
      return;
    }
    if (requested_favicon_hosts_.size() >= 512) {
      requested_favicon_hosts_.clear();
    }
    requested_favicon_hosts_.insert(host_key);
    svc->GetFaviconImageForPageURL(
        url,
        base::BindOnce(&ZanInvarSidebar::OnStoredFaviconFetched,
                       weak_factory_.GetWeakPtr(), scope, host_key),
        &favicon_task_tracker_);
  };
  for (const base::Value& item : cached_favorites_) {
    if (const base::DictValue* d = item.GetIfDict()) {
      request_url(d->FindString("url"));
    }
  }
  for (const base::Value& item : cached_folders_) {
    if (const base::DictValue* d = item.GetIfDict()) {
      if (const base::ListValue* items = d->FindList("items")) {
        for (const base::Value& child : *items) {
          if (const base::DictValue* cd = child.GetIfDict()) {
            request_url(cd->FindString("url"));
          }
        }
      }
    }
  }
  // `cached_archived_tabs_` appends newly archived tabs to the tail, so
  // prefetch from newest to oldest (up to 16 most recent entries).
  size_t archived_seen = 0;
  for (size_t i = cached_archived_tabs_.size(); i > 0 && archived_seen < 16;
       --i) {
    ++archived_seen;
    if (const base::DictValue* d = cached_archived_tabs_[i - 1].GetIfDict()) {
      request_url(d->FindString("url"));
    }
  }
}

void ZanInvarSidebar::OnStoredFaviconFetched(
    std::string scope,
    std::string host_key,
    const favicon_base::FaviconImageResult& result) {
  if (surface_id_ <= 0 || result.image.IsEmpty() ||
      scope != GetFaviconScopeKey()) {
    return;
  }
  if (PushFaviconBitmapIfChanged(scope, host_key, result.image.AsBitmap(),
                                 /*source_key=*/0,
                                 /*overwrite_existing=*/false)) {
#if BUILDFLAG(IS_WIN)
    ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(this));
#endif
  }
}

void ZanInvarSidebar::RebindActiveSecurityObserver() {
  content::WebContents* active_wc =
      observed_model_ ? observed_model_->GetActiveWebContents() : nullptr;
  if (active_security_observer_ &&
      active_security_observer_->web_contents() == active_wc) {
    return;
  }
  active_security_observer_.reset();
  if (active_wc) {
    active_security_observer_ =
        std::make_unique<ActiveSecurityObserver>(active_wc, this);
  }
}

void ZanInvarSidebar::ScheduleCoalescedSnapshot() {
  if (snapshot_gate_.RequestCoalesced()) {
    snapshot_coalesce_timer_.Start(
        FROM_HERE, base::Milliseconds(16),
        base::BindOnce(&ZanInvarSidebar::PushSnapshot,
                       weak_factory_.GetWeakPtr()));
  }
}

void ZanInvarSidebar::OnTabStripModelChanged(
    TabStripModel* tab_strip_model,
    const TabStripModelChange& change,
    const TabStripSelectionChange& selection) {
  const std::string active_pid = GetActiveProfileId();
#if BUILDFLAG(IS_WIN)
  auto weak_self = weak_factory_.GetWeakPtr();
#endif
  const std::string favicon_scope = GetFaviconScopeKey();
  bool favicon_pushed = false;
  if (change.type() == TabStripModelChange::kInserted) {
    if (auto* active = GetActiveBrowser()) {
      if (auto space = TakeRestoredWindowSpace(active)) {
        active_space_id_ = std::move(*space);
      }
    }
    bool inserted_real = false;
    for (const auto& inserted : change.GetInsert()->contents) {
      if (!inserted.contents) {
        continue;
      }
      if (IsEmptyPlaceholderTab(inserted.contents)) {
        continue;
      }
      inserted_real = true;
      const int tid =
          sessions::SessionTabHelper::IdForTab(inserted.contents).id();
      ApplyTransferredPlacementOrDefault(active_pid, tid);
      ImportSessionTab(inserted.contents, active_pid);
      SaveSessionTab(inserted.contents);
      if (surface_id_ > 0 &&
          SyncFaviconForWebContents(inserted.contents, favicon_scope)) {
        favicon_pushed = true;
      }
    }
    if (inserted_real && tab_strip_model) {
      std::vector<base::WeakPtr<content::WebContents>> placeholder_wcs;
      for (int i = 0; i < tab_strip_model->count(); ++i) {
        content::WebContents* wc = tab_strip_model->GetWebContentsAt(i);
        if (IsEmptyPlaceholderTab(wc)) {
          placeholder_wcs.push_back(wc->GetWeakPtr());
        }
      }
      if (ShouldPrunePlaceholderOnInsert(/*inserted_is_placeholder=*/false,
                                         !placeholder_wcs.empty())) {
        // Bind cleanup to the originating TabStripModel + placeholder WeakPtrs
        // (never `self->observed_model_`) so a Profile switch before the task
        // runs still prunes the right model without touching the new Profile.
        base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
            FROM_HERE,
            base::BindOnce(
                [](base::WeakPtr<ZanInvarSidebar> self,
                   TabStripModel* target_model,
                   std::vector<base::WeakPtr<content::WebContents>> phs) {
                  if (!self || !target_model) {
                    return;
                  }
                  // Verify target_model is still owned by host or a live member.
                  bool model_live =
                      self->browser_ &&
                      self->browser_->GetTabStripModel() == target_model;
                  if (!model_live && self->browser_) {
                    if (auto* mgr = ZanWindowGroupManager::GetInstance()) {
                      if (ZanWindowGroup* g = mgr->GetGroupForHost(self->browser_)) {
                        model_live = g->OwnsTabStripModel(target_model);
                      }
                    }
                  }
                  if (!model_live) {
                    return;
                  }
                  int real_count = 0;
                  for (int i = 0; i < target_model->count(); ++i) {
                    if (!IsEmptyPlaceholderTab(target_model->GetWebContentsAt(i))) {
                      ++real_count;
                    }
                  }
                  if (real_count <= 0) {
                    return;
                  }
                  for (const auto& ph : phs) {
                    if (!ph || !IsEmptyPlaceholderTab(ph.get())) {
                      continue;
                    }
                    const int idx = target_model->GetIndexOfWebContents(ph.get());
                    if (idx != TabStripModel::kNoTab) {
                      target_model->CloseWebContentsAt(
                          idx, TabCloseTypes::CLOSE_NONE);
                    }
                  }
                },
                weak_factory_.GetWeakPtr(), tab_strip_model,
                std::move(placeholder_wcs)));
      }
    }
  }
  if (change.type() == TabStripModelChange::kReplaced) {
    const auto* replace = change.GetReplace();
    if (replace->old_contents) {
      ForgetFaviconSource(replace->old_contents);
      if (replace->new_contents && replace->new_contents->GetBrowserContext() ==
                                       replace->old_contents->GetBrowserContext()) {
        const int old_id =
            sessions::SessionTabHelper::IdForTab(replace->old_contents).id();
        const int new_id =
            sessions::SessionTabHelper::IdForTab(replace->new_contents).id();
        auto& placements = tab_placements_by_profile_[active_pid];
        if (auto previous = placements.find(old_id);
            old_id != new_id && new_id > 0 && previous != placements.end()) {
          auto placement = std::move(previous->second);
          placements.erase(previous);
          placements[new_id] = std::move(placement);
        }
        ImportSessionTab(replace->new_contents, active_pid);
        SaveSessionTab(replace->new_contents);
      }
    }
    if (surface_id_ > 0 && replace->new_contents &&
        SyncFaviconForWebContents(replace->new_contents, favicon_scope)) {
      favicon_pushed = true;
    }
    RebindActiveSecurityObserver();
  }
  if (selection.active_tab_changed()) {
    RebindActiveSecurityObserver();
  }
  if (selection.active_tab_changed() && selection.new_contents) {
    if (surface_id_ > 0 &&
        SyncFaviconForWebContents(selection.new_contents, favicon_scope)) {
      favicon_pushed = true;
    }
  }
#if BUILDFLAG(IS_WIN)
  if (favicon_pushed) {
    ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(this));
  }
#else
  (void)favicon_pushed;
#endif
  if (change.type() == TabStripModelChange::kRemoved) {
    auto p_it = tab_placements_by_profile_.find(active_pid);
    for (const auto& removed : change.GetRemove()->contents) {
      if (!removed.contents) {
        continue;
      }
      ForgetFaviconSource(removed.contents);
      const int tid =
          sessions::SessionTabHelper::IdForTab(removed.contents).id();
      if (p_it != tab_placements_by_profile_.end()) {
        p_it->second.erase(tid);
      }
      auto it = pending_archives_.find(tid);
      if (it == pending_archives_.end()) {
        continue;
      }
      PendingArchive pending = std::move(it->second);
      pending_archives_.erase(it);
      pending.observer.reset();
      if (removed.remove_reason ==
          TabRemovedReason::kInsertedIntoOtherTabStrip) {
        // Tab was transferred live to another window (e.g. MoveTabsToExistingWindow
        // during surviving-member rescue), NOT closed: never write a ghost archive.
        Reply(pending.reply_surface_id, pending.req_id, false,
              base::Value("tab_close_cancelled"));
        continue;
      }
      if (IsProfileDeletionCommitted(pending.profile_id, pending.profile_path)) {
        Reply(pending.reply_surface_id, pending.req_id, false,
              base::Value("profile_deleting"));
        continue;
      }
      if (IsBlankOrInternalNewTab(pending.url)) {
        Reply(pending.reply_surface_id, pending.req_id, true,
              base::Value(true));
        continue;
      }
      auto* store = ZanSharedStore::GetInstance();
      if (!store) {
        Reply(pending.reply_surface_id, pending.req_id, false,
              base::Value("profile_store_unavailable"));
        continue;
      }
      base::DictValue archived;
      archived.Set("id", base::Uuid::GenerateRandomV4().AsLowercaseString());
      archived.Set("url", pending.url);
      archived.Set("title",
                   pending.title.empty() ? pending.url : pending.title);
      if (!pending.space_id.empty()) {
        archived.Set("spaceId", pending.space_id);
      }
      archived.Set("archivedAt",
                   base::Time::Now().InMillisecondsFSinceUnixEpoch());
      store->WriteProfile(
          pending.profile_id,
          MakeCollectionUpsertPatch("archivedTabs", std::move(archived)),
          reinterpret_cast<uintptr_t>(this),
          base::BindOnce(
              [](base::WeakPtr<ZanInvarSidebar> self, int32_t sid, uint64_t rid,
                 std::string restore_pid, base::FilePath restore_profile_path,
                 std::string restore_url, bool ok, uint64_t /*ver*/,
                 std::string err, base::DictValue /*applied*/) {
                if (!ok) {
                  // Roll back in the original Profile unless deletion has
                  // irreversibly committed (a cancellable beforeunload Stay
                  // keeps the Profile alive so the tab must not be dropped).
                  if (!IsProfileDeletionCommitted(restore_pid,
                                                  restore_profile_path)) {
                    if (ProfileManager* pm =
                            g_browser_process
                                ? g_browser_process->profile_manager()
                                : nullptr) {
                      if (Profile* rp =
                              pm->GetProfileByPath(restore_profile_path)) {
                        ReopenUrlInProfile(rp, restore_url,
                                           /*foreground=*/false);
                      }
                    }
                  }
                  if (self) {
                    self->Reply(sid, rid, false,
                                base::Value(err.empty() ? "archive_write_failed"
                                                        : err));
                  }
                  return;
                }
                if (self) {
                  self->Reply(sid, rid, true, base::Value(true));
                }
              },
              weak_factory_.GetWeakPtr(), pending.reply_surface_id,
              pending.req_id, pending.profile_id, pending.profile_path,
              pending.url));
    }
  }
  PushSnapshot();
#if BUILDFLAG(IS_WIN)
  if (selection.active_tab_changed() && weak_self && weak_self->host_view_) {
    // Keep an active Flyout sidebar above the newly activated tab's
    // LegacyRenderWidgetHostHWND immediately; zan_invar_view_win.cc's WinEvent
    // hook also catches any late/asynchronous sibling reorders thereafter.
    RaiseFlyoutAboveSiblingsPlatform(weak_self->host_view_);
  }
#endif
}

void ZanInvarSidebar::OnTabChangedAt(tabs::TabInterface* tab,
                                     TabChangeType /*change_type*/) {
  if (surface_id_ > 0 && tab &&
      SyncFaviconForWebContents(tab->GetContents(), GetFaviconScopeKey())) {
#if BUILDFLAG(IS_WIN)
    ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(this));
#endif
  }
  ScheduleCoalescedSnapshot();
}

#if CHROME_VERSION_MAJOR >= 160
void ZanInvarSidebar::OnTabPinnedStateChanged(tabs::TabHandle /*tab_handle*/) {
  PushSnapshot();
}

// M160 delivers mute and audibility changes separately from OnTabChangedAt.
void ZanInvarSidebar::OnTabAudioChanged(tabs::TabInterface* /*tab*/) {
  ScheduleCoalescedSnapshot();
}
#else
void ZanInvarSidebar::OnTabPinnedStateChanged(tabs::TabInterface* /*tab*/,
                                              int /*index*/) {
  PushSnapshot();
}
#endif

void ZanInvarSidebar::OnSplitTabChanged(const SplitTabChange& /*change*/) {
  PushSnapshot();
}

void ZanInvarSidebar::OnTabStripModelDestroyed(TabStripModel* tab_strip_model) {
  if (observed_model_ == tab_strip_model) {
    active_security_observer_.reset();
    observed_model_->RemoveObserver(this);
    observed_model_ = nullptr;
  }
}

void ZanInvarSidebar::OnProfileManagerDestroying() {
  profile_storage_observation_.Reset();
  profile_manager_observation_.Reset();
}

void ZanInvarSidebar::OnProfileAdded(const base::FilePath& /*profile_path*/) {
  PushSnapshot();
}

void ZanInvarSidebar::OnProfileWasRemoved(
    const base::FilePath& /*profile_path*/,
    const std::u16string& /*profile_name*/) {
  PushSnapshot();
}

void ZanInvarSidebar::OnProfileNameChanged(
    const base::FilePath& /*profile_path*/,
    const std::u16string& /*old_profile_name*/) {
  PushSnapshot();
}

void ZanInvarSidebar::OnProfileIsOmittedChanged(
    const base::FilePath& /*profile_path*/) {
  PushSnapshot();
}

// static
void ZanInvarSidebar::OnInvokeJsonThunk(void* host_ctx,
                                        uint64_t req_id,
                                        const char* method,
                                        uint32_t method_len,
                                        const char* params_json,
                                        uint32_t params_len) {
  if (!host_ctx || !method) {
    return;
  }
  auto* self = static_cast<ZanInvarSidebar*>(host_ctx);
  std::string m(method, method_len);
  std::string p =
      (params_json && params_len > 0) ? std::string(params_json, params_len)
                                      : std::string("{}");
  self->HandleInvokeJson(req_id, self->surface_id_, m, p);
}

// static
void ZanInvarSidebar::OnSetDragRectsThunk(void* host_ctx,
                                          const ZanInvarRect* rects,
                                          uint32_t count) {
  if (!host_ctx) {
    return;
  }
  static_cast<ZanInvarSidebar*>(host_ctx)->HandleSetDragRects(rects, count);
}

// static
void ZanInvarSidebar::OnUnhandledKeyThunk(void* host_ctx,
                                          uint32_t key_code,
                                          uint32_t mods) {
  if (!host_ctx) {
    return;
  }
  static_cast<ZanInvarSidebar*>(host_ctx)->HandleUnhandledKey(key_code, mods);
}

void ZanInvarSidebar::HandleInvokeJson(uint64_t req_id,
                                       int32_t reply_surface_id,
                                       const std::string& method,
                                       const std::string& params_json) {
#if BUILDFLAG(IS_WIN)
  ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(this));
#endif
  BrowserWindowInterface* active_browser = GetActiveBrowser();
  if (!browser_ || !active_browser) {
    Reply(reply_surface_id, req_id, false, base::Value("no_browser"));
    return;
  }
  TabStripModel* model = active_browser->GetTabStripModel();
  if (!model) {
    Reply(reply_surface_id, req_id, false, base::Value("no_tab_strip"));
    return;
  }

  std::optional<base::DictValue> parsed = base::JSONReader::ReadDict(
      params_json, base::JSON_PARSE_CHROMIUM_EXTENSIONS);
  const base::DictValue empty_params;
  const base::DictValue& params = parsed ? *parsed : empty_params;

  if (method == "getSnapshot") {
    Reply(reply_surface_id, req_id, true, base::Value(BuildSnapshot()));
    return;
  }

  if (method == "setTopToolbarVisible") {
    auto visible = params.FindBool("visible");
    if (!visible) {
      Reply(reply_surface_id, req_id, false, base::Value("missing_visible"));
      return;
    }
    // Always target the top-level host browser (member browsers always hide
    // their own top toolbar by Route D design).
    const bool ok = SetTopToolbarVisible(browser_, *visible);
    PushSnapshot();
    Reply(reply_surface_id, req_id, ok, base::Value(ok));
    return;
  }

  if (method == "setSidebarWidth") {
    auto width = params.FindInt("width");
    if (!width || *width < 160 || *width > 520) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_width"));
      return;
    }
    const bool ok = shell_view_ && shell_view_->ResizeSidebarToWidth(*width);
    PushSnapshot();
    Reply(reply_surface_id, req_id, ok, base::Value(ok));
    return;
  }

  if (method == "showProfileInWindow") {
    Profile* host_profile = browser_->GetProfile();
    if (!host_profile || host_profile->IsOffTheRecord() ||
        host_profile->IsGuestSession()) {
      Reply(reply_surface_id, req_id, false,
            base::Value("off_the_record_disallowed"));
      return;
    }
    const std::string* id = params.FindString("id");
    if (!id || id->empty()) {
      Reply(reply_surface_id, req_id, false, base::Value("missing_profile_id"));
      return;
    }
    std::string requested_space_id;
    if (const std::string* space_id = params.FindString("spaceId");
        space_id && !space_id->empty()) {
      requested_space_id = *space_id;
    }
    const std::string* raw_url = params.FindString("url");
    GURL initial_url =
        (raw_url && !raw_url->empty())
            ? ResolveNavUrl(host_profile, *raw_url).url
            : GURL();
    ProfileManager* pm =
        g_browser_process ? g_browser_process->profile_manager() : nullptr;
    ProfileAttributesEntry* entry = FindProfileEntryById(pm, *id);
    if (!entry) {
      Reply(reply_surface_id, req_id, false, base::Value("profile_not_found"));
      return;
    }
    const uint64_t seq = ++show_profile_seq_;
    pm->LoadProfileByPath(
        entry->GetPath(), /*incognito=*/false,
        base::BindOnce(
            [](base::WeakPtr<ZanInvarSidebar> self, int32_t reply_sid,
               uint64_t rid, uint64_t seq, std::string requested_space_id,
               GURL url, Profile* loaded) {
              if (!self || !self->browser_) {
                return;
              }
              if (seq != self->show_profile_seq_) {
                self->Reply(reply_sid, rid, true, base::Value(false));
                return;
              }
              if (!loaded) {
                self->Reply(reply_sid, rid, false,
                            base::Value("profile_load_failed"));
                return;
              }
              ZanWindowGroup* group =
                  ZanWindowGroupManager::GetInstance()->GetOrCreateGroup(
                      self->browser_);
              const bool ok = group && group->ShowProfile(loaded, url);
              if (ok && !requested_space_id.empty()) {
                self->active_space_id_ = requested_space_id;
              }
              self->RebindActiveTabStripObserver();
              if (self->active_space_id_.empty()) {
                self->ReconcileActiveSpaceId();
              }
              if (auto* active = self->GetActiveBrowser(); ok && active) {
                SaveWindowSpace(active, self->active_space_id_);
              }
              self->RefreshSharedStoreState();
              self->PushSnapshot();
              self->Reply(reply_sid, rid, ok,
                          ok ? base::Value(true)
                             : base::Value("profile_switch_failed"));
            },
            weak_factory_.GetWeakPtr(), reply_surface_id, req_id, seq,
            std::move(requested_space_id), std::move(initial_url)));
    return;
  }

  if (method == "activateTab") {
    auto id = params.FindInt("id");
    auto idx = id ? FindTabIndexById(model, *id) : std::nullopt;
    if (!idx) {
      Reply(reply_surface_id, req_id, false, base::Value("tab_not_found"));
      return;
    }
    model->ActivateTabAt(*idx);
#if BUILDFLAG(IS_WIN)
    ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(this));
    if ((shell_view_ && shell_view_->flyout_layout_active()) ||
        (state_controller_ && state_controller_->IsCollapsed())) {
      RaiseFlyoutAboveSiblingsPlatform(host_view_);
    }
#endif
    Reply(reply_surface_id, req_id, true, base::Value(true));
    return;
  }

  if (method == "createTab") {
    const std::string* url = params.FindString("url");
    if (url && !url->empty()) {
      chrome::AddTabAt(active_browser,
                       ResolveNavUrl(active_browser->GetProfile(), *url).url,
                       -1, true);
    } else {
      ScopedBypassShortcutIntercept bypass;
      chrome::ExecuteCommand(active_browser, IDC_NEW_TAB);
    }
    Reply(reply_surface_id, req_id, true, base::Value(true));
    return;
  }

  if (method == "closeTab") {
    auto id = params.FindInt("id");
    auto idx = id ? FindTabIndexById(model, *id) : std::nullopt;
    if (!idx) {
      Reply(reply_surface_id, req_id, false, base::Value("tab_not_found"));
      return;
    }
    base::WeakPtr<ZanInvarSidebar> self = weak_factory_.GetWeakPtr();
    model->CloseWebContentsAt(
        *idx, TabCloseTypes::CLOSE_USER_GESTURE |
                  TabCloseTypes::CLOSE_CREATE_HISTORICAL_TAB);
    if (self) {
      self->Reply(reply_surface_id, req_id, true, base::Value(true));
    }
    return;
  }

  if (method == "navigate") {
    const std::string* raw_url = params.FindString("url");
    if (!raw_url) {
      Reply(reply_surface_id, req_id, false, base::Value("missing_url"));
      return;
    }
    int idx = model->active_index();
    if (const base::Value* id_val = params.Find("id");
        id_val && !id_val->is_none()) {
      if (!id_val->is_int() || id_val->GetInt() <= 0) {
        Reply(reply_surface_id, req_id, false, base::Value("tab_not_found"));
        return;
      }
      auto found = FindTabIndexById(model, id_val->GetInt());
      if (!found) {
        Reply(reply_surface_id, req_id, false, base::Value("tab_not_found"));
        return;
      }
      idx = *found;
    }
    content::WebContents* wc =
        (idx >= 0 && idx < model->count()) ? model->GetWebContentsAt(idx)
                                           : nullptr;
    if (!wc) {
      Reply(reply_surface_id, req_id, false, base::Value("tab_not_found"));
      return;
    }
    const ResolvedNav nav =
        ResolveNavUrl(active_browser->GetProfile(), *raw_url);
    if (IsEmptyPlaceholderTab(wc)) {
      // Never mutate the invisible empty-window placeholder into a real tab;
      // open a fresh real tab and let OnTabStripModelChanged prune the
      // placeholder with CLOSE_NONE.
      chrome::AddTabAt(active_browser, nav.url, -1, /*foreground=*/true);
    } else {
      wc->GetController().LoadURL(nav.url, content::Referrer(), nav.transition,
                                  std::string());
    }
    Reply(reply_surface_id, req_id, true, base::Value(true));
    return;
  }

  if (method == "executeCommand") {
    const std::string* cmd = params.FindString("command");
    const int cmd_id = cmd ? ResolveCommandId(*cmd) : 0;
    if (cmd_id == 0) {
      Reply(reply_surface_id, req_id, false, base::Value("unknown_command"));
      return;
    }
    content::WebContents* active_wc = model ? model->GetActiveWebContents() : nullptr;
    const EmptyTabCommandAction empty_action = DecideCommandOnEmptyPlaceholder(
        *cmd, IsEmptyPlaceholderTab(active_wc));
    if (empty_action == EmptyTabCommandAction::kSuppress) {
      Reply(reply_surface_id, req_id, true, base::Value(false));
      return;
    }
    if (empty_action == EmptyTabCommandAction::kCloseWindow) {
      base::WeakPtr<ZanInvarSidebar> self = weak_factory_.GetWeakPtr();
      chrome::CloseWindow(browser_);
      if (self) {
        self->Reply(reply_surface_id, req_id, true, base::Value(true));
      }
      return;
    }
    base::WeakPtr<ZanInvarSidebar> self = weak_factory_.GetWeakPtr();
    ScopedBypassShortcutIntercept bypass;
    const bool executed = chrome::ExecuteCommand(active_browser, cmd_id);
    if (self) {
      self->Reply(reply_surface_id, req_id, executed, base::Value(executed));
    }
    return;
  }

  if (method == "toggleSidebar") {
    if (state_controller_) {
      SidebarCollapseState cur = SidebarCollapseState::kExpanded;
      switch (state_controller_->GetCollapseState()) {
        case tabs::VerticalTabStripCollapseState::kCollapsed:
          cur = SidebarCollapseState::kCollapsed;
          break;
        case tabs::VerticalTabStripCollapseState::kCollapsing:
          cur = SidebarCollapseState::kCollapsing;
          break;
        case tabs::VerticalTabStripCollapseState::kExpanded:
          cur = SidebarCollapseState::kExpanded;
          break;
      }
      state_controller_->RequestCollapse(ComputeNextCollapsedOnToggle(cur));
      Reply(reply_surface_id, req_id, true, base::Value(true));
      return;
    }
    Reply(reply_surface_id, req_id, false, base::Value("no_state_controller"));
    return;
  }

  if (method == "setFrameColor") {
    auto r = params.FindInt("r");
    auto g = params.FindInt("g");
    auto b = params.FindInt("b");
    if (browser_ && r && g && b) {
      const uint32_t rc = static_cast<uint32_t>(std::clamp(*r, 0, 255));
      const uint32_t gc = static_cast<uint32_t>(std::clamp(*g, 0, 255));
      const uint32_t bc = static_cast<uint32_t>(std::clamp(*b, 0, 255));
      SetFrameColorForBrowser(browser_,
                              0xFF000000u | (rc << 16) | (gc << 8) | bc);
      Reply(reply_surface_id, req_id, true, base::Value(true));
      return;
    }
    Reply(reply_surface_id, req_id, false, base::Value("invalid_frame_color"));
    return;
  }

  if (method == "openCommandOverlay") {
    const std::string* intent = params.FindString("intent");
    const std::string* scope = params.FindString("scope");
    const std::string* query = params.FindString("initialQuery");
    const std::string intent_copy = intent ? *intent : std::string("command");
    const std::string scope_copy = scope ? *scope : std::string("all");
    const std::string query_copy = query ? *query : std::string();
    const bool ok = shell_view_ != nullptr;
    if (ok) {
      if (intent_copy == "settings") {
        RefreshUpdateStatusAsync();
      }
      // Post asynchronously out of the C-ABI invoke stack so switching or
      // creating the overlay surface never re-enters Invar inside a callback.
      base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE,
          base::BindOnce(
              [](base::WeakPtr<ZanInvarSidebar> self, std::string intent_v,
                 std::string scope_v, std::string query_v) {
                if (self && self->shell_view_) {
                  self->shell_view_->ShowCommandOverlay(intent_v, scope_v,
                                                        query_v);
                }
              },
              weak_factory_.GetWeakPtr(), intent_copy, scope_copy, query_copy));
    }
    Reply(reply_surface_id, req_id, ok, base::Value(ok));
    return;
  }

  if (method == "omniboxQuery") {
    const std::string* raw_q = params.FindString("query");
    const std::string query = raw_q ? *raw_q : std::string();
    const int raw_seq = params.FindInt("seq").value_or(0);
    const uint64_t seq = raw_seq > 0 ? static_cast<uint64_t>(raw_seq) : 0;
    const bool is_new_tab = params.FindBool("newTab").value_or(false);
    Profile* active_profile =
        active_browser ? active_browser->GetProfile() : nullptr;
    if (!active_profile || seq == 0) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_omnibox_query"));
      return;
    }
    if (!omnibox_session_) {
      omnibox_session_ = std::make_unique<ZanOmniboxSession>(
          base::BindRepeating(&ZanInvarSidebar::OnOmniboxResults,
                              weak_factory_.GetWeakPtr()));
    }
    const std::string active_pid = GetActiveProfileId();
    if (cached_omnibox_profile_id_ == active_pid && seq < cached_omnibox_seq_) {
      Reply(reply_surface_id, req_id, true, base::Value(false));
      return;
    }
    cached_omnibox_profile_id_ = active_pid;
    cached_omnibox_seq_ = seq;
    cached_omnibox_query_ = query;
    cached_omnibox_matches_ =
        omnibox_session_->Query(active_profile, active_pid, seq, query, is_new_tab);
    Reply(reply_surface_id, req_id, true, base::Value(true));
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(
            [](base::WeakPtr<ZanInvarSidebar> self, uint64_t expected_seq) {
              if (!self || !self->shell_view_ ||
                  self->cached_omnibox_seq_ != expected_seq) {
                return;
              }
              self->shell_view_->NotifyOverlaySnapshotUpdated(
                  self->BuildSnapshot());
            },
            weak_factory_.GetWeakPtr(), seq));
    return;
  }

  if (method == "omniboxStop") {
    StopOmniboxSession();
    Reply(reply_surface_id, req_id, true, base::Value(true));
    return;
  }

  if (method == "copyText") {
    const std::string* text = params.FindString("text");
    if (!text || text->empty()) {
      Reply(reply_surface_id, req_id, false, base::Value("empty_text"));
      return;
    }
    ui::ScopedClipboardWriter(ui::ClipboardBuffer::kCopyPaste)
        .WriteText(base::UTF8ToUTF16(*text));
    if (const std::string* toast = params.FindString("toast");
        toast && !toast->empty() && shell_view_) {
      shell_view_->ShowToast(*toast);
    }
    Reply(reply_surface_id, req_id, true, base::Value(true));
    return;
  }

  if (method == "triggerExtensionAction") {
    const std::string* ext_id = params.FindString("id");
    if (!ext_id || ext_id->empty() || !active_browser || !shell_view_) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_extension"));
      return;
    }
    if (!extensions_bridge_) {
      SyncExtensionsBridge();
    }
    const int x = params.FindInt("x").value_or(0);
    const int y = params.FindInt("y").value_or(0);
    const int w = params.FindInt("w").value_or(28);
    const int h = params.FindInt("h").value_or(28);
    views::View* anchor = shell_view_->PrepareExtensionPopupAnchor(x, y, w, h);
    const bool ok =
        extensions_bridge_->TriggerAction(active_browser, *ext_id, anchor);
    Reply(reply_surface_id, req_id, ok,
          ok ? base::Value(true) : base::Value("extension_action_failed"));
    return;
  }

  if (method == "setExtensionPinned") {
    const std::string* ext_id = params.FindString("id");
    const std::optional<bool> pinned = params.FindBool("pinned");
    if (!ext_id || ext_id->empty() || !pinned.has_value()) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_extension"));
      return;
    }
    if (!extensions_bridge_) {
      SyncExtensionsBridge();
    }
    const bool ok = extensions_bridge_->SetPinned(*ext_id, *pinned);
    Reply(reply_surface_id, req_id, ok,
          ok ? base::Value(true) : base::Value("extension_pin_failed"));
    return;
  }

  if (method == "getUpdateStatus") {
    RefreshUpdateStatusAsync();
    Reply(reply_surface_id, req_id, true,
          base::Value(UpdateStatusToDict(cached_update_status_)));
    return;
  }

  if (method == "checkForUpdates") {
    if (update_check_in_flight_) {
      Reply(reply_surface_id, req_id, true,
            base::Value(UpdateStatusToDict(cached_update_status_)));
      return;
    }
    update_check_in_flight_ = true;
    cached_update_status_.state = "checking";
    cached_update_status_.message.clear();
    const uint64_t seq = ++update_status_seq_;
    PushSnapshot();
    const base::FilePath user_data_dir = GetZanUserDataDir();
    const base::FilePath exe_dir = GetZanExecutableDir();
    base::ThreadPool::PostTaskAndReplyWithResult(
        FROM_HERE,
        {base::MayBlock(), base::TaskPriority::USER_VISIBLE,
         base::TaskShutdownBehavior::CONTINUE_ON_SHUTDOWN},
        base::BindOnce(&RunCheckForUpdatesBlocking, user_data_dir, exe_dir),
        base::BindOnce(&ZanInvarSidebar::OnCheckForUpdatesFinished,
                       weak_factory_.GetWeakPtr(), seq, reply_surface_id,
                       req_id));
    PollInFlightUpdateStatus(seq);
    return;
  }

  if (method == "restartToUpdate") {
    if (cached_update_status_.state != "ready") {
      Reply(reply_surface_id, req_id, false, base::Value("no_update_ready"));
      return;
    }
    if (update_relaunch_in_flight_) {
      Reply(reply_surface_id, req_id, true, base::Value(true));
      return;
    }
    update_relaunch_in_flight_ = true;
    const base::FilePath user_data_dir = GetZanUserDataDir();
    const base::FilePath exe_dir = GetZanExecutableDir();
    base::ThreadPool::PostTaskAndReplyWithResult(
        FROM_HERE,
        {base::MayBlock(), base::TaskPriority::USER_VISIBLE,
         base::TaskShutdownBehavior::CONTINUE_ON_SHUTDOWN},
        base::BindOnce(&LaunchUpdaterRelaunch, user_data_dir, exe_dir),
        base::BindOnce(&ZanInvarSidebar::OnUpdaterRelaunchLaunched,
                       weak_factory_.GetWeakPtr(), reply_surface_id, req_id));
    return;
  }

  if (method == "moveTab") {
    auto id = params.FindInt("id");
    auto idx = id ? FindTabIndexById(model, *id) : std::nullopt;
    if (!idx) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_move"));
      return;
    }
    int to_index = -1;
    if (auto before_id = params.FindInt("beforeId")) {
      auto before_idx = FindTabIndexById(model, *before_id);
      if (!before_idx) {
        Reply(reply_surface_id, req_id, false, base::Value("invalid_move"));
        return;
      }
      to_index = (*idx < *before_idx) ? (*before_idx - 1) : *before_idx;
    } else if (auto ti = params.FindInt("toIndex")) {
      if (*ti < 0 || *ti >= model->count()) {
        Reply(reply_surface_id, req_id, false, base::Value("invalid_move"));
        return;
      }
      to_index = *ti;
    } else {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_move"));
      return;
    }
    const bool is_pinned = model->IsTabPinned(*idx);
    const int first_non_pinned = model->IndexOfFirstNonPinnedTab();
    const int min_idx = is_pinned ? 0 : first_non_pinned;
    const int max_idx =
        is_pinned ? (first_non_pinned - 1) : (model->count() - 1);
    if (max_idx < min_idx) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_move"));
      return;
    }
    to_index = std::clamp(to_index, min_idx, max_idx);
    if (to_index != *idx) {
      model->MoveWebContentsAt(*idx, to_index, false);
    }
    Reply(reply_surface_id, req_id, true, base::Value(true));
    return;
  }

  if (method == "setTabPinned") {
    auto id = params.FindInt("id");
    auto pinned = params.FindBool("pinned");
    auto idx = id ? FindTabIndexById(model, *id) : std::nullopt;
    if (!idx || !pinned) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_pin"));
      return;
    }
    model->SetTabPinned(*idx, *pinned);
    Reply(reply_surface_id, req_id, true, base::Value(true));
    return;
  }

  if (method == "setTabMuted") {
    auto id = params.FindInt("id");
    auto muted = params.FindBool("muted");
    auto idx = id ? FindTabIndexById(model, *id) : std::nullopt;
    if (!idx || !muted) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_mute"));
      return;
    }
    const bool ok = SetTabMuted(model->GetWebContentsAt(*idx), *muted);
    Reply(reply_surface_id, req_id, ok, base::Value(ok));
    return;
  }

  if (method == "duplicateTab") {
    auto id = params.FindInt("id");
    auto idx = id ? FindTabIndexById(model, *id)
                  : std::optional<int>(model->active_index());
    if (!idx || *idx < 0 || *idx >= model->count()) {
      Reply(reply_surface_id, req_id, false, base::Value("tab_not_found"));
      return;
    }
    const bool ok = DuplicateTabAtIndex(active_browser, *idx);
    Reply(reply_surface_id, req_id, ok, base::Value(ok));
    return;
  }

  if (method == "copyCurrentUrl") {
    if (!shell_view_) {
      Reply(reply_surface_id, req_id, false, base::Value(false));
      return;
    }
    shell_view_->CopyCurrentUrl(base::BindOnce(
        &ZanInvarSidebar::OnCopyCurrentUrlFinished, weak_factory_.GetWeakPtr(),
        reply_surface_id, req_id));
    return;
  }

  if (method == "toggleSplit") {
    auto id = params.FindInt("id");
    auto idx = id ? FindTabIndexById(model, *id)
                  : std::optional<int>(model->active_index());
    if (!idx || *idx < 0 || *idx >= model->count()) {
      Reply(reply_surface_id, req_id, false, base::Value("tab_not_found"));
      return;
    }
    if (auto split = model->GetSplitForTab(*idx); split.has_value()) {
      model->RemoveSplit(*split);
      Reply(reply_surface_id, req_id, true, base::Value(true));
      return;
    }
    int active = model->active_index();
    if (active < 0 || active >= model->count() ||
        IsEmptyPlaceholderTab(model->GetWebContentsAt(active)) ||
        IsEmptyPlaceholderTab(model->GetWebContentsAt(*idx)) ||
        model->GetSplitForTab(active).has_value()) {
      Reply(reply_surface_id, req_id, false, base::Value("cannot_split"));
      return;
    }
    int partner = *idx;
    if (partner == active) {
      partner = TabStripModel::kNoTab;
      if (active + 1 < model->count() &&
          !IsEmptyPlaceholderTab(model->GetWebContentsAt(active + 1)) &&
          !model->GetSplitForTab(active + 1).has_value()) {
        partner = active + 1;
      } else if (active - 1 >= 0 &&
                 !IsEmptyPlaceholderTab(model->GetWebContentsAt(active - 1)) &&
                 !model->GetSplitForTab(active - 1).has_value()) {
        partner = active - 1;
      } else {
        content::WebContents* created = chrome::AddAndReturnTabAt(
            active_browser, GURL("chrome://newtab/"), -1, false);
        active = model->active_index();
        partner = created ? model->GetIndexOfWebContents(created)
                          : TabStripModel::kNoTab;
      }
    }
    if (active >= 0 && active < model->count() && partner >= 0 &&
        partner < model->count() && partner != active &&
        !model->GetSplitForTab(active).has_value() &&
        !model->GetSplitForTab(partner).has_value()) {
      model->AddToNewSplit({partner}, split_tabs::SplitTabVisualData(),
                           split_tabs::SplitTabCreatedSource::kToolbarButton);
      Reply(reply_surface_id, req_id, true, base::Value(true));
      return;
    }
    Reply(reply_surface_id, req_id, false, base::Value("cannot_split"));
    return;
  }

  if (method == "swapSplitPanes") {
    int idx = model->active_index();
    if (auto id = params.FindInt("id")) {
      if (auto found = FindTabIndexById(model, *id)) {
        idx = *found;
      } else {
        Reply(reply_surface_id, req_id, false, base::Value("tab_not_found"));
        return;
      }
    }
    if (idx < 0 || idx >= model->count()) {
      Reply(reply_surface_id, req_id, false, base::Value("tab_not_found"));
      return;
    }
    auto split = model->GetSplitForTab(idx);
    if (!split.has_value()) {
      Reply(reply_surface_id, req_id, false, base::Value("not_in_split"));
      return;
    }
    model->ReverseTabsInSplit(*split);
    PushSnapshot();
    Reply(reply_surface_id, req_id, true, base::Value(true));
    return;
  }

  if (method == "setSidebarExpandOnHover") {
    auto enabled = params.FindBool("enabled");
    if (!enabled || !state_controller_) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_hover"));
      return;
    }
    state_controller_->SetExpandOnHoverEnabled(*enabled);
    PushSnapshot();
    Reply(reply_surface_id, req_id, true, base::Value(*enabled));
    return;
  }

  if (method == "addFavorite" || method == "removeFavorite" ||
      method == "createFolder" || method == "toggleFolderCollapsed" ||
      method == "deleteFolder" || method == "moveTabToFolder" ||
      method == "archiveTab" || method == "restoreArchivedTab") {
    Profile* prof = active_browser->GetProfile();
    const std::string pid = ProfileIdFor(prof);
    auto* store = ZanSharedStore::GetInstance();
    if (!prof || prof->IsOffTheRecord() || prof->IsGuestSession() ||
        !ZanSharedStore::IsSafeProfileId(pid) || !store) {
      Reply(reply_surface_id, req_id, false,
            base::Value("profile_store_unavailable"));
      return;
    }
    // Block all Profile mutations while legacy migration is still pending or
    // failed (e.g. corrupt global.json), so user actions can never create a
    // bare profiles/<id>.json that flips profileStatus to "ok" and seals off
    // recovery on the next launch.
    if (!GlobalProfileMigrationGate().IsWritable(pid)) {
      Reply(reply_surface_id, req_id, false, base::Value("profile_not_ready"));
      return;
    }
    auto send_write_reply = base::BindOnce(
        [](base::WeakPtr<ZanInvarSidebar> self, int32_t sid, uint64_t rid,
           bool ok, uint64_t /*ver*/, std::string err,
           base::DictValue /*applied*/) {
          if (!self) {
            return;
          }
          self->Reply(sid, rid, ok,
                      ok ? base::Value(true) : base::Value(std::move(err)));
        },
        weak_factory_.GetWeakPtr(), reply_surface_id, req_id);

    if (method == "addFavorite") {
      std::string url;
      std::string title;
      if (const std::string* u = params.FindString("url")) {
        url = *u;
      }
      if (const std::string* t = params.FindString("title")) {
        title = *t;
      }
      if (url.empty()) {
        const int aidx = model->active_index();
        if (aidx >= 0 && aidx < model->count()) {
          if (content::WebContents* wc = model->GetWebContentsAt(aidx)) {
            url = wc->GetVisibleURL().spec();
            if (title.empty()) {
              title = base::UTF16ToUTF8(wc->GetTitle());
            }
          }
        }
      }
      if (IsBlankOrInternalNewTab(url)) {
        Reply(reply_surface_id, req_id, false, base::Value("invalid_url"));
        return;
      }
      if (cached_favorites_profile_id_ != pid) {
        Reply(reply_surface_id, req_id, false, base::Value("profile_not_ready"));
        return;
      }
      for (const base::Value& item : cached_favorites_) {
        if (const base::DictValue* d = item.GetIfDict()) {
          if (const std::string* eu = d->FindString("url");
              eu && *eu == url) {
            Reply(reply_surface_id, req_id, true, base::Value(true));
            return;
          }
        }
      }
      if (cached_favorites_.size() >= 8u) {
        Reply(reply_surface_id, req_id, false, base::Value("favorites_full"));
        return;
      }
      base::DictValue fav;
      fav.Set("id", FavoriteIdForUrl(url));
      fav.Set("url", url);
      fav.Set("title", title.empty() ? url : title);
      store->WriteProfile(
          pid, MakeCollectionUpsertPatch("favorites", std::move(fav)),
          reinterpret_cast<uintptr_t>(this), std::move(send_write_reply));
      return;
    }

    if (method == "removeFavorite") {
      const std::string* id = params.FindString("id");
      if (!id || id->empty()) {
        Reply(reply_surface_id, req_id, false, base::Value("missing_id"));
        return;
      }
      store->WriteProfile(pid, MakeCollectionRemovePatch("favorites", *id),
                          reinterpret_cast<uintptr_t>(this),
                          std::move(send_write_reply));
      return;
    }

    if (method == "createFolder") {
      const std::string* raw_name = params.FindString("name");
      std::string name = raw_name ? *raw_name : std::string();
      base::TrimWhitespaceASCII(name, base::TRIM_ALL, &name);
      if (name.empty()) {
        Reply(reply_surface_id, req_id, false, base::Value("missing_name"));
        return;
      }
      const std::string* req_space = params.FindString("spaceId");
      const std::string space_id =
          (req_space && !req_space->empty()) ? *req_space : active_space_id_;
      base::DictValue folder;
      folder.Set("id", base::Uuid::GenerateRandomV4().AsLowercaseString());
      folder.Set("name", name);
      if (!space_id.empty()) {
        folder.Set("spaceId", space_id);
      }
      folder.Set("collapsed", false);
      store->WriteProfile(
          pid, MakeCollectionUpsertPatch("folders", std::move(folder)),
          reinterpret_cast<uintptr_t>(this), std::move(send_write_reply));
      return;
    }

    if (method == "toggleFolderCollapsed") {
      const std::string* id = params.FindString("id");
      auto collapsed = params.FindBool("collapsed");
      if (!id || id->empty() || !collapsed ||
          cached_favorites_profile_id_ != pid) {
        Reply(reply_surface_id, req_id, false, base::Value("folder_not_found"));
        return;
      }
      // Patch ONLY the `collapsed` field on the single-threaded io_runner_ so
      // a stale window can never resurrect an already-deleted Folder or
      // overwrite a concurrent DeleteSpace spaceId re-home.
      store->WriteProfile(
          pid,
          MakeCollectionFieldPatch("folders", *id, "collapsed",
                                   base::Value(*collapsed)),
          reinterpret_cast<uintptr_t>(this), std::move(send_write_reply));
      return;
    }

    if (method == "deleteFolder") {
      const std::string* id = params.FindString("id");
      if (!id || id->empty()) {
        Reply(reply_surface_id, req_id, false, base::Value("missing_id"));
        return;
      }
      base::DictValue patch = MakeCollectionRemovePatch("folders", *id);
      if (cached_favorites_profile_id_ == pid) {
        base::DictValue meta_upserts;
        for (const auto [url_key, meta_val] : cached_tab_meta_by_url_) {
          const base::DictValue* md = meta_val.GetIfDict();
          const std::string* fid = md ? md->FindString("folderId") : nullptr;
          if (fid && *fid == *id) {
            base::DictValue copy = md->Clone();
            copy.Set("folderId", "");
            meta_upserts.Set(url_key, std::move(copy));
          }
        }
        if (!meta_upserts.empty()) {
          base::DictValue meta_op;
          meta_op.Set("upsert", std::move(meta_upserts));
          if (base::DictValue* ops = patch.FindDict("__ops")) {
            ops->Set("tabMetaByUrl", std::move(meta_op));
          }
        }
      }
      store->WriteProfile(
          pid, std::move(patch), reinterpret_cast<uintptr_t>(this),
          base::BindOnce(
              [](base::WeakPtr<ZanInvarSidebar> self, int32_t sid, uint64_t rid,
                 std::string target_pid, std::string deleted_folder_id, bool ok,
                 uint64_t /*ver*/, std::string err,
                 base::DictValue /*applied*/) {
                if (!self) {
                  return;
                }
                if (ok) {
                  if (auto p_it =
                          self->tab_placements_by_profile_.find(target_pid);
                      p_it != self->tab_placements_by_profile_.end()) {
                    for (auto& [tid, pl] : p_it->second) {
                      if (pl.folder_id == deleted_folder_id) {
                        pl.folder_id.clear();
                      }
                    }
                  }
                  self->SaveSessionPlacements();
                  self->PushSnapshot();
                }
                self->Reply(
                    sid, rid, ok,
                    ok ? base::Value(true) : base::Value(std::move(err)));
              },
              weak_factory_.GetWeakPtr(), reply_surface_id, req_id, pid, *id));
      return;
    }

    if (method == "moveTabToFolder") {
      auto id = params.FindInt("id");
      auto idx = id ? FindTabIndexById(model, *id)
                    : std::optional<int>(model->active_index());
      if (!idx || *idx < 0 || *idx >= model->count()) {
        Reply(reply_surface_id, req_id, false, base::Value("tab_not_found"));
        return;
      }
      content::WebContents* wc = model->GetWebContentsAt(*idx);
      const int tid = wc ? sessions::SessionTabHelper::IdForTab(wc).id() : -1;
      const std::string url = wc ? wc->GetVisibleURL().spec() : std::string();
      if (tid <= 0 || IsBlankOrInternalNewTab(url)) {
        Reply(reply_surface_id, req_id, false, base::Value("invalid_url"));
        return;
      }
      const std::string* req_folder = params.FindString("folderId");
      const std::string folder_id = req_folder ? *req_folder : std::string();
      const std::string* req_space = params.FindString("spaceId");
      std::string space_id =
          (req_space && !req_space->empty()) ? *req_space : active_space_id_;
      if (!folder_id.empty()) {
        bool folder_found = false;
        if (cached_favorites_profile_id_ == pid) {
          for (const base::Value& fitem : cached_folders_) {
            if (const base::DictValue* fd = fitem.GetIfDict()) {
              const std::string* fid = fd->FindString("id");
              if (fid && *fid == folder_id) {
                folder_found = true;
                if (space_id.empty()) {
                  if (const std::string* fsp = fd->FindString("spaceId");
                      fsp && !fsp->empty()) {
                    space_id = *fsp;
                  }
                }
                break;
              }
            }
          }
        }
        if (!folder_found) {
          Reply(reply_surface_id, req_id, false,
                base::Value("folder_not_found"));
          return;
        }
      }
      tab_placements_by_profile_[pid][tid] = TabPlacement{space_id, folder_id};
      SaveSessionTab(wc);
      PushSnapshot();
      Reply(reply_surface_id, req_id, true, base::Value(true));
      return;
    }

    if (method == "archiveTab") {
      auto id = params.FindInt("id");
      auto idx = id ? FindTabIndexById(model, *id)
                    : std::optional<int>(model->active_index());
      if (!idx || *idx < 0 || *idx >= model->count()) {
        Reply(reply_surface_id, req_id, false, base::Value("tab_not_found"));
        return;
      }
      content::WebContents* wc = model->GetWebContentsAt(*idx);
      const int tid = wc ? sessions::SessionTabHelper::IdForTab(wc).id() : -1;
      const std::string url = wc ? wc->GetVisibleURL().spec() : std::string();
      const std::string title =
          wc ? base::UTF16ToUTF8(wc->GetTitle()) : std::string();
      if (tid <= 0) {
        Reply(reply_surface_id, req_id, false, base::Value("tab_not_found"));
        return;
      }
      std::string space_id = active_space_id_;
      if (auto p_it = tab_placements_by_profile_.find(pid);
          p_it != tab_placements_by_profile_.end()) {
        if (auto pit = p_it->second.find(tid);
            pit != p_it->second.end() && !pit->second.space_id.empty()) {
          space_id = pit->second.space_id;
        }
      }
      // Register pending archive with a WebContentsObserver BEFORE requesting
      // close: BeforeUnloadDialogCancelled/BeforeUnloadFired(false) immediately
      // cancels with zero ghost archive, while user confirmation even >1.6s
      // later still triggers OnTabStripModelChanged(kRemoved) and archives it.
      PendingArchive pending;
      pending.tab_id = tid;
      pending.profile_id = pid;
      pending.profile_path = prof->GetPath();
      pending.url = url;
      pending.title = title;
      pending.space_id = space_id;
      pending.reply_surface_id = reply_surface_id;
      pending.req_id = req_id;
      pending.observer = std::make_unique<PendingArchiveObserver>(wc, this, tid);
      pending_archives_[tid] = std::move(pending);
      model->CloseWebContentsAt(
          *idx, TabCloseTypes::CLOSE_USER_GESTURE |
                    TabCloseTypes::CLOSE_CREATE_HISTORICAL_TAB);
      return;
    }

    if (method == "restoreArchivedTab") {
      const std::string* id = params.FindString("id");
      if (!id || id->empty() || cached_favorites_profile_id_ != pid) {
        Reply(reply_surface_id, req_id, false,
              base::Value("archived_not_found"));
        return;
      }
      if (restoring_archive_ids_.contains(*id)) {
        Reply(reply_surface_id, req_id, false,
              base::Value("restore_in_progress"));
        return;
      }
      std::string url;
      base::DictValue archived_backup;
      for (const base::Value& item : cached_archived_tabs_) {
        if (const base::DictValue* d = item.GetIfDict()) {
          if (const std::string* aid = d->FindString("id");
              aid && *aid == *id) {
            if (const std::string* u = d->FindString("url")) {
              url = *u;
            }
            archived_backup = d->Clone();
            break;
          }
        }
      }
      if (url.empty()) {
        Reply(reply_surface_id, req_id, false,
              base::Value("archived_not_found"));
        return;
      }
      restoring_archive_ids_.insert(*id);
      // Remove from archivedTabs FIRST; verify __removed_archivedTabs proves
      // THIS call actually claimed the record (zero double-open across rapid
      // double-click or concurrent windows), and re-insert if no browser exists
      // to open the restored tab so the archive item is never lost.
      store->WriteProfile(
          pid, MakeCollectionRemovePatch("archivedTabs", *id),
          reinterpret_cast<uintptr_t>(this),
          base::BindOnce(
              [](base::WeakPtr<ZanInvarSidebar> self, int32_t sid, uint64_t rid,
                 std::string restore_pid, base::FilePath restore_profile_path,
                 std::string archive_id, std::string restore_url,
                 base::DictValue backup_item, bool ok, uint64_t /*ver*/,
                 std::string err, base::DictValue applied) {
                if (self) {
                  self->restoring_archive_ids_.erase(archive_id);
                }
                if (!ok) {
                  if (self) {
                    self->Reply(sid, rid, false, base::Value(std::move(err)));
                  }
                  return;
                }
                bool actually_removed = false;
                if (const base::ListValue* removed =
                        applied.FindList("__removed_archivedTabs")) {
                  for (const base::Value& rv : *removed) {
                    if (const std::string* rstr = rv.GetIfString();
                        rstr && *rstr == archive_id) {
                      actually_removed = true;
                      break;
                    }
                  }
                }
                if (!actually_removed) {
                  if (self) {
                    self->Reply(sid, rid, false,
                                base::Value("archived_not_found"));
                  }
                  return;
                }
                std::string archived_space_id;
                if (const std::string* sp =
                        backup_item.FindString("spaceId");
                    sp && !sp->empty()) {
                  archived_space_id = *sp;
                }
                content::WebContents* created_wc = nullptr;
                BrowserWindowInterface* target_browser = nullptr;
                if (ProfileManager* pm = g_browser_process
                                             ? g_browser_process->profile_manager()
                                             : nullptr) {
                  if (Profile* rp = pm->GetProfileByPath(restore_profile_path)) {
                    BrowserWindowInterface* preferred =
                        self ? self->GetActiveBrowser() : nullptr;
                    auto reopened = ReopenUrlInProfile(
                        rp, restore_url, /*foreground=*/true, preferred);
                    created_wc = reopened.first;
                    target_browser = reopened.second;
                  }
                }
                if (!created_wc) {
                  // Target Profile closed while WriteProfile was in flight:
                  // put the archived item back unless deletion has irreversibly
                  // committed (avoid resurrecting a deleted profile json file
                  // while preserving rollback across cancellable beforeunload).
                  const bool committed_delete = IsProfileDeletionCommitted(
                      restore_pid, restore_profile_path);
                  if (!committed_delete) {
                    if (auto* s = ZanSharedStore::GetInstance()) {
                      s->WriteProfile(
                          restore_pid,
                          MakeCollectionUpsertPatch("archivedTabs",
                                                    std::move(backup_item)),
                          0,
                          base::BindOnce([](bool, uint64_t, std::string,
                                            base::DictValue) {}));
                    }
                  }
                  if (self) {
                    self->Reply(sid, rid, false,
                                base::Value(committed_delete
                                                ? "profile_deleting"
                                                : "profile_window_closed"));
                  }
                  return;
                }
                // Apply restored spaceId to the ACTUAL sidebar owning
                // `target_browser` (even if the initiating window closed while
                // WriteProfile was in flight and another window opened the tab).
                if (!archived_space_id.empty()) {
                  ZanInvarSidebar* target_sidebar =
                      FindSidebarForBrowser(target_browser);
                  if (!target_sidebar && self &&
                      self->GetActiveBrowser() == target_browser) {
                    target_sidebar = self.get();
                  }
                  if (target_sidebar) {
                    std::string resolved_space_id = archived_space_id;
                    std::string first_profile_space;
                    bool found_valid_space = false;
                    for (const base::Value& sp_item :
                         target_sidebar->cached_spaces_) {
                      const base::DictValue* sp = sp_item.GetIfDict();
                      if (!sp || EffectiveSpaceProfileId(*sp) != restore_pid) {
                        continue;
                      }
                      const std::string* sid_str = sp->FindString("id");
                      if (!sid_str || sid_str->empty()) {
                        continue;
                      }
                      if (first_profile_space.empty()) {
                        first_profile_space = *sid_str;
                      }
                      if (*sid_str == resolved_space_id) {
                        found_valid_space = true;
                        break;
                      }
                    }
                    if (!found_valid_space) {
                      resolved_space_id = !first_profile_space.empty()
                                              ? first_profile_space
                                              : target_sidebar->active_space_id_;
                    }
                    const int new_tid =
                        sessions::SessionTabHelper::IdForTab(created_wc).id();
                    if (new_tid > 0 && !resolved_space_id.empty()) {
                      target_sidebar
                          ->tab_placements_by_profile_[restore_pid][new_tid] =
                          TabPlacement{resolved_space_id, std::string()};
                      target_sidebar->SaveSessionTab(created_wc);
                      target_sidebar->PushSnapshot();
                    }
                  }
                }
                if (self) {
                  self->Reply(sid, rid, true, base::Value(true));
                }
              },
              weak_factory_.GetWeakPtr(), reply_surface_id, req_id, pid,
              prof->GetPath(), *id, url, std::move(archived_backup)));
      return;
    }
  }

  if (method == "createSpace" || method == "deleteSpace") {
    Profile* host_profile = browser_->GetProfile();
    auto* store = ZanSharedStore::GetInstance();
    if (!host_profile || host_profile->IsOffTheRecord() ||
        host_profile->IsGuestSession() || !store) {
      Reply(reply_surface_id, req_id, false,
            base::Value("global_store_unavailable"));
      return;
    }
    auto send_write_reply = base::BindOnce(
        [](base::WeakPtr<ZanInvarSidebar> self, int32_t sid, uint64_t rid,
           bool ok, uint64_t /*ver*/, std::string err,
           base::DictValue /*applied*/) {
          if (!self) {
            return;
          }
          self->Reply(sid, rid, ok,
                      ok ? base::Value(true) : base::Value(std::move(err)));
        },
        weak_factory_.GetWeakPtr(), reply_surface_id, req_id);
    if (method == "createSpace") {
      const std::string* raw_name = params.FindString("name");
      std::string name = raw_name ? *raw_name : std::string();
      base::TrimWhitespaceASCII(name, base::TRIM_ALL, &name);
      if (name.empty()) {
        Reply(reply_surface_id, req_id, false, base::Value("missing_name"));
        return;
      }
      std::string target_pid;
      if (const base::Value* raw_pid = params.Find("profileId");
          raw_pid && !raw_pid->is_none()) {
        if (!raw_pid->is_string()) {
          Reply(reply_surface_id, req_id, false,
                base::Value("invalid_profile_id"));
          return;
        }
        const std::string& pid_str = raw_pid->GetString();
        if (!pid_str.empty()) {
          if (!ZanSharedStore::IsSafeProfileId(pid_str)) {
            Reply(reply_surface_id, req_id, false,
                  base::Value("invalid_profile_id"));
            return;
          }
          target_pid = pid_str;
        }
      }
      if (target_pid.empty()) {
        target_pid = GetActiveProfileId();
        if (target_pid.empty()) {
          target_pid = "Default";
        }
      }
      ProfileManager* pm =
          g_browser_process ? g_browser_process->profile_manager() : nullptr;
      ProfileAttributesEntry* owner_entry =
          FindProfileEntryById(pm, target_pid);
      if (GlobalProfileMigrationGate().state(target_pid) ==
              ProfileMigrationState::kDeleting ||
          (owner_entry &&
           IsProfileIdDeletionInFlight(pm, target_pid,
                                       owner_entry->GetPath()))) {
        Reply(reply_surface_id, req_id, false, base::Value("profile_deleting"));
        return;
      }
      if (!owner_entry || owner_entry->IsOmitted() ||
          owner_entry->GetPath() == ProfileManager::GetGuestProfilePath()) {
        Reply(reply_surface_id, req_id, false,
              base::Value("profile_not_found"));
        return;
      }
      base::DictValue sp;
      sp.Set("id", base::Uuid::GenerateRandomV4().AsLowercaseString());
      sp.Set("name", name);
      sp.Set("profileId", target_pid);
      store->WriteGlobal(MakeCollectionUpsertPatch("spaces", std::move(sp)),
                         reinterpret_cast<uintptr_t>(this),
                         std::move(send_write_reply));
      return;
    }
    const std::string* id = params.FindString("id");
    if (!id || id->empty()) {
      Reply(reply_surface_id, req_id, false, base::Value("missing_id"));
      return;
    }
    // Delegate atomically to ZanSharedStore::DeleteSpace on the FIFO io_runner_
    // so concurrent windows cannot delete the last Space and re-homing always
    // updates the Space's ACTUAL owner Profile on disk.
    store->DeleteSpace(*id, reinterpret_cast<uintptr_t>(this),
                       std::move(send_write_reply));
    return;
  }

  if (method == "createProfile") {
    if (!profiles::IsProfileCreationAllowed()) {
      Reply(reply_surface_id, req_id, false,
            base::Value("profile_creation_disallowed"));
      return;
    }
    const std::string* raw_name = params.FindString("name");
    std::u16string name16 =
        raw_name ? base::UTF8ToUTF16(*raw_name) : std::u16string();
    base::TrimWhitespace(name16, base::TRIM_ALL, &name16);
    if (name16.empty()) {
      Reply(reply_surface_id, req_id, false,
            base::Value("missing_profile_name"));
      return;
    }
    ProfileManager* pm =
        g_browser_process ? g_browser_process->profile_manager() : nullptr;
    if (!pm) {
      Reply(reply_surface_id, req_id, false,
            base::Value("profile_manager_unavailable"));
      return;
    }
    ProfileManager::CreateMultiProfileAsync(
        name16, profiles::GetPlaceholderAvatarIndex(), /*is_hidden=*/false,
        base::BindOnce(
            [](base::WeakPtr<ZanInvarSidebar> self, int32_t sid, uint64_t rid,
               Profile* created) {
              if (!self) {
                return;
              }
              if (!created) {
                self->Reply(sid, rid, false,
                            base::Value("create_profile_failed"));
                return;
              }
              self->PushSnapshot();
              base::DictValue info;
              info.Set("id", ProfileIdFor(created));
              self->Reply(sid, rid, true, base::Value(std::move(info)));
            },
            weak_factory_.GetWeakPtr(), reply_surface_id, req_id));
    return;
  }

  if (method == "renameProfile") {
    Profile* host_profile = browser_->GetProfile();
    Profile* active_profile = active_browser->GetProfile();
    if (!host_profile || host_profile->IsOffTheRecord() ||
        host_profile->IsGuestSession() || !active_profile ||
        active_profile->IsOffTheRecord() || active_profile->IsGuestSession()) {
      Reply(reply_surface_id, req_id, false,
            base::Value("off_the_record_disallowed"));
      return;
    }
    const std::string* id = params.FindString("id");
    const std::string* raw_name = params.FindString("name");
    // Match M159 ProfilePickerHandler: decode UTF-8 and trim Unicode
    // whitespace (e.g. U+3000 IDEOGRAPHIC SPACE, U+00A0 NBSP).
    std::u16string name16 =
        raw_name ? base::UTF8ToUTF16(*raw_name) : std::u16string();
    base::TrimWhitespace(name16, base::TRIM_ALL, &name16);
    if (!id || id->empty() || !ZanSharedStore::IsSafeProfileId(*id) ||
        name16.empty()) {
      Reply(reply_surface_id, req_id, false,
            base::Value("invalid_profile_rename"));
      return;
    }
    ProfileManager* pm =
        g_browser_process ? g_browser_process->profile_manager() : nullptr;
    if (!pm) {
      Reply(reply_surface_id, req_id, false,
            base::Value("profile_manager_unavailable"));
      return;
    }
    const base::FilePath guest_path = ProfileManager::GetGuestProfilePath();
    ProfileAttributesEntry* entry = FindProfileEntryById(pm, *id);
    if (!entry || entry->IsOmitted() || entry->GetPath() == guest_path) {
      Reply(reply_surface_id, req_id, false, base::Value("profile_not_found"));
      return;
    }
    if (IsProfileIdDeletionInFlight(pm, *id, entry->GetPath())) {
      Reply(reply_surface_id, req_id, false, base::Value("profile_deleting"));
      return;
    }
    entry->SetLocalProfileName(name16, /*is_default_name=*/false);
    PushSnapshot();
    Reply(reply_surface_id, req_id, true, base::Value(true));
    return;
  }

  if (method == "deleteProfile") {
    Profile* host_profile = browser_->GetProfile();
    Profile* active_profile = active_browser->GetProfile();
    if (!host_profile || host_profile->IsOffTheRecord() ||
        host_profile->IsGuestSession() || !active_profile ||
        active_profile->IsOffTheRecord() || active_profile->IsGuestSession()) {
      Reply(reply_surface_id, req_id, false,
            base::Value("off_the_record_disallowed"));
      return;
    }
    const std::string* id = params.FindString("id");
    if (!id || id->empty()) {
      Reply(reply_surface_id, req_id, false, base::Value("missing_profile_id"));
      return;
    }
    if (!ZanSharedStore::IsSafeProfileId(*id)) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_profile_id"));
      return;
    }
    ProfileManager* pm =
        g_browser_process ? g_browser_process->profile_manager() : nullptr;
    if (!pm) {
      Reply(reply_surface_id, req_id, false,
            base::Value("profile_manager_unavailable"));
      return;
    }
    const base::FilePath guest_path = ProfileManager::GetGuestProfilePath();
    ProfileAttributesEntry* target = FindProfileEntryById(pm, *id);
    if (!target || target->IsOmitted() || target->GetPath() == guest_path) {
      Reply(reply_surface_id, req_id, false, base::Value("profile_not_found"));
      return;
    }
    const base::FilePath target_path = target->GetPath();
    if (IsProfileIdDeletionInFlight(pm, *id, target_path)) {
      Reply(reply_surface_id, req_id, false, base::Value("profile_deleting"));
      return;
    }
    int remaining_other_visible = 0;
    for (ProfileAttributesEntry* entry :
         pm->GetProfileAttributesStorage().GetAllProfilesAttributes()) {
      if (!entry || entry->IsOmitted() || entry->GetPath() == target_path ||
          entry->GetPath() == guest_path) {
        continue;
      }
      const std::string eid = entry->GetPath().BaseName().AsUTF8Unsafe();
      if (IsProfileIdDeletionInFlight(pm, eid, entry->GetPath())) {
        continue;
      }
      ++remaining_other_visible;
    }
    if (remaining_other_visible <= 0) {
      Reply(reply_surface_id, req_id, false,
            base::Value("cannot_delete_last_profile"));
      return;
    }
    Profile* loaded_target = pm->GetProfileByPath(target_path);
    if (loaded_target &&
        ZanWindowGroupManager::GetInstance()->HasActiveMembersForHostProfile(
            loaded_target)) {
      Reply(reply_surface_id, req_id, false,
            base::Value("profile_has_active_member_tabs"));
      return;
    }
    ZanWindowGroupManager::GetInstance()->EnsureProfileManagerObserved();
    const std::string target_id = *id;
    const bool had_open_host = HasRegularHostForProfile(target_id);
    base::WeakPtr<ZanInvarSidebar> self = weak_factory_.GetWeakPtr();
    pm->GetDeleteProfileHelper().MaybeScheduleProfileForDeletion(
        target_path,
        base::BindOnce(&OnDeleteProfileSurvivorLoaded, target_id,
                       had_open_host),
        ProfileMetrics::DELETE_PROFILE_SETTINGS);
    if (self) {
      self->Reply(reply_surface_id, req_id, true, base::Value(true));
    }
    return;
  }

  Reply(reply_surface_id, req_id, false, base::Value("unknown_method"));
}

void ZanInvarSidebar::RefreshUpdateStatusAsync() {
  if (update_check_in_flight_) {
    return;
  }
  const uint64_t seq = ++update_status_seq_;
  const base::FilePath user_data_dir = GetZanUserDataDir();
  const base::FilePath exe_dir = GetZanExecutableDir();
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE,
      {base::MayBlock(), base::TaskPriority::BEST_EFFORT,
       base::TaskShutdownBehavior::CONTINUE_ON_SHUTDOWN},
      base::BindOnce(&ReadUpdateStatusBlocking, user_data_dir, exe_dir),
      base::BindOnce(&ZanInvarSidebar::OnUpdateStatusLoaded,
                     weak_factory_.GetWeakPtr(), seq));
}

void ZanInvarSidebar::OnUpdateStatusLoaded(uint64_t seq,
                                           UpdateStatusInfo info) {
  if (seq != update_status_seq_ || update_check_in_flight_) {
    return;
  }
  // A check alone is given up on after 40 reads 3 s apart; a download or an
  // install says how far it is, so it is read each second for up to 15 min.
  const bool still_checking = (info.state == "checking");
  const bool in_progress = IsUpdateInProgressState(info.state);
  const int max_polls = still_checking ? 40 : 900;
  const base::TimeDelta poll_delay =
      still_checking ? base::Seconds(3) : base::Seconds(1);
  if (!in_progress) {
    update_check_poll_count_ = 0;
  }
  const bool changed =
      cached_update_status_.total_bytes != info.total_bytes ||
      cached_update_status_.state != info.state ||
      cached_update_status_.current_version != info.current_version ||
      cached_update_status_.available_version != info.available_version ||
      cached_update_status_.layer != info.layer ||
      cached_update_status_.downloaded_bytes != info.downloaded_bytes ||
      cached_update_status_.full_archive_bytes != info.full_archive_bytes ||
      cached_update_status_.checked_at != info.checked_at ||
      cached_update_status_.message != info.message;
  if (changed) {
    cached_update_status_ = std::move(info);
    PushSnapshot();
  }
  if (in_progress && update_check_poll_count_ < max_polls) {
    ++update_check_poll_count_;
    base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE,
        base::BindOnce(&ZanInvarSidebar::RefreshUpdateStatusAsync,
                       weak_factory_.GetWeakPtr()),
        poll_delay);
  }
}

void ZanInvarSidebar::PollInFlightUpdateStatus(uint64_t seq) {
  if (!update_check_in_flight_ || seq != update_status_seq_) {
    return;
  }
  const base::FilePath user_data_dir = GetZanUserDataDir();
  const base::FilePath exe_dir = GetZanExecutableDir();
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE,
      {base::MayBlock(), base::TaskPriority::USER_VISIBLE,
       base::TaskShutdownBehavior::CONTINUE_ON_SHUTDOWN},
      base::BindOnce(&ReadInFlightUpdateStatusBlocking, user_data_dir,
                     exe_dir),
      base::BindOnce(&ZanInvarSidebar::OnInFlightUpdateStatusLoaded,
                     weak_factory_.GetWeakPtr(), seq));
}

void ZanInvarSidebar::OnInFlightUpdateStatusLoaded(uint64_t seq,
                                                   UpdateStatusInfo info) {
  if (!update_check_in_flight_ || seq != update_status_seq_) {
    return;
  }
  // Only the updater's own progress is taken from the file here; how the check
  // ended is `OnCheckForUpdatesFinished`'s to say.
  if ((info.state == "downloading" || info.state == "installing") &&
      (cached_update_status_.state != info.state ||
       cached_update_status_.available_version != info.available_version ||
       cached_update_status_.layer != info.layer ||
       cached_update_status_.downloaded_bytes != info.downloaded_bytes ||
       cached_update_status_.total_bytes != info.total_bytes)) {
    cached_update_status_ = std::move(info);
    PushSnapshot();
  }
  base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE,
      base::BindOnce(&ZanInvarSidebar::PollInFlightUpdateStatus,
                     weak_factory_.GetWeakPtr(), seq),
      base::Milliseconds(500));
}

void ZanInvarSidebar::OnCheckForUpdatesFinished(uint64_t seq,
                                                int32_t reply_surface_id,
                                                uint64_t req_id,
                                                UpdateStatusInfo info) {
  update_check_in_flight_ = false;
  const bool background_still_checking = IsUpdateInProgressState(info.state);
  if (seq == update_status_seq_) {
    cached_update_status_ = std::move(info);
    PushSnapshot();
  }
  Reply(reply_surface_id, req_id, true,
        base::Value(UpdateStatusToDict(cached_update_status_)));
  if (background_still_checking) {
    update_check_poll_count_ = 1;
    base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE,
        base::BindOnce(&ZanInvarSidebar::RefreshUpdateStatusAsync,
                       weak_factory_.GetWeakPtr()),
        base::Seconds(3));
  } else {
    update_check_poll_count_ = 0;
  }
}

void ZanInvarSidebar::OnUpdaterRelaunchLaunched(int32_t reply_surface_id,
                                                uint64_t req_id,
                                                bool launched) {
  update_relaunch_in_flight_ = false;
  if (!launched) {
    Reply(reply_surface_id, req_id, false,
          base::Value("relaunch_helper_unavailable"));
    return;
  }
  Reply(reply_surface_id, req_id, true, base::Value(true));
  if (BrowserWindowInterface* target = GetActiveBrowser()) {
    chrome::ExecuteCommand(target, IDC_EXIT);
  }
}

void ZanInvarSidebar::HandleSetDragRects(const ZanInvarRect* rects,
                                         uint32_t count) {
  SkRegion region;
  if (rects && count > 0) {
    const size_t clamped = count > 64u ? 64u : static_cast<size_t>(count);
    // SAFETY: Caller (`zan_invar_bridge.c` on the UI thread) guarantees `rects`
    // points to at least `count` valid `ZanInvarRect` entries for this call.
    const auto rect_span =
        UNSAFE_BUFFERS(base::span<const ZanInvarRect>(rects, clamped));
    for (const ZanInvarRect& r : rect_span) {
      const int x = static_cast<int>(std::lround(r.x));
      const int y = static_cast<int>(std::lround(r.y));
      const int w = static_cast<int>(std::lround(r.w));
      const int h = static_cast<int>(std::lround(r.h));
      if (w > 0 && h > 0) {
        region.op(SkIRect::MakeXYWH(x, y, w, h), SkRegion::kUnion_Op);
      }
    }
  }
  if (shell_view_) {
    shell_view_->SetDraggableRegion(std::move(region));
  }
}

void ZanInvarSidebar::OnOmniboxResults(const std::string& profile_id,
                                       uint64_t seq,
                                       const std::string& query,
                                       base::ListValue matches) {
  if (!ShouldAcceptOmniboxResult(GetActiveProfileId(), profile_id,
                                 cached_omnibox_seq_, seq)) {
    return;
  }
  cached_omnibox_profile_id_ = profile_id;
  cached_omnibox_query_ = query;
  cached_omnibox_matches_ = std::move(matches);
  if (shell_view_) {
    shell_view_->NotifyOverlaySnapshotUpdated(BuildSnapshot());
  }
}

void ZanInvarSidebar::SyncExtensionsBridge() {
  if (!extensions_bridge_) {
    extensions_bridge_ = std::make_unique<ZanExtensionsBridge>(
        base::BindRepeating(&ZanInvarSidebar::OnExtensionsChanged,
                            weak_factory_.GetWeakPtr()));
  }
  extensions_bridge_->CloseActivePopup(
      shell_view_ ? shell_view_->GetExtensionPopupAnchor() : nullptr);
  BrowserWindowInterface* active_browser = GetActiveBrowser();
  Profile* active_profile =
      active_browser ? active_browser->GetProfile() : nullptr;
  extensions_bridge_->SetProfile(active_profile, GetFaviconScopeKey(),
                                 window_id_);
}

void ZanInvarSidebar::OnExtensionsChanged() {
  if (surface_id_ > 0) {
    PushSnapshot();
  }
}

void ZanInvarSidebar::HandleUnhandledKey(uint32_t /*key_code*/,
                                         uint32_t /*mods*/) {
  // Host-level Cmd+K/T/W/L shortcuts pass through AppKit's performKeyEquivalent
  // in embedded mode; keep hook ready for Stage 2 custom keybindings.
}

void ZanInvarSidebar::Reply(int32_t target_surface_id,
                            uint64_t req_id,
                            bool ok,
                            const base::Value& value) {
  if (req_id == 0 || target_surface_id <= 0 ||
      !ZanInvarLoader::Get()->is_loaded()) {
    return;
  }
  std::optional<std::string> encoded = base::WriteJson(value);
  const std::string payload = encoded ? *encoded : std::string("null");
  ZanInvarLoader::Get()->invoke_reply()(
      target_surface_id, req_id, ok ? 1 : 0, payload.data(),
      static_cast<uint32_t>(payload.size()));
}

base::DictValue ZanInvarSidebar::BuildSnapshot() const {
  base::DictValue snap;
  const std::string active_profile_id = GetActiveProfileId();
  snap.Set("windowId", window_id_);
  snap.Set("activeProfileId", active_profile_id);
  snap.Set("activeSpaceId", active_space_id_);
  const bool is_off_the_record =
      !browser_ || !browser_->GetProfile() ||
      browser_->GetProfile()->IsOffTheRecord() ||
      browser_->GetProfile()->IsGuestSession();
  snap.Set("isOffTheRecord", is_off_the_record);
  snap.Set("faviconScope", GetFaviconScopeKey());
  snap.Set("topInset", top_inset_);
  snap.Set("leadingInset", leading_inset_);
  BrowserView* host_bv =
      browser_ ? BrowserView::GetBrowserViewForBrowser(browser_) : nullptr;
  bool dark_mode = false;
  if (host_bv) {
    if (const ui::ColorProvider* cp = host_bv->GetColorProvider()) {
      const SkColor bg = cp->GetColor(ui::kColorDialogBackground);
      const int luma = static_cast<int>(SkColorGetR(bg)) * 299 +
                       static_cast<int>(SkColorGetG(bg)) * 587 +
                       static_cast<int>(SkColorGetB(bg)) * 114;
      dark_mode = luma < 128000;
    }
  }
  snap.Set("darkMode", dark_mode);
  snap.Set("topToolbarVisible",
           host_bv ? host_bv->IsToolbarVisible()
                   : !IsTopToolbarHiddenForBrowser(browser_));
  snap.Set("sidebarWidth",
           state_controller_
               ? OccupiedSidebarWidthDip(state_controller_->IsCollapsed(),
                                         state_controller_->GetUncollapsedWidth())
               : 240);
  snap.Set("sidebarExpandOnHover",
           state_controller_ ? state_controller_->IsExpandOnHoverEnabled()
                             : false);
  if (cached_omnibox_seq_ > 0 &&
      cached_omnibox_profile_id_ == active_profile_id) {
    base::DictValue omni;
    omni.Set("seq", static_cast<int>(cached_omnibox_seq_));
    omni.Set("query", cached_omnibox_query_);
    omni.Set("matches", cached_omnibox_matches_.Clone());
    snap.Set("omnibox", std::move(omni));
  }
  snap.Set("updateStatus", UpdateStatusToDict(cached_update_status_));

  base::ListValue profiles_out;
  if (ProfileManager* pm =
          g_browser_process ? g_browser_process->profile_manager() : nullptr) {
    for (ProfileAttributesEntry* entry :
         pm->GetProfileAttributesStorage().GetAllProfilesAttributes()) {
      if (!entry || entry->IsOmitted()) {
        continue;
      }
      const std::string pid = entry->GetPath().BaseName().AsUTF8Unsafe();
      if (GlobalProfileMigrationGate().state(pid) ==
              ProfileMigrationState::kDeleting ||
          IsProfileDirectoryMarkedForDeletion(entry->GetPath())) {
        continue;
      }
      base::DictValue out;
      out.Set("id", pid);
      out.Set("name", base::UTF16ToUTF8(entry->GetName()));
      out.Set("active", pid == active_profile_id);
      profiles_out.Append(std::move(out));
    }
  }
  snap.Set("profiles", std::move(profiles_out));

  base::ListValue spaces_out;
  for (const base::Value& item : cached_spaces_) {
    if (const base::DictValue* sp = item.GetIfDict()) {
      base::DictValue out;
      if (const std::string* id = sp->FindString("id")) {
        out.Set("id", *id);
      }
      if (const std::string* name = sp->FindString("name")) {
        out.Set("name", *name);
      }
      out.Set("profileId", EffectiveSpaceProfileId(*sp));
      spaces_out.Append(std::move(out));
    }
  }
  snap.Set("spaces", std::move(spaces_out));

  base::ListValue favorites_out;
  if (cached_favorites_profile_id_ == active_profile_id) {
    for (const base::Value& item : cached_favorites_) {
      if (const base::DictValue* fav = item.GetIfDict()) {
        const std::string* url = fav->FindString("url");
        if (!url || url->empty()) {
          continue;
        }
        base::DictValue out;
        if (const std::string* id = fav->FindString("id")) {
          out.Set("id", *id);
        }
        if (const std::string* title = fav->FindString("title")) {
          out.Set("title", *title);
        }
        out.Set("url", *url);
        favorites_out.Append(std::move(out));
      }
    }
  }
  snap.Set("favorites", std::move(favorites_out));

  base::ListValue folders_out;
  base::ListValue archived_out;
  if (cached_favorites_profile_id_ == active_profile_id) {
    for (const base::Value& item : cached_folders_) {
      if (const base::DictValue* f = item.GetIfDict()) {
        const std::string* id = f->FindString("id");
        const std::string* name = f->FindString("name");
        if (!id || id->empty()) {
          continue;
        }
        base::DictValue out;
        out.Set("id", *id);
        out.Set("name", (name && !name->empty()) ? *name : *id);
        if (const std::string* sp = f->FindString("spaceId");
            sp && !sp->empty()) {
          out.Set("spaceId", *sp);
        }
        out.Set("collapsed", f->FindBool("collapsed").value_or(false));
        base::ListValue items_out;
        if (const base::ListValue* items = f->FindList("items")) {
          for (const base::Value& child : *items) {
            if (const base::DictValue* cd = child.GetIfDict()) {
              const std::string* curl = cd->FindString("url");
              if (!curl || curl->empty()) {
                continue;
              }
              base::DictValue ci;
              if (const std::string* cid = cd->FindString("id")) {
                ci.Set("id", *cid);
              }
              if (const std::string* ctitle = cd->FindString("title")) {
                ci.Set("title", *ctitle);
              }
              ci.Set("url", *curl);
              items_out.Append(std::move(ci));
            }
          }
        }
        out.Set("items", std::move(items_out));
        folders_out.Append(std::move(out));
      }
    }
    size_t archived_emitted = 0;
    for (const base::Value& item : cached_archived_tabs_) {
      if (archived_emitted >= 200u) {
        break;
      }
      if (const base::DictValue* a = item.GetIfDict()) {
        const std::string* id = a->FindString("id");
        const std::string* url = a->FindString("url");
        if (!id || id->empty() || !url || url->empty()) {
          continue;
        }
        base::DictValue out;
        out.Set("id", *id);
        if (const std::string* title = a->FindString("title")) {
          out.Set("title", *title);
        }
        out.Set("url", *url);
        archived_out.Append(std::move(out));
        archived_emitted++;
      }
    }
  }
  snap.Set("folders", std::move(folders_out));
  snap.Set("archivedTotalCount", static_cast<int>(archived_out.size()));
  snap.Set("archivedTabs", std::move(archived_out));

  base::ListValue tabs;
  int active_tab_id = -1;
  bool can_go_back = false;
  bool can_go_forward = false;
  bool split_active = false;
  std::string active_url;
  std::string active_security_level;

  if (BrowserWindowInterface* active_browser = GetActiveBrowser()) {
    if (TabStripModel* model = active_browser->GetTabStripModel()) {
      const int active_index = model->active_index();
      for (int i = 0; i < model->count(); ++i) {
        content::WebContents* wc = model->GetWebContentsAt(i);
        if (!wc || IsEmptyPlaceholderTab(wc)) {
          continue;
        }
        const int tab_id = sessions::SessionTabHelper::IdForTab(wc).id();
        const bool in_split = model->GetSplitForTab(i).has_value();
        base::DictValue entry;
        entry.Set("id", tab_id);
        entry.Set("title", base::UTF16ToUTF8(wc->GetTitle()));
        const std::string url = wc->GetVisibleURL().spec();
        entry.Set("url", url);
        entry.Set("pinned", model->IsTabPinned(i));
        entry.Set("inSplit", in_split);
        entry.Set("loading", wc->IsLoading());
        const auto prof_placements_it =
            tab_placements_by_profile_.find(active_profile_id);
        if (prof_placements_it != tab_placements_by_profile_.end()) {
          if (auto pit = prof_placements_it->second.find(tab_id);
              pit != prof_placements_it->second.end()) {
            if (!pit->second.space_id.empty()) {
              entry.Set("spaceId", pit->second.space_id);
            }
            if (!pit->second.folder_id.empty()) {
              entry.Set("folderId", pit->second.folder_id);
            }
          } else if (!active_space_id_.empty()) {
            entry.Set("spaceId", active_space_id_);
          }
        } else if (!active_space_id_.empty()) {
          entry.Set("spaceId", active_space_id_);
        }
        PopulateTabMeta(wc, entry);
        if (i == active_index) {
          active_tab_id = tab_id;
          active_url = url;
          split_active = in_split;
          can_go_back = wc->GetController().CanGoBack();
          can_go_forward = wc->GetController().CanGoForward();
          base::DictValue sec = GetSiteSecurityInfo(wc);
          if (const std::string* lvl = sec.FindString("securityLevel")) {
            active_security_level = *lvl;
          }
        }
        tabs.Append(std::move(entry));
      }
    }
  }

  snap.Set("activeTabId", active_tab_id);
  snap.Set("activeUrl", active_url);
  snap.Set("activeSecurityLevel", active_security_level);
  snap.Set("splitActive", split_active);
  snap.Set("canGoBack", can_go_back);
  snap.Set("canGoForward", can_go_forward);
  snap.Set("tabs", std::move(tabs));
  if (extensions_bridge_) {
    BrowserWindowInterface* ext_browser = GetActiveBrowser();
    TabStripModel* ext_model =
        ext_browser ? ext_browser->GetTabStripModel() : nullptr;
    content::WebContents* active_wc =
        ext_model ? ext_model->GetActiveWebContents() : nullptr;
    if (IsEmptyPlaceholderTab(active_wc)) {
      active_wc = nullptr;
    }
    bool ext_icon_pushed = false;
    snap.Set("extensions",
             extensions_bridge_->BuildSnapshotList(active_wc, &ext_icon_pushed));
#if BUILDFLAG(IS_WIN)
    if (ext_icon_pushed) {
      ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(this));
    }
#else
    (void)ext_icon_pushed;
#endif
  }
  return snap;
}

std::optional<int> ZanInvarSidebar::FindTabIndexById(TabStripModel* model,
                                                     int tab_id) const {
  if (!model || tab_id <= 0) {
    return std::nullopt;
  }
  for (int i = 0; i < model->count(); ++i) {
    content::WebContents* wc = model->GetWebContentsAt(i);
    if (wc && !IsEmptyPlaceholderTab(wc) &&
        sessions::SessionTabHelper::IdForTab(wc).id() == tab_id) {
      return i;
    }
  }
  return std::nullopt;
}

void ZanInvarSidebar::DetachSurface() {
#if BUILDFLAG(IS_WIN)
  ZanWinVsyncPump::Get()->UnregisterSurface(reinterpret_cast<uint64_t>(this));
#endif
  favicon_task_tracker_.TryCancelAll();
  const std::string scope = GetFaviconScopeKey();
  if (scope.starts_with("otr:")) {
    ForgetFaviconScope(scope);
  }
  if (omnibox_session_) {
    omnibox_session_->Reset();
  }
  if (extensions_bridge_) {
    extensions_bridge_->CloseActivePopup(
        shell_view_ ? shell_view_->GetExtensionPopupAnchor() : nullptr);
    extensions_bridge_->Reset();
  }
  cached_omnibox_profile_id_.clear();
  cached_omnibox_seq_ = 0;
  cached_omnibox_query_.clear();
  cached_omnibox_matches_.clear();
  snapshot_coalesce_timer_.Stop();
  update_status_poll_timer_.Stop();
  snapshot_gate_.Reset();
  if (attached_to_host_view_ && host_view_) {
    void* native_view =
        (surface_id_ > 0 && ZanInvarLoader::Get()->is_loaded())
            ? ZanInvarLoader::Get()->native_view()(surface_id_)
            : nullptr;
    DetachInvarNativeViewPlatform(host_view_, native_view);
    attached_to_host_view_ = false;
  }
  if (surface_id_ > 0) {
    if (ZanInvarLoader::Get()->is_loaded()) {
      ZanInvarLoader::Get()->detach()(surface_id_);
    }
    surface_id_ = -1;
  }
}

}  // namespace zan
