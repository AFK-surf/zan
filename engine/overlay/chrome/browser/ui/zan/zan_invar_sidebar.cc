#include "chrome/browser/ui/zan/zan_invar_sidebar.h"

#include <array>
#include <cmath>
#include <memory>
#include <set>
#include <utility>

#include "base/auto_reset.h"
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
#include "base/time/time.h"
#include "base/uuid.h"
#include "chrome/app/chrome_command_ids.h"
#include "chrome/browser/autocomplete/autocomplete_classifier_factory.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/lifetime/application_lifetime_desktop.h"
#include "chrome/browser/profiles/delete_profile_helper.h"
#include "chrome/browser/profiles/keep_alive/profile_keep_alive_types.h"
#include "chrome/browser/profiles/keep_alive/scoped_profile_keep_alive.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_attributes_entry.h"
#include "chrome/browser/profiles/profile_attributes_storage.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/profiles/profile_metrics.h"
#include "chrome/browser/profiles/profiles_state.h"
#include "chrome/browser/ui/browser_commands.h"
#include "chrome/browser/ui/browser_tabstrip.h"
#include "chrome/browser/ui/browser_window/public/browser_collection_observer.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/create_browser_window.h"
#include "chrome/browser/ui/browser_window/public/global_browser_collection.h"
#include "chrome/browser/ui/tabs/split_tab_metrics.h"
#include "chrome/browser/ui/tabs/tab_enums.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/tabs/vertical_tab_strip_state_controller.h"
#include "chrome/browser/ui/unload_controller.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "chrome/browser/ui/zan/zan_profile_delete.h"
#include "chrome/browser/ui/zan/zan_profile_gate.h"
#include "chrome/browser/ui/zan/zan_shared_store.h"
#include "chrome/browser/ui/zan/zan_shell_view.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "chrome/browser/ui/zan/zan_tab_meta.h"
#include "chrome/browser/ui/zan/zan_window_bridge.h"
#include "chrome/browser/ui/zan/zan_window_group.h"
#include "components/keep_alive_registry/keep_alive_types.h"
#include "components/keep_alive_registry/scoped_keep_alive.h"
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
#include "third_party/skia/include/core/SkRect.h"
#include "third_party/skia/include/core/SkRegion.h"
#include "ui/base/page_transition_types.h"
#include "ui/views/widget/widget.h"
#include "ui/views/controls/native/native_view_host.h"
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
  if (command == "newTab") return IDC_NEW_TAB;
  if (command == "closeTab") return IDC_CLOSE_TAB;
  if (command == "restoreTab") return IDC_RESTORE_TAB;
  if (command == "toggleDevTools") return IDC_DEV_TOOLS;
  if (command == "openSettings") return IDC_OPTIONS;
  if (command == "openDownloads") return IDC_SHOW_DOWNLOADS;
  if (command == "openBookmarks") return IDC_SHOW_BOOKMARK_MANAGER;
  if (command == "openHistory") return IDC_SHOW_HISTORY;
  if (command == "find") return IDC_FIND;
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

ProfileMigrationGate& GlobalProfileMigrationGate() {
  static base::NoDestructor<ProfileMigrationGate> gate;
  return *gate;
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
              !IsMemberBrowser(b) && b->GetProfile() &&
              !b->GetProfile()->IsOffTheRecord() &&
              !b->GetProfile()->IsGuestSession()) {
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

void StartLegacyLocalStorageMigration(Profile* profile,
                                      const std::string& profile_id,
                                      bool use_fallback_origin,
                                      uint64_t migration_token = 0);

void OnLegacyLocalStorageLoaded(
    std::string profile_id,
    bool use_fallback_origin,
    uint64_t migration_token,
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
    GlobalProfileMigrationGate().OnMigrationFinished(profile_id, false);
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
                                         /*use_fallback_origin=*/true,
                                         migration_token);
      } else {
        GlobalProfileMigrationGate().OnMigrationFinished(profile_id, false);
      }
      return;
    }
    // Neither primary nor fallback origin holds legacy zan.shell.v1 data:
    // genuine fresh Profile, transition kMigrating -> kReady cleanly.
    GlobalProfileMigrationGate().OnNoLegacyData(profile_id);
    return;
  }
  std::optional<base::DictValue> parsed = base::JSONReader::ReadDict(
      raw_json, base::JSON_PARSE_CHROMIUM_EXTENSIONS);
  if (!parsed) {
    GlobalProfileMigrationGate().OnMigrationFinished(profile_id, false);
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
        // Re-verify migration is still active before queuing WriteProfile so a
        // Profile deleted (or cancelled & restarted) while WriteGlobal was in
        // flight can NEVER be written back after DeleteProfile!
        if (!GlobalProfileMigrationGate().IsMigrationTokenActive(pid, tok)) {
          return;
        }
        if (!global_ok) {
          GlobalProfileMigrationGate().OnMigrationFinished(pid, false);
          return;
        }
        auto* s = ZanSharedStore::GetInstance();
        if (!s) {
          GlobalProfileMigrationGate().OnMigrationFinished(pid, false);
          return;
        }
        s->WriteProfile(
            pid, std::move(p_patch), /*origin_id=*/0,
            base::BindOnce(
                [](std::string inner_pid, uint64_t inner_tok, bool prof_ok,
                   uint64_t /*ver*/, std::string /*err*/,
                   base::DictValue /*applied*/) {
                  if (!GlobalProfileMigrationGate().IsMigrationTokenActive(
                          inner_pid, inner_tok)) {
                    return;
                  }
                  GlobalProfileMigrationGate().OnMigrationFinished(inner_pid,
                                                                   prof_ok);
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
                                      bool use_fallback_origin,
                                      uint64_t migration_token) {
  const uint64_t effective_token =
      migration_token != 0
          ? migration_token
          : GlobalProfileMigrationGate().ActiveMigrationToken(profile_id);
  if (!GlobalProfileMigrationGate().IsMigrationTokenActive(profile_id,
                                                           effective_token)) {
    return;
  }
  if (!profile || profile->IsOffTheRecord() || profile->IsGuestSession() ||
      !ZanSharedStore::IsSafeProfileId(profile_id)) {
    GlobalProfileMigrationGate().OnMigrationFinished(profile_id, false);
    return;
  }
  content::StoragePartition* partition = profile->GetDefaultStoragePartition();
  storage::mojom::LocalStorageControl* control =
      partition ? partition->GetLocalStorageControl() : nullptr;
  if (!control) {
    GlobalProfileMigrationGate().OnMigrationFinished(profile_id, false);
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
        if (!GlobalProfileMigrationGate().IsMigrationTokenActive(pid, tok)) {
          return;
        }
        GlobalProfileMigrationGate().OnMigrationFinished(pid, false);
      },
      profile_id, effective_token, settled));
  (*raw_area)->GetAll(
      mojo::NullRemote(),
      base::BindOnce(&OnLegacyLocalStorageLoaded, profile_id,
                     use_fallback_origin, effective_token, settled,
                     std::move(area)));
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
  if (observed_model_) {
    observed_model_->RemoveObserver(this);
    observed_model_ = nullptr;
  }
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

void ZanInvarSidebar::RebindActiveTabStripObserver() {
  BrowserWindowInterface* active = GetActiveBrowser();
  TabStripModel* next_model = active ? active->GetTabStripModel() : nullptr;
  if (observed_model_ == next_model) {
    return;
  }
  if (observed_model_) {
    observed_model_->RemoveObserver(this);
    observed_model_ = nullptr;
  }
  if (next_model) {
    observed_model_ = next_model;
    observed_model_->AddObserver(this);
  }
}

namespace {

bool& OrphanReconcileNeeded() {
  static bool needed = true;
  return needed;
}

bool& OrphanReconcileInFlight() {
  static bool in_flight = false;
  return in_flight;
}

void MaybeReconcileOrphanedProfiles() {
  if (!OrphanReconcileNeeded() || OrphanReconcileInFlight()) {
    return;
  }
  auto* store = ZanSharedStore::GetInstance();
  ProfileManager* pm =
      g_browser_process ? g_browser_process->profile_manager() : nullptr;
  if (!store || !pm) {
    return;
  }
  std::set<std::string> live_ids;
  std::string visible_fallback_pid;
  std::string any_fallback_pid;
  for (ProfileAttributesEntry* entry :
       pm->GetProfileAttributesStorage().GetAllProfilesAttributes()) {
    if (!entry) {
      continue;
    }
    const std::string pid = entry->GetPath().BaseName().AsUTF8Unsafe();
    if (!ZanSharedStore::IsSafeProfileId(pid)) {
      continue;
    }
    // Retain ALL registered Chromium Profile IDs (including temporarily omitted
    // entries during profile creation) so startup reconciliation NEVER deletes
    // state belonging to a still-registered Profile; prefer visible entries
    // only when picking the survivor fallback ID.
    live_ids.insert(pid);
    if (pid == "Default" || any_fallback_pid.empty()) {
      any_fallback_pid = pid;
    }
    if (!entry->IsOmitted() &&
        (pid == "Default" || visible_fallback_pid.empty())) {
      visible_fallback_pid = pid;
    }
  }
  std::string fallback_pid = !visible_fallback_pid.empty()
                                 ? std::move(visible_fallback_pid)
                                 : std::move(any_fallback_pid);
  if (live_ids.empty()) {
    return;
  }
  OrphanReconcileInFlight() = true;
  store->ReconcileOrphanedProfiles(
      std::move(live_ids), std::move(fallback_pid), /*origin_id=*/0,
      base::BindOnce([](bool ok, uint64_t /*ver*/, std::string /*err*/,
                        base::DictValue /*applied*/) {
        OrphanReconcileInFlight() = false;
        if (ok) {
          OrphanReconcileNeeded() = false;
        }
      }));
}

views::Widget* WidgetForBrowserWindow(BrowserWindowInterface* browser) {
  BrowserView* bv =
      browser ? BrowserView::GetBrowserViewForBrowser(browser) : nullptr;
  return bv ? bv->GetWidget() : nullptr;
}

class PendingProfileDeleteSession;

std::map<std::string, std::unique_ptr<PendingProfileDeleteSession>>&
ActiveDeleteSessions() {
  static base::NoDestructor<
      std::map<std::string, std::unique_ptr<PendingProfileDeleteSession>>>
      sessions;
  return *sessions;
}

// Process-scoped coordinator for a single Chromium Profile deletion.
// Runs Chromium's `UnloadController::RunBeforeUnloadForShutdown` across all
// matching regular & OTR browsers BEFORE calling `MaybeScheduleProfileForDeletion`
// so clicking Stay NEVER cancels active downloads, NEVER shuts down
// SessionService, and NEVER emits duplicate DELETE_PROFILE_ABORTED UMA.
// Subscribes to `chrome::AddClosingAllBrowsersCallback` so an overlapping
// global quit (`BrowserCloseManager`) releases all locks cleanly, and re-verifies
// a surviving host window right before committing deletion so no mid-flight
// window closure can leave 0 visible windows.
class PendingProfileDeleteSession : public ProfileAttributesStorage::Observer,
                                    public BrowserCollectionObserver {
 public:
  PendingProfileDeleteSession(std::string target_pid,
                              base::FilePath target_path,
                              std::string fallback_pid,
                              base::FilePath fallback_path,
                              bool needs_host_handoff,
                              base::WeakPtr<ZanInvarSidebar> requester,
                              int32_t reply_surface_id,
                              uint64_t req_id)
      : target_pid_(std::move(target_pid)),
        target_path_(std::move(target_path)),
        fallback_pid_(std::move(fallback_pid)),
        fallback_path_(std::move(fallback_path)),
        needs_host_handoff_(needs_host_handoff),
        requester_(std::move(requester)),
        reply_surface_id_(reply_surface_id),
        req_id_(req_id) {}

  ~PendingProfileDeleteSession() override = default;

  void Start() {
    ProfileManager* pm =
        g_browser_process ? g_browser_process->profile_manager() : nullptr;
    if (!pm) {
      AbortAndFinish("profile_manager_unavailable");
      return;
    }
    storage_obs_.Observe(&pm->GetProfileAttributesStorage());
    if (auto* collection = GlobalBrowserCollection::GetInstance()) {
      browser_obs_.Observe(collection);
    }
    closing_all_browsers_sub_ = chrome::AddClosingAllBrowsersCallback(
        base::BindRepeating(
            &PendingProfileDeleteSession::OnClosingAllBrowsersChanged,
            weak_factory_.GetWeakPtr()));
    if (!needs_host_handoff_) {
      ProceedToBeforeUnload();
      return;
    }
    LoadOrCreateHandoffHost(/*after_beforeunload=*/false);
  }

  // ProfileAttributesStorage::Observer:
  void OnProfileWillBeRemoved(const base::FilePath& profile_path) override {
    if (profile_path != target_path_ || will_be_removed_handled_) {
      return;
    }
    will_be_removed_handled_ = true;
    settled_ = true;
    // Guarantee at least one visible surviving host window at commit time:
    // if another surviving normal host is already open, close our unused
    // hidden preallocated host; otherwise show our preallocated host (re-creating
    // it synchronously if it closed mid-flight while fallback Profile is loaded).
    if (HasOtherSurvivingNormalHost()) {
      CloseHiddenHandoffHost();
    } else {
      if (!preallocated_handoff_host_) {
        ProfileManager* pm =
            g_browser_process ? g_browser_process->profile_manager() : nullptr;
        if (Profile* fb = pm ? pm->GetProfileByPath(fallback_path_) : nullptr) {
          TryCreateHiddenHandoffHost(fb);
        }
      }
      if (preallocated_handoff_host_) {
        if (views::Widget* w =
                WidgetForBrowserWindow(preallocated_handoff_host_)) {
          w->Show();
        }
        preallocated_handoff_host_ = nullptr;
      }
    }
    GlobalProfileDeleteCoordinator().MarkCommitted(target_pid_);
    GlobalProfileMigrationGate().MarkDeleting(target_pid_);
    profile_keep_alive_.reset();
    keep_alive_.reset();

    if (auto* store = ZanSharedStore::GetInstance()) {
      store->DeleteProfile(
          target_pid_, /*origin_id=*/0,
          base::BindOnce(
              [](base::WeakPtr<ZanInvarSidebar> req, int32_t sid, uint64_t rid,
                 std::string del_pid, std::string fb_pid, bool ok,
                 uint64_t /*ver*/, std::string /*err*/,
                 base::DictValue /*applied*/) {
                if (!ok) {
                  OrphanReconcileNeeded() = true;
                }
                if (req) {
                  base::DictValue info;
                  info.Set("deletedProfileId", del_pid);
                  info.Set("fallbackProfileId", fb_pid);
                  info.Set("storeCleaned", ok);
                  req->Reply(sid, rid, true, base::Value(std::move(info)));
                  req->PushSnapshot();
                }
              },
              requester_, reply_surface_id_, req_id_, target_pid_,
              fallback_pid_),
          fallback_pid_, /*permanent_profile_removal=*/true);
    } else if (requester_) {
      base::DictValue info;
      info.Set("deletedProfileId", target_pid_);
      info.Set("fallbackProfileId", fallback_pid_);
      info.Set("storeCleaned", false);
      requester_->Reply(reply_surface_id_, req_id_, true,
                        base::Value(std::move(info)));
      requester_->PushSnapshot();
    }
  }

  void OnProfileWasRemoved(const base::FilePath& profile_path,
                           const std::u16string& /*profile_name*/) override {
    if (profile_path != target_path_ || !will_be_removed_handled_) {
      return;
    }
    GlobalProfileDeleteCoordinator().ClearCommitted(target_pid_);
    EraseSelf();
  }

  // BrowserCollectionObserver:
  void OnBrowserClosed(BrowserWindowInterface* browser) override {
    if (browser == preallocated_handoff_host_) {
      preallocated_handoff_host_ = nullptr;
    }
  }

 private:
  bool HasOtherSurvivingNormalHost() const {
    bool found = false;
    if (auto* collection = GlobalBrowserCollection::GetInstance()) {
      collection->ForEach([&](BrowserWindowInterface* b) {
        if (!b || b == preallocated_handoff_host_ ||
            b->GetType() != BrowserWindowInterface::TYPE_NORMAL ||
            IsMemberBrowser(b) || !b->GetProfile() ||
            b->GetProfile()->IsOffTheRecord() ||
            b->GetProfile()->IsGuestSession()) {
          return true;
        }
        const Profile* orig = b->GetProfile()->GetOriginalProfile();
        if (orig && orig->GetPath() != target_path_) {
          found = true;
          return false;
        }
        return true;
      });
    }
    return found;
  }

  void CloseHiddenHandoffHost() {
    if (preallocated_handoff_host_) {
      if (views::Widget* w =
              WidgetForBrowserWindow(preallocated_handoff_host_)) {
        w->Close();
      }
      preallocated_handoff_host_ = nullptr;
    }
  }

  bool TryCreateHiddenHandoffHost(Profile* fallback_profile) {
    if (!fallback_profile || fallback_profile->IsOffTheRecord() ||
        fallback_profile->IsGuestSession()) {
      return false;
    }
    if (GetBrowserWindowCreationStatusForProfile(*fallback_profile) !=
        BrowserWindowInterface::CreationStatus::kOk) {
      return false;
    }
    BrowserWindowCreateParams params(fallback_profile,
                                     /*from_user_gesture=*/true);
    BrowserWindowInterface* handoff = CreateBrowserWindow(std::move(params));
    views::Widget* widget = WidgetForBrowserWindow(handoff);
    if (!handoff || !handoff->GetTabStripModel() || !widget) {
      if (widget) {
        widget->Close();
      }
      return false;
    }
    if (handoff->GetTabStripModel()->empty()) {
      chrome::AddTabAt(handoff, GURL("chrome://newtab/"), -1,
                       /*foreground=*/true);
    }
    preallocated_handoff_host_ = handoff;
    return true;
  }

  void LoadOrCreateHandoffHost(bool after_beforeunload) {
    ProfileManager* pm =
        g_browser_process ? g_browser_process->profile_manager() : nullptr;
    if (!pm) {
      AbortAndFinish("profile_manager_unavailable");
      return;
    }
    if (Profile* fb = pm->GetProfileByPath(fallback_path_)) {
      OnHandoffProfileLoaded(after_beforeunload, fb);
      return;
    }
    pm->LoadProfileByPath(
        fallback_path_, /*incognito=*/false,
        base::BindOnce(&PendingProfileDeleteSession::OnHandoffProfileLoaded,
                       weak_factory_.GetWeakPtr(), after_beforeunload));
  }

  void OnHandoffProfileLoaded(bool after_beforeunload,
                              Profile* fallback_profile) {
    if (settled_) {
      return;
    }
    if (!fallback_profile || fallback_profile->IsOffTheRecord() ||
        fallback_profile->IsGuestSession()) {
      AbortAndFinish("handoff_profile_unavailable");
      return;
    }
    ProfileManager* pm =
        g_browser_process ? g_browser_process->profile_manager() : nullptr;
    if (!pm) {
      AbortAndFinish("profile_manager_unavailable");
      return;
    }
    if (Profile* loaded_target = pm->GetProfileByPath(target_path_)) {
      if (ZanWindowGroupManager::GetInstance()->HasActiveMembersForHostProfile(
              loaded_target)) {
        AbortAndFinish("profile_has_active_member_tabs");
        return;
      }
    }
    if (!HasOtherSurvivingNormalHost() && !preallocated_handoff_host_) {
      if (!TryCreateHiddenHandoffHost(fallback_profile)) {
        AbortAndFinish("handoff_window_failed");
        return;
      }
    }
    (void)after_beforeunload;
    // Always re-run beforeunload verification (instant no-op if already
    // confirmed) so no tab navigated/dirty during async fallback load is missed.
    ProceedToBeforeUnload();
  }

  void ProceedToBeforeUnload() {
    ProfileManager* pm =
        g_browser_process ? g_browser_process->profile_manager() : nullptr;
    if (!pm) {
      AbortAndFinish("profile_manager_unavailable");
      return;
    }
    Profile* loaded_target = pm->GetProfileByPath(target_path_);
    if (loaded_target &&
        ZanWindowGroupManager::GetInstance()->HasActiveMembersForHostProfile(
            loaded_target)) {
      AbortAndFinish("profile_has_active_member_tabs");
      return;
    }
    if (!keep_alive_) {
      keep_alive_ = std::make_unique<ScopedKeepAlive>(
          KeepAliveOrigin::PROFILE_MANAGER, KeepAliveRestartOption::DISABLED);
    }
    if (loaded_target) {
      if (!profile_keep_alive_) {
        profile_keep_alive_ = std::make_unique<ScopedProfileKeepAlive>(
            loaded_target, ProfileKeepAliveOrigin::kProfileDeletionProcess);
      }
      bool waiting_for_close = false;
      Profile* orig_target = loaded_target->GetOriginalProfile();
      if (auto* collection = GlobalBrowserCollection::GetInstance()) {
        collection->ForEach([&](BrowserWindowInterface* browser) {
          if (!browser || !browser->GetProfile() ||
              browser->GetProfile()->GetOriginalProfile() != orig_target) {
            return true;
          }
          if (UnloadController* uc = UnloadController::From(browser);
              uc && uc->RunBeforeUnloadForShutdown(
                        /*skip_beforeunload=*/false,
                        base::BindRepeating(
                            &PendingProfileDeleteSession::OnBeforeUnloadResult,
                            weak_factory_.GetWeakPtr()))) {
            waiting_for_close = true;
            return false;
          }
          return true;
        });
      }
      if (waiting_for_close) {
        return;
      }
    }

    // All target browsers have confirmed beforeunload (or profile is unloaded).
    // Before committing deletion, re-verify a surviving host window still
    // exists (either another live normal host or our hidden handoff host) so a
    // mid-flight window closure can never leave 0 visible windows.
    if (!HasOtherSurvivingNormalHost() && !preallocated_handoff_host_) {
      LoadOrCreateHandoffHost(/*after_beforeunload=*/true);
      return;
    }
    beforeunload_confirmed_ = true;
    ScheduleNativeDeletion();
  }

  void OnBeforeUnloadResult(bool tab_close_confirmed) {
    if (settled_ || beforeunload_confirmed_) {
      return;
    }
    if (tab_close_confirmed) {
      ProceedToBeforeUnload();
      return;
    }
    if (resetting_beforeunload_) {
      return;
    }
    {
      base::AutoReset<bool> guard(&resetting_beforeunload_, true);
      ResetTargetBeforeUnloadHandlers();
    }
    AbortAndFinish("profile_delete_cancelled");
  }

  void OnClosingAllBrowsersChanged(bool /*closing*/) {
    // An overlapping global quit (BrowserCloseManager / Cmd+Q) overwrites
    // UnloadController::on_close_confirmed_ on target browsers. Release our
    // pending deletion locks and keep-alives immediately so Cmd+Q Stay never
    // leaves stale locks and Cmd+Q Leave never deletes the Profile unexpectedly.
    if (settled_ || beforeunload_confirmed_) {
      return;
    }
    AbortAndFinish("profile_delete_cancelled");
  }

  void ResetTargetBeforeUnloadHandlers() {
    ProfileManager* pm =
        g_browser_process ? g_browser_process->profile_manager() : nullptr;
    Profile* loaded_target = pm ? pm->GetProfileByPath(target_path_) : nullptr;
    if (!loaded_target) {
      return;
    }
    Profile* orig_target = loaded_target->GetOriginalProfile();
    if (auto* collection = GlobalBrowserCollection::GetInstance()) {
      collection->ForEach([&](BrowserWindowInterface* browser) {
        if (!browser || !browser->GetProfile() ||
            browser->GetProfile()->GetOriginalProfile() != orig_target) {
          return true;
        }
        if (UnloadController* uc = UnloadController::From(browser)) {
          uc->ResetBeforeUnloadForShutdown();
        }
        return true;
      });
    }
  }

  void ScheduleNativeDeletion() {
    ProfileManager* pm =
        g_browser_process ? g_browser_process->profile_manager() : nullptr;
    if (!pm) {
      AbortAndFinish("profile_manager_unavailable");
      return;
    }
    if (!pm->GetProfileAttributesStorage().GetProfileAttributesWithPath(
            target_path_)) {
      OnProfileWillBeRemoved(target_path_);
      OnProfileWasRemoved(target_path_, std::u16string());
      return;
    }
    // MaybeScheduleProfileForDeletion now runs ONLY after beforeunload is
    // confirmed: Chromium cancels downloads, shuts down SessionService, closes
    // already-confirmed target browsers, and removes the Profile cleanly.
    pm->GetDeleteProfileHelper().MaybeScheduleProfileForDeletion(
        target_path_, base::DoNothing(),
        ProfileMetrics::DELETE_PROFILE_SETTINGS);
  }

  void AbortAndFinish(const std::string& error) {
    settled_ = true;
    closing_all_browsers_sub_ = {};
    CloseHiddenHandoffHost();
    profile_keep_alive_.reset();
    keep_alive_.reset();
    GlobalProfileMigrationGate().CancelDeletion(target_pid_);
    GlobalProfileDeleteCoordinator().FinishDelete(target_pid_);
    if (requester_) {
      requester_->Reply(reply_surface_id_, req_id_, false, base::Value(error));
      requester_->PushSnapshot();
    }
    EraseSelf();
  }

  void EraseSelf() {
    storage_obs_.Reset();
    browser_obs_.Reset();
    closing_all_browsers_sub_ = {};
    std::string pid = target_pid_;
    ActiveDeleteSessions().erase(pid);
  }

  std::string target_pid_;
  base::FilePath target_path_;
  std::string fallback_pid_;
  base::FilePath fallback_path_;
  bool needs_host_handoff_ = false;
  bool beforeunload_confirmed_ = false;
  bool resetting_beforeunload_ = false;
  bool will_be_removed_handled_ = false;
  bool settled_ = false;
  raw_ptr<BrowserWindowInterface> preallocated_handoff_host_ = nullptr;
  std::unique_ptr<ScopedKeepAlive> keep_alive_;
  std::unique_ptr<ScopedProfileKeepAlive> profile_keep_alive_;
  base::WeakPtr<ZanInvarSidebar> requester_;
  int32_t reply_surface_id_ = 0;
  uint64_t req_id_ = 0;
  base::CallbackListSubscription closing_all_browsers_sub_;
  base::ScopedObservation<ProfileAttributesStorage,
                          ProfileAttributesStorage::Observer>
      storage_obs_{this};
  base::ScopedObservation<GlobalBrowserCollection, BrowserCollectionObserver>
      browser_obs_{this};
  base::WeakPtrFactory<PendingProfileDeleteSession> weak_factory_{this};
};

}  // namespace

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

void ZanInvarSidebar::OnSharedStoreRead(uint64_t seq,
                                        std::string profile_id,
                                        base::DictValue state) {
  if (seq != shared_read_seq_) {
    return;
  }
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
    if (action == StoreReadAction::kStartLegacyMigration) {
      if (BrowserWindowInterface* active = GetActiveBrowser();
          active && active->GetProfile()) {
        StartLegacyLocalStorageMigration(active->GetProfile(), profile_id,
                                         /*use_fallback_origin=*/false);
      } else {
        GlobalProfileMigrationGate().OnMigrationFinished(profile_id, false);
      }
    }

    if (profile_status == "ok" ||
        GlobalProfileMigrationGate().IsWritable(profile_id)) {
      std::set<std::string> valid_folder_ids;
      for (const base::Value& item : cached_folders_) {
        if (const base::DictValue* fd = item.GetIfDict()) {
          if (const std::string* fid = fd->FindString("id");
              fid && !fid->empty()) {
            valid_folder_ids.insert(*fid);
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
          if (!pl.folder_id.empty() &&
              !valid_folder_ids.contains(pl.folder_id)) {
            pl.folder_id.clear();
          }
          if (!valid_space_ids.empty() && !pl.space_id.empty() &&
              !valid_space_ids.contains(pl.space_id)) {
            pl.space_id = first_profile_space;
          }
        }
      }
    }
  }
  ReconcileActiveSpaceId();
  PushSnapshot();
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
  }
  ReconcileActiveSpaceId();
  RefreshSharedStoreState();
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
  if (surface_id_ <= 0) {
    LOG(ERROR) << "[zan-invar] zan_invar_attach failed for window "
               << window_id_;
    return false;
  }

  if (browser_) {
    RebindActiveTabStripObserver();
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
                if (scope && *scope == "deleteProfile") {
                  if (changed_pid && !changed_pid->empty()) {
                    if (payload.FindBool("permanent").value_or(false)) {
                      // Permanent Chromium Profile deletion: keep locked in
                      // kDeleting even if OnProfileWasRemoved already cleared
                      // committed_deleted_ before this async IO broadcast
                      // arrived, unless a brand-new Profile with the same ID
                      // is already registered and not excluded.
                      bool recreated_live = false;
                      if (!GlobalProfileDeleteCoordinator().IsExcluded(
                              *changed_pid) &&
                          g_browser_process &&
                          g_browser_process->profile_manager()) {
                        auto* pm = g_browser_process->profile_manager();
                        const base::FilePath p =
                            pm->user_data_dir().AppendASCII(*changed_pid);
                        recreated_live =
                            pm->GetProfileAttributesStorage()
                                .GetProfileAttributesWithPath(p) != nullptr;
                      }
                      if (!recreated_live) {
                        GlobalProfileMigrationGate().MarkDeleting(*changed_pid);
                      }
                    } else {
                      // Legacy `deleteProfileState` only cleared Zan state for
                      // a still-live Profile: reset gate so it remains writable.
                      GlobalProfileMigrationGate().ResetProfile(*changed_pid);
                    }
                    self->tab_placements_by_profile_.erase(*changed_pid);
                  }
                  if (const base::DictValue* data = payload.FindDict("data")) {
                    if (const base::ListValue* remaining_spaces =
                            data->FindList("spaces")) {
                      self->cached_spaces_ = remaining_spaces->Clone();
                    }
                  }
                }
                if (scope && *scope == "profile" && changed_pid &&
                    *changed_pid != self->GetActiveProfileId()) {
                  return;
                }
                self->RefreshSharedStoreState();
              },
              weak_factory_.GetWeakPtr()));
    }
    RefreshSharedStoreState();
  }
  if (!profile_storage_observation_.IsObserving() && g_browser_process &&
      g_browser_process->profile_manager()) {
    profile_storage_observation_.Observe(
        &g_browser_process->profile_manager()->GetProfileAttributesStorage());
  }

  loader->set_insets()(surface_id_, top_inset_, leading_inset_);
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
  if (!AttachInvarNativeViewPlatform(host_view_, native_view)) {
    LOG(ERROR) << "[zan-invar] platform attach failed for sidebar surface "
               << surface_id_;
    return false;
  }
  attached_to_host_view_ = true;
  loader->set_insets()(surface_id_, top_inset_, leading_inset_);
  PushSnapshot();
  return true;
}

void ZanInvarSidebar::OnRemovedFromWidget() {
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
    SyncInvarNativeViewBoundsPlatform(host_view_, native_view);
  }
}

base::DictValue ZanInvarSidebar::BuildOverlaySnapshot(
    const base::DictValue& overlay_request,
    bool open) const {
  base::DictValue snap = BuildSnapshot();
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
  if (auto seq = overlay_request.FindInt("seq")) {
    ov.Set("seq", *seq);
  } else {
    ov.Set("seq", 0);
  }
  snap.Set("overlay", std::move(ov));
  return snap;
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
  if (surface_id_ <= 0 || !ZanInvarLoader::Get()->is_loaded()) {
    return;
  }
  std::optional<std::string> encoded = base::WriteJson(BuildSnapshot());
  if (!encoded) {
    return;
  }
  ZanInvarLoader::Get()->push_snapshot()(
      surface_id_, encoded->data(), static_cast<uint32_t>(encoded->size()));
  if (shell_view_) {
    shell_view_->NotifyOverlaySnapshotUpdated();
  }
}

void ZanInvarSidebar::OnTabStripModelChanged(
    TabStripModel* /*tab_strip_model*/,
    const TabStripModelChange& change,
    const TabStripSelectionChange& /*selection*/) {
  const std::string active_pid = GetActiveProfileId();
  if (change.type() == TabStripModelChange::kInserted) {
    auto& placements = tab_placements_by_profile_[active_pid];
    for (const auto& inserted : change.GetInsert()->contents) {
      if (!inserted.contents) {
        continue;
      }
      const int tid =
          sessions::SessionTabHelper::IdForTab(inserted.contents).id();
      if (tid > 0 && !placements.contains(tid)) {
        placements[tid] = TabPlacement{active_space_id_, std::string()};
      }
    }
  }
  if (change.type() == TabStripModelChange::kRemoved) {
    auto p_it = tab_placements_by_profile_.find(active_pid);
    for (const auto& removed : change.GetRemove()->contents) {
      if (!removed.contents) {
        continue;
      }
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
      if (!GlobalProfileMigrationGate().IsWritable(pending.profile_id) ||
          GlobalProfileDeleteCoordinator().IsExcluded(pending.profile_id)) {
        return;
      }
      store->WriteProfile(
          pending.profile_id,
          MakeCollectionUpsertPatch("archivedTabs", std::move(archived)),
          reinterpret_cast<uintptr_t>(this),
          base::BindOnce(
              [](base::WeakPtr<ZanInvarSidebar> self, int32_t sid, uint64_t rid,
                 base::FilePath restore_profile_path, std::string restore_url,
                 bool ok, uint64_t /*ver*/, std::string err,
                 base::DictValue /*applied*/) {
                if (!ok) {
                  // Roll back in the original Profile even if the user switched
                  // Profiles or closed the member window while writing.
                  if (ProfileManager* pm = g_browser_process
                                               ? g_browser_process->profile_manager()
                                               : nullptr) {
                    if (Profile* rp = pm->GetProfileByPath(restore_profile_path)) {
                      ReopenUrlInProfile(rp, restore_url, /*foreground=*/false);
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
              pending.req_id, pending.profile_path, pending.url));
    }
  }
  PushSnapshot();
}

void ZanInvarSidebar::OnTabChangedAt(tabs::TabInterface* /*tab*/,
                                     TabChangeType /*change_type*/) {
  PushSnapshot();
}

void ZanInvarSidebar::OnTabPinnedStateChanged(tabs::TabInterface* /*tab*/,
                                              int /*index*/) {
  PushSnapshot();
}

void ZanInvarSidebar::OnSplitTabChanged(const SplitTabChange& /*change*/) {
  PushSnapshot();
}

void ZanInvarSidebar::OnTabStripModelDestroyed(TabStripModel* tab_strip_model) {
  if (observed_model_ == tab_strip_model) {
    observed_model_->RemoveObserver(this);
    observed_model_ = nullptr;
  }
}

void ZanInvarSidebar::OnProfileAdded(const base::FilePath& profile_path) {
  const std::string pid = profile_path.BaseName().AsUTF8Unsafe();
  if (pid.empty()) {
    return;
  }
  GlobalProfileDeleteCoordinator().ClearCommitted(pid);
  GlobalProfileMigrationGate().ResetProfile(pid);
  PushSnapshot();
}

void ZanInvarSidebar::OnProfileWasRemoved(const base::FilePath& profile_path,
                                          const std::u16string& /*name*/) {
  const std::string pid = profile_path.BaseName().AsUTF8Unsafe();
  if (pid.empty()) {
    return;
  }
  GlobalProfileDeleteCoordinator().ClearCommitted(pid);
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
    if (GlobalProfileDeleteCoordinator().IsExcluded(*id) ||
        GlobalProfileDeleteCoordinator().IsExcluded(
            ProfileIdFor(host_profile))) {
      Reply(reply_surface_id, req_id, false, base::Value("delete_in_progress"));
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
              self->ReconcileActiveSpaceId();
              self->RefreshSharedStoreState();
              self->PushSnapshot();
              self->Reply(reply_sid, rid, ok, base::Value(ok));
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
    model->CloseWebContentsAt(
        *idx, TabCloseTypes::CLOSE_USER_GESTURE |
                  TabCloseTypes::CLOSE_CREATE_HISTORICAL_TAB);
    Reply(reply_surface_id, req_id, true, base::Value(true));
    return;
  }

  if (method == "navigate") {
    const std::string* raw_url = params.FindString("url");
    if (!raw_url) {
      Reply(reply_surface_id, req_id, false, base::Value("missing_url"));
      return;
    }
    int idx = model->active_index();
    if (auto id = params.FindInt("id")) {
      if (auto found = FindTabIndexById(model, *id)) {
        idx = *found;
      }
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
    wc->GetController().LoadURL(nav.url, content::Referrer(), nav.transition,
                                std::string());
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
    ScopedBypassShortcutIntercept bypass;
    chrome::ExecuteCommand(active_browser, cmd_id);
    Reply(reply_surface_id, req_id, true, base::Value(true));
    return;
  }

  if (method == "toggleSidebar") {
    if (state_controller_) {
      state_controller_->RequestCollapse(!state_controller_->IsCollapsed());
      Reply(reply_surface_id, req_id, true, base::Value(true));
      return;
    }
    Reply(reply_surface_id, req_id, false, base::Value("no_state_controller"));
    return;
  }

  if (method == "openCommandOverlay") {
    const std::string* intent = params.FindString("intent");
    const std::string* scope = params.FindString("scope");
    const std::string* query = params.FindString("initialQuery");
    const bool ok =
        shell_view_ &&
        shell_view_->ShowCommandOverlay(
            intent ? *intent : "command", scope ? *scope : "all",
            query ? *query : std::string());
    Reply(reply_surface_id, req_id, ok, base::Value(ok));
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
        model->GetSplitForTab(active).has_value()) {
      Reply(reply_surface_id, req_id, false, base::Value("cannot_split"));
      return;
    }
    int partner = *idx;
    if (partner == active) {
      partner = TabStripModel::kNoTab;
      if (active + 1 < model->count() &&
          !model->GetSplitForTab(active + 1).has_value()) {
        partner = active + 1;
      } else if (active - 1 >= 0 &&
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
      // Live session placement keyed strictly by (profile_id, tab_id) (zero
      // URL-keyed cross-tab leakage, preserved across A -> B -> A switches;
      // cross-restart persistence via native SessionService lands in 3A-2).
      tab_placements_by_profile_[pid][tid] = TabPlacement{space_id, folder_id};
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
                  // put the archived item back so it is never silently lost,
                  // UNLESS the Profile is being deleted or already permanently
                  // deleted (preventing resurrecting profiles/<id>.json).
                  if (!GlobalProfileMigrationGate().IsWritable(restore_pid) ||
                      GlobalProfileDeleteCoordinator().IsExcluded(restore_pid)) {
                    return;
                  }
                  if (auto* s = ZanSharedStore::GetInstance()) {
                    s->WriteProfile(
                        restore_pid,
                        MakeCollectionUpsertPatch("archivedTabs",
                                                  std::move(backup_item)),
                        0,
                        base::BindOnce([](bool, uint64_t, std::string,
                                          base::DictValue) {}));
                  }
                  if (self) {
                    self->Reply(sid, rid, false,
                                base::Value("profile_window_closed"));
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
      const std::string* req_pid = params.FindString("profileId");
      const std::string pid =
          (req_pid && ZanSharedStore::IsSafeProfileId(*req_pid))
              ? *req_pid
              : GetActiveProfileId();
      base::DictValue sp;
      sp.Set("id", base::Uuid::GenerateRandomV4().AsLowercaseString());
      sp.Set("name", name);
      sp.Set("profileId", pid.empty() ? "Default" : pid);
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
    std::string name = raw_name ? *raw_name : std::string();
    base::TrimWhitespaceASCII(name, base::TRIM_ALL, &name);
    if (name.empty()) {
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
        base::UTF8ToUTF16(name), /*icon_index=*/0, /*is_hidden=*/false,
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

  if (method == "deleteProfile") {
    Profile* requester_profile = browser_ ? browser_->GetProfile() : nullptr;
    if (!requester_profile || requester_profile->IsOffTheRecord() ||
        requester_profile->IsGuestSession()) {
      Reply(reply_surface_id, req_id, false,
            base::Value("off_the_record_disallowed"));
      return;
    }
    const std::string* raw_id = params.FindString("id");
    const std::string target_pid = raw_id ? *raw_id : std::string();
    if (!ZanSharedStore::IsSafeProfileId(target_pid)) {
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
    std::vector<std::string> registered_ids;
    std::map<std::string, base::FilePath> path_by_pid;
    for (ProfileAttributesEntry* entry :
         pm->GetProfileAttributesStorage().GetAllProfilesAttributes()) {
      if (!entry || entry->IsOmitted()) {
        continue;
      }
      const std::string pid = entry->GetPath().BaseName().AsUTF8Unsafe();
      if (!ZanSharedStore::IsSafeProfileId(pid)) {
        continue;
      }
      registered_ids.push_back(pid);
      path_by_pid[pid] = entry->GetPath();
    }
    auto target_it = path_by_pid.find(target_pid);
    if (target_it == path_by_pid.end()) {
      Reply(reply_surface_id, req_id, false, base::Value("profile_not_found"));
      return;
    }
    const base::FilePath target_path = target_it->second;
    Profile* loaded_target = pm->GetProfileByPath(target_path);
    if (loaded_target &&
        ZanWindowGroupManager::GetInstance()->HasActiveMembersForHostProfile(
            loaded_target)) {
      Reply(reply_surface_id, req_id, false,
            base::Value("profile_has_active_member_tabs"));
      return;
    }

    std::set<std::string> open_host_ids;
    if (auto* collection = GlobalBrowserCollection::GetInstance()) {
      collection->ForEach([&](BrowserWindowInterface* b) {
        if (!b || b->GetType() != BrowserWindowInterface::TYPE_NORMAL ||
            IsMemberBrowser(b) || !b->GetProfile() ||
            b->GetProfile()->IsOffTheRecord() ||
            b->GetProfile()->IsGuestSession()) {
          return true;
        }
        const std::string hpid = ProfileIdFor(b->GetProfile());
        if (!hpid.empty()) {
          open_host_ids.insert(hpid);
        }
        return true;
      });
    }

    const ProfileDeleteDecision plan =
        GlobalProfileDeleteCoordinator().TryBeginDelete(
            target_pid, registered_ids, open_host_ids);
    if (!plan.allowed) {
      Reply(reply_surface_id, req_id, false, base::Value(plan.error));
      return;
    }
    auto fb_it = path_by_pid.find(plan.surviving_profile_id);
    if (fb_it == path_by_pid.end()) {
      GlobalProfileDeleteCoordinator().FinishDelete(target_pid);
      Reply(reply_surface_id, req_id, false,
            base::Value("handoff_profile_unavailable"));
      return;
    }

    GlobalProfileMigrationGate().MarkDeleting(target_pid);
    auto session = std::make_unique<PendingProfileDeleteSession>(
        target_pid, target_path, plan.surviving_profile_id, fb_it->second,
        plan.needs_host_handoff, weak_factory_.GetWeakPtr(), reply_surface_id,
        req_id);
    PendingProfileDeleteSession* raw_session = session.get();
    ActiveDeleteSessions()[target_pid] = std::move(session);
    raw_session->Start();
    return;
  }

  Reply(reply_surface_id, req_id, false, base::Value("unknown_method"));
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
  const bool is_otr_or_guest =
      !browser_ || !browser_->GetProfile() ||
      browser_->GetProfile()->IsOffTheRecord() ||
      browser_->GetProfile()->IsGuestSession();
  snap.Set("isOffTheRecord", is_otr_or_guest);
  snap.Set("activeSpaceId", active_space_id_);
  snap.Set("topInset", top_inset_);
  snap.Set("leadingInset", leading_inset_);
  BrowserView* host_bv =
      browser_ ? BrowserView::GetBrowserViewForBrowser(browser_) : nullptr;
  snap.Set("topToolbarVisible",
           host_bv ? host_bv->IsToolbarVisible()
                   : !IsTopToolbarHiddenForBrowser(browser_));
  snap.Set("sidebarWidth",
           state_controller_ ? state_controller_->GetUncollapsedWidth() : 240);
  snap.Set("sidebarExpandOnHover",
           state_controller_ ? state_controller_->IsExpandOnHoverEnabled()
                             : false);

  base::ListValue profiles_out;
  if (ProfileManager* pm =
          g_browser_process ? g_browser_process->profile_manager() : nullptr) {
    for (ProfileAttributesEntry* entry :
         pm->GetProfileAttributesStorage().GetAllProfilesAttributes()) {
      if (!entry || entry->IsOmitted()) {
        continue;
      }
      const std::string pid = entry->GetPath().BaseName().AsUTF8Unsafe();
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

  if (BrowserWindowInterface* active_browser = GetActiveBrowser()) {
    if (TabStripModel* model = active_browser->GetTabStripModel()) {
      const int active_index = model->active_index();
      for (int i = 0; i < model->count(); ++i) {
        content::WebContents* wc = model->GetWebContentsAt(i);
        if (!wc) {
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
        }
        tabs.Append(std::move(entry));
      }
    }
  }

  snap.Set("activeTabId", active_tab_id);
  snap.Set("activeUrl", active_url);
  snap.Set("splitActive", split_active);
  snap.Set("canGoBack", can_go_back);
  snap.Set("canGoForward", can_go_forward);
  snap.Set("tabs", std::move(tabs));
  return snap;
}

std::optional<int> ZanInvarSidebar::FindTabIndexById(TabStripModel* model,
                                                     int tab_id) const {
  if (!model) {
    return std::nullopt;
  }
  for (int i = 0; i < model->count(); ++i) {
    content::WebContents* wc = model->GetWebContentsAt(i);
    if (wc && sessions::SessionTabHelper::IdForTab(wc).id() == tab_id) {
      return i;
    }
  }
  return std::nullopt;
}

void ZanInvarSidebar::DetachSurface() {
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
