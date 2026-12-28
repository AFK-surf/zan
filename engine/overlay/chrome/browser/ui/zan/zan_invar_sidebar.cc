#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "chrome/browser/ui/zan/zan_atc_routing.h"
#include "chrome/browser/ui/zan/zan_copy_url_policy.h"
#include "ui/compositor/compositor.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/auto_reset.h"
#include "base/base64.h"
#include "base/command_line.h"
#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/i18n/rtl.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/logging.h"
#include "base/no_destructor.h"
#include "base/path_service.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/bind_post_task.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "base/uuid.h"
#include "build/build_config.h"
#include "chrome/app/chrome_command_ids.h"
#include "chrome/browser/autocomplete/autocomplete_classifier_factory.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/content_settings/host_content_settings_map_factory.h"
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
#include "chrome/browser/sessions/tab_restore_service_factory.h"
#include "chrome/browser/shell_integration.h"
#include "chrome/browser/ui/browser_commands.h"
#include "chrome/browser/ui/browser_live_tab_context.h"
#include "chrome/browser/ui/browser_tabrestore.h"
#include "chrome/browser/ui/browser_tabstrip.h"
#include "components/sessions/core/live_tab.h"
#include "content/public/browser/media_session.h"
#include "mojo/public/cpp/bindings/receiver.h"
#include "components/sessions/core/tab_restore_service.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/create_browser_window.h"
#include "chrome/browser/ui/browser_window/public/global_browser_collection.h"
#include "chrome/browser/ui/tabs/split_tab_metrics.h"
#include "chrome/browser/ui/tabs/tab_enums.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/tabs/vertical_tab_strip_state_controller.h"
#include "chrome/browser/ui/unload_controller.h"
#include "chrome/browser/ui/status_bubble.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/zan/zan_arc_import.h"
#include "chrome/browser/ui/zan/zan_boost_manager.h"
#include "chrome/browser/ui/zan/zan_crash_config.h"
#include "chrome/browser/ui/zan/zan_custom_shortcuts.h"
#include "chrome/browser/ui/zan/zan_default_browser_platform.h"
#include "chrome/browser/ui/zan/zan_download_drag_platform.h"
#include "chrome/browser/ui/zan/zan_download_flight_policy.h"
#include "chrome/browser/ui/zan/zan_download_flight_widget.h"
#include "chrome/browser/ui/browser_command_controller.h"
#include "chrome/browser/ui/zan/zan_download_observer.h"
#include "chrome/browser/ui/zan/zan_download_thumbnailer.h"
#include "chrome/browser/ui/zan/zan_drm_tab_helper.h"
#include "chrome/browser/ui/zan/zan_drm_w2_policy.h"
#include "chrome/browser/ui/zan/zan_drag_card_widget.h"
#include "chrome/browser/ui/zan/zan_space_tip_widget.h"
#include "chrome/browser/ui/zan/zan_frame_theme_policy.h"
#include "chrome/browser/ui/zan/zan_frame_theme_view.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_extension_actions.h"
#include "chrome/browser/ui/zan/zan_favicon_disk_cache_policy.h"
#include "chrome/browser/ui/zan/zan_favicon_fetcher.h"
#include "chrome/browser/ui/zan/zan_favicon_policy.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "chrome/browser/ui/zan/zan_invar_split_header.h"
#include "chrome/browser/ui/zan/zan_invar_top_toolbar.h"
#include "chrome/browser/ui/zan/zan_top_toolbar_host_policy.h"
#include "chrome/browser/ui/zan/zan_delete_space_policy.h"
#include "chrome/browser/ui/zan/zan_little_zan_policy.h"
#if BUILDFLAG(IS_MAC)
#include "chrome/browser/ui/zan/zan_empty_ntp_controller.h"
#include "chrome/browser/ui/zan/zan_remote_gpu_mac.h"
#include "ui/compositor/layer.h"
#elif BUILDFLAG(IS_WIN)
#include "chrome/browser/ui/zan/zan_remote_gpu_win.h"
#endif
#include "chrome/browser/ui/zan/zan_window_backdrop.h"
#include "chrome/browser/ui/zan/zan_omnibox_policy.h"
#include "chrome/browser/ui/zan/zan_omnibox_session.h"
#include "chrome/browser/ui/zan/zan_live_folders.h"
#include "chrome/browser/ui/zan/zan_overlay_widget.h"
#include "chrome/browser/ui/zan/zan_pane_drag_policy.h"
#include "chrome/browser/ui/zan/zan_peek_entry_points.h"
#include "chrome/browser/ui/zan/zan_profile_gate.h"
#include "chrome/browser/ui/zan/zan_rail_in_place_policy.h"
#include "chrome/browser/ui/zan/zan_session_placement.h"
#include "chrome/browser/ui/zan/zan_shared_store.h"
#include "chrome/browser/ui/zan/zan_shell_view.h"
#include "chrome/browser/ui/zan/zan_site_controls_policy.h"
#include "chrome/browser/ui/zan/zan_space_search.h"
#include "chrome/browser/ui/zan/zan_space_theme_policy.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "chrome/browser/ui/zan/zan_sync_coordinator.h"
#include "chrome/browser/ui/zan/zan_tab_meta.h"
#include "chrome/browser/ui/zan/zan_toast_policy.h"
#include "chrome/browser/ui/zan/zan_toast_widget.h"
#include "chrome/browser/ui/zan/zan_updater_bridge.h"
#include "chrome/browser/ui/zan/zan_window_bridge.h"
#include "chrome/browser/lifetime/browser_shutdown.h"
#include "chrome/browser/ui/zan/zan_auto_archive_policy.h"
#include "chrome/browser/ui/zan/zan_window_close_policy.h"
#include "chrome/browser/ui/zan/zan_window_group.h"
#include "chrome/common/chrome_paths.h"
#include "chrome/common/pref_names.h"
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
#include "components/crash/core/app/crashpad.h"
#endif
#if BUILDFLAG(IS_WIN)
#include "components/crash/core/app/crash_export_thunks.h"
#endif
#include "components/content_settings/core/browser/content_settings_observer.h"
#include "components/content_settings/core/browser/host_content_settings_map.h"
#include "components/content_settings/core/common/content_settings_types.h"
#include "components/keyed_service/core/service_access_type.h"
#include "components/omnibox/browser/autocomplete_classifier.h"
#include "components/omnibox/browser/autocomplete_match.h"
#include "components/prefs/pref_service.h"
#include "components/sessions/content/session_tab_helper.h"
#include "components/sessions/core/serialized_navigation_entry.h"
#include "components/sessions/core/serialized_user_agent_override.h"
#include "components/split_tabs/split_tab_id.h"
#include "components/split_tabs/split_tab_visual_data.h"
#include "components/tab_groups/tab_group_id.h"
#include "components/tabs/public/tab_interface.h"
#include "components/viz/common/frame_sinks/copy_output_result.h"
#include "components/zoom/zoom_controller.h"
#include "components/zoom/zoom_observer.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_entry.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/browser/weak_document_ptr.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "content/public/common/page_type.h"
#include "third_party/blink/public/common/page/page_zoom.h"
#include "third_party/metrics_proto/omnibox_event.pb.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkColor.h"
#include "third_party/skia/include/core/SkRect.h"
#include "third_party/skia/include/core/SkRegion.h"
#include "ui/base/base_window.h"
#include "ui/base/clipboard/scoped_clipboard_writer.h"
#include "ui/base/page_transition_types.h"
#include "ui/color/color_id.h"
#include "ui/color/color_provider.h"
#include "ui/display/display.h"
#include "ui/display/screen.h"
#include "ui/gfx/animation/animation.h"
#include "ui/gfx/codec/jpeg_codec.h"
#include "ui/gfx/geometry/rect_conversions.h"
#include "ui/gfx/geometry/rect_f.h"
#include "ui/gfx/geometry/size.h"
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/focus/focus_manager.h"
#include "ui/views/widget/widget.h"
#include "url/gurl.h"

namespace zan {

namespace {

bool EffectiveDrmTabMuted(content::WebContents* wc) {
  if (!wc) {
    return false;
  }
  if (auto* drm = ZanDrmTabHelper::FromWebContents(wc);
      drm && (drm->snapshot().in_container || drm->snapshot().activating)) {
    return drm->user_muted();
  }
  return wc->IsAudioMuted();
}

bool ApplyUserDrmTabMuted(content::WebContents* wc, bool muted) {
  if (!wc) {
    return false;
  }
  if (auto* drm = ZanDrmTabHelper::FromWebContents(wc)) {
    drm->OnUserToggleMute(muted);
    return true;
  }
  return SetTabMuted(wc, muted);
}

std::string EffectiveDrmTabUrl(content::WebContents* wc) {
  if (!wc) {
    return std::string();
  }
  if (const std::optional<std::string> drm_url = DrmTabVisibleUrl(wc)) {
    return *drm_url;
  }
  return wc->GetVisibleURL().spec();
}

void ApplyDrmTabSnapshot(content::WebContents* wc,
                         base::DictValue& entry,
                         std::string& effective_url,
                         bool& effective_back,
                         bool& effective_fwd,
                         bool is_active,
                         std::optional<base::DictValue>& active_drm) {
  auto* drm = wc ? ZanDrmTabHelper::FromWebContents(wc) : nullptr;
  if (!drm) return;
  const DrmDisplaySnapshot& ds = drm->snapshot();
  if (ds.in_container) {
    DrmEffectiveTabFields base_fields;
    base_fields.url = effective_url;
    if (const std::string* cur_title = entry.FindString("title")) {
      base_fields.title = *cur_title;
    } else {
      base_fields.title = base::UTF16ToUTF8(wc->GetTitle());
    }
    base_fields.can_go_back = effective_back;
    base_fields.can_go_forward = effective_fwd;
    base_fields.is_loading = wc->ShouldShowLoadingUI();
    base_fields.audible = wc->IsCurrentlyAudible();
    base_fields.muted = wc->IsAudioMuted();
    const DrmEffectiveTabFields merged =
        MergeDrmTabDisplayFields(base_fields, ds, drm->user_muted());
    effective_url = merged.url;
    effective_back = merged.can_go_back;
    effective_fwd = merged.can_go_forward;
    entry.Set("url", merged.url);
    entry.Set("title", merged.title);
    entry.Set("loading", merged.is_loading);
    entry.Set("canGoBack", merged.can_go_back);
    entry.Set("canGoForward", merged.can_go_forward);
    entry.Set("audible", merged.audible);
    entry.Set("muted", merged.muted);
    entry.Set("canPlayPause", false);
    entry.Set("isPlaying", false);
  } else if (ds.activating) {
    entry.Set("muted", drm->user_muted());
  }
  entry.Set("drm", BuildDrmSnapshotDict(ds));
  if (is_active) {
    active_drm = BuildDrmSnapshotDict(ds);
  }
}

constexpr char kTopToolbarVisiblePref[] = "zan.top_toolbar_visible";

// The Theme picked in Settings (`setThemeOverride`), for View › Appearance's
// tick in the macOS menu bar: one for the process, as the sidebar's own
// `zan_theme_override` is.
std::string& MenuBarThemeOverride() {
  static base::NoDestructor<std::string> theme("system");
  return *theme;
}

PrefService* TopToolbarPrefsFor(Profile* profile) {
  return profile && profile->IsRegularProfile() ? profile->GetPrefs() : nullptr;
}

// Incognito windows follow their parent regular profile's `zan.sidebar_side`
// preference (Fable P2-3); Guest/System profiles stay on the default left side.
PrefService* SidebarSidePrefsFor(Profile* profile) {
  if (!profile) {
    return nullptr;
  }
  if (Profile* original = profile->GetOriginalProfile();
      original && original->IsRegularProfile()) {
    return original->GetPrefs();
  }
  return nullptr;
}

struct ResolvedNav {
  GURL url;
  ui::PageTransition transition = ui::PAGE_TRANSITION_TYPED;
};

// `space_engine`: the engine the Space it is typed in searches with, "" for the
// Profile's default (zan_space_search.h).
ResolvedNav ResolveNavUrl(Profile* profile,
                          const std::string& raw,
                          const std::string& space_engine = std::string()) {
  std::string trimmed;
  base::TrimWhitespaceASCII(raw, base::TRIM_ALL, &trimmed);
  if (trimmed.empty()) {
    return {GURL(), ui::PAGE_TRANSITION_TYPED};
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
      SearchWithSpaceEngine(profile, space_engine, &match);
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

// A Space may dispatch into a different profile. Both profiles must allow
// the command, in the snapshot and again when the user invokes it.
bool IsWindowCommandEnabled(BrowserWindowInterface* host,
                            BrowserWindowInterface* active,
                            int id) {
  return chrome::IsCommandEnabled(host, id) &&
         (!active || active == host || chrome::IsCommandEnabled(active, id));
}

int ResolveCommandId(const std::string& command) {
  if (command == "back") return IDC_BACK;
  if (command == "forward") return IDC_FORWARD;
  if (command == "reload") return IDC_RELOAD;
  if (command == "reloadBypassCache") return IDC_RELOAD_BYPASSING_CACHE;
  if (command == "focusLocation") return IDC_FOCUS_LOCATION;
  if (command == "nextTab") return IDC_CYCLE_TO_NEXT_TAB;
  if (command == "prevTab") return IDC_CYCLE_TO_PREV_TAB;
  if (command == "stop") return IDC_STOP;
  if (command == "newTab") return IDC_NEW_TAB;
  if (command == "newWindow") return IDC_NEW_WINDOW;
  if (command == "newIncognitoWindow") return IDC_NEW_INCOGNITO_WINDOW;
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
  if (command == "zoomIn") return IDC_ZOOM_PLUS;
  if (command == "zoomOut") return IDC_ZOOM_MINUS;
  if (command == "zoomReset") return IDC_ZOOM_NORMAL;
  if (command == "fullscreen") return IDC_FULLSCREEN;
  if (command == "print") return IDC_PRINT;
  if (command == "clearBrowsingData") return IDC_CLEAR_BROWSING_DATA;
  if (command == "taskManager") return IDC_TASK_MANAGER;
  if (command == "exit") return IDC_EXIT;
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

// Why Profile `profile_id` cannot be given a Space, empty when it can.
std::string SpaceOwnerRefusal(const std::string& profile_id) {
  ProfileManager* pm =
      g_browser_process ? g_browser_process->profile_manager() : nullptr;
  ProfileAttributesEntry* entry = FindProfileEntryById(pm, profile_id);
  if (GlobalProfileMigrationGate().state(profile_id) ==
          ProfileMigrationState::kDeleting ||
      (entry &&
       IsProfileIdDeletionInFlight(pm, profile_id, entry->GetPath()))) {
    return "profile_deleting";
  }
  if (!entry || entry->IsOmitted() ||
      entry->GetPath() == ProfileManager::GetGuestProfilePath()) {
    return "profile_not_found";
  }
  return std::string();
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

// Update-only partial item patch: mutates ONLY the given fields on an existing
// item on disk (never resurrects a deleted item or clobbers concurrent updates
// to sibling fields such as DeleteSpace re-homing).
base::DictValue MakeCollectionItemPatch(
    const std::string& field,
    const std::string& id,
    base::DictValue props,
    const std::string& expected_profile_id = std::string()) {
  base::DictValue item_patch = std::move(props);
  item_patch.Set("id", id);
  base::ListValue patches;
  patches.Append(std::move(item_patch));
  base::DictValue op;
  op.Set("patch", std::move(patches));
  if (field == "spaces") {
    op.Set("expectedProfileId", expected_profile_id);
  }
  base::DictValue ops;
  ops.Set(field, std::move(op));
  base::DictValue patch;
  patch.Set("__ops", std::move(ops));
  return patch;
}

// The items of `field` named in `order` take that order among the places they
// hold (zan_shared_store.cc's `order`); Spaces only the expected Profile's.
base::DictValue MakeCollectionOrderPatch(const std::string& field,
                                         base::ListValue order,
                                         const std::string& expected_profile_id) {
  base::DictValue op;
  op.Set("order", std::move(order));
  if (field == "spaces") {
    op.Set("expectedProfileId", expected_profile_id);
  }
  base::DictValue ops;
  ops.Set(field, std::move(op));
  base::DictValue patch;
  patch.Set("__ops", std::move(ops));
  return patch;
}

base::DictValue MakeCollectionFieldPatch(const std::string& field,
                                         const std::string& id,
                                         const std::string& prop_name,
                                         base::Value prop_value) {
  base::DictValue props;
  props.Set(prop_name, std::move(prop_value));
  return MakeCollectionItemPatch(field, id, std::move(props));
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

// Process/Profile-level monotonic non-zero generation counter shared across
// windows for `remove_gen` (and `bind_gen`/`create_gen` in follow-up wiring).
uint64_t NextPinGen() {
  static uint64_t gen = 0;
  return ++gen;
}

// Local unpersisted undo snapshots (bounded to 32 per Profile via
// `zan::RecordBoundedPinSnapshot`, used by RevivePin only).
using PinKey = std::pair<std::string, std::string>;
std::map<PinKey, base::DictValue>& ForgottenPins() {
  static base::NoDestructor<std::map<PinKey, base::DictValue>> pins;
  return *pins;
}

std::map<std::string, std::deque<std::string>>& ForgottenPinOrder() {
  static base::NoDestructor<std::map<std::string, std::deque<std::string>>>
      order;
  return *order;
}

void RecordForgottenPin(const std::string& profile_id,
                        const std::string& pin_id,
                        base::DictValue snapshot) {
  if (profile_id.empty() || pin_id.empty()) return;
  ForgottenPins()[{profile_id, pin_id}] = std::move(snapshot);
  for (const std::string& evicted :
       zan::RecordBoundedPinSnapshot(ForgottenPinOrder()[profile_id], pin_id)) {
    ForgottenPins().erase({profile_id, evicted});
  }
}

void EraseForgottenPin(const std::string& profile_id,
                       const std::string& pin_id) {
  ForgottenPins().erase({profile_id, pin_id});
  if (auto it = ForgottenPinOrder().find(profile_id);
      it != ForgottenPinOrder().end()) {
    std::erase(it->second, pin_id);
  }
}

std::map<PinKey, zan::PinRemoveState>& PendingRemovedPins() {
  static base::NoDestructor<std::map<PinKey, zan::PinRemoveState>> pins;
  return *pins;
}

// Process-scoped retired pin IDs (unbounded, cleared only on deleteProfile) so
// deterministic `pin-<hash>` generation never reuses an ID that was deleted or
// migrated out of this Profile in this process lifetime.
std::set<PinKey>& RetiredPinIds() {
  static base::NoDestructor<std::set<PinKey>> ids;
  return *ids;
}

bool IsPinDeleteInFlight(const std::string& profile_id,
                         const std::string& pin_id) {
  auto it = PendingRemovedPins().find({profile_id, pin_id});
  return it != PendingRemovedPins().end() && it->second.min_store_ver == 0;
}

bool IsPinSuppressedAtVersion(const std::string& profile_id,
                              const std::string& pin_id,
                              uint64_t read_ver) {
  auto it = PendingRemovedPins().find({profile_id, pin_id});
  if (it == PendingRemovedPins().end()) {
    return false;
  }
  if (zan::IsPinSuppressedAtVersion(it->second, read_ver)) {
    return true;
  }
  PendingRemovedPins().erase(it);
  EraseForgottenPin(profile_id, pin_id);
  return false;
}

void ClearGlobalPinStateForProfile(const std::string& profile_id) {
  auto erase_pid = [&](auto& m) {
    for (auto it = m.begin(); it != m.end();) {
      it = (it->first.first == profile_id) ? m.erase(it) : std::next(it);
    }
  };
  erase_pid(ForgottenPins());
  ForgottenPinOrder().erase(profile_id);
  erase_pid(PendingRemovedPins());
  for (auto it = RetiredPinIds().begin(); it != RetiredPinIds().end();) {
    it = (it->first == profile_id) ? RetiredPinIds().erase(it)
                                   : std::next(it);
  }
}

// The tab id (and row key) a pin is told by while a window has no tab for it:
// one of the ids tabs are given, so never that of a tab.
int PinRowId(const std::string& profile_id, const std::string& pin_id) {
  static base::NoDestructor<std::map<PinKey, int>> ids;
  int& id = (*ids)[{profile_id, pin_id}];
  if (!id) {
    id = SessionID::NewUnique().id();
  }
  return id;
}

// A tab at `url` made asleep where the pinned tabs end: nothing loads until it
// is selected.
content::WebContents* AddAsleepTab(BrowserWindowInterface* browser,
                                   const std::string& url,
                                   const std::string& title,
                                   bool pinned,
                                   const SessionPlacement& placement) {
  sessions::SerializedNavigationEntry entry;
  entry.set_index(0);
  entry.set_virtual_url(GURL(url));
  entry.set_title(base::UTF8ToUTF16(title));
  entry.set_transition_type(ui::PAGE_TRANSITION_AUTO_BOOKMARK);
  const std::array<sessions::SerializedNavigationEntry, 1> navs = {entry};
  return chrome::AddRestoredTab(
      browser, navs, browser->GetTabStripModel()->IndexOfFirstNonPinnedTab(),
      /*selected_navigation=*/0, /*extension_app_id=*/std::string(),
      /*group=*/std::nullopt, /*select=*/false, /*pin=*/pinned,
      base::TimeTicks(), base::Time(), /*storage_namespace=*/nullptr,
      sessions::SerializedUserAgentOverride(),
      {{kTabPlacement, SerializePlacement(placement)}},
      /*from_session_restore=*/false, /*is_active_browser=*/false);
}

// Discarded, or restored and not loaded yet.
bool IsTabAsleep(content::WebContents* wc) {
  return IsTabDiscarded(wc) ||
         (wc->GetController().NeedsReload() && !wc->IsCrashed());
}

bool IsNormalCommittedPage(content::WebContents* wc) {
  if (!wc) {
    return false;
  }
  content::NavigationEntry* entry = wc->GetController().GetLastCommittedEntry();
  return entry && entry->GetPageType() == content::PAGE_TYPE_NORMAL;
}

// Explicit document `<title>` from the last committed normal navigation,
// trimmed of ASCII whitespace, or empty when the page has not set `<title>`
// (unlike `WebContents::GetTitle()`, never falls back to a formatted URL).
std::string ExplicitCommittedPageTitle(content::WebContents* wc) {
  if (!IsNormalCommittedPage(wc)) {
    return std::string();
  }
  content::NavigationEntry* entry = wc->GetController().GetLastCommittedEntry();
  if (entry->GetTitle().empty()) {
    return std::string();
  }
  const std::string utf8 = base::UTF16ToUTF8(entry->GetTitle());
  return std::string(TrimPinnedTabUrl(utf8));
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
  if (!resolved.is_valid()) {
    return {nullptr, nullptr};
  }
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

std::string ReadSpaceEditFields(const base::DictValue& params,
                                base::DictValue* fields) {
  const std::string* raw_name = params.FindString("name");
  const std::string* icon = params.FindString("icon");
  if (!raw_name && params.Find("name")) {
    return "invalid_name";
  }
  if (!icon && params.Find("icon")) {
    return "invalid_icon";
  }
  std::string name = raw_name ? *raw_name : std::string();
  if (std::string err = ValidateSpaceEdit(raw_name ? &name : nullptr, icon);
      !err.empty()) {
    return err;
  }
  if (raw_name) {
    fields->Set("name", std::move(name));
  }
  if (icon) {
    fields->Set("icon", *icon);
  }
  return {};
}

// Reads the engine a Space is to search with (`setSpaceSearchEngine`): one of
// `engines` (SpaceSearchEngines), or "" for the Profile's default.
std::string ReadSpaceSearchEngine(const base::DictValue& params,
                                  const base::ListValue& engines,
                                  base::DictValue* fields) {
  const std::string* picked = params.FindString("searchEngine");
  bool known = picked && picked->empty();
  for (const base::Value& item : engines) {
    const base::DictValue* engine = item.GetIfDict();
    const std::string* id = engine ? engine->FindString("id") : nullptr;
    known |= picked && id && *id == *picked;
  }
  if (!known) {
    return "invalid_search_engine";
  }
  fields->Set("searchEngine", *picked);
  return {};
}

// Reads a Space theme as the shell sends it (`updateSpaceTheme`,
// `createSpace`) and checks it (zan_space_theme_policy.h). Returns "" with
// `fields` holding the Space's `theme` and `accentColor` to keep, else the
// error code.
std::string ReadSpaceThemeFields(const base::DictValue* raw,
                                 base::DictValue* fields) {
  const base::ListValue* raw_points = raw ? raw->FindList("points") : nullptr;
  const std::string* mode = raw ? raw->FindString("mode") : nullptr;
  std::optional<double> grain = raw ? raw->FindDouble("grain") : std::nullopt;
  std::optional<double> intensity =
      raw ? raw->FindDouble("intensity") : std::nullopt;
  if (!raw_points || raw_points->size() > kMaxSpaceThemePoints || !mode ||
      !grain || !intensity) {
    return "invalid_theme";
  }
  SpaceTheme theme;
  theme.mode = *mode;
  theme.grain = *grain;
  theme.intensity = *intensity;
  for (const base::Value& raw_point : *raw_points) {
    const base::DictValue* pd = raw_point.GetIfDict();
    std::optional<double> x = pd ? pd->FindDouble("x") : std::nullopt;
    std::optional<double> y = pd ? pd->FindDouble("y") : std::nullopt;
    const std::string* color = pd ? pd->FindString("color") : nullptr;
    if (!x || !y || !color) {
      return "invalid_theme_point";
    }
    theme.points.push_back(SpaceThemePoint{*x, *y, *color});
  }
  if (std::string err = ValidateSpaceTheme(theme); !err.empty()) {
    return err;
  }
  base::ListValue points_out;
  for (const SpaceThemePoint& p : theme.points) {
    base::DictValue pd;
    pd.Set("x", p.x);
    pd.Set("y", p.y);
    pd.Set("color", p.color);
    points_out.Append(std::move(pd));
  }
  base::DictValue theme_out;
  theme_out.Set("points", std::move(points_out));
  theme_out.Set("mode", theme.mode);
  theme_out.Set("grain", theme.grain);
  theme_out.Set("intensity", theme.intensity);
  fields->Set("theme", std::move(theme_out));
  fields->Set("accentColor", SpaceThemeAccent(theme));
  return std::string();
}

std::optional<uint32_t> ParseDownloadIdParam(const base::DictValue& params) {
  const std::optional<double> raw = params.FindDouble("id");
  if (!raw || !std::isfinite(*raw) || *raw < 1.0 ||
      *raw > static_cast<double>(std::numeric_limits<uint32_t>::max()) ||
      std::floor(*raw) != *raw) return std::nullopt;
  return static_cast<uint32_t>(*raw);
}

void OnDeleteProfileSurvivorLoaded(std::string deleted_pid,
                                   bool had_open_host,
                                   Profile* survivor) {
  if (had_open_host) {
    EnsureSurvivingHostWindowForProfile(deleted_pid, survivor);
  }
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

  void WebContentsDestroyed() override {
    Observe(nullptr);
    if (ZanInvarSidebar* owner = owner_) {
      const int tid = tab_id_;
      owner->CommitPendingArchive(tid, /*transferred=*/false);
    }
  }

 private:
  raw_ptr<ZanInvarSidebar> owner_;
  int tab_id_;
};

class ZanInvarSidebar::PendingModelObserver : public TabStripModelObserver {
 public:
  // TabStripModelObserver tracks the models it observes and stops observing
  // them when destroyed; M160 forbids base::ScopedObservation over
  // TabStripModel for that reason.
  PendingModelObserver(TabStripModel* model, ZanInvarSidebar* owner)
      : owner_(owner) {
    if (model) {
      model->AddObserver(this);
    }
  }
  ~PendingModelObserver() override = default;

  void OnTabStripModelChanged(
      TabStripModel* tab_strip_model,
      const TabStripModelChange& change,
      const TabStripSelectionChange& /*selection*/) override {
    if (!owner_ || change.type() != TabStripModelChange::kRemoved) {
      return;
    }
    ZanInvarSidebar* owner = owner_;
    std::vector<std::pair<int, bool>> to_commit;
    for (const auto& removed : change.GetRemove()->contents) {
      if (!removed.contents) {
        continue;
      }
      const int tid =
          sessions::SessionTabHelper::IdForTab(removed.contents).id();
      auto it = owner->pending_archives_.find(tid);
      if (it != owner->pending_archives_.end() &&
          it->second.source_model == tab_strip_model) {
        to_commit.emplace_back(
            tid, removed.remove_reason ==
                     TabRemovedReason::kInsertedIntoOtherTabStrip);
      }
    }
    for (const auto& [tid, transferred] : to_commit) {
      owner->CommitPendingArchive(tid, transferred);
    }
  }

  void OnTabStripModelDestroyed(TabStripModel* tab_strip_model) override {
    if (ZanInvarSidebar* owner = owner_) {
      owner->ClearPendingArchivesForModel(tab_strip_model);
    }
  }

 private:
  raw_ptr<ZanInvarSidebar> owner_;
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

class ZanInvarSidebar::TabMediaSessionObserver
    : public content::WebContentsObserver,
      public media_session::mojom::MediaSessionObserver {
 public:
  TabMediaSessionObserver(content::WebContents* wc,
                          ZanInvarSidebar* owner,
                          uintptr_t key,
                          content::MediaSession* session)
      : content::WebContentsObserver(wc), owner_(owner), key_(key) {
    if (session) {
      session->AddObserver(receiver_.BindNewPipeAndPassRemote());
    }
  }
  ~TabMediaSessionObserver() override = default;

  void MediaSessionInfoChanged(
      media_session::mojom::MediaSessionInfoPtr /*info*/) override {
    if (owner_) {
      owner_->ScheduleCoalescedSnapshot();
    }
  }
  void MediaSessionMetadataChanged(
      const std::optional<::media_session::MediaMetadata>&) override {}
  void MediaSessionActionsChanged(
      const std::vector<media_session::mojom::MediaSessionAction>&) override {}
  void MediaSessionImagesChanged(
      const base::flat_map<media_session::mojom::MediaSessionImageType,
                           std::vector<::media_session::MediaImage>>&)
      override {}
  void MediaSessionPositionChanged(
      const std::optional<::media_session::MediaPosition>&) override {}

  void WebContentsDestroyed() override {
    receiver_.reset();
    const uintptr_t key = key_;
    Observe(nullptr);
    if (ZanInvarSidebar* owner = owner_) {
      owner->RemoveTabMediaSessionObserver(key);
    }
  }

 private:
  raw_ptr<ZanInvarSidebar> owner_;
  uintptr_t key_;
  mojo::Receiver<media_session::mojom::MediaSessionObserver> receiver_{this};
};

class ZanInvarSidebar::ActiveContentSettingsObserver
    : public content_settings::Observer {
 public:
  ActiveContentSettingsObserver(HostContentSettingsMap* map,
                                ZanInvarSidebar* owner)
      : map_(map), owner_(owner) {
    if (map_) {
      observation_.Observe(map_);
    }
  }

  HostContentSettingsMap* map() const { return map_.get(); }

  void OnContentSettingChanged(
      const ContentSettingsPattern& /*primary_pattern*/,
      const ContentSettingsPattern& /*secondary_pattern*/,
      ContentSettingsTypeSet content_type_set) override {
    if (!owner_) {
      return;
    }
    if (content_type_set.ContainsAllTypes() ||
        content_type_set.Contains(ContentSettingsType::MEDIASTREAM_CAMERA) ||
        content_type_set.Contains(ContentSettingsType::MEDIASTREAM_MIC) ||
        content_type_set.Contains(ContentSettingsType::GEOLOCATION) ||
        content_type_set.Contains(ContentSettingsType::NOTIFICATIONS) ||
        content_type_set.Contains(ContentSettingsType::CLIPBOARD_READ_WRITE) ||
        content_type_set.Contains(
            ContentSettingsType::AUTO_PICTURE_IN_PICTURE)) {
      owner_->ScheduleCoalescedSnapshot();
    }
  }

 private:
  base::ScopedObservation<HostContentSettingsMap, content_settings::Observer>
      observation_{this};
  raw_ptr<HostContentSettingsMap> map_;
  raw_ptr<ZanInvarSidebar> owner_;
};

class ZanInvarSidebar::ActiveZoomObserver : public zoom::ZoomObserver {
 public:
  ActiveZoomObserver(zoom::ZoomController* controller,
                     content::WebContents* wc,
                     ZanInvarSidebar* owner)
      : web_contents_(wc), owner_(owner) {
    if (controller) {
      observation_.Observe(controller);
    }
  }

  content::WebContents* web_contents() const { return web_contents_.get(); }

  void OnZoomControllerDestroyed(zoom::ZoomController* /*source*/) override {
    observation_.Reset();
    web_contents_ = nullptr;
  }

  void OnZoomChanged(
      const zoom::ZoomController::ZoomChangedEventData& data) override {
    if (owner_) {
      owner_->OnActiveTabZoomChanged(data.web_contents, data.old_zoom_level,
                                     data.new_zoom_level, data.can_show_bubble);
    }
  }

 private:
  base::ScopedObservation<zoom::ZoomController, zoom::ZoomObserver>
      observation_{this};
  raw_ptr<content::WebContents> web_contents_;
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
      ZAN_INVAR_HOST_FLAG_UNHANDLED_KEY_CONSUMES,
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
  SetShortcutRecordingActive(reinterpret_cast<uintptr_t>(this), false);
  CancelActiveTabDrag(/*immediate=*/true);
  if (browser_) {
    if (backdrop_callback_token_ != 0) {
      UnregisterWindowBackdropChangedCallback(browser_,
                                              backdrop_callback_token_);
      backdrop_callback_token_ = 0;
    }
    LiveSidebarsByHost().erase(browser_);
  }
  profile_storage_observation_.Reset();
  profile_manager_observation_.Reset();
  tab_media_observers_.clear();
  active_zoom_observer_.reset();
  active_content_settings_observer_.reset();
  active_security_observer_.reset();
  pending_model_observers_.clear();
  pending_archives_.clear();
  clear_today_batches_.clear();
  tab_undo_stack_.ClearAll();
  if (observed_model_) {
    ClearDrmTabStripCallbacks(observed_model_);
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
  if (download_observer_) {
    download_observer_->Reset();
  }
  if (download_thumbnailer_) {
    download_thumbnailer_->Reset();
  }
  if (boost_manager_) {
    boost_manager_->Reset();
  }
  ++omnibox_session_generation_;
  cached_omnibox_profile_id_.clear();
  cached_omnibox_seq_ = 0;
  cached_omnibox_query_.clear();
  cached_omnibox_matches_.clear();
  snapshot_coalesce_timer_.Stop();
  StopAutoArchiveTimers();
  collapse_subscription_ = {};
  window_group_subscription_ = {};
  shared_store_subscription_ = {};
  sync_coordinator_subscription_ = {};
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

std::string ZanInvarSidebar::ActiveSpaceSearchEngine() const {
  std::set<std::string> own_spaces;
  const std::string shown = EffectiveSpaceId(&own_spaces);
  if (!own_spaces.contains(shown)) {
    return std::string();
  }
  for (const base::Value& item : cached_spaces_) {
    const base::DictValue* sp = item.GetIfDict();
    const std::string* id = sp ? sp->FindString("id") : nullptr;
    if (id && *id == shown) {
      const std::string* engine = sp->FindString("searchEngine");
      return engine ? *engine : std::string();
    }
  }
  return std::string();
}

std::string ZanInvarSidebar::GetActiveProfileId() const {
  BrowserWindowInterface* active = GetActiveBrowser();
  if (!active) {
    return std::string();
  }
  return ProfileIdFor(active->GetProfile());
}

namespace {
BrowserWindowInterface* LittleZanHost(Profile* profile) {
  BrowserWindowInterface* host = nullptr;
  GlobalBrowserCollection::GetInstance()->ForEach(
      [&](BrowserWindowInterface* window) {
        if (window->GetType() != BrowserWindowInterface::TYPE_NORMAL ||
            window->IsDeleteScheduled() || IsMemberBrowser(window)) {
          return true;
        }
        auto* sidebar = FindSidebarForBrowser(window);
        auto* active = sidebar ? sidebar->GetActiveBrowser() : window;
        if (active && active->GetProfile() == profile &&
            !active->IsDeleteScheduled()) {
          host = window;
          return false;
        }
        if (!host) {
          auto* mgr = ZanWindowGroupManager::GetInstance();
          auto* group = mgr ? mgr->GetGroupForHost(window) : nullptr;
          auto matches = [profile](auto member) {
            return member.first == profile && !member.second->IsDeleteScheduled();
          };
          if (window->GetProfile() == profile ||
              (group && std::ranges::any_of(group->GetSurvivingMembers(), matches))) {
            host = window;
          }
        }
        return true;
      },
      BrowserCollection::Order::kActivation);
  return host;
}
}  // namespace

// static
std::string ZanInvarSidebar::LittleZanSpace(Profile* profile) {
  auto* host = LittleZanHost(profile);
  auto* sidebar = FindSidebarForBrowser(host);
  auto* active = sidebar ? sidebar->GetActiveBrowser() : nullptr;
  if (active && active->GetProfile() == profile) {
    return sidebar->active_space_id_;
  }
  return host && host->GetProfile() == profile ? WindowSpace(host) : std::string();
}

// static
BrowserWindowInterface* ZanInvarSidebar::PrepareLittleZanTarget(
    Profile* profile, const std::string& space_id,
    base::WeakPtr<BrowserWindowInterface>* window) {
  if (IsProfileDeletionInFlight(profile)) {
    return nullptr;
  }
  auto* host = LittleZanHost(profile);
  if (!host) {
    if (GetBrowserWindowCreationStatusForProfile(*profile) !=
            BrowserWindowInterface::CreationStatus::kOk) {
      return nullptr;
    }
    host = CreateBrowserWindow(BrowserWindowCreateParams(profile, true));
  }
  if (!host) {
    return nullptr;
  }
  auto* sidebar = FindSidebarForBrowser(host);
  if (sidebar && sidebar->GetActiveBrowser()->GetProfile() != profile) {
    auto weak = host->GetWeakPtr();
    auto* manager = ZanWindowGroupManager::GetInstance();
    auto* group = manager ? manager->GetGroupForHost(host) : nullptr;
    if (!group || !group->ShowProfile(profile, GURL()) || !weak) {
      return nullptr;
    }
    sidebar = FindSidebarForBrowser(host);
  }
  auto* active = sidebar ? sidebar->GetActiveBrowser() : host;
  if (!active || active->GetProfile() != profile || active->IsDeleteScheduled() ||
      !active->GetTabStripModel()) {
    return nullptr;
  }
  *window = host->GetWeakPtr();
  if (!space_id.empty()) {
    // An explicit destination supersedes a pending session selection before
    // the insertion observer can import it.
    TakeRestoredWindowSpace(active);
    if (sidebar) {
      sidebar->CancelActiveTabDrag(/*immediate=*/true);
      sidebar->active_space_id_ = space_id;
    }
    SaveWindowSpace(active, space_id);
  }
  return active;
}

// static
BrowserWindowInterface* ZanInvarSidebar::PrepareAtcTarget(
    Profile* profile, const std::string& space_id,
    base::WeakPtr<BrowserWindowInterface>* window) {
  if (!profile || IsProfileDeletionInFlight(profile)) return nullptr;
  BrowserWindowInterface* host = LittleZanHost(profile);
  if (!host) {
    GlobalBrowserCollection::GetInstance()->ForEach([&](BrowserWindowInterface* b) {
      if (b->GetType() != BrowserWindowInterface::TYPE_NORMAL || b->IsDeleteScheduled() ||
          IsMemberBrowser(b) || !b->GetProfile() || !b->GetProfile()->IsRegularProfile()) return true;
      host = b;
      return false;
    }, BrowserCollection::Order::kActivation);
  }
  if (!host) {
    if (GetBrowserWindowCreationStatusForProfile(*profile) != BrowserWindowInterface::CreationStatus::kOk) return nullptr;
    host = CreateBrowserWindow(BrowserWindowCreateParams(profile, true));
  }
  if (!host) return nullptr;
  const std::string target_pid = profile->GetPath().BaseName().AsUTF8Unsafe();
  if (!space_id.empty() && !IsAtcSpaceOwnedByProfile(space_id, target_pid)) return nullptr;
  auto* sidebar = FindSidebarForBrowser(host);
  if (sidebar && !space_id.empty() && !sidebar->cached_spaces_.empty()) {
    bool owned = false;
    for (const base::Value& sp_item : sidebar->cached_spaces_) {
      const base::DictValue* sp = sp_item.GetIfDict();
      const std::string* sid = sp ? sp->FindString("id") : nullptr;
      if (sid && *sid == space_id) {
        const std::string* pid = sp->FindString("profileId");
        owned = (pid && IsValidAtcProfileId(*pid) && *pid == target_pid);
        break;
      }
    }
    if (!owned) return nullptr;
  }
  if (sidebar && sidebar->GetActiveBrowser() && sidebar->GetActiveBrowser()->GetProfile() != profile) {
    auto weak = host->GetWeakPtr();
    auto* manager = ZanWindowGroupManager::GetInstance();
    auto* group = manager ? manager->GetOrCreateGroup(host) : nullptr;
    if (!group || !group->ShowProfile(profile, GURL()) || !weak) return nullptr;
    sidebar = FindSidebarForBrowser(host);
    if (sidebar) sidebar->RebindActiveTabStripObserver();
  }
  auto* active = sidebar ? sidebar->GetActiveBrowser() : host;
  if (!active || active->GetProfile() != profile || active->IsDeleteScheduled() || !active->GetTabStripModel()) return nullptr;
  *window = host->GetWeakPtr();
  if (!space_id.empty()) {
    TakeRestoredWindowSpace(active);
    if (sidebar) { sidebar->CancelActiveTabDrag(/*immediate=*/true); sidebar->active_space_id_ = space_id; }
    SaveWindowSpace(active, space_id);
    if (sidebar) sidebar->ScheduleCoalescedSnapshot();
  }
  return active;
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

void ZanInvarSidebar::HandOffPlacement(const std::string& profile_id,
                                       int tab_id,
                                       const std::string& space_id) {
  const TabPlacement* own = IsTabBoundToEssential(profile_id, tab_id)
                                ? FindTabPlacement(profile_id, tab_id)
                                : nullptr;
  // (a Profile with no Spaces of its own has the one, with no id)
  if (space_id.empty() && !own) {
    return;
  }
  GlobalTabPlacementHandoff().Stash(
      profile_id, tab_id, space_id, std::string(),
      own ? own->essential_id : std::string(),
      own ? own->pinned_url : std::string());
}

bool ZanInvarSidebar::TakeHandedPlacement(const std::string& profile_id,
                                          int tab_id) {
  TabPlacement handed;
  if (!GlobalTabPlacementHandoff().Take(
          profile_id, tab_id, &handed.space_id, &handed.folder_id,
          &handed.essential_id, &handed.pinned_url)) {
    return false;
  }
  auto& placements = tab_placements_by_profile_[profile_id];
  // One tab of a Favorite a window: a second is a pinned tab of its own.
  for (const auto& [id, placement] : placements) {
    if (placement.essential_id == handed.essential_id) {
      handed.essential_id.clear();
      break;
    }
  }
  if (handed.space_id.empty()) {
    handed.space_id = active_space_id_;
  }
  placements[tab_id] = std::move(handed);
  return true;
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
  if (!TakeHandedPlacement(profile_id, tab_id)) {
    placements[tab_id] = TabPlacement{active_space_id_, std::string()};
  }
}

void ZanInvarSidebar::RebindActiveTabStripObserver() {
  BrowserWindowInterface* active = GetActiveBrowser();
  TabStripModel* next_model = active ? active->GetTabStripModel() : nullptr;
  if (observed_model_ == next_model) {
    RebindActiveSecurityObserver();
    RebindActiveContentSettingsObserver();
    RebindActiveZoomObserver();
    return;
  }
  if (observed_model_) {
    ClearDrmTabStripCallbacks(observed_model_);
    observed_model_->RemoveObserver(this);
    observed_model_ = nullptr;
  }
  active_zoom_observer_.reset();
  active_content_settings_observer_.reset();
  active_security_observer_.reset();
  if (next_model) {
    observed_model_ = next_model;
    observed_model_->AddObserver(this);
    BindDrmTabStripCallbacks(observed_model_);
    RebindActiveSecurityObserver();
    RebindActiveContentSettingsObserver();
    RebindActiveZoomObserver();
    const std::string pid = GetActiveProfileId();
    if (!pid.empty()) {
      for (int i = 0; i < observed_model_->count(); ++i) {
        if (content::WebContents* wc = observed_model_->GetWebContentsAt(i)) {
          const int tid = sessions::SessionTabHelper::IdForTab(wc).id();
          if (tid > 0 && !tab_placements_by_profile_[pid].contains(tid)) {
            TakeHandedPlacement(pid, tid);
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
    cached_pins_.clear();
    pin_sync_state_.clear();
    cached_tab_meta_by_url_.clear();
    cached_favorites_profile_id_.clear();
    folders_loaded_for_profile_ = false;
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
  EnsureAtcStoreSubscribed();
  const uint64_t seq = ++shared_read_seq_;
  const uint64_t atc_epoch = CurrentAtcCacheEpoch();
  store->ReadState(
      pid, base::BindOnce(&ZanInvarSidebar::OnSharedStoreRead,
                          weak_factory_.GetWeakPtr(), seq, atc_epoch, pid));
}

const base::DictValue* ZanInvarSidebar::FindPin(
    const std::string& pin_id) const {
  if (pin_id.empty() || cached_favorites_profile_id_ != GetActiveProfileId()) {
    return nullptr;
  }
  for (const base::Value& item : cached_pins_) {
    const base::DictValue* pin = item.GetIfDict();
    const std::string* id = pin ? pin->FindString("id") : nullptr;
    if (id && *id == pin_id) {
      return pin;
    }
  }
  return nullptr;
}

base::DictValue* ZanInvarSidebar::FindCachedPinMutable(
    const std::string& profile_id,
    const std::string& pin_id) {
  if (pin_id.empty() || cached_favorites_profile_id_ != profile_id) {
    return nullptr;
  }
  for (base::Value& item : cached_pins_) {
    base::DictValue* pin = item.GetIfDict();
    const std::string* id = pin ? pin->FindString("id") : nullptr;
    if (id && *id == pin_id) {
      return pin;
    }
  }
  return nullptr;
}

std::set<std::string> ZanInvarSidebar::HeldPins(TabStripModel* model) const {
  std::set<std::string> held;
  const auto profile = tab_placements_by_profile_.find(GetActiveProfileId());
  if (profile == tab_placements_by_profile_.end()) {
    return held;
  }
  for (int i = 0; i < model->count(); ++i) {
    const auto it = profile->second.find(
        sessions::SessionTabHelper::IdForTab(model->GetWebContentsAt(i)).id());
    if (it != profile->second.end() && !it->second.pin_id.empty() &&
        !it->second.pin_removed) {
      held.insert(it->second.pin_id);
    }
  }
  return held;
}

void ZanInvarSidebar::SchedulePinSync() {
  if (!std::exchange(pin_sync_scheduled_, true)) {
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&ZanInvarSidebar::SyncPins,
                                  weak_factory_.GetWeakPtr()));
  }
}

void ZanInvarSidebar::WritePin(const std::string& pin_id,
                               base::DictValue fields,
                               ZanSharedStore::WriteCallback done,
                               const std::string& expected_title_url,
                               int tab_id,
                               uint64_t expected_loc_edit_gen) {
  if (!FindPin(pin_id)) {
    return;
  }
  // Auto-title sync (`expected_title_url` set) commits `title` to `cached_pins_`
  // only after the store confirms it, avoiding optimistic rollback drift across
  // overlapping write failures; sibling fields and explicit edits merge at once.
  for (base::Value& item : cached_pins_) {
    if (*item.GetDict().FindString("id") == pin_id) {
      if (expected_title_url.empty()) {
        item.GetDict().Merge(fields.Clone());
      } else {
        base::DictValue non_title = fields.Clone();
        non_title.Remove("title");
        if (!non_title.empty()) {
          item.GetDict().Merge(std::move(non_title));
        }
      }
    }
  }
  const bool touches_loc =
      fields.contains("spaceId") || fields.contains("folderId");
  const bool auto_title_only = !touches_loc && !expected_title_url.empty();
  base::DictValue patch =
      MakeCollectionItemPatch("pinnedTabs", pin_id, std::move(fields));
  if (!expected_title_url.empty() || touches_loc) {
    if (auto* ops = patch.FindDict("__ops")) {
      if (auto* op = ops->FindDict("pinnedTabs")) {
        if (!expected_title_url.empty()) {
          op->Set("expectedTitleUrl", expected_title_url);
        }
        if (touches_loc) {
          op->Set("requireLiveSpace", true);
        }
      }
    }
  }
  const std::string active_pid = GetActiveProfileId();
  ZanSharedStore::GetInstance()->WriteProfile(
      active_pid, std::move(patch), reinterpret_cast<uintptr_t>(this),
      base::BindOnce(
          [](base::WeakPtr<ZanInvarSidebar> self, std::string pid,
             std::string target_pin_id, int target_tab_id,
             uint64_t exp_loc_edit_gen, bool touched_loc,
             bool is_auto_title_only, ZanSharedStore::WriteCallback cb, bool ok,
             uint64_t ver, std::string err, base::DictValue applied) {
            if (!ok && self) {
              if (touched_loc) {
                if (target_tab_id > 0) {
                  if (TabPlacement* pl =
                          self->FindTabPlacement(pid, target_tab_id);
                      pl && pl->pin_id == target_pin_id &&
                      pl->loc_edit_gen == exp_loc_edit_gen) {
                    pl->pin_synced = false;
                  }
                } else if (auto p_it =
                               self->tab_placements_by_profile_.find(pid);
                           p_it != self->tab_placements_by_profile_.end()) {
                  for (auto& [tid, pl] : p_it->second) {
                    if (pl.pin_id == target_pin_id) {
                      pl.pin_synced = false;
                    }
                  }
                }
              }
              LOG(WARNING) << "WritePin failed for " << target_pin_id << ": "
                           << err;
              if (!is_auto_title_only && self->GetActiveProfileId() == pid &&
                  self->cached_favorites_profile_id_ == pid) {
                self->RefreshSharedStoreState();
                self->ShowToastIfActive("Couldn't save pinned tab change");
              }
            }
            if (cb) {
              std::move(cb).Run(ok, ver, std::move(err), std::move(applied));
            }
          },
          weak_factory_.GetWeakPtr(), active_pid, pin_id, tab_id,
          expected_loc_edit_gen, touches_loc, auto_title_only,
          std::move(done)));
}

zan::PersistSpaceResult ZanInvarSidebar::ResolvePersistSpaceState(
    const std::string& profile_id,
    std::string_view candidate) const {
  bool has_named = false;
  bool cand_valid = false;
  std::string_view first_space;
  for (const base::Value& item : cached_spaces_) {
    const base::DictValue* sp = item.GetIfDict();
    if (!sp || EffectiveSpaceProfileId(*sp) != profile_id) continue;
    if (const std::string* sid = sp->FindString("id"); sid && !sid->empty()) {
      has_named = true;
      if (first_space.empty()) first_space = *sid;
      if (*sid == candidate) cand_valid = true;
    }
  }
  return zan::ResolvePersistSpaceId(spaces_loaded_, has_named, candidate,
                                    cand_valid, first_space);
}

std::string ZanInvarSidebar::PersistSpaceIdForProfile(
    const std::string& profile_id,
    std::string_view candidate) const {
  const zan::PersistSpaceResult res =
      ResolvePersistSpaceState(profile_id, candidate);
  return res.status == zan::PersistSpaceStatus::kResolved
             ? std::string(res.space_id)
             : std::string(candidate);
}

void ZanInvarSidebar::SendPinRemoveGlobal(const std::string& profile_id,
                                          const std::string& pin_id,
                                          uintptr_t origin_id) {
  auto* store = ZanSharedStore::GetInstance();
  if (!store || profile_id.empty() || pin_id.empty() ||
      IsPinDeleteInFlight(profile_id, pin_id)) {
    return;
  }
  const uint64_t rgen = NextPinGen();
  PendingRemovedPins()[{profile_id, pin_id}] = {rgen, 0};
  store->WriteProfile(
      profile_id, MakeCollectionRemovePatch("pinnedTabs", pin_id), origin_id,
      base::BindOnce(
          [](std::string pid, std::string id, uint64_t expected_rgen, bool ok,
             uint64_t ver, std::string err, base::DictValue applied) {
            auto it = PendingRemovedPins().find({pid, id});
            if (it == PendingRemovedPins().end()) {
              return;
            }
            const zan::PinRemoveFinish rm = zan::ApplyRemoveFinish(
                it->second, expected_rgen, ok, ver);
            if (rm.outcome == zan::PinRemoveOutcome::kIgnoredStale) {
              return;
            }
            std::vector<base::WeakPtr<ZanInvarSidebar>> targets;
            for (const auto& [host, sb] : LiveSidebarsByHost()) {
              if (sb) {
                targets.push_back(sb->weak_factory_.GetWeakPtr());
              }
            }
            if (rm.outcome == zan::PinRemoveOutcome::kCommitted) {
              if (auto fit = ForgottenPins().find({pid, id});
                  fit == ForgottenPins().end() || fit->second.empty()) {
                if (const base::ListValue* removed_items =
                        applied.FindList("__removedItems_pinnedTabs")) {
                  for (const base::Value& item : *removed_items) {
                    const base::DictValue* dict = item.GetIfDict();
                    const std::string* item_id =
                        dict ? dict->FindString("id") : nullptr;
                    if (item_id && *item_id == id) {
                      RecordForgottenPin(pid, id, dict->Clone());
                      break;
                    }
                  }
                }
              }
              for (const auto& target : targets) {
                if (target) {
                  target->OnGlobalPinRemoved(pid, id, ver, rm.schedule_resync,
                                             expected_rgen);
                }
              }
            } else {
              PendingRemovedPins().erase(it);
              EraseForgottenPin(pid, id);
              LOG(WARNING) << "Pin remove failed for " << id << ": " << err;
              for (const auto& target : targets) {
                if (target && target->GetActiveProfileId() == pid) {
                  target->OnGlobalPinRemoveFailed(pid, id);
                }
              }
            }
          },
          profile_id, pin_id, rgen));
}

void ZanInvarSidebar::OnGlobalPinRemoved(const std::string& profile_id,
                                         const std::string& pin_id,
                                         uint64_t write_ver,
                                         bool schedule_resync,
                                         uint64_t remove_gen) {
  if (!profile_id.empty() && !pin_id.empty()) {
    RetiredPinIds().insert({profile_id, pin_id});
  }
  pending_revived_pins_.erase({profile_id, pin_id});
  pins_pending_verify_.erase({profile_id, pin_id});
  auto dit = deferred_revive_pins_.find({profile_id, pin_id});
  const bool protected_by_undo =
      dit != deferred_revive_pins_.end() && remove_gen != 0 &&
      dit->second.expected_remove_gen == remove_gen;
  const int protected_tab_id = protected_by_undo ? dit->second.tab_id : 0;
  if (!protected_by_undo && dit != deferred_revive_pins_.end()) {
    deferred_revive_pins_.erase(dit);
  }
  if (auto p_it = tab_placements_by_profile_.find(profile_id);
      p_it != tab_placements_by_profile_.end()) {
    for (auto& [tid, pl] : p_it->second) {
      if (pl.pin_id == pin_id &&
          !(protected_by_undo && tid == protected_tab_id)) {
        pl.pin_removed = true;
      }
    }
  }
  if (protected_by_undo && GetActiveProfileId() == profile_id &&
      !IsPinDeleteInFlight(profile_id, pin_id)) {
    RefreshSharedStoreState();
  }
  if (cached_favorites_profile_id_ != profile_id) {
    return;
  }
  if (auto sit = pin_sync_state_.find({profile_id, pin_id});
      sit != pin_sync_state_.end() && !sit->second.creating) {
    pin_sync_state_.erase(sit);
  }
  failed_auto_titles_.erase({profile_id, pin_id});
  if (cached_store_ver_ < write_ver) {
    cached_pins_.EraseIf([&](const base::Value& item) {
      const base::DictValue* d = item.GetIfDict();
      const std::string* tid = d ? d->FindString("id") : nullptr;
      return tid && *tid == pin_id;
    });
    cached_store_ver_ = write_ver;
  }
  if (schedule_resync) {
    SchedulePinSync();
  }
}

void ZanInvarSidebar::OnGlobalPinRemoveFailed(const std::string& profile_id,
                                              const std::string& pin_id) {
  if (GetActiveProfileId() != profile_id) {
    return;
  }
  pins_pending_verify_.insert({profile_id, pin_id});
  const bool same_cached = cached_favorites_profile_id_ == profile_id;
  if (same_cached) {
    if (auto sit = pin_sync_state_.find({profile_id, pin_id});
        sit != pin_sync_state_.end() && !sit->second.creating) {
      pin_sync_state_.erase(sit);
    }
  }
  RefreshSharedStoreState();
  if (same_cached) {
    ShowToastIfActive("Couldn't remove pinned tab");
  }
}

void ZanInvarSidebar::OnProfileDeletedPinCleanup(const std::string& profile_id,
                                                 bool clear_global) {
  for (auto pit = pin_sync_state_.begin(); pit != pin_sync_state_.end();) {
    pit = (pit->first.first == profile_id) ? pin_sync_state_.erase(pit)
                                           : std::next(pit);
  }
  for (auto fit = failed_auto_titles_.begin();
       fit != failed_auto_titles_.end();) {
    fit = (fit->first.first == profile_id) ? failed_auto_titles_.erase(fit)
                                           : std::next(fit);
  }
  for (auto rit = pending_revived_pins_.begin();
       rit != pending_revived_pins_.end();) {
    rit = (rit->first.first == profile_id) ? pending_revived_pins_.erase(rit)
                                           : std::next(rit);
  }
  for (auto dit = deferred_revive_pins_.begin();
       dit != deferred_revive_pins_.end();) {
    dit = (dit->first.first == profile_id) ? deferred_revive_pins_.erase(dit)
                                           : std::next(dit);
  }
  for (auto vit = pins_pending_verify_.begin();
       vit != pins_pending_verify_.end();) {
    vit = (vit->first == profile_id) ? pins_pending_verify_.erase(vit)
                                     : std::next(vit);
  }
  if (clear_global) {
    ClearGlobalPinStateForProfile(profile_id);
  }
  if (profile_id == GetActiveProfileId() ||
      profile_id == cached_favorites_profile_id_) {
    cached_store_ver_ = 0;
  }
}

void ZanInvarSidebar::ForgetPin(const std::string& profile_id,
                                const std::string& pin_id,
                                bool confirmed_binding) {
  if (pin_id.empty()) {
    return;
  }
  if (!profile_id.empty()) {
    RetiredPinIds().insert({profile_id, pin_id});
  }
  auto rev_it = pending_revived_pins_.find({profile_id, pin_id});
  const bool was_reviving = rev_it != pending_revived_pins_.end();
  base::DictValue revive_snap;
  if (was_reviving) {
    revive_snap = std::move(rev_it->second.snap);
    pending_revived_pins_.erase(rev_it);
  }
  deferred_revive_pins_.erase({profile_id, pin_id});
  const bool verify_pending =
      pins_pending_verify_.contains({profile_id, pin_id});
  pin_sync_state_.erase({profile_id, pin_id});
  failed_auto_titles_.erase({profile_id, pin_id});
  const base::DictValue* pin =
      cached_favorites_profile_id_ == profile_id ? FindPin(pin_id) : nullptr;
  if (pin) {
    RecordForgottenPin(profile_id, pin_id, pin->Clone());
    cached_pins_.EraseIf([&](const base::Value& item) {
      const base::DictValue* dict = item.GetIfDict();
      const std::string* id = dict ? dict->FindString("id") : nullptr;
      return id && *id == pin_id;
    });
    SendPinRemoveGlobal(profile_id, pin_id, reinterpret_cast<uintptr_t>(this));
  } else if (was_reviving || verify_pending ||
             (confirmed_binding &&
              (cached_favorites_profile_id_ != profile_id ||
               !folders_loaded_for_profile_))) {
    if (was_reviving && !revive_snap.empty()) {
      RecordForgottenPin(profile_id, pin_id, std::move(revive_snap));
    }
    // Preserve delete intent for reviving pins or confirmed bindings closed
    // before the Profile store finishes loading.
    SendPinRemoveGlobal(profile_id, pin_id, reinterpret_cast<uintptr_t>(this));
  }
}

void ZanInvarSidebar::RevivePin(const std::string& profile_id,
                                const std::string& pin_id) {
  if (pin_id.empty() || cached_favorites_profile_id_ != profile_id ||
      !folders_loaded_for_profile_ || FindPin(pin_id) ||
      pending_revived_pins_.contains({profile_id, pin_id})) {
    return;
  }
  const auto gone = ForgottenPins().find({profile_id, pin_id});
  // (one with nothing kept went to another Profile with its Space)
  if (gone == ForgottenPins().end() || gone->second.empty()) {
    return;
  }
  PendingRemovedPins().erase({profile_id, pin_id});
  const uint64_t rgen = NextPinGen();
  base::DictValue snap = std::move(gone->second);
  EraseForgottenPin(profile_id, pin_id);
  pending_revived_pins_[{profile_id, pin_id}] =
      PinReviveState{rgen, 0, snap.Clone()};
  cached_pins_.Append(snap.Clone());
  base::ListValue insert_list;
  insert_list.Append(std::move(snap));
  base::DictValue op;
  op.Set("insert", std::move(insert_list));
  op.Set("requireLiveSpace", true);
  base::DictValue ops;
  ops.Set("pinnedTabs", std::move(op));
  base::DictValue revive_patch;
  revive_patch.Set("__ops", std::move(ops));
  ZanSharedStore::GetInstance()->WriteProfile(
      profile_id, std::move(revive_patch), reinterpret_cast<uintptr_t>(this),
      base::BindOnce(
          [](base::WeakPtr<ZanInvarSidebar> self, std::string pid,
             std::string id, uint64_t rgen, bool ok, uint64_t ver,
             std::string err, base::DictValue applied) {
            if (!self) {
              return;
            }
            auto it = self->pending_revived_pins_.find({pid, id});
            if (it == self->pending_revived_pins_.end() ||
                it->second.gen != rgen) {
              return;
            }
            auto list_has_id = [&](const char* key) {
              const base::ListValue* list = applied.FindList(key);
              if (!list) {
                return false;
              }
              for (const base::Value& item : *list) {
                if (const std::string* s = item.GetIfString(); s && *s == id) {
                  return true;
                }
              }
              return false;
            };
            auto existing_has_id = [&]() {
              const base::ListValue* list =
                  applied.FindList("__existing_pinnedTabs");
              if (!list) {
                return false;
              }
              for (const base::Value& item : *list) {
                const base::DictValue* dict = item.GetIfDict();
                const std::string* s = dict ? dict->FindString("id") : nullptr;
                if (s && *s == id) {
                  return true;
                }
              }
              return false;
            };
            const bool persisted =
                ok && (list_has_id("__inserted_pinnedTabs") ||
                       existing_has_id());
            if (!ok || !persisted) {
              self->pending_revived_pins_.erase(it);
              if (!ok) {
                LOG(WARNING) << "RevivePin failed: " << err;
              }
              if (self->cached_favorites_profile_id_ == pid) {
                self->cached_pins_.EraseIf([&](const base::Value& item) {
                  const base::DictValue* dict = item.GetIfDict();
                  const std::string* item_id =
                      dict ? dict->FindString("id") : nullptr;
                  return item_id && *item_id == id;
                });
                self->RefreshSharedStoreState();
                self->SchedulePinSync();
                self->ShowToastIfActive("Couldn't restore pinned tab");
              }
              return;
            }
            if (ver > 0) {
              it->second.min_store_ver = ver;
            } else {
              self->pending_revived_pins_.erase(it);
            }
            if (self->GetActiveProfileId() == pid &&
                self->cached_favorites_profile_id_ == pid) {
              self->RefreshSharedStoreState();
            }
          },
          weak_factory_.GetWeakPtr(), profile_id, pin_id, rgen));
}

// Brings this window's pinned tabs and the Profile's pins together: a pinned
// tab without one takes the pin of the same page and Space no tab here holds,
// or makes one, and what another window changed is taken over.
void ZanInvarSidebar::SyncPins() {
  pin_sync_scheduled_ = false;
  BrowserWindowInterface* browser = GetActiveBrowser();
  TabStripModel* model = browser ? browser->GetTabStripModel() : nullptr;
  const std::string pid = GetActiveProfileId();
  std::string err;
  if (!model || cached_favorites_profile_id_ != pid ||
      !folders_loaded_for_profile_ ||
      !ProfileStoreWritable(browser->GetProfile(), pid, &err)) {
    return;
  }
  std::set<std::string> held = HeldPins(model);
  std::set<std::string> seen;
  base::ListValue made;
  struct MadePinEntry {
    std::string pin_id;
    std::string url;
    std::string title;
    uint64_t gen;
  };
  std::vector<MadePinEntry> made_entries;
  std::vector<base::WeakPtr<content::WebContents>> let_go;
  for (int i = 0; i < model->count(); ++i) {
    content::WebContents* wc = model->GetWebContentsAt(i);
    const int tab_id = sessions::SessionTabHelper::IdForTab(wc).id();
    TabPlacement* pl = FindTabPlacement(pid, tab_id);
    if (!pl || IsEmptyPlaceholderTab(wc)) {
      continue;
    }
    const bool tab_is_pinned = model->IsTabPinned(i) && pl->essential_id.empty();
    const bool revive_pending =
        !pl->pin_id.empty() && pending_revived_pins_.contains({pid, pl->pin_id});
    const bool verify_pending =
        !pl->pin_id.empty() && pins_pending_verify_.contains({pid, pl->pin_id});
    const auto dit = !pl->pin_id.empty()
                         ? deferred_revive_pins_.find({pid, pl->pin_id})
                         : deferred_revive_pins_.end();
    const bool deferred_undo_tab =
        dit != deferred_revive_pins_.end() && dit->second.tab_id == tab_id;
    const bool retired_missing =
        !pl->pin_id.empty() && RetiredPinIds().contains({pid, pl->pin_id}) &&
        !FindPin(pl->pin_id) && !revive_pending && !verify_pending;
    if (!pl->pin_id.empty() &&
        (pl->pin_removed ||
         (!deferred_undo_tab &&
          (PendingRemovedPins().contains({pid, pl->pin_id}) ||
           retired_missing)))) {
      if (IsPinDeleteInFlight(pid, pl->pin_id) && !pl->pin_removed) {
        if (tab_is_pinned) {
          continue;
        }
      }
      pin_sync_state_.erase({pid, pl->pin_id});
      failed_auto_titles_.erase({pid, pl->pin_id});
      pl->pin_id.clear();
      pl->pin_removed = false;
      pl->pin_synced = false;
      pl->pin_space.clear();
      pl->pin_folder.clear();
      if (tab_is_pinned) {
        let_go.push_back(wc->GetWeakPtr());
      }
    } else if (!tab_is_pinned) {
      const bool confirmed = pl->pin_synced || !pl->pin_space.empty();
      pl->pin_removed = false;
      ForgetPin(pid, std::exchange(pl->pin_id, std::string()), confirmed);
    } else if ((revive_pending || deferred_undo_tab || verify_pending) &&
               seen.insert(pl->pin_id).second) {
      held.insert(pl->pin_id);
      continue;
    } else if (!pl->pinned_url.empty()) {
      const zan::PersistSpaceResult sp_res =
          ResolvePersistSpaceState(pid, pl->space_id);
      if (!pl->pin_id.empty() && !seen.insert(pl->pin_id).second) {
        pl->pin_id.clear();
      }
      if (pl->pin_id.empty() &&
          sp_res.status == zan::PersistSpaceStatus::kResolved) {
        pl->pin_synced = false;
        for (const base::Value& item : cached_pins_) {
          const base::DictValue& pin = item.GetDict();
          const std::string* id = pin.FindString("id");
          const std::string* url = pin.FindString("url");
          const std::string* space = pin.FindString("spaceId");
          const std::string* folder = pin.FindString("folderId");
          const std::string_view pin_folder =
              folder ? std::string_view(*folder) : std::string_view();
          if (id && !PendingRemovedPins().contains({pid, *id}) && url &&
              *url == pl->pinned_url && space && *space == sp_res.space_id &&
              pin_folder == pl->folder_id && held.insert(*id).second) {
            pl->pin_id = *id;
            break;
          }
        }
      }
      if (!pl->pin_id.empty()) {
        if (auto sync_it = pin_sync_state_.find({pid, pl->pin_id});
            sync_it != pin_sync_state_.end() && sync_it->second.creating) {
          sync_it->second.resync_after_create = true;
          seen.insert(pl->pin_id);
          held.insert(pl->pin_id);
          SaveTabPlacement(browser, wc,
                           {pl->space_id, pl->folder_id, pl->pinned_url,
                            pl->essential_id, pl->pin_id, pl->reset_from_url});
          continue;
        }
      }
      const std::string doc_title = ExplicitCommittedPageTitle(wc);
      const std::string committed_url = wc->GetLastCommittedURL().spec();
      const bool asleep = IsTabAsleep(wc);
      const bool loading = wc->ShouldShowLoadingUI();
      const bool normal_page = IsNormalCommittedPage(wc);
      const auto resolve_title = [&]() {
        return ResolvePinnedSavedTitle({
            .is_asleep = asleep,
            .is_loading = loading,
            .is_normal_page = normal_page,
            .pinned_url = pl->pinned_url,
            .committed_url = committed_url,
            .document_title = doc_title,
        });
      };
      const base::DictValue* pin =
          (!pl->pin_id.empty() && !PendingRemovedPins().contains({pid, pl->pin_id}))
              ? FindPin(pl->pin_id)
              : nullptr;
      if (!pin) {
        if (sp_res.status == zan::PersistSpaceStatus::kPending) {
          SaveTabPlacement(browser, wc,
                           {pl->space_id, pl->folder_id, pl->pinned_url,
                            pl->essential_id, pl->pin_id, pl->reset_from_url});
          continue;
        }
        const std::string persist_space(sp_res.space_id);
        // By page and Space, so windows opened together make one pin of it.
        if (pl->pin_id.empty()) {
          pl->pin_id = "pin-" + FavoriteIdForUrl(persist_space + " " +
                                                 pl->pinned_url);
          const auto existing_sync = pin_sync_state_.find({pid, pl->pin_id});
          if (FindPin(pl->pin_id) ||
              PendingRemovedPins().contains({pid, pl->pin_id}) ||
              RetiredPinIds().contains({pid, pl->pin_id}) ||
              (existing_sync != pin_sync_state_.end() &&
               existing_sync->second.creating)) {
            pl->pin_id = base::Uuid::GenerateRandomV4().AsLowercaseString();
          }
        }
        base::DictValue fresh;
        fresh.Set("id", pl->pin_id);
        fresh.Set("url", pl->pinned_url);
        fresh.Set("spaceId", persist_space);
        fresh.Set("folderId", pl->folder_id);
        const std::string saved_title(resolve_title());
        if (!saved_title.empty()) {
          fresh.Set("title", saved_title);
        }
        const uint64_t create_gen = ++next_pin_write_gen_;
        pin_sync_state_[{pid, pl->pin_id}].BeginCreate(create_gen, saved_title);
        made_entries.push_back(
            {pl->pin_id, pl->pinned_url, saved_title, create_gen});
        cached_pins_.Append(fresh.Clone());
        made.Append(std::move(fresh));
      } else {
        base::DictValue fields;
        const std::string* rec_sp = pin->FindString("spaceId");
        const std::string* rec_fld = pin->FindString("folderId");
        const std::string local_space =
            PersistSpaceIdForProfile(pid, pl->space_id);
        const PinLocationMerge loc_merged = MergePinLocation(
            pl->pin_synced, pl->pin_space, pl->pin_folder, local_space,
            pl->folder_id, rec_sp ? *rec_sp : std::string_view(),
            rec_fld ? *rec_fld : std::string_view());
        pl->space_id = std::string(loc_merged.space_id);
        pl->folder_id = std::string(loc_merged.folder_id);
        if (loc_merged.write_space) {
          fields.Set("spaceId", pl->space_id);
        }
        if (loc_merged.write_folder) {
          fields.Set("folderId", pl->folder_id);
        }
        if (const std::string* url = pin->FindString("url")) {
          if (*url != pl->pinned_url) {
            pl->pinned_url = *url;
            pin_sync_state_.erase({pid, pl->pin_id});
            failed_auto_titles_.erase({pid, pl->pin_id});
          }
        }
        const std::string_view saved_title = resolve_title();
        const std::string* existing_title = pin->FindString("title");
        const std::string_view stored_title =
            existing_title ? std::string_view(*existing_title)
                           : std::string_view();
        const auto tracker_it = pin_sync_state_.find({pid, pl->pin_id});
        const std::string_view confirmed_title =
            tracker_it != pin_sync_state_.end()
                ? std::string_view(tracker_it->second.confirmed_title)
                : std::string_view();
        const std::string_view pending_title =
            tracker_it != pin_sync_state_.end()
                ? std::string_view(tracker_it->second.pending_title)
                : std::string_view();
        const auto fail_it = failed_auto_titles_.find({pid, pl->pin_id});
        const std::string_view last_failed_title =
            fail_it != failed_auto_titles_.end()
                ? std::string_view(fail_it->second.first)
                : std::string_view();
        const uint64_t last_failed_ver =
            fail_it != failed_auto_titles_.end() ? fail_it->second.second : 0;
        const bool write_title = zan::DecideAutoTitleAttempt({
            .last_synced_title = confirmed_title,
            .pending_title = pending_title,
            .stored_title = stored_title,
            .candidate_title = saved_title,
            .last_failed_title = last_failed_title,
            .last_failed_store_ver = last_failed_ver,
            .current_store_ver = cached_store_ver_,
            .from_new_page_event = false,
        });
        std::string expected_title_url;
        std::string written_title;
        uint64_t title_write_gen = 0;
        if (write_title) {
          written_title = std::string(saved_title);
          expected_title_url = pl->pinned_url;
          title_write_gen = ++next_pin_write_gen_;
          pin_sync_state_[{pid, pl->pin_id}].BeginTitleWrite(title_write_gen,
                                                             written_title);
          fields.Set("title", written_title);
        } else if (!saved_title.empty() && saved_title == stored_title) {
          pin_sync_state_[{pid, pl->pin_id}].NoteObservedSyncedTitle(
              saved_title);
        }
        if (!fields.empty()) {
          ZanSharedStore::WriteCallback done = base::DoNothing();
          if (write_title) {
            done = base::BindOnce(
                [](base::WeakPtr<ZanInvarSidebar> self, std::string profile_id,
                   std::string pin_id, std::string expected_url,
                   std::string title, uint64_t gen, bool ok, uint64_t ver,
                   std::string /*err*/, base::DictValue applied) {
                  if (!self) {
                    return;
                  }
                  if (!ok) {
                    const uint64_t fail_ver =
                        ver > 0 ? ver : self->cached_store_ver_;
                    self->failed_auto_titles_[{profile_id, pin_id}] = {
                        title, fail_ver};
                  } else {
                    self->failed_auto_titles_.erase({profile_id, pin_id});
                  }
                  const base::DictValue* disk_pin = nullptr;
                  if (ok) {
                    if (const base::ListValue* pins =
                            applied.FindList("pinnedTabs")) {
                      for (const base::Value& item : *pins) {
                        const base::DictValue* dict = item.GetIfDict();
                        const std::string* id =
                            dict ? dict->FindString("id") : nullptr;
                        if (id && *id == pin_id) {
                          disk_pin = dict;
                          break;
                        }
                      }
                    }
                  }
                  const std::string* disk_url =
                      disk_pin ? disk_pin->FindString("url") : nullptr;
                  const std::string* disk_title =
                      disk_pin ? disk_pin->FindString("title") : nullptr;
                  const bool title_landed =
                      ok && disk_url && *disk_url == expected_url &&
                      disk_title && *disk_title == title;
                  base::DictValue* cached_pin =
                      self->FindCachedPinMutable(profile_id, pin_id);
                  const std::string* cached_url =
                      cached_pin ? cached_pin->FindString("url") : nullptr;
                  const bool same_url_now =
                      cached_url && *cached_url == expected_url;
                  auto it = self->pin_sync_state_.find({profile_id, pin_id});
                  if (it == self->pin_sync_state_.end()) {
                    return;
                  }
                  const PinTitleWriteFinish res = it->second.FinishTitleWrite(
                      gen, ok, title_landed, same_url_now, title);
                  if (res.adopt_title_in_cache && cached_pin) {
                    cached_pin->Set("title", title);
                  } else if (res.reconcile_from_disk && cached_pin &&
                             disk_pin) {
                    if (disk_url) {
                      cached_pin->Set("url", *disk_url);
                    }
                    if (disk_title) {
                      cached_pin->Set("title", *disk_title);
                    } else {
                      cached_pin->Remove("title");
                    }
                    if (!disk_url || *disk_url != expected_url) {
                      self->pin_sync_state_.erase(it);
                      self->SchedulePinSync();
                    }
                    self->ScheduleCoalescedSnapshot();
                  }
                },
                weak_factory_.GetWeakPtr(), pid, pl->pin_id, expected_title_url,
                written_title, title_write_gen);
          }
          if (fields.contains("spaceId") || fields.contains("folderId")) {
            ++pl->loc_edit_gen;
          }
          WritePin(pl->pin_id, std::move(fields), std::move(done),
                   expected_title_url, tab_id, pl->loc_edit_gen);
        }
      }
      seen.insert(pl->pin_id);
      held.insert(pl->pin_id);
      pl->AgreeWithPin();
    }
    SaveTabPlacement(browser, wc,
                     {pl->space_id, pl->folder_id, pl->pinned_url,
                      pl->essential_id, pl->pin_id, pl->reset_from_url});
  }
  if (!made.empty()) {
    base::DictValue op;
    op.Set("insert", std::move(made));
    base::DictValue ops;
    ops.Set("pinnedTabs", std::move(op));
    base::DictValue patch;
    patch.Set("__ops", std::move(ops));
    ZanSharedStore::GetInstance()->WriteProfile(
        pid, std::move(patch), reinterpret_cast<uintptr_t>(this),
        base::BindOnce(
            [](base::WeakPtr<ZanInvarSidebar> self, std::string profile_id,
               std::vector<MadePinEntry> entries, bool ok, uint64_t /*ver*/,
               std::string /*err*/, base::DictValue applied) {
              if (!self) {
                return;
              }
              std::set<std::string> inserted_ids;
              if (ok) {
                if (const base::ListValue* ins =
                        applied.FindList("__inserted_pinnedTabs")) {
                  for (const base::Value& v : *ins) {
                    if (const std::string* s = v.GetIfString()) {
                      inserted_ids.insert(*s);
                    }
                  }
                }
              }
              auto find_in_list = [&](const char* key, const std::string& id)
                  -> const base::DictValue* {
                const base::ListValue* list = applied.FindList(key);
                if (!list) {
                  return nullptr;
                }
                for (const base::Value& v : *list) {
                  const base::DictValue* d = v.GetIfDict();
                  const std::string* cur = d ? d->FindString("id") : nullptr;
                  if (cur && *cur == id) {
                    return d;
                  }
                }
                return nullptr;
              };
              bool need_resync = false;
              bool need_snapshot = false;
              for (const MadePinEntry& entry : entries) {
                auto it =
                    self->pin_sync_state_.find({profile_id, entry.pin_id});
                if (it == self->pin_sync_state_.end()) {
                  continue;
                }
                const bool inserted =
                    ok && inserted_ids.contains(entry.pin_id);
                const base::DictValue* disk_pin = nullptr;
                if (ok) {
                  disk_pin =
                      find_in_list("__existing_pinnedTabs", entry.pin_id);
                  if (!disk_pin) {
                    disk_pin = find_in_list("pinnedTabs", entry.pin_id);
                  }
                }
                const std::string* disk_url =
                    disk_pin ? disk_pin->FindString("url") : nullptr;
                const std::string* disk_title =
                    disk_pin ? disk_pin->FindString("title") : nullptr;
                const bool existing_matches_initial =
                    disk_url && *disk_url == entry.url &&
                    ((entry.title.empty() &&
                      (!disk_title || disk_title->empty())) ||
                     (!entry.title.empty() && disk_title &&
                      *disk_title == entry.title));
                const PinCreateFinish res = it->second.FinishCreate(
                    entry.gen, ok, inserted, entry.title,
                    existing_matches_initial);
                if (res.remove_cached_pin) {
                  if (self->cached_favorites_profile_id_ == profile_id) {
                    self->cached_pins_.EraseIf([&](const base::Value& item) {
                      const base::DictValue* d = item.GetIfDict();
                      const std::string* id =
                          d ? d->FindString("id") : nullptr;
                      return id && *id == entry.pin_id;
                    });
                  }
                  if (it->second.title_gen == entry.gen) {
                    self->pin_sync_state_.erase(it);
                  }
                } else if (inserted && disk_pin &&
                           self->cached_favorites_profile_id_ == profile_id &&
                           !self->FindCachedPinMutable(profile_id,
                                                       entry.pin_id) &&
                           !PendingRemovedPins().contains(
                               {profile_id, entry.pin_id})) {
                  self->cached_pins_.Append(disk_pin->Clone());
                } else if (res.reconcile_existing && disk_pin &&
                           self->cached_favorites_profile_id_ == profile_id &&
                           !PendingRemovedPins().contains(
                               {profile_id, entry.pin_id})) {
                  if (base::DictValue* cached = self->FindCachedPinMutable(
                          profile_id, entry.pin_id)) {
                    *cached = disk_pin->Clone();
                  } else {
                    self->cached_pins_.Append(disk_pin->Clone());
                  }
                  need_snapshot = true;
                }
                if (res.schedule_resync) {
                  need_resync = true;
                }
              }
              if (need_resync) {
                self->SchedulePinSync();
              }
              if (need_snapshot) {
                self->ScheduleCoalescedSnapshot();
              }
            },
            weak_factory_.GetWeakPtr(), pid, std::move(made_entries)));
  }
  // Closed or unpinned in another window: a page open here stays, unpinned.
  auto self = weak_factory_.GetWeakPtr();
  auto live = browser->GetWeakPtr();
  for (const auto& wc : let_go) {
    const int index = wc ? model->GetIndexOfWebContents(wc.get())
                         : TabStripModel::kNoTab;
    if (index == TabStripModel::kNoTab) {
      continue;
    }
    if (IsTabAsleep(wc.get())) {
      ++suppress_close_tab_undo_depth_;
      model->CloseWebContentsAt(index, TabCloseTypes::CLOSE_NONE);
      if (self) {
        --suppress_close_tab_undo_depth_;
      }
    } else {
      model->SetTabPinned(index, false);
    }
    if (!self || !live) {
      return;
    }
  }
  ScheduleCoalescedSnapshot();
}

void ZanInvarSidebar::KeepPinCurrent(tabs::TabInterface* tab) {
  if (!observed_model_ || !tab->IsPinned()) {
    return;
  }
  content::WebContents* wc = tab->GetContents();
  if (!wc) {
    return;
  }
  const std::string pid = GetActiveProfileId();
  const auto* placement =
      FindTabPlacement(pid, sessions::SessionTabHelper::IdForTab(wc).id());
  if (!placement || placement->pinned_url.empty()) {
    SyncPinnedUrlForTab(observed_model_, observed_model_->GetIndexOfTab(tab));
    return;
  }
  if (!placement->pin_id.empty()) {
    if (auto sync_it = pin_sync_state_.find({pid, placement->pin_id});
        sync_it != pin_sync_state_.end() && sync_it->second.creating) {
      sync_it->second.resync_after_create = true;
      return;
    }
  }
  if (const auto* pin = FindPin(placement->pin_id)) {
    const std::string* existing = pin->FindString("title");
    const std::string_view stored =
        existing ? std::string_view(*existing) : std::string_view();
    const std::string doc_title = ExplicitCommittedPageTitle(wc);
    const std::string committed_url = wc->GetLastCommittedURL().spec();
    const std::string_view candidate = ResolvePinnedSavedTitle({
        .is_asleep = IsTabAsleep(wc),
        .is_loading = wc->ShouldShowLoadingUI(),
        .is_normal_page = IsNormalCommittedPage(wc),
        .pinned_url = placement->pinned_url,
        .committed_url = committed_url,
        .document_title = doc_title,
    });
    const auto tracker_it = pin_sync_state_.find({pid, placement->pin_id});
    const std::string_view confirmed =
        tracker_it != pin_sync_state_.end()
            ? std::string_view(tracker_it->second.confirmed_title)
            : std::string_view();
    const std::string_view pending =
        tracker_it != pin_sync_state_.end()
            ? std::string_view(tracker_it->second.pending_title)
            : std::string_view();
    const bool should_write = ShouldWritePinnedSavedTitle(
        confirmed, pending, stored, candidate);
    if (should_write) {
      failed_auto_titles_.erase({pid, placement->pin_id});
      SchedulePinSync();
    }
  } else if (placement->essential_id.empty() &&
             cached_favorites_profile_id_ == pid &&
             folders_loaded_for_profile_) {
    // Initial pin creation may have failed on a transient disk error; retry on
    // the next real tab event now that no create is in flight.
    SchedulePinSync();
  }
}

void ZanInvarSidebar::TellPinnedRow(const std::string& profile_id,
                                    int tab_id,
                                    content::WebContents* wc,
                                    bool active,
                                    base::DictValue& entry) const {
  const bool asleep = IsTabAsleep(wc);
  if (!active && asleep) {
    entry.Set("discarded", true);
  }
  const auto profile = tab_placements_by_profile_.find(profile_id);
  if (profile == tab_placements_by_profile_.end()) {
    return;
  }
  const auto it = profile->second.find(tab_id);
  if (it == profile->second.end() || it->second.pinned_url.empty()) {
    return;
  }
  const TabPlacement& placement = it->second;
  const auto* drm_helper = wc ? ZanDrmTabHelper::FromWebContents(wc) : nullptr;
  const bool in_drm_container =
      drm_helper && drm_helper->snapshot().in_container;
  const std::string_view drm_url =
      in_drm_container ? std::string_view(drm_helper->snapshot().url)
                       : std::string_view();
  const std::string_view drm_title =
      in_drm_container ? std::string_view(drm_helper->snapshot().title)
                       : std::string_view();
  const std::string wc_url = wc->GetVisibleURL().spec();
  const std::string wc_title = base::UTF16ToUTF8(wc->GetTitle());
  const DrmPinnedPageSource page_src = ResolveDrmPinnedPageSource(
      in_drm_container, drm_url, drm_title, wc_url, wc_title);
  const std::string url(page_src.url);
  // (asleep and to wake at its pin, the row already is the pin's)
  const bool to_pin = placement.reset_from_url == url;
  if (to_pin) {
    entry.Set("url", placement.pinned_url);
  }
  if (const base::DictValue* pin =
          placement.pin_removed ? nullptr : FindPin(placement.pin_id)) {
    const std::string* name = pin->FindString("name");
    const std::string* title = pin->FindString("title");
    const bool has_live_page_title =
        !asleep && !to_pin &&
        (in_drm_container
             ? page_src.has_container_title
             : (!ExplicitCommittedPageTitle(wc).empty() &&
                wc->GetLastCommittedURL().spec() == placement.pinned_url));
    entry.Set("title", std::string(PinnedRowTitle(
                           name ? *name : std::string_view(),
                           title ? *title : std::string_view(), page_src.title,
                           to_pin || url == placement.pinned_url,
                           has_live_page_title)));
    if (const int row = PinRowId(profile_id, placement.pin_id);
        held_back_rows_.contains(row)) {
      entry.Set("rowKey", row);
    }
  }
}

void ZanInvarSidebar::AppendHeldBackPins(TabStripModel* model,
                                         base::ListValue& tabs) const {
  const std::set<std::string> held = HeldPins(model);
  std::set<std::string> folders;
  for (const base::Value& item : cached_folders_) {
    const base::DictValue* folder = item.GetIfDict();
    if (const std::string* id = folder ? folder->FindString("id") : nullptr) {
      folders.insert(*id);
    }
  }
  for (const base::Value& item : cached_pins_) {
    const base::DictValue* pin = item.GetIfDict();
    const std::string* id = pin ? pin->FindString("id") : nullptr;
    const std::string* url = pin ? pin->FindString("url") : nullptr;
    if (!id || !url || held.contains(*id)) {
      continue;
    }
    const int row = PinRowId(GetActiveProfileId(), *id);
    held_back_rows_.insert(row);
    const std::string* name = pin->FindString("name");
    const std::string* title = pin->FindString("title");
    const std::string* space = pin->FindString("spaceId");
    const std::string* folder = pin->FindString("folderId");
    base::DictValue entry;
    entry.Set("id", row);
    entry.Set("rowKey", row);
    entry.Set("title", std::string(PinnedRowTitle(
                           name ? *name : std::string_view(),
                           title ? *title : std::string_view(), *url, true)));
    entry.Set("url", *url);
    entry.Set("pinnedUrl", *url);
    entry.Set("pinned", true);
    entry.Set("discarded", true);
    entry.Set("spaceId", space ? *space : std::string());
    if (folder && folders.contains(*folder)) {
      entry.Set("folderId", *folder);
    }
    tabs.Append(std::move(entry));
  }
}

// The tab of the pin told as `row_id`, made now, asleep, or the one it already
// became; `row_id` itself when it is no such row. Those above it come with it,
// so the rows keep their order.
int ZanInvarSidebar::OpenHeldBackPin(BrowserWindowInterface* browser,
                                     int row_id) {
  TabStripModel* model = browser->GetTabStripModel();
  const auto field = [](const base::Value& item, const char* key) {
    const std::string* value = item.GetDict().FindString(key);
    return value ? *value : std::string();
  };
  const std::string pid = GetActiveProfileId();
  const std::set<std::string> held = HeldPins(model);
  const base::ListValue pins = cached_pins_.Clone();
  const auto target = std::ranges::find_if(pins, [&](const base::Value& pin) {
    const std::string id = field(pin, "id");
    return held_back_rows_.contains(row_id) && !held.contains(id) &&
           !PendingRemovedPins().contains({pid, id}) &&
           PinRowId(pid, id) == row_id;
  });
  if (target == pins.end()) {
    const auto opened = opened_pin_rows_.find(row_id);
    return opened == opened_pin_rows_.end() ? row_id : opened->second;
  }
  auto self = weak_factory_.GetWeakPtr();
  auto live = browser->GetWeakPtr();
  const bool was_suppressed =
      std::exchange(suppress_background_tab_toast_, true);
  for (auto pin = pins.begin(); pin != target + 1; ++pin) {
    if (PendingRemovedPins().contains({pid, field(*pin, "id")}) ||
        held.contains(field(*pin, "id")) ||
        field(*pin, "spaceId") != field(*target, "spaceId") ||
        field(*pin, "folderId") != field(*target, "folderId")) {
      continue;
    }
    content::WebContents* wc =
        AddAsleepTab(browser, field(*pin, "url"), field(*pin, "title"),
                     /*pinned=*/true,
                     {.space_id = field(*pin, "spaceId"),
                      .folder_id = field(*pin, "folderId"),
                      .pinned_url = field(*pin, "url"),
                      .pin_id = field(*pin, "id")});
    if (!self) {
      return row_id;
    }
    if (!live) {
      break;
    }
    if (wc) {
      const int id = sessions::SessionTabHelper::IdForTab(wc).id();
      opened_pin_rows_[PinRowId(pid, field(*pin, "id"))] = id;
      // (what moves it from its record's place now is this window's, to write)
      if (auto* placement = FindTabPlacement(pid, id)) {
        placement->pin_synced = true;
        placement->pin_space = field(*pin, "spaceId");
        placement->pin_folder = field(*pin, "folderId");
      }
    }
  }
  suppress_background_tab_toast_ = was_suppressed;
  const auto opened = opened_pin_rows_.find(row_id);
  return opened == opened_pin_rows_.end() ? row_id : opened->second;
}

void ZanInvarSidebar::OpenHeldBackPins(BrowserWindowInterface* browser,
                                       const std::string& method,
                                       base::DictValue& params) {
  // (a row being carried keeps its id, or its drag is lost: only let go;
  // download commands carry download item IDs, not tab IDs)
  const std::string* phase = params.FindString("phase");
  if (held_back_rows_.empty() || method.starts_with("popup") ||
      method == "openDownloadItem" || method == "showDownloadInFolder" ||
      method == "startDownloadFileDrag" ||
      method == "cancelDownload" || method == "pauseDownload" ||
      method == "resumeDownload" || method == "keepDownload" ||
      method == "discardDownload" ||
      (method == "tabDragUpdate" && (!phase || *phase != "drop"))) {
    return;
  }
  auto self = weak_factory_.GetWeakPtr();
  auto live = browser->GetWeakPtr();
  const auto open = [&](base::Value& value) {
    if (self && live && value.is_int() &&
        self->held_back_rows_.contains(value.GetInt())) {
      value = base::Value(self->OpenHeldBackPin(browser, value.GetInt()));
    }
  };
  // (every name a tab goes by in what the UI asks for)
  for (const char* key : {"afterId", "beforeId", "id", "ids", "sourceId",
                          "tabId", "targetId"}) {
    base::Value* value = params.Find(key);
    if (base::ListValue* list = value ? value->GetIfList() : nullptr) {
      std::ranges::for_each(*list, open);
    } else if (value) {
      open(*value);
    }
  }
}

std::string NormalizePinComparableUrl(std::string_view raw) {
  if (raw.empty()) {
    return std::string();
  }
  const GURL parsed(raw);
  return parsed.is_valid() ? parsed.spec() : std::string(raw);
}

ZanInvarSidebar::OpenPinnedResult ZanInvarSidebar::OpenPinnedTabInPlace(
    BrowserWindowInterface* active_browser,
    TabStripModel* model,
    const std::string& target_spec,
    const base::DictValue& params) {
  auto self = weak_factory_.GetWeakPtr();
  auto live = active_browser->GetWeakPtr();

  const std::string* req_folder_ptr = params.FindString("folderId");
  const std::string req_folder =
      req_folder_ptr ? *req_folder_ptr : std::string();
  const std::string* req_space_ptr = params.FindString("spaceId");
  std::string space_id = req_space_ptr ? *req_space_ptr : std::string();
  std::string folder_id;
  if (!req_folder.empty()) {
    for (const base::Value& item : cached_folders_) {
      const base::DictValue* fl = item.GetIfDict();
      const std::string* fid = fl ? fl->FindString("id") : nullptr;
      if (fid && *fid == req_folder) {
        folder_id = *fid;
        if (const std::string* fspace = fl->FindString("spaceId");
            fspace && !fspace->empty()) {
          space_id = *fspace;
        }
        break;
      }
    }
    if (folder_id.empty()) {
      space_id = EffectiveSpaceId(nullptr);
    }
  }
  if (space_id.empty()) {
    space_id = EffectiveSpaceId(nullptr);
  }

  const std::string pid = GetActiveProfileId();
  const std::string persist_space = PersistSpaceIdForProfile(pid, space_id);
  const std::string target_norm = NormalizePinComparableUrl(target_spec);
  for (int i = 0; i < model->count(); ++i) {
    if (!model->IsTabPinned(i)) {
      continue;
    }
    content::WebContents* wc = model->GetWebContentsAt(i);
    if (!wc || IsEmptyPlaceholderTab(wc)) {
      continue;
    }
    const int tid = sessions::SessionTabHelper::IdForTab(wc).id();
    const TabPlacement* pl = FindTabPlacement(pid, tid);
    if (!pl || !pl->essential_id.empty() || pl->pin_removed ||
        (!pl->pin_id.empty() && PendingRemovedPins().contains({pid, pl->pin_id}))) {
      continue;
    }
    if (PersistSpaceIdForProfile(pid, pl->space_id) == persist_space &&
        pl->folder_id == folder_id &&
        (NormalizePinComparableUrl(pl->pinned_url) == target_norm ||
         NormalizePinComparableUrl(wc->GetVisibleURL().spec()) ==
             target_norm)) {
      model->ActivateTabAt(i);
      if (!self) {
        return OpenPinnedResult::kDetached;
      }
      self->PushSnapshot();
      if (!self) {
        return OpenPinnedResult::kDetached;
      }
      return OpenPinnedResult::kOpened;
    }
  }

  const std::set<std::string> held = HeldPins(model);
  for (const base::Value& item : cached_pins_) {
    const base::DictValue* pin = item.GetIfDict();
    const std::string* pin_id = pin ? pin->FindString("id") : nullptr;
    const std::string* pin_url = pin ? pin->FindString("url") : nullptr;
    if (!pin_id || !pin_url || held.contains(*pin_id) ||
        PendingRemovedPins().contains({pid, *pin_id}) ||
        NormalizePinComparableUrl(*pin_url) != target_norm) {
      continue;
    }
    const std::string* pspace = pin->FindString("spaceId");
    const std::string* pfolder = pin->FindString("folderId");
    const std::string pin_space = pspace ? *pspace : std::string();
    const std::string pin_folder = pfolder ? *pfolder : std::string();
    if (pin_space == persist_space && pin_folder == folder_id) {
      const int row_id = PinRowId(pid, *pin_id);
      if (held_back_rows_.contains(row_id)) {
        const int opened_tid = OpenHeldBackPin(active_browser, row_id);
        if (!self) {
          return OpenPinnedResult::kDetached;
        }
        if (!live) {
          return OpenPinnedResult::kFailed;
        }
        auto idx = FindTabIndexById(model, opened_tid);
        if (!idx) {
          return OpenPinnedResult::kFailed;
        }
        model->ActivateTabAt(*idx);
        if (!self) {
          return OpenPinnedResult::kDetached;
        }
        self->PushSnapshot();
        if (!self) {
          return OpenPinnedResult::kDetached;
        }
        return OpenPinnedResult::kOpened;
      }
    }
  }

  content::WebContents* wc = chrome::AddAndReturnTabAt(
      active_browser, GURL(target_spec), model->IndexOfFirstNonPinnedTab(),
      /*foreground=*/true);
  if (!self) {
    return OpenPinnedResult::kDetached;
  }
  if (!live || !wc) {
    return OpenPinnedResult::kFailed;
  }
  auto wc_weak = wc->GetWeakPtr();
  const int tid = sessions::SessionTabHelper::IdForTab(wc).id();
  const int new_idx = model->GetIndexOfWebContents(wc);
  if (tid <= 0 || new_idx == TabStripModel::kNoTab) {
    return OpenPinnedResult::kFailed;
  }
  TabPlacement& pl = tab_placements_by_profile_[pid][tid];
  pl.space_id = space_id;
  pl.folder_id = folder_id;
  pl.pinned_url = target_norm;
  pl.reset_from_url.clear();
  if (pl.pin_id.empty()) {
    const zan::PersistSpaceResult open_sp =
        ResolvePersistSpaceState(pid, space_id);
    if (open_sp.status == zan::PersistSpaceStatus::kResolved &&
        cached_favorites_profile_id_ == pid && folders_loaded_for_profile_) {
      const std::string key =
          folder_id.empty()
              ? (std::string(open_sp.space_id) + " " + target_norm)
              : (std::string(open_sp.space_id) + " " + folder_id + " " +
                 target_norm);
      pl.pin_id = "pin-" + FavoriteIdForUrl(key);
      if (FindPin(pl.pin_id) ||
          PendingRemovedPins().contains({pid, pl.pin_id}) ||
          RetiredPinIds().contains({pid, pl.pin_id})) {
        pl.pin_id = base::Uuid::GenerateRandomV4().AsLowercaseString();
      }
    }
  }
  pl.AgreeWithPin();
  model->SetTabPinned(new_idx, true);
  if (!self) {
    return OpenPinnedResult::kDetached;
  }
  if (!live || !wc_weak) {
    return OpenPinnedResult::kFailed;
  }
  self->SaveSessionTab(wc_weak.get());
  self->PushSnapshot();
  if (!self) {
    return OpenPinnedResult::kDetached;
  }
  return OpenPinnedResult::kOpened;
}

void ZanInvarSidebar::HandlePinEdit(TabStripModel* model,
                                    const std::string& method,
                                    const base::DictValue& params,
                                    int32_t reply_surface_id,
                                    uint64_t req_id) {
  const std::string active_pid = GetActiveProfileId();
  const auto id = params.FindInt("id");
  const auto index = id ? FindTabIndexById(model, *id) : std::nullopt;
  TabPlacement* placement =
      index ? FindTabPlacement(active_pid, *id) : nullptr;
  if (!placement || !model->IsTabPinned(*index) || placement->pin_removed ||
      placement->pin_id.empty() ||
      PendingRemovedPins().contains({active_pid, placement->pin_id}) ||
      !FindPin(placement->pin_id)) {
    Reply(reply_surface_id, req_id, false, base::Value("tab_not_pinned"));
    return;
  }
  const std::string pin_id = placement->pin_id;
  bool replaced_pin = false;
  std::string replaced_title;
  uint64_t replace_write_gen = 0;
  base::DictValue fields;
  if (method == "renamePinnedTab") {
    // (an empty name gives the row back its page's title)
    const std::string* name = params.FindString("name");
    std::string kept = name ? *name : std::string();
    base::TrimWhitespaceASCII(kept, base::TRIM_ALL, &kept);
    if (kept.size() > 512) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_name"));
      return;
    }
    fields.Set("name", kept);
  } else {
    content::WebContents* wc = model->GetWebContentsAt(*index);
    const std::string url(
        NormalizePinnedTabUrl(wc->GetLastCommittedURL().spec()));
    if (url.empty() || url == placement->pinned_url ||
        !placement->reset_from_url.empty()) {
      Reply(reply_surface_id, req_id, false, base::Value("nothing_to_replace"));
      return;
    }
    const std::string doc_title = ExplicitCommittedPageTitle(wc);
    const std::string committed_url = wc->GetLastCommittedURL().spec();
    replaced_title = std::string(ResolvePinnedSavedTitle({
        .is_asleep = IsTabAsleep(wc),
        .is_loading = wc->ShouldShowLoadingUI(),
        .is_normal_page = IsNormalCommittedPage(wc),
        .pinned_url = url,
        .committed_url = committed_url,
        .document_title = doc_title,
    }));
    placement->pinned_url = url;
    replace_write_gen = ++next_pin_write_gen_;
    pin_sync_state_[{active_pid, pin_id}].BeginReplace(replace_write_gen,
                                                       replaced_title);
    replaced_pin = true;
    fields.Set("url", url);
    fields.Set("title", replaced_title);
    SaveSessionTab(wc);
  }
  WritePin(pin_id, std::move(fields),
           base::BindOnce(
               [](base::WeakPtr<ZanInvarSidebar> self, int32_t sid,
                  uint64_t gen, uint64_t rid, std::string profile_id,
                  std::string pid_pin, bool replaced, std::string title,
                  uint64_t title_gen, bool ok, uint64_t /*ver*/,
                  std::string err, base::DictValue /*applied*/) {
                 if (!self) {
                   return;
                 }
                 if (replaced) {
                   if (auto it =
                           self->pin_sync_state_.find({profile_id, pid_pin});
                       it != self->pin_sync_state_.end()) {
                     it->second.FinishReplace(title_gen, ok, title);
                   }
                 }
                 self->ReplyForMount(sid, gen, rid, ok,
                                     ok ? base::Value(true)
                                        : base::Value(std::move(err)));
               },
               weak_factory_.GetWeakPtr(), reply_surface_id, mount_gen_, req_id,
               active_pid, pin_id, replaced_pin, std::move(replaced_title),
               replace_write_gen));
  PushSnapshot();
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
    tab_placements_by_profile_[profile_id][id] = TabPlacement{
        std::move(saved->space_id), std::move(saved->folder_id),
        std::move(saved->pinned_url), std::move(saved->essential_id),
        std::move(saved->reset_from_url), std::move(saved->pin_id)};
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
  SaveTabPlacement(browser, tab,
                   {placement.space_id, placement.folder_id,
                    placement.pinned_url, placement.essential_id,
                    placement.pin_id, placement.reset_from_url});
  SchedulePinSync();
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
    base::WeakPtr<ZanInvarSidebar> self = weak_factory_.GetWeakPtr();
    ImportSessionPlacements();
    SyncPinnedUrlsForActiveModel();
    if (!self) {
      return;
    }
    RefreshSharedStoreState();
    SyncAllOpenTabFavicons();
    PushSnapshot();
  }
}

void ZanInvarSidebar::OnSharedStoreRead(uint64_t seq,
                                        uint64_t atc_epoch,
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

  const bool spaces_became_loaded = !spaces_loaded_;
  if (global_status == "ok" || global_status == "not_found") {
    spaces_loaded_ = true;
    const base::DictValue* global = state.FindDict("global");
    if (global) {
      if (const base::ListValue* spaces = global->FindList("spaces")) cached_spaces_ = spaces->Clone();
      else cached_spaces_.clear();
      if (const base::ListValue* atc_rules = global->FindList("atcRules")) cached_atc_rules_ = atc_rules->Clone();
      else cached_atc_rules_.clear();
    }
    UpdateAtcCacheFromGlobalRead(atc_epoch, global_status, global);
  }
  base::ListValue previous_folders;
  // Only apply per-Profile collections if this read still matches the active
  // Profile so switching Profiles never flashes stale items from the old Profile.
  if (profile_id == GetActiveProfileId()) {
    if (cached_favorites_profile_id_ == profile_id) {
      previous_folders = std::move(cached_folders_);
    }
    cached_favorites_profile_id_ = profile_id;
    folders_loaded_for_profile_ =
        (profile_status == "ok" || profile_status == "not_found");
    const base::DictValue* own = state.FindDict("profile");
    cached_arc_card_dismissed_ =
        own && own->FindBool("arcImportCardDismissed").value_or(false);
    if (BrowserWindowInterface* active = GetActiveBrowser()) {
      if (ZanSyncCoordinator* sync =
              ZanSyncCoordinator::ForProfile(active->GetProfile())) {
        sync->OnProfileStoreDictLoaded(
            own, profile_status == "ok" || profile_status == "not_found");
      }
    }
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
      const uint64_t read_ver =
          static_cast<uint64_t>(state.FindDouble("version").value_or(0.0));
      cached_store_ver_ = read_ver;
      if (const base::ListValue* pins = prof->FindList("pinnedTabs")) {
        // (one let go of here may still be in what was read before its write)
        cached_pins_ = pins->Clone();
        cached_pins_.EraseIf([&](const base::Value& item) {
          const base::DictValue* pin = item.GetIfDict();
          const std::string* id = pin ? pin->FindString("id") : nullptr;
          return !id || IsPinSuppressedAtVersion(profile_id, *id, read_ver);
        });
      } else {
        cached_pins_.clear();
      }
      for (auto it = PendingRemovedPins().begin();
           it != PendingRemovedPins().end();) {
        if (it->first.first == profile_id && it->second.min_store_ver > 0 &&
            read_ver >= it->second.min_store_ver) {
          it = PendingRemovedPins().erase(it);
        } else {
          ++it;
        }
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
      cached_pins_.clear();
      cached_tab_meta_by_url_.clear();
      cached_store_ver_ =
          static_cast<uint64_t>(state.FindDouble("version").value_or(0.0));
    }
    if (folders_loaded_for_profile_) {
      bool revive_settled = false;
      for (auto it = pending_revived_pins_.begin();
           it != pending_revived_pins_.end();) {
        if (it->first.first == profile_id && it->second.min_store_ver > 0 &&
            cached_store_ver_ >= it->second.min_store_ver) {
          it = pending_revived_pins_.erase(it);
          revive_settled = true;
        } else {
          ++it;
        }
      }
      bool verify_settled = false;
      for (auto it = pins_pending_verify_.begin();
           it != pins_pending_verify_.end();) {
        if (it->first == profile_id) {
          it = pins_pending_verify_.erase(it);
          verify_settled = true;
        } else {
          ++it;
        }
      }
      std::vector<std::pair<std::string, DeferredReviveEntry>> deferred_entries;
      for (auto it = deferred_revive_pins_.begin();
           it != deferred_revive_pins_.end();) {
        if (it->first.first == profile_id) {
          if (IsPinDeleteInFlight(profile_id, it->first.second)) {
            ++it;
            continue;
          }
          deferred_entries.emplace_back(it->first.second, it->second);
          it = deferred_revive_pins_.erase(it);
        } else {
          ++it;
        }
      }
      if (!deferred_entries.empty()) {
        BrowserWindowInterface* b = GetActiveBrowser();
        TabStripModel* m = b ? b->GetTabStripModel() : nullptr;
        for (const auto& [pin_id, entry] : deferred_entries) {
          const auto idx =
              m ? FindTabIndexById(m, entry.tab_id) : std::nullopt;
          const TabPlacement* pl = FindTabPlacement(profile_id, entry.tab_id);
          if (idx && m->IsTabPinned(*idx) && pl && pl->pin_id == pin_id &&
              !pl->pin_removed && pl->essential_id.empty()) {
            RevivePin(profile_id, pin_id);
          }
        }
      }
      if (revive_settled || verify_settled) {
        SchedulePinSync();
      }
    }
    {
      std::set<std::string> live_pin_ids;
      for (const base::Value& item : cached_pins_) {
        const base::DictValue* pin = item.GetIfDict();
        if (const std::string* id = pin ? pin->FindString("id") : nullptr;
            id && !id->empty()) {
          live_pin_ids.insert(*id);
          EraseForgottenPin(profile_id, *id);
        }
      }
      for (auto it = pin_sync_state_.begin(); it != pin_sync_state_.end();) {
        if (it->first.first == profile_id && !it->second.creating &&
            !live_pin_ids.contains(it->first.second)) {
          it = pin_sync_state_.erase(it);
        } else {
          ++it;
        }
      }
    }
    BrowserWindowInterface* shown = GetActiveBrowser();
    if (auto* live =
            ZanLiveFolders::Get(shown ? shown->GetProfile() : nullptr)) {
      live->Sync(cached_folders_);
    }

    GlobalProfileMigrationGate().OnStoreRead(profile_id, global_status,
                                             profile_status);

    if (profile_status == "ok" ||
        GlobalProfileMigrationGate().IsWritable(profile_id)) {
      PruneOrphanEssentialBindings(profile_id);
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
    if (spaces_became_loaded) {
      if (auto p_it = tab_placements_by_profile_.find(profile_id);
          p_it != tab_placements_by_profile_.end()) {
        for (const auto& [tid, pl] : p_it->second) {
          if (!pl.pinned_url.empty() && pl.pin_id.empty() &&
              pl.essential_id.empty()) {
            SchedulePinSync();
            break;
          }
        }
      }
    }
  }
  if (profile_id == GetActiveProfileId()) {
    PrefetchStoredFavicons(&previous_folders);
  }
  PushSnapshot();
}

void ZanInvarSidebar::OnCopyCurrentUrlFinished(int32_t reply_surface_id,
                                               uint64_t expected_mount_gen,
                                               uint64_t req_id,
                                               bool copied) {
  ReplyForMount(reply_surface_id, expected_mount_gen, req_id, copied,
                base::Value(copied));
}

void ZanInvarSidebar::CancelPendingArchive(int tab_id) {
  auto it = pending_archives_.find(tab_id);
  if (it == pending_archives_.end()) {
    return;
  }
  PendingArchive pending = std::move(it->second);
  pending_archives_.erase(it);
  PrunePendingModelObserver(pending.source_model);
  if (pending.clear_today_batch_id != 0) {
    OnClearTodayTabSettled(pending.clear_today_batch_id, /*closed=*/false);
  }
  // User cancelled beforeunload: never write a ghost archive record, and clear
  // pending entry so a later unrelated close will not archive it either.
  ReplyForMount(pending.reply_surface_id, pending.mount_gen, pending.req_id,
                false, base::Value("tab_close_cancelled"));
}

void ZanInvarSidebar::EnsurePendingModelObserved(TabStripModel* model) {
  if (!model || pending_model_observers_.contains(model)) {
    return;
  }
  pending_model_observers_[model] =
      std::make_unique<PendingModelObserver>(model, this);
}

void ZanInvarSidebar::PrunePendingModelObserver(TabStripModel* model) {
  if (!model) {
    return;
  }
  for (const auto& [tid, pending] : pending_archives_) {
    if (pending.source_model == model) {
      return;
    }
  }
  pending_model_observers_.erase(model);
}

void ZanInvarSidebar::ClearPendingArchivesForModel(
    TabStripModel* tab_strip_model) {
  if (!tab_strip_model) {
    return;
  }
  for (auto it = pending_archives_.begin(); it != pending_archives_.end();) {
    if (it->second.source_model == tab_strip_model) {
      it->second.observer.reset();
      it = pending_archives_.erase(it);
    } else {
      ++it;
    }
  }
  for (auto it = clear_today_batches_.begin();
       it != clear_today_batches_.end();) {
    if (it->second.source_model == tab_strip_model) {
      it = clear_today_batches_.erase(it);
    } else {
      ++it;
    }
  }
  pending_model_observers_.erase(tab_strip_model);
}

void ZanInvarSidebar::CommitPendingArchive(int tab_id, bool transferred) {
  auto it = pending_archives_.find(tab_id);
  if (it == pending_archives_.end()) {
    return;
  }
  PendingArchive pending = std::move(it->second);
  pending_archives_.erase(it);
  pending.observer.reset();
  PrunePendingModelObserver(pending.source_model);
  if (pending.clear_today_batch_id != 0) {
    OnClearTodayTabSettled(pending.clear_today_batch_id,
                           /*closed=*/!transferred);
  }
  if (transferred) {
    // Tab was transferred live to another window (e.g. MoveTabsToExistingWindow
    // during surviving-member rescue), NOT closed: never write a ghost archive.
    ReplyForMount(pending.reply_surface_id, pending.mount_gen, pending.req_id,
                  false, base::Value("tab_close_cancelled"));
    return;
  }
  if (IsProfileDeletionCommitted(pending.profile_id, pending.profile_path)) {
    ReplyForMount(pending.reply_surface_id, pending.mount_gen, pending.req_id,
                  false, base::Value("profile_deleting"));
    return;
  }
  if (IsBlankOrInternalNewTab(pending.url)) {
    ReplyForMount(pending.reply_surface_id, pending.mount_gen, pending.req_id,
                  true, base::Value(true));
    return;
  }
  auto* store = ZanSharedStore::GetInstance();
  if (!store) {
    ReplyForMount(pending.reply_surface_id, pending.mount_gen, pending.req_id,
                  false, base::Value("profile_store_unavailable"));
    return;
  }
  base::DictValue archived;
  archived.Set("id", pending.archive_id.empty()
                         ? base::Uuid::GenerateRandomV4().AsLowercaseString()
                         : pending.archive_id);
  archived.Set("url", pending.url);
  archived.Set("title", pending.title.empty() ? pending.url : pending.title);
  if (!pending.space_id.empty()) {
    archived.Set("spaceId", pending.space_id);
  }
  archived.Set("archivedAt", base::Time::Now().InMillisecondsFSinceUnixEpoch());
  store->WriteProfile(
      pending.profile_id,
      MakeCollectionUpsertPatch("archivedTabs", std::move(archived)),
      reinterpret_cast<uintptr_t>(this),
      base::BindOnce(
          [](base::WeakPtr<ZanInvarSidebar> self, int32_t sid, uint64_t gen,
             uint64_t rid, std::string restore_pid,
             base::FilePath restore_profile_path, std::string restore_url,
             bool ok, uint64_t /*ver*/, std::string err,
             base::DictValue /*applied*/) {
            if (!ok) {
              // Roll back in the original Profile unless deletion has
              // irreversibly committed (a cancellable beforeunload Stay
              // keeps the Profile alive so the tab must not be dropped).
              if (!IsProfileDeletionCommitted(restore_pid,
                                              restore_profile_path)) {
                if (ProfileManager* pm = g_browser_process
                                             ? g_browser_process->profile_manager()
                                             : nullptr) {
                  if (Profile* rp = pm->GetProfileByPath(restore_profile_path)) {
                    ReopenUrlInProfile(rp, restore_url,
                                       /*foreground=*/false);
                  }
                }
              }
              if (self) {
                self->ReplyForMount(sid, gen, rid, false,
                                    base::Value(err.empty()
                                                    ? "archive_write_failed"
                                                    : err));
              }
              return;
            }
            if (self) {
              self->ReplyForMount(sid, gen, rid, true, base::Value(true));
            }
          },
          weak_factory_.GetWeakPtr(), pending.reply_surface_id,
          pending.mount_gen, pending.req_id,
          pending.profile_id, pending.profile_path, pending.url));
}

void ZanInvarSidebar::OnClearTodayTabSettled(uint64_t batch_id, bool closed) {
  auto it = clear_today_batches_.find(batch_id);
  if (it == clear_today_batches_.end()) {
    return;
  }
  if (closed) {
    ++it->second.closed;
  }
  --it->second.remaining;
  if (it->second.remaining > 0) {
    return;
  }
  const int closed_count = it->second.closed;
  const std::string batch_profile_id = std::move(it->second.profile_id);
  zan::CloseTabUndoRecord record;
  record.tabs = std::move(it->second.tabs);
  std::vector<std::string> archive_ids = std::move(it->second.archive_ids);
  clear_today_batches_.erase(it);
  if (batch_profile_id == GetActiveProfileId() &&
      ShouldShowClearTodayToast(closed_count, IsActiveHostWindow())) {
#if BUILDFLAG(IS_MAC)
    constexpr bool kIsMac = true;
#else
    constexpr bool kIsMac = false;
#endif
    // (Undo is offered only when it brings back every tab that went)
    base::OnceClosure undo;
    if (record.tabs.size() == static_cast<size_t>(closed_count)) {
      undo = base::BindOnce(&ZanInvarSidebar::UndoClearToday,
                            weak_factory_.GetWeakPtr(), batch_profile_id,
                            std::move(record), std::move(archive_ids));
    }
    ShowToastIfActive(FormatClearTodayToast(kIsMac), std::move(undo));
  }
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

void ZanInvarSidebar::ReconcileImportedTabPlacement(
    const std::string& profile_id,
    int tab_id) {
  auto p_it = tab_placements_by_profile_.find(profile_id);
  if (p_it == tab_placements_by_profile_.end()) {
    return;
  }
  auto t_it = p_it->second.find(tab_id);
  if (t_it == p_it->second.end()) {
    return;
  }
  std::set<std::string> valid_space_ids;
  std::string first_profile_space;
  for (const base::Value& sp_item : cached_spaces_) {
    const base::DictValue* sp = sp_item.GetIfDict();
    if (!sp || EffectiveSpaceProfileId(*sp) != profile_id) {
      continue;
    }
    if (const std::string* sid = sp->FindString("id"); sid && !sid->empty()) {
      if (first_profile_space.empty()) {
        first_profile_space = *sid;
      }
      valid_space_ids.insert(*sid);
    }
  }
  // Only reconcile synchronously once the profile's spaces are loaded; cold
  // startup restores reconcile when OnSharedStoreRead delivers cached_spaces_.
  if (valid_space_ids.empty()) {
    return;
  }
  TabPlacement& pl = t_it->second;
  if ((!pl.space_id.empty() || pl.folder_id.empty()) &&
      !valid_space_ids.contains(pl.space_id)) {
    pl.space_id = valid_space_ids.contains(active_space_id_)
                      ? active_space_id_
                      : first_profile_space;
  }
  if (!pl.folder_id.empty() && folders_loaded_for_profile_ &&
      cached_favorites_profile_id_ == profile_id) {
    bool folder_ok = false;
    for (const base::Value& item : cached_folders_) {
      const base::DictValue* fd = item.GetIfDict();
      if (!fd) {
        continue;
      }
      const std::string* fid = fd->FindString("id");
      if (!fid || *fid != pl.folder_id) {
        continue;
      }
      const std::string* fspace = fd->FindString("spaceId");
      if (!fspace || fspace->empty() || *fspace == pl.space_id) {
        folder_ok = true;
      }
      break;
    }
    if (!folder_ok) {
      pl.folder_id.clear();
    }
  }
}

void ZanInvarSidebar::ApplyInitialWindowPreferences(
    BrowserWindowInterface* browser) {
  if (!browser) {
    return;
  }
  const PrefService* side_prefs = SidebarSidePrefsFor(browser->GetProfile());
  const bool side_right =
      side_prefs && side_prefs->FindPreference(kSidebarSidePref) &&
      ParseSidebarSide(side_prefs->GetString(kSidebarSidePref)) ==
          SidebarSide::kRight;
  SetSidebarSideRightPreferredForBrowser(browser, side_right);
  const PrefService* prefs = TopToolbarPrefsFor(browser->GetProfile());
  if (!prefs) {
    const bool initial_preferred = !IsTopToolbarHiddenForBrowser(browser);
    const bool host_cap = IsRailInPlaceDevEnabled();
    if (ShouldCapturePrivateWindowTopToolbarPreference(
            /*has_profile_prefs=*/false, host_cap, side_right,
            TopToolbarPreferredVisibleForBrowser(browser).has_value())) {
      SetTopToolbarPreferredVisibleForBrowser(browser, initial_preferred);
    }
    if (IsEffectiveTopToolbarVisible(initial_preferred, host_cap, side_right)) {
      SetTopToolbarHiddenForBrowser(browser, false);
    }
    return;
  }
  const bool preferred_toolbar_visible =
      prefs->GetUserPrefValue(kTopToolbarVisiblePref)
          ? prefs->GetBoolean(kTopToolbarVisiblePref)
          : !IsTopToolbarHiddenByDefault();
  const bool toolbar_visible = IsEffectiveTopToolbarVisible(
      preferred_toolbar_visible, IsRailInPlaceDevEnabled(), side_right);
  SetTopToolbarHiddenForBrowser(browser, !toolbar_visible);
}

bool ZanInvarSidebar::TopToolbarPreferredVisible(
    BrowserWindowInterface* browser) const {
  const PrefService* prefs =
      TopToolbarPrefsFor(browser ? browser->GetProfile() : nullptr);
  if (!prefs) {
    if (const auto preferred = TopToolbarPreferredVisibleForBrowser(browser);
        preferred.has_value()) {
      return *preferred;
    }
    return !IsTopToolbarHiddenForBrowser(browser);
  }
  // A launch switch supplies the default until this Profile makes a choice.
  return prefs->GetUserPrefValue(kTopToolbarVisiblePref)
             ? prefs->GetBoolean(kTopToolbarVisiblePref)
             : !IsTopToolbarHiddenByDefault();
}

void ZanInvarSidebar::ApplyTopToolbarPreference() {
  const bool host_cap = shell_view_ && shell_view_->IsRightSideHostCapEnabled();
  const bool side_right = IsSidebarSideRightPreferredForBrowser(browser_);
  if (browser_ &&
      ShouldCapturePrivateWindowTopToolbarPreference(
          TopToolbarPrefsFor(browser_->GetProfile()) != nullptr, host_cap,
          side_right,
          TopToolbarPreferredVisibleForBrowser(browser_).has_value())) {
    // Capture the private/guest window's pre-force toolbar visibility before
    // right-side placement forces it visible, so switching back to Left
    // restores the original state on both macOS and Windows.
    SetTopToolbarPreferredVisibleForBrowser(
        browser_, !IsTopToolbarHiddenForBrowser(browser_));
  }
  const bool visible = IsEffectiveTopToolbarVisible(
      TopToolbarPreferredVisible(browser_), host_cap, side_right);
  if (attached_to_host_view_) {
    SetTopToolbarVisible(browser_, visible);
  } else {
    // Before widget attachment the first layout consumes the window hook.
    SetTopToolbarHiddenForBrowser(browser_, !visible);
  }
}

void ZanInvarSidebar::OnTopToolbarPreferenceChanged() {
  ApplyTopToolbarPreference();
  PushSnapshot();
}

void ZanInvarSidebar::BindCollapsedIconRailPreference() {
  PrefService* host_prefs = TopToolbarPrefsFor(browser_->GetProfile());
  PrefService* side_prefs = SidebarSidePrefsFor(browser_->GetProfile());
  PrefService* observe_prefs = host_prefs ? host_prefs : side_prefs;
  if (observe_prefs && !collapsed_rail_pref_.prefs()) {
    collapsed_rail_pref_.Init(observe_prefs);
    if (host_prefs) {
      collapsed_rail_pref_.Add(
          kCollapsedIconRailPref,
          base::BindRepeating(
              &ZanInvarSidebar::OnCollapsedIconRailPreferenceChanged,
              weak_factory_.GetWeakPtr()));
    }
    if (side_prefs) {
      collapsed_rail_pref_.Add(
          kSidebarSidePref,
          base::BindRepeating(
              &ZanInvarSidebar::OnCollapsedIconRailPreferenceChanged,
              weak_factory_.GetWeakPtr()));
    }
  }
  ApplyCollapsedIconRailPreference();
}

void ZanInvarSidebar::ApplyCollapsedIconRailPreference() {
  if (PrefService* host_prefs = TopToolbarPrefsFor(browser_->GetProfile())) {
    const bool enabled =
        host_prefs->FindPreference(kCollapsedIconRailPref)
            ? host_prefs->GetBoolean(kCollapsedIconRailPref)
            : false;
    SetCollapsedIconRailPreferredForBrowser(browser_, enabled);
  }
  PrefService* side_prefs = SidebarSidePrefsFor(browser_->GetProfile());
  const bool side_right =
      side_prefs && side_prefs->FindPreference(kSidebarSidePref) &&
      ParseSidebarSide(side_prefs->GetString(kSidebarSidePref)) ==
          SidebarSide::kRight;
  SetSidebarSideRightPreferredForBrowser(browser_, side_right);
  if (shell_view_ && shell_view_->IsRightSideHostCapEnabled()) {
    ApplyTopToolbarPreference();
  }
}

void ZanInvarSidebar::RelayoutForCollapsedRail() {
  if (shell_view_) {
    shell_view_->OnRailInPlaceMotionEvent(RailInPlaceMotionEvent::kDisabled);
    if (views::View* parent = shell_view_->parent()) {
      parent->InvalidateLayout();
    }
  }
  if (auto* bv = BrowserView::GetBrowserViewForBrowser(browser_)) {
    bv->InvalidateLayout();
  }
}

void ZanInvarSidebar::OnCollapsedIconRailPreferenceChanged() {
  ApplyCollapsedIconRailPreference();
  RelayoutForCollapsedRail();
  PushSnapshot();
}

namespace {

bool IsCrashUploadDisabledInBrowserProcess() {
#if BUILDFLAG(IS_WIN)
  return zan::IsCrashUploadDisabledForCurrentProcess();
#else
  const auto* cmd = base::CommandLine::ForCurrentProcess();
  const bool has_disable_switch =
      cmd &&
      ((cmd->HasSwitch("disable-crash-reporter") &&
        zan::IsDisableCrashReporterSwitchValue(
            cmd->GetSwitchValueASCII("disable-crash-reporter"))) ||
       cmd->HasSwitch("headless"));
  return zan::IsCrashUploadDisabledForCurrentProcess(has_disable_switch);
#endif
}

bool ApplyCrashReportingPreference(bool enabled, bool force_sync = false) {
  static std::optional<bool> last_synced;
  const bool need_disk_sync =
      force_sync || !last_synced.has_value() || *last_synced != enabled;
  bool sentinel_ok = true;
  if (need_disk_sync) {
    base::FilePath crash_dir;
    if (auto db_path = crash_reporter::GetCrashpadDatabasePath();
        db_path && !db_path->empty()) {
      crash_dir = std::move(*db_path);
    } else {
      base::PathService::Get(chrome::DIR_CRASH_DUMPS, &crash_dir);
    }
    if (!crash_dir.empty()) {
#if BUILDFLAG(IS_WIN)
      sentinel_ok = zan::SyncCrashOptOutSentinelW(crash_dir.value(), enabled);
#else
      sentinel_ok = zan::SyncCrashOptOutSentinel(crash_dir.value(), enabled);
#endif
    } else {
      sentinel_ok = false;
    }
    if (sentinel_ok) {
      last_synced = enabled;
    } else {
      LOG(WARNING) << "Failed to sync Zan crash opt-out sentinel (enabled="
                   << enabled << ")";
    }
  }
  const bool effective_upload =
      enabled && !IsCrashUploadDisabledInBrowserProcess() &&
      !zan::ResolveCrashUploadUrl().empty();
#if BUILDFLAG(IS_MAC)
  crash_reporter::SetUploadConsent(effective_upload);
#elif BUILDFLAG(IS_WIN)
  SetUploadConsent_ExportThunk(effective_upload);
#endif
  return sentinel_ok;
}

}  // namespace

void ZanInvarSidebar::SyncCrashReportingFromLocalState() {
  PrefService* local_state =
      g_browser_process ? g_browser_process->local_state() : nullptr;
  const bool enabled =
      local_state ? local_state->GetBoolean(kCrashReportingEnabledPref) : true;
  ApplyCrashReportingPreference(enabled);
}

void ZanInvarSidebar::OnCrashReportingPrefChanged() {
  SyncCrashReportingFromLocalState();
  PushSnapshot();
}

void ZanInvarSidebar::OnCustomShortcutsPrefChanged() {
  const PrefService* local_state =
      g_browser_process ? g_browser_process->local_state() : nullptr;
  SyncCustomShortcutsFromPrefs(local_state);
  ScheduleCoalescedSnapshot();
}

void ZanInvarSidebar::BindTopToolbarPreference(Profile* profile) {
  // Zan allows Automatic Picture-in-Picture by default (one-shot migration).
  EnsureAutoPipDefaultApplied(browser_->GetProfile());
  if (profile && profile != browser_->GetProfile()) {
    EnsureAutoPipDefaultApplied(profile);
  }
  // Keep the host's own setting current even while its toolbar is suppressed.
  PrefService* host_prefs = TopToolbarPrefsFor(browser_->GetProfile());
  if (host_prefs && !toolbar_pref_.prefs()) {
    toolbar_pref_.Init(host_prefs);
    toolbar_pref_.Add(
        kLittleZanExternalLinks,
        base::BindRepeating(&ZanInvarSidebar::ScheduleCoalescedSnapshot,
                            weak_factory_.GetWeakPtr()));
    toolbar_pref_.Add(
        kTopToolbarVisiblePref,
        base::BindRepeating(&ZanInvarSidebar::OnTopToolbarPreferenceChanged,
                            weak_factory_.GetWeakPtr()));
    if (host_prefs->FindPreference(kAutoArchiveTabsAfterPref)) {
      toolbar_pref_.Add(
          kAutoArchiveTabsAfterPref,
          base::BindRepeating(&ZanInvarSidebar::OnAutoArchivePrefChanged,
                              weak_factory_.GetWeakPtr()));
    }
    ApplyTopToolbarPreference();
  }
  if (PrefService* local_state =
          g_browser_process ? g_browser_process->local_state() : nullptr;
      local_state && !local_state_pref_.prefs()) {
    local_state_pref_.Init(local_state);
    local_state_pref_.Add(
        kCrashReportingEnabledPref,
        base::BindRepeating(&ZanInvarSidebar::OnCrashReportingPrefChanged,
                            weak_factory_.GetWeakPtr()));
    local_state_pref_.Add(
        kWindowCloseTabPolicyPref,
        base::BindRepeating(&ZanInvarSidebar::ScheduleCoalescedSnapshot,
                            weak_factory_.GetWeakPtr()));
    local_state_pref_.Add(
        kCustomShortcutsPref,
        base::BindRepeating(&ZanInvarSidebar::OnCustomShortcutsPrefChanged,
                            weak_factory_.GetWeakPtr()));
    SyncCrashReportingFromLocalState();
    SyncCustomShortcutsFromPrefs(local_state);
  }
  member_toolbar_pref_.Reset();
  PrefService* member_prefs = TopToolbarPrefsFor(profile);
  if (member_prefs && member_prefs != host_prefs) {
    member_toolbar_pref_.Init(member_prefs);
    member_toolbar_pref_.Add(
        kLittleZanExternalLinks,
        base::BindRepeating(&ZanInvarSidebar::ScheduleCoalescedSnapshot,
                            weak_factory_.GetWeakPtr()));
    member_toolbar_pref_.Add(
        kTopToolbarVisiblePref,
        base::BindRepeating(&ZanInvarSidebar::PushSnapshot,
                            weak_factory_.GetWeakPtr()));
    if (member_prefs->FindPreference(kAutoArchiveTabsAfterPref)) {
      member_toolbar_pref_.Add(
          kAutoArchiveTabsAfterPref,
          base::BindRepeating(&ZanInvarSidebar::OnAutoArchivePrefChanged,
                              weak_factory_.GetWeakPtr()));
    }
  }
}

void ZanInvarSidebar::OnActiveProfileChanged(BrowserWindowInterface* host,
                                             Profile* active_profile) {
  if (host != browser_) {
    return;
  }
  if (shell_view_) {
    shell_view_->DismissActionToast();
  }
  CancelActiveTabDrag(/*immediate=*/true);
  ResetPopupPointerPlatform(NativePopupOpenerView(false));
  ++profile_revision_;
  if (arc_import_) arc_import_->ProfileChanged(active_profile);
  RebindActiveTabStripObserver();
  // Clear cached per-Profile collections from previous Profile immediately
  // until the new Profile's ZanSharedStore read resolves, preventing bleed.
  // Keep `tab_placements_by_profile_` intact so live tabs in still-open
  // member Browsers retain their Space/Folder across A -> B -> A switches.
  if (cached_favorites_profile_id_ != GetActiveProfileId()) {
    cached_favorites_.clear();
    cached_folders_.clear();
    cached_archived_tabs_.clear();
    cached_pins_.clear();
    cached_store_ver_ = 0;
    cached_tab_meta_by_url_.clear();
    restoring_archive_ids_.clear();
    cached_favorites_profile_id_.clear();
    folders_loaded_for_profile_ = false;
    if (favicon_fetcher_) {
      favicon_fetcher_->Reset();
    }
  }
  if (omnibox_session_) {
    omnibox_session_->Reset();
  }
  ++omnibox_session_generation_;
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
  SyncDownloadObserver();
  SyncBoostManager();
  SyncSyncCoordinatorSubscription();
  BindTopToolbarPreference(active_profile);
  StartAutoArchiveTimers();
  PushSnapshot();
}

bool ZanInvarSidebar::Init() {
  ZanInvarLoader* loader = ZanInvarLoader::ForSidebar();
  if (!loader->EnsureLoaded()) {
    return false;
  }

  constexpr char kKind[] = "sidebar";
  // A Windows DLL that can fall back to opaque and say so gets a transparent
  // card with antialiased corners; any other keeps the opaque one.
  composed_.reset();
#if BUILDFLAG(IS_WIN)
  composited_corners_ = loader->HasCompositedSidebarSupport();
#else
  composited_corners_ = false;
#endif
  // A transparent attach that fails falls back, before any other surface is
  // reclaimed, to main's opaque card with its hard region for good.
  const auto attach_sidebar = [&] {
    if (composited_corners_) {
      const int32_t id = loader->attach_composited()(
          kKind, sizeof(kKind) - 1, &GetHostVtable(), this,
          &ZanInvarSidebar::OnComposedThunk);
      if (id > 0) {
        return id;
      }
      composited_corners_ = false;
      composed_.reset();
    }
#if BUILDFLAG(IS_MAC)
    constexpr int kSidebarClearBg = 1;
#else
    constexpr int kSidebarClearBg = 0;
#endif
    return loader->attach()(kKind, sizeof(kKind) - 1, kSidebarClearBg,
                            &GetHostVtable(), this);
  };
  surface_id_ = attach_sidebar();
  while (surface_id_ <= 0 &&
         (ZanOverlayWidget::ReclaimHiddenFor(loader) ||
          (loader == ZanInvarLoader::Get() && ZanToastWidget::ReclaimOneToast()))) {
    surface_id_ = attach_sidebar();
  }
  if (surface_id_ <= 0) {
    LOG(ERROR) << "[zan-invar] zan_invar_attach failed for window "
               << window_id_;
    return false;
  }
  owner_ = loader;
  ++mount_gen_;

  if (browser_) {
    backdrop_callback_token_ = RegisterWindowBackdropChangedCallback(
        browser_,
        base::BindRepeating(&ZanInvarSidebar::PushSnapshot,
                            weak_factory_.GetWeakPtr()));
    session_restored_subscription_ = SessionRestore::RegisterOnSessionRestoredCallback(
        base::BindRepeating(&ZanInvarSidebar::OnSessionRestored, weak_factory_.GetWeakPtr()));
    BindTopToolbarPreference(GetActiveBrowser()->GetProfile());
    BindCollapsedIconRailPreference();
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
              [](base::WeakPtr<ZanInvarSidebar> self, uintptr_t origin_id,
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
                    const std::string* owner_pid =
                        data->FindString("ownerProfileId");
                    if (del_sid && fb_sid && !del_sid->empty()) {
                      const std::string prev_active_space_id =
                          self->active_space_id_;
                      if (self->active_space_id_ == *del_sid) {
                        self->active_space_id_ = *fb_sid;
                        if (self->shell_view_) {
                          self->shell_view_->DismissActionToast();
                        }
                      }
                      self->CloseTabsForDeletedSpace(
                          *del_sid, *fb_sid,
                          owner_pid ? *owner_pid : std::string(),
                          prev_active_space_id);
                      if (!self) {
                        return;
                      }
                    }
                  }
                }
                if (scope && *scope == "spaceProfile") {
                  if (const base::DictValue* data = payload.FindDict("data")) {
                    const uint64_t ev_ver = static_cast<uint64_t>(
                        payload.FindDouble("version").value_or(0.0));
                    self->OnSpaceLeftProfile(
                        *data,
                        origin_id == reinterpret_cast<uintptr_t>(&*self),
                        ev_ver);
                  }
                }
                if (scope && *scope == "spaceIntoFolder") {
                  if (const base::DictValue* data = payload.FindDict("data")) {
                    self->OnSpaceIntoFolder(*data);
                    if (!self) {
                      return;
                    }
                  }
                }
                if (scope && *scope == "spaceOutOfFolder") {
                  if (const base::DictValue* data = payload.FindDict("data")) {
                    self->OnSpaceOutOfFolder(
                        *data,
                        origin_id == reinterpret_cast<uintptr_t>(&*self));
                    if (!self) {
                      return;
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
                    self->tab_undo_stack_.ClearProfile(*changed_pid);
                    bool clear_global_pins = false;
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
                        clear_global_pins = true;
                      }
                    } else {
                      GlobalProfileMigrationGate().ResetProfile(*changed_pid);
                      clear_global_pins = true;
                    }
                    self->OnProfileDeletedPinCleanup(*changed_pid,
                                                     clear_global_pins);
                    if (*changed_pid == self->GetActiveProfileId() ||
                        *changed_pid == self->cached_favorites_profile_id_) {
                      self->cached_favorites_.clear();
                      self->cached_folders_.clear();
                      self->cached_archived_tabs_.clear();
                      self->cached_pins_.clear();
                      self->cached_tab_meta_by_url_.clear();
                      self->cached_favorites_profile_id_.clear();
                      self->folders_loaded_for_profile_ = false;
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
    collapse_toast_state_.was_collapsed_or_collapsing =
        state_controller_->GetCollapseState() !=
        tabs::VerticalTabStripCollapseState::kExpanded;
    collapse_subscription_ = state_controller_->RegisterOnCollapseChanged(
        base::BindRepeating(
            [](base::WeakPtr<ZanInvarSidebar> self,
               tabs::VerticalTabStripCollapseState state) {
              if (self) {
                self->OnSidebarCollapseChanged(
                    state != tabs::VerticalTabStripCollapseState::kExpanded);
              }
            },
            weak_factory_.GetWeakPtr()));
  }

  if (composited_corners_) {
    loader->set_sidebar_corners()(surface_id_, flyout_top_corner_radius_dip_,
                                  flyout_bottom_corner_radius_dip_);
  }
  snapshot_gate_.Reset();
  loader->set_insets()(surface_id_, top_inset_, leading_inset_);
  SyncAllOpenTabFavicons();
  PrefetchStoredFavicons();
  SyncExtensionsBridge();
  SyncDownloadObserver();
  SyncBoostManager();
  SyncSyncCoordinatorSubscription();
  RefreshUpdateStatusAsync();
  RefreshDefaultBrowserStatusAsync();
  startup_update_refresh_timer_.Start(
      FROM_HERE, base::Seconds(25),
      base::BindOnce(&ZanInvarSidebar::RefreshUpdateStatusAsync,
                     weak_factory_.GetWeakPtr()));
  update_status_poll_timer_.Start(
      FROM_HERE, base::Minutes(5),
      base::BindRepeating(&ZanInvarSidebar::OnUpdateStatusPollTick,
                          weak_factory_.GetWeakPtr()));
  StartAutoArchiveTimers();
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
  ZanInvarLoader* loader = SurfaceLoader();
  if (!loader->is_loaded()) {
    return false;
  }
  void* native_view = loader->native_view()(surface_id_);
  if (!native_view) {
    LOG(ERROR) << "[zan-invar] zan_invar_native_view returned null for surface "
               << surface_id_;
    return false;
  }
  // Always wrap the sidebar native view in the passthrough container on macOS
  // so both docked/floating resize passthrough and rail-in-place shadow room
  // pass pointer moves/presses directly through to Chromium's ResizeArea.
  constexpr bool wrap_shadow_room_passthrough = true;
  if (!AttachInvarNativeViewPlatform(
          host_view_, native_view,
          /*forward_browser_shortcuts=*/true,
          reinterpret_cast<uint64_t>(this),
          wrap_shadow_room_passthrough)) {
    LOG(ERROR) << "[zan-invar] platform attach failed for sidebar surface "
               << surface_id_;
    return false;
  }
  attached_to_host_view_ = true;
  SetInvarPointerGestureCallbackPlatform(
      native_view,
      base::BindRepeating(&ZanInvarSidebar::OnSidebarPointerGesture,
                          weak_factory_.GetWeakPtr()));
  if (shell_view_) {
    shell_view_->SyncTrailingPassthrough();
  }
#if BUILDFLAG(IS_MAC)
  if (host_view_) {
    if (!host_view_->layer()) {
      host_view_->SetPaintToLayer();
    }
    host_view_->layer()->SetFillsBoundsOpaquely(false);
  }
#elif BUILDFLAG(IS_WIN)
  SetInvarChildBlurCallback(
      native_view, base::BindRepeating(&ZanInvarSidebar::DismissTransientPopovers,
                                       weak_factory_.GetWeakPtr()));
  if (IsWinRemoteNativeHandle(native_view)) {
    SetWinRemoteFallbackFocusCallback(
        WinRemoteSurfaceIdFromHandle(native_view),
        base::BindRepeating(&ZanInvarSidebar::FocusActiveWebContents,
                            weak_factory_.GetWeakPtr()));
  }
#endif
  OnHostBoundsChanged();
  snapshot_gate_.Reset();
  loader->set_insets()(surface_id_, top_inset_, leading_inset_);
  SyncAllOpenTabFavicons();
  PrefetchStoredFavicons();
  SyncExtensionsBridge();
  SyncDownloadObserver();
  SyncBoostManager();
  SyncSyncCoordinatorSubscription();
  PushSnapshot();
  return true;
}

void ZanInvarSidebar::DismissTransientPopovers() {
  NotifyPointerGestureEnded();
  if (!transient_dismiss_.TriggerDismiss())
    return;
  app_menu_anchor_.reset();
  if (shell_view_)
    shell_view_->SetSidebarTransientOpen(false);
  PushSnapshot();
}

void ZanInvarSidebar::ToggleAppMenuFromShortcut() {
  app_menu_anchor_.reset();
  ++app_menu_toggle_seq_;
  PushSnapshot();
  if (void* native = NativePopupOpenerView(/*require_drawn=*/true)) {
    FocusInvarNativeViewPlatform(host_view_, native);
  }
}

void ZanInvarSidebar::ToggleAppMenuAtAnchor(const gfx::Rect& anchor) {
  app_menu_anchor_ = anchor.IsEmpty() ? std::nullopt : std::optional(anchor);
  ++app_menu_toggle_seq_;
  PushSnapshot();
  if (void* native = NativePopupOpenerView(/*require_drawn=*/true)) {
    FocusInvarNativeViewPlatform(host_view_, native);
  }
}

void ZanInvarSidebar::OnRemovedFromWidget() {
  NotifyPointerGestureEnded();
  transient_dismiss_.SetTransientOpen(false);
  CancelActiveTabDrag(/*immediate=*/true);
  if (extensions_bridge_) {
    extensions_bridge_->CloseActivePopup(
        shell_view_ ? shell_view_->GetExtensionPopupAnchor() : nullptr);
  }
  if (attached_to_host_view_ && host_view_) {
    ZanInvarLoader* loader = SurfaceLoader();
    void* native_view =
        (surface_id_ > 0 && loader->is_loaded())
            ? loader->native_view()(surface_id_)
            : nullptr;
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
    SyncRemoteLayer(loader, surface_id_, nullptr, 0);
#endif
    DetachInvarNativeViewPlatform(host_view_, native_view);
    attached_to_host_view_ = false;
  }
}

ZanInvarLoader* ZanInvarSidebar::SurfaceLoader() const {
  return owner_ ? owner_.get() : ZanInvarLoader::ForSidebar();
}

void ZanInvarSidebar::OnHostBoundsChanged() {
  NotifyDrmBoundsChanged();
  ZanInvarLoader* loader = SurfaceLoader();
  if (!attached_to_host_view_ || !host_view_ || surface_id_ <= 0 ||
      !loader->is_loaded()) {
    return;
  }
  void* native_view = loader->native_view()(surface_id_);
  if (native_view) {
    auto weak = weak_factory_.GetWeakPtr();
    SyncInvarNativeViewBoundsPlatform(host_view_, native_view,
                                      flyout_top_corner_radius_dip_,
                                      flyout_bottom_corner_radius_dip_,
                                      FlyoutActive(), composed_.value_or(false));
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
    if (weak && attached_to_host_view_) {
      const int radius = FlyoutActive()
                             ? (std::max)(flyout_top_corner_radius_dip_,
                                          flyout_bottom_corner_radius_dip_)
                             : 0;
      // Match BuildSnapshot sidebarSide until it uses IsSidebarOnVisualRightEdge.
      const bool align_right = shell_view_ && shell_view_->IsRightSideActive() &&
                               !base::i18n::IsRTL();
      SyncRemoteSidebarLayer(loader, surface_id_, host_view_, radius,
                             align_right);
    }
#endif
    if (!weak) {
      return;
    }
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
  if (composited_corners_ && surface_id_ > 0 && SurfaceLoader()->is_loaded()) {
    SurfaceLoader()->set_sidebar_corners()(surface_id_, clamped_top,
                                           clamped_bottom);
  }
  OnHostBoundsChanged();
}

bool ZanInvarSidebar::FlyoutActive() const {
  const int collapsed_w =
      shell_view_ ? shell_view_->CollapsedRailWidthDip() : 0;
  return IsSidebarFlyoutActive(
      shell_view_ && shell_view_->flyout_layout_active(),
      state_controller_ && state_controller_->IsCollapsed(), collapsed_w,
      flyout_top_corner_radius_dip_, flyout_bottom_corner_radius_dip_);
}

void ZanInvarSidebar::OnComposed(bool composed) {
  if (!composited_corners_ || composed_ == composed) {
    return;
  }
  composed_ = composed;
#if BUILDFLAG(IS_WIN)
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(&ZanInvarSidebar::PushSnapshot, weak_factory_.GetWeakPtr()));
#endif
  // Only the region: no snapshot or other call back into the DLL mid-frame.
  void* native_view =
      attached_to_host_view_ && host_view_ && surface_id_ > 0 &&
              SurfaceLoader()->is_loaded()
          ? SurfaceLoader()->native_view()(surface_id_)
          : nullptr;
  if (native_view) {
    auto weak = weak_factory_.GetWeakPtr();
    const bool prev_in_composed = in_composed_;
    in_composed_ = true;
    SyncInvarNativeViewBoundsPlatform(host_view_, native_view,
                                      flyout_top_corner_radius_dip_,
                                      flyout_bottom_corner_radius_dip_,
                                      FlyoutActive(), composed);
    if (weak) {
      in_composed_ = prev_in_composed;
    }
  }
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
  if (const auto* popup = overlay_request.FindDict("popup"); popup && open) {
    ov.Set("popup", popup->Clone());
  }
  if (const auto* anchor = overlay_request.FindDict("anchor");
      anchor && open) {
    ov.Set("anchor", anchor->Clone());
  }
  if (const auto* mru = overlay_request.FindDict("mruSwitcher");
      mru && open) {
    ov.Set("mruSwitcher", mru->Clone());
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

bool ZanInvarSidebar::TakesPaneAt(const gfx::Point& screen) const {
  const views::View* view = ActiveSidebarHostView();
  return view && view->GetWidget() && view->IsDrawn() &&
         view->width() >= pane_drag::kMinSidebarWidthDip &&
         view->GetBoundsInScreen().Contains(screen);
}

void ZanInvarSidebar::PushPaneDrag(int tab_id,
                                   const char* phase,
                                   const gfx::Point& screen) {
  const gfx::Point origin = SidebarOriginInScreen();
  auto json = base::WriteJson(base::DictValue()
                                  .Set("paneDragOnly", true)
                                  .Set("paneDrag",
                                       base::DictValue()
                                           .Set("id", tab_id)
                                           .Set("phase", phase)
                                           .Set("x", screen.x() - origin.x())
                                           .Set("y", screen.y() - origin.y())));
  if (!json) {
    return;
  }
  if (surface_id_ <= 0 || !SurfaceLoader()->is_loaded()) {
    return;
  }
  SurfaceLoader()->push_snapshot()(surface_id_, json->data(),
                                   static_cast<uint32_t>(json->size()));
}

views::View* ZanInvarSidebar::ActiveSidebarHostView() const {
  return host_view_.get();
}

PopupSurface ZanInvarSidebar::ActivePopupSurface() const {
  return PopupSurface{surface_id_, surface_instance_};
}

gfx::Rect ZanInvarSidebar::PopupWorkArea() const {
  views::View* view = ActiveSidebarHostView();
  if (!view || !view->GetWidget() || !view->IsDrawn())
    return {};
  auto* browser = view->GetWidget()->GetTopLevelWidget();
  if (!browser)
    return {};
  gfx::Rect rect = browser->GetClientAreaBoundsInScreen();
  auto origin = view->GetBoundsInScreen().origin();
  rect.Offset(-origin.x(), -origin.y());
  return rect;
}

gfx::Rect ZanInvarSidebar::PopupScreenWorkArea() const {
  views::View* view = ActiveSidebarHostView();
  if (!view || !view->GetWidget() || !view->IsDrawn())
    return {};
  auto* browser = view->GetWidget()->GetTopLevelWidget();
  if (!browser)
    return {};
  gfx::Rect rect;
  if (auto* screen = display::Screen::Get()) {
    rect = screen->GetDisplayNearestWindow(browser->GetNativeWindow())
               .work_area();
  }
  if (rect.IsEmpty())
    rect = browser->GetClientAreaBoundsInScreen();
  auto origin = view->GetBoundsInScreen().origin();
  rect.Offset(-origin.x(), -origin.y());
  return rect;
}

gfx::Point ZanInvarSidebar::SidebarOriginInScreen() const {
  views::View* view = ActiveSidebarHostView();
  if (!view || !view->GetWidget() || !view->IsDrawn())
    return {};
  return view->GetBoundsInScreen().origin();
}

std::optional<AddressAnchorRect> ZanInvarSidebar::AddressAnchorInOverlay()
    const {
  views::View* view = ActiveSidebarHostView();
  const gfx::Rect work = PopupWorkArea();
  if (!view || work.IsEmpty())
    return std::nullopt;
  return zan::AddressAnchorInOverlay(address_anchor_, view->IsDrawn(),
                                     -work.x(), -work.y(), view->width(),
                                     view->height());
}

std::optional<AddressAnchorRect> ZanInvarSidebar::SidebarAnchorInOverlay()
    const {
  views::View* view = ActiveSidebarHostView();
  const gfx::Rect work = PopupWorkArea();
  if (!view || work.IsEmpty())
    return std::nullopt;
  return zan::SidebarAnchorInOverlay(view->IsDrawn(), -work.x(),
                                     -work.y(), view->width(),
                                     view->height());
}

PopupOrigin ZanInvarSidebar::CurrentPopupOrigin() const {
  return {window_id_,
          GetActiveProfileId(),
          ActivePopupSurface(),
          profile_revision_};
}

void* ZanInvarSidebar::NativePopupOpenerView(bool require_drawn) const {
  auto* loader = SurfaceLoader();
  return attached_to_host_view_ && host_view_ && (!require_drawn || host_view_->IsDrawn()) &&
                 surface_id_ > 0 && loader->is_loaded()
             ? loader->native_view()(surface_id_)
             : nullptr;
}

bool ZanInvarSidebar::PointerStartedInSidebar(bool keyboard) const {
  return PointerStartedInSidebarPlatform(NativePopupOpenerView(), keyboard);
}

void ZanInvarSidebar::FinishPopupPointer(const PopupOrigin& origin, bool restore_previous) {
  if (origin != CurrentPopupOrigin())
    return;
  if (!FinishPopupPointerPlatform(NativePopupOpenerView(false), restore_previous) && restore_previous) {
    if (auto* active = GetActiveBrowser()) {
      if (auto* page = active->GetTabStripModel()->GetActiveWebContents())
        page->Focus();
    }
  }
}

void ZanInvarSidebar::PreparePopupEscapeFocus(const PopupOrigin& origin) {
  if (origin == CurrentPopupOrigin()) {
    if (void* native = NativePopupOpenerView())
      FocusInvarNativeViewPlatform(host_view_, native);
  }
}

void ZanInvarSidebar::PopupClosed(const PopupOrigin& origin,
                                  uint64_t revision,
                                  base::DictValue event,
                                  PopupFocusReturn focus) {
  auto weak = weak_factory_.GetWeakPtr();
  const auto is_current = [&] {
    return weak && origin == CurrentPopupOrigin() && shell_view_ &&
           shell_view_->overlay() &&
           shell_view_->overlay()->root_revision() == revision;
  };
  if (!is_current())
    return;
  auto* loader = SurfaceLoader();
  const auto owns_window = [&] {
    auto* widget = shell_view_->GetWidget();
    return widget && CanFocusPopupWindowPlatform(widget->GetTopLevelWidget());
  };
#if BUILDFLAG(IS_WIN)
  // Restore the active page after returning keyboard focus to that browser,
  // including its active Profile member.
  if (focus == PopupFocusReturn::kPrevious) {
    auto* manager = ZanWindowGroupManager::GetInstance();
    auto* group = manager ? manager->GetGroupForHost(browser_) : nullptr;
    auto* member = group ? group->GetActiveMemberWidget() : nullptr;
    if (member ? CanFocusPopupWindowPlatform(member) : owns_window()) {
      auto* active = GetActiveBrowser();
      if (auto* page = active ? active->GetTabStripModel()->GetActiveWebContents() : nullptr)
        page->Focus();
    }
    if (!is_current())
      return;
  }
#endif
  // Cocoa prepared the parent's responder before native Hide.
  const bool restore = focus == PopupFocusReturn::kSidebar && owns_window();
  if (restore) {
    if (void* native = NativePopupOpenerView()) {
#if BUILDFLAG(IS_WIN)
      const std::string* reason = event.FindString("reason");
      const bool action_opened_field = reason && *reason == "action";
      if (action_opened_field && IsWinRemoteNativeHandle(native)) {
        FocusWinRemoteSurfaceForTemporaryIme(
            WinRemoteSurfaceIdFromHandle(native));
      } else {
        FocusInvarNativeViewPlatform(host_view_, native);
      }
#else
      FocusInvarNativeViewPlatform(host_view_, native);
#endif
    } else if (auto* active = GetActiveBrowser()) {
      if (auto* tab = active->GetTabStripModel()->GetActiveWebContents())
        tab->Focus();
    }
  }
  // Requesting native focus can synchronously open a different root.
  if (!is_current())
    return;
  auto snap = BuildSnapshot();
  if (!is_current())
    return;
  event.Set("restoreFocus", restore && owns_window() &&
                                InvarNativeViewHasFocusPlatform(NativePopupOpenerView()));
  snap.Set("popupClosed", std::move(event));
  auto json = base::WriteJson(snap);
  if (json) {
    ++snapshot_counters_.encodes;
  }
  if (json && surface_id_ > 0 && loader->is_loaded()) {
    ++snapshot_counters_.direct_pushes;
    loader->push_snapshot()(surface_id_, json->data(),
                            static_cast<uint32_t>(json->size()));
  }
}

void ZanInvarSidebar::StopOmniboxSession() {
  SetShortcutRecordingActive(reinterpret_cast<uintptr_t>(this), false);
  ++omnibox_session_generation_;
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
  SyncTopToolbar(snap);
  if (surface_id_ > 0 && SurfaceLoader()->is_loaded()) {
    std::optional<std::string> encoded = base::WriteJson(snap);
    if (encoded) {
      ++snapshot_counters_.encodes;
    }
    if (encoded && snapshot_gate_.ShouldPush(*encoded)) {
      ++snapshot_counters_.direct_pushes;
      SurfaceLoader()->push_snapshot()(
          surface_id_, encoded->data(), static_cast<uint32_t>(encoded->size()));
    }
  }
  return AttachOverlayToSnapshot(std::move(snap), overlay_request, open, seq);
}

void ZanInvarSidebar::HandleOverlayInvokeJson(uint64_t req_id,
                                              int32_t reply_surface_id,
                                              const std::string& method,
                                              const std::string& params_json) {
  if (method == "tabDragUpdate") {
    Reply(reply_surface_id, req_id, false, base::Value("unsupported_surface"));
    return;
  }
  HandleInvokeJson(req_id, reply_surface_id, method, params_json);
}

void ZanInvarSidebar::SetInsets(int top_inset, int leading_inset) {
  top_inset_ = top_inset;
  leading_inset_ = leading_inset;
  if (surface_id_ > 0 && SurfaceLoader()->is_loaded()) {
    SurfaceLoader()->set_insets()(surface_id_, top_inset_, leading_inset_);
  }
}

void ZanInvarSidebar::SyncTopToolbar(const base::DictValue& snapshot) {
  if (IsAttached()) {
    UpdateTopToolbar(browser_, weak_factory_.GetWeakPtr(), snapshot);
    UpdateSplitHeadersForBrowser(
        browser_, weak_factory_.GetWeakPtr(),
        snapshot.FindBool("darkMode").value_or(false),
        snapshot.FindBool("isOffTheRecord").value_or(false));
  }
}

void ZanInvarSidebar::CloseTopToolbarPopups(views::View* anchor) {
  auto weak = weak_factory_.GetWeakPtr();
  if (extensions_bridge_)
    extensions_bridge_->CloseActivePopup(anchor);
  if (weak && shell_view_ && shell_view_->overlay()) {
    shell_view_->overlay()->HideHostIntent("siteControls");
  }
  if (weak && shell_view_ && shell_view_->overlay()) {
    shell_view_->overlay()->HideHostIntent("drmCard");
  }
}

#if BUILDFLAG(IS_WIN)
// INFRA-WORKAROUND(invar): https://github.com/AFK-surf/invar/issues/2574 —
// Invar's MB_EMBED_NON_ACTIVATING also returns MA_NOACTIVATE (breaking first-
// click window activation on attached toolbars/split headers). Until Invar
// exposes a non-focusing activating embed flag, reclaim host Win32 focus after
// non-modal chrome actions and only fall back to the active WebContents when
// Views focus is lost or still held passively by an Invar view.
void ZanInvarSidebar::RestoreWinFocusAfterChromeAction() {
  auto weak = weak_factory_.GetWeakPtr();
  BrowserWindowInterface* active_browser = GetActiveBrowser();
  BrowserView* bv =
      active_browser ? BrowserView::GetBrowserViewForBrowser(active_browser)
                     : nullptr;
  if (!bv || !ReclaimBrowserHostFocusPlatform(bv->GetWidget())) {
    return;
  }
  if (!weak || !shell_view_) {
    return;
  }
  active_browser = GetActiveBrowser();
  TabStripModel* model =
      active_browser ? active_browser->GetTabStripModel() : nullptr;
  bv = active_browser ? BrowserView::GetBrowserViewForBrowser(active_browser)
                      : nullptr;
  if (!model || !bv) {
    return;
  }
  views::FocusManager* fm =
      bv->GetWidget() ? bv->GetWidget()->GetFocusManager() : nullptr;
  if (!fm) {
    fm = shell_view_->GetFocusManager();
  }
  const views::View* focused = fm ? fm->GetFocusedView() : nullptr;
  bool focused_is_passive_win_invar = false;
  if (focused) {
    if (shell_view_->Contains(focused)) {
      focused_is_passive_win_invar =
          !shell_view_->ShouldKeepFlyoutOpenForFocus(focused);
    } else if (IsWinRemoteInputView(focused)) {
      focused_is_passive_win_invar =
          !WinRemoteInputViewHasActiveTextInput(focused);
    }
  }
  if (!ShouldFallbackToActiveWebContentsAfterReclaim(
          focused != nullptr, focused_is_passive_win_invar)) {
    return;
  }
  if (auto* wc = model->GetActiveWebContents();
      wc && !IsEmptyPlaceholderTab(wc)) {
    wc->Focus();
  }
}

void ZanInvarSidebar::FocusActiveWebContents() {
  BrowserWindowInterface* active_browser = GetActiveBrowser();
  TabStripModel* model =
      active_browser ? active_browser->GetTabStripModel() : nullptr;
  if (!model) {
    return;
  }
  if (auto* wc = model->GetActiveWebContents();
      wc && !IsEmptyPlaceholderTab(wc)) {
    wc->Focus();
  }
}
#endif

bool ZanInvarSidebar::RunTopToolbarIntent(ToolbarIntent intent,
                                          const std::string& id,
                                          views::View* anchor,
                                          const gfx::Rect& overlay_rect) {
  using enum ToolbarIntent;
  auto weak = weak_factory_.GetWeakPtr();
  auto* browser = GetActiveBrowser();
  if (!shell_view_ || !browser || browser != browser_)
    return false;
  auto* model = browser->GetTabStripModel();
  if (!model)
    return false;
  switch (intent) {
    case kSidebar: {
      const bool ok = shell_view_->HandleBrowserShortcut("toggle_sidebar");
#if BUILDFLAG(IS_WIN)
      if (ok && weak) {
        RestoreWinFocusAfterChromeAction();
      }
#endif
      return ok;
    }
    case kBack:
    case kForward:
    case kReload:
    case kStop: {
      base::DictValue args;
      args.Set("command", intent == kBack      ? "back"
                          : intent == kForward ? "forward"
                          : intent == kReload  ? "reload"
                                               : "stop");
      HandleInvokeJson(0, 0, "executeCommand", base::WriteJson(args).value());
#if BUILDFLAG(IS_WIN)
      if (weak) {
        RestoreWinFocusAfterChromeAction();
      }
#endif
      return true;
    }
    case kCopy:
      shell_view_->CopyCurrentUrl(base::NullCallback());
#if BUILDFLAG(IS_WIN)
      if (weak) {
        RestoreWinFocusAfterChromeAction();
      }
#endif
      return true;
    case kSplit: {
      const bool ok = ToggleSplitAtIndex(model, model->active_index());
#if BUILDFLAG(IS_WIN)
      if (ok && weak) {
        RestoreWinFocusAfterChromeAction();
      }
#endif
      return ok;
    }
    case kExtension:
      return extensions_bridge_ &&
             extensions_bridge_->TriggerAction(browser, id, anchor);
    case kAddress:
    case kSite:
    case kDrmCard:
    case kExtensions: {
      if (!shell_view_->overlay())
        return false;
      base::DictValue request;
      request.Set("kind", "cmdk");
      request.Set("scope", intent == kDrmCard
                               ? (id.empty() ? std::string("active") : id)
                               : std::string("all"));
      request.Set("targetWindowId", window_id_);
      request.Set("intent", intent == kAddress ? "navigate"
                            : intent == kDrmCard ? "drmCard"
                                                 : "siteControls");
      if (intent == kAddress) {
        auto* wc = model->GetActiveWebContents();
        if (wc && !IsEmptyPlaceholderTab(wc))
          request.Set("initialQuery", wc->GetVisibleURL().spec());
      }
      base::DictValue bounds;
      bounds.Set("x", overlay_rect.x());
      bounds.Set("y", overlay_rect.y());
      bounds.Set("w", overlay_rect.width());
      bounds.Set("h", overlay_rect.height());
      request.Set("anchor", std::move(bounds));
      return shell_view_->overlay()->Show(std::move(request));
    }
    case kAppMenu: {
      if (shell_view_->overlay() && shell_view_->overlay()->IsShowing()) {
        shell_view_->overlay()->Hide();
      }
      ToggleAppMenuAtAnchor(overlay_rect);
      return true;
    }
  }
}

void ZanInvarSidebar::PushSnapshot() {
  snapshot_coalesce_timer_.Stop();
  snapshot_gate_.ClearPending();
  // (inside a batch: one push at its end, HandleTabBatch)
  if (snapshot_batch_.Hold()) {
    ++snapshot_counters_.held;
    return;
  }
  if (surface_id_ <= 0 || !SurfaceLoader()->is_loaded()) {
    return;
  }
  ++snapshot_counters_.push_builds;
  base::DictValue snap = BuildSnapshot();
  SyncTopToolbar(snap);
  std::optional<std::string> encoded = base::WriteJson(snap);
  if (!encoded) {
    return;
  }
  ++snapshot_counters_.encodes;
  if (!snapshot_gate_.ShouldPush(*encoded)) {
    return;
  }
  ++snapshot_counters_.pushes;
  // The library takes the snapshot across the ABI and the shell and overlay
  // are told of it: any of them can close the window and this sidebar with it
  // (a batch's last push included), so nothing here is touched after one that
  // has.
  auto weak = weak_factory_.GetWeakPtr();
  SurfaceLoader()->push_snapshot()(
      surface_id_, encoded->data(), static_cast<uint32_t>(encoded->size()));
  if (!weak) {
    return;
  }
  if (shell_view_) {
    shell_view_->NotifyOverlaySnapshotUpdated(snap);
    if (!weak) {
      return;
    }
  }
  initial_snapshot_pushed_ = true;
  // (each push and what snapshots cost so far, for a run started with
  // --enable-logging=stderr --vmodule=zan_invar_sidebar=2; silent otherwise)
  VLOG(2) << "zan snapshot push bytes=" << encoded->size()
          << " builds=" << snapshot_counters_.builds
          << " encodes=" << snapshot_counters_.encodes
          << " pushes=" << snapshot_counters_.pushes
          << " direct_pushes=" << snapshot_counters_.direct_pushes
          << " held=" << snapshot_counters_.held;
}

std::string ZanInvarSidebar::GetFaviconScopeKey() const {
  BrowserWindowInterface* active = GetActiveBrowser();
  Profile* profile = active ? active->GetProfile()
                            : (browser_ ? browser_->GetProfile() : nullptr);
  return MakeFaviconScopeKey(profile && profile->IsRegularProfile(),
                             GetActiveProfileId(), window_id_);
}

void ZanInvarSidebar::EnsureFaviconFetcher() {
  if (!favicon_fetcher_) {
    favicon_fetcher_ = std::make_unique<ZanFaviconFetcher>(
        base::BindRepeating(&ZanInvarSidebar::OnAsyncFaviconPushed,
                            weak_factory_.GetWeakPtr()));
  }
}

void ZanInvarSidebar::OnAsyncFaviconPushed() {}

void ZanInvarSidebar::SyncAllOpenTabFavicons() {
  ZanInvarLoader* loader = SurfaceLoader();
  if (surface_id_ <= 0 || !loader->is_loaded() || !loader->put_site_icon()) {
    return;
  }
  BrowserWindowInterface* active = GetActiveBrowser();
  TabStripModel* model = active ? active->GetTabStripModel() : nullptr;
  if (!model) {
    return;
  }
  const std::string scope = GetFaviconScopeKey();
  bool any_pushed = false;
  std::deque<std::string> candidate_urls;
  std::vector<OpenTabFaviconCandidate> missing_candidates;
  for (int i = 0; i < model->count(); ++i) {
    content::WebContents* wc = model->GetWebContentsAt(i);
    if (SyncFaviconForWebContents(
            wc, scope,
            base::BindOnce(&ZanInvarSidebar::OnAsyncFaviconPushed,
                           weak_factory_.GetWeakPtr()))) {
      any_pushed = true;
      continue;
    }
    if (!wc) {
      continue;
    }
    GURL url = wc->GetLastCommittedURL();
    if (!url.is_valid() || url.is_empty()) {
      url = wc->GetVisibleURL();
    }
    if (!url.is_valid() || url.is_empty()) {
      continue;
    }
    const std::string& spec = candidate_urls.emplace_back(url.spec());
    missing_candidates.push_back(OpenTabFaviconCandidate{
        .url = spec,
        .has_valid_favicon = false,
        .is_pinned = model->IsTabPinned(i),
    });
  }
  Profile* profile = active->GetProfile();
  if (!missing_candidates.empty() && profile && profile->IsRegularProfile()) {
    auto planned = PlanOpenTabFaviconPrefetch(missing_candidates);
    if (!planned.empty()) {
      EnsureFaviconFetcher();
      std::vector<ZanFaviconFetcher::PrefetchTarget> batch;
      batch.reserve(planned.size());
      for (const auto& item : planned) {
        batch.push_back(ZanFaviconFetcher::PrefetchTarget{
            GURL(item.url), item.allow_remote});
      }
      favicon_fetcher_->RequestBatch(profile, scope, std::move(batch));
    }
  }
  (void)any_pushed;
}

void ZanInvarSidebar::PrefetchStoredFavicons(
    const base::ListValue* previous_folders) {
  if (surface_id_ <= 0 ||
      cached_favorites_profile_id_ != GetActiveProfileId()) {
    return;
  }
  BrowserWindowInterface* active = GetActiveBrowser();
  Profile* profile = active ? active->GetProfile() : nullptr;
  if (!profile || !profile->IsRegularProfile()) {
    return;
  }
  ZanInvarLoader* loader = SurfaceLoader();
  if (!loader->is_loaded() || !loader->put_site_icon()) {
    return;
  }
  EnsureFaviconFetcher();
  const std::string scope = GetFaviconScopeKey();
  // Match the canonical URL used by the fetcher even for older imported data.
  std::deque<std::string> canonical_urls;
  auto read_url = [&](const base::Value& item) -> std::string_view {
    const auto* dict = item.GetIfDict();
    const std::string* url = dict ? dict->FindString("url") : nullptr;
    if (!url || url->empty()) {
      return {};
    }
    const GURL parsed(*url);
    if (!parsed.is_valid()) {
      return {};
    }
    return canonical_urls.emplace_back(parsed.spec());
  };

  std::vector<std::string_view> favorites;
  for (const base::ListValue* list : {&cached_favorites_, &cached_pins_}) {
    for (const base::Value& item : *list) {
      favorites.push_back(read_url(item));
    }
  }

  std::set<std::string_view> previously_collapsed;
  if (previous_folders) {
    for (const auto& item : *previous_folders) {
      const auto* folder = item.GetIfDict();
      if (folder && folder->FindBool("collapsed").value_or(false)) {
        if (const std::string* id = folder->FindString("id")) {
          previously_collapsed.insert(*id);
        }
      }
    }
  }
  std::set<std::string> profile_spaces;
  const std::string active_space = EffectiveSpaceId(&profile_spaces);
  std::vector<FaviconPrefetchFolder> folders;
  for (const auto& item : cached_folders_) {
    const auto* folder = item.GetIfDict();
    const auto* items = folder ? folder->FindList("items") : nullptr;
    const bool is_live = folder && folder->FindDict("live");
    // (a live folder's, without the entries taken out of it by hand)
    base::ListValue live_items;
    if (is_live) {
      live_items = ShownLiveItems(*folder);
      items = &live_items;
    }
    if (!items || items->empty()) {
      continue;
    }
    const auto* space = folder->FindString("spaceId");
    const auto* id = folder->FindString("id");
    // The sidebar treats legacy folders without a valid Space as visible.
    auto& entry = folders.emplace_back(FaviconPrefetchFolder{
        .in_active_space = !space || *space == active_space ||
                           !profile_spaces.contains(*space),
        .collapsed = !id || id->empty() ||
                     folder->FindBool("collapsed").value_or(false),
        .newly_expanded = id && previously_collapsed.contains(*id),
        .urls = {},
        .is_live = is_live});
    entry.urls.reserve(items->size());
    for (const auto& child : *items) {
      entry.urls.push_back(read_url(child));
    }
  }

  const size_t archive_count = cached_archived_tabs_.size();
  const size_t recent = std::min(archive_count, kMaxArchivedFaviconPrefetches);
  std::vector<std::string_view> archived;
  archived.reserve(recent);
  for (size_t i = archive_count - recent; i < archive_count; ++i) {
    archived.push_back(read_url(cached_archived_tabs_[i]));
  }

  auto plan = PlanStoredFaviconPrefetch(favorites, folders, archived);
  favicon_fetcher_->ReconcileStoredUrls(profile, scope,
                                        std::move(plan.stored_hosts));
  std::vector<ZanFaviconFetcher::PrefetchTarget> batch;
  batch.reserve(plan.requests.size());
  for (const auto& request : plan.requests) {
    batch.push_back(ZanFaviconFetcher::PrefetchTarget{
        GURL(request.url), request.allow_remote});
  }
  favicon_fetcher_->RequestBatch(profile, scope, std::move(batch));
}

void ZanInvarSidebar::PrefetchFaviconsForMatchList(
    const base::ListValue& matches) {
  if (surface_id_ <= 0 || matches.empty()) {
    return;
  }
  BrowserWindowInterface* active = GetActiveBrowser();
  Profile* profile = active ? active->GetProfile() : nullptr;
  if (!profile || !profile->IsRegularProfile()) {
    return;
  }
  ZanInvarLoader* loader = SurfaceLoader();
  if (!loader->is_loaded() || !loader->put_site_icon()) {
    return;
  }
  EnsureFaviconFetcher();
  const std::string scope = GetFaviconScopeKey();
  for (const base::Value& item : matches) {
    const base::DictValue* d = item.GetIfDict();
    const std::string* category = d ? d->FindString("category") : nullptr;
    if (!category || !ShouldPrefetchFaviconForOmniboxCategory(*category)) {
      continue;
    }
    const std::string* url_str = d ? d->FindString("url") : nullptr;
    if (!url_str || url_str->empty()) {
      continue;
    }
    GURL url(*url_str);
    if (!url.is_valid()) {
      continue;
    }
    favicon_fetcher_->Request(profile, scope, url,
                              /*allow_remote_fetch=*/false);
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

void ZanInvarSidebar::RebindActiveContentSettingsObserver() {
  content::WebContents* active_wc =
      observed_model_ ? observed_model_->GetActiveWebContents() : nullptr;
  Profile* profile =
      active_wc ? Profile::FromBrowserContext(active_wc->GetBrowserContext())
                : nullptr;
  HostContentSettingsMap* map =
      profile ? HostContentSettingsMapFactory::GetForProfile(profile) : nullptr;
  if (active_content_settings_observer_ &&
      active_content_settings_observer_->map() == map) {
    return;
  }
  active_content_settings_observer_.reset();
  if (map) {
    active_content_settings_observer_ =
        std::make_unique<ActiveContentSettingsObserver>(map, this);
  }
}

void ZanInvarSidebar::RebindActiveZoomObserver() {
  content::WebContents* active_wc =
      observed_model_ ? observed_model_->GetActiveWebContents() : nullptr;
  if (active_zoom_observer_ &&
      active_zoom_observer_->web_contents() == active_wc) {
    return;
  }
  active_zoom_observer_.reset();
  if (active_wc) {
    if (auto* zoom_ctrl = zoom::ZoomController::FromWebContents(active_wc)) {
      active_zoom_observer_ =
          std::make_unique<ActiveZoomObserver>(zoom_ctrl, active_wc, this);
    }
  }
}

void ZanInvarSidebar::OnActiveTabZoomChanged(content::WebContents* wc,
                                             double old_zoom_level,
                                             double new_zoom_level,
                                             bool can_show_bubble) {
  ForwardDrmTabZoomChanged(wc, new_zoom_level);
  ScheduleCoalescedSnapshot();
  content::WebContents* active_wc =
      observed_model_ ? observed_model_->GetActiveWebContents() : nullptr;
  const GURL& visible = active_wc ? active_wc->GetVisibleURL() : GURL::EmptyGURL();
  const GURL& url = (active_wc && !visible.is_valid())
                        ? active_wc->GetLastCommittedURL()
                        : visible;
  const int old_percent = static_cast<int>(
      std::lround(blink::ZoomLevelToZoomFactor(old_zoom_level) * 100.0));
  const int new_percent = static_cast<int>(
      std::lround(blink::ZoomLevelToZoomFactor(new_zoom_level) * 100.0));
  ZoomToastInput input;
  input.is_active_tab = (active_wc != nullptr && wc == active_wc);
  input.is_active_host_window = IsActiveHostWindow();
  input.is_empty_placeholder = IsEmptyPlaceholderTab(active_wc);
  input.is_blank_or_internal_ntp = !url.is_valid() || url.IsAboutBlank() ||
                                   IsAboutBlankSpec(url.spec()) ||
                                   IsInternalNewTabUrlSpec(url.spec());
  input.is_pdf_document =
      active_wc && IsPdfMimeType(active_wc->GetContentsMimeType());
  input.has_persistent_zoom_indicator = false;
  input.sidebar_collapsed =
      state_controller_ && state_controller_->IsCollapsed();
  input.can_show_bubble = can_show_bubble;
  input.old_zoom_percent = old_percent;
  input.new_zoom_percent = new_percent;
  if (ShouldShowZoomToast(input)) {
    ShowToastIfActive(FormatZoomToast(new_percent));
  }
}

void ZanInvarSidebar::MarkExplicitSidebarToggle(bool target_collapsed) {
  zan::MarkExplicitSidebarToggle(collapse_toast_state_, target_collapsed);
}

void ZanInvarSidebar::OnSidebarCollapseChanged(
    bool now_collapsed_or_collapsing) {
  HideDownloadDock();
  if (now_collapsed_or_collapsing && shell_view_ && shell_view_->overlay()) {
    auto weak = weak_factory_.GetWeakPtr();
    shell_view_->overlay()->DismissPopup();
    if (!weak)
      return;
  }
  const bool is_fullscreen = shell_view_ && shell_view_->GetWidget() &&
                             shell_view_->GetWidget()->IsFullscreen();
  if (ShouldShowSidebarHiddenToast(collapse_toast_state_,
                                   now_collapsed_or_collapsing,
                                   IsActiveHostWindow(), is_fullscreen)) {
#if BUILDFLAG(IS_MAC)
    constexpr bool kIsMac = true;
#else
    constexpr bool kIsMac = false;
#endif
    ShowToastIfActive(FormatSidebarHiddenToast(kIsMac));
  }
  PushSnapshot();
}

void ZanInvarSidebar::ShowToastIfActive(const std::string& message,
                                        base::OnceClosure undo) {
  if (message.empty() || !shell_view_ || !IsActiveHostWindow()) {
    return;
  }
  if (undo) {
    shell_view_->ShowActionToast(message, kZanToastUndoAction, 0,
                                 std::move(undo));
  } else {
    shell_view_->ShowToast(message);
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
  if (selection.active_tab_changed()) {
    SyncDrmCommandStateForStrip(tab_strip_model, selection.old_contents,
                                selection.new_contents);
  }
  if (shell_view_ && shell_view_->overlay())
    shell_view_->overlay()->RefreshPopupMouseAccess();
  const std::string active_pid = GetActiveProfileId();
  if (change.type() == TabStripModelChange::kInserted ||
      change.type() == TabStripModelChange::kRemoved ||
      change.type() == TabStripModelChange::kReplaced) {
    if (BrowserWindowInterface* active = GetActiveBrowser()) {
      if (ZanSyncCoordinator* sync =
              ZanSyncCoordinator::ForProfile(active->GetProfile())) {
        sync->OnBrowseTabChanged();
      }
    }
  }
  auto weak_self = weak_factory_.GetWeakPtr();
  const std::string favicon_scope = GetFaviconScopeKey();
  bool favicon_pushed = false;
  bool inserted_real = false;
  if (change.type() == TabStripModelChange::kInserted) {
    if (auto* active = GetActiveBrowser()) {
      if (auto space = TakeRestoredWindowSpace(active)) {
        active_space_id_ = std::move(*space);
        if (!cached_spaces_.empty()) {
          ReconcileActiveSpaceId();
        }
      }
    }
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
      ReconcileImportedTabPlacement(active_pid, tid);
      if (const auto* placement = FindTabPlacement(active_pid, tid)) {
        RevivePin(active_pid, placement->pin_id);
      }
      SaveSessionTab(inserted.contents);
      if (surface_id_ > 0 &&
          SyncFaviconForWebContents(
              inserted.contents, favicon_scope,
              base::BindOnce(&ZanInvarSidebar::OnAsyncFaviconPushed,
                             weak_factory_.GetWeakPtr()))) {
        favicon_pushed = true;
      }
      if (tab_strip_model) {
        const int ins_idx =
            tab_strip_model->GetIndexOfWebContents(inserted.contents);
        if (ins_idx != TabStripModel::kNoTab &&
            tab_strip_model->IsTabPinned(ins_idx)) {
          SyncPinnedUrlForTab(tab_strip_model, ins_idx);
        }
      }
    }
    const auto& inserted_contents = change.GetInsert()->contents;
    if (shell_view_ && inserted_contents.size() == 1 &&
        inserted_contents[0].contents) {
      content::WebContents* ins_wc = inserted_contents[0].contents;
      content::WebContents* active_wc =
          tab_strip_model ? tab_strip_model->GetActiveWebContents() : nullptr;
      BrowserWindowInterface* active_browser = GetActiveBrowser();
      Profile* profile =
          active_browser ? active_browser->GetProfile() : nullptr;
      BackgroundTabToastInput toast_in;
      toast_in.is_insert = true;
      toast_in.inserted_count = static_cast<int>(inserted_contents.size());
      toast_in.active_tab_changed = selection.active_tab_changed();
      toast_in.inserted_is_placeholder = IsEmptyPlaceholderTab(ins_wc);
      toast_in.has_other_real_active_tab =
          active_wc && active_wc != ins_wc && !IsEmptyPlaceholderTab(active_wc);
      toast_in.is_normal_browser =
          active_browser &&
          active_browser->GetType() == BrowserWindowInterface::TYPE_NORMAL;
      toast_in.is_active_window = IsActiveHostWindow();
      toast_in.is_restoring_session =
          !profile || SessionRestore::IsRestoring(profile);
      toast_in.initial_snapshot_pushed = initial_snapshot_pushed_;
      toast_in.sidebar_collapsed =
          state_controller_ && state_controller_->IsCollapsed();
      if (!suppress_background_tab_toast_ && ShouldShowBackgroundTabToast(toast_in)) {
        const int bg_tab_id =
            sessions::SessionTabHelper::IdForTab(ins_wc).id();
        if (bg_tab_id > 0) {
          shell_view_->ShowActionToast(
              std::string(kZanBackgroundTabToastMessage), "switch_tab",
              bg_tab_id,
              base::BindOnce(&ZanInvarSidebar::ActivateTabById,
                             weak_factory_.GetWeakPtr(), bg_tab_id));
        }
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
      const bool active_still_placeholder =
          IsEmptyPlaceholderTab(tab_strip_model->GetActiveWebContents());
      if (ShouldPrunePlaceholderOnInsert(/*inserted_is_placeholder=*/false,
                                         !placeholder_wcs.empty(),
                                         active_still_placeholder)) {
        // Bind cleanup to the originating BrowserWindowInterface WeakPtr +
        // placeholder WeakPtrs (never a raw TabStripModel* or
        // `self->observed_model_`) so a Profile switch or member destruction
        // before the task runs is dangling-pointer-safe and prunes only the
        // originating model.
        BrowserWindowInterface* source_browser = nullptr;
        if (BrowserWindowInterface* active = GetActiveBrowser();
            active && active->GetTabStripModel() == tab_strip_model) {
          source_browser = active;
        } else if (browser_ && browser_->GetTabStripModel() == tab_strip_model) {
          source_browser = browser_;
        }
        if (source_browser) {
          base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
              FROM_HERE,
              base::BindOnce(
                  [](base::WeakPtr<ZanInvarSidebar> self,
                     base::WeakPtr<BrowserWindowInterface> target_browser,
                     std::vector<base::WeakPtr<content::WebContents>> phs) {
                    if (!self || !target_browser) {
                      return;
                    }
                    TabStripModel* target_model =
                        target_browser->GetTabStripModel();
                    if (!target_model) {
                      return;
                    }
                    int real_count = 0;
                    for (int i = 0; i < target_model->count(); ++i) {
                      if (!IsEmptyPlaceholderTab(
                              target_model->GetWebContentsAt(i))) {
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
                      const int idx =
                          target_model->GetIndexOfWebContents(ph.get());
                      if (idx != TabStripModel::kNoTab) {
                        target_model->CloseWebContentsAt(
                            idx, TabCloseTypes::CLOSE_NONE);
                      }
                    }
                  },
                  weak_factory_.GetWeakPtr(), source_browser->GetWeakPtr(),
                  std::move(placeholder_wcs)));
        }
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
        space_active_tabs_.OnTabReplaced(active_pid, old_id, new_id);
        ImportSessionTab(replace->new_contents, active_pid);
        SaveSessionTab(replace->new_contents);
      }
    }
    if (surface_id_ > 0 && replace->new_contents &&
        SyncFaviconForWebContents(
            replace->new_contents, favicon_scope,
            base::BindOnce(&ZanInvarSidebar::OnAsyncFaviconPushed,
                           weak_factory_.GetWeakPtr()))) {
      favicon_pushed = true;
    }
    RebindActiveSecurityObserver();
    RebindActiveContentSettingsObserver();
    RebindActiveZoomObserver();
  }
  if (selection.active_tab_changed()) {
    ZanInvarLoader::Get()->MarkAction(1);
    RebindActiveSecurityObserver();
    RebindActiveContentSettingsObserver();
    RebindActiveZoomObserver();
  }
  if (selection.active_tab_changed() && selection.new_contents) {
    if (BrowserWindowInterface* active = GetActiveBrowser();
        active && active->GetTabStripModel() == tab_strip_model) {
      if (change.type() != TabStripModelChange::kRemoved &&
          selection.old_contents &&
          !IsEmptyPlaceholderTab(selection.old_contents)) {
        RecordTabForSpaceIfValid(active_pid, EffectiveSpaceId(nullptr),
                                 selection.old_contents);
      }
      SyncSpaceToActivatedTab(active, tab_strip_model, selection.new_contents);
    }
    content::WebContents* activated = selection.new_contents;
    auto* placement = FindTabPlacement(
        ProfileIdFor(Profile::FromBrowserContext(activated->GetBrowserContext())),
        sessions::SessionTabHelper::IdForTab(activated).id());
    const bool asleep = placement && !placement->reset_from_url.empty();
    const bool wake_at_pin =
        placement && ConsumePinnedWakeReset(placement->reset_from_url,
                                            activated->GetVisibleURL().spec());
    if (asleep) {
      SaveSessionTab(activated);
    }
    if (wake_at_pin) {
      const GURL target(placement->pinned_url);
      if (target.is_valid() && target.SchemeIsHTTPOrHTTPS() &&
          target != activated->GetVisibleURL()) {
        activated->GetController().LoadURL(
            target, content::Referrer(), ui::PAGE_TRANSITION_AUTO_BOOKMARK,
            std::string());
        if (!weak_self) {
          return;
        }
      }
    }
    if (!IsEmptyPlaceholderTab(selection.new_contents) && tab_strip_model) {
      std::vector<base::WeakPtr<content::WebContents>> placeholder_wcs;
      for (int i = 0; i < tab_strip_model->count(); ++i) {
        content::WebContents* wc = tab_strip_model->GetWebContentsAt(i);
        if (IsEmptyPlaceholderTab(wc)) {
          placeholder_wcs.push_back(wc->GetWeakPtr());
        }
      }
      if (!placeholder_wcs.empty()) {
        BrowserWindowInterface* source_browser = nullptr;
        if (BrowserWindowInterface* active = GetActiveBrowser();
            active && active->GetTabStripModel() == tab_strip_model) {
          source_browser = active;
        } else if (browser_ &&
                   browser_->GetTabStripModel() == tab_strip_model) {
          source_browser = browser_;
        }
        if (source_browser) {
          base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
              FROM_HERE,
              base::BindOnce(
                  [](base::WeakPtr<ZanInvarSidebar> self,
                     base::WeakPtr<BrowserWindowInterface> target_browser,
                     std::vector<base::WeakPtr<content::WebContents>> phs) {
                    if (!self || !target_browser) {
                      return;
                    }
                    TabStripModel* target_model =
                        target_browser->GetTabStripModel();
                    if (!target_model ||
                        IsEmptyPlaceholderTab(
                            target_model->GetActiveWebContents())) {
                      return;
                    }
                    for (const auto& ph : phs) {
                      if (!ph || !IsEmptyPlaceholderTab(ph.get())) {
                        continue;
                      }
                      const int idx =
                          target_model->GetIndexOfWebContents(ph.get());
                      if (idx != TabStripModel::kNoTab) {
                        target_model->CloseWebContentsAt(
                            idx, TabCloseTypes::CLOSE_NONE);
                      }
                    }
                  },
                  weak_factory_.GetWeakPtr(), source_browser->GetWeakPtr(),
                  std::move(placeholder_wcs)));
        }
      }
    }
    if (weak_self && shell_view_) {
      if (shell_view_->overlay()) {
        shell_view_->overlay()->HideHostIntent("drmCard");
      }
      if (!weak_self) return;
      if (shell_view_) {
        std::vector<int> visible_tab_ids;
        const int active_tid =
            sessions::SessionTabHelper::IdForTab(selection.new_contents).id();
        if (active_tid > 0) {
          visible_tab_ids.push_back(active_tid);
        }
        if (tab_strip_model) {
          const int active_idx = tab_strip_model->active_index();
          if (active_idx != TabStripModel::kNoTab) {
            if (const auto split = tab_strip_model->GetSplitForTab(active_idx)) {
              for (int i = 0; i < tab_strip_model->count(); ++i) {
                if (tab_strip_model->GetSplitForTab(i) != split) continue;
                if (content::WebContents* wc =
                        tab_strip_model->GetWebContentsAt(i)) {
                  const int tid =
                      sessions::SessionTabHelper::IdForTab(wc).id();
                  if (tid > 0) visible_tab_ids.push_back(tid);
                }
              }
            }
          }
        }
        shell_view_->DismissDrmRetryToastIfNotVisible(visible_tab_ids);
        shell_view_->DismissToastIfActionTab(active_tid);
      }
    }
    if (surface_id_ > 0 &&
        SyncFaviconForWebContents(
            selection.new_contents, favicon_scope,
            base::BindOnce(&ZanInvarSidebar::OnAsyncFaviconPushed,
                           weak_factory_.GetWeakPtr()))) {
      favicon_pushed = true;
    }
  }
  (void)favicon_pushed;
  if (change.type() == TabStripModelChange::kRemoved) {
    auto p_it = tab_placements_by_profile_.find(active_pid);
    RecordRemovedTabsForUndo(change.GetRemove()->contents, active_pid,
                             tab_strip_model->closing_all());
    for (const auto& removed : change.GetRemove()->contents) {
      if (!removed.contents) {
        continue;
      }
      ForgetFaviconSource(removed.contents);
      RemoveTabMediaSessionObserver(
          reinterpret_cast<uintptr_t>(removed.contents.get()));
      const int tid =
          sessions::SessionTabHelper::IdForTab(removed.contents).id();
      if (shell_view_) {
        shell_view_->DismissToastIfActionTabRemoved(tid);
      }
      if (p_it != tab_placements_by_profile_.end()) {
        // A pin closed is gone from its Profile. One that goes with its window,
        // to another window, or with its Space (whose undo brings it back), is
        // not.
        if (auto pit = p_it->second.find(tid);
            pit != p_it->second.end() && !tab_strip_model->closing_all() &&
            suppress_close_tab_undo_depth_ == 0 &&
            removed.remove_reason == TabRemovedReason::kDeleted) {
          if (pit->second.pin_removed ||
              PendingRemovedPins().contains({active_pid, pit->second.pin_id})) {
            pin_sync_state_.erase({active_pid, pit->second.pin_id});
            failed_auto_titles_.erase({active_pid, pit->second.pin_id});
          } else {
            const bool confirmed =
                pit->second.pin_synced || !pit->second.pin_space.empty();
            ForgetPin(active_pid, pit->second.pin_id, confirmed);
          }
        }
        p_it->second.erase(tid);
      }
      space_active_tabs_.OnTabRemoved(active_pid, tid);
      CommitPendingArchive(
          tid, removed.remove_reason ==
                   TabRemovedReason::kInsertedIntoOtherTabStrip);
    }
  }
  PushSnapshot();
}

void ZanInvarSidebar::OnTabChangedAt(tabs::TabInterface* tab,
                                     TabChangeType /*change_type*/) {
  if (surface_id_ > 0 && tab) {
    SyncFaviconForWebContents(
        tab->GetContents(), GetFaviconScopeKey(),
        base::BindOnce(&ZanInvarSidebar::OnAsyncFaviconPushed,
                       weak_factory_.GetWeakPtr()));
  }
  if (tab) {
    EnsureTabMediaSessionObserved(tab->GetContents());
    KeepPinCurrent(tab);
  }
  ScheduleCoalescedSnapshot();
}

void ZanInvarSidebar::EnsureTabMediaSessionObserved(
    content::WebContents* wc) {
  if (!wc) {
    return;
  }
  const uintptr_t key = reinterpret_cast<uintptr_t>(wc);
  if (tab_media_observers_.contains(key)) {
    return;
  }
  if (auto* session = content::MediaSession::GetIfExists(wc)) {
    tab_media_observers_.emplace(
        key,
        std::make_unique<TabMediaSessionObserver>(wc, this, key, session));
  }
}

void ZanInvarSidebar::RemoveTabMediaSessionObserver(uintptr_t key) {
  tab_media_observers_.erase(key);
}

#if CHROME_VERSION_MAJOR >= 160
void ZanInvarSidebar::OnTabPinnedStateChanged(tabs::TabHandle tab_handle) {
  if (observed_model_) {
    const int idx = observed_model_->GetIndexOfTab(tab_handle.Get());
    if (idx != TabStripModel::kNoTab) {
      SyncPinnedUrlForTab(observed_model_, idx);
    }
  }
  PushSnapshot();
}

// M160 delivers mute and audibility changes separately from OnTabChangedAt.
void ZanInvarSidebar::OnTabAudioChanged(tabs::TabInterface* tab) {
  if (tab) {
    EnsureTabMediaSessionObserved(tab->GetContents());
  }
  ScheduleCoalescedSnapshot();
}
#else
void ZanInvarSidebar::OnTabPinnedStateChanged(tabs::TabInterface* /*tab*/,
                                              int index) {
  if (observed_model_ && index >= 0 && index < observed_model_->count()) {
    SyncPinnedUrlForTab(observed_model_, index);
  }
  PushSnapshot();
}
#endif

void ZanInvarSidebar::OnSplitTabChanged(const SplitTabChange& /*change*/) {
  if (shell_view_ && shell_view_->overlay())
    shell_view_->overlay()->RefreshPopupMouseAccess();
  PushSnapshot();
}

void ZanInvarSidebar::OnTabStripModelDestroyed(TabStripModel* tab_strip_model) {
  ClearPendingArchivesForModel(tab_strip_model);
  if (observed_model_ == tab_strip_model) {
    pending_close_undo_by_tid_.clear();
    active_zoom_observer_.reset();
    active_content_settings_observer_.reset();
    active_security_observer_.reset();
    observed_model_->RemoveObserver(this);
    observed_model_ = nullptr;
  }
}

void ZanInvarSidebar::OnProfileManagerDestroying() {
  active_content_settings_observer_.reset();
  profile_storage_observation_.Reset();
  profile_manager_observation_.Reset();
}

void ZanInvarSidebar::OnProfileAdded(const base::FilePath& /*profile_path*/) {
  PushSnapshot();
}

void ZanInvarSidebar::OnProfileWasRemoved(
    const base::FilePath& profile_path,
    const std::u16string& /*profile_name*/) {
  const std::string pid = profile_path.BaseName().AsUTF8Unsafe();
  if (!pid.empty()) {
    tab_undo_stack_.ClearProfile(pid);
    ForgetFaviconScope("p:" + pid);
  }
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
int32_t ZanInvarSidebar::OnUnhandledKeyThunk(void* host_ctx,
                                             uint32_t key_code,
                                             uint32_t mods) {
  if (!host_ctx) {
    return 0;
  }
  return static_cast<ZanInvarSidebar*>(host_ctx)->HandleUnhandledKey(key_code,
                                                                     mods)
             ? 1
             : 0;
}

// static
void ZanInvarSidebar::OnComposedThunk(void* host_ctx,
                                      int32_t /*surface_id*/,
                                      int32_t composed) {
  if (host_ctx) {
    static_cast<ZanInvarSidebar*>(host_ctx)->OnComposed(composed != 0);
  }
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
  if (parsed) {
    auto self = weak_factory_.GetWeakPtr();
    auto live = active_browser->GetWeakPtr();
    OpenHeldBackPins(active_browser, method, *parsed);
    if (!self || !live) {
      return;
    }
  }
  const base::DictValue empty_params;
  const base::DictValue& params = parsed ? *parsed : empty_params;

  if (method == "drmPromptDecision" || method == "drmSwitchToChromium" ||
      method == "drmRequestContainer" || method == "drmForgetChoice") {
    TabStripModel* active_model = active_browser->GetTabStripModel();
    content::WebContents* wc = nullptr;
    if (params.Find("tabId") != nullptr) {
      const std::optional<int> tab_id = params.FindInt("tabId");
      const auto idx =
          (active_model && tab_id) ? FindTabIndexById(active_model, *tab_id)
                                   : std::nullopt;
      if (!idx) {
        Reply(reply_surface_id, req_id, false, base::Value("tab_not_found"));
        return;
      }
      wc = active_model->GetWebContentsAt(*idx);
    } else {
      wc = active_model ? active_model->GetActiveWebContents() : nullptr;
    }
    auto* helper = wc ? ZanDrmTabHelper::FromWebContents(wc) : nullptr;
    if (!helper) {
      Reply(reply_surface_id, req_id, false, base::Value("drm_inactive"));
      return;
    }
    if (method == "drmPromptDecision") {
      const std::string* raw_choice = params.FindString("choice");
      const auto choice = raw_choice ? ParseDrmPromptChoice(*raw_choice)
                                     : std::nullopt;
      const std::optional<double> raw_id = params.FindDouble("promptId");
      const auto prompt_id =
          raw_id.has_value() ? ParseDrmPromptId(*raw_id) : std::nullopt;
      if (!choice.has_value() || !prompt_id.has_value()) {
        Reply(reply_surface_id, req_id, false, base::Value("invalid_prompt"));
        return;
      }
      if (!helper->OnPromptDecision(*choice, *prompt_id)) {
        Reply(reply_surface_id, req_id, false, base::Value("stale_prompt"));
        return;
      }
    } else if (method == "drmSwitchToChromium") {
      helper->OnUserSwitchToChromium();
    } else if (method == "drmForgetChoice") {
      helper->OnUserForgetChoice();
    } else {
      helper->OnUserRequestContainer();
    }
    Reply(reply_surface_id, req_id, true, base::Value(true));
    return;
  }

  if (method == "setSidebarTransientOpen") {
    const bool open = params.FindBool("open").value_or(false);
    if (!open) {
      app_menu_anchor_.reset();
    }
    transient_dismiss_.SetTransientOpen(open);
    if (shell_view_)
      shell_view_->SetSidebarTransientOpen(open);
    Reply(reply_surface_id, req_id, true, base::Value());
    return;
  }

  if (method == "downloadFlight") {
    const auto x = params.FindDouble("x"), y = params.FindDouble("y");
    const auto w = params.FindDouble("w"), h = params.FindDouble("h");
    // (a surface that is not the one on show has its button elsewhere)
    const bool ok = x && y && w && h && *w > 0.0 && *h > 0.0 &&
                    reply_surface_id == ActivePopupSurface().slot;
    if (ok) {
      // Never a surface attached from inside Invar's own call.
      base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE,
          base::BindOnce(&ZanInvarSidebar::FlyDownload,
                         weak_factory_.GetWeakPtr(),
                         gfx::ToEnclosingRect(gfx::RectF(
                             static_cast<float>(*x), static_cast<float>(*y),
                             static_cast<float>(*w), static_cast<float>(*h)))));
    }
    Reply(reply_surface_id, req_id, ok, base::Value(ok));
    return;
  }

  if (method == "spaceTipHide") {
    const uint64_t seq = ++space_tip_post_seq_;
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(
            [](base::WeakPtr<ZanInvarSidebar> self, uint64_t expected_seq) {
              if (!self || self->space_tip_post_seq_ != expected_seq)
                return;
              if (self->space_tip_)
                self->space_tip_->Hide();
            },
            weak_factory_.GetWeakPtr(), seq));
    Reply(reply_surface_id, req_id, true, base::Value());
    return;
  }

  if (method == "spaceTipShow") {
    const std::string* name = params.FindString("name");
    const std::optional<double> ax = params.FindDouble("x");
    const std::optional<double> ay = params.FindDouble("y");
    const std::optional<double> aw = params.FindDouble("w");
    const std::optional<double> ah = params.FindDouble("h");
    if (!name || name->empty() || !ax || !ay || !aw || !ah ||
        *aw <= 0.0 || *ah <= 0.0) {
      Reply(reply_surface_id, req_id, false, base::Value(false));
      return;
    }
    const std::string tip_name = *name;
    const std::string tip_profile =
        params.FindString("profile") ? *params.FindString("profile") : std::string();
    const std::string tip_key =
        params.FindString("key") ? *params.FindString("key") : tip_name;
    const bool dark = params.FindBool("dark").value_or(false);
    const bool prefer_top = params.FindBool("preferTop").value_or(true);
    const int max_card_w = params.FindInt("maxCardW").value_or(kSpaceTipMaxCardWidthDip);
    std::vector<std::string> caps;
    if (const base::ListValue* list = params.FindList("caps")) {
      for (const base::Value& item : *list) {
        if (item.is_string() && !item.GetString().empty()) {
          caps.push_back(item.GetString());
        }
      }
    }
    const int anchor_w = static_cast<int>(std::lround(*aw));
    const int anchor_h = static_cast<int>(std::lround(*ah));
    const gfx::Rect anchor_local(static_cast<int>(std::lround(*ax)),
                                 static_cast<int>(std::lround(*ay)),
                                 anchor_w > 1 ? anchor_w : 1,
                                 anchor_h > 1 ? anchor_h : 1);
    const uint64_t seq = ++space_tip_post_seq_;
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(
            [](base::WeakPtr<ZanInvarSidebar> self, uint64_t expected_seq,
               gfx::Rect anchor_local, std::string name, std::string profile,
               std::vector<std::string> caps, bool dark, int max_card_w,
               bool prefer_top, std::string tip_key) {
              if (!self || self->space_tip_post_seq_ != expected_seq)
                return;
              views::View* active_view = self->ActiveSidebarHostView();
              if (!active_view || !active_view->GetWidget() ||
                  !active_view->IsDrawn()) {
                if (self->space_tip_)
                  self->space_tip_->Hide();
                return;
              }
              views::Widget* browser_widget =
                  active_view->GetWidget()->GetTopLevelWidget();
              if (!browser_widget || browser_widget->IsClosed()) {
                if (self->space_tip_)
                  self->space_tip_->Hide();
                return;
              }
              const gfx::Point origin = self->SidebarOriginInScreen();
              gfx::Rect work_area = self->PopupScreenWorkArea();
              if (work_area.IsEmpty()) {
                if (self->space_tip_)
                  self->space_tip_->Hide();
                return;
              }
              work_area.Offset(origin.x(), origin.y());
              gfx::Rect anchor_screen = anchor_local;
              anchor_screen.Offset(origin.x(), origin.y());
              if (!self->space_tip_) {
                self->space_tip_ = std::make_unique<ZanSpaceTipWidget>();
              }
              self->space_tip_->Show(browser_widget, anchor_screen, work_area,
                                     name, profile, caps, dark, max_card_w,
                                     prefer_top, tip_key);
            },
            weak_factory_.GetWeakPtr(), seq, anchor_local, tip_name,
            tip_profile, std::move(caps), dark, max_card_w, prefer_top,
            tip_key));
    Reply(reply_surface_id, req_id, true, base::Value(true));
    return;
  }

  if (method == "popupGeometry" || method == "popupOpen" ||
      method == "popupUpdate" || method == "popupClose") {
    auto* overlay = shell_view_ ? shell_view_->overlay() : nullptr;
    if (!overlay || !parsed) {
      Reply(reply_surface_id, req_id, false, base::Value(false));
      return;
    }
    // Invar may invoke while it is building its tree. Surface creation,
    // hiding and snapshot delivery must run outside that callback.
    const PopupOrigin origin = CurrentPopupOrigin();
    const bool from_sidebar = reply_surface_id == origin.surface.slot;
    // Claim within the actual input callback, before posting the geometry
    // task. A direct A -> B handoff first issues the old popup's close.
    if (from_sidebar && (method == "popupGeometry" || method == "popupClose")) {
      NotePopupPointerRequestPlatform(NativePopupOpenerView());
    }
    const PopupCaller caller{from_sidebar ? origin.surface : overlay->surface(),
                             from_sidebar};
    if (caller.surface.slot != reply_surface_id || caller.surface.slot <= 0) {
      if (reply_surface_id > 0)
        Reply(reply_surface_id, req_id, false, base::Value(false));
      return;
    }
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(
            [](base::WeakPtr<ZanInvarSidebar> self, uint64_t revision,
               PopupOrigin origin, PopupCaller caller, uint64_t id,
               std::string method, base::DictValue params) {
              auto caller_is_live = [&] {
                return self && self->shell_view_ &&
                       self->shell_view_->overlay() &&
                       caller.IsLive(self->CurrentPopupOrigin().surface,
                                     self->shell_view_->overlay()->surface());
              };
              if (!caller_is_live())
                return;
              auto* w = self->shell_view_->overlay();
              base::Value result;
              if (revision == w->root_revision() &&
                  origin == self->CurrentPopupOrigin()) {
                result = w->HandlePopup(method, params, caller.surface, origin,
                                        self->PopupScreenWorkArea(),
                                        self->SidebarOriginInScreen());
                if (method == "popupGeometry" && !result.is_none())
                  w->ArmPendingSidebarPopupExpiry(origin);
              } else if (method == "popupOpen" &&
                         origin == self->CurrentPopupOrigin()) {
                if (const auto* pid = params.FindString("popupId");
                    pid && !pid->empty() &&
                    w->ConsumeCancelledPendingPopup(*pid)) {
                  result = base::Value("dismissed");
                }
              }
              if (caller_is_live()) {
                if (origin != self->CurrentPopupOrigin())
                  result = base::Value();
                const bool ok =
                    !result.is_none() &&
                    !(method == "popupOpen" && result.is_string() &&
                      result.GetString() == "dismissed");
                self->Reply(caller.surface.slot, id, ok, result);
              }
            },
            weak_factory_.GetWeakPtr(), overlay->root_revision(), origin,
            caller, req_id, method, std::move(*parsed)));
    return;
  }

  if (method == "setDefaultBrowser") {
    HandleSetDefaultBrowser(reply_surface_id, req_id,
                            active_browser->GetProfile());
    return;
  }

  if (method == "arcImportScan" || method == "arcImportPick" ||
      method == "arcImportRun" || method == "arcImportDismiss" ||
      method == "arcImportExtensions" ||
      method == "arcImportOpenFullDiskAccess") {
    // Looking only reads Arc; importing and putting away need the store read.
    Profile* prof = active_browser->GetProfile();
    const std::string pid = ProfileIdFor(prof);
    const bool writes = method == "arcImportRun" || method == "arcImportDismiss";
    std::string err;
    if (!prof || prof->IsOffTheRecord() || prof->IsGuestSession() ||
        !ZanSharedStore::IsSafeProfileId(pid) ||
        (writes && (!ProfileStoreWritable(prof, pid, &err) ||
                    cached_favorites_profile_id_ != pid))) {
      Reply(reply_surface_id, req_id, false,
            base::Value(err.empty() ? "profile_not_ready" : err));
      return;
    }
    if (!arc_import_) {
      // (progress reaches the sidebar, overlay and empty tab by snapshot)
      arc_import_ = std::make_unique<ZanArcImport>(
          base::BindRepeating(&ZanInvarSidebar::ScheduleCoalescedSnapshot,
                              weak_factory_.GetWeakPtr()));
    }
    ZanArcImport::OpenTabsWriter open_tabs_writer;
    if (method == "arcImportRun") {
      open_tabs_writer = base::BindOnce(
          [](base::WeakPtr<ZanInvarSidebar> self,
             base::WeakPtr<BrowserWindowInterface> target_browser,
             std::string target_profile_id,
             std::string target_space_id,
             const std::vector<arc::OpenTab>& tabs) -> arc::OpenTabsWriteResult {
            if (!self) {
              return {0, 0, 0, 0, "open_tabs_unavailable"};
            }
            return self->OpenImportedTabs(target_browser, target_profile_id,
                                          target_space_id, tabs);
          },
          weak_factory_.GetWeakPtr(), active_browser->GetWeakPtr(), pid,
          active_space_id_);
    }
    arc_import_->Handle(method, params, prof, pid, cached_favorites_,
                        browser_->GetWindow()
                            ? browser_->GetWindow()->GetNativeWindow()
                            : gfx::NativeWindow(),
                        model->GetActiveWebContents(),
                        base::BindOnce(&ZanInvarSidebar::ReplyForMount,
                                       weak_factory_.GetWeakPtr(),
                                       reply_surface_id, mount_gen_, req_id),
                        std::move(open_tabs_writer));
    return;
  }

  if (method == "setShortcutRecording") {
    const auto active = params.FindBool("active");
    if (!active) {
      Reply(reply_surface_id, req_id, false, base::Value("missing_active"));
      return;
    }
    SetShortcutRecordingActive(reinterpret_cast<uintptr_t>(this), *active);
    Reply(reply_surface_id, req_id, true, base::Value(true));
    return;
  }

  if (method == "setShortcut") {
    const auto* id = params.FindString("id");
    const auto* keys = params.FindString("keys");
    PrefService* local_state =
        g_browser_process ? g_browser_process->local_state() : nullptr;
    if (!local_state || !id || !keys) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_shortcut"));
      return;
    }
    SyncCustomShortcutsFromPrefs(local_state);
    std::vector<CustomShortcutOverride> next;
    std::string error;
    const bool is_mac =
#if BUILDFLAG(IS_MAC)
        true;
#else
        false;
#endif
    if (!ApplyCustomShortcutEdit(GetActiveCustomShortcutOverrides(), *id, *keys,
                                 is_mac, &next, &error)) {
      Reply(reply_surface_id, req_id, false,
            base::Value(error.empty() ? "invalid_shortcut" : error));
      return;
    }
    base::DictValue dict;
    for (const auto& ov : next) {
      dict.Set(std::string(CustomShortcutId(ov.command)),
               FormatCustomShortcutChord(ov.chord));
    }
    local_state->SetDict(kCustomShortcutsPref, std::move(dict));
    SetActiveCustomShortcutOverrides(std::move(next));
    ScheduleCoalescedSnapshot();
    Reply(reply_surface_id, req_id, true, base::Value(true));
    return;
  }

  if (method == "resetShortcuts") {
    PrefService* local_state =
        g_browser_process ? g_browser_process->local_state() : nullptr;
    if (!local_state) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_pref"));
      return;
    }
    local_state->ClearPref(kCustomShortcutsPref);
    SetActiveCustomShortcutOverrides({});
    ScheduleCoalescedSnapshot();
    Reply(reply_surface_id, req_id, true, base::Value(true));
    return;
  }

  if (method == "setPref") {
    const auto* key = params.FindString("key");
    if (key && *key == kWindowCloseTabPolicyPref) {
      const auto* str_value = params.FindString("value");
      PrefService* local_state =
          g_browser_process ? g_browser_process->local_state() : nullptr;
      if (!local_state || !str_value ||
          !IsValidWindowCloseTabPolicyString(*str_value)) {
        Reply(reply_surface_id, req_id, false, base::Value("invalid_pref"));
        return;
      }
      local_state->SetString(kWindowCloseTabPolicyPref, *str_value);
      Reply(reply_surface_id, req_id, true, base::Value(true));
      return;
    }
    if (key && *key == kAutoArchiveTabsAfterPref) {
      const auto* str_value = params.FindString("value");
      auto* prefs = TopToolbarPrefsFor(active_browser->GetProfile());
      if (!prefs || !prefs->FindPreference(kAutoArchiveTabsAfterPref) ||
          !str_value || !IsValidAutoArchiveTabsAfterString(*str_value)) {
        Reply(reply_surface_id, req_id, false, base::Value("invalid_pref"));
        return;
      }
      prefs->SetString(kAutoArchiveTabsAfterPref, *str_value);
      Reply(reply_surface_id, req_id, true, base::Value(true));
      return;
    }
    const auto value = params.FindBool("value");
    if (key && *key == kCrashReportingEnabledPref && value) {
      PrefService* local_state =
          g_browser_process ? g_browser_process->local_state() : nullptr;
      if (!local_state) {
        Reply(reply_surface_id, req_id, false, base::Value("invalid_pref"));
        return;
      }
      const bool sentinel_ok =
          ApplyCrashReportingPreference(*value, /*force_sync=*/true);
      if (!*value && !sentinel_ok) {
        Reply(reply_surface_id, req_id, false,
              base::Value("sentinel_sync_failed"));
        return;
      }
      local_state->SetBoolean(kCrashReportingEnabledPref, *value);
      Reply(reply_surface_id, req_id, true, base::Value(true));
      return;
    }
    auto* prefs = TopToolbarPrefsFor(active_browser->GetProfile());
    if (!prefs || !key || *key != kLittleZanExternalLinks || !value) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_pref"));
      return;
    }
    prefs->SetBoolean(kLittleZanExternalLinks, *value);
    Reply(reply_surface_id, req_id, true, base::Value(true));
    return;
  }

  if (method == "setTopToolbarVisible") {
    auto visible = params.FindBool("visible");
    if (!visible) {
      Reply(reply_surface_id, req_id, false, base::Value("missing_visible"));
      return;
    }
    bool ok = true;
    if (PrefService* prefs = TopToolbarPrefsFor(active_browser->GetProfile())) {
      prefs->SetBoolean(kTopToolbarVisiblePref, *visible);
    } else {
      // Private windows keep this choice only for their lifetime; record the
      // preferred state before effective right-side forcing so switching back
      // to Left restores it.
      SetTopToolbarPreferredVisibleForBrowser(browser_, *visible);
      const bool effective = IsEffectiveTopToolbarVisible(
          *visible, shell_view_ && shell_view_->IsRightSideHostCapEnabled(),
          IsSidebarSideRightPreferredForBrowser(browser_));
      ok = SetTopToolbarVisible(browser_, effective);
      PushSnapshot();
    }
    Reply(reply_surface_id, req_id, ok, base::Value(ok));
    return;
  }

  if (method == "setSidebarWidth") {
    auto width = params.FindInt("width");
    const bool flying = shell_view_ && shell_view_->flyout_layout_active();
    if (!width || (flying ? *width <= 0 : (*width < zan::kZanSidebarUncollapsedMinWidthDip || *width > 520))) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_width"));
      return;
    }
    const auto saved = shell_view_ ? shell_view_->ResizeSidebarToWidth(*width)
                                   : std::nullopt;
    PushSnapshot();
    Reply(reply_surface_id, req_id, saved.has_value(),
          saved && flying ? base::Value(*saved) : base::Value(saved.has_value()));
    return;
  }

  if (method == "focusSidebar") {
    // A field opened in the sidebar by no press there: the window went to
    // another Space for it, and the tab shown there took the keys. Given only
    // while this window (or its Profile's member over it) has them.
    views::Widget* window =
        shell_view_ && shell_view_->GetWidget()
            ? shell_view_->GetWidget()->GetTopLevelWidget()
            : nullptr;
    if (window && !CanFocusPopupWindowPlatform(window)) {
      auto* manager = ZanWindowGroupManager::GetInstance();
      auto* group = manager ? manager->GetGroupForHost(browser_) : nullptr;
      auto* member = group ? group->GetActiveMemberWidget() : nullptr;
      auto weak = weak_factory_.GetWeakPtr();
      if (member && CanFocusPopupWindowPlatform(member)) {
        window->Activate();
        if (!weak) {
          return;
        }
      } else {
        window = nullptr;
      }
    }
    if (window) {
      auto weak = weak_factory_.GetWeakPtr();
      PreparePopupEscapeFocus(CurrentPopupOrigin());
      if (!weak) {
        return;
      }
    }
    Reply(reply_surface_id, req_id, true, base::Value(window != nullptr));
    return;
  }

  if (method == "setSidebarPush") {
    // A sidebar panel wider than the sidebar: the page moves aside by `extra`
    // (0: back) and keeps its size. Only what a docked sidebar can give is
    // given; the layout clamps it and the snapshot's `sidebarPushDocked` says
    // while it shows.
    auto extra = params.FindInt("extra");
    if (!extra || *extra < 0 || !shell_view_) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_extra"));
      return;
    }
    shell_view_->SetSidebarPush(*extra);
    Reply(reply_surface_id, req_id, true, base::Value(true));
    return;
  }

  if (method == "setSidebarMode") {
    const std::string* name = params.FindString("mode");
    if (!name || !IsSidebarModeName(*name)) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_mode"));
      return;
    }
    const SidebarMode mode = ParseSidebarMode(*name);
    if (PrefService* prefs = TopToolbarPrefsFor(browser_->GetProfile())) {
      prefs->SetString(kSidebarModePref, SidebarModeName(mode));
    }
    Reply(reply_surface_id, req_id, true, base::Value(true));
    return;
  }

  if (method == "setLibrarySection") {
    const std::string* name = params.FindString("section");
    if (!name || !IsLibrarySectionName(*name)) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_section"));
      return;
    }
    // (a private window keeps the section it shows only while it lives)
    PrefService* prefs = TopToolbarPrefsFor(browser_->GetProfile());
    if (prefs) {
      prefs->SetString(kLibrarySectionPref, *name);
    }
    if (*name == "devices") {
      if (BrowserWindowInterface* active = GetActiveBrowser()) {
        if (ZanSyncCoordinator* sync =
                ZanSyncCoordinator::ForProfile(active->GetProfile())) {
          sync->OnOtherDevicesOpened();
        }
      }
    }
    const bool kept = prefs != nullptr;
    Reply(reply_surface_id, req_id, kept, base::Value(kept));
    return;
  }

  if (method == "setCollapsedIconRail") {
    auto enabled = params.FindBool("enabled");
    if (!enabled) {
      Reply(reply_surface_id, req_id, false, base::Value("missing_enabled"));
      return;
    }
    if (PrefService* prefs = TopToolbarPrefsFor(browser_->GetProfile())) {
      prefs->SetBoolean(kCollapsedIconRailPref, *enabled);
    } else {
      SetCollapsedIconRailPreferredForBrowser(browser_, *enabled);
      RelayoutForCollapsedRail();
      PushSnapshot();
    }
    Reply(reply_surface_id, req_id, true, base::Value(true));
    return;
  }

  if (method == "setSidebarSide") {
    const std::string* side = params.FindString("side");
    const bool host_enabled =
        shell_view_ && shell_view_->IsRightSideHostCapEnabled();
    if (!side || !ShouldAcceptSetSidebarSide(host_enabled, *side)) {
      Reply(reply_surface_id, req_id, false,
            base::Value(host_enabled ? "invalid_side" : "unsupported"));
      return;
    }
    if (PrefService* prefs = TopToolbarPrefsFor(browser_->GetProfile())) {
      prefs->SetString(kSidebarSidePref, *side);
    } else {
      // Private/Guest windows keep side changes local to this window without
      // mutating the regular profile's persisted preference.
      SetSidebarSideRightPreferredForBrowser(
          browser_, ParseSidebarSide(*side) == SidebarSide::kRight);
      ApplyTopToolbarPreference();
      RelayoutForCollapsedRail();
      PushSnapshot();
    }
    Reply(reply_surface_id, req_id, true, base::Value(*side));
    return;
  }

  if (method == "sidebarMotionSettled") {
    const std::string* presentation = params.FindString("presentation");
    const auto settled_presentation =
        presentation ? ParseSidebarMotionSettledPresentation(*presentation)
                     : std::nullopt;
    if (!settled_presentation) {
      Reply(reply_surface_id, req_id, false,
            base::Value("invalid_presentation"));
      return;
    }
    if (shell_view_) {
      shell_view_->OnRailInPlaceMotionSettled(*settled_presentation);
    }
    Reply(reply_surface_id, req_id, true, base::Value(true));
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
               uint64_t gen, uint64_t rid, uint64_t seq,
               std::string requested_space_id, GURL url, Profile* loaded) {
              if (!self || !self->browser_) {
                return;
              }
              if (seq != self->show_profile_seq_) {
                self->ReplyForMount(reply_sid, gen, rid, true,
                                    base::Value(false));
                return;
              }
              if (!loaded) {
                self->ReplyForMount(reply_sid, gen, rid, false,
                                    base::Value("profile_load_failed"));
                return;
              }
              self->RecordCurrentSpaceActiveTab(self->GetActiveBrowser(),
                                                self->GetActiveProfileId(),
                                                self->EffectiveSpaceId(nullptr));
              self->CancelActiveTabDrag(/*immediate=*/true);
              ZanWindowGroup* group =
                  ZanWindowGroupManager::GetInstance()->GetOrCreateGroup(
                      self->browser_);
              const bool ok = group && group->ShowProfile(loaded, url);
              if (ok && !requested_space_id.empty()) {
                if (self->active_space_id_ != requested_space_id) {
                  self->RecordCurrentSpaceActiveTab(
                      self->GetActiveBrowser(), self->GetActiveProfileId(),
                      self->EffectiveSpaceId(nullptr));
                  self->CancelActiveTabDrag(/*immediate=*/true);
                  if (self->shell_view_) {
                    self->shell_view_->DismissActionToast();
                  }
                }
                self->active_space_id_ = requested_space_id;
              }
              self->RebindActiveTabStripObserver();
              if (self->active_space_id_.empty()) {
                self->ReconcileActiveSpaceId();
              }
              if (auto* active = self->GetActiveBrowser(); ok && active) {
                SaveWindowSpace(active, self->active_space_id_);
                if (!url.is_valid()) {
                  self->ActivateTabForActiveSpace(active);
                  if (!self) {
                    return;
                  }
                }
              }
              self->RefreshSharedStoreState();
              self->PushSnapshot();
              self->ReplyForMount(reply_sid, gen, rid, ok,
                                  ok ? base::Value(true)
                                     : base::Value("profile_switch_failed"));
            },
            weak_factory_.GetWeakPtr(), reply_surface_id, mount_gen_, req_id,
            seq,
            std::move(requested_space_id), std::move(initial_url)));
    return;
  }

  if (method == "activateTab") {
    auto weak = weak_factory_.GetWeakPtr();
    auto id = params.FindInt("id");
    auto idx = id ? FindTabIndexById(model, *id) : std::nullopt;
    if (!idx) {
      Reply(reply_surface_id, req_id, false, base::Value("tab_not_found"));
      return;
    }
#if BUILDFLAG(IS_WIN)
    const bool passive_sidebar_focused = [&]() {
      if (!shell_view_) {
        return false;
      }
      views::FocusManager* fm = shell_view_->GetFocusManager();
      const views::View* focused = fm ? fm->GetFocusedView() : nullptr;
      return focused && shell_view_->Contains(focused) &&
             !shell_view_->ShouldKeepFlyoutOpenForFocus(focused);
    }();
    if (*idx != model->active_index() && passive_sidebar_focused) {
      // Restore the outgoing tab's WebView focus before ActivateTabAt calls
      // StoreFocus(), so clicking a tab in the docked texture or remote
      // sidebar never stores the sidebar view as the outgoing tab's focus.
      RestoreWinFocusAfterChromeAction();
      if (!weak) {
        return;
      }
      active_browser = GetActiveBrowser();
      model = active_browser ? active_browser->GetTabStripModel() : nullptr;
      idx = model ? FindTabIndexById(model, *id) : std::nullopt;
      if (!model || !idx) {
        Reply(reply_surface_id, req_id, false, base::Value("tab_not_found"));
        return;
      }
    }
#endif
    if (*idx == model->active_index()) {
      if (SyncSpaceToActivatedTab(active_browser, model,
                                  model->GetWebContentsAt(*idx))) {
        PushSnapshot();
      }
    } else {
      model->ActivateTabAt(*idx);
    }
    if (!weak) {
      return;
    }
#if BUILDFLAG(IS_WIN)
    RestoreWinFocusAfterChromeAction();
    if (!weak) {
      return;
    }
    last_overlay_nav_committed_ = true;
#endif
    Reply(reply_surface_id, req_id, true, base::Value(true));
    return;
  }

  if (method == "createTab") {
    auto self = weak_factory_.GetWeakPtr();
    const std::string* url = params.FindString("url");
    const GURL target = url && !url->empty()
                            ? ResolveNavUrl(active_browser->GetProfile(), *url,
                                            ActiveSpaceSearchEngine())
                                  .url
                            : GURL();
    const std::string* folder_id = params.FindString("folderId");
    const bool want_pinned = params.FindBool("pinned").value_or(false) ||
                             (folder_id && !folder_id->empty());
    if (target.is_valid() && want_pinned) {
      const OpenPinnedResult res =
          OpenPinnedTabInPlace(active_browser, model, target.spec(), params);
      if (!self || res == OpenPinnedResult::kDetached) {
        return;
      }
      if (res == OpenPinnedResult::kFailed) {
        self->Reply(reply_surface_id, req_id, false,
                    base::Value("open_failed"));
        return;
      }
    } else if (target.is_valid()) {
      chrome::AddTabAt(active_browser, target,
                       model->IndexOfFirstNonPinnedTab(), true);
    } else if (shell_view_) {
      shell_view_->HandleBrowserShortcut("new_tab");
    }
    if (self) {
#if BUILDFLAG(IS_WIN)
      self->last_overlay_nav_committed_ = true;
#endif
      self->Reply(reply_surface_id, req_id, true, base::Value(true));
    }
    return;
  }

  if (method == "closeTab") {
    auto id = params.FindInt("id");
    auto idx = id ? FindTabIndexById(model, *id) : std::nullopt;
    if (!idx) {
      Reply(reply_surface_id, req_id, false, base::Value("tab_not_found"));
      return;
    }
    const bool force = params.FindBool("force").value_or(false);
    const PinnedCloseTrigger trigger =
        force ? PinnedCloseTrigger::kContextMenuClose
              : PinnedCloseTrigger::kSidebarRowClose;
    base::WeakPtr<ZanInvarSidebar> self = weak_factory_.GetWeakPtr();
    const bool ok =
        HandleCloseTabWithPolicy(active_browser, model, *idx, trigger);
    if (self) {
      self->Reply(reply_surface_id, req_id, ok, base::Value(ok));
    }
    return;
  }

  if (method == "unloadTab") {
    auto id = params.FindInt("id");
    auto idx = id ? FindTabIndexById(model, *id) : std::nullopt;
    if (!idx) {
      Reply(reply_surface_id, req_id, false, base::Value("tab_not_found"));
      return;
    }
    base::WeakPtr<ZanInvarSidebar> self = weak_factory_.GetWeakPtr();
    const bool ok = UnloadTabToPin(active_browser, model, *idx);
    if (self) {
      self->Reply(reply_surface_id, req_id, ok, base::Value(ok));
    }
    return;
  }

  if (method == "resetPinnedTab") {
    auto id = params.FindInt("id");
    auto idx = id ? FindTabIndexById(model, *id) : std::nullopt;
    if (!idx) {
      Reply(reply_surface_id, req_id, false, base::Value("tab_not_found"));
      return;
    }
    if (!model->IsTabPinned(*idx)) {
      Reply(reply_surface_id, req_id, false, base::Value("tab_not_pinned"));
      return;
    }
    content::WebContents* wc = model->GetWebContentsAt(*idx);
    const int tab_id = *id;
    std::string recorded_url;
    if (auto* placement = FindTabPlacement(GetActiveProfileId(), tab_id)) {
      placement->reset_from_url.clear();
      recorded_url = placement->pinned_url;
      SaveSessionTab(wc);
    }
    const std::string current_url =
        wc ? wc->GetVisibleURL().spec() : std::string();
    const bool discarded = IsTabDiscarded(wc);
    if (!ShouldExecuteResetPinnedTab(/*is_pinned=*/true, recorded_url,
                                     current_url, discarded)) {
      Reply(reply_surface_id, req_id, false, base::Value("nothing_to_reset"));
      return;
    }
    const GURL target(recorded_url);
    if (!target.is_valid() || !target.SchemeIsHTTPOrHTTPS()) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_pinned_url"));
      return;
    }
    base::WeakPtr<ZanInvarSidebar> self = weak_factory_.GetWeakPtr();
    base::WeakPtr<BrowserWindowInterface> target_browser =
        active_browser->GetWeakPtr();
    if (discarded || *idx != model->active_index()) {
      model->ActivateTabAt(*idx);
      if (!self || !target_browser ||
          target_browser->GetTabStripModel() != model) {
        return;
      }
    }
    const auto refreshed_idx = FindTabIndexById(model, tab_id);
    content::WebContents* target_wc =
        refreshed_idx ? model->GetWebContentsAt(*refreshed_idx) : nullptr;
    if (!target_wc) {
      self->Reply(reply_surface_id, req_id, false, base::Value("tab_not_found"));
      return;
    }
    target_wc->GetController().LoadURL(
        target, content::Referrer(), ui::PAGE_TRANSITION_AUTO_BOOKMARK,
        std::string());
    if (!self || !target_browser ||
        target_browser->GetTabStripModel() != model) {
      return;
    }
    self->PushSnapshot();
    self->Reply(reply_surface_id, req_id, true, base::Value(true));
    return;
  }

  if (method == "replacePinnedUrl" || method == "renamePinnedTab") {
    HandlePinEdit(model, method, params, reply_surface_id, req_id);
    return;
  }

  if (method == "batchTabs") {
    HandleTabBatch(model, params, reply_surface_id, req_id);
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
        ResolveNavUrl(active_browser->GetProfile(), *raw_url,
                      ActiveSpaceSearchEngine());
    if (!nav.url.is_valid()) {
      Reply(reply_surface_id, req_id, true, base::Value(false));
      return;
    }
    if (IsEmptyPlaceholderTab(wc)) {
      // Never mutate the invisible empty-window placeholder into a real tab;
      // open a fresh real tab and let OnTabStripModelChanged prune the
      // placeholder with CLOSE_NONE.
      chrome::AddTabAt(active_browser, nav.url, -1, /*foreground=*/true);
    } else {
      wc->GetController().LoadURL(nav.url, content::Referrer(), nav.transition,
                                  std::string());
    }
#if BUILDFLAG(IS_WIN)
    last_overlay_nav_committed_ = true;
#endif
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
    // Chromium silently consumes commands without a selected tab.
    // An empty placeholder is still a selected tab.
    if ((cmd_id == IDC_NEW_WINDOW || cmd_id == IDC_NEW_INCOGNITO_WINDOW) &&
        (!browser_ || !active_browser || !model ||
         model->active_index() == TabStripModel::kNoTab ||
         !IsWindowCommandEnabled(browser_, active_browser, cmd_id))) {
      Reply(reply_surface_id, req_id, false, base::Value("command_disabled"));
      return;
    }
    content::WebContents* active_wc = model ? model->GetActiveWebContents() : nullptr;
    bool has_other_real_tabs = false;
    if (model && IsEmptyPlaceholderTab(active_wc)) {
      for (int i = 0; i < model->count(); ++i) {
        content::WebContents* wc = model->GetWebContentsAt(i);
        if (wc && !IsEmptyPlaceholderTab(wc)) {
          has_other_real_tabs = true;
          break;
        }
      }
    }
    const EmptyTabCommandAction empty_action = DecideCommandOnEmptyPlaceholder(
        *cmd, IsEmptyPlaceholderTab(active_wc),
        /*close_window_with_empty=*/true, has_other_real_tabs);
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
    if (cmd_id == IDC_CLOSE_TAB && model &&
        model->active_index() != TabStripModel::kNoTab) {
      const int active_idx = model->active_index();
      content::WebContents* active_wc = model->GetWebContentsAt(active_idx);
      const bool is_essential =
          active_wc && IsTabBoundToEssential(
                           GetActiveProfileId(),
                           sessions::SessionTabHelper::IdForTab(active_wc).id());
      if (model->IsTabPinned(active_idx) || is_essential) {
        base::WeakPtr<ZanInvarSidebar> self = weak_factory_.GetWeakPtr();
        HandleCloseTabWithPolicy(active_browser, model, active_idx,
                                 PinnedCloseTrigger::kShortcut);
        if (self) {
          self->Reply(reply_surface_id, req_id, true, base::Value(true));
        }
        return;
      }
    }
    // Full screen sizes the Host's own top-level window; a Route D member is
    // a child laid over its content (zan_empty_tab_policy.h).
    BrowserWindowInterface* target =
        ExecutesOnHostWindow(*cmd) ? browser_.get() : active_browser;
    // Chromium DCHECKs a command is enabled before running it (Print under a
    // policy, Task Manager in a kiosk, Exit with no profile...).
    if (!target || !chrome::IsCommandEnabled(target, cmd_id)) {
      Reply(reply_surface_id, req_id, false, base::Value("command_disabled"));
      return;
    }
    // Exit and Full Screen can tear down or rebuild this window synchronously.
    base::WeakPtr<ZanInvarSidebar> self = weak_factory_.GetWeakPtr();
    ScopedBypassShortcutIntercept bypass;
    const bool executed = chrome::ExecuteCommand(target, cmd_id);
    if (self) {
      self->Reply(reply_surface_id, req_id, executed, base::Value(executed));
    }
    return;
  }

  if (method == "setSitePermission") {
    content::WebContents* active_wc =
        model ? model->GetActiveWebContents() : nullptr;
    if (!active_wc || IsEmptyPlaceholderTab(active_wc)) {
      Reply(reply_surface_id, req_id, false, base::Value("no_active_tab"));
      return;
    }
    const std::string* key_str = params.FindString("key");
    const std::string* state_str = params.FindString("state");
    const std::optional<SitePermissionKey> key =
        key_str ? ParseSitePermissionKey(*key_str) : std::nullopt;
    const std::optional<SitePermissionSetting> setting =
        state_str ? ParsePermissionSetting(*state_str) : std::nullopt;
    if (!key.has_value() || !setting.has_value()) {
      Reply(reply_surface_id, req_id, false,
            base::Value("invalid_site_permission"));
      return;
    }
    base::WeakPtr<ZanInvarSidebar> self = weak_factory_.GetWeakPtr();
    const bool ok = SetSitePermission(active_wc, *key, *setting);
    if (self) {
      if (ok) {
        self->PushSnapshot();
      }
      self->Reply(reply_surface_id, req_id, ok, base::Value(ok));
    }
    return;
  }

  const auto* action_param =
      method == "triggerPwaAction" ? params.FindString("action") : nullptr;
  const auto pwa_action =
      action_param ? ParseSitePwaAction(*action_param) : std::nullopt;
  const bool uninstall = pwa_action == SitePwaAction::kUninstall;
  if (method == "getSiteDataSummary" || method == "clearSiteData" ||
      method == "openCertificateViewer" || uninstall) {
    const PopupOrigin origin = CurrentPopupOrigin();
    auto* overlay = shell_view_ ? shell_view_->overlay() : nullptr;
    const bool sidebar = reply_surface_id == origin.surface.slot;
    const PopupSurface surface = sidebar ? origin.surface
                                 : overlay ? overlay->surface()
                                           : PopupSurface{};
    if (reply_surface_id <= 0 || surface.slot != reply_surface_id) {
      if (reply_surface_id > 0) {
        Reply(reply_surface_id, req_id, false, base::Value("invalid_surface"));
      }
      return;
    }
    auto* wc = model->GetActiveWebContents();
    if (!parsed || !wc || IsEmptyPlaceholderTab(wc) || !IsSiteWindowActive() ||
        !IsCurrentSiteDocument(wc)) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_site"));
      return;
    }
    auto live = base::BindRepeating(
        [](base::WeakPtr<ZanInvarSidebar> self, PopupCaller caller) {
          if (!self || !self->shell_view_) {
            return false;
          }
          auto* overlay = self->shell_view_->overlay();
          return caller.IsLive(self->CurrentPopupOrigin().surface,
                               overlay ? overlay->surface() : PopupSurface{});
        },
        weak_factory_.GetWeakPtr(), PopupCaller{surface, sidebar});
    auto current = base::BindRepeating(
        [](base::WeakPtr<ZanInvarSidebar> self, PopupOrigin origin,
           base::WeakPtr<BrowserWindowInterface> browser,
           base::WeakPtr<content::WebContents> tab,
           content::WeakDocumentPtr document, bool require_focus,
           base::RepeatingCallback<bool()> live) {
          if (!self || !browser || !tab || !live.Run() ||
              (require_focus && !self->IsSiteWindowActive()) ||
              self->CurrentPopupOrigin() != origin ||
              self->GetActiveBrowser() != browser.get()) {
            return false;
          }
          auto* strip = browser->GetTabStripModel();
          return strip && strip->GetActiveWebContents() == tab.get() &&
                 IsCurrentSiteDocument(tab.get()) &&
                 document.AsRenderFrameHostIfValid() ==
                     tab->GetPrimaryMainFrame();
        },
        weak_factory_.GetWeakPtr(), origin, active_browser->GetWeakPtr(),
        wc->GetWeakPtr(), wc->GetPrimaryMainFrame()->GetWeakDocumentPtr(),
        method != "openCertificateViewer", live);
    const bool clear = method == "clearSiteData";
    SiteReply done = base::BindOnce(
        [](base::WeakPtr<ZanInvarSidebar> self, int32_t surface, uint64_t gen,
           uint64_t id, base::RepeatingCallback<bool()> live,
           base::RepeatingCallback<bool()> current, bool refresh,
           base::Value result) {
          if (!self) {
            return;
          }
          if (refresh) {
            self->ScheduleCoalescedSnapshot();
          }
          if (!live.Run()) {
            return;
          }
          if (!current.Run()) {
            self->ReplyForMount(surface, gen, id, false,
                                base::Value("stale_site"));
          } else {
            self->ReplyForMount(surface, gen, id, !result.is_none(), result);
          }
        },
        weak_factory_.GetWeakPtr(), reply_surface_id, mount_gen_, req_id, live,
        current, clear || uninstall);
    if (method == "openCertificateViewer") {
      const bool opened = OpenCertificateViewer(wc);
      std::move(done).Run(opened ? base::Value(true) : base::Value());
    } else if (uninstall) {
      const auto* id = params.FindString("appId");
      UninstallSitePwa(wc, id ? *id : std::string(), std::move(done));
    } else {
      std::optional<std::string> confirmed;
      if (clear) {
        const auto* value = params.FindString("origin");
        confirmed = value ? *value : std::string();
      }
      RequestSiteData(wc, std::move(confirmed), std::move(current),
                      std::move(done));
    }
    return;
  }

  if (method == "triggerPwaAction") {
    content::WebContents* active_wc =
        model ? model->GetActiveWebContents() : nullptr;
    if (!active_wc || IsEmptyPlaceholderTab(active_wc)) {
      Reply(reply_surface_id, req_id, false, base::Value("no_active_tab"));
      return;
    }
    if (!pwa_action) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_pwa_action"));
      return;
    }
    const SitePwaInfo pwa = GetSitePwaState(active_wc);
    if (!CanTriggerSitePwaAction(pwa.state, *pwa_action)) {
      Reply(reply_surface_id, req_id, false,
            base::Value("pwa_action_unavailable"));
      return;
    }
    base::WeakPtr<ZanInvarSidebar> self = weak_factory_.GetWeakPtr();
    const bool ok = TriggerPwaAction(active_browser, *pwa_action);
    if (self) {
      if (ok) {
        self->ScheduleCoalescedSnapshot();
      }
      self->Reply(reply_surface_id, req_id, ok, base::Value(ok));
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
      const bool target_collapsed = ComputeNextCollapsedOnToggle(cur);
      MarkExplicitSidebarToggle(target_collapsed);
      state_controller_->RequestCollapse(target_collapsed);
      Reply(reply_surface_id, req_id, true, base::Value(true));
      return;
    }
    Reply(reply_surface_id, req_id, false, base::Value("no_state_controller"));
    return;
  }

  if (method == "setAddressAnchor") {
    // Only the sidebar's active surface lays out the capsule.
    const int active_slot = ActivePopupSurface().slot;
    if (active_slot <= 0 || reply_surface_id != active_slot) {
      Reply(reply_surface_id, req_id, false, base::Value(false));
      return;
    }
    const auto num = [&params](const char* key) {
      return params.FindDouble(key).value_or(0);
    };
    address_anchor_ = {num("x"), num("y"), num("w"), num("h")};
    Reply(reply_surface_id, req_id, true, base::Value(true));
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
      const uint32_t solid_argb = 0xFF000000u | (rc << 16) | (gc << 8) | bc;
      FrameThemeSpec spec = MakeSolidFrameTheme(solid_argb);
      spec.paper = params.FindBool("paper").value_or(false);
      spec.dark = params.FindBool("dark").value_or(false);
      spec.grain =
          std::clamp(params.FindDouble("grain").value_or(0.0), 0.0, 1.0);
      spec.translucent = params.FindBool("translucent").value_or(false);
      spec.alpha =
          std::clamp(params.FindDouble("alpha").value_or(1.0), 0.0, 1.0);
      spec.paper_alpha =
          (spec.translucent && !spec.paper && !spec.dark)
              ? std::clamp(params.FindDouble("paperAlpha").value_or(0.0), 0.0,
                           1.0)
              : 0.0;
      if (const base::ListValue* stops = params.FindList("stops");
          stops && !stops->empty()) {
        uint8_t count = 0;
        for (const base::Value& entry : *stops) {
          if (count >= kMaxFrameThemeStops) {
            break;
          }
          if (std::optional<int> rgb = entry.GetIfInt()) {
            spec.stops[count++] =
                0xFF000000u | (static_cast<uint32_t>(*rgb) & 0xFFFFFFu);
          }
        }
        if (count > 0) {
          spec.stop_count = count;
        }
      }
      SetFrameThemeForBrowser(browser_, spec);
      SyncWindowBackdropAppearance(browser_, spec.dark);
      Reply(reply_surface_id, req_id, true, base::Value(true));
      return;
    }
    Reply(reply_surface_id, req_id, false, base::Value("invalid_frame_color"));
    return;
  }

  if (method == "setThemeOverride") {
    // (Settings' Theme, for View › Appearance's tick in the macOS menu bar)
    const std::string* theme = params.FindString("theme");
    if (!theme || (*theme != "system" && *theme != "light" && *theme != "dark")) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_theme"));
      return;
    }
    MenuBarThemeOverride() = *theme;
    Reply(reply_surface_id, req_id, true, base::Value(true));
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
        RefreshDefaultBrowserStatusAsync();
      }
      const uint64_t boost_profile_revision = profile_revision_;
      const std::string boost_profile_id =
          (intent_copy == "boost") ? GetActiveProfileId() : std::string();
      // Post asynchronously out of the C-ABI invoke stack so switching or
      // creating the overlay surface never re-enters Invar inside a callback.
      base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE,
          base::BindOnce(
              [](base::WeakPtr<ZanInvarSidebar> self, std::string intent_v,
                 std::string scope_v, std::string query_v,
                 uint64_t expected_profile_rev,
                 std::string expected_profile_id) {
                if (!self || !self->shell_view_) {
                  return;
                }
                if (intent_v == "boost" &&
                    (self->profile_revision_ != expected_profile_rev ||
                     self->GetActiveProfileId() != expected_profile_id)) {
                  return;
                }
                self->shell_view_->ShowCommandOverlay(intent_v, scope_v,
                                                      query_v);
              },
              weak_factory_.GetWeakPtr(), intent_copy, scope_copy, query_copy,
              boost_profile_revision, boost_profile_id));
    }
    Reply(reply_surface_id, req_id, ok, base::Value(ok));
    return;
  }

  if (method == "closeSpaceThemeDraft") {
    // Create a Space left: only the theme editor on its draft closes (posted).
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(
                       [](base::WeakPtr<ZanInvarSidebar> self) {
                         if (self && self->shell_view_ &&
                             self->shell_view_->overlay()) {
                           self->shell_view_->overlay()->HideHostIntent(
                               "spaceThemeDraft");
                         }
                       },
                       weak_factory_.GetWeakPtr()));
    Reply(reply_surface_id, req_id, true, base::Value(true));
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
    const uint64_t expected_generation = omnibox_session_generation_;
    cached_omnibox_matches_ =
        omnibox_session_->Query(active_profile, active_pid,
                                ActiveSpaceSearchEngine(), seq, query,
                                is_new_tab);
    PrefetchFaviconsForMatchList(cached_omnibox_matches_);
    Reply(reply_surface_id, req_id, true, base::Value(true));
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(
            [](base::WeakPtr<ZanInvarSidebar> self,
               uint64_t expected_generation,
               uint64_t expected_seq) {
              if (!self || !self->shell_view_ ||
                  !ShouldDeliverOmniboxPostTask(
                      self->omnibox_session_generation_, expected_generation,
                      self->cached_omnibox_seq_, expected_seq,
                      self->shell_view_->IsOverlayShowing() ||
                          self->shell_view_->IsEmptyNtpShowing())) {
                return;
              }
              self->PushOmniboxUpdateToOverlay();
            },
            weak_factory_.GetWeakPtr(), expected_generation, seq));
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
    std::string to_copy = zan::ResolveSidebarCopyText(
        *text, params.FindBool("cleanUrl").value_or(false),
        params.FindBool("cleanUrlLines").value_or(false));
    ui::ScopedClipboardWriter(ui::ClipboardBuffer::kCopyPaste)
        .WriteText(base::UTF8ToUTF16(to_copy));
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
    auto weak = weak_factory_.GetWeakPtr();
    const bool toolbar = params.FindBool("topToolbar").value_or(false);
    if (toolbar && shell_view_->overlay()) {
      shell_view_->overlay()->HideHostIntent("siteControls");
      shell_view_->overlay()->HideHostIntent("drmCard");
    }
    if (!weak)
      return;
    views::View* anchor = toolbar ? TopToolbarPopupAnchor(browser_)
                                  : shell_view_->PrepareExtensionPopupAnchor(x, y, w, h);
    const bool ok = anchor && extensions_bridge_ &&
                    active_browser == GetActiveBrowser() &&
                    extensions_bridge_->TriggerAction(active_browser, *ext_id, anchor);
    if (weak)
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

  if (method == "openDownloadItem" || method == "showDownloadInFolder" ||
      method == "cancelDownload" || method == "pauseDownload" ||
      method == "resumeDownload" || method == "keepDownload" ||
      method == "discardDownload") {
    const std::optional<uint32_t> download_id = ParseDownloadIdParam(params);
    if (!download_id.has_value()) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_download_id"));
      return;
    }
    if (!download_observer_) SyncDownloadObserver();
    const bool ok = download_observer_->PerformAction(method, *download_id);
    Reply(reply_surface_id, req_id, ok,
          ok ? base::Value(true) : base::Value("download_action_failed"));
    return;
  }

  if (method == "startDownloadFileDrag") {
    const uint64_t gesture_seq = download_drag_pointer_.ActiveGestureSeq();
    if (gesture_seq == 0) {
      Reply(reply_surface_id, req_id, false,
            base::Value("download_drag_unavailable"));
      return;
    }
    const std::optional<uint32_t> download_id = ParseDownloadIdParam(params);
    if (!download_id.has_value()) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_download_id"));
      return;
    }
    if (!download_observer_) SyncDownloadObserver();
    // Stage 1: pure in-memory metadata check on UI thread (zero disk IO).
    auto target = download_observer_->ResolveDragTarget(*download_id);
    if (!target.has_value()) {
      Reply(reply_surface_id, req_id, false,
            base::Value("download_drag_unavailable"));
      return;
    }
    // Stage 2: probe target regular file off the UI thread, then revalidate.
    const base::FilePath probe_path = target->file_path;
    const base::FilePath expected_path = target->file_path;
    base::ThreadPool::PostTaskAndReplyWithResult(
        FROM_HERE,
        {base::MayBlock(), base::TaskPriority::USER_VISIBLE,
         base::TaskShutdownBehavior::SKIP_ON_SHUTDOWN},
        base::BindOnce(&ProbeDownloadDragFileOnWorker, probe_path),
        base::BindOnce(&ZanInvarSidebar::OnDownloadDragFileProbed,
                       weak_factory_.GetWeakPtr(), reply_surface_id, mount_gen_,
                       req_id, gesture_seq, *download_id, expected_path));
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
                       mount_gen_, req_id));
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
                       weak_factory_.GetWeakPtr(), reply_surface_id,
                       mount_gen_, req_id));
    return;
  }

  if (method == "syncSetFeatureEnabled") {
    ZanSyncCoordinator* sync =
        active_browser
            ? ZanSyncCoordinator::ForProfile(active_browser->GetProfile())
            : nullptr;
    const std::optional<bool> on = params.FindBool("enabled");
    if (!sync || !on.has_value()) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_request"));
      return;
    }
    sync->SetFeatureEnabled(
        *on, base::BindOnce(&ZanInvarSidebar::ReplyForMount,
                            weak_factory_.GetWeakPtr(), reply_surface_id,
                            mount_gen_, req_id));
    return;
  }

  if (method == "syncSetScope") {
    ZanSyncCoordinator* sync =
        active_browser
            ? ZanSyncCoordinator::ForProfile(active_browser->GetProfile())
            : nullptr;
    const std::string* scope = params.FindString("scope");
    const std::optional<bool> on = params.FindBool("enabled");
    if (!sync || !scope || !on.has_value()) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_scope"));
      return;
    }
    sync->SetScope(*scope, *on,
                   base::BindOnce(&ZanInvarSidebar::ReplyForMount,
                                  weak_factory_.GetWeakPtr(), reply_surface_id,
                                  mount_gen_, req_id));
    return;
  }

  if (method == "syncSignIn" || method == "syncNow" ||
      method == "syncDisconnect" || method == "syncDeleteCloudData") {
    ZanSyncCoordinator* sync =
        active_browser
            ? ZanSyncCoordinator::ForProfile(active_browser->GetProfile())
            : nullptr;
    if (!sync) {
      Reply(reply_surface_id, req_id, false, base::Value("sync_unavailable"));
      return;
    }
    std::string sub = "sync";
    bool confirm = false;
    std::string expected_email;
    if (method == "syncSignIn") {
      sub = "login";
    } else if (method == "syncDisconnect") {
      sub = "logout";
    } else if (method == "syncDeleteCloudData") {
      sub = "delete-remote";
      confirm = params.FindBool("confirm").value_or(false);
      if (const std::string* email = params.FindString("expectedEmail")) {
        expected_email = *email;
      }
    }
    sync->RunRpc(
        std::move(sub), confirm, std::move(expected_email),
        base::BindOnce(&ZanInvarSidebar::ReplyForMount,
                       weak_factory_.GetWeakPtr(), reply_surface_id, mount_gen_,
                       req_id));
    return;
  }

  if (method == "tabDragUpdate") {
    HandleTabDragUpdate(model, params, reply_surface_id, req_id);
    return;
  }

  if (method == "paneDragDropped") {
    const auto leaves = params.FindBool("leaves");
    if (!leaves) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_drop"));
      return;
    }
    auto self = weak_factory_.GetWeakPtr();
    AnswerPaneDrag(active_browser,
                   *leaves ? pane_drag::Answer::kLeaves
                   : params.FindBool("refused").value_or(false)
                       ? pane_drag::Answer::kRefused
                       : pane_drag::Answer::kStays);
    if (self) {
      Reply(reply_surface_id, req_id, true, base::Value(true));
    }
    return;
  }

  if (method == "pairSplitTabs") {
    HandlePairSplitTabs(model, params, reply_surface_id, req_id);
    return;
  }

  if (method == "unsplitTab") {
    HandleUnsplitTab(model, params, reply_surface_id, req_id);
    return;
  }

  if (method == "moveTab" && params.Find("unsplit") != nullptr) {
    const base::Value* unsplit_val = params.Find("unsplit");
    if (!unsplit_val->is_none()) {
      if (!unsplit_val->is_bool()) {
        Reply(reply_surface_id, req_id, false, base::Value("invalid_move"));
        return;
      }
      if (unsplit_val->GetBool()) {
        HandleUnsplitTab(model, params, reply_surface_id, req_id);
        return;
      }
    }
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
    } else if (auto ti = params.FindInt("toIndex"); ti && *ti >= 0) {
      to_index = *ti;  // (past the end, kept to it below)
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
    content::WebContents* mute_wc = model->GetWebContentsAt(*idx);
    const bool ok = ApplyUserDrmTabMuted(mute_wc, *muted);
    if (ok && mute_wc && ZanDrmTabHelper::FromWebContents(mute_wc)) {
      ScheduleCoalescedSnapshot();
    }
    Reply(reply_surface_id, req_id, ok, base::Value(ok));
    return;
  }

  if (method == "setTabMediaPlaying") {
    auto id = params.FindInt("id");
    auto playing = params.FindBool("playing");
    auto idx = id ? FindTabIndexById(model, *id) : std::nullopt;
    if (!idx) {
      Reply(reply_surface_id, req_id, false,
            base::Value("invalid_media_playing"));
      return;
    }
    content::WebContents* media_wc = model->GetWebContentsAt(*idx);
    if (auto* drm = media_wc ? ZanDrmTabHelper::FromWebContents(media_wc)
                             : nullptr;
        drm && drm->snapshot().in_container) {
      Reply(reply_surface_id, req_id, false, base::Value(false));
      return;
    }
    EnsureTabMediaSessionObserved(media_wc);
    const bool ok = SetTabMediaPlaying(media_wc, playing);
    if (ok) {
      ScheduleCoalescedSnapshot();
    }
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
        reply_surface_id, mount_gen_, req_id));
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
    const bool active_valid = active >= 0 && active < model->count();
    const bool active_placeholder =
        active_valid && IsEmptyPlaceholderTab(model->GetWebContentsAt(active));
    const bool target_placeholder =
        IsEmptyPlaceholderTab(model->GetWebContentsAt(*idx));
    const bool active_in_split =
        active_valid && model->GetSplitForTab(active).has_value();
    if (!active_valid || active_placeholder || target_placeholder ||
        active_in_split) {
      if (ShouldShowSplitLimitToast({
              .has_valid_active = active_valid,
              .active_is_placeholder = active_placeholder,
              .target_is_placeholder = target_placeholder,
              .active_already_in_split = active_in_split,
              .target_already_in_split = false,
          })) {
        ShowToastIfActive(FormatSplitLimitToast());
      }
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
        const bool opened =
            shell_view_ && shell_view_->HandleBrowserShortcut("new_tab");
        Reply(reply_surface_id, req_id, opened,
              opened ? base::Value(true) : base::Value("cannot_split"));
        return;
      }
    }
    const bool partner_valid = partner >= 0 && partner < model->count();
    const bool partner_in_split =
        partner_valid && model->GetSplitForTab(partner).has_value();
    const bool active_now_in_split =
        active_valid && model->GetSplitForTab(active).has_value();
    if (active_valid && partner_valid && partner != active &&
        !active_now_in_split && !partner_in_split) {
      model->AddToNewSplit({partner}, split_tabs::SplitTabVisualData(),
                           split_tabs::SplitTabCreatedSource::kToolbarButton);
      Reply(reply_surface_id, req_id, true, base::Value(true));
      return;
    }
    if (ShouldShowSplitLimitToast({
            .has_valid_active = active_valid,
            .active_is_placeholder = false,
            .target_is_placeholder = false,
            .active_already_in_split = active_now_in_split,
            .target_already_in_split = partner_in_split,
        })) {
      ShowToastIfActive(FormatSplitLimitToast());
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

  if (method == "setAutoPipEnabled") {
    auto enabled = params.FindBool("enabled");
    if (!enabled ||
        !SetAutoPipDefaultEnabled(active_browser->GetProfile(), *enabled)) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_auto_pip"));
      return;
    }
    PushSnapshot();
    Reply(reply_surface_id, req_id, true, base::Value(*enabled));
    return;
  }

  if (method == "selectFavorite" || method == "unloadFavorite" ||
      method == "resetFavorite" || method == "toggleFavoriteMute" ||
      method == "splitFavorite") {
    const std::string* id = params.FindString("id");
    if (!id || !IsValidEssentialId(*id)) {
      Reply(reply_surface_id, req_id, false, base::Value("missing_id"));
      return;
    }
    const std::string fav_id = *id;
    const std::string pid = GetActiveProfileId();
    if (cached_favorites_profile_id_ != pid) {
      Reply(reply_surface_id, req_id, false, base::Value("profile_not_ready"));
      return;
    }
    const std::optional<std::string> fav_url = FindFavoriteUrlById(fav_id);
    if (!fav_url) {
      Reply(reply_surface_id, req_id, false, base::Value("favorite_not_found"));
      return;
    }
    base::WeakPtr<ZanInvarSidebar> self = weak_factory_.GetWeakPtr();
    base::WeakPtr<BrowserWindowInterface> target_browser =
        active_browser->GetWeakPtr();
    auto alive = [&]() {
      return self && target_browser &&
             target_browser->GetTabStripModel() == model;
    };
    std::optional<int> bound_idx =
        FindBoundTabIndexForEssential(model, pid, fav_id);

    if (method == "selectFavorite") {
      const bool discarded =
          bound_idx && IsTabDiscarded(model->GetWebContentsAt(*bound_idx));
      const EssentialTabAction action =
          DecideEssentialClickAction(bound_idx.has_value(), discarded, *fav_url);
      if (action == EssentialTabAction::kIgnoreInvalid) {
        Reply(reply_surface_id, req_id, false, base::Value("invalid_url"));
        return;
      }
      if (action == EssentialTabAction::kActivateBoundTab ||
          action == EssentialTabAction::kWakeAndActivateBoundTab) {
        model->ActivateTabAt(*bound_idx);
        if (alive()) {
          self->PushSnapshot();
          self->Reply(reply_surface_id, req_id, true, base::Value(true));
        }
        return;
      }
      const GURL target(std::string(NormalizeEssentialUrl(*fav_url)));
      if (!target.is_valid() || !target.SchemeIsHTTPOrHTTPS()) {
        Reply(reply_surface_id, req_id, false, base::Value("invalid_url"));
        return;
      }
      content::WebContents* created_wc = chrome::AddAndReturnTabAt(
          active_browser, target, model->IndexOfFirstNonPinnedTab(),
          /*foreground=*/true);
      if (!alive()) {
        return;
      }
      const int ins_idx = created_wc ? model->GetIndexOfWebContents(created_wc)
                                     : TabStripModel::kNoTab;
      if (ins_idx == TabStripModel::kNoTab || ins_idx < 0 ||
          ins_idx >= model->count()) {
        if (alive()) {
          self->Reply(reply_surface_id, req_id, false,
                      base::Value("tab_create_failed"));
        }
        return;
      }
      BindTabToEssential(model, ins_idx, pid, fav_id, target.spec());
      if (alive()) {
        self->PushSnapshot();
        self->Reply(reply_surface_id, req_id, true, base::Value(true));
      }
      return;
    }

    if (method == "unloadFavorite") {
      if (!bound_idx) {
        Reply(reply_surface_id, req_id, false, base::Value("tab_not_found"));
        return;
      }
      const bool ok = UnloadTabAtIndex(active_browser, model, *bound_idx);
      if (self) {
        self->Reply(reply_surface_id, req_id, ok, base::Value(ok));
      }
      return;
    }

    if (method == "toggleFavoriteMute") {
      if (!bound_idx) {
        Reply(reply_surface_id, req_id, false, base::Value("tab_not_found"));
        return;
      }
      content::WebContents* wc = model->GetWebContentsAt(*bound_idx);
      const bool ok =
          wc && ApplyUserDrmTabMuted(wc, !EffectiveDrmTabMuted(wc));
      if (ok) {
        PushSnapshot();
      }
      Reply(reply_surface_id, req_id, ok, base::Value(ok));
      return;
    }

    if (method == "resetFavorite") {
      if (!bound_idx) {
        Reply(reply_surface_id, req_id, false, base::Value("tab_not_found"));
        return;
      }
      content::WebContents* wc = model->GetWebContentsAt(*bound_idx);
      const int tab_id = wc ? sessions::SessionTabHelper::IdForTab(wc).id() : -1;
      const std::string cur_url = wc ? wc->GetVisibleURL().spec() : std::string();
      const bool discarded = IsTabDiscarded(wc);
      if (!ShouldExecuteResetEssential(*fav_url, true, cur_url, discarded)) {
        Reply(reply_surface_id, req_id, false, base::Value("nothing_to_reset"));
        return;
      }
      const GURL target(std::string(NormalizeEssentialUrl(*fav_url)));
      if (!target.is_valid() || !target.SchemeIsHTTPOrHTTPS()) {
        Reply(reply_surface_id, req_id, false, base::Value("invalid_url"));
        return;
      }
      if (discarded || *bound_idx != model->active_index()) {
        model->ActivateTabAt(*bound_idx);
        if (!alive()) {
          return;
        }
      }
      const auto refreshed_idx = FindTabIndexById(model, tab_id);
      content::WebContents* target_wc =
          refreshed_idx ? model->GetWebContentsAt(*refreshed_idx) : nullptr;
      if (!target_wc) {
        self->Reply(reply_surface_id, req_id, false, base::Value("tab_not_found"));
        return;
      }
      target_wc->GetController().LoadURL(
          target, content::Referrer(), ui::PAGE_TRANSITION_AUTO_BOOKMARK,
          std::string());
      if (!alive()) {
        return;
      }
      self->PushSnapshot();
      self->Reply(reply_surface_id, req_id, true, base::Value(true));
      return;
    }

    if (method == "splitFavorite") {
      if (!bound_idx) {
        bound_idx = OpenFavoriteInBackground(active_browser, fav_id);
        if (!alive()) {
          return;
        }
      }
      const bool ok = bound_idx && ToggleSplitAtIndex(model, *bound_idx);
      if (alive()) {
        if (ok) {
          self->PushSnapshot();
        }
        self->Reply(reply_surface_id, req_id, ok,
                    ok ? base::Value(true) : base::Value("cannot_split"));
      }
      return;
    }
  }

  if (method == "addFavorite" || method == "removeFavorite" ||
      method == "reorderFavorites" || method == "releaseFavorite" ||
      method == "createFolder" || method == "toggleFolderCollapsed" ||
      method == "renameFolder" ||
      method == "deleteFolder" || method == "createLiveFolder" ||
      method == "refreshLiveFolder" || method == "dismissLiveItem" ||
      method == "moveTabToFolder" || method == "archiveTab" ||
      method == "clearToday" || method == "restoreArchivedTab") {
    Profile* prof = active_browser->GetProfile();
    const std::string pid = ProfileIdFor(prof);
    auto* store = ZanSharedStore::GetInstance();
    if (std::string err; !ProfileStoreWritable(prof, pid, &err)) {
      Reply(reply_surface_id, req_id, false, base::Value(err));
      return;
    }
    auto send_write_reply = base::BindOnce(
        [](base::WeakPtr<ZanInvarSidebar> self, int32_t sid, uint64_t gen,
           uint64_t rid, bool ok, uint64_t /*ver*/, std::string err,
           base::DictValue /*applied*/) {
          if (!self) {
            return;
          }
          self->ReplyForMount(
              sid, gen, rid, ok,
              ok ? base::Value(true) : base::Value(std::move(err)));
        },
        weak_factory_.GetWeakPtr(), reply_surface_id, mount_gen_, req_id);

    if (method == "reorderFavorites") {
      HandleReorderFavorites(params, reply_surface_id, req_id);
      return;
    }

    if (method == "releaseFavorite") {
      HandleReleaseFavorite(params, reply_surface_id, req_id);
      return;
    }

    if (method == "addFavorite") {
      std::string url;
      std::string title;
      int source_tab_id = params.FindInt("tabId").value_or(-1);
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
            if (source_tab_id <= 0) {
              source_tab_id = sessions::SessionTabHelper::IdForTab(wc).id();
            }
          }
        }
      }
      const std::string normalized_url(NormalizeEssentialUrl(url));
      if (normalized_url.empty() || IsBlankOrInternalNewTab(normalized_url)) {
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
              eu && *eu == normalized_url) {
            if (source_tab_id > 0) {
              if (const std::string* existing_id = d->FindString("id");
                  existing_id && IsValidEssentialId(*existing_id) &&
                  !FindBoundTabIndexForEssential(model, pid, *existing_id)) {
                if (auto sidx = FindTabIndexById(model, source_tab_id)) {
                  base::WeakPtr<ZanInvarSidebar> self =
                      weak_factory_.GetWeakPtr();
                  BindTabToEssential(model, *sidx, pid, *existing_id,
                                     normalized_url);
                  if (!self) {
                    return;
                  }
                  PushSnapshot();
                  if (!self) {
                    return;
                  }
                }
              }
            }
            Reply(reply_surface_id, req_id, true, base::Value(true));
            return;
          }
        }
      }
      if (cached_favorites_.size() >= kMaxEssentialsPerProfile) {
        Reply(reply_surface_id, req_id, false, base::Value("favorites_full"));
        return;
      }
      const std::string fav_id = FavoriteIdForUrl(normalized_url);
      base::DictValue fav;
      fav.Set("id", fav_id);
      fav.Set("url", normalized_url);
      fav.Set("title", title.empty() ? normalized_url : title);
      base::DictValue patch =
          MakeCollectionUpsertPatch("favorites", std::move(fav));
      // Before a Favorite, in the same write; else after them all.
      if (const std::string* before = params.FindString("beforeFavoriteId");
          before && FindFavorite(*before)) {
        base::ListValue order;
        for (const base::Value& item : cached_favorites_) {
          const std::string* id = item.GetDict().FindString("id");
          if (id && *id == *before) {
            order.Append(fav_id);
          }
          if (id) {
            order.Append(*id);
          }
        }
        patch.FindDict("__ops")->FindDict("favorites")->Set("order",
                                                            std::move(order));
      }
      store->WriteProfile(
          pid, std::move(patch),
          reinterpret_cast<uintptr_t>(this),
          base::BindOnce(
              [](base::WeakPtr<ZanInvarSidebar> self, int32_t sid, uint64_t gen,
                 uint64_t rid, std::string profile_id, std::string essential_id,
                 std::string essential_url, int tab_id, bool ok,
                 uint64_t /*ver*/, std::string err, base::DictValue applied) {
                if (!self) {
                  return;
                }
                self->TakeFavorites(profile_id, applied);
                if (ok && tab_id > 0 &&
                    self->GetActiveProfileId() == profile_id) {
                  if (BrowserWindowInterface* b = self->GetActiveBrowser()) {
                    if (TabStripModel* m = b->GetTabStripModel()) {
                      if (auto sidx = self->FindTabIndexById(m, tab_id)) {
                        self->BindTabToEssential(m, *sidx, profile_id,
                                                 essential_id, essential_url);
                        if (!self) {
                          return;
                        }
                        self->PushSnapshot();
                        if (!self) {
                          return;
                        }
                      }
                    }
                  }
                }
                self->ReplyForMount(
                    sid, gen, rid, ok,
                    ok ? base::Value(true) : base::Value(std::move(err)));
              },
              weak_factory_.GetWeakPtr(), reply_surface_id, mount_gen_, req_id,
              pid, fav_id, normalized_url, source_tab_id));
      return;
    }

    if (method == "removeFavorite") {
      const std::string* id = params.FindString("id");
      if (!id || id->empty()) {
        Reply(reply_surface_id, req_id, false, base::Value("missing_id"));
        return;
      }
      const std::string fav_id = *id;
      store->WriteProfile(
          pid, MakeCollectionRemovePatch("favorites", fav_id),
          reinterpret_cast<uintptr_t>(this),
          base::BindOnce(
              [](base::WeakPtr<ZanInvarSidebar> self, int32_t sid, uint64_t gen,
                 uint64_t rid, std::string profile_id, std::string essential_id,
                 bool ok, uint64_t /*ver*/, std::string err,
                 base::DictValue /*applied*/) {
                if (!self) {
                  return;
                }
                if (ok) {
                  self->UnbindEssentialTabs(profile_id, essential_id);
                  self->PushSnapshot();
                }
                self->ReplyForMount(
                    sid, gen, rid, ok,
                    ok ? base::Value(true) : base::Value(std::move(err)));
              },
              weak_factory_.GetWeakPtr(), reply_surface_id, mount_gen_, req_id,
              pid, fav_id));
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
      std::string space_id =
          (req_space && !req_space->empty()) ? *req_space : active_space_id_;
      const std::string* req_parent = params.FindString("parentId");
      std::string parent_id = req_parent ? *req_parent : std::string();
      if (!parent_id.empty()) {
        bool parent_found = false;
        if (cached_favorites_profile_id_ == pid) {
          for (const base::Value& fitem : cached_folders_) {
            if (const base::DictValue* fd = fitem.GetIfDict()) {
              const std::string* fid = fd->FindString("id");
              if (fid && *fid == parent_id) {
                parent_found = true;
                if (const std::string* psp = fd->FindString("spaceId");
                    psp && !psp->empty()) {
                  space_id = *psp;
                }
                break;
              }
            }
          }
        }
        if (!parent_found) {
          Reply(reply_surface_id, req_id, false,
                base::Value("folder_not_found"));
          return;
        }
      }
      base::DictValue folder;
      folder.Set("id", base::Uuid::GenerateRandomV4().AsLowercaseString());
      folder.Set("name", name);
      if (!space_id.empty()) {
        folder.Set("spaceId", space_id);
      }
      if (!parent_id.empty()) {
        folder.Set("parentId", parent_id);
      }
      folder.Set("collapsed", false);
      store->WriteProfile(
          pid, MakeCollectionUpsertPatch("folders", std::move(folder)),
          reinterpret_cast<uintptr_t>(this), std::move(send_write_reply));
      return;
    }

    if (method == "createLiveFolder") {
      // Made once its feed is read, with its name and what it holds.
      const std::string* typed = params.FindString("url");
      const std::string* type = params.FindString("type");
      const LiveSource source =
          type && *type == "github"
              ? LivePullRequests()
              : LiveSource{LiveFeedUrl(typed ? *typed : std::string())};
      auto* live = ZanLiveFolders::Get(prof);
      if (!source.url.is_valid() || !live) {
        Reply(reply_surface_id, req_id, false, base::Value("invalid_feed"));
        return;
      }
      const std::string* space = params.FindString("spaceId");
      live->Fetch(
          source,
          base::BindOnce(
              [](base::WeakPtr<ZanInvarSidebar> self, std::string profile_id,
                 std::string space_id, LiveSource source,
                 ZanSharedStore::WriteCallback done,
                 std::optional<LiveFeed> feed) {
                if (!self) {
                  return;
                }
                if (!feed) {
                  std::move(done).Run(false, 0,
                                      source.github
                                          ? "github_unavailable"
                                          : "invalid_feed",
                                      base::DictValue());
                  return;
                }
                ZanSharedStore::GetInstance()->WriteProfile(
                    profile_id,
                    MakeCollectionUpsertPatch(
                        "folders",
                        MakeLiveFolder(
                            base::Uuid::GenerateRandomV4().AsLowercaseString(),
                            space_id, source, std::move(*feed),
                            base::Time::Now())),
                    reinterpret_cast<uintptr_t>(self.get()), std::move(done));
              },
              weak_factory_.GetWeakPtr(), pid,
              space && !space->empty() ? *space : active_space_id_, source,
              std::move(send_write_reply)));
      return;
    }

    if (method == "refreshLiveFolder") {
      const std::string* id = params.FindString("id");
      auto* live = ZanLiveFolders::Get(prof);
      const bool ok = id && live && live->Refresh(*id);
      Reply(reply_surface_id, req_id, ok,
            ok ? base::Value(true) : base::Value("folder_not_found"));
      return;
    }

    if (method == "dismissLiveItem") {
      const std::string* folder_id = params.FindString("id");
      const std::string* item_id = params.FindString("itemId");
      base::DictValue* folder = nullptr;
      for (base::Value& fitem : cached_folders_) {
        base::DictValue* fd = fitem.GetIfDict();
        const std::string* fid = fd ? fd->FindString("id") : nullptr;
        if (fid && folder_id && *fid == *folder_id && fd->FindDict("live")) {
          folder = fd;
        }
      }
      if (!folder || !item_id || cached_favorites_profile_id_ != pid) {
        Reply(reply_surface_id, req_id, false, base::Value("folder_not_found"));
        return;
      }
      // (here at once: another taken out before this is written adds to it)
      base::ListValue dismissed = DismissedLiveItems(*folder, *item_id);
      folder->Set("liveDismissed", dismissed.Clone());
      store->WriteProfile(
          pid,
          MakeCollectionFieldPatch("folders", *folder_id, "liveDismissed",
                                   base::Value(std::move(dismissed))),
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

    if (method == "renameFolder") {
      const std::string* id = params.FindString("id");
      const std::string* raw_name = params.FindString("name");
      if (!id || id->empty() || cached_favorites_profile_id_ != pid) {
        Reply(reply_surface_id, req_id, false, base::Value("folder_not_found"));
        return;
      }
      std::string name = raw_name ? *raw_name : std::string();
      base::TrimWhitespaceASCII(name, base::TRIM_ALL, &name);
      if (name.empty()) {
        Reply(reply_surface_id, req_id, false, base::Value("missing_name"));
        return;
      }
      // Patch ONLY the `name` field on the single-threaded io_runner_ so a
      // stale window can never resurrect a deleted Folder or overwrite a
      // concurrent DeleteSpace spaceId / parentId / collapsed update.
      store->WriteProfile(
          pid,
          MakeCollectionFieldPatch("folders", *id, "name",
                                   base::Value(std::move(name))),
          reinterpret_cast<uintptr_t>(this), std::move(send_write_reply));
      return;
    }

    if (method == "deleteFolder") {
      const std::string* id = params.FindString("id");
      if (!id || id->empty()) {
        Reply(reply_surface_id, req_id, false, base::Value("missing_id"));
        return;
      }
      // Deleted as it is saved, its subfolders with it, on the store's FIFO
      // io_runner_ (a window that has not read them yet deletes them all the
      // same), and recorded for undo. `onlyIfEmpty` is its menu's Unpack,
      // which asked nothing as it saw nothing saved in it: with something put
      // in it since (another window's), nothing is deleted and it is asked
      // about instead.
      const std::optional<bool> seen_empty = params.FindBool("onlyIfEmpty");
      bool only_if_empty = seen_empty.value_or(false);
      // A UI library from before `onlyIfEmpty` (it is one without
      // ZAN_INVAR_CAP_FOLDER_DELETE_ASK) does not say what it saw: what this
      // window last read of the folder stands in. Holding something saved,
      // its deletion was asked about there (its dialog, or an older menu's
      // own confirm row) or is Settings' trash; else it goes only while
      // nothing is saved in it.
      if (!seen_empty && !ZanInvarLoader::ForSidebar()->HasCapability(
                             ZAN_INVAR_CAP_FOLDER_DELETE_ASK)) {
        bool holds = false;
        FindFolder(pid, *id, &holds);
        only_if_empty = !holds;
      }
      DeleteFolderForUser(pid, *id, only_if_empty, std::move(send_write_reply));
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
      base::WeakPtr<ZanInvarSidebar> self = weak_factory_.GetWeakPtr();
      base::WeakPtr<BrowserWindowInterface> target_browser =
          active_browser->GetWeakPtr();
      snapshot_batch_.Begin();
      PlaceTabInFolder(pid, tid, wc, space_id, folder_id);
      if (!folder_id.empty() && self && target_browser &&
          target_browser->GetTabStripModel() == model) {
        if (const auto pin_idx = FindTabIndexById(model, tid);
            pin_idx && !model->IsTabPinned(*pin_idx)) {
          model->SetTabPinned(*pin_idx, true);
          if (!self) {
            return;
          }
          if (target_browser && target_browser->GetTabStripModel() == model) {
            if (const auto updated_idx = FindTabIndexById(model, tid)) {
              SyncPinnedUrlForTab(model, *updated_idx);
            }
          }
        }
      }
      if (!self) {
        return;
      }
      if (snapshot_batch_.End()) {
        PushSnapshot();
        if (!self) {
          return;
        }
      }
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
      if (pending_archives_.contains(tid)) {
        Reply(reply_surface_id, req_id, false,
              base::Value("tab_archive_pending"));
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
      pending.mount_gen = mount_gen_;
      pending.req_id = req_id;
      pending.source_model = model;
      pending.observer = std::make_unique<PendingArchiveObserver>(wc, this, tid);
      pending_archives_[tid] = std::move(pending);
      EnsurePendingModelObserved(model);
      model->CloseWebContentsAt(
          *idx, TabCloseTypes::CLOSE_USER_GESTURE |
                    TabCloseTypes::CLOSE_CREATE_HISTORICAL_TAB);
      return;
    }

    if (method == "clearToday") {
      const base::ListValue* raw_ids = params.FindList("ids");
      std::vector<int> targets;
      std::set<int> seen;
      content::WebContents* active_wc = model->GetActiveWebContents();
      const int active_tid =
          active_wc ? sessions::SessionTabHelper::IdForTab(active_wc).id() : -1;
      if (raw_ids) {
        for (const base::Value& item : *raw_ids) {
          if (!item.is_int()) {
            continue;
          }
          const int tid = item.GetInt();
          if (tid <= 0 || tid == active_tid || !seen.insert(tid).second ||
              pending_archives_.contains(tid)) {
            continue;
          }
          if (auto idx = FindTabIndexById(model, tid);
              idx.has_value() && !model->IsTabPinned(*idx)) {
            targets.push_back(tid);
          }
        }
      }
      if (targets.empty()) {
        Reply(reply_surface_id, req_id, true, base::Value(0));
        return;
      }
      const uint64_t batch_id = next_clear_today_batch_id_++;
      clear_today_batches_[batch_id] = ClearTodayBatch{
          static_cast<int>(targets.size()), 0, model, pid};
      base::WeakPtr<ZanInvarSidebar> weak_self = weak_factory_.GetWeakPtr();
      for (int tid : targets) {
        if (!weak_self || !observed_model_ || observed_model_ != model) {
          break;
        }
        auto idx = FindTabIndexById(model, tid);
        if (!idx || *idx < 0 || *idx >= model->count()) {
          OnClearTodayTabSettled(batch_id, /*closed=*/false);
          continue;
        }
        content::WebContents* wc = model->GetWebContentsAt(*idx);
        const std::string url = wc ? wc->GetVisibleURL().spec() : std::string();
        const std::string title =
            wc ? base::UTF16ToUTF8(wc->GetTitle()) : std::string();
        std::string space_id = active_space_id_;
        if (auto p_it = tab_placements_by_profile_.find(pid);
            p_it != tab_placements_by_profile_.end()) {
          if (auto pit = p_it->second.find(tid);
              pit != p_it->second.end() && !pit->second.space_id.empty()) {
            space_id = pit->second.space_id;
          }
        }
        PendingArchive pending;
        pending.tab_id = tid;
        pending.profile_id = pid;
        pending.profile_path = prof->GetPath();
        pending.url = url;
        pending.title = title;
        pending.space_id = space_id;
        pending.reply_surface_id = -1;
        pending.req_id = 0;
        pending.clear_today_batch_id = batch_id;
        pending.archive_id =
            base::Uuid::GenerateRandomV4().AsLowercaseString();
        clear_today_batches_[batch_id].archive_ids.push_back(
            pending.archive_id);
        pending.source_model = model;
        pending.observer =
            std::make_unique<PendingArchiveObserver>(wc, this, tid);
        pending_archives_[tid] = std::move(pending);
        EnsurePendingModelObserved(model);
        model->CloseWebContentsAt(
            *idx, TabCloseTypes::CLOSE_USER_GESTURE |
                      TabCloseTypes::CLOSE_CREATE_HISTORICAL_TAB);
      }
      if (weak_self) {
        weak_self->Reply(reply_surface_id, req_id, true,
                         base::Value(static_cast<int>(targets.size())));
      }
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
#if BUILDFLAG(IS_WIN)
      last_overlay_nav_committed_ = true;
#endif
      // Remove from archivedTabs FIRST; verify __removed_archivedTabs proves
      // THIS call actually claimed the record (zero double-open across rapid
      // double-click or concurrent windows), and re-insert if no browser exists
      // to open the restored tab so the archive item is never lost.
      store->WriteProfile(
          pid, MakeCollectionRemovePatch("archivedTabs", *id),
          reinterpret_cast<uintptr_t>(this),
          base::BindOnce(
              [](base::WeakPtr<ZanInvarSidebar> self, int32_t sid, uint64_t gen,
                 uint64_t rid, std::string restore_pid,
                 base::FilePath restore_profile_path, std::string archive_id,
                 std::string restore_url, base::DictValue backup_item, bool ok,
                 uint64_t /*ver*/, std::string err, base::DictValue applied) {
                if (self) {
                  self->restoring_archive_ids_.erase(archive_id);
                }
                if (!ok) {
                  if (self) {
                    self->ReplyForMount(sid, gen, rid, false,
                                        base::Value(std::move(err)));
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
                    self->ReplyForMount(sid, gen, rid, false,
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
                    self->ReplyForMount(sid, gen, rid, false,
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
                  self->ReplyForMount(sid, gen, rid, true, base::Value(true));
                }
              },
              weak_factory_.GetWeakPtr(), reply_surface_id, mount_gen_, req_id,
              pid,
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
    if (method == "createSpace") {
      const std::string* raw_name = params.FindString("name");
      std::string name = raw_name ? *raw_name : std::string();
      if (std::string err = ValidateSpaceName(name); !err.empty()) {
        Reply(reply_surface_id, req_id, false, base::Value(std::move(err)));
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
      if (std::string err = SpaceOwnerRefusal(target_pid); !err.empty()) {
        Reply(reply_surface_id, req_id, false, base::Value(std::move(err)));
        return;
      }
      // (Create a Space's optional icon and theme, checked as updateSpaceTheme
      // checks a theme; the reply is the new Space's id, which the shell then
      // switches the window to)
      base::DictValue sp;
      if (const base::Value* raw_icon = params.Find("icon");
          raw_icon && !raw_icon->is_none()) {
        std::string icon = raw_icon->is_string()
                               ? NormalizeSpaceIcon(raw_icon->GetString())
                               : std::string();
        if (icon.empty()) {
          Reply(reply_surface_id, req_id, false,
                base::Value("invalid_space_icon"));
          return;
        }
        sp.Set("icon", std::move(icon));
      }
      if (const base::Value* raw_theme = params.Find("theme");
          raw_theme && !raw_theme->is_none()) {
        if (std::string err =
                ReadSpaceThemeFields(raw_theme->GetIfDict(), &sp);
            !err.empty()) {
          Reply(reply_surface_id, req_id, false, base::Value(std::move(err)));
          return;
        }
      }
      std::string new_id = base::Uuid::GenerateRandomV4().AsLowercaseString();
      sp.Set("id", new_id);
      sp.Set("name", name);
      sp.Set("profileId", target_pid);
      store->WriteGlobal(
          MakeCollectionUpsertPatch("spaces", std::move(sp)),
          reinterpret_cast<uintptr_t>(this),
          base::BindOnce(
              [](base::WeakPtr<ZanInvarSidebar> self, int32_t sid, uint64_t gen,
                 uint64_t rid, std::string new_id, bool ok, uint64_t /*ver*/,
                 std::string err, base::DictValue /*applied*/) {
                if (self) {
                  self->ReplyForMount(sid, gen, rid, ok,
                                      base::Value(ok ? std::move(new_id)
                                                     : std::move(err)));
                }
              },
              weak_factory_.GetWeakPtr(), reply_surface_id, mount_gen_, req_id,
              std::move(new_id)));
      return;
    }
    const std::string* id = params.FindString("id");
    if (!id || id->empty()) {
      Reply(reply_surface_id, req_id, false, base::Value("missing_id"));
      return;
    }
    // (what its undo needs of this window, taken before its tabs are closed)
    auto send_write_reply = base::BindOnce(
        [](base::WeakPtr<ZanInvarSidebar> self, int32_t sid, uint64_t gen,
           uint64_t rid, std::string undo_pid,
           zan::DeleteSpaceUndoRecord undo_record, bool ok, uint64_t /*ver*/,
           std::string err, base::DictValue applied) {
          if (!self) {
            return;
          }
          if (ok) {
            self->OnSpaceDeletedByUser(undo_pid, std::move(undo_record),
                                       applied);
          }
          self->ReplyForMount(
              sid, gen, rid, ok,
              ok ? base::Value(true) : base::Value(std::move(err)));
        },
        weak_factory_.GetWeakPtr(), reply_surface_id, mount_gen_, req_id,
        GetActiveProfileId(), CollectDeleteSpaceUndoRecord(*id));
    // Delegate atomically to ZanSharedStore::DeleteSpace on the FIFO io_runner_
    // so concurrent windows cannot delete the last Space and re-homing always
    // updates the Space's ACTUAL owner Profile on disk.
    store->DeleteSpace(*id, reinterpret_cast<uintptr_t>(this),
                       std::move(send_write_reply));
    return;
  }

  if (method == "moveSpaceIntoFolder") {
    // A Space of the Profile this window shows, turned into a folder of another
    // (ZanSharedStore::MoveSpaceIntoFolder): its tabs stay open, in the folder.
    const std::string* id = params.FindString("id");
    const std::string* to = params.FindString("toSpaceId");
    Profile* active_profile = active_browser->GetProfile();
    const std::string pid = ProfileIdFor(active_profile);
    if (std::string err; !ProfileStoreWritable(active_profile, pid, &err)) {
      Reply(reply_surface_id, req_id, false, base::Value(std::move(err)));
      return;
    }
    std::set<std::string> own_spaces;
    EffectiveSpaceId(&own_spaces);
    if (!id || !to || *id == *to || !own_spaces.contains(*id) ||
        !own_spaces.contains(*to)) {
      Reply(reply_surface_id, req_id, false, base::Value("space_not_found"));
      return;
    }
    zan::SpaceIntoFolderUndoRecord record;
    record.space_id = *id;
    ZanSharedStore::GetInstance()->MoveSpaceIntoFolder(
        *id, *to, base::Uuid::GenerateRandomV4().AsLowercaseString(),
        reinterpret_cast<uintptr_t>(this),
        base::BindOnce(
            [](base::WeakPtr<ZanInvarSidebar> self, int32_t sid, uint64_t gen,
               uint64_t rid, std::string undo_pid,
               zan::SpaceIntoFolderUndoRecord record, bool ok, uint64_t /*ver*/,
               std::string err, base::DictValue applied) {
              if (!self) {
                return;
              }
              const base::DictValue* snapshot =
                  applied.FindDict("deletedSnapshot");
              if (std::optional<std::string> json =
                      ok && snapshot ? base::WriteJson(*snapshot)
                                     : std::nullopt) {
                zan::TabUndoEntry entry;
                entry.kind = zan::TabUndoOpKind::kSpaceIntoFolder;
                entry.space_into_folder = std::move(record);
                entry.space_into_folder.snapshot_json = std::move(*json);
                self->tab_undo_stack_.Push(undo_pid, std::move(entry));
                // (undone only while the window shows its Profile)
                base::OnceClosure undo;
                if (self->GetActiveProfileId() == undo_pid) {
                  undo = base::BindOnce(
                      &ZanInvarSidebar::UndoDeletionBySerial, self, undo_pid,
                      self->tab_undo_stack_.TopSerial(undo_pid));
                }
                self->ShowToastIfActive(
                    zan::FormatSpaceIntoFolderToast(BUILDFLAG(IS_MAC)),
                    std::move(undo));
              }
              self->ReplyForMount(
                  sid, gen, rid, ok,
                  ok ? base::Value(true) : base::Value(std::move(err)));
            },
            weak_factory_.GetWeakPtr(), reply_surface_id, mount_gen_, req_id,
            pid, std::move(record)));
    return;
  }

  if (method == "setSpaceProfile") {
    // The Space this window shows, given to another Profile and shown there:
    // what is saved in it goes with it (ZanSharedStore::SetSpaceProfile), its
    // open tabs are opened again in that Profile (OnSpaceProfileSet).
    const std::string* id = params.FindString("id");
    const std::string* to = params.FindString("profileId");
    Profile* host_profile = browser_->GetProfile();
    Profile* active_profile = active_browser->GetProfile();
    if (!host_profile || host_profile->IsOffTheRecord() ||
        host_profile->IsGuestSession() || !active_profile ||
        active_profile->IsOffTheRecord() || active_profile->IsGuestSession() ||
        !ZanSharedStore::GetInstance()) {
      Reply(reply_surface_id, req_id, false,
            base::Value("global_store_unavailable"));
      return;
    }
    std::set<std::string> own_spaces;
    if (!id || EffectiveSpaceId(&own_spaces) != *id ||
        !own_spaces.contains(*id)) {
      Reply(reply_surface_id, req_id, false, base::Value("space_not_shown"));
      return;
    }
    if (!to || !ZanSharedStore::IsSafeProfileId(*to)) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_profile_id"));
      return;
    }
    std::string err;
    if (ProfileStoreWritable(active_profile, ProfileIdFor(active_profile),
                             &err)) {
      err = SpaceOwnerRefusal(*to);
    }
    if (!err.empty()) {
      Reply(reply_surface_id, req_id, false, base::Value(std::move(err)));
      return;
    }
    // (loaded first: a Profile that will not load is given nothing)
    ProfileManager* pm = g_browser_process->profile_manager();
    pm->LoadProfileByPath(
        FindProfileEntryById(pm, *to)->GetPath(), /*incognito=*/false,
        base::BindOnce(
            [](base::WeakPtr<ZanInvarSidebar> self, int32_t sid, uint64_t gen,
               uint64_t rid, std::string space_id, std::string profile_id,
               Profile* loaded) {
              if (!self || !self->browser_) {
                return;
              }
              // (what may have changed while it loaded; one move at a time)
              std::string err;
              if (!loaded || loaded->ShutdownStarted()) {
                err = "profile_load_failed";
              } else if (self->space_moving_ ||
                         self->EffectiveSpaceId(nullptr) != space_id) {
                err = "space_not_shown";
              } else if (BrowserWindowInterface* active =
                             self->GetActiveBrowser();
                         self->ProfileStoreWritable(
                             active ? active->GetProfile() : nullptr,
                             self->GetActiveProfileId(), &err)) {
                err = SpaceOwnerRefusal(profile_id);
              }
              if (!err.empty()) {
                self->ReplyForMount(sid, gen, rid, false,
                                    base::Value(std::move(err)));
                return;
              }
              self->space_moving_ = true;
              ZanSharedStore::GetInstance()->SetSpaceProfile(
                  space_id, profile_id, reinterpret_cast<uintptr_t>(self.get()),
                  base::BindOnce(
                      [](base::WeakPtr<ZanInvarSidebar> self, int32_t sid,
                         uint64_t gen, uint64_t rid,
                         base::WeakPtr<Profile> target, std::string space_id,
                         bool ok, uint64_t /*ver*/, std::string err,
                         base::DictValue applied) {
                        if (!self) {
                          return;
                        }
                        self->space_moving_ = false;
                        if (ok) {
                          self->OnSpaceProfileSet(space_id, target.get(),
                                                  applied);
                          if (!self) {
                            return;
                          }
                        }
                        self->ReplyForMount(
                            sid, gen, rid, ok,
                            ok ? base::Value(true) : base::Value(std::move(err)));
                      },
                      self, sid, gen, rid, loaded->GetWeakPtr(), space_id));
            },
            weak_factory_.GetWeakPtr(), reply_surface_id, mount_gen_, req_id,
            *id, *to));
    return;
  }

  if (method == "updateSpaceTheme" || method == "updateSpace" ||
      method == "setSpaceSearchEngine") {
    // Only patch the requested fields on the FIFO runner. A deleted Space
    // stays deleted, and a concurrent theme or name change is preserved.
    Profile* host_profile = browser_->GetProfile();
    Profile* active_profile = active_browser->GetProfile();
    const std::string active_pid = GetActiveProfileId();
    auto* store = ZanSharedStore::GetInstance();
    const std::string* id = params.FindString("id");
    std::vector<SpaceOwner> owners;
    for (const base::Value& item : cached_spaces_) {
      const base::DictValue* sp = item.GetIfDict();
      const std::string* sid = sp ? sp->FindString("id") : nullptr;
      if (sid) {
        owners.push_back(SpaceOwner{*sid, EffectiveSpaceProfileId(*sp)});
      }
    }
    std::string refusal = SpaceWriteRefusal(
        host_profile && !host_profile->IsOffTheRecord() &&
            !host_profile->IsGuestSession() && active_profile &&
            !active_profile->IsOffTheRecord() &&
            !active_profile->IsGuestSession() && store,
        id ? *id : std::string(), active_pid, owners);
    if (!refusal.empty()) {
      Reply(reply_surface_id, req_id, false, base::Value(std::move(refusal)));
      return;
    }
    base::DictValue fields;
    if (std::string err =
            method == "updateSpace" ? ReadSpaceEditFields(params, &fields)
            : method == "setSpaceSearchEngine"
                ? ReadSpaceSearchEngine(
                      params, SpaceSearchEngines(active_profile), &fields)
                : ReadSpaceThemeFields(params.FindDict("theme"), &fields);
        !err.empty()) {
      Reply(reply_surface_id, req_id, false, base::Value(std::move(err)));
      return;
    }
    store->WriteGlobal(
        MakeCollectionItemPatch("spaces", *id, std::move(fields), active_pid),
        reinterpret_cast<uintptr_t>(this),
        base::BindOnce(
            [](base::WeakPtr<ZanInvarSidebar> self, int32_t sid, uint64_t gen,
               uint64_t rid, bool ok, uint64_t /*ver*/, std::string err,
               base::DictValue applied) {
              if (self) {
                // WriteGlobal already notified all windows to refresh. Use the
                // committed list locally without waiting for the async read.
                if (ok) {
                  if (auto* spaces = applied.FindList("spaces")) {
                    self->cached_spaces_ = std::move(*spaces);
                  }
                  self->ScheduleCoalescedSnapshot();
                }
                self->ReplyForMount(sid, gen, rid, ok,
                                    ok ? base::Value(true)
                                       : base::Value(std::move(err)));
              }
            },
            weak_factory_.GetWeakPtr(), reply_surface_id, mount_gen_, req_id));
    return;
  }

  if (method == "reorderSpaces") {
    // The Profile in use's Spaces in a new order (`ids`), applied on the FIFO
    // runner among the places they hold then: a Space made or deleted by
    // another window meanwhile is neither lost nor brought back.
    Profile* host_profile = browser_->GetProfile();
    Profile* active_profile = active_browser->GetProfile();
    const std::string active_pid = GetActiveProfileId();
    auto* store = ZanSharedStore::GetInstance();
    const base::ListValue* ids = params.FindList("ids");
    if (!host_profile || host_profile->IsOffTheRecord() ||
        host_profile->IsGuestSession() || !active_profile ||
        active_profile->IsOffTheRecord() || active_profile->IsGuestSession() ||
        !store) {
      Reply(reply_surface_id, req_id, false,
            base::Value("global_store_unavailable"));
      return;
    }
    base::ListValue order;
    if (ids) {
      for (const base::Value& id : *ids) {
        if (const std::string* sid = id.GetIfString(); sid && !sid->empty()) {
          order.Append(*sid);
        }
      }
    }
    if (order.empty()) {
      Reply(reply_surface_id, req_id, false, base::Value("missing_ids"));
      return;
    }
    store->WriteGlobal(
        MakeCollectionOrderPatch("spaces", std::move(order), active_pid),
        reinterpret_cast<uintptr_t>(this),
        base::BindOnce(
            [](base::WeakPtr<ZanInvarSidebar> self, int32_t sid, uint64_t gen,
               uint64_t rid, bool ok, uint64_t /*ver*/, std::string err,
               base::DictValue applied) {
              if (self) {
                if (ok) {
                  if (auto* spaces = applied.FindList("spaces")) {
                    self->cached_spaces_ = std::move(*spaces);
                  }
                  self->ScheduleCoalescedSnapshot();
                }
                self->ReplyForMount(sid, gen, rid, ok,
                                    ok ? base::Value(true)
                                       : base::Value(std::move(err)));
              }
            },
            weak_factory_.GetWeakPtr(), reply_surface_id, mount_gen_, req_id));
    return;
  }

  if (method == "upsertAtcRule" || method == "toggleAtcRule" || method == "deleteAtcRule") {
    Profile* host_profile = browser_->GetProfile();
    if (!host_profile || host_profile->IsOffTheRecord() || host_profile->IsGuestSession()) {
      Reply(reply_surface_id, req_id, false, base::Value("off_the_record_disallowed"));
      return;
    }
    EnsureAtcStoreSubscribed();
    auto* store = ZanSharedStore::GetInstance();
    if (!store) { Reply(reply_surface_id, req_id, false, base::Value("store_unavailable")); return; }
    base::DictValue patch;
    if (method == "upsertAtcRule") {
      const std::string* raw_pattern = params.FindString("pattern");
      const std::string* target_space_id = params.FindString("targetSpaceId");
      if (!raw_pattern || !IsValidAtcPattern(*raw_pattern) || !target_space_id || target_space_id->empty()) {
        Reply(reply_surface_id, req_id, false, base::Value("invalid_atc_rule"));
        return;
      }
      std::string owner_profile_id;
      for (const base::Value& sp_item : cached_spaces_) {
        const base::DictValue* sp = sp_item.GetIfDict();
        const std::string* sid = sp ? sp->FindString("id") : nullptr;
        if (sid && *sid == *target_space_id) {
          const std::string* pid = sp->FindString("profileId");
          if (pid && IsValidAtcProfileId(*pid)) owner_profile_id = *pid;
          break;
        }
      }
      if (owner_profile_id.empty()) { Reply(reply_surface_id, req_id, false, base::Value("space_not_found")); return; }
      AtcMatchKind kind = AtcMatchKind::kContains;
      if (const base::Value* mt_val = params.Find("matchType")) {
        const std::optional<AtcMatchKind> parsed = mt_val->is_string() ? ParseAtcMatchKind(mt_val->GetString()) : std::nullopt;
        if (!parsed) { Reply(reply_surface_id, req_id, false, base::Value("invalid_atc_rule")); return; }
        kind = *parsed;
      }
      const std::string* raw_id = params.FindString("id");
      const std::string rule_id = (raw_id && !raw_id->empty()) ? *raw_id : ("atc-" + base::Uuid::GenerateRandomV4().AsLowercaseString());
      bool exists = false;
      if (raw_id && !raw_id->empty()) {
        for (const base::Value& item : cached_atc_rules_) {
          const base::DictValue* d = item.GetIfDict();
          const std::string* eid = d ? d->FindString("id") : nullptr;
          if (eid && *eid == *raw_id) { exists = true; break; }
        }
      }
      if (!exists && cached_atc_rules_.size() >= kMaxAtcRules) {
        Reply(reply_surface_id, req_id, false, base::Value("atc_limit_reached"));
        return;
      }
      bool enabled = true;
      if (const base::Value* en_val = params.Find("enabled")) {
        if (!en_val->is_bool()) { Reply(reply_surface_id, req_id, false, base::Value("invalid_atc_rule")); return; }
        enabled = en_val->GetBool();
      }
      AtcRule rule{rule_id, *target_space_id, {}, enabled, {{kind, std::string(atc_detail::TrimAscii(*raw_pattern))}}, owner_profile_id};
      patch = MakeCollectionUpsertPatch("atcRules", SerializeAtcRuleForStore(rule, owner_profile_id));
    } else if (method == "toggleAtcRule") {
      const std::string* id = params.FindString("id");
      const std::optional<bool> enabled = params.FindBool("enabled");
      if (!id || id->empty() || !enabled.has_value()) { Reply(reply_surface_id, req_id, false, base::Value("invalid_params")); return; }
      patch = MakeCollectionFieldPatch("atcRules", *id, "enabled", base::Value(*enabled));
    } else {
      const std::string* id = params.FindString("id");
      if (!id || id->empty()) { Reply(reply_surface_id, req_id, false, base::Value("missing_id")); return; }
      patch = MakeCollectionRemovePatch("atcRules", *id);
    }
    store->WriteGlobal(std::move(patch), reinterpret_cast<uintptr_t>(this),
        base::BindOnce([](base::WeakPtr<ZanInvarSidebar> self, int32_t sid, uint64_t gen, uint64_t rid,
                          bool ok, uint64_t, std::string err, base::DictValue applied) {
          if (ok) {
            if (const base::ListValue* rules = applied.FindList("atcRules")) {
              UpdateAtcRulesFromStorageCommit(*rules);
              if (self) self->cached_atc_rules_ = rules->Clone();
            }
          }
          if (!self) return;
          if (ok) self->ScheduleCoalescedSnapshot();
          self->ReplyForMount(sid, gen, rid, ok, ok ? base::Value(true) : base::Value(std::move(err)));
        }, weak_factory_.GetWeakPtr(), reply_surface_id, mount_gen_, req_id));
    return;
  }

  if (method == "getBoostCss" || method == "searchBoostCss") {
    Profile* prof = active_browser->GetProfile();
    const auto* requested_profile = params.FindString("profileId");
    if (!prof || prof->IsOffTheRecord() || prof->IsGuestSession() ||
        (requested_profile && *requested_profile != ProfileIdFor(prof))) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_boost_target"));
      return;
    }
    SyncBoostManager();
    if (method == "searchBoostCss") {
      const auto* query = params.FindString("query");
      Reply(reply_surface_id, req_id, query != nullptr,
            query ? base::Value(boost_manager_->SearchBoostCss(*query))
                  : base::Value("missing_query"));
    } else {
      const auto* requested_host = params.FindString("host");
      const std::string host =
          requested_host ? NormalizeBoostHost(*requested_host) : std::string();
      Reply(reply_surface_id, req_id, !host.empty(),
            host.empty() ? base::Value("invalid_host")
                         : base::Value(boost_manager_->GetBoostCss(host)));
    }
    return;
  }

  if (method == "saveBoost" || method == "toggleBoost" ||
      method == "deleteBoost" || method == "startBoostZap" ||
      method == "stopBoostZap" || method == "undoBoostZap" ||
      method == "resetBoostZaps") {
    SyncBoostManager();
    if (method == "stopBoostZap") {
      boost_manager_->StopZap();
      Reply(reply_surface_id, req_id, true, base::Value(true));
      return;
    }
    Profile* prof = active_browser->GetProfile();
    const std::string pid = ProfileIdFor(prof);
    if (std::string err; !ProfileStoreWritable(prof, pid, &err)) {
      Reply(reply_surface_id, req_id, false, base::Value(err));
      return;
    }
    if (method == "startBoostZap") {
      std::string err;
      const bool ok = boost_manager_->StartZap(&err);
      Reply(reply_surface_id, req_id, ok,
            ok ? base::Value(true) : base::Value(std::move(err)));
      return;
    }
    auto send_boost_reply = base::BindOnce(
        [](base::WeakPtr<ZanInvarSidebar> self, int32_t sid, uint64_t gen,
           uint64_t rid, bool ok, std::string err) {
          if (self) {
            self->ReplyForMount(
                sid, gen, rid, ok,
                ok ? base::Value(true) : base::Value(std::move(err)));
          }
        },
        weak_factory_.GetWeakPtr(), reply_surface_id, mount_gen_, req_id);
    if (method == "saveBoost") boost_manager_->SaveBoost(params, std::move(send_boost_reply));
    else if (method == "toggleBoost") boost_manager_->ToggleBoost(params, std::move(send_boost_reply));
    else if (method == "deleteBoost") boost_manager_->DeleteBoost(params, std::move(send_boost_reply));
    else if (method == "undoBoostZap") boost_manager_->UndoZap(params, std::move(send_boost_reply));
    else boost_manager_->ResetZaps(params, std::move(send_boost_reply));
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
            [](base::WeakPtr<ZanInvarSidebar> self, int32_t sid, uint64_t gen,
               uint64_t rid, Profile* created) {
              if (!self) {
                return;
              }
              if (!created) {
                self->ReplyForMount(sid, gen, rid, false,
                                    base::Value("create_profile_failed"));
                return;
              }
              self->PushSnapshot();
              base::DictValue info;
              info.Set("id", ProfileIdFor(created));
              self->ReplyForMount(sid, gen, rid, true,
                                  base::Value(std::move(info)));
            },
            weak_factory_.GetWeakPtr(), reply_surface_id, mount_gen_, req_id));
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
    ShowToastIfActive(FormatRenameToast(RenameTargetKind::kProfile));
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

void ZanInvarSidebar::StartAutoArchiveTimers() {
  StopAutoArchiveTimers();
  BrowserWindowInterface* active_browser = GetActiveBrowser();
  Profile* prof = active_browser ? active_browser->GetProfile() : nullptr;
  if (!prof || !prof->IsRegularProfile() || prof->IsOffTheRecord()) {
    return;
  }
  PrefService* prefs = TopToolbarPrefsFor(prof);
  if (!prefs || !prefs->FindPreference(kAutoArchiveTabsAfterPref)) {
    return;
  }
  if (ParseAutoArchiveTabsAfter(prefs->GetString(kAutoArchiveTabsAfterPref)) ==
      AutoArchiveTabsAfter::kOff) {
    return;
  }
  auto_archive_startup_timer_.Start(
      FROM_HERE, base::Seconds(kAutoArchiveStartupDelaySeconds),
      base::BindOnce(&ZanInvarSidebar::RunAutoArchivePass,
                     weak_factory_.GetWeakPtr()));
  auto_archive_sweep_timer_.Start(
      FROM_HERE, base::Seconds(kAutoArchiveSweepIntervalSeconds),
      base::BindRepeating(&ZanInvarSidebar::RunAutoArchivePass,
                          weak_factory_.GetWeakPtr()));
}

void ZanInvarSidebar::StopAutoArchiveTimers() {
  auto_archive_startup_timer_.Stop();
  auto_archive_sweep_timer_.Stop();
}

void ZanInvarSidebar::OnAutoArchivePrefChanged() {
  StartAutoArchiveTimers();
  ScheduleCoalescedSnapshot();
}

void ZanInvarSidebar::RunAutoArchivePass() {
  BrowserWindowInterface* active_browser = GetActiveBrowser();
  if (!active_browser) {
    return;
  }
  Profile* prof = active_browser->GetProfile();
  if (!prof || !prof->IsRegularProfile() || prof->IsOffTheRecord()) {
    return;
  }
  PrefService* prefs = TopToolbarPrefsFor(prof);
  if (!prefs || !prefs->FindPreference(kAutoArchiveTabsAfterPref)) {
    return;
  }
  const AutoArchiveTabsAfter policy =
      ParseAutoArchiveTabsAfter(prefs->GetString(kAutoArchiveTabsAfterPref));
  if (policy == AutoArchiveTabsAfter::kOff) {
    return;
  }
  TabStripModel* model = active_browser->GetTabStripModel();
  if (!model || model->count() <= 1) {
    return;
  }
  const int active_index = model->active_index();
  if (active_index < 0 || active_index >= model->count()) {
    return;
  }
  const std::string pid = ProfileIdFor(prof);
  if (std::string err; !ProfileStoreWritable(prof, pid, &err)) {
    return;
  }
  const std::optional<split_tabs::SplitTabId> active_split =
      model->GetSplitForTab(active_index);
  const auto p_it = tab_placements_by_profile_.find(pid);
  std::vector<AutoArchiveTabCandidate> candidates;
  candidates.reserve(static_cast<size_t>(model->count()));
  for (int i = 0; i < model->count(); ++i) {
    content::WebContents* wc = model->GetWebContentsAt(i);
    if (!wc) {
      continue;
    }
    const int tid = sessions::SessionTabHelper::IdForTab(wc).id();
    AutoArchiveTabCandidate c;
    c.tab_id = tid;
    c.is_placeholder = IsEmptyPlaceholderTab(wc);
    c.is_archive_pending = pending_archives_.contains(tid);
    c.is_pinned = model->IsTabPinned(i);
    c.is_active = (i == active_index);
    c.is_visible_in_split =
        active_split.has_value() && model->GetSplitForTab(i) == active_split;
    c.is_audible = wc->IsCurrentlyAudible();
    if (auto* drm = ZanDrmTabHelper::FromWebContents(wc);
        drm && drm->snapshot().in_container && drm->snapshot().is_audible) {
      c.is_audible = true;
    }
    if (!IsTabDiscarded(wc)) {
      c.needs_before_unload = wc->NeedToFireBeforeUnload();
      if (auto* session = content::MediaSession::GetIfExists(wc)) {
        if (auto info = session->GetMediaSessionInfoSync()) {
          c.is_playing_media =
              info->state !=
                  media_session::mojom::MediaSessionInfo::SessionState::
                      kInactive &&
              info->playback_state ==
                  media_session::mojom::MediaPlaybackState::kPlaying;
        }
      }
    }
    if (p_it != tab_placements_by_profile_.end()) {
      if (auto pit = p_it->second.find(tid); pit != p_it->second.end()) {
        c.is_in_folder = !pit->second.folder_id.empty();
        c.is_favorite = !pit->second.essential_id.empty();
      }
    }
    const base::Time last_active = wc->GetLastActiveTime();
    c.last_active_secs =
        last_active.is_null()
            ? 0
            : (last_active - base::Time::UnixEpoch()).InSeconds();
    candidates.push_back(c);
  }
  const int64_t now_secs =
      (base::Time::Now() - base::Time::UnixEpoch()).InSeconds();
  const std::vector<int> targets =
      SelectTabsForAutoArchive(policy, candidates, now_secs);
  if (targets.empty()) {
    return;
  }
  base::WeakPtr<ZanInvarSidebar> weak_self = weak_factory_.GetWeakPtr();
  for (int tid : targets) {
    if (!weak_self || !observed_model_ || observed_model_ != model) {
      break;
    }
    auto idx = FindTabIndexById(model, tid);
    if (!idx || *idx < 0 || *idx >= model->count() ||
        *idx == model->active_index() || model->IsTabPinned(*idx) ||
        pending_archives_.contains(tid)) {
      continue;
    }
    content::WebContents* wc = model->GetWebContentsAt(*idx);
    if (!wc || IsEmptyPlaceholderTab(wc) ||
        (!IsTabDiscarded(wc) && wc->NeedToFireBeforeUnload())) {
      continue;
    }
    std::string space_id = active_space_id_;
    if (auto pit_prof = tab_placements_by_profile_.find(pid);
        pit_prof != tab_placements_by_profile_.end()) {
      if (auto pit = pit_prof->second.find(tid);
          pit != pit_prof->second.end() && !pit->second.space_id.empty()) {
        space_id = pit->second.space_id;
      }
    }
    PendingArchive pending;
    pending.tab_id = tid;
    pending.profile_id = pid;
    pending.profile_path = prof->GetPath();
    pending.url = wc->GetVisibleURL().spec();
    pending.title = base::UTF16ToUTF8(wc->GetTitle());
    pending.space_id = std::move(space_id);
    pending.reply_surface_id = 0;
    pending.mount_gen = mount_gen_;
    pending.req_id = 0;
    pending.source_model = model;
    pending.observer = std::make_unique<PendingArchiveObserver>(wc, this, tid);
    pending_archives_[tid] = std::move(pending);
    EnsurePendingModelObserved(model);
    model->CloseWebContentsAt(*idx, TabCloseTypes::CLOSE_CREATE_HISTORICAL_TAB);
  }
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

namespace {

constexpr base::TimeDelta kDefaultBrowserSetTimeout = base::Seconds(15);

bool CanSetDefaultBrowserAllowed() {
  if (!shell_integration::CanSetAsDefaultBrowser()) {
    return false;
  }
  const PrefService* local_state =
      g_browser_process ? g_browser_process->local_state() : nullptr;
  if (local_state) {
    if (const PrefService::Preference* pref =
            local_state->FindPreference(prefs::kDefaultBrowserSettingEnabled);
        pref && pref->IsManaged() && pref->GetValue()->is_bool() &&
        !pref->GetValue()->GetBool()) {
      return false;
    }
  }
  return true;
}

base::DictValue DefaultBrowserOutcomeToDict(
    const DefaultBrowserSetOutcome& outcome) {
  base::DictValue result;
  result.Set("ok", outcome.ok);
  result.Set("isDefault", outcome.is_default);
  if (!outcome.error.empty()) {
    result.Set("error", std::string(outcome.error));
  }
  return result;
}

}  // namespace

void ZanInvarSidebar::RefreshDefaultBrowserStatusAsync() {
  const DefaultBrowserCheckBegin begin =
      default_browser_host_state_.BeginCheck(CanSetDefaultBrowserAllowed());
  if (begin.snapshot_dirty) {
    ScheduleCoalescedSnapshot();
  }
  if (!begin.should_dispatch) {
    return;
  }
  if (!StartDefaultBrowserCheck(base::BindOnce(
          &ZanInvarSidebar::OnDefaultBrowserStatusLoaded,
          weak_factory_.GetWeakPtr(), begin.seq))) {
    OnDefaultBrowserStatusLoaded(begin.seq,
                                 DefaultBrowserProbeResult::kUnknown);
  }
}

void ZanInvarSidebar::OnDefaultBrowserStatusLoaded(
    uint64_t seq,
    DefaultBrowserProbeResult probe) {
  const DefaultBrowserCheckComplete done =
      default_browser_host_state_.CompleteCheck(seq, probe,
                                                CanSetDefaultBrowserAllowed());
  if (done.snapshot_dirty) {
    ScheduleCoalescedSnapshot();
  }
}

void ZanInvarSidebar::HandleSetDefaultBrowser(int32_t reply_surface_id,
                                              uint64_t req_id,
                                              Profile* prof) {
  if (!g_browser_process || g_browser_process->IsShuttingDown() || !prof ||
      prof->ShutdownStarted() || prof->IsOffTheRecord() ||
      prof->IsGuestSession()) {
    Reply(reply_surface_id, req_id, false, base::Value("profile_not_ready"));
    return;
  }
  const DefaultBrowserSetBegin begin =
      default_browser_host_state_.BeginSet(CanSetDefaultBrowserAllowed());
  if (begin.snapshot_dirty) {
    ScheduleCoalescedSnapshot();
  }
  if (begin.kind != DefaultBrowserSetStartKind::kStarted) {
    Reply(reply_surface_id, req_id, begin.outcome.ok,
          base::Value(DefaultBrowserOutcomeToDict(begin.outcome)));
    return;
  }

  const uint64_t expected_mount_gen = mount_gen_;
  default_browser_set_timeout_timer_.Start(
      FROM_HERE, kDefaultBrowserSetTimeout,
      base::BindOnce(&ZanInvarSidebar::OnSetDefaultBrowserTimedOut,
                     weak_factory_.GetWeakPtr(), begin.op_id, reply_surface_id,
                     expected_mount_gen, req_id));
  if (!StartDefaultBrowserSet(base::BindOnce(
          &ZanInvarSidebar::OnSetDefaultBrowserFinished,
          weak_factory_.GetWeakPtr(), begin.op_id, reply_surface_id,
          expected_mount_gen, req_id))) {
    OnSetDefaultBrowserTimedOut(begin.op_id, reply_surface_id,
                                expected_mount_gen, req_id);
  }
}

void ZanInvarSidebar::OnSetDefaultBrowserFinished(
    uint64_t op_id,
    int32_t reply_surface_id,
    uint64_t expected_mount_gen,
    uint64_t req_id,
    DefaultBrowserProbeResult probe) {
  const DefaultBrowserSetComplete done =
      default_browser_host_state_.CompleteSet(op_id, probe,
                                              CanSetDefaultBrowserAllowed());
  FinishSetDefaultBrowser(done, reply_surface_id, expected_mount_gen, req_id);
}

void ZanInvarSidebar::OnSetDefaultBrowserTimedOut(uint64_t op_id,
                                                  int32_t reply_surface_id,
                                                  uint64_t expected_mount_gen,
                                                  uint64_t req_id) {
  const DefaultBrowserSetComplete done = default_browser_host_state_.TimeoutSet(
      op_id, CanSetDefaultBrowserAllowed());
  FinishSetDefaultBrowser(done, reply_surface_id, expected_mount_gen, req_id);
}

void ZanInvarSidebar::FinishSetDefaultBrowser(
    const DefaultBrowserSetComplete& done,
    int32_t reply_surface_id,
    uint64_t expected_mount_gen,
    uint64_t req_id) {
  if (!done.accepted) {
    return;
  }
  default_browser_set_timeout_timer_.Stop();
  if (done.snapshot_dirty) {
    ScheduleCoalescedSnapshot();
  }
  base::WeakPtr<ZanInvarSidebar> weak_self = weak_factory_.GetWeakPtr();
  ReplyForMount(reply_surface_id, expected_mount_gen, req_id, done.outcome.ok,
                base::Value(DefaultBrowserOutcomeToDict(done.outcome)));
  if (weak_self && done.should_refresh) {
    weak_self->RefreshDefaultBrowserStatusAsync();
  }
}

void ZanInvarSidebar::OnUpdateStatusPollTick() {
  RefreshUpdateStatusAsync();
  if (update_check_in_flight_) {
    return;
  }
  const base::FilePath user_data_dir = GetZanUserDataDir();
  const base::FilePath exe_dir = GetZanExecutableDir();
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE,
      {base::MayBlock(), base::TaskPriority::BEST_EFFORT,
       base::TaskShutdownBehavior::CONTINUE_ON_SHUTDOWN},
      base::BindOnce(&LaunchBackgroundUpdateCheckIfDue, user_data_dir,
                     exe_dir),
      base::BindOnce(&ZanInvarSidebar::OnBackgroundUpdateCheckSpawned,
                     weak_factory_.GetWeakPtr()));
}

void ZanInvarSidebar::OnBackgroundUpdateCheckSpawned(bool spawned) {
  if (!spawned || update_check_in_flight_) {
    return;
  }
  base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE,
      base::BindOnce(&ZanInvarSidebar::RefreshUpdateStatusAsync,
                     weak_factory_.GetWeakPtr()),
      base::Seconds(3));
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
                                                uint64_t expected_mount_gen,
                                                uint64_t req_id,
                                                UpdateStatusInfo info) {
  update_check_in_flight_ = false;
  const bool background_still_checking = IsUpdateInProgressState(info.state);
  if (seq == update_status_seq_) {
    cached_update_status_ = std::move(info);
    PushSnapshot();
  }
  ReplyForMount(reply_surface_id, expected_mount_gen, req_id, true,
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
                                                uint64_t expected_mount_gen,
                                                uint64_t req_id,
                                                bool launched) {
  update_relaunch_in_flight_ = false;
  if (!launched) {
    ReplyForMount(reply_surface_id, expected_mount_gen, req_id, false,
                  base::Value("relaunch_helper_unavailable"));
    return;
  }
  ReplyForMount(reply_surface_id, expected_mount_gen, req_id, true,
                base::Value(true));
  BrowserWindowInterface* target = GetActiveBrowser();
  if (!target) {
    return;
  }
  zan::ArmUpdateRestartPreserve();
  chrome::ExecuteCommand(target, IDC_EXIT);
}

void ZanInvarSidebar::SyncSyncCoordinatorSubscription() {
  sync_coordinator_subscription_ = {};
  BrowserWindowInterface* active = GetActiveBrowser();
  if (!active) return;
  if (ZanSyncCoordinator* sync =
          ZanSyncCoordinator::ForProfile(active->GetProfile())) {
    sync_coordinator_subscription_ = sync->RegisterChangeCallback(
        base::BindRepeating(&ZanInvarSidebar::OnSyncCoordinatorChanged,
                            weak_factory_.GetWeakPtr()));
  }
}

void ZanInvarSidebar::OnSyncCoordinatorChanged() {
  PushSnapshot();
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

base::DictValue ZanInvarSidebar::BuildOmniboxPayloadDict() const {
  base::DictValue omni;
  if (cached_omnibox_seq_ > 0 &&
      cached_omnibox_profile_id_ == GetActiveProfileId()) {
    omni.Set("seq", static_cast<int>(cached_omnibox_seq_));
    omni.Set("query", cached_omnibox_query_);
    omni.Set("matches", cached_omnibox_matches_.Clone());
  } else {
    omni.Set("seq", 0);
    omni.Set("query", "");
    omni.Set("matches", base::ListValue());
  }
  return omni;
}

void ZanInvarSidebar::PushOmniboxUpdateToOverlay() {
  if (!shell_view_) {
    return;
  }
  if (shell_view_->CanPushOverlayOmniboxDelta()) {
    shell_view_->NotifyOverlayOmniboxUpdated(BuildOmniboxPayloadDict());
    return;
  }
  shell_view_->NotifyOverlaySnapshotUpdated(BuildSnapshot(),
                                            /*omnibox_only=*/true);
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
  PrefetchFaviconsForMatchList(cached_omnibox_matches_);
  if (shell_view_ && (shell_view_->IsOverlayShowing() ||
                      shell_view_->IsEmptyNtpShowing())) {
    PushOmniboxUpdateToOverlay();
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

void ZanInvarSidebar::SyncDownloadObserver() {
  if (!download_observer_) {
    download_observer_ = std::make_unique<ZanDownloadObserver>(
        base::BindRepeating(&ZanInvarSidebar::OnDownloadsChanged,
                            weak_factory_.GetWeakPtr()),
        base::BindRepeating(&ZanInvarSidebar::OnDownloadToast,
                            weak_factory_.GetWeakPtr()),
        base::BindRepeating(&ZanInvarSidebar::OnDownloadStarted,
                            weak_factory_.GetWeakPtr()));
  }
  if (!download_thumbnailer_) {
    download_thumbnailer_ = std::make_unique<ZanDownloadThumbnailer>(
        base::BindRepeating(&ZanInvarSidebar::OnAsyncFaviconPushed,
                            weak_factory_.GetWeakPtr()));
  }
  BrowserWindowInterface* active_browser = GetActiveBrowser();
  download_observer_->SetProfile(active_browser ? active_browser->GetProfile()
                                                : nullptr);
  if (surface_id_ <= 0) {
    std::vector<ZanDownloadItemView> dl_items;
    (void)download_observer_->BuildSnapshotDict(&dl_items);
    download_thumbnailer_->Sync(GetFaviconScopeKey(), window_id_, dl_items);
  }
}

void ZanInvarSidebar::OnDownloadsChanged() {
  if (surface_id_ > 0) {
    PushSnapshot();
  } else if (download_observer_ && download_thumbnailer_) {
    std::vector<ZanDownloadItemView> dl_items;
    (void)download_observer_->BuildSnapshotDict(&dl_items);
    download_thumbnailer_->Sync(GetFaviconScopeKey(), window_id_, dl_items);
  }
}

void ZanInvarSidebar::OnDownloadDragFileProbed(
    int32_t reply_surface_id,
    uint64_t mount_gen,
    uint64_t req_id,
    uint64_t gesture_seq,
    uint32_t download_id,
    base::FilePath expected_file_path,
    ZanDownloadDragDiskProbe probe) {
  const std::string expected_path_utf8 = expected_file_path.AsUTF8Unsafe();
  const ZanDownloadDragCallbackGuard guard{
      gesture_seq,
      mount_gen,
      mount_gen_,
      surface_id_ > 0,
      download_id,
      expected_path_utf8,
  };
  auto current = download_observer_
                     ? download_observer_->ResolveDragTarget(download_id)
                     : std::nullopt;
  const ZanDownloadDragMetadataFacts current_facts =
      current.has_value() ? current->ToMetadataFacts()
                          : ZanDownloadDragMetadataFacts{};
  const ZanDownloadDragDecision decision = ShouldCommitDownloadDragAfterProbe(
      guard, download_drag_pointer_, probe, current_facts);
  if (!decision.allowed) {
    if (mount_gen == mount_gen_ && surface_id_ > 0) {
      ReplyForMount(reply_surface_id, mount_gen, req_id, false,
                    base::Value("download_drag_unavailable"));
    }
    return;
  }
  views::View* active_view = ActiveSidebarHostView();
  views::Widget* widget = active_view ? active_view->GetWidget() : nullptr;
  if (!widget || widget->IsClosed()) {
    ReplyForMount(reply_surface_id, mount_gen, req_id, false,
                  base::Value("download_drag_unavailable"));
    return;
  }
  std::vector<uint8_t> thumb_png =
      download_thumbnailer_
          ? download_thumbnailer_->CopyCachedThumbnailPng(download_id)
          : std::vector<uint8_t>();
  ReplyForMount(reply_surface_id, mount_gen, req_id, true, base::Value(true));
  (void)StartDownloadFileDragPlatform(widget, current->file_path,
                                      current->display_name, thumb_png);
}

void ZanInvarSidebar::SyncBoostManager() {
  if (!boost_manager_) {
    boost_manager_ = std::make_unique<ZanBoostManager>(
        base::BindRepeating(&ZanInvarSidebar::OnBoostsChanged,
                            weak_factory_.GetWeakPtr()));
  }
  BrowserWindowInterface* active_browser = GetActiveBrowser();
  Profile* active_profile =
      active_browser ? active_browser->GetProfile() : nullptr;
  TabStripModel* active_model =
      active_browser ? active_browser->GetTabStripModel() : nullptr;
  boost_manager_->SetContext(active_profile, active_model);
}

void ZanInvarSidebar::OnBoostsChanged() {
  if (surface_id_ > 0) {
    PushSnapshot();
  }
}

void ZanInvarSidebar::PushSnapshotToEmptyNtp() {
  if (shell_view_ && shell_view_->IsEmptyNtpShowing()) {
    shell_view_->NotifyOverlaySnapshotUpdated(BuildSnapshot());
  }
}

bool ZanInvarSidebar::IsSiteWindowActive() const {
  auto* overlay = shell_view_ ? shell_view_->overlay() : nullptr;
  return IsActiveHostWindow() ||
         (overlay && overlay->IsShowing() && overlay->CanPresentPopup());
}

bool ZanInvarSidebar::IsActiveHostWindow() const {
  if (!shell_view_ || !browser_) return false;
  views::Widget* host_widget = shell_view_->GetWidget();
  if (!host_widget || host_widget->IsClosed() || !host_widget->IsVisible()) {
    return false;
  }
  if (host_widget->IsActive()) return true;
  if (auto* mgr = ZanWindowGroupManager::GetInstance()) {
    if (ZanWindowGroup* group = mgr->GetGroupForHost(browser_)) {
      views::Widget* mw = group->GetActiveMemberWidget();
      if (mw && !mw->IsClosed() && mw->IsVisible() && mw->IsActive()) return true;
    }
  }
  return false;
}

void ZanInvarSidebar::OnDownloadToast(const std::string& message, bool held) {
  if (message.empty() || !IsActiveHostWindow()) return;
  if (held) {
    shell_view_->ShowNoticeToast(message);
  } else {
    shell_view_->ShowToast(message);
  }
}

bool ZanInvarSidebar::ListsDownloads() const {
  return surface_id_ > 0 && ZanDownloadFlightWidget::IsAvailable();
}

bool AnnouncesDownloads(BrowserWindowInterface* browser) {
  if (!browser || !IsViewsToolbarHiddenForBrowser(browser)) return false;
  // (in use or behind another app, and for a Profile whose Space is not the one
  // on show: what it holds back waits in the Library)
  const BrowserWindowInterface* host = GetHostForMemberBrowser(browser);
  const auto& live = LiveSidebarsByHost();
  const auto it = std::ranges::find_if(live, [&](const auto& entry) {
    return entry.first == browser || entry.first == host;
  });
  return it != live.end() && it->second->ListsDownloads();
}

void ZanInvarSidebar::OnDownloadStarted() {
  if (!ListsDownloads() || !GetActiveBrowser() ||
      !IsViewsToolbarHiddenForBrowser(GetActiveBrowser())) {
    return;
  }
  // Every window of the Profile hears of a start, and its Library opens on
  // Downloads next, wherever it was left; the one in use shows it (FlyDownload).
  if (PrefService* prefs = TopToolbarPrefsFor(browser_->GetProfile())) {
    prefs->SetString(kLibrarySectionPref, "downloads");
  }
  // (told with the push that follows this call. A private window, which has no
  // pref, turns to Downloads on it; a sidebar on show answers `downloadFlight`
  // with where its Library button is)
  ++host_ui_action_seq_;
  host_ui_action_ = "downloadStarted";
  // (out over the page, or down to its icons, it has the button too)
  views::View* view = ActiveSidebarHostView();
  if (!view || !view->IsDrawn() ||
      (state_controller_ && state_controller_->IsCollapsed() &&
       !shell_view_->flyout_layout_active() &&
       shell_view_->CollapsedRailWidthDip() == 0)) {
    FlyDownload(std::nullopt);
  }
}

void ZanInvarSidebar::HideDownloadDock() {
  if (download_dock_) download_dock_->End();
}

void ZanInvarSidebar::FlyDownload(std::optional<gfx::Rect> library) {
  if (!IsActiveHostWindow()) return;
  views::Widget* widget = shell_view_->GetWidget()->GetTopLevelWidget();
  if (!widget || widget->IsMinimized()) return;
  const ToastColors colors =
      ComputeToastColors(GetFrameColorForBrowser(browser_));
  const uint32_t fill = ArgbToRgba(colors.fill_argb);
  const uint32_t ink = ArgbToRgba(colors.ink_argb);
  const auto rect = [](const gfx::Rect& r) {
    return FlightRect{static_cast<double>(r.x()), static_cast<double>(r.y()),
                      static_cast<double>(r.width()),
                      static_cast<double>(r.height())};
  };
  const FlightRect window = rect(widget->GetWindowBoundsInScreen());
  FlightRect target;
  if (library) {
    library->Offset(SidebarOriginInScreen().OffsetFromOrigin());
    target = rect(*library);
  } else {
    const FlightRect client = rect(widget->GetClientAreaBoundsInScreen());
    const bool at_right = IsSidebarOnVisualRightEdge(
        shell_view_ && shell_view_->IsRightSideActive(), base::i18n::IsRTL());
    const FlightRect popup = DownloadDockPopup(client, at_right);
    target = DownloadDockTile(client, at_right);
    // (the link's address, still up from the click, has the same corner)
    if (auto* bv = BrowserView::GetBrowserViewForBrowser(browser_)) {
      for (StatusBubble* bubble : bv->GetStatusBubbles()) bubble->Hide();
    }
    if (!download_dock_ || download_dock_->parent() != widget) {
      download_dock_ = std::make_unique<ZanDownloadFlightWidget>(
          widget, base::BindRepeating(&ZanInvarSidebar::PushHostUiAction,
                                      weak_factory_.GetWeakPtr(),
                                      std::string_view("library:downloads")));
    }
    download_dock_->Dock(
        gfx::Rect(static_cast<int>(popup.x), static_cast<int>(popup.y),
                  static_cast<int>(popup.w), static_cast<int>(popup.h)),
        at_right, fill, ink);
  }
  if (gfx::Animation::PrefersReducedMotion()) return;
  BrowserWindowInterface* active = GetActiveBrowser();
  TabStripModel* model = active ? active->GetTabStripModel() : nullptr;
  content::WebContents* page = model ? model->GetActiveWebContents() : nullptr;
  std::optional<FlightPoint> press;
  int64_t press_age_ms = 0;
  if (const auto last =
          GetLastPagePress(active ? active->GetProfile() : nullptr)) {
    press = FlightPoint{last->screen.x(), last->screen.y()};
    press_age_ms = (base::TimeTicks::Now() - last->time).InMilliseconds();
  }
  const auto plan = PlanDownloadFlight(
      DownloadFlightOrigin(press, press_age_ms, window,
                           page ? rect(page->GetContainerBounds())
                                : FlightRect{}),
      target, window);
  if (!plan) return;
  if (!download_flight_ || download_flight_->parent() != widget) {
    download_flight_ = std::make_unique<ZanDownloadFlightWidget>(widget);
  }
  // The toast's pair turned round: it lands on the sidebar, which has the
  // Space's own color, so the badge is the ink that reads on it.
  download_flight_->Fly(*plan, ink, fill);
}

void ZanInvarSidebar::ActivateTabById(int tab_id) {
  BrowserWindowInterface* active = GetActiveBrowser();
  TabStripModel* model = active ? active->GetTabStripModel() : nullptr;
  if (!model) {
    return;
  }
  auto idx = FindTabIndexById(model, tab_id);
  if (!idx || *idx < 0 || *idx >= model->count()) {
    return;
  }
  bool space_changed = false;
  const std::string active_pid = GetActiveProfileId();
  if (auto p_it = tab_placements_by_profile_.find(active_pid);
      p_it != tab_placements_by_profile_.end()) {
    if (auto t_it = p_it->second.find(tab_id);
        t_it != p_it->second.end() && !t_it->second.space_id.empty() &&
        t_it->second.space_id != active_space_id_) {
      active_space_id_ = t_it->second.space_id;
      SaveWindowSpace(active, active_space_id_);
      space_changed = true;
    }
  }
  model->ActivateTabAt(*idx);
  if (space_changed) {
    PushSnapshot();
  }
}

bool ZanInvarSidebar::HandleUnhandledKey(uint32_t key_code, uint32_t mods) {
  // Host-level Cmd+K/T/W/L shortcuts pass through AppKit's performKeyEquivalent
  // in embedded mode; unhandled Cmd+Z / Ctrl+Z from non-text sidebar focus
  // routes to the per-window tab undo stack.
  if (zan::IsInvarUnhandledTabUndoKey(BUILDFLAG(IS_MAC), key_code, mods)) {
    return HandleUndoTabOperationShortcut();
  }
  if (zan::IsInvarUnhandledTabRedoKey(BUILDFLAG(IS_MAC), key_code, mods)) {
    return HandleRedoTabOperationShortcut();
  }
  return false;
}

void ZanInvarSidebar::CloseTabsForDeletedSpace(
    const std::string& deleted_space_id,
    const std::string& fallback_space_id,
    const std::string& owner_profile_id,
    const std::string& prev_active_space_id) {
  if (deleted_space_id.empty()) {
    return;
  }

  BrowserWindowInterface* active_browser = GetActiveBrowser();
  if (prev_active_space_id == deleted_space_id && active_browser &&
      !active_browser->IsDeleteScheduled()) {
    SaveWindowSpace(active_browser, active_space_id_);
  }

  // Collect all browsers hosted by this sidebar (host + Route D members).
  std::vector<base::WeakPtr<BrowserWindowInterface>> browsers;
  auto add_browser = [&](BrowserWindowInterface* b) {
    if (!b || b->IsDeleteScheduled()) {
      return;
    }
    for (const auto& existing : browsers) {
      if (existing.get() == b) {
        return;
      }
    }
    browsers.push_back(b->GetWeakPtr());
  };
  add_browser(browser_);
  if (browser_) {
    if (auto* mgr = ZanWindowGroupManager::GetInstance()) {
      if (ZanWindowGroup* group = mgr->GetGroupForHost(browser_)) {
        for (const auto& [prof, member] : group->GetSurvivingMembers()) {
          add_browser(member);
        }
      }
    }
  }

  base::WeakPtr<ZanInvarSidebar> weak_self = weak_factory_.GetWeakPtr();
  ++suppress_close_tab_undo_depth_;
  struct ScopedSuppressRelease {
    base::WeakPtr<ZanInvarSidebar> self;
    ~ScopedSuppressRelease() {
      if (self && self->suppress_close_tab_undo_depth_ > 0) {
        --self->suppress_close_tab_undo_depth_;
      }
    }
  } release_suppress{weak_self};
  for (const auto& b_weak : browsers) {
    if (!weak_self || !b_weak) {
      break;
    }
    BrowserWindowInterface* b = b_weak.get();
    Profile* prof = b->GetProfile();
    if (!prof || prof->ShutdownStarted() || prof->IsOffTheRecord()) {
      continue;
    }
    const std::string pid = ProfileIdFor(prof);
    if (!owner_profile_id.empty() && pid != owner_profile_id) {
      continue;
    }
    TabStripModel* model = b->GetTabStripModel();
    if (!model || model->count() == 0) {
      continue;
    }
    const bool is_active_browser = (b == active_browser);
    const std::string browser_prev_space =
        is_active_browser ? prev_active_space_id : WindowSpace(b);
    const bool switching_to_fallback =
        (browser_prev_space == deleted_space_id && !fallback_space_id.empty());

    const auto p_it = tab_placements_by_profile_.find(pid);
    std::vector<DeletedSpaceTabInfo> tab_infos;
    tab_infos.reserve(static_cast<size_t>(model->count()));
    for (int i = 0; i < model->count(); ++i) {
      content::WebContents* wc = model->GetWebContentsAt(i);
      if (!wc) {
        continue;
      }
      DeletedSpaceTabInfo info;
      info.index = i;
      info.is_placeholder = IsEmptyPlaceholderTab(wc);
      if (!info.is_placeholder) {
        const int tid = sessions::SessionTabHelper::IdForTab(wc).id();
        info.is_essential = IsTabBoundToEssential(pid, tid);
        if (p_it != tab_placements_by_profile_.end()) {
          if (auto pit = p_it->second.find(tid); pit != p_it->second.end()) {
            info.space_id = pit->second.space_id;
          }
        }
      }
      tab_infos.push_back(std::move(info));
    }

    const DeletedSpaceTabPlan plan = PlanDeletedSpaceTabCleanup(
        tab_infos, model->active_index(), deleted_space_id, fallback_space_id,
        browser_prev_space, switching_to_fallback);
    if (plan.close_indices.empty()) {
      continue;
    }

    std::vector<base::WeakPtr<content::WebContents>> to_close;
    to_close.reserve(plan.close_indices.size());
    for (int idx : plan.close_indices) {
      if (idx >= 0 && idx < model->count()) {
        if (content::WebContents* wc = model->GetWebContentsAt(idx)) {
          to_close.push_back(wc->GetWeakPtr());
        }
      }
    }

    if (plan.insert_placeholder) {
      std::unique_ptr<content::WebContents> ph = content::WebContents::Create(
          content::WebContents::CreateParams(prof));
      MarkAsEmptyPlaceholderTab(ph.get());
      model->AppendWebContents(std::move(ph), /*foreground=*/true);
      if (!weak_self || !b_weak || b_weak->GetTabStripModel() != model) {
        continue;
      }
    } else if (plan.activate_index >= 0 &&
               plan.activate_index < model->count()) {
      model->ActivateTabAt(plan.activate_index);
      if (!weak_self || !b_weak || b_weak->GetTabStripModel() != model) {
        continue;
      }
    }

    for (const auto& wc_weak : to_close) {
      if (!weak_self || !b_weak || b_weak->GetTabStripModel() != model) {
        break;
      }
      if (!wc_weak) {
        continue;
      }
      const int idx = model->GetIndexOfWebContents(wc_weak.get());
      if (idx != TabStripModel::kNoTab) {
        model->CloseWebContentsAt(idx, TabCloseTypes::CLOSE_NONE);
      }
    }
  }

  if (!weak_self) {
    return;
  }

  for (auto& [pid_key, pmap] : tab_placements_by_profile_) {
    if (!owner_profile_id.empty() && pid_key != owner_profile_id) {
      continue;
    }
    space_active_tabs_.OnSpaceDeleted(pid_key, deleted_space_id);
    for (auto it = pmap.begin(); it != pmap.end();) {
      if (it->second.space_id == deleted_space_id) {
        if (!it->second.essential_id.empty()) {
          it->second.space_id = fallback_space_id;
          it->second.folder_id.clear();
          ++it;
        } else {
          it = pmap.erase(it);
        }
      } else {
        ++it;
      }
    }
  }
  if (!owner_profile_id.empty()) {
    space_active_tabs_.OnSpaceDeleted(owner_profile_id, deleted_space_id);
  }
  if (prev_active_space_id == deleted_space_id) {
    if (BrowserWindowInterface* cur_active = GetActiveBrowser();
        cur_active && !cur_active->IsDeleteScheduled()) {
      ActivateTabForActiveSpace(cur_active);
    }
  }
}

// A Space given to another Profile (`setSpaceProfile`), told to every window by
// the store before the one that asked (`asked_here`) is answered, which then
// moves its own tabs (OnSpaceProfileSet). Its tabs in the others stay open in
// the Profile they are in, in the Space it falls back to, and let go of their
// pins, which went with the Space.
void ZanInvarSidebar::OnSpaceLeftProfile(const base::DictValue& data,
                                         bool asked_here,
                                         uint64_t event_ver) {
  const std::string* space_id = data.FindString("spaceId");
  const std::string* fallback = data.FindString("fallbackSpaceId");
  const std::string* from = data.FindString("fromProfileId");
  const std::string* to = data.FindString("toProfileId");
  const base::ListValue* spaces = data.FindList("spaces");
  if (!space_id || !fallback || !from || !to || !spaces) {
    return;
  }
  cached_spaces_ = spaces->Clone();
  spaces_loaded_ = true;
  if (const base::ListValue* pins = data.FindList("movedPins")) {
    for (const base::Value& pin : *pins) {
      const base::DictValue* dict = pin.GetIfDict();
      if (const std::string* id = dict ? dict->FindString("id") : nullptr) {
        if (event_ver > 0 || !PendingRemovedPins().contains({*from, *id})) {
          PendingRemovedPins()[{*from, *id}] = {NextPinGen(), event_ver};
        }
        RetiredPinIds().insert({*from, *id});
        EraseForgottenPin(*from, *id);
        if (*to != *from) {
          bool keep_to_pending = false;
          if (auto tit = PendingRemovedPins().find({*to, *id});
              tit != PendingRemovedPins().end()) {
            if (tit->second.min_store_ver == 0 ||
                event_ver < tit->second.min_store_ver) {
              keep_to_pending = true;
            } else {
              PendingRemovedPins().erase(tit);
            }
          }
          if (!keep_to_pending) {
            EraseForgottenPin(*to, *id);
          }
        }
        for (const auto& [host, sb] : LiveSidebarsByHost()) {
          if (!sb) continue;
          sb->pending_revived_pins_.erase({*from, *id});
          sb->deferred_revive_pins_.erase({*from, *id});
          sb->pins_pending_verify_.erase({*from, *id});
          if (auto fit = sb->tab_placements_by_profile_.find(*from);
              fit != sb->tab_placements_by_profile_.end()) {
            for (auto& [ftid, fpl] : fit->second) {
              if (fpl.pin_id == *id) {
                fpl.pin_removed = true;
              }
            }
          }
        }
      }
    }
  }
  if (asked_here) {
    return;
  }
  if (auto it = tab_placements_by_profile_.find(*from);
      it != tab_placements_by_profile_.end()) {
    for (auto& [tid, placement] : it->second) {
      if (placement.space_id == *space_id) {
        if (placement.space_id != *fallback || !placement.folder_id.empty()) {
          ++placement.loc_edit_gen;
        }
        placement.space_id = *fallback;
        placement.folder_id.clear();
      }
    }
  }
  space_active_tabs_.OnSpaceDeleted(*from, *space_id);
  if (active_space_id_ == *space_id && GetActiveProfileId() == *from) {
    active_space_id_ = *fallback;
    if (BrowserWindowInterface* active = GetActiveBrowser()) {
      SaveWindowSpace(active, active_space_id_);
    }
    if (shell_view_) {
      shell_view_->DismissActionToast();
    }
  }
  SaveSessionPlacements();
}

// What the store wrote of `pid`'s folders, pins and tab records, known here at
// once: a re-read lands later, and a tab placed by the new ones would be put
// back by the old.
void ZanInvarSidebar::TakeProfileWrite(const std::string& pid,
                                       const base::DictValue& wrote) {
  if (cached_favorites_profile_id_ != pid) {
    return;
  }
  TakeFolderWrite(pid, wrote);
  if (const base::ListValue* pins = wrote.FindList("pinnedTabs")) {
    cached_pins_ = pins->Clone();
    cached_pins_.EraseIf([&](const base::Value& item) {
      const base::DictValue* pin = item.GetIfDict();
      const std::string* id = pin ? pin->FindString("id") : nullptr;
      return !id || IsPinDeleteInFlight(pid, *id);
    });
  }
}

// (a Space with no tab open here has the page of another in front)
void ZanInvarSidebar::KeepTabOfActiveSpaceInFront(
    BrowserWindowInterface* browser) {
  content::WebContents* front =
      browser->GetTabStripModel()->GetActiveWebContents();
  const TabPlacement* at =
      front ? FindTabPlacement(
                  GetActiveProfileId(),
                  sessions::SessionTabHelper::IdForTab(front).id())
            : nullptr;
  if (!at || at->space_id != active_space_id_) {
    ActivateTabForActiveSpace(browser);
  }
}

// A Space turned into a folder (`moveSpaceIntoFolder`), told to every window by
// the store: its tabs stay open and are in the folder, or in the subfolder they
// were in, and a window that showed it shows the Space that holds the folder.
void ZanInvarSidebar::OnSpaceIntoFolder(const base::DictValue& data) {
  const std::string* space_id = data.FindString("spaceId");
  const std::string* to = data.FindString("toSpaceId");
  const std::string* folder_id = data.FindString("folderId");
  const std::string* pid = data.FindString("ownerProfileId");
  const base::ListValue* spaces = data.FindList("spaces");
  const base::DictValue* wrote = data.FindDict("profile");
  if (!space_id || !to || !folder_id || !pid || !spaces || !wrote) {
    return;
  }
  cached_spaces_ = spaces->Clone();
  spaces_loaded_ = true;
  TakeProfileWrite(*pid, *wrote);
  space_active_tabs_.OnSpaceDeleted(*pid, *space_id);
  const bool shows_profile = GetActiveProfileId() == *pid;
  const bool shown = shows_profile && active_space_id_ == *space_id;
  // (for its undo, which each window does for its own tabs)
  SpaceInFolder& here = spaces_in_folders_[*folder_id];
  here = {*to, shown, {}};
  std::vector<int> filed;
  if (auto it = tab_placements_by_profile_.find(*pid);
      it != tab_placements_by_profile_.end()) {
    for (auto& [tid, placement] : it->second) {
      if (placement.space_id != *space_id) {
        continue;
      }
      const std::string prev_space = placement.space_id;
      const std::string prev_folder = placement.folder_id;
      placement.space_id = *to;
      if (!placement.essential_id.empty()) {
        placement.folder_id.clear();
      } else if (placement.folder_id.empty()) {
        placement.folder_id = *folder_id;
        filed.push_back(tid);
        if (!shows_profile && placement.pin_id.empty()) {
          here.filed.push_back(tid);
        }
      }
      if (placement.space_id != prev_space ||
          placement.folder_id != prev_folder) {
        ++placement.loc_edit_gen;
      }
      if (placement.pin_synced) {
        placement.AgreeWithPin();
      }
    }
  }
  base::WeakPtr<ZanInvarSidebar> self = weak_factory_.GetWeakPtr();
  BrowserWindowInterface* browser = GetActiveBrowser();
  if (shown) {
    active_space_id_ = *to;
    if (browser) {
      SaveWindowSpace(browser, active_space_id_);
    }
    if (shell_view_) {
      shell_view_->DismissActionToast();
    }
  }
  if (shows_profile && browser) {
    TabStripModel* model = browser->GetTabStripModel();
    base::WeakPtr<BrowserWindowInterface> live = browser->GetWeakPtr();
    snapshot_batch_.Begin();
    for (const int tid : filed) {
      const std::optional<int> index = FindTabIndexById(model, tid);
      if (!index || model->IsTabPinned(*index)) {
        continue;
      }
      spaces_in_folders_[*folder_id].filed.push_back(tid);
      model->SetTabPinned(*index, true);
      if (!self) {
        return;
      }
      if (!live || GetActiveBrowser() != live.get()) {
        break;
      }
      if (const std::optional<int> now = FindTabIndexById(model, tid)) {
        SyncPinnedUrlForTab(model, *now);
      }
    }
    snapshot_batch_.End();
  }
  if (shown && browser && GetActiveBrowser() == browser) {
    KeepTabOfActiveSpaceInFront(browser);
    if (!self) {
      return;
    }
  }
  SaveSessionPlacements();
  PushSnapshot();
}

bool ZanInvarSidebar::UndoSpaceIntoFolder(
    const std::string& pid,
    zan::SpaceIntoFolderUndoRecord record) {
  auto* store = ZanSharedStore::GetInstance();
  std::optional<base::DictValue> snapshot = base::JSONReader::ReadDict(
      record.snapshot_json, base::JSON_PARSE_CHROMIUM_EXTENSIONS);
  if (!store || !snapshot) {
    return false;
  }
  store->RestoreSpace(
      std::move(*snapshot), reinterpret_cast<uintptr_t>(this),
      base::BindOnce(
          [](base::WeakPtr<ZanInvarSidebar> self, std::string undo_pid,
             zan::SpaceIntoFolderUndoRecord record, bool ok, uint64_t /*ver*/,
             std::string err, base::DictValue /*applied*/) {
            // (done, every window is told, this one too: OnSpaceOutOfFolder.
            // Not written this time, it is still there to undo)
            if (self && !ok &&
                (err == "owner_profile_update_failed" ||
                 err == "global_update_failed")) {
              zan::TabUndoEntry entry;
              entry.kind = zan::TabUndoOpKind::kSpaceIntoFolder;
              entry.space_into_folder = std::move(record);
              self->tab_undo_stack_.PushUndoPreservingRedo(undo_pid,
                                                           std::move(entry));
            }
          },
          weak_factory_.GetWeakPtr(), pid, std::move(record)));
  return true;
}

// The Space is back with its pins and folders, told to every window by the store:
// the tabs of those are in it again, and so are the ones the folder had pinned,
// unpinned. A window that was taken from it goes back to it, one other than the
// one that asked only if it still shows the Space that held the folder.
void ZanInvarSidebar::OnSpaceOutOfFolder(const base::DictValue& data,
                                         bool asked_here) {
  const std::string* space_id = data.FindString("spaceId");
  const std::string* folder_id = data.FindString("folderId");
  const std::string* pid = data.FindString("ownerProfileId");
  const base::ListValue* spaces = data.FindList("spaces");
  const base::DictValue* wrote = data.FindDict("profile");
  if (!space_id || !folder_id || !pid || !spaces || !wrote) {
    return;
  }
  cached_spaces_ = spaces->Clone();
  spaces_loaded_ = true;
  TakeProfileWrite(*pid, *wrote);
  if (asked_here && shell_view_) {
    shell_view_->DismissActionToast();
  }
  SpaceInFolder here;
  if (auto it = spaces_in_folders_.find(*folder_id);
      it != spaces_in_folders_.end()) {
    here = std::move(it->second);
    spaces_in_folders_.erase(it);
  }
  std::map<std::string, std::string> folder_of_pin;
  if (const base::ListValue* pins = wrote->FindList("pinnedTabs")) {
    for (const base::Value& item : *pins) {
      const base::DictValue* pin = item.GetIfDict();
      const std::string* id = pin ? pin->FindString("id") : nullptr;
      const std::string* space = pin ? pin->FindString("spaceId") : nullptr;
      const std::string* folder = pin ? pin->FindString("folderId") : nullptr;
      if (id && space && *space == *space_id) {
        folder_of_pin[*id] = folder ? *folder : std::string();
      }
    }
  }
  std::set<std::string> folders_back;
  if (const base::ListValue* folders = wrote->FindList("folders")) {
    for (const base::Value& item : *folders) {
      const base::DictValue* folder = item.GetIfDict();
      const std::string* id = folder ? folder->FindString("id") : nullptr;
      const std::string* space =
          folder ? folder->FindString("spaceId") : nullptr;
      if (id && space && *space == *space_id) {
        folders_back.insert(*id);
      }
    }
  }
  for (auto& [tid, placement] : tab_placements_by_profile_[*pid]) {
    if (auto pin = folder_of_pin.find(placement.pin_id);
        pin != folder_of_pin.end()) {
      if (placement.space_id != *space_id ||
          placement.folder_id != pin->second) {
        ++placement.loc_edit_gen;
      }
      placement.space_id = *space_id;
      placement.folder_id = pin->second;
      placement.AgreeWithPin();
    } else if (folders_back.contains(placement.folder_id)) {
      if (placement.space_id != *space_id) {
        ++placement.loc_edit_gen;
      }
      placement.space_id = *space_id;
    }
  }
  BrowserWindowInterface* browser =
      GetActiveProfileId() == *pid ? GetActiveBrowser() : nullptr;
  if (!browser) {
    // (tabs of a Profile the window does not show now: one the folder pinned
    // stays pinned where it is)
    for (const int tid : here.filed) {
      TabPlacement* placement = FindTabPlacement(*pid, tid);
      if (placement && placement->pin_id.empty() &&
          placement->folder_id == *folder_id) {
        ++placement->loc_edit_gen;
        placement->space_id = *space_id;
        placement->folder_id.clear();
      }
    }
    SaveSessionPlacements();
    return;
  }
  TabStripModel* model = browser->GetTabStripModel();
  base::WeakPtr<ZanInvarSidebar> self = weak_factory_.GetWeakPtr();
  base::WeakPtr<BrowserWindowInterface> live = browser->GetWeakPtr();
  snapshot_batch_.Begin();
  for (const int tid : here.filed) {
    const std::optional<int> index = FindTabIndexById(model, tid);
    TabPlacement* placement = FindTabPlacement(*pid, tid);
    // (moved out of the folder since, it stays where it was put)
    if (!index || !placement || placement->folder_id != *folder_id) {
      continue;
    }
    if (placement->space_id != *space_id || !placement->folder_id.empty()) {
      ++placement->loc_edit_gen;
    }
    placement->space_id = *space_id;
    placement->folder_id.clear();
    if (!model->IsTabPinned(*index)) {
      continue;
    }
    model->SetTabPinned(*index, false);
    if (!self) {
      return;
    }
    if (!live || GetActiveBrowser() != live.get()) {
      break;
    }
    if (const std::optional<int> now = FindTabIndexById(model, tid)) {
      SyncPinnedUrlForTab(model, *now);
    }
  }
  snapshot_batch_.End();
  SaveSessionPlacements();
  if (live && GetActiveBrowser() == live.get()) {
    if (here.shown && (asked_here || active_space_id_ == here.to_space_id)) {
      active_space_id_ = *space_id;
      SaveWindowSpace(live.get(), active_space_id_);
    }
    KeepTabOfActiveSpaceInFront(live.get());
    if (!self) {
      return;
    }
  }
  PushSnapshot();
}

// The Space this window showed is `target`'s now: the window goes there with
// it, its tabs opened again, then closed where they were. A pinned one that was
// not the tab in front comes back as its pin, asleep, as after a restart.
void ZanInvarSidebar::OnSpaceProfileSet(const std::string& space_id,
                                        Profile* target,
                                        const base::DictValue& applied) {
  const std::string from = *applied.FindString("fromProfileId");
  const std::string to = *applied.FindString("toProfileId");
  const std::string fallback = *applied.FindString("fallbackSpaceId");
  if (GetActiveProfileId() != from) {
    // (the window went to another Profile while it was written: its tabs of the
    // Space stay where they are, as any other window's)
    OnSpaceLeftProfile(applied, /*asked_here=*/false);
    PushSnapshot();
    return;
  }
  zan::DeleteSpaceUndoRecord record = CollectDeleteSpaceUndoRecord(space_id);
  std::erase_if(record.tabs, [](const zan::DeletedSpaceTabRecord& tab) {
    return tab.pinned && !tab.pin_id.empty() && !tab.was_active;
  });
  base::WeakPtr<ZanInvarSidebar> weak = weak_factory_.GetWeakPtr();
  base::WeakPtr<BrowserWindowInterface> old_weak;
  if (BrowserWindowInterface* old_browser = GetActiveBrowser()) {
    old_weak = old_browser->GetWeakPtr();
  }
  ZanWindowGroup* group =
      ZanWindowGroupManager::GetInstance()->GetOrCreateGroup(browser_);
  const bool shown = target && group && group->ShowProfile(target, GURL());
  if (!weak) {
    return;
  }
  if (!shown || GetActiveProfileId() != to) {
    // (the window stays, its tabs in the Space it falls back to)
    OnSpaceLeftProfile(applied, /*asked_here=*/false);
    PushSnapshot();
    return;
  }
  active_space_id_ = space_id;
  record.was_active_space = true;
  SaveWindowSpace(GetActiveBrowser(), space_id);
  RebindActiveTabStripObserver();
  bool all_open = false;
  if (!OpenTabsOfSpace(to, record, &all_open)) {
    return;
  }
  if (!all_open) {
    // (cut short: none is closed where it was, in the Space it falls back to)
    OnSpaceLeftProfile(applied, /*asked_here=*/false);
    if (old_weak && !old_weak->IsDeleteScheduled()) {
      SaveWindowSpace(old_weak.get(), fallback);
    }
    RefreshSharedStoreState();
    PushSnapshot();
    return;
  }
  if (BrowserWindowInterface* active = GetActiveBrowser();
      active && GetActiveProfileId() == to) {
    ActivateTabForActiveSpace(active);
    if (!weak) {
      return;
    }
  }
  CloseTabsForDeletedSpace(space_id, fallback, from, std::string());
  if (!weak) {
    return;
  }
  if (old_weak && !old_weak->IsDeleteScheduled()) {
    SaveWindowSpace(old_weak.get(), fallback);
  }
  RefreshSharedStoreState();
  PushSnapshot();
}

// A folder's deletion recorded, undone and redone (zan_tab_undo_policy.h).
bool ZanInvarSidebar::FindFolder(const std::string& pid,
                                 const std::string& folder_id,
                                 bool* holds) const {
  bool found = false;
  bool holds_any = false;
  if (cached_favorites_profile_id_ == pid && !folder_id.empty()) {
    for (const base::Value& fitem : cached_folders_) {
      const base::DictValue* fd = fitem.GetIfDict();
      const std::string* fid = fd ? fd->FindString("id") : nullptr;
      const std::string* parent = fd ? fd->FindString("parentId") : nullptr;
      if (fid && *fid == folder_id) {
        found = true;
        const base::ListValue* items = fd->FindList("items");
        holds_any = holds_any || (items && !items->empty());
      } else if (parent && *parent == folder_id) {
        holds_any = true;
      }
    }
  }
  if (holds) {
    *holds = found && holds_any;
  }
  return found;
}

void ZanInvarSidebar::TakeFolderWrite(const std::string& pid,
                                      const base::DictValue& applied) {
  if (cached_favorites_profile_id_ != pid) {
    return;
  }
  if (const base::ListValue* folders = applied.FindList("folders")) {
    cached_folders_ = folders->Clone();
  }
  if (const base::DictValue* meta = applied.FindDict("tabMetaByUrl")) {
    cached_tab_meta_by_url_ = meta->Clone();
  }
}

void ZanInvarSidebar::DeleteFolderForUser(const std::string& pid,
                                          const std::string& folder_id,
                                          bool only_if_empty,
                                          ZanSharedStore::WriteCallback done) {
  ZanSharedStore::GetInstance()->DeleteFolder(
      pid, folder_id, only_if_empty, reinterpret_cast<uintptr_t>(this),
      base::BindOnce(
          [](base::WeakPtr<ZanInvarSidebar> self, std::string target_pid,
             std::string target_id, ZanSharedStore::WriteCallback done,
             bool ok, uint64_t ver, std::string err, base::DictValue applied) {
            if (self && ok) {
              self->OnFolderDeletedByUser(target_pid, applied);
            } else if (self && err == "folder_not_empty" &&
                       self->GetActiveProfileId() == target_pid) {
              // Seen empty by who deletes it unasked, it holds something saved
              // as the store has it (another window's, not read here yet):
              // asked about instead, while the window still shows its Profile.
              self->AskToDeleteFolderAgain(target_id);
            }
            std::move(done).Run(ok, ver, std::move(err), std::move(applied));
          },
          weak_factory_.GetWeakPtr(), pid, folder_id, std::move(done)));
}

void ZanInvarSidebar::OnFolderDeletedByUser(const std::string& pid,
                                            const base::DictValue& applied) {
  const base::DictValue* snapshot = applied.FindDict("deletedSnapshot");
  const std::string* folder_id =
      snapshot ? snapshot->FindString("folderId") : nullptr;
  const base::ListValue* gone =
      snapshot ? snapshot->FindList("folders") : nullptr;
  std::optional<std::string> json =
      snapshot ? base::WriteJson(*snapshot) : std::nullopt;
  if (!folder_id || !gone || !json) {
    return;
  }
  std::set<std::string> removed;
  for (const base::Value& entry : *gone) {
    const base::DictValue* ed = entry.GetIfDict();
    const base::DictValue* folder = ed ? ed->FindDict("folder") : nullptr;
    if (const std::string* fid = folder ? folder->FindString("id") : nullptr) {
      removed.insert(*fid);
    }
  }
  TakeFolderWrite(pid, applied);
  zan::TabUndoEntry entry;
  entry.kind = zan::TabUndoOpKind::kDeleteFolder;
  entry.delete_folder.folder_id = *folder_id;
  entry.delete_folder.snapshot_json = std::move(*json);
  // The tabs it held in this window stay open, in no folder now: which they
  // are, for its undo to put them back.
  if (auto p_it = tab_placements_by_profile_.find(pid);
      p_it != tab_placements_by_profile_.end()) {
    for (auto& [tid, pl] : p_it->second) {
      if (removed.contains(pl.folder_id)) {
        zan::DeletedFolderTabRecord tab;
        tab.tab_id = tid;
        tab.folder_id = std::exchange(pl.folder_id, std::string());
        entry.delete_folder.tabs.push_back(std::move(tab));
      }
    }
  }
  // (the redo of this very deletion, when that is what it was, is used up)
  tab_undo_stack_.PushDeletion(pid, std::move(entry));
  // (said while the window still shows that Profile: the undo it names is of
  // the Profile's history shown)
  if (GetActiveProfileId() == pid) {
    ShowToastIfActive(
        zan::FormatFolderDeletedToast(BUILDFLAG(IS_MAC)),
        base::BindOnce(&ZanInvarSidebar::UndoDeletionBySerial,
                       weak_factory_.GetWeakPtr(), pid,
                       tab_undo_stack_.TopSerial(pid)));
  }
  SaveSessionPlacements();
  PushSnapshot();
}

bool ZanInvarSidebar::AskToDeleteFolderAgain(const std::string& folder_id) {
  if (!shell_view_ || !ZanInvarLoader::ForSidebar()->HasCapability(
                          ZAN_INVAR_CAP_FOLDER_DELETE_ASK)) {
    return false;
  }
  shell_view_->ShowCommandOverlay("confirmDeleteFolder", "all", folder_id);
  return true;
}

bool ZanInvarSidebar::UndoDeleteFolder(const std::string& pid,
                                       zan::DeleteFolderUndoRecord record) {
  auto* store = ZanSharedStore::GetInstance();
  std::optional<base::DictValue> snapshot = base::JSONReader::ReadDict(
      record.snapshot_json, base::JSON_PARSE_CHROMIUM_EXTENSIONS);
  // (back already, another window's undo: nothing to do)
  if (!store || !snapshot || FindFolder(pid, record.folder_id, nullptr)) {
    return false;
  }
  store->RestoreFolder(
      pid, std::move(*snapshot), reinterpret_cast<uintptr_t>(this),
      base::BindOnce(
          [](base::WeakPtr<ZanInvarSidebar> self, std::string undo_pid,
             zan::DeleteFolderUndoRecord undo_record, bool ok,
             uint64_t /*ver*/, std::string err, base::DictValue applied) {
            if (!self) {
              return;
            }
            if (ok) {
              self->OnDeletedFolderRestored(undo_pid, std::move(undo_record),
                                            applied);
              return;
            }
            // Not written this time (the disk, or the Profile's file with no
            // room left for it): nothing came back, and it is still there to
            // undo. Refused for what it is (back already, its Profile's state
            // gone), it has nothing more to undo.
            if (err == "disk_write_failed" || err == "payload_too_large") {
              zan::TabUndoEntry entry;
              entry.kind = zan::TabUndoOpKind::kDeleteFolder;
              entry.delete_folder = std::move(undo_record);
              self->tab_undo_stack_.PushUndoPreservingRedo(undo_pid,
                                                           std::move(entry));
            }
          },
          weak_factory_.GetWeakPtr(), pid, std::move(record)));
  return true;
}

void ZanInvarSidebar::OnDeletedFolderRestored(
    const std::string& pid,
    zan::DeleteFolderUndoRecord record,
    const base::DictValue& applied) {
  // (the folder known here before its tabs are placed in it: the store's change
  // event only asks for a re-read, which lands later)
  TakeFolderWrite(pid, applied);
  // (undone by its key, its toast has nothing left to undo)
  if (shell_view_) {
    shell_view_->DismissActionToast();
  }
  std::map<std::string, std::string> folder_spaces;
  if (const base::ListValue* folders = applied.FindList("folders")) {
    for (const base::Value& fitem : *folders) {
      const base::DictValue* fd = fitem.GetIfDict();
      if (const std::string* fid = fd ? fd->FindString("id") : nullptr) {
        const std::string* space = fd->FindString("spaceId");
        folder_spaces[*fid] = space ? *space : std::string();
      }
    }
  }
  // Its tabs go back in: those still open here that no folder holds since.
  if (auto p_it = tab_placements_by_profile_.find(pid);
      p_it != tab_placements_by_profile_.end()) {
    for (const zan::DeletedFolderTabRecord& tab : record.tabs) {
      auto pl = p_it->second.find(tab.tab_id);
      auto folder = folder_spaces.find(tab.folder_id);
      if (pl != p_it->second.end() && folder != folder_spaces.end() &&
          zan::ShouldReturnTabToFolder(pl->second.folder_id,
                                       pl->second.space_id, folder->second)) {
        pl->second.folder_id = tab.folder_id;
      }
    }
  }
  zan::TabRedoEntry redo;
  redo.kind = zan::TabUndoOpKind::kDeleteFolder;
  redo.folder_id = record.folder_id;
  tab_undo_stack_.PushRedo(pid, std::move(redo));
  SaveSessionPlacements();
  PushSnapshot();
}

// Delete Space recorded, undone and redone (zan_tab_undo_policy.h).
zan::DeleteSpaceUndoRecord ZanInvarSidebar::CollectDeleteSpaceUndoRecord(
    const std::string& space_id) const {
  zan::DeleteSpaceUndoRecord record;
  record.space_id = space_id;
  record.was_active_space = (active_space_id_ == space_id);
  BrowserWindowInterface* active_browser = GetActiveBrowser();
  TabStripModel* model =
      active_browser ? active_browser->GetTabStripModel() : nullptr;
  Profile* prof = active_browser ? active_browser->GetProfile() : nullptr;
  if (!model || !prof || prof->IsOffTheRecord()) {
    return record;
  }
  const std::string pid = ProfileIdFor(prof);
  const auto p_it = tab_placements_by_profile_.find(pid);
  for (int i = 0; i < model->count(); ++i) {
    content::WebContents* wc = model->GetWebContentsAt(i);
    if (!wc || IsEmptyPlaceholderTab(wc)) {
      continue;
    }
    const int tid = sessions::SessionTabHelper::IdForTab(wc).id();
    // (an Essential's tab stays, moved to the Space the window falls back to)
    if (IsTabBoundToEssential(pid, tid)) {
      continue;
    }
    zan::DeletedSpaceTabRecord tab;
    std::string tab_space = active_space_id_;
    std::string tab_folder;
    if (p_it != tab_placements_by_profile_.end()) {
      if (auto pit = p_it->second.find(tid); pit != p_it->second.end()) {
        if (!pit->second.space_id.empty()) {
          tab_space = pit->second.space_id;
        }
        tab_folder = pit->second.folder_id;
        tab.pin_id = pit->second.pin_id;
        tab.pinned_url = pit->second.pinned_url;
        // (asleep and to wake at its pin, it is there already)
        if (pit->second.reset_from_url == wc->GetVisibleURL().spec()) {
          tab.url = tab.pinned_url;
        }
      }
    }
    if (tab_space != space_id) {
      continue;
    }
    const GURL& url = wc->GetVisibleURL();
    if (!url.is_valid() || url.is_empty()) {
      continue;
    }
    if (tab.url.empty()) {
      tab.url = url.spec();
    }
    tab.pinned = model->IsTabPinned(i);
    tab.folder_id = std::move(tab_folder);
    tab.was_active = (i == model->active_index());
    record.tabs.push_back(std::move(tab));
  }
  return record;
}

void ZanInvarSidebar::OnSpaceDeletedByUser(const std::string& pid,
                                           zan::DeleteSpaceUndoRecord record,
                                           const base::DictValue& applied) {
  const base::DictValue* snapshot = applied.FindDict("deletedSnapshot");
  std::optional<std::string> json =
      snapshot ? base::WriteJson(*snapshot) : std::nullopt;
  if (pid.empty() || !json) {
    return;
  }
  record.snapshot_json = std::move(*json);
  zan::TabUndoEntry entry;
  entry.kind = zan::TabUndoOpKind::kDeleteSpace;
  entry.delete_space = std::move(record);
  // (this Space's own redo, when it is the next, is used up and the others
  // stay, whether its dialog or a menu deleted it; any other Space deleted is
  // a new operation)
  tab_undo_stack_.PushDeletion(pid, std::move(entry));
  // (its tabs come back only while the window shows its Profile: no Undo in
  // another)
  base::OnceClosure undo;
  if (GetActiveProfileId() == pid) {
    undo = base::BindOnce(&ZanInvarSidebar::UndoDeletionBySerial,
                          weak_factory_.GetWeakPtr(), pid,
                          tab_undo_stack_.TopSerial(pid));
  }
  ShowToastIfActive(zan::FormatSpaceDeletedToast(BUILDFLAG(IS_MAC)),
                    std::move(undo));
}

void ZanInvarSidebar::UndoDeletionBySerial(const std::string& pid,
                                           uint64_t serial) {
  if (GetActiveProfileId() != pid) {
    return;
  }
  std::optional<zan::TabUndoEntry> entry = tab_undo_stack_.Take(pid, serial);
  if (!entry) {
    return;  // Undone already, by its key.
  }
  if (entry->kind == zan::TabUndoOpKind::kDeleteSpace) {
    UndoDeleteSpace(pid, std::move(entry->delete_space));
  } else if (entry->kind == zan::TabUndoOpKind::kDeleteFolder) {
    UndoDeleteFolder(pid, std::move(entry->delete_folder));
  } else if (entry->kind == zan::TabUndoOpKind::kSpaceIntoFolder) {
    UndoSpaceIntoFolder(pid, std::move(entry->space_into_folder));
  }
}

bool ZanInvarSidebar::UndoDeleteSpace(const std::string& pid,
                                      zan::DeleteSpaceUndoRecord record) {
  auto* store = ZanSharedStore::GetInstance();
  std::optional<base::DictValue> snapshot = base::JSONReader::ReadDict(
      record.snapshot_json, base::JSON_PARSE_CHROMIUM_EXTENSIONS);
  if (!store || !snapshot) {
    return false;
  }
  for (const base::Value& item : cached_spaces_) {
    const base::DictValue* sp = item.GetIfDict();
    const std::string* sid = sp ? sp->FindString("id") : nullptr;
    if (sid && *sid == record.space_id) {
      return false;  // Back already (another window's undo): nothing to do.
    }
  }
  store->RestoreSpace(
      std::move(*snapshot), reinterpret_cast<uintptr_t>(this),
      base::BindOnce(
          [](base::WeakPtr<ZanInvarSidebar> self, std::string undo_pid,
             zan::DeleteSpaceUndoRecord undo_record, bool ok, uint64_t /*ver*/,
             std::string /*err*/, base::DictValue applied) {
            if (self && ok) {
              self->OnDeletedSpaceRestored(undo_pid, std::move(undo_record),
                                           applied);
            }
          },
          weak_factory_.GetWeakPtr(), pid, std::move(record)));
  return true;
}

void ZanInvarSidebar::OnDeletedSpaceRestored(
    const std::string& pid,
    zan::DeleteSpaceUndoRecord record,
    const base::DictValue& applied) {
  // (the Space known here before its tabs are placed in it: the store's change
  // event only asks for a re-read, which lands later)
  if (const base::ListValue* spaces = applied.FindList("spaces")) {
    cached_spaces_ = spaces->Clone();
    spaces_loaded_ = true;
  }
  if (shell_view_) {
    shell_view_->DismissActionToast();
  }
  BrowserWindowInterface* active_browser = GetActiveBrowser();
  Profile* prof = active_browser ? active_browser->GetProfile() : nullptr;
  TabStripModel* model =
      active_browser ? active_browser->GetTabStripModel() : nullptr;
  base::WeakPtr<ZanInvarSidebar> weak = weak_factory_.GetWeakPtr();
  // Its tabs come back only to the Profile they were in, shown in this window.
  if (prof && model && !prof->IsOffTheRecord() && ProfileIdFor(prof) == pid) {
    // (its pins as well, before a tab of theirs asks for one)
    const auto snapshot = base::JSONReader::ReadDict(
        record.snapshot_json, base::JSON_PARSE_CHROMIUM_EXTENSIONS);
    if (const base::ListValue* pins =
            snapshot ? snapshot->FindList("pinnedTabs") : nullptr;
        pins && cached_favorites_profile_id_ == pid) {
      for (const base::Value& pin : *pins) {
        const base::DictValue* dict = pin.GetIfDict();
        const std::string* id = dict ? dict->FindString("id") : nullptr;
        if (id && !FindPin(*id)) {
          PendingRemovedPins().erase({pid, *id});
          EraseForgottenPin(pid, *id);
          cached_pins_.Append(pin.Clone());
        }
      }
    }
    if (!OpenTabsOfSpace(pid, record)) {
      return;
    }
    PushSnapshot();
    if (!weak) {
      return;
    }
  }
  zan::TabRedoEntry redo;
  redo.kind = zan::TabUndoOpKind::kDeleteSpace;
  redo.space_id = record.space_id;
  tab_undo_stack_.PushRedo(pid, std::move(redo));
}

// The tabs of `record` opened anew in its Space, in the browser this window
// shows (Profile `pid`'s), and the one that was in front in front again when
// the window showed that Space. False once the window is gone; `all_open` says
// whether every one was opened.
bool ZanInvarSidebar::OpenTabsOfSpace(
    const std::string& pid,
    const zan::DeleteSpaceUndoRecord& record,
    bool* all_open) {
  BrowserWindowInterface* active_browser = GetActiveBrowser();
  TabStripModel* model =
      active_browser ? active_browser->GetTabStripModel() : nullptr;
  if (!model) {
    return true;
  }
  bool cut_short = false;
  base::WeakPtr<ZanInvarSidebar> weak = weak_factory_.GetWeakPtr();
  const bool was_suppressed = suppress_background_tab_toast_;
  suppress_background_tab_toast_ = true;
  content::WebContents* to_activate = nullptr;
  for (const zan::DeletedSpaceTabRecord& tab : record.tabs) {
    const GURL url(tab.url);
    if (!url.is_valid()) {
      continue;
    }
    content::WebContents* wc = chrome::AddAndReturnTabAt(
        active_browser, url, -1, /*foreground=*/false);
    if (!weak) {
      return false;
    }
    if (!wc || GetActiveBrowser() != active_browser ||
        active_browser->GetTabStripModel() != model) {
      cut_short = true;
      break;
    }
    const int tid = sessions::SessionTabHelper::IdForTab(wc).id();
    if (tab.pinned) {
      const int idx = model->GetIndexOfWebContents(wc);
      if (idx != TabStripModel::kNoTab && !model->IsTabPinned(idx)) {
        model->SetTabPinned(idx, true);
        if (!weak) {
          return false;
        }
      }
    }
    auto& placement = tab_placements_by_profile_[pid][tid];
    placement.space_id = record.space_id;
    placement.folder_id = tab.folder_id;
    if (tab.pinned && !tab.pin_id.empty()) {
      placement.pinned_url = tab.pinned_url;
      placement.pin_id = tab.pin_id;
      placement.AgreeWithPin();
    }
    SaveSessionTab(wc);
    if (tab.was_active) {
      to_activate = wc;
    }
  }
  suppress_background_tab_toast_ = was_suppressed;
  if (all_open) {
    *all_open = !cut_short;
  }
  if (record.was_active_space && GetActiveBrowser() == active_browser &&
      active_browser->GetTabStripModel() == model) {
    active_space_id_ = record.space_id;
    SaveWindowSpace(active_browser, active_space_id_);
    if (to_activate) {
      const int idx = model->GetIndexOfWebContents(to_activate);
      if (idx != TabStripModel::kNoTab) {
        model->ActivateTabAt(idx);
        if (!weak) {
          return false;
        }
      }
    }
  }
  return true;
}

void ZanInvarSidebar::OnTabWillBeRemoved(tabs::TabInterface* tab, int index) {
  if (!observed_model_ || !tab || observed_model_->closing_all() ||
      index < 0 || index >= observed_model_->count()) {
    return;
  }
  content::WebContents* wc = tab->GetContents();
  if (!wc || IsEmptyPlaceholderTab(wc)) {
    return;
  }
  const int tid = sessions::SessionTabHelper::IdForTab(wc).id();
  if (tid <= 0) {
    return;
  }
  const std::string active_pid = GetActiveProfileId();
  zan::ClosedTabRecord rec;
  const GURL& url = wc->GetVisibleURL();
  if (url.is_valid() && !url.is_empty()) {
    rec.url = url.spec();
  }
  rec.prev_index = index;
  rec.pinned = observed_model_->IsTabPinned(index);
  rec.was_active = (index == observed_model_->active_index());
  const int first_non_pinned = observed_model_->IndexOfFirstNonPinnedTab();
  const int part_min = rec.pinned ? 0 : first_non_pinned;
  const int part_max =
      rec.pinned ? (first_non_pinned - 1) : (observed_model_->count() - 1);
  if (index - 1 >= part_min && index - 1 <= part_max) {
    if (content::WebContents* left_wc =
            observed_model_->GetWebContentsAt(index - 1);
        left_wc && !IsEmptyPlaceholderTab(left_wc)) {
      rec.prev_left_tab_id = sessions::SessionTabHelper::IdForTab(left_wc).id();
    }
  }
  if (index + 1 >= part_min && index + 1 <= part_max) {
    if (content::WebContents* right_wc =
            observed_model_->GetWebContentsAt(index + 1);
        right_wc && !IsEmptyPlaceholderTab(right_wc)) {
      rec.prev_right_tab_id =
          sessions::SessionTabHelper::IdForTab(right_wc).id();
    }
  }
  rec.space_id = active_space_id_;
  if (auto p_it = tab_placements_by_profile_.find(active_pid);
      p_it != tab_placements_by_profile_.end()) {
    if (auto pit = p_it->second.find(tid); pit != p_it->second.end()) {
      if (!pit->second.space_id.empty()) {
        rec.space_id = pit->second.space_id;
      }
      rec.folder_id = pit->second.folder_id;
    }
  }
  pending_close_undo_by_tid_[tid] = std::move(rec);
}

void ZanInvarSidebar::RecordRemovedTabsForUndo(
    const std::vector<TabStripModelChange::RemovedTab>& removed_tabs,
    const std::string& active_pid,
    bool closing_all) {
  std::vector<zan::ClosedTabRecord> closed_for_undo;
  for (const auto& removed : removed_tabs) {
    if (!removed.contents) {
      continue;
    }
    const int tid =
        sessions::SessionTabHelper::IdForTab(removed.contents).id();
    const auto archive_it = pending_archives_.find(tid);
    const bool was_pending_archive = archive_it != pending_archives_.end();
    auto snap_it = pending_close_undo_by_tid_.find(tid);
    if (snap_it == pending_close_undo_by_tid_.end()) {
      continue;
    }
    zan::ClosedTabRecord rec = std::move(snap_it->second);
    pending_close_undo_by_tid_.erase(snap_it);
    const bool is_deleted = removed.remove_reason == TabRemovedReason::kDeleted;
    if (removed.session_id.has_value() && removed.session_id->is_valid()) {
      rec.restore_entry_id = removed.session_id->id();
    }
    // (cleared from Today: its batch's toast undoes it, not this stack)
    if (was_pending_archive && is_deleted && !closing_all &&
        zan::IsValidClosedTabRecord(rec)) {
      if (auto batch =
              clear_today_batches_.find(archive_it->second.clear_today_batch_id);
          batch != clear_today_batches_.end()) {
        batch->second.tabs.push_back(std::move(rec));
        continue;
      }
    }
    if (!zan::ShouldRecordClosedTabUndo({
            .is_placeholder = IsEmptyPlaceholderTab(removed.contents),
            .is_deleted_reason = is_deleted,
            .is_closing_all = closing_all,
            .is_suppressed = suppress_close_tab_undo_depth_ > 0,
            .is_pending_archive = was_pending_archive,
        })) {
      continue;
    }
    if (zan::IsValidClosedTabRecord(rec)) {
      closed_for_undo.push_back(std::move(rec));
    }
  }
  if (closed_for_undo.empty() || active_pid.empty()) {
    return;
  }
  if (active_close_tab_undo_batch_.has_value()) {
    for (auto& rec : closed_for_undo) {
      active_close_tab_undo_batch_->tabs.push_back(std::move(rec));
    }
    return;
  }
  zan::TabUndoEntry entry;
  entry.kind = zan::TabUndoOpKind::kCloseTab;
  entry.close_tab.tabs = std::move(closed_for_undo);
  entry.close_tab.prev_active_space_id = active_space_id_;
  tab_undo_stack_.Push(active_pid, std::move(entry));
}

void ZanInvarSidebar::BeginCloseTabUndoBatch(const std::string& pid,
                                             bool is_redo) {
  if (pid.empty() || active_close_tab_undo_batch_.has_value()) {
    return;
  }
  ActiveCloseTabUndoBatch batch;
  batch.profile_id = pid;
  batch.prev_active_space_id = active_space_id_;
  batch.is_redo = is_redo;
  active_close_tab_undo_batch_ = std::move(batch);
}

void ZanInvarSidebar::EndCloseTabUndoBatch() {
  if (!active_close_tab_undo_batch_.has_value()) {
    return;
  }
  ActiveCloseTabUndoBatch batch = std::move(*active_close_tab_undo_batch_);
  active_close_tab_undo_batch_.reset();
  if (batch.profile_id.empty() || batch.tabs.empty()) {
    return;
  }
  zan::TabUndoEntry entry;
  entry.kind = zan::TabUndoOpKind::kCloseTab;
  entry.close_tab.tabs = std::move(batch.tabs);
  entry.close_tab.prev_active_space_id = std::move(batch.prev_active_space_id);
  if (batch.is_redo) {
    tab_undo_stack_.PushUndoPreservingRedo(batch.profile_id, std::move(entry));
  } else {
    tab_undo_stack_.Push(batch.profile_id, std::move(entry));
  }
}

bool ZanInvarSidebar::UndoCloseTab(const std::string& pid,
                                   zan::CloseTabUndoRecord record) {
  BrowserWindowInterface* active_browser = GetActiveBrowser();
  TabStripModel* model =
      active_browser ? active_browser->GetTabStripModel() : nullptr;
  Profile* prof = active_browser ? active_browser->GetProfile() : nullptr;
  if (!model || !prof || record.tabs.empty()) {
    return false;
  }

  std::set<std::string> profile_spaces;
  const std::string fallback_space = EffectiveSpaceId(&profile_spaces);
  auto folder_exists = [&](const std::string& folder_id) -> bool {
    if (folder_id.empty()) {
      return true;
    }
    if (cached_favorites_profile_id_ != pid) {
      return false;
    }
    for (const base::Value& fitem : cached_folders_) {
      if (const base::DictValue* fd = fitem.GetIfDict()) {
        const std::string* fid = fd->FindString("id");
        if (fid && *fid == folder_id) {
          return true;
        }
      }
    }
    return false;
  };

  base::WeakPtr<ZanInvarSidebar> weak = weak_factory_.GetWeakPtr();
  auto alive = [&]() -> bool {
    if (!weak) {
      return false;
    }
    BrowserWindowInterface* now = GetActiveBrowser();
    return now == active_browser && now->GetTabStripModel() == model;
  };

  const bool was_suppressed = suppress_background_tab_toast_;
  suppress_background_tab_toast_ = true;
  auto restore_toast_flag = [&]() {
    if (weak) {
      weak->suppress_background_tab_toast_ = was_suppressed;
    }
  };

  std::vector<int> restored_tab_ids;
  int to_activate_tid = -1;
  std::string to_activate_space;

  // Restore in reverse removal order so neighbor anchors recorded during
  // sequential or batch closes land each tab back in its original slot.
  for (auto it = record.tabs.rbegin(); it != record.tabs.rend(); ++it) {
    if (!alive()) {
      break;
    }
    const zan::ClosedTabRecord& rec = *it;
    content::WebContents* wc = nullptr;
    if (rec.restore_entry_id > 0 && !prof->IsOffTheRecord()) {
      if (sessions::TabRestoreService* service =
              TabRestoreServiceFactory::GetForProfileIfExisting(prof)) {
        if (sessions::LiveTabContext* context =
                BrowserLiveTabContext::From(active_browser)) {
          auto restored = service->RestoreEntryById(
              context, SessionID::FromSerializedValue(rec.restore_entry_id),
              WindowOpenDisposition::kNewBackgroundTab);
          if (!weak) {
            return true;
          }
          if (!alive()) {
            break;
          }
          if (restored && !restored->empty()) {
            for (sessions::LiveTab* lt : *restored) {
              if (!lt) {
                continue;
              }
              const int restored_tid = lt->GetSessionID().id();
              if (const auto idx = FindTabIndexById(model, restored_tid)) {
                wc = model->GetWebContentsAt(*idx);
                break;
              }
            }
          }
        }
      }
    }
    if (!wc && !rec.url.empty()) {
      const GURL url(rec.url);
      if (url.is_valid()) {
        wc = chrome::AddAndReturnTabAt(active_browser, url, -1,
                                       /*foreground=*/false);
        if (!weak) {
          return true;
        }
        if (!alive()) {
          break;
        }
      }
    }
    if (!wc) {
      continue;
    }
    const int cur_idx = model->GetIndexOfWebContents(wc);
    if (cur_idx == TabStripModel::kNoTab) {
      continue;
    }
    const int new_tid = sessions::SessionTabHelper::IdForTab(wc).id();
    if (new_tid <= 0) {
      continue;
    }
    if (const TabPlacement* pl = FindTabPlacement(pid, new_tid);
        pl && !pl->pin_id.empty()) {
      uint64_t inflight_remove_gen = 0;
      if (const auto rit = PendingRemovedPins().find({pid, pl->pin_id});
          rit != PendingRemovedPins().end() && rit->second.min_store_ver == 0) {
        inflight_remove_gen = rit->second.remove_gen;
      }
      const auto gone = ForgottenPins().find({pid, pl->pin_id});
      const bool has_snap =
          gone != ForgottenPins().end() && !gone->second.empty();
      const bool not_ready =
          cached_favorites_profile_id_ != pid || !folders_loaded_for_profile_;
      if (inflight_remove_gen != 0 || (not_ready && has_snap)) {
        deferred_revive_pins_[{pid, pl->pin_id}] = {new_tid,
                                                    inflight_remove_gen};
      }
    }
    if (model->IsTabPinned(cur_idx) != rec.pinned) {
      model->SetTabPinned(cur_idx, rec.pinned);
      if (!weak) {
        return true;
      }
      if (!alive()) {
        break;
      }
    }
    const std::string target_space =
        (!rec.space_id.empty() && profile_spaces.contains(rec.space_id))
            ? rec.space_id
            : fallback_space;
    const std::string target_folder =
        (!rec.folder_id.empty() && folder_exists(rec.folder_id))
            ? rec.folder_id
            : std::string();
    if (const auto idx = FindTabIndexById(model, new_tid)) {
      if (content::WebContents* live_wc = model->GetWebContentsAt(*idx)) {
        auto& placement = tab_placements_by_profile_[pid][new_tid];
        placement.space_id = target_space;
        placement.folder_id = target_folder;
        SaveSessionTab(live_wc);
      }
    }
    if (const auto idx = FindTabIndexById(model, new_tid)) {
      const std::optional<int> left_idx =
          rec.prev_left_tab_id > 0
              ? FindTabIndexById(model, rec.prev_left_tab_id)
              : std::nullopt;
      const std::optional<int> right_idx =
          rec.prev_right_tab_id > 0
              ? FindTabIndexById(model, rec.prev_right_tab_id)
              : std::nullopt;
      const auto target_idx = zan::ComputeAnchoredUndoMoveIndex(
          *idx, rec.prev_index >= 0 ? rec.prev_index : *idx, left_idx,
          right_idx, model->IsTabPinned(*idx),
          model->IndexOfFirstNonPinnedTab(), model->count());
      if (target_idx && *target_idx != *idx) {
        model->MoveWebContentsAt(*idx, *target_idx, false);
        if (!weak) {
          return true;
        }
        if (!alive()) {
          break;
        }
      }
    }
    restored_tab_ids.push_back(new_tid);
    if (rec.was_active) {
      to_activate_tid = new_tid;
      to_activate_space = target_space;
    }
  }
  restore_toast_flag();

  if (restored_tab_ids.empty()) {
    return false;
  }

  if (alive() && to_activate_tid > 0) {
    if (!to_activate_space.empty() &&
        profile_spaces.contains(to_activate_space) &&
        active_space_id_ != to_activate_space) {
      active_space_id_ = to_activate_space;
      SaveWindowSpace(active_browser, active_space_id_);
    }
    if (const auto idx = FindTabIndexById(model, to_activate_tid)) {
      model->ActivateTabAt(*idx);
      if (!weak) {
        return true;
      }
    }
  }

  std::reverse(restored_tab_ids.begin(), restored_tab_ids.end());
  zan::TabRedoEntry redo;
  redo.kind = zan::TabUndoOpKind::kCloseTab;
  redo.close_tab.tab_ids = std::move(restored_tab_ids);
  tab_undo_stack_.PushRedo(pid, std::move(redo));
  PushSnapshot();
  return true;
}

void ZanInvarSidebar::UndoClearToday(
    const std::string& pid,
    zan::CloseTabUndoRecord record,
    const std::vector<std::string>& archive_ids) {
  if (GetActiveProfileId() != pid) {
    return;
  }
  base::WeakPtr<ZanInvarSidebar> weak = weak_factory_.GetWeakPtr();
  // (the archive keeps them unless they are open here again)
  if (!UndoCloseTab(pid, std::move(record)) || !weak ||
      GetActiveProfileId() != pid) {
    return;
  }
  if (auto* store = ZanSharedStore::GetInstance()) {
    for (const std::string& id : archive_ids) {
      store->WriteProfile(pid, MakeCollectionRemovePatch("archivedTabs", id),
                          reinterpret_cast<uintptr_t>(this), base::DoNothing());
    }
  }
}

bool ZanInvarSidebar::RedoCloseTab(const std::string& pid,
                                   zan::CloseTabRedoRecord record) {
  BrowserWindowInterface* active_browser = GetActiveBrowser();
  TabStripModel* model =
      active_browser ? active_browser->GetTabStripModel() : nullptr;
  if (!model || record.tab_ids.empty()) {
    return false;
  }
  std::vector<int> live_ids;
  for (int tid : record.tab_ids) {
    if (tid > 0 && FindTabIndexById(model, tid).has_value()) {
      live_ids.push_back(tid);
    }
  }
  if (live_ids.empty()) {
    return false;
  }
  base::WeakPtr<ZanInvarSidebar> weak = weak_factory_.GetWeakPtr();
  BeginCloseTabUndoBatch(pid, /*is_redo=*/true);
  struct ScopedBatchEnd {
    base::WeakPtr<ZanInvarSidebar> self;
    ~ScopedBatchEnd() {
      if (self) {
        self->EndCloseTabUndoBatch();
      }
    }
  } end_batch{weak};
  for (int tid : live_ids) {
    if (!weak) {
      return true;
    }
    BrowserWindowInterface* now = GetActiveBrowser();
    if (now != active_browser || !now || now->GetTabStripModel() != model) {
      break;
    }
    const auto idx = FindTabIndexById(model, tid);
    if (!idx) {
      continue;
    }
    CloseTabForUser(model, *idx);
    if (!weak) {
      return true;
    }
  }
  return true;
}

bool ZanInvarSidebar::HandleRedoTabOperationShortcut() {
  const std::string pid = GetActiveProfileId();
  if (pid.empty()) {
    return false;
  }
  std::set<std::string> profile_spaces;
  (void)EffectiveSpaceId(&profile_spaces);
  while (auto redo = tab_undo_stack_.PeekRedo(pid)) {
    if (redo->kind == zan::TabUndoOpKind::kCloseTab) {
      auto popped = tab_undo_stack_.PopRedo(pid);
      if (popped && RedoCloseTab(pid, std::move(popped->close_tab))) {
        return true;
      }
      continue;
    }
    if (redo->kind == zan::TabUndoOpKind::kDeleteFolder) {
      // (the Profile's folders not read here, after a switch to it or a read
      // that failed: whether it is there cannot be told, so nothing is done
      // and the redo stays)
      if (cached_favorites_profile_id_ != pid || !folders_loaded_for_profile_) {
        return true;
      }
      bool holds = false;
      const bool there = FindFolder(pid, redo->folder_id, &holds);
      const zan::RedoDeleteFolderDecision plan =
          zan::PlanRedoDeleteFolder(there, holds);
      if (plan == zan::RedoDeleteFolderDecision::kDeleteNow) {
        // Recorded for undo as it goes, this redo used up by it. Only while it
        // holds nothing saved as the store has it: with something put in it
        // since that this window has not read (another window's), it is asked
        // about instead (DeleteFolderForUser).
        DeleteFolderForUser(pid, redo->folder_id, /*only_if_empty=*/true,
                            base::DoNothing());
        return true;
      }
      if (plan == zan::RedoDeleteFolderDecision::kAsk) {
        // Asked again in the window's dialog. Called off, the redo stays. With
        // nowhere to ask, it is not deleted unasked: its redo is dropped, and
        // the press is taken all the same, the redo under it left for the
        // next one.
        if (!AskToDeleteFolderAgain(redo->folder_id)) {
          tab_undo_stack_.DropRedo(pid);
        }
        return true;
      }
      // (gone since: there is nothing to delete again)
      tab_undo_stack_.DropRedo(pid);
      continue;
    }
    // (gone since, or the last one left: there is nothing to delete again)
    if (redo->kind != zan::TabUndoOpKind::kDeleteSpace || !shell_view_ ||
        !profile_spaces.contains(redo->space_id) ||
        profile_spaces.size() <= 1) {
      tab_undo_stack_.DropRedo(pid);
      continue;
    }
    // Asked again in the window's dialog: `deleteSpace` from it is what
    // deletes (and records the new undo, using this redo up). Called off, the
    // redo stays.
    shell_view_->ShowCommandOverlay("confirmDeleteSpace", "all",
                                    redo->space_id);
    return true;
  }
  return false;
}

void ZanInvarSidebar::RecordTabForSpaceIfValid(const std::string& profile_id,
                                               const std::string& space_id,
                                               content::WebContents* wc) {
  if (profile_id.empty() || space_id.empty() || !wc ||
      IsEmptyPlaceholderTab(wc)) {
    return;
  }
  const int tid = sessions::SessionTabHelper::IdForTab(wc).id();
  if (tid <= 0) {
    return;
  }
  std::set<std::string> profile_spaces;
  (void)EffectiveSpaceId(&profile_spaces);
  std::string tab_space;
  if (auto pit = tab_placements_by_profile_.find(profile_id);
      pit != tab_placements_by_profile_.end()) {
    if (auto tit = pit->second.find(tid); tit != pit->second.end()) {
      tab_space = tit->second.space_id;
    }
  }
  zan::SpaceTabEntry entry;
  entry.tab_id = tid;
  entry.space_id = tab_space;
  entry.is_placeholder = false;
  entry.is_essential = IsTabBoundToEssential(profile_id, tid);
  entry.in_valid_space =
      profile_spaces.empty() || tab_space.empty() ||
      profile_spaces.contains(tab_space);
  if (zan::ShouldRecordActiveTabForSpace(entry, space_id)) {
    space_active_tabs_.Record(profile_id, space_id, tid);
  }
}

void ZanInvarSidebar::RecordCurrentSpaceActiveTab(
    BrowserWindowInterface* browser,
    const std::string& profile_id,
    const std::string& space_id) {
  if (!browser || profile_id.empty() || space_id.empty()) {
    return;
  }
  TabStripModel* model = browser->GetTabStripModel();
  if (!model) {
    return;
  }
  content::WebContents* wc = model->GetActiveWebContents();
  if (!wc || IsEmptyPlaceholderTab(wc)) {
    space_active_tabs_.ClearSpace(profile_id, space_id);
    return;
  }
  RecordTabForSpaceIfValid(profile_id, space_id, wc);
}

bool ZanInvarSidebar::SyncSpaceToActivatedTab(BrowserWindowInterface* browser,
                                              TabStripModel* model,
                                              content::WebContents* wc) {
  if (!browser || !model || !wc || IsEmptyPlaceholderTab(wc)) {
    return false;
  }
  const int tab_id = sessions::SessionTabHelper::IdForTab(wc).id();
  if (tab_id <= 0) {
    return false;
  }
  const std::string pid = GetActiveProfileId();
  if (pid.empty()) {
    return false;
  }
  std::set<std::string> profile_spaces;
  const std::string current_space = EffectiveSpaceId(&profile_spaces);
  std::string tab_space;
  if (auto pit = tab_placements_by_profile_.find(pid);
      pit != tab_placements_by_profile_.end()) {
    if (auto tit = pit->second.find(tab_id); tit != pit->second.end()) {
      tab_space = tit->second.space_id;
    }
  }
  const bool is_essential = IsTabBoundToEssential(pid, tab_id);
  const bool tab_space_valid =
      profile_spaces.empty() || profile_spaces.contains(tab_space);
  Profile* profile = browser->GetProfile();
  const bool is_restoring = !profile || SessionRestore::IsRestoring(profile);

  zan::TabActivationSpaceInput in;
  in.active_space_id =
      !active_space_id_.empty() ? std::string_view(active_space_id_)
                                : std::string_view(current_space);
  in.tab_space_id = tab_space;
  in.is_placeholder = false;
  in.is_essential = is_essential;
  in.tab_space_is_valid = tab_space_valid;
  in.is_restoring_session = is_restoring;
  in.suppress_follow = suppress_space_follow_on_activate_;

  bool space_changed = false;
  if (zan::ShouldSwitchSpaceForActivatedTab(in)) {
    active_space_id_ = tab_space;
    SaveWindowSpace(browser, active_space_id_);
    space_changed = true;
  }

  const std::string effective_space =
      !active_space_id_.empty() ? active_space_id_ : current_space;
  zan::SpaceTabEntry entry;
  entry.tab_id = tab_id;
  entry.space_id = tab_space;
  entry.is_placeholder = false;
  entry.is_essential = is_essential;
  entry.in_valid_space =
      profile_spaces.empty() || tab_space.empty() || tab_space_valid;
  if (zan::ShouldRecordActiveTabForSpace(entry, effective_space)) {
    space_active_tabs_.Record(pid, effective_space, tab_id);
  }
  return space_changed;
}

void ZanInvarSidebar::ActivateTabForActiveSpace(
    BrowserWindowInterface* browser) {
  if (!browser || browser->IsDeleteScheduled()) {
    return;
  }
  TabStripModel* model = browser->GetTabStripModel();
  if (!model || model->count() == 0) {
    return;
  }
  const std::string pid = GetActiveProfileId();
  std::string target_space;
  std::vector<std::string> tab_spaces;
  std::vector<zan::SpaceTabEntry> entries;
  CollectSpaceTabEntriesForMru(model, &target_space, &tab_spaces, &entries);
  if (pid.empty() || target_space.empty()) {
    return;
  }

  const int remembered = space_active_tabs_.Lookup(pid, target_space);
  const bool can_insert_placeholder =
      IsShellEnabled() &&
      browser->GetType() == BrowserWindowInterface::TYPE_NORMAL;
  const zan::SpaceSwitchTabDecision decision = zan::PlanTabForSpaceSwitch(
      entries, model->active_index(), target_space, remembered,
      can_insert_placeholder);

  if (decision.action == zan::SpaceSwitchTabAction::kActivateIndex &&
      decision.target_index >= 0 && decision.target_index < model->count()) {
    base::WeakPtr<ZanInvarSidebar> weak = weak_factory_.GetWeakPtr();
    const bool prev_suppress = suppress_space_follow_on_activate_;
    suppress_space_follow_on_activate_ = true;
    model->ActivateTabAt(decision.target_index);
    if (weak) {
      suppress_space_follow_on_activate_ = prev_suppress;
    }
    return;
  }
  if (decision.action == zan::SpaceSwitchTabAction::kInsertPlaceholder) {
    Profile* prof = browser->GetProfile();
    if (!prof || prof->ShutdownStarted()) {
      return;
    }
    std::unique_ptr<content::WebContents> ph =
        content::WebContents::Create(content::WebContents::CreateParams(prof));
    MarkAsEmptyPlaceholderTab(ph.get());
    space_active_tabs_.ClearSpace(pid, target_space);
    model->AppendWebContents(std::move(ph), /*foreground=*/true);
  }
}

void ZanInvarSidebar::CollectSpaceTabEntriesForMru(
    TabStripModel* model,
    std::string* out_active_space_id,
    std::vector<std::string>* out_space_storage,
    std::vector<SpaceTabEntry>* out_entries) const {
  if (!model || !out_active_space_id || !out_space_storage || !out_entries) return;
  const std::string pid = GetActiveProfileId();
  std::set<std::string> profile_spaces;
  *out_active_space_id = EffectiveSpaceId(&profile_spaces);
  const auto pit = tab_placements_by_profile_.find(pid);
  out_space_storage->clear();
  out_space_storage->reserve(static_cast<size_t>(model->count()));
  out_entries->clear();
  out_entries->reserve(static_cast<size_t>(model->count()));
  for (int i = 0; i < model->count(); ++i) {
    content::WebContents* wc = model->GetWebContentsAt(i);
    if (!wc) continue;
    const bool is_ph = IsEmptyPlaceholderTab(wc);
    const int tid = is_ph ? -1 : sessions::SessionTabHelper::IdForTab(wc).id();
    std::string sp;
    if (!is_ph && pit != tab_placements_by_profile_.end()) {
      if (auto tit = pit->second.find(tid); tit != pit->second.end()) sp = tit->second.space_id;
    }
    out_space_storage->push_back(std::move(sp));
    SpaceTabEntry e;
    e.index = i;
    e.tab_id = tid;
    e.space_id = out_space_storage->back();
    e.is_placeholder = is_ph;
    e.is_essential = !is_ph && IsTabBoundToEssential(pid, tid);
    e.is_discarded = !is_ph && IsTabDiscarded(wc);
    e.is_pinned = model->IsTabPinned(i);
    e.in_valid_space = profile_spaces.empty() || out_space_storage->back().empty() ||
                       profile_spaces.contains(out_space_storage->back());
    out_entries->push_back(e);
  }
}

const base::DictValue* ZanInvarSidebar::FindFavorite(
    const std::string& id) const {
  for (const base::Value& item : cached_favorites_) {
    const base::DictValue* favorite = item.GetIfDict();
    const std::string* own = favorite ? favorite->FindString("id") : nullptr;
    if (own && *own == id && !id.empty()) {
      return favorite;
    }
  }
  return nullptr;
}

// The Favorites a write of this window left, told with that write's own answer
// instead of a read later.
void ZanInvarSidebar::TakeFavorites(const std::string& profile_id,
                                    base::DictValue& applied) {
  if (base::ListValue* favorites = applied.FindList("favorites");
      favorites && cached_favorites_profile_id_ == profile_id) {
    cached_favorites_ = std::move(*favorites);
  }
}

// The tab of a Favorite no tab here holds, opened behind the one shown.
std::optional<int> ZanInvarSidebar::OpenFavoriteInBackground(
    BrowserWindowInterface* browser,
    const std::string& id) {
  const std::string pid = GetActiveProfileId();
  const GURL page(std::string(
      NormalizeEssentialUrl(FindFavoriteUrlById(id).value_or(std::string()))));
  TabStripModel* model = browser ? browser->GetTabStripModel() : nullptr;
  if (!model || !page.is_valid() || !page.SchemeIsHTTPOrHTTPS()) {
    return std::nullopt;
  }
  auto self = weak_factory_.GetWeakPtr();
  auto live = browser->GetWeakPtr();
  // (told once it is the Favorite's: never as a tab of its own first)
  snapshot_batch_.Begin();
  content::WebContents* wc = chrome::AddAndReturnTabAt(
      browser, page, model->IndexOfFirstNonPinnedTab(), /*foreground=*/false);
  if (self && live && wc) {
    BindTabToEssential(model, model->GetIndexOfWebContents(wc), pid, id,
                       page.spec());
  }
  if (!self) {
    return std::nullopt;
  }
  if (snapshot_batch_.End()) {
    PushSnapshot();
  }
  return self && live ? FindBoundTabIndexForEssential(model, pid, id)
                      : std::nullopt;
}

// The Favorites in a new order (`ids`), among the places they hold when it is
// written: one another window adds or removes meanwhile is neither lost nor
// brought back.
void ZanInvarSidebar::HandleReorderFavorites(const base::DictValue& params,
                                             int32_t reply_surface_id,
                                             uint64_t req_id) {
  base::ListValue order;
  if (const base::ListValue* ids = params.FindList("ids")) {
    for (const base::Value& id : *ids) {
      if (id.is_string() && IsValidEssentialId(id.GetString())) {
        order.Append(id.GetString());
      }
    }
  }
  if (order.empty()) {
    Reply(reply_surface_id, req_id, false, base::Value("missing_ids"));
    return;
  }
  const std::string pid = GetActiveProfileId();
  ZanSharedStore::GetInstance()->WriteProfile(
      pid, MakeCollectionOrderPatch("favorites", std::move(order), pid),
      reinterpret_cast<uintptr_t>(this),
      base::BindOnce(
          [](base::WeakPtr<ZanInvarSidebar> self, int32_t sid, uint64_t gen,
             uint64_t rid, std::string profile_id, bool ok, uint64_t /*ver*/,
             std::string err, base::DictValue applied) {
            if (!self) {
              return;
            }
            self->TakeFavorites(profile_id, applied);
            self->PushSnapshot();
            self->ReplyForMount(
                sid, gen, rid, ok,
                ok ? base::Value(true) : base::Value(std::move(err)));
          },
          weak_factory_.GetWeakPtr(), reply_surface_id, mount_gen_, req_id,
          pid));
}

// The Space and folder a tab is to go to, as this window has them now: "" for
// the Space is the one shown, none told is the folder's own. Why not, if not.
std::string ZanInvarSidebar::ResolveTabPlace(
    const std::optional<std::string>& folder_id,
    std::optional<std::string>& space_id) const {
  std::set<std::string> profile_spaces;
  const std::string effective_space = EffectiveSpaceId(&profile_spaces);
  if (space_id.has_value()) {
    if (space_id->empty()) {
      space_id = effective_space;
    } else if (*space_id != effective_space &&
               !profile_spaces.contains(*space_id)) {
      return "space_not_found";
    }
  }
  if (!folder_id || folder_id->empty()) {
    return std::string();
  }
  if (cached_favorites_profile_id_ == GetActiveProfileId()) {
    for (const base::Value& item : cached_folders_) {
      const base::DictValue* folder = item.GetIfDict();
      const std::string* id = folder ? folder->FindString("id") : nullptr;
      if (!id || *id != *folder_id) {
        continue;
      }
      const std::string* space = folder->FindString("spaceId");
      if (space && !space->empty()) {
        if (space_id.has_value() && *space_id != *space) {
          return "invalid_move";
        }
        space_id = *space;
      }
      return std::string();
    }
  }
  return "folder_not_found";
}

// Why Favorite `id` cannot take the place `params` tell, as this window is now;
// "" if it can. Asked before it leaves Favorites, and again once it has.
std::string ZanInvarSidebar::WhyFavoriteStays(
    const std::string& profile_id,
    const std::string& id,
    const base::DictValue& params) const {
  BrowserWindowInterface* browser = GetActiveBrowser();
  TabStripModel* model = browser ? browser->GetTabStripModel() : nullptr;
  if (!model || GetActiveProfileId() != profile_id) {
    return "profile_window_closed";
  }
  if (std::string err;
      !ProfileStoreWritable(browser->GetProfile(), profile_id, &err)) {
    return err;
  }
  const std::string* folder = params.FindString("folderId");
  const std::string* space = params.FindString("spaceId");
  std::optional<std::string> space_id = space ? *space : std::string();
  if (std::string err = ResolveTabPlace(
          folder ? std::make_optional(*folder) : std::nullopt, space_id);
      !err.empty()) {
    return err;
  }
  const auto bound = FindBoundTabIndexForEssential(model, profile_id, id);
  return bound && folder && !folder->empty() &&
                 IsBlankOrInternalNewTab(model->GetWebContentsAt(*bound)
                                             ->GetVisibleURL()
                                             .spec())
             ? "invalid_url"
             : std::string();
}

// A Favorite let go among the tabs leaves Favorites, and its tab takes the
// place it was let go at (HandleUnsplitTab's terms; none told: the end): the
// one open here, or one made asleep, which loads once selected. The write that
// took it out is the one to place it, and puts it back where it was if by then
// it cannot (the window closed or on another Profile, the folder gone).
void ZanInvarSidebar::HandleReleaseFavorite(const base::DictValue& params,
                                            int32_t reply_surface_id,
                                            uint64_t req_id) {
  const std::string pid = GetActiveProfileId();
  const std::string* id = params.FindString("id");
  const base::DictValue* favorite =
      id && cached_favorites_profile_id_ == pid ? FindFavorite(*id) : nullptr;
  if (std::string err = favorite ? WhyFavoriteStays(pid, *id, params)
                                 : std::string("favorite_not_found");
      !err.empty()) {
    Reply(reply_surface_id, req_id, false, base::Value(std::move(err)));
    return;
  }
  size_t slot = 0;
  while (cached_favorites_[slot].GetIfDict() != favorite) {
    ++slot;
  }
  ZanSharedStore::GetInstance()->WriteProfile(
      pid, MakeCollectionRemovePatch("favorites", *id),
      reinterpret_cast<uintptr_t>(this),
      base::BindOnce(
          [](base::WeakPtr<ZanInvarSidebar> self, int32_t sid, uint64_t gen,
             uint64_t rid, std::string profile_id, base::FilePath profile_path,
             std::string id, base::DictValue favorite, size_t slot,
             base::DictValue params, bool ok, uint64_t /*ver*/,
             std::string err, base::DictValue applied) {
            const base::ListValue* removed =
                applied.FindList("__removed_favorites");
            bool claimed = false;
            for (size_t i = 0; ok && removed && i < removed->size(); ++i) {
              const std::string* gone = (*removed)[i].GetIfString();
              claimed = claimed || (gone && *gone == id);
            }
            if (!claimed) {
              if (self) {
                self->ReplyForMount(
                    sid, gen, rid, false,
                    base::Value(ok ? "favorite_not_found" : err));
              }
              return;
            }
            // Its old slot among those there are now.
            base::ListValue order;
            if (const base::ListValue* rest = applied.FindList("favorites")) {
              for (const base::Value& item : *rest) {
                if (order.size() == slot) {
                  order.Append(id);
                }
                const base::DictValue* other = item.GetIfDict();
                const std::string* own =
                    other ? other->FindString("id") : nullptr;
                order.Append(own ? *own : std::string());
              }
            }
            if (order.size() <= slot) {
              order.Append(id);
            }
            err = self ? self->WhyFavoriteStays(profile_id, id, params)
                       : std::string("profile_window_closed");
            if (err.empty()) {
              err = self->PlaceReleasedFavorite(
                  sid, gen == self->mount_gen_ ? rid : 0u, profile_id, favorite,
                  params, applied);
            }
            if (err.empty()) {
              return;
            }
            if (!IsProfileDeletionCommitted(profile_id, profile_path)) {
              base::DictValue patch =
                  MakeCollectionUpsertPatch("favorites", std::move(favorite));
              patch.FindDict("__ops")->FindDict("favorites")->Set(
                  "order", std::move(order));
              // (told to every window, this one too)
              ZanSharedStore::GetInstance()->WriteProfile(
                  profile_id, std::move(patch), 0,
                  base::BindOnce(
                      [](bool, uint64_t, std::string, base::DictValue) {}));
            }
            if (self) {
              self->ReplyForMount(sid, gen, rid, false,
                                  base::Value(std::move(err)));
            }
          },
          weak_factory_.GetWeakPtr(), reply_surface_id, mount_gen_, req_id, pid,
          GetActiveBrowser()->GetProfile()->GetPath(), *id, favorite->Clone(),
          slot, params.Clone()));
}

// Replies and returns "" once the tab of `favorite` has its place; else why it
// has none, with nothing told or changed.
std::string ZanInvarSidebar::PlaceReleasedFavorite(
    int32_t reply_surface_id,
    uint64_t req_id,
    const std::string& profile_id,
    const base::DictValue& favorite,
    const base::DictValue& params,
    base::DictValue& applied) {
  BrowserWindowInterface* browser = GetActiveBrowser();
  TabStripModel* model = browser->GetTabStripModel();
  const auto text = [](const base::DictValue& from, const char* key) {
    const std::string* value = from.FindString(key);
    return value ? *value : std::string();
  };
  const std::string id = text(favorite, "id");
  const std::string url(NormalizeEssentialUrl(text(favorite, "url")));
  const bool pinned = params.FindBool("pinned").value_or(true);
  auto self = weak_factory_.GetWeakPtr();
  auto live = browser->GetWeakPtr();
  snapshot_batch_.Begin();
  content::WebContents* wc = nullptr;
  if (const auto bound =
          FindBoundTabIndexForEssential(model, profile_id, id)) {
    wc = model->GetWebContentsAt(*bound);
    UnbindEssentialTabs(profile_id, id);
  } else {
    const bool was_suppressed =
        std::exchange(suppress_background_tab_toast_, true);
    wc = AddAsleepTab(browser, url, text(favorite, "title"), pinned,
                      {.space_id = text(params, "spaceId"),
                       .folder_id = std::string(),
                       .pinned_url = pinned ? url : std::string()});
    if (!self) {
      return "profile_window_closed";
    }
    suppress_background_tab_toast_ = was_suppressed;
  }
  const bool placed = live && wc;
  if (placed) {
    TakeFavorites(profile_id, applied);
    base::DictValue place;
    place.Set("id", sessions::SessionTabHelper::IdForTab(wc).id());
    place.Set("pinned", pinned);
    place.Set("folderId", text(params, "folderId"));
    place.Set("spaceId", text(params, "spaceId"));
    const std::optional<int> before = params.FindInt("beforeId");
    if (before && FindTabIndexById(model, *before)) {
      place.Set("beforeId", *before);
    } else {
      place.Set("toIndex", model->count() - 1);
    }
    HandleUnsplitTab(model, place, reply_surface_id, req_id);
  }
  if (self) {
    snapshot_batch_.End();
    PushSnapshot();
  }
  return placed ? std::string() : "tab_create_failed";
}

void ZanInvarSidebar::Reply(int32_t target_surface_id,
                            uint64_t req_id,
                            bool ok,
                            const base::Value& value) {
  if (req_id == 0 || target_surface_id <= 0) {
    return;
  }
  std::optional<std::string> encoded = base::WriteJson(value);
  const std::string payload = encoded ? *encoded : std::string("null");
#if BUILDFLAG(IS_MAC)
  if (target_surface_id >= ZanEmptyNtpController::kFirstReplyId &&
      target_surface_id < ZanEmptyNtpController::kReplyLimit) {
    if (shell_view_ && shell_view_->empty_ntp()) {
      shell_view_->empty_ntp()->Reply(target_surface_id, req_id, ok, payload);
    }
    return;
  }
  if (OverlayAddress::IsOverlay(target_surface_id)) {
    if (auto* overlay = shell_view_ ? shell_view_->overlay() : nullptr)
      overlay->ReplyToOverlay(target_surface_id, req_id, ok, payload);
    return;
  }
#endif
  if (!owner_ || !owner_->is_loaded()) {
    return;
  }
  owner_->invoke_reply()(target_surface_id, req_id, ok ? 1 : 0, payload.data(),
                         static_cast<uint32_t>(payload.size()));
}

void ZanInvarSidebar::ReplyForMount(int32_t target_surface_id,
                                    uint64_t expected_mount_gen,
                                    uint64_t req_id,
                                    bool ok,
                                    const base::Value& value) {
  if (expected_mount_gen != mount_gen_) {
    return;
  }
  Reply(target_surface_id, req_id, ok, value);
}

namespace {
// Whether the window's chrome is dark (its dialog background's luma).
bool IsHostDark(BrowserView* bv) {
  const ui::ColorProvider* cp = bv ? bv->GetColorProvider() : nullptr;
  if (!cp) {
    return false;
  }
  const SkColor bg = cp->GetColor(ui::kColorDialogBackground);
  return static_cast<int>(SkColorGetR(bg)) * 299 +
             static_cast<int>(SkColorGetG(bg)) * 587 +
             static_cast<int>(SkColorGetB(bg)) * 114 <
         128000;
}
}  // namespace

base::DictValue ZanInvarSidebar::BuildSnapshot() const {
  ++snapshot_counters_.builds;
  base::DictValue snap;
  const std::string active_profile_id = GetActiveProfileId();
  base::DictValue caps;
  caps.Set("siteInfoV2", true);
  caps.Set("popupV1", true);
  caps.Set("tabBatchV1", true);
  // (batchTabs ops `space` and `split`)
  caps.Set("tabBatchV2", true);
  caps.Set("tabTearOffV2", true);
  caps.Set("webviewSplitDragV1", true);
  caps.Set("updateSpaceV1", true);
  caps.Set("reorderSpacesV1", true);
  caps.Set("focusSidebarV1", true);
  caps.Set("setSpaceProfileV1", true);
  caps.Set("moveSpaceIntoFolderV1", true);
  caps.Set("liveFoldersV1", true);
  caps.Set("liveFoldersGithubV1", true);
  // (reorderFavorites, releaseFavorite, addFavorite's `beforeFavoriteId`,
  // tabDragUpdate's `favoriteId`)
  caps.Set("favoritesDragV1", true);
  caps.Set("privateWindowV1", true);
  caps.Set("sidebarTransientDismissV1", true);
  // (setSidebarPush; `sidebarPushDocked`)
  caps.Set("sidebarPushV1", true);
  // (the Zan Menu's Layer 2 rows: zoom, full screen, print, delete browsing
  // data, task manager and exit by `executeCommand`; `zoomPercent`,
  // `isFullscreen`; Alt+F / F10 by `appMenuToggleSeq`)
  caps.Set("appMenuV2", true);
  caps.Set("boostFloatingV1", true);
  caps.Set("spaceTipPopupV1", ZanSpaceTipWidget::IsAvailable());
  caps.Set("collapsedIconRailV1", true);
  const bool ui_rail_in_place_cap =
      shell_view_ && shell_view_->HasRailInPlaceUiCap();
  caps.Set("railInPlaceV1",
           ShouldEmitRailInPlaceHostCap(
               shell_view_ && shell_view_->IsRailInPlaceHostCapEnabled(),
               ui_rail_in_place_cap));
  caps.Set("sidebarSideV1",
           ShouldEmitRightSideHostCap(
               shell_view_ && shell_view_->IsRightSideHostCapEnabled(),
               ui_rail_in_place_cap));
  caps.Set("welcomeOverlayV1", true);
  snap.Set("hostCaps", std::move(caps));
  if (transient_dismiss_.dismiss_seq() > 0)
    snap.Set("sidebarDismissSeq", transient_dismiss_.dismiss_seq());
  if (app_menu_toggle_seq_ > 0)
    snap.Set("appMenuToggleSeq", app_menu_toggle_seq_);
  if (host_ui_action_seq_ > 0) {
    snap.Set("hostUiActionSeq", host_ui_action_seq_);
    snap.Set("hostUiAction", host_ui_action_);
  }
  BrowserWindowInterface* active = GetActiveBrowser();
  snap.Set("canOpenIncognito",
           browser_ && IsWindowCommandEnabled(browser_, active,
                                              IDC_NEW_INCOGNITO_WINDOW));
  snap.Set("canOpenWindow",
           browser_ && IsWindowCommandEnabled(browser_, active, IDC_NEW_WINDOW));
  snap.Set("windowId", window_id_);
  if (app_menu_toggle_seq_ > 0 && app_menu_anchor_) {
    base::DictValue anchor;
    anchor.Set("x", app_menu_anchor_->x());
    anchor.Set("y", app_menu_anchor_->y());
    anchor.Set("w", app_menu_anchor_->width());
    anchor.Set("h", app_menu_anchor_->height());
    snap.Set("appMenuAnchor", std::move(anchor));
  }
  snap.Set("activeProfileId", active_profile_id);
  snap.Set("activeSpaceId", active_space_id_);
  const bool is_off_the_record =
      !browser_ || !browser_->GetProfile() ||
      browser_->GetProfile()->IsOffTheRecord() ||
      browser_->GetProfile()->IsGuestSession();
  snap.Set("isOffTheRecord", is_off_the_record);
#if BUILDFLAG(IS_WIN)
  snap.Set("windowTranslucent",
           composited_corners_ && composed_.value_or(true) &&
               IsWindowBackdropTranslucent(browser_));
#else
  snap.Set("windowTranslucent", IsWindowBackdropTranslucent(browser_));
#endif
  snap.Set("faviconScope", GetFaviconScopeKey());
  snap.Set("topInset", top_inset_);
  snap.Set("leadingInset", leading_inset_);
  if (shell_view_) {
    snap.Set("trailingSeamInset", shell_view_->trailing_seam_inset_dip());
    if (shell_view_->sidebar_push_docked_width_dip() > 0) {
      snap.Set("sidebarPushDocked",
               shell_view_->sidebar_push_docked_width_dip());
    }
  }
  BrowserView* host_bv =
      browser_ ? BrowserView::GetBrowserViewForBrowser(browser_) : nullptr;
  snap.Set("darkMode", IsHostDark(host_bv));
  // (the Host's top-level window: what the Zan Menu's Full Screen toggles)
  snap.Set("isFullscreen",
           host_bv && host_bv->GetWidget() && host_bv->IsFullscreen());
  snap.Set("topToolbarVisible",
           host_bv ? host_bv->IsToolbarVisible()
                   : !IsTopToolbarHiddenForBrowser(browser_));
  snap.Set("topToolbarPreferredVisible",
           TopToolbarPreferredVisible(GetActiveBrowser()));
  const auto* prefs = TopToolbarPrefsFor(active ? active->GetProfile() : nullptr);
  snap.Set("littleZanExternalLinks",
           prefs && prefs->GetBoolean(kLittleZanExternalLinks));
  const PrefService* local_state =
      g_browser_process ? g_browser_process->local_state() : nullptr;
  snap.Set("crashReportingEnabled",
           local_state ? local_state->GetBoolean(kCrashReportingEnabledPref)
                       : true);
  snap.Set("windowCloseTabPolicy",
           std::string(WindowCloseTabPolicyToString(
               (local_state &&
                local_state->FindPreference(kWindowCloseTabPolicyPref))
                   ? ParseWindowCloseTabPolicy(
                         local_state->GetString(kWindowCloseTabPolicyPref))
                   : WindowCloseTabPolicy::kKeepAll)));
  {
    SyncCustomShortcutsFromPrefs(local_state);
    base::ListValue shortcuts_list;
    for (const auto& ov : GetActiveCustomShortcutOverrides()) {
      base::DictValue item;
      item.Set("id", std::string(CustomShortcutId(ov.command)));
      item.Set("keys", FormatCustomShortcutChord(ov.chord));
      shortcuts_list.Append(std::move(item));
    }
    snap.Set("shortcuts", std::move(shortcuts_list));
  }
  if (prefs && prefs->FindPreference(kAutoArchiveTabsAfterPref)) {
    snap.Set("autoArchiveTabsAfter",
             std::string(AutoArchiveTabsAfterToString(
                 ParseAutoArchiveTabsAfter(
                     prefs->GetString(kAutoArchiveTabsAfterPref)))));
  }
  snap.Set("autoPipEnabled",
           GetAutoPipDefaultEnabled(active ? active->GetProfile() : nullptr));
  if (const std::string_view db_wire =
          DefaultBrowserStateToWire(default_browser_host_state_.cached_state);
      !db_wire.empty()) {
    snap.Set("defaultBrowserState", std::string(db_wire));
  }
  snap.Set("topToolbarRequiresOwnWindow", GetActiveBrowser() != browser_);
  if (shell_view_) {
    const bool rail_in_place = shell_view_->IsRailInPlaceActive();
    if (rail_in_place) {
      snap.Set("railInPlace", true);
      snap.Set("spansWindow", true);
      // Horizontal-only page-facing shadow margin (`y`, height, top, bottom,
      // and window-edge side unchanged; right side shifts surface origin toward
      // the webpage by `shadowRoom`).
      snap.Set("shadowRoom", shell_view_->shadow_room_dip());
    }
    const bool is_collapsed =
        state_controller_ && state_controller_->IsCollapsed();
    const bool collapsed_rail =
        shell_view_->collapsed_rail_active() ||
        ShouldInferCollapsedRailPresentation(
            rail_in_place, is_collapsed, shell_view_->flyout_layout_active(),
            shell_view_->CollapsedRailWidthDip());
    const std::string_view presentation = ResolveSidebarPresentation(
        rail_in_place, is_collapsed, shell_view_->flyout_layout_active(),
        collapsed_rail);
    snap.Set("sidebarPresentation", std::string(presentation));
    if (IsRailInPlaceSidebarDocking(rail_in_place,
                                    shell_view_->docking_flyout_active(),
                                    shell_view_->rail_in_place_motion_state())) {
      snap.Set("sidebarDocking", true);
    }
    gfx::Point sidebar_origin;
    gfx::Size window_size;
    GetViewWindowCoordinates(shell_view_, &sidebar_origin, &window_size);
    if (window_size.width() > 0 && window_size.height() > 0) {
      snap.Set("windowWidth", window_size.width());
      snap.Set("windowHeight", window_size.height());
      snap.Set("sidebarOriginX", sidebar_origin.x());
      snap.Set("sidebarOriginY", sidebar_origin.y());
    }
  }
  snap.Set("sidebarMode", std::string(kSidebarModeArc));
  const bool right_side_active =
      shell_view_ && shell_view_->IsRightSideActive();
  snap.Set("sidebarSide",
           std::string(SidebarSideName(right_side_active ? SidebarSide::kRight
                                                         : SidebarSide::kLeft)));
  snap.Set("sidebarSidePref",
           std::string(SidebarSideName(
               IsSidebarSideRightPreferredForBrowser(browser_)
                   ? SidebarSide::kRight
                   : SidebarSide::kLeft)));
  const int collapsed_rail_width =
      shell_view_ ? shell_view_->CollapsedRailWidthDip() : 0;
  snap.Set("collapsedIconRailPref",
           IsCollapsedIconRailPreferredForBrowser(browser_));
  snap.Set("collapsedIconRailWidth", collapsed_rail_width);
  // The Library section last shown in this Profile (`zan.library_section`).
  if (const PrefService* library_prefs =
          TopToolbarPrefsFor(browser_->GetProfile())) {
    snap.Set("librarySection",
             std::string(LibrarySectionOrDefault(
                 library_prefs->GetString(kLibrarySectionPref))));
  }
  const int sidebar_layout_width =
      state_controller_ ? state_controller_->GetUncollapsedWidth() : 240;
  const bool rail_in_place_for_width =
      shell_view_ && shell_view_->IsRailInPlaceActive();
  snap.Set("sidebarExpandedWidth",
           ComputeRailInPlaceExpandedSurfaceWidthDip(
               rail_in_place_for_width,
               shell_view_ ? shell_view_->laid_out_expanded_surface_width_dip()
                           : 0,
               sidebar_layout_width, /*base_handle_width_dip=*/5,
               shell_view_ ? shell_view_->resting_gap_dip() : 0));
  snap.Set("sidebarWidth",
           state_controller_
               ? OccupiedSidebarWidthDip(state_controller_->IsCollapsed(),
                                         sidebar_layout_width,
                                         collapsed_rail_width)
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
  if (BrowserWindowInterface* active = GetActiveBrowser()) {
    if (ZanSyncCoordinator* sync =
            ZanSyncCoordinator::ForProfile(active->GetProfile())) {
      snap.Set("syncStatus", sync->StatusToDict());
      snap.Set("otherDevices", sync->OtherDevicesList());
    }
  }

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

  const bool space_keys = SpaceShortcutsAvailable();
  base::ListValue spaces_out;
  for (const base::Value& item : cached_spaces_) {
    if (const base::DictValue* sp = item.GetIfDict()) {
      base::DictValue out;
      // (the keys HandleSelectSpaceShortcut answers, by the same count)
      if (std::string keys = SpaceShortcutLabel(
              static_cast<int>(spaces_out.size()), BUILDFLAG(IS_MAC));
          space_keys && !keys.empty()) {
        out.Set("shortcut", std::move(keys));
      }
      if (const std::string* id = sp->FindString("id")) {
        out.Set("id", *id);
      }
      if (const std::string* name = sp->FindString("name")) {
        out.Set("name", *name);
      }
      out.Set("profileId", EffectiveSpaceProfileId(*sp));
      if (const std::string* icon = sp->FindString("icon");
          icon && !NormalizeSpaceIcon(*icon).empty()) {
        out.Set("icon", *icon);
      }
      if (const base::DictValue* theme = sp->FindDict("theme")) {
        out.Set("theme", theme->Clone());
      }
      if (const std::string* engine = sp->FindString("searchEngine");
          engine && !engine->empty()) {
        out.Set("searchEngine", *engine);
      }
      spaces_out.Append(std::move(out));
    }
  }
  snap.Set("spaces", std::move(spaces_out));

  base::ListValue atc_rules_out;
  for (const AtcRule& rule : ParseAtcRulesFromList(cached_atc_rules_)) {
    atc_rules_out.Append(SerializeAtcRuleForSnapshot(rule));
  }
  snap.Set("atcRules", std::move(atc_rules_out));

  BrowserWindowInterface* snapshot_browser = GetActiveBrowser();
  // (the Profile in use's: what one of its Spaces may search with)
  snap.Set("searchEngines",
           SpaceSearchEngines(snapshot_browser ? snapshot_browser->GetProfile()
                                               : nullptr));
  TabStripModel* snapshot_model =
      snapshot_browser ? snapshot_browser->GetTabStripModel() : nullptr;
  const int snapshot_active_index =
      snapshot_model ? snapshot_model->active_index() : TabStripModel::kNoTab;
  base::flat_map<std::string, int> essential_tab_indices;
  std::set<std::string> live_favorite_ids;
  if (cached_favorites_profile_id_ == active_profile_id) {
    for (const base::Value& item : cached_favorites_) {
      if (const base::DictValue* fav = item.GetIfDict()) {
        if (const std::string* id = fav->FindString("id"); id && !id->empty()) {
          live_favorite_ids.insert(*id);
        }
      }
    }
  }
  if (snapshot_model && !live_favorite_ids.empty()) {
    const auto prof_placements_it =
        tab_placements_by_profile_.find(active_profile_id);
    if (prof_placements_it != tab_placements_by_profile_.end()) {
      for (int i = 0; i < snapshot_model->count(); ++i) {
        content::WebContents* wc = snapshot_model->GetWebContentsAt(i);
        if (!wc || IsEmptyPlaceholderTab(wc)) {
          continue;
        }
        const int tid = sessions::SessionTabHelper::IdForTab(wc).id();
        if (auto pit = prof_placements_it->second.find(tid);
            pit != prof_placements_it->second.end() &&
            !pit->second.essential_id.empty() &&
            live_favorite_ids.contains(pit->second.essential_id)) {
          essential_tab_indices.try_emplace(pit->second.essential_id, i);
        }
      }
    }
  }

  base::ListValue favorites_out;
  if (cached_favorites_profile_id_ == active_profile_id) {
    for (const base::Value& item : cached_favorites_) {
      if (const base::DictValue* fav = item.GetIfDict()) {
        const std::string* url = fav->FindString("url");
        if (!url || url->empty()) {
          continue;
        }
        base::DictValue out;
        const std::string* id = fav->FindString("id");
        if (id) {
          out.Set("id", *id);
        }
        if (const std::string* title = fav->FindString("title")) {
          out.Set("title", *title);
        }
        out.Set("url", *url);
        int bound_tab_id = -1;
        bool bound_active = false;
        bool bound_loading = false;
        bool bound_audible = false;
        bool bound_muted = false;
        bool bound_discarded = false;
        if (id && snapshot_model) {
          if (auto bit = essential_tab_indices.find(*id);
              bit != essential_tab_indices.end()) {
            const int bidx = bit->second;
            if (bidx >= 0 && bidx < snapshot_model->count()) {
              if (content::WebContents* bwc =
                      snapshot_model->GetWebContentsAt(bidx)) {
                bound_tab_id = sessions::SessionTabHelper::IdForTab(bwc).id();
                bound_active = (bidx == snapshot_active_index);
                bound_loading = bwc->ShouldShowLoadingUI();
                bound_audible = bwc->IsCurrentlyAudible();
                bound_muted = bwc->IsAudioMuted();
                if (auto* drm = ZanDrmTabHelper::FromWebContents(bwc);
                    drm && (drm->snapshot().in_container ||
                            drm->snapshot().activating)) {
                  DrmEffectiveTabFields fav_base;
                  fav_base.is_loading = bound_loading;
                  fav_base.audible = bound_audible;
                  fav_base.muted = bound_muted;
                  const DrmEffectiveTabFields merged = MergeDrmTabDisplayFields(
                      fav_base, drm->snapshot(), drm->user_muted());
                  bound_loading = merged.is_loading;
                  bound_audible = merged.audible;
                  bound_muted = merged.muted;
                }
                bound_discarded = IsTabDiscarded(bwc);
              }
            }
          }
        }
        out.Set("tabId", bound_tab_id);
        out.Set("active", bound_active);
        out.Set("loading", bound_loading);
        out.Set("audible", bound_audible);
        out.Set("muted", bound_muted);
        out.Set("discarded", bound_discarded);
        favorites_out.Append(std::move(out));
      }
    }
  }
  snap.Set("favorites", std::move(favorites_out));
  // (known once this Profile's store was read: the empty tab's import card)
  if (cached_favorites_profile_id_ == active_profile_id) {
    snap.Set("arcImportCardDismissed", cached_arc_card_dismissed_);
  }
  if (std::optional<base::ListValue> progress =
          arc_import_ ? arc_import_->Progress(active_profile_id) : std::nullopt) {
    snap.Set("arcImportProgress", std::move(*progress));
  }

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
        if (const std::string* par = f->FindString("parentId");
            par && !par->empty()) {
          out.Set("parentId", *par);
        }
        out.Set("collapsed", f->FindBool("collapsed").value_or(false));
        base::ListValue items_out;
        const base::ListValue* items = f->FindList("items");
        // (a live folder's, without the entries taken out of it by hand)
        base::ListValue live_items;
        if (f->FindDict("live")) {
          live_items = ShownLiveItems(*f);
          items = &live_items;
          const base::DictValue* state = f->FindDict("liveState");
          out.Set("live", state && state->FindBool("failed").value_or(false)
                              ? "failed"
                              : "ok");
        }
        if (items) {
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
  base::ListValue active_site_permissions;
  std::string active_pwa_state = "none";
  std::string active_pwa_name;
  std::string active_pwa_id;
  bool active_pwa_can_uninstall = false;
  base::DictValue active_site_security;
  std::optional<base::DictValue> active_drm;

  if (BrowserWindowInterface* active_browser = GetActiveBrowser()) {
    if (TabStripModel* model = active_browser->GetTabStripModel()) {
      const int active_index = model->active_index();
      for (int i = 0; i < model->count(); ++i) {
        content::WebContents* wc = model->GetWebContentsAt(i);
        if (!wc || IsEmptyPlaceholderTab(wc)) {
          continue;
        }
        const int tab_id = sessions::SessionTabHelper::IdForTab(wc).id();
        const std::optional<split_tabs::SplitTabId> split_id =
            model->GetSplitForTab(i);
        const bool in_split = split_id.has_value();
        base::DictValue entry;
        entry.Set("id", tab_id);
        // The tab survives a discard even when its WebContents session ID changes.
        if (auto* tab = model->GetTabAtIndex(i)) {
          entry.Set("rowKey", static_cast<int>(tab->GetHandle().raw_value()));
        }
        entry.Set("title", base::UTF16ToUTF8(wc->GetTitle()));
        const std::string url = wc->GetVisibleURL().spec();
        entry.Set("url", url);
        entry.Set("pinned", model->IsTabPinned(i));
        entry.Set("inSplit", in_split);
        if (split_id.has_value()) {
          entry.Set("splitId", split_id->ToString());
        }
        entry.Set("loading", wc->ShouldShowLoadingUI());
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
            if (model->IsTabPinned(i) && !pit->second.pinned_url.empty()) {
              entry.Set("pinnedUrl", pit->second.pinned_url);
            }
            if (!pit->second.essential_id.empty() &&
                live_favorite_ids.contains(pit->second.essential_id)) {
              entry.Set("essentialId", pit->second.essential_id);
            }
          } else if (!active_space_id_.empty()) {
            entry.Set("spaceId", active_space_id_);
          }
        } else if (!active_space_id_.empty()) {
          entry.Set("spaceId", active_space_id_);
        }
        PopulateTabMeta(wc, entry);
        std::string effective_url = url;
        bool effective_back = chrome::CanGoBack(wc);
        bool effective_fwd = chrome::CanGoForward(wc);
        ApplyDrmTabSnapshot(wc, entry, effective_url, effective_back,
                            effective_fwd, i == active_index, active_drm);
        if (model->IsTabPinned(i)) {
          TellPinnedRow(active_profile_id, tab_id, wc, i == active_index, entry);
        }
        if (i == active_index) {
          active_tab_id = tab_id;
          active_url = effective_url;
          split_active = in_split;
          can_go_back = effective_back;
          can_go_forward = effective_fwd;
          active_site_security = GetSiteSecurityInfo(wc, active_security_level);
          active_site_permissions = GetSitePermissions(wc);
          const SitePwaInfo pwa = GetSitePwaState(wc);
          active_pwa_state = std::string(SitePwaStateToString(pwa.state));
          active_pwa_name = pwa.name;
          active_pwa_id = pwa.app_id;
          active_pwa_can_uninstall = pwa.can_uninstall;
        }
        tabs.Append(std::move(entry));
      }
    }
  }

  snap.Set("activeTabId", active_tab_id);
  snap.Set("activeUrl", active_url);
  {
    BrowserWindowInterface* ph_browser = GetActiveBrowser();
    TabStripModel* ph_model =
        ph_browser ? ph_browser->GetTabStripModel() : nullptr;
    content::WebContents* ph_wc =
        ph_model ? ph_model->GetActiveWebContents() : nullptr;
    const bool placeholder = ph_model && IsEmptyPlaceholderTab(ph_wc);
    snap.Set("activeIsPlaceholder", placeholder);
    if (ph_model && ph_browser->GetProfile()->IsRegularProfile() &&
        cached_favorites_profile_id_ == active_profile_id) {
      AppendHeldBackPins(ph_model, tabs);
      snap.Set("pinEditCapable", true);
      snap.Set("folderRenameCapable", true);
    }
    // (ActiveZoomObserver schedules a snapshot as the level changes)
    int zoom_percent = 100;
    if (ph_wc && !placeholder) {
      if (auto* zc = zoom::ZoomController::FromWebContents(ph_wc)) {
        zoom_percent = static_cast<int>(std::lround(
            blink::ZoomLevelToZoomFactor(zc->GetZoomLevel()) * 100.0));
      }
    }
    snap.Set("zoomPercent", zoom_percent);
  }
  if (active_site_security.empty()) {
    active_site_security = GetSiteSecurityInfo(nullptr, active_security_level);
  }
  snap.Set("activeSiteSecurity", std::move(active_site_security));
  snap.Set("activePwaAppId", active_pwa_id);
  snap.Set("activePwaCanUninstall", active_pwa_can_uninstall);
  snap.Set("activeSecurityLevel", active_security_level);
  snap.Set("activeSitePermissions", std::move(active_site_permissions));
  snap.Set("activePwaState", active_pwa_state);
  snap.Set("activePwaName", active_pwa_name);
  snap.Set("splitActive", split_active);
  snap.Set("canGoBack", can_go_back);
  snap.Set("canGoForward", can_go_forward);
  if (active_drm.has_value()) {
    snap.Set("activeDrm", std::move(*active_drm));
  }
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
    (void)ext_icon_pushed;
  }
  if (download_observer_) {
    std::vector<ZanDownloadItemView> dl_items;
    snap.Set("downloads",
             download_observer_->BuildSnapshotDict(
                 download_thumbnailer_ ? &dl_items : nullptr));
    if (download_thumbnailer_) {
      download_thumbnailer_->Sync(GetFaviconScopeKey(), window_id_, dl_items);
    }
  } else {
    base::DictValue dl;
    dl.Set("activeCount", 0); dl.Set("aggregatePercent", -1); dl.Set("items", base::ListValue());
    snap.Set("downloads", std::move(dl));
  }
  if (boost_manager_) {
    const bool omit_custom_css = ZanInvarLoader::ForSidebar()->HasCapability(
        ZAN_INVAR_CAP_LAZY_BOOST_CSS);
    snap.Set("boosts", boost_manager_->BuildBoostsSnapshotList(omit_custom_css));
    snap.Set("activeBoostHost", boost_manager_->GetActiveBoostHost());
    snap.Set("boostZapActive", boost_manager_->IsZapActive());
  } else {
    snap.Set("boosts", base::ListValue());
    snap.Set("activeBoostHost", std::string());
    snap.Set("boostZapActive", false);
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
  ++surface_instance_;
  ++mount_gen_;
  if (favicon_fetcher_) {
    favicon_fetcher_->Reset();
  }
  const std::string scope = GetFaviconScopeKey();
  if (scope.starts_with("otr:") || scope.starts_with("ephemeral:")) {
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
  if (download_observer_) {
    download_observer_->Reset();
  }
  if (download_thumbnailer_) {
    download_thumbnailer_->Reset();
  }
  if (boost_manager_) {
    boost_manager_->Reset();
  }
  ++omnibox_session_generation_;
  cached_omnibox_profile_id_.clear();
  cached_omnibox_seq_ = 0;
  cached_omnibox_query_.clear();
  cached_omnibox_matches_.clear();
  snapshot_coalesce_timer_.Stop();
  startup_update_refresh_timer_.Stop();
  update_status_poll_timer_.Stop();
  StopAutoArchiveTimers();
  snapshot_gate_.Reset();
  ZanInvarLoader* loader = SurfaceLoader();
  if (attached_to_host_view_ && host_view_) {
    void* native_view =
        (surface_id_ > 0 && loader->is_loaded())
            ? loader->native_view()(surface_id_)
            : nullptr;
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
    SyncRemoteLayer(loader, surface_id_, nullptr, 0);
#endif
    DetachInvarNativeViewPlatform(host_view_, native_view);
    attached_to_host_view_ = false;
  }
  if (surface_id_ > 0) {
    if (loader->is_loaded()) {
      loader->detach()(surface_id_);
    }
    surface_id_ = -1;
  }
  owner_ = nullptr;
  composited_corners_ = false;
  composed_.reset();
}

ZanInvarSidebar::TabPlacement* ZanInvarSidebar::FindTabPlacement(
    const std::string& profile_id,
    int tab_id) {
  auto profile = tab_placements_by_profile_.find(profile_id);
  if (profile == tab_placements_by_profile_.end()) {
    return nullptr;
  }
  auto tab = profile->second.find(tab_id);
  return tab == profile->second.end() ? nullptr : &tab->second;
}

void ZanInvarSidebar::SyncPinnedUrlForTab(TabStripModel* model, int index) {
  if (!model || index < 0 || index >= model->count()) {
    return;
  }
  content::WebContents* wc = model->GetWebContentsAt(index);
  if (!wc || IsEmptyPlaceholderTab(wc)) {
    return;
  }
  const int tab_id = sessions::SessionTabHelper::IdForTab(wc).id();
  if (tab_id <= 0) {
    return;
  }
  const std::string pid = GetActiveProfileId();
  auto& placements = tab_placements_by_profile_[pid];
  const bool is_pinned = model->IsTabPinned(index);
  if (is_pinned) {
    const auto existing_it = placements.find(tab_id);
    const std::string_view existing_url =
        existing_it != placements.end() ? existing_it->second.pinned_url
                                        : std::string_view();
    // The page it is on, not one still on its way, which may lead elsewhere
    // (OnTabChangedAt asks again once that is there).
    if (existing_url.empty() && wc->GetController().GetPendingEntry()) {
      return;
    }
    const std::string resolved(ResolvePinnedUrlOnPin(
        existing_url, wc->GetLastCommittedURL().spec()));
    if (resolved.empty() || resolved == existing_url) {
      return;
    }
    if (existing_it == placements.end()) {
      placements[tab_id] = TabPlacement{active_space_id_, std::string(), resolved};
    } else {
      existing_it->second.pinned_url = resolved;
    }
    SaveSessionTab(wc);
  } else if (auto it = placements.find(tab_id);
             it != placements.end() && (!it->second.pinned_url.empty() ||
                                        !it->second.reset_from_url.empty())) {
    it->second.pinned_url.clear();
    it->second.reset_from_url.clear();
    if (!it->second.pin_id.empty()) {
      pin_sync_state_.erase({pid, it->second.pin_id});
    }
    SaveSessionTab(wc);
  }
}

arc::OpenTabsWriteResult ZanInvarSidebar::OpenImportedTabs(
    base::WeakPtr<BrowserWindowInterface> target_browser,
    const std::string& target_profile_id,
    const std::string& target_space_id,
    const std::vector<arc::OpenTab>& tabs) {
  arc::OpenTabsWriteResult res;
  if (!target_browser) {
    res.error = "open_tabs_unavailable";
    return res;
  }
  Profile* profile = target_browser->GetProfile();
  TabStripModel* model = target_browser->GetTabStripModel();
  if (!profile || profile->ShutdownStarted() || profile->IsOffTheRecord() ||
      ProfileIdFor(profile) != target_profile_id || !model ||
      model->count() == 0) {
    res.error = "open_tabs_unavailable";
    return res;
  }
  const auto& placements = tab_placements_by_profile_[target_profile_id];
  std::set<std::string> existing_urls;
  for (int i = 0; i < model->count(); ++i) {
    content::WebContents* wc = model->GetWebContentsAt(i);
    if (!wc || IsEmptyPlaceholderTab(wc)) continue;
    const int tid = sessions::SessionTabHelper::IdForTab(wc).id();
    std::string tab_space = active_space_id_;
    if (auto pit = placements.find(tid); pit != placements.end()) {
      tab_space = pit->second.space_id;
      if (model->IsTabPinned(i) && !pit->second.pinned_url.empty() &&
          tab_space == target_space_id) {
        const std::string norm = arc::SafeUrl(pit->second.pinned_url);
        if (!norm.empty()) existing_urls.insert(norm);
      }
    }
    if (tab_space != target_space_id) continue;
    const std::string norm = arc::SafeUrl(wc->GetVisibleURL().spec());
    if (!norm.empty()) existing_urls.insert(norm);
  }
  const arc::OpenTabsFinal plan =
      arc::FinalizeOpenTabs(tabs, existing_urls, arc::kMaxOpenTabs);
  res.skipped_existing = plan.skipped_existing;
  res.truncated = plan.truncated_count;
  if (plan.tabs.empty()) return res;

  base::AutoReset<bool> suppress(&suppress_background_tab_toast_, true);
  auto insert_one = [&](const arc::OpenTab& tab) {
    const GURL url(tab.url);
    if (!url.is_valid()) return;
    sessions::SerializedNavigationEntry entry;
    entry.set_index(0);
    entry.set_virtual_url(url);
    entry.set_title(base::UTF8ToUTF16(tab.title));
    entry.set_transition_type(ui::PAGE_TRANSITION_TYPED);
    const std::array<sessions::SerializedNavigationEntry, 1> navs = {entry};
    const int tab_index =
        tab.pinned ? model->IndexOfFirstNonPinnedTab() : model->count();
    content::WebContents* wc = chrome::AddRestoredTab(
        target_browser.get(), navs, tab_index, /*selected_navigation=*/0,
        /*extension_app_id=*/std::string(), /*group=*/std::nullopt,
        /*select=*/false, /*pin=*/tab.pinned, base::TimeTicks(), base::Time(),
        /*storage_namespace=*/nullptr, sessions::SerializedUserAgentOverride(),
        /*extra_data=*/{}, /*from_session_restore=*/false,
        /*is_active_browser=*/false);
    if (!wc) return;
    const int tid = sessions::SessionTabHelper::IdForTab(wc).id();
    if (tid > 0 && !target_space_id.empty()) {
      auto& pl = tab_placements_by_profile_[target_profile_id][tid];
      if (pl.space_id != target_space_id) {
        pl.space_id = target_space_id;
        SaveSessionTab(wc);
      }
    }
    ++res.opened;
    if (tab.pinned) ++res.pinned;
  };
  for (const arc::OpenTab& tab : plan.tabs) {
    if (tab.pinned) insert_one(tab);
  }
  for (const arc::OpenTab& tab : plan.tabs) {
    if (!tab.pinned) insert_one(tab);
  }
  if (res.opened > 0) ScheduleCoalescedSnapshot();
  return res;
}

void ZanInvarSidebar::SyncPinnedUrlsForActiveModel() {
  BrowserWindowInterface* active_browser = GetActiveBrowser();
  TabStripModel* model =
      active_browser ? active_browser->GetTabStripModel() : nullptr;
  if (!model) {
    return;
  }
  const std::string pid = GetActiveProfileId();
  // Tabs placed in a folder by earlier builds may have been saved unpinned.
  // Pin them before syncing pinned URLs (collect IDs first as SetTabPinned
  // reorders the strip).
  std::vector<int> folder_unpinned_ids;
  for (int i = 0; i < model->count(); ++i) {
    if (!model->IsTabPinned(i)) {
      content::WebContents* wc = model->GetWebContentsAt(i);
      if (wc && !IsEmptyPlaceholderTab(wc)) {
        const int tid = sessions::SessionTabHelper::IdForTab(wc).id();
        if (const auto* pl = FindTabPlacement(pid, tid);
            pl && !pl->folder_id.empty()) {
          folder_unpinned_ids.push_back(tid);
        }
      }
    }
  }
  base::WeakPtr<ZanInvarSidebar> self = weak_factory_.GetWeakPtr();
  snapshot_batch_.Begin();
  for (int tid : folder_unpinned_ids) {
    if (!self) {
      return;
    }
    BrowserWindowInterface* cur_browser = GetActiveBrowser();
    TabStripModel* cur_model =
        cur_browser ? cur_browser->GetTabStripModel() : nullptr;
    if (!cur_model) {
      break;
    }
    if (const auto idx = FindTabIndexById(cur_model, tid);
        idx && !cur_model->IsTabPinned(*idx)) {
      cur_model->SetTabPinned(*idx, true);
    }
  }
  if (!self) {
    return;
  }
  if (snapshot_batch_.End()) {
    PushSnapshot();
    if (!self) {
      return;
    }
  }
  BrowserWindowInterface* cur_browser = GetActiveBrowser();
  TabStripModel* cur_model =
      cur_browser ? cur_browser->GetTabStripModel() : nullptr;
  if (!cur_model) {
    return;
  }
  for (int i = 0; i < cur_model->count(); ++i) {
    if (cur_model->IsTabPinned(i)) {
      SyncPinnedUrlForTab(cur_model, i);
    }
  }
}

std::vector<PinnedUnloadCandidate> ZanInvarSidebar::BuildUnloadCandidates(
    TabStripModel* model,
    int target_index) const {
  const std::string active_space = EffectiveSpaceId(nullptr);
  const std::string pid = GetActiveProfileId();
  const auto p_it = tab_placements_by_profile_.find(pid);
  const std::optional<split_tabs::SplitTabId> target_split =
      (target_index >= 0 && target_index < model->count())
          ? model->GetSplitForTab(target_index)
          : std::nullopt;
  const auto focus = model->GetFocusedGroup();
  std::vector<PinnedUnloadCandidate> candidates;
  candidates.reserve(static_cast<size_t>(model->count()));
  for (int i = 0; i < model->count(); ++i) {
    content::WebContents* cand_wc = model->GetWebContentsAt(i);
    if (!cand_wc) {
      continue;
    }
    tabs::TabInterface* cand_tab = model->GetTabAtIndex(i);
    const int cid = sessions::SessionTabHelper::IdForTab(cand_wc).id();
    std::string tab_space;
    if (p_it != tab_placements_by_profile_.end()) {
      if (auto pit = p_it->second.find(cid); pit != p_it->second.end()) {
        tab_space = pit->second.space_id;
      }
    }
    const bool is_essential = IsTabBoundToEssential(pid, cid);
    const bool in_space = is_essential || active_space.empty() ||
                          tab_space.empty() || tab_space == active_space;
    const bool same_split =
        target_split.has_value() && model->GetSplitForTab(i) == target_split;
    const bool outside_focused_group =
        focus &&
        (!cand_tab ||
         !tabs::TabStripModelSelectionState::IsTabValidInFocusedGroup(cand_tab,
                                                                      focus));
    candidates.push_back(PinnedUnloadCandidate{
        .index = i,
        .is_placeholder = IsEmptyPlaceholderTab(cand_wc),
        .is_being_destroyed = cand_wc->IsBeingDestroyed(),
        .in_active_space = in_space,
        .is_pinned = model->IsTabPinned(i),
        .is_discarded = IsTabDiscarded(cand_wc),
        .same_split_as_target = same_split,
        .is_collapsed = model->IsTabCollapsed(i),
        .outside_focused_group = outside_focused_group,
    });
  }
  return candidates;
}

bool ZanInvarSidebar::UnloadTabAtIndex(BrowserWindowInterface* active_browser,
                                       TabStripModel* model,
                                       int index) {
  if (!active_browser || !model || index < 0 || index >= model->count()) {
    return false;
  }
  content::WebContents* wc = model->GetWebContentsAt(index);
  if (!wc || IsEmptyPlaceholderTab(wc)) {
    return false;
  }
  if (IsTabDiscarded(wc)) {
    return true;
  }
  base::WeakPtr<ZanInvarSidebar> self = weak_factory_.GetWeakPtr();
  base::WeakPtr<BrowserWindowInterface> target_browser =
      active_browser->GetWeakPtr();
  auto alive = [&]() {
    return self && target_browser &&
           target_browser->GetTabStripModel() == model;
  };
  const int tab_id = sessions::SessionTabHelper::IdForTab(wc).id();
  const bool was_active = (index == model->active_index());
  base::WeakPtr<content::WebContents> inserted_placeholder;
  if (was_active) {
    const auto candidates = BuildUnloadCandidates(model, index);
    const int next_idx = SelectNextTabAfterPinnedUnload(
        candidates, index, model->zan_lifecycle().PreviousTabIndex(*model));
    if (next_idx >= 0) {
      model->ActivateTabAt(next_idx);
      if (!alive()) {
        return false;
      }
    } else if (ShouldInsertEmptyPlaceholderForUnload(
                   next_idx, was_active, IsShellEnabled(),
                   active_browser->GetType() ==
                       BrowserWindowInterface::TYPE_NORMAL)) {
      std::unique_ptr<content::WebContents> ph = content::WebContents::Create(
          content::WebContents::CreateParams(active_browser->GetProfile()));
      MarkAsEmptyPlaceholderTab(ph.get());
      inserted_placeholder = ph->GetWeakPtr();
      model->AppendWebContents(std::move(ph), /*foreground=*/true);
      if (!alive()) {
        return false;
      }
    } else {
      return false;
    }
  }
  const auto refreshed_idx = FindTabIndexById(model, tab_id);
  content::WebContents* target_wc =
      refreshed_idx ? model->GetWebContentsAt(*refreshed_idx) : nullptr;
  const bool ok = target_wc && DiscardTabExternal(target_wc);
  if (!alive()) {
    return ok;
  }
  if (!ok && inserted_placeholder) {
    if (const auto restore_idx = FindTabIndexById(model, tab_id)) {
      model->ActivateTabAt(*restore_idx);
      if (!alive()) {
        return false;
      }
    }
    if (inserted_placeholder) {
      const int ph_idx =
          model->GetIndexOfWebContents(inserted_placeholder.get());
      if (ph_idx != TabStripModel::kNoTab) {
        model->CloseWebContentsAt(ph_idx, TabCloseTypes::CLOSE_NONE);
      }
    }
  }
  if (ok && alive()) {
    self->PushSnapshot();
  }
  return ok;
}

bool ZanInvarSidebar::UnloadTabToPin(BrowserWindowInterface* active_browser,
                                     TabStripModel* model,
                                     int index) {
  content::WebContents* wc = model->GetWebContentsAt(index);
  const std::string pid = GetActiveProfileId();
  const int tab_id = sessions::SessionTabHelper::IdForTab(wc).id();
  const auto* pinned = FindTabPlacement(pid, tab_id);
  std::string from_url = wc->GetVisibleURL().spec();
  const bool away = pinned && model->IsTabPinned(index) &&
                    !IsTabBoundToEssential(pid, tab_id) &&
                    !pinned->pinned_url.empty() &&
                    pinned->pinned_url != from_url;
  // Discard copies the child navigation. Loading the pin now would wake it.
  auto self = weak_factory_.GetWeakPtr();
  auto handle = model->GetTabAtIndex(index)->GetHandle();
  const bool ok = UnloadTabAtIndex(active_browser, model, index);
  if (ok && away && self && handle.Get()) {
    const int id =
        sessions::SessionTabHelper::IdForTab(handle.Get()->GetContents()).id();
    if (auto* placement = self->FindTabPlacement(pid, id)) {
      placement->reset_from_url = std::move(from_url);
      self->SaveSessionTab(handle.Get()->GetContents());
      self->PushSnapshot();
    }
  }
  return ok;
}

bool ZanInvarSidebar::HandleCloseTabWithPolicy(
    BrowserWindowInterface* active_browser,
    TabStripModel* model,
    int index,
    PinnedCloseTrigger trigger) {
  if (!active_browser || !model || index < 0 || index >= model->count()) {
    return false;
  }
  content::WebContents* wc = model->GetWebContentsAt(index);
  if (!wc || IsEmptyPlaceholderTab(wc)) {
    return false;
  }
  const int tab_id = sessions::SessionTabHelper::IdForTab(wc).id();
  const std::string pid = GetActiveProfileId();
  const bool is_essential = IsTabBoundToEssential(pid, tab_id);
  const bool pinned = model->IsTabPinned(index);
  bool away_from_pin = false;
  if (pinned) {
    if (const auto* placement = FindTabPlacement(pid, tab_id)) {
      const std::string& url = placement->pinned_url;
      away_from_pin = !url.empty() && url != wc->GetVisibleURL().spec();
    }
  }
  const PinnedTabCloseAction action = DecideEssentialCloseAction(
      is_essential, pinned, IsTabAsleep(wc), trigger,
      index == model->active_index(), away_from_pin);
  switch (action) {
    case PinnedTabCloseAction::kCloseTab:
      CloseTabForUser(model, index);
      return true;
    case PinnedTabCloseAction::kUnloadAndSwitch: {
      return ResetOnPinnedWake(trigger, is_essential, away_from_pin)
                 ? UnloadTabToPin(active_browser, model, index)
                 : UnloadTabAtIndex(active_browser, model, index);
    }
    case PinnedTabCloseAction::kSwitchOrNoop: {
      if (index == model->active_index()) {
        const auto candidates = BuildUnloadCandidates(model, index);
        const int next_idx = SelectNextTabAfterPinnedUnload(
            candidates, index, model->zan_lifecycle().PreviousTabIndex(*model));
        if (next_idx >= 0) {
          model->ActivateTabAt(next_idx);
        }
      }
      return true;
    }
  }
  return false;
}

bool ZanInvarSidebar::SpaceShortcutsAvailable() const {
  Profile* profile = browser_ ? browser_->GetProfile() : nullptr;
  return profile && !profile->IsOffTheRecord() && !profile->IsGuestSession();
}

bool ZanInvarSidebar::HandleSelectSpaceShortcut(int index) {
  if (!SpaceShortcutsAvailable()) {
    return false;
  }
  int at = 0;
  for (const base::Value& item : cached_spaces_) {
    const base::DictValue* sp = item.GetIfDict();
    if (!sp || at++ != index) {
      continue;
    }
    const std::string* id = sp->FindString("id");
    if (!id || id->empty()) {
      return false;
    }
    base::DictValue params;
    params.Set("id", EffectiveSpaceProfileId(*sp));
    params.Set("spaceId", *id);
    HandleInvokeJson(0, 0, "showProfileInWindow",
                     base::WriteJson(params).value_or("{}"));
    return true;
  }
  return false;
}

// static
ZanInvarSidebar* ZanInvarSidebar::ForMenuBar(BrowserWindowInterface* browser) {
  return FindSidebarForBrowser(browser);
}

mac_menu::Context ZanInvarSidebar::MenuBarContext() const {
  mac_menu::Context c;
  c.has_window = browser_ != nullptr;
  c.is_private = !SpaceShortcutsAvailable();
  c.update_ready = cached_update_status_.state == "ready";
  c.top_toolbar_visible = TopToolbarPreferredVisible(GetActiveBrowser());
  c.theme = mac_menu::ParseTheme(MenuBarThemeOverride());
  for (const base::Value& item : cached_spaces_) {
    const std::string* id = item.is_dict() ? item.GetDict().FindString("id")
                                           : nullptr;
    c.active_space = id && *id == active_space_id_ ? c.space_count
                                                   : c.active_space;
    ++c.space_count;
  }
  BrowserWindowInterface* active = GetActiveBrowser();
  TabStripModel* model = active ? active->GetTabStripModel() : nullptr;
  if (!model || model->active_index() == TabStripModel::kNoTab) return c;
  const int index = model->active_index();
  c.in_split = model->GetSplitForTab(index).has_value();
  content::WebContents* wc = model->GetWebContentsAt(index);
  if (!wc || IsEmptyPlaceholderTab(wc)) return c;
  c.page_empty = false;
  c.page_internal = !GURL(EffectiveDrmTabUrl(wc)).SchemeIsHTTPOrHTTPS();
  c.tab_pinned = model->IsTabPinned(index);
  c.tab_muted = EffectiveDrmTabMuted(wc);
  c.tab_unloaded = IsTabDiscarded(wc);
  const std::string pid = GetActiveProfileId();
  const int tab_id = sessions::SessionTabHelper::IdForTab(wc).id();
  c.tab_favorite = IsTabBoundToEssential(pid, tab_id);
  if (auto p_it = tab_placements_by_profile_.find(pid);
      p_it != tab_placements_by_profile_.end() &&
      p_it->second.contains(tab_id)) {
    c.tab_has_pinned_url = !p_it->second.at(tab_id).pinned_url.empty();
  }
  return c;
}

std::vector<std::string> ZanInvarSidebar::MenuBarSpaceNames() const {
  std::vector<std::string> names;
  if (!SpaceShortcutsAvailable()) {
    return names;  // (a private window lists no other Profile's Spaces)
  }
  for (const base::Value& item : cached_spaces_) {
    const std::string* name =
        item.is_dict() ? item.GetDict().FindString("name") : nullptr;
    names.push_back(name && !name->empty()
                        ? *name
                        : "Space " + base::NumberToString(names.size() + 1));
  }
  return names;
}

void ZanInvarSidebar::BindDrmTabStripCallbacks(TabStripModel* model) {
  if (!model) return;
  SetDrmTabStripCallbacks(
      model,
      base::BindRepeating(&ZanInvarSidebar::HandleDrmDisplayStateChanged,
                          weak_factory_.GetWeakPtr()),
      base::BindRepeating(&ZanInvarSidebar::HandleDrmHostShortcut,
                          weak_factory_.GetWeakPtr()),
      base::BindRepeating(&ZanInvarSidebar::HandleDrmFallbackToast,
                          weak_factory_.GetWeakPtr()));
}

void ZanInvarSidebar::ClearDrmTabStripCallbacks(TabStripModel* model) {
  if (!model) return;
  SetDrmTabStripCallbacks(model, base::RepeatingClosure(),
                          ZanDrmTabHelper::ShortcutCallback(),
                          ZanDrmTabHelper::FallbackToastCallback());
}

void ZanInvarSidebar::NotifyDrmBoundsChanged() {
  NotifyDrmTabBoundsChanged(observed_model_);
}

void ZanInvarSidebar::ForwardDrmTabZoomChanged(content::WebContents* wc,
                                               double new_zoom_level) {
  if (!wc) return;
  if (auto* h = ZanDrmTabHelper::FromWebContents(wc)) {
    h->OnTabZoomChanged(blink::ZoomLevelToZoomFactor(new_zoom_level));
  }
}

void ZanInvarSidebar::SyncActiveDrmCommandState() {
  BrowserWindowInterface* active = GetActiveBrowser();
  if (!active) return;
  auto* cmd_ctrl = chrome::BrowserCommandController::From(active);
  if (!cmd_ctrl) return;
  cmd_ctrl->TabStateChanged();
  TabStripModel* model = active->GetTabStripModel();
  content::WebContents* wc = model ? model->GetActiveWebContents() : nullptr;
  if (!wc) return;
  bool is_loading = wc->ShouldShowLoadingUI();
  if (auto* drm = ZanDrmTabHelper::FromWebContents(wc);
      drm && drm->snapshot().in_container) {
    is_loading = drm->snapshot().is_loading;
  }
  cmd_ctrl->LoadingStateChanged(is_loading, /*force=*/true);
}

void ZanInvarSidebar::SyncDrmCommandStateForStrip(
    TabStripModel* tab_strip_model,
    content::WebContents* old_contents,
    content::WebContents* new_contents) {
  if (!tab_strip_model || tab_strip_model != observed_model_) return;
  const bool involves_drm =
      (old_contents && ZanDrmTabHelper::FromWebContents(old_contents)) ||
      (new_contents && ZanDrmTabHelper::FromWebContents(new_contents));
  if (!involves_drm) return;
  SyncActiveDrmCommandState();
}

void ZanInvarSidebar::HandleDrmDisplayStateChanged() {
  SyncActiveDrmCommandState();
  ScheduleCoalescedSnapshot();
}

void ZanInvarSidebar::HandleDrmHostShortcut(content::WebContents* source_wc,
                                            DrmHostShortcut shortcut) {
  const std::string_view cmd = DrmShortcutCommandName(shortcut);
  if (cmd.empty() || !source_wc) return;
  const int cmd_id = ResolveCommandId(std::string(cmd));
  BrowserWindowInterface* target = GetActiveBrowser();
  TabStripModel* model = target ? target->GetTabStripModel() : nullptr;
  if (cmd_id == 0 || !target || !model) return;
  const int source_idx = model->GetIndexOfWebContents(source_wc);
  if (source_idx == TabStripModel::kNoTab) return;
  const int active_idx = model->active_index();
  if (source_idx != active_idx) {
    const auto active_split =
        active_idx != TabStripModel::kNoTab
            ? model->GetSplitForTab(active_idx)
            : std::nullopt;
    const auto source_split = model->GetSplitForTab(source_idx);
    if (!active_split.has_value() || source_split != active_split) {
      return;
    }
    model->ActivateTabAt(source_idx);
  }
  if (!chrome::IsCommandEnabled(target, cmd_id)) return;
  chrome::ExecuteCommand(target, cmd_id);
}

void ZanInvarSidebar::HandleDrmFallbackToast(content::WebContents* source_wc,
                                             DrmFallbackReason reason) {
  if (!source_wc || !shell_view_ || !IsActiveHostWindow()) return;
  if (shell_view_->GetWidget() && shell_view_->GetWidget()->IsFullscreen()) {
    return;
  }
  BrowserWindowInterface* active = GetActiveBrowser();
  if (!active) return;
  TabStripModel* model = active->GetTabStripModel();
  if (!model) return;
  const int source_idx = model->GetIndexOfWebContents(source_wc);
  if (source_idx == TabStripModel::kNoTab) return;
  const int active_idx = model->active_index();
  if (source_idx != active_idx) {
    const auto active_split =
        active_idx != TabStripModel::kNoTab
            ? model->GetSplitForTab(active_idx)
            : std::nullopt;
    const auto source_split = model->GetSplitForTab(source_idx);
    if (!active_split.has_value() || source_split != active_split) {
      return;
    }
  }
  auto* helper = ZanDrmTabHelper::FromWebContents(source_wc);
  if (!helper) return;
  const std::string failed_scope = helper->CurrentRetryScopeKey();
  if (failed_scope.empty()) return;
  const int tab_id = sessions::SessionTabHelper::IdForTab(source_wc).id();
  const bool is_crash = reason == DrmFallbackReason::kContainerCrashed;
  shell_view_->ShowActionToast(
      FormatDrmFallbackToast(is_crash), kZanToastDrmRetryAction, tab_id,
      base::BindOnce(
          [](base::WeakPtr<ZanDrmTabHelper> weak_helper,
             std::string expected_scope) {
            if (weak_helper) {
              weak_helper->OnUserRetryFallbackToast(expected_scope);
            }
          },
          helper->GetWeakPtr(), failed_scope),
      /*notice=*/true);
}

void ZanInvarSidebar::PushHostUiAction(std::string_view action) {
  // (the Theme and Clear open nothing: the page keeps its focus)
  const bool panel = action != "clearToday" && !action.starts_with("theme:");
  if (action.starts_with("theme:")) {
    MenuBarThemeOverride() = std::string(action.substr(6));
  }
  if (panel && shell_view_) {
    // (a panel shows in the sidebar: out, nothing over it)
    if (state_controller_ && state_controller_->IsCollapsed()) {
      shell_view_->HandleBrowserShortcut("toggle_sidebar");
    }
    if (shell_view_->overlay() && shell_view_->overlay()->IsShowing()) {
      shell_view_->overlay()->Hide();
    }
  }
  ++host_ui_action_seq_;
  host_ui_action_ = std::string(action);
  PushSnapshot();
  if (void* native = panel ? NativePopupOpenerView(true) : nullptr) {
    FocusInvarNativeViewPlatform(host_view_, native);
  }
}

void ZanInvarSidebar::RunMenuBarAction(mac_menu::Action action, int index) {
  using mac_menu::Action;
  const mac_menu::Context c = MenuBarContext();
  if (!mac_menu::Evaluate(action, c, index).enabled) return;
  if (std::string_view ui = mac_menu::HostUiActionFor(action); !ui.empty()) {
    PushHostUiAction(ui);
    return;
  }
  // Every other row runs what the sidebar's own control for it runs.
  auto invoke = [this](const char* method, base::DictValue args = {}) {
    HandleInvokeJson(0, 0, method, base::WriteJson(args).value_or("{}"));
  };
  auto call = [&](const char* method, const char* key, auto value) {
    base::DictValue args;
    args.Set(key, value);
    invoke(method, std::move(args));
  };
  auto overlay = [&](const char* intent, const char* scope) {
    base::DictValue args;
    args.Set("intent", intent);
    args.Set("scope", scope);
    invoke("openCommandOverlay", std::move(args));
  };
  BrowserWindowInterface* active = GetActiveBrowser();
  TabStripModel* model = active ? active->GetTabStripModel() : nullptr;
  content::WebContents* wc = model ? model->GetActiveWebContents() : nullptr;
  const int tab_id = wc ? sessions::SessionTabHelper::IdForTab(wc).id() : -1;
  auto on_tab = [&](const char* method, const char* flag = nullptr,
                    bool value = false) {
    base::DictValue args;
    args.Set("id", tab_id);
    if (flag) args.Set(flag, value);
    invoke(method, std::move(args));
  };
  switch (action) {
    case Action::kAbout: return overlay("settings", "about");
    case Action::kSettings: return overlay("settings", "all");
    case Action::kImport: return overlay("settings", "import");
    case Action::kBoostSite: return overlay("settings", "boosts");
    case Action::kManageSpaces: return overlay("settings", "spaces");
    case Action::kKeyboardShortcuts: return overlay("settings", "shortcuts");
    case Action::kEditSpaceTheme: return overlay("spaceTheme", "all");
    case Action::kDeleteBrowsingData:
      return call("executeCommand", "command", "clearBrowsingData");
    case Action::kBookmarks:
      return call("executeCommand", "command", "openBookmarks");
    case Action::kToggleSplit: return invoke("toggleSplit");
    case Action::kSwapSplit: return invoke("swapSplitPanes");
    case Action::kCheckForUpdates:
      if (c.update_ready) return invoke("restartToUpdate");
      invoke("checkForUpdates");
      return overlay("settings", "about");
    case Action::kToggleTopToolbar:
      return call("setTopToolbarVisible", "visible", !c.top_toolbar_visible);
    case Action::kNextSpace:
    case Action::kPreviousSpace:
      HandleSelectSpaceShortcut(mac_menu::StepSpace(
          c.active_space, c.space_count, action == Action::kNextSpace ? 1 : -1));
      return;
    case Action::kSelectSpace:
      HandleSelectSpaceShortcut(index);
      return;
    case Action::kTogglePin:
      return on_tab("setTabPinned", "pinned", !c.tab_pinned);
    case Action::kToggleMute:
      return on_tab("setTabMuted", "muted", !c.tab_muted);
    case Action::kUnloadTab: return on_tab("unloadTab");
    case Action::kResetPinnedTab: return on_tab("resetPinnedTab");
    case Action::kArchiveTab: return on_tab("archiveTab");
    case Action::kToggleFavorite: {
      if (!c.tab_favorite) return call("addFavorite", "tabId", tab_id);
      // (the Favorite the tab is bound to, as the sidebar's own row removes)
      auto p_it = tab_placements_by_profile_.find(GetActiveProfileId());
      if (p_it == tab_placements_by_profile_.end()) return;
      if (auto pit = p_it->second.find(tab_id);
          pit != p_it->second.end() && !pit->second.essential_id.empty()) {
        call("removeFavorite", "id", pit->second.essential_id);
      }
      return;
    }
    case Action::kReleaseNotes:
      return call("createTab", "url", std::string(mac_menu::kReleaseNotesUrl));
    default:
      return;
  }
}

bool ZanInvarSidebar::HandleClosePinnedTabShortcut() {
  BrowserWindowInterface* active_browser = GetActiveBrowser();
  TabStripModel* model =
      active_browser ? active_browser->GetTabStripModel() : nullptr;
  if (!model || model->active_index() == TabStripModel::kNoTab) {
    return false;
  }
  const int active_idx = model->active_index();
  content::WebContents* active_wc = model->GetWebContentsAt(active_idx);
  const bool is_essential =
      active_wc && IsTabBoundToEssential(
                       GetActiveProfileId(),
                       sessions::SessionTabHelper::IdForTab(active_wc).id());
  if (!model->IsTabPinned(active_idx) && !is_essential) {
    return false;
  }
  HandleCloseTabWithPolicy(active_browser, model, active_idx,
                           PinnedCloseTrigger::kShortcut);
  return true;
}

std::optional<std::string> ZanInvarSidebar::FindFavoriteUrlById(
    const std::string& id) const {
  if (id.empty()) {
    return std::nullopt;
  }
  for (const base::Value& item : cached_favorites_) {
    const base::DictValue* d = item.GetIfDict();
    const std::string* fid = d ? d->FindString("id") : nullptr;
    const std::string* url = d ? d->FindString("url") : nullptr;
    if (fid && *fid == id && url && !url->empty()) {
      return *url;
    }
  }
  return std::nullopt;
}

std::optional<int> ZanInvarSidebar::FindBoundTabIndexForEssential(
    TabStripModel* model,
    const std::string& profile_id,
    const std::string& essential_id) const {
  if (!model || essential_id.empty()) {
    return std::nullopt;
  }
  const auto p_it = tab_placements_by_profile_.find(profile_id);
  if (p_it == tab_placements_by_profile_.end()) {
    return std::nullopt;
  }
  for (int i = 0; i < model->count(); ++i) {
    content::WebContents* wc = model->GetWebContentsAt(i);
    if (!wc || IsEmptyPlaceholderTab(wc)) {
      continue;
    }
    const int tid = sessions::SessionTabHelper::IdForTab(wc).id();
    if (auto pit = p_it->second.find(tid);
        pit != p_it->second.end() && pit->second.essential_id == essential_id) {
      return i;
    }
  }
  return std::nullopt;
}

bool ZanInvarSidebar::IsTabBoundToEssential(const std::string& profile_id,
                                            int tab_id) const {
  const auto p_it = tab_placements_by_profile_.find(profile_id);
  if (p_it == tab_placements_by_profile_.end()) {
    return false;
  }
  const auto pit = p_it->second.find(tab_id);
  if (pit == p_it->second.end() || pit->second.essential_id.empty()) {
    return false;
  }
  if (cached_favorites_profile_id_ != profile_id) {
    return true;
  }
  return FindFavoriteUrlById(pit->second.essential_id).has_value();
}

void ZanInvarSidebar::BindTabToEssential(TabStripModel* model,
                                         int index,
                                         const std::string& profile_id,
                                         const std::string& essential_id,
                                         const std::string& essential_url) {
  if (!model || index < 0 || index >= model->count() ||
      !IsValidEssentialId(essential_id)) {
    return;
  }
  content::WebContents* wc = model->GetWebContentsAt(index);
  if (!wc || IsEmptyPlaceholderTab(wc)) {
    return;
  }
  const int tab_id = sessions::SessionTabHelper::IdForTab(wc).id();
  if (tab_id <= 0) {
    return;
  }
  if (!model->IsTabPinned(index)) {
    base::WeakPtr<ZanInvarSidebar> weak = weak_factory_.GetWeakPtr();
    BrowserWindowInterface* active_before = GetActiveBrowser();
    model->SetTabPinned(index, true);
    if (!weak) {
      return;
    }
    BrowserWindowInterface* active_now = GetActiveBrowser();
    if (!active_now || active_now != active_before ||
        active_now->GetTabStripModel() != model ||
        GetActiveProfileId() != profile_id) {
      return;
    }
  }
  const auto refreshed = FindTabIndexById(model, tab_id);
  if (!refreshed) {
    return;
  }
  content::WebContents* bound_wc = model->GetWebContentsAt(*refreshed);
  if (!bound_wc) {
    return;
  }
  auto& placements = tab_placements_by_profile_[profile_id];
  // Ensure at most one tab holds `essential_id` in this Profile.
  for (auto& [other_id, other_pl] : placements) {
    if (other_id != tab_id && other_pl.essential_id == essential_id) {
      other_pl.essential_id.clear();
      if (auto oidx = FindTabIndexById(model, other_id)) {
        SaveSessionTab(model->GetWebContentsAt(*oidx));
      }
    }
  }
  auto& pl = placements[tab_id];
  pl.folder_id.clear();
  pl.essential_id = essential_id;
  const std::string norm_url(NormalizeEssentialUrl(essential_url));
  if (!norm_url.empty()) {
    pl.pinned_url = norm_url;
  }
  SaveSessionTab(bound_wc);
}

void ZanInvarSidebar::UnbindEssentialTabs(const std::string& profile_id,
                                          const std::string& essential_id) {
  auto p_it = tab_placements_by_profile_.find(profile_id);
  if (p_it == tab_placements_by_profile_.end() || essential_id.empty()) {
    return;
  }
  BrowserWindowInterface* active_browser = GetActiveBrowser();
  TabStripModel* model =
      (active_browser && GetActiveProfileId() == profile_id)
          ? active_browser->GetTabStripModel()
          : nullptr;
  for (auto& [tab_id, pl] : p_it->second) {
    if (pl.essential_id != essential_id) {
      continue;
    }
    pl.essential_id.clear();
    if (pl.space_id.empty()) {
      pl.space_id = active_space_id_;
    }
    if (model) {
      if (auto idx = FindTabIndexById(model, tab_id)) {
        SaveSessionTab(model->GetWebContentsAt(*idx));
      }
    }
  }
}

void ZanInvarSidebar::PruneOrphanEssentialBindings(
    const std::string& profile_id) {
  if (cached_favorites_profile_id_ != profile_id) {
    return;
  }
  auto p_it = tab_placements_by_profile_.find(profile_id);
  if (p_it == tab_placements_by_profile_.end()) {
    return;
  }
  std::set<std::string> live_ids;
  for (const base::Value& item : cached_favorites_) {
    if (const base::DictValue* d = item.GetIfDict()) {
      if (const std::string* id = d->FindString("id"); id && !id->empty()) {
        live_ids.insert(*id);
      }
    }
  }
  BrowserWindowInterface* active_browser = GetActiveBrowser();
  TabStripModel* model =
      (active_browser && GetActiveProfileId() == profile_id)
          ? active_browser->GetTabStripModel()
          : nullptr;
  for (auto& [tab_id, pl] : p_it->second) {
    if (!pl.essential_id.empty() && !live_ids.contains(pl.essential_id)) {
      pl.essential_id.clear();
      if (pl.space_id.empty()) {
        pl.space_id = active_space_id_;
      }
      if (model) {
        if (auto idx = FindTabIndexById(model, tab_id)) {
          SaveSessionTab(model->GetWebContentsAt(*idx));
        }
      }
    }
  }
}

bool ZanInvarSidebar::ToggleSplitAtIndex(TabStripModel* model, int target_idx) {
  if (!model || target_idx < 0 || target_idx >= model->count()) {
    return false;
  }
  if (auto split = model->GetSplitForTab(target_idx); split.has_value()) {
    model->RemoveSplit(*split);
    return true;
  }
  const int active = model->active_index();
  const bool active_valid = active >= 0 && active < model->count();
  const bool active_placeholder =
      active_valid && IsEmptyPlaceholderTab(model->GetWebContentsAt(active));
  const bool target_placeholder =
      IsEmptyPlaceholderTab(model->GetWebContentsAt(target_idx));
  const bool active_in_split =
      active_valid && model->GetSplitForTab(active).has_value();
  if (!active_valid || active_placeholder || target_placeholder ||
      active_in_split) {
    if (ShouldShowSplitLimitToast({
            .has_valid_active = active_valid,
            .active_is_placeholder = active_placeholder,
            .target_is_placeholder = target_placeholder,
            .active_already_in_split = active_in_split,
            .target_already_in_split = false,
        })) {
      ShowToastIfActive(FormatSplitLimitToast());
    }
    return false;
  }
  int partner = target_idx;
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
      return shell_view_ && shell_view_->HandleBrowserShortcut("new_tab");
    }
  }
  const bool partner_valid = partner >= 0 && partner < model->count();
  const bool partner_in_split =
      partner_valid && model->GetSplitForTab(partner).has_value();
  const bool active_now_in_split =
      active_valid && model->GetSplitForTab(active).has_value();
  if (active_valid && partner_valid && partner != active &&
      !active_now_in_split && !partner_in_split) {
    model->AddToNewSplit({partner}, split_tabs::SplitTabVisualData(),
                         split_tabs::SplitTabCreatedSource::kToolbarButton);
    return true;
  }
  if (ShouldShowSplitLimitToast({
          .has_valid_active = active_valid,
          .active_is_placeholder = false,
          .target_is_placeholder = false,
          .active_already_in_split = active_now_in_split,
          .target_already_in_split = partner_in_split,
      })) {
    ShowToastIfActive(FormatSplitLimitToast());
  }
  return false;
}

namespace {
DragThumbnail EncodeDragThumbnail(const SkBitmap& bitmap) {
  const auto jpeg = gfx::JPEGCodec::Encode(bitmap, 75);
  if (!jpeg || !DragThumbnailFits(jpeg->size())) {
    return {};
  }
  std::string url(kDragThumbnailPrefix);
  base::Base64EncodeAppend(*jpeg, &url);
  return {std::move(url), bitmap.width(), bitmap.height()};
}

bool IsBrowserClosing(BrowserWindowInterface* b);
std::vector<zan::TabTearOffStripTab> BuildStripTabsForTearOff(TabStripModel* model);

zan::WebViewDragRect ToWebViewDragRect(const gfx::Rect& r) {
  return {static_cast<double>(r.x()), static_cast<double>(r.y()),
          static_cast<double>(r.width()), static_cast<double>(r.height())};
}
}  // namespace

void ZanInvarSidebar::PostSplitDropTargetUpdate(
    std::optional<zan::SplitDropTargetSide> side,
    bool suppress_animation) {
  const uint64_t post_seq = ++split_drop_target_post_seq_;
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(&ZanInvarSidebar::ApplyPostedSplitDropTargetUpdate,
                     weak_factory_.GetWeakPtr(), post_seq, side,
                     suppress_animation));
}

void ZanInvarSidebar::ApplyPostedSplitDropTargetUpdate(
    uint64_t post_seq,
    std::optional<zan::SplitDropTargetSide> side,
    bool suppress_animation) {
  if (post_seq != split_drop_target_post_seq_) return;
  if (side.has_value()) {
    if (!active_drag_state_.active) return;
    const BrowserWindowInterface* target = GetActiveBrowser();
    if (active_drag_state_.drop_target_browser &&
        active_drag_state_.drop_target_browser != target) {
      zan::UpdateMultiContentsDropTarget(
          active_drag_state_.drop_target_browser, std::nullopt,
          /*suppress_animation=*/true);
    }
    active_drag_state_.drop_target_browser = target;
    zan::UpdateMultiContentsDropTarget(target, side, suppress_animation);
    return;
  }
  const BrowserWindowInterface* target =
      active_drag_state_.drop_target_browser
          ? active_drag_state_.drop_target_browser
          : GetActiveBrowser();
  active_drag_state_.drop_target_browser = nullptr;
  zan::UpdateMultiContentsDropTarget(target, std::nullopt, suppress_animation);
}

bool ZanInvarSidebar::IsCurrentDragSource(uint64_t seq, int tab_id) const {
  const auto& drag = active_drag_state_;
  const auto& contents = drag.source;
  if (!IsCurrentDragThumbnail(drag.active, drag.drag_session_seq, drag.tab_id,
                              seq, tab_id) ||
      !contents || contents->IsBeingDestroyed()) {
    return false;
  }
  BrowserWindowInterface* browser = GetActiveBrowser();
  TabStripModel* model = browser ? browser->GetTabStripModel() : nullptr;
  const auto index = model ? FindTabIndexById(model, tab_id) : std::nullopt;
  return index && model->GetWebContentsAt(*index) == contents.get() &&
         !IsEmptyPlaceholderTab(contents.get()) && !IsTabDiscarded(contents.get());
}

void ZanInvarSidebar::CaptureDragThumbnail(content::WebContents* contents) {
  if (!contents || contents->IsBeingDestroyed() ||
      IsEmptyPlaceholderTab(contents) || IsTabDiscarded(contents)) {
    return;
  }
  auto* view = contents->GetRenderWidgetHostView();
  if (!view || !view->IsSurfaceAvailableForCopy()) {
    return;
  }

  // CopyFromSurface may call back synchronously or on another sequence.
  // Check the source on the UI sequence before queuing any encoding work.
  auto copied = base::BindOnce(
      [](base::WeakPtr<ZanInvarSidebar> self, uint64_t seq, int tab_id,
         const content::CopyFromSurfaceResult& result) {
        if (!self || !self->IsCurrentDragSource(seq, tab_id) ||
            !result.has_value()) {
          return;
        }
        const SkBitmap& bitmap = result->bitmap;
        if (bitmap.drawsNothing() ||
            !ValidDragThumbnailSize(bitmap.width(), bitmap.height())) {
          return;
        }
        SkBitmap copy = bitmap;
        copy.setImmutable();
        base::ThreadPool::PostTaskAndReplyWithResult(
            FROM_HERE, {base::TaskPriority::USER_VISIBLE,
                        base::TaskShutdownBehavior::CONTINUE_ON_SHUTDOWN},
            base::BindOnce(&EncodeDragThumbnail, std::move(copy)),
            base::BindOnce(&ZanInvarSidebar::OnDragThumbnailEncoded, self, seq,
                           tab_id));
      },
      weak_factory_.GetWeakPtr(), active_drag_state_.drag_session_seq,
      active_drag_state_.tab_id);
  const gfx::Rect bounds = view->GetViewBounds();
  const auto [width, height] =
      PlanDragThumbnailSize(bounds.width(), bounds.height());
  view->CopyFromSurface(
      gfx::Rect(), gfx::Size(width, height),
      base::Milliseconds(500),
      base::BindPostTaskToCurrentDefault(std::move(copied)));
}

void ZanInvarSidebar::OnDragThumbnailEncoded(
    uint64_t seq,
    int tab_id,
    DragThumbnail thumbnail) {
  if (thumbnail.data_url.empty() || !IsCurrentDragSource(seq, tab_id)) {
    return;
  }
  active_drag_state_.thumbnail = std::move(thumbnail);
  // The pointer may have stopped, or moved back over the sidebar meanwhile.
  if (active_drag_state_.cursor) {
    ApplyPostedDragCard(++drag_card_post_seq_);
  }
}

void ZanInvarSidebar::PostDragCard(std::optional<gfx::Point> cursor,
                                   base::DictValue card) {
  active_drag_state_.cursor = cursor;
  active_drag_state_.card = std::move(card);
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(&ZanInvarSidebar::ApplyPostedDragCard,
                     weak_factory_.GetWeakPtr(), ++drag_card_post_seq_));
}

void ZanInvarSidebar::ApplyPostedDragCard(uint64_t post_seq) {
  if (post_seq != drag_card_post_seq_) return;
  auto& drag = active_drag_state_;
  if (!drag.active) {
    if (drag_card_) drag_card_->End();
    return;
  }
  if (!drag.cursor) {
    if (drag.prewarm_card) {
      if (!drag_card_) {
        views::Widget* w = host_view_ ? host_view_->GetWidget() : nullptr;
        if (!w || !ZanDragCardWidget::IsAvailable()) return;
        drag_card_ = std::make_unique<ZanDragCardWidget>(w->GetTopLevelWidget());
      }
      drag_card_->Prewarm();
    } else if (drag_card_) {
      drag_card_->End();
    }
    return;
  }
  if (!drag_card_) {
    views::Widget* w = host_view_ ? host_view_->GetWidget() : nullptr;
    if (!w || !ZanDragCardWidget::IsAvailable()) return;
    drag_card_ = std::make_unique<ZanDragCardWidget>(w->GetTopLevelWidget());
  }
  drag_card_->Show(*drag.cursor, drag.card, drag.thumbnail);
}

void ZanInvarSidebar::CancelActiveTabDrag(bool immediate, bool async_hide) {
  const bool was_active = active_drag_state_.active;
  const BrowserWindowInterface* shown_browser =
      active_drag_state_.drop_target_browser
          ? active_drag_state_.drop_target_browser
          : GetActiveBrowser();
  active_drag_state_.thumbnail = {};
  active_drag_state_.source = {};
  active_drag_state_.active = false;
  active_drag_state_.tab_id = -1;
  active_drag_state_.favorite_id.clear();
  active_drag_state_.prewarm_card = false;
  active_drag_state_.row_geom = {};
  active_drag_state_.row_active = false;
  active_drag_state_.row_half = false;
  active_drag_state_.row_discarded = false;
  active_drag_state_.row_bg.clear();
  active_drag_state_.last_zone = zan::WebViewDragZone::kSidebar;
  active_drag_state_.target_window_id.clear();
  active_drag_state_.target_window_title.clear();
  active_drag_state_.has_posted_drop_side = false;
  active_drag_state_.last_posted_drop_side.reset();
  active_drag_state_.has_cached_card_meta = false;
  active_drag_state_.window_query_cache = {};
  active_drag_state_.cached_occluded_by_other = false;
  active_drag_state_.cached_other_window.reset();
  drag_move_flush_timer_.Stop();
  FlushSupersededDragMoveReply(
      drag_move_coalescer_.ConsumePendingForImmediatePhase());
  last_drag_move_reply_ = base::DictValue();
  ++active_drag_state_.seq;
  ++split_drop_target_post_seq_;
  PostDragCard(std::nullopt, base::DictValue());
  const bool suppress_anim = immediate || !was_active;
  if (async_hide) {
    active_drag_state_.drop_target_browser = shown_browser;
    PostSplitDropTargetUpdate(std::nullopt, suppress_anim);
  } else {
    active_drag_state_.drop_target_browser = nullptr;
    zan::UpdateMultiContentsDropTarget(shown_browser, std::nullopt,
                                       suppress_anim);
  }
}

void ZanInvarSidebar::CollectOtherWindowsForDrag(
    const gfx::Point& cursor,
    WebViewDragZoneInput& input) {
  auto* screen = display::Screen::Get();
  if (!screen) return;

  // Cheap in-process pre-filter (zero WindowServer IPC): list all visible
  // non-minimized in-process top-level browser windows and owned popups,
  // excluding self and our follow drag card.
  const gfx::NativeWindow card_win =
      drag_card_ ? drag_card_->GetNativeWindow() : gfx::NativeWindow();
  BrowserWindowInterface* source_browser = GetActiveBrowser();
  std::vector<zan::DragWindowCandidate> candidates;
  if (auto* collection = GlobalBrowserCollection::GetInstance()) {
    collection->ForEach(
        [&](BrowserWindowInterface* b) {
          if (!b || !b->GetWindow()) return true;
          const bool is_self = (b == browser_ || b == source_browser ||
                                FindSidebarForBrowser(b) == this);
          BrowserView* bv = BrowserView::GetBrowserViewForBrowser(b);
          views::Widget* w = bv ? bv->GetWidget() : nullptr;
          const bool visible =
              w ? (!w->IsClosed() && w->IsVisible()) : b->GetWindow()->IsVisible();
          const bool minimized =
              w ? w->IsMinimized() : b->GetWindow()->IsMinimized();
          const gfx::Rect bounds =
              w ? w->GetWindowBoundsInScreen() : b->GetWindow()->GetBounds();
          candidates.push_back({
              .id = reinterpret_cast<uint64_t>(b),
              .bounds = ToWebViewDragRect(bounds),
              .is_self = is_self,
              .is_drag_card = false,
              .visible = visible,
              .minimized = minimized,
          });
          return true;
        },
        BrowserCollection::Order::kActivation);
  }
  if (views::Widget* self_w =
          host_view_ && host_view_->GetWidget()
              ? host_view_->GetWidget()->GetTopLevelWidget()
              : nullptr) {
    const views::Widget::Widgets owned =
        views::Widget::GetAllOwnedWidgets(self_w->GetNativeView());
    for (views::Widget* ow : owned) {
      if (!ow || ow == self_w || ow->IsClosed()) continue;
      const bool is_card = card_win && ow->GetNativeWindow() == card_win;
      candidates.push_back({
          .id = reinterpret_cast<uint64_t>(ow) | 1ull,
          .bounds = ToWebViewDragRect(ow->GetWindowBoundsInScreen()),
          .is_self = false,
          .is_drag_card = is_card,
          .visible = ow->IsVisible(),
          .minimized = ow->IsMinimized(),
      });
    }
  }

  const zan::DragWindowQueryDecision decision =
      zan::EvaluateNativeWindowQueryNeed(
          input.cursor_screen, input.browser_client_screen,
          input.sidebar_screen, candidates,
          active_drag_state_.window_query_cache);
  if (!decision.need_native_query) {
    if (decision.use_cached_result) {
      input.occluded_by_other_local_window =
          active_drag_state_.cached_occluded_by_other;
      if (active_drag_state_.cached_other_window.has_value()) {
        input.other_windows.push_back(*active_drag_state_.cached_other_window);
      }
    }
    return;
  }

  // Save cache key; populate cached result before returning.
  active_drag_state_.window_query_cache.valid = true;
  active_drag_state_.window_query_cache.key = decision.key;
  active_drag_state_.cached_occluded_by_other = false;
  active_drag_state_.cached_other_window.reset();

  // Activation order is not stacking order. Ask the same native window
  // finder used by Chromium tab dragging, excluding only our follow card.
  std::set<gfx::NativeWindow> ignore;
  if (card_win) ignore.insert(card_win);
  const auto top = screen->GetLocalProcessWindowAtPoint(cursor, ignore);
  if (!top) return;
  BrowserWindowInterface* hit =
      GlobalBrowserCollection::GetInstance()->FindBrowserWithWindow(top);
  BrowserWindowInterface* source = GetActiveBrowser();
  if (hit && (hit == browser_ || hit == source)) return;

  // An unknown local popup, DevTools, or an ineligible destination blocks
  // both a drop through to our page and a tear-off onto the desktop.
  input.occluded_by_other_local_window = true;
  active_drag_state_.cached_occluded_by_other = true;
  if (!hit) return;
  ZanInvarSidebar* dest = FindSidebarForBrowser(hit);
  if (!dest) return;
  if (dest == this) {
    input.occluded_by_other_local_window = false;
    active_drag_state_.cached_occluded_by_other = false;
    return;
  }

  // Route D: on macOS the web page can be a child NSWindow belonging to
  // the visible member. Use the host for geometry and the active profile
  // for eligibility. A hidden or stale member is never a destination.
  BrowserWindowInterface* host = dest->browser_;
  BrowserWindowInterface* target = dest->GetActiveBrowser();
  if (!host || !target || (hit != host && hit != target) ||
      !source || !source->GetProfile() || !target->GetProfile() ||
      !host->GetProfile() || !host->GetWindow()) {
    return;
  }
  BrowserView* bv = BrowserView::GetBrowserViewForBrowser(host);
  views::Widget* widget = bv ? bv->GetWidget() : nullptr;
  if (!CanTearInto({
          .self = host == browser_ || target == source,
          .normal = host->GetType() == BrowserWindowInterface::TYPE_NORMAL,
          .member = IsMemberBrowser(host),
          .closing = IsBrowserClosing(host) || IsBrowserClosing(target),
          .visible = widget && !widget->IsClosed() && widget->IsVisible() &&
                     !widget->IsMinimized(),
          .off_the_record = host->GetProfile()->IsOffTheRecord() ||
                            target->GetProfile()->IsOffTheRecord(),
          .same_profile = source->GetProfile() == target->GetProfile(),
      })) {
    return;
  }
  TabStripModel* model = target->GetTabStripModel();
  if (!model) return;
  std::string title;
  if (auto* wc = model->GetActiveWebContents();
      wc && !IsEmptyPlaceholderTab(wc)) {
    title = base::UTF16ToUTF8(wc->GetTitle());
  }
  for (int i = 0; title.empty() && i < model->count(); ++i) {
    if (auto* wc = model->GetWebContentsAt(i); wc && !IsEmptyPlaceholderTab(wc)) {
      title = base::UTF16ToUTF8(wc->GetTitle());
    }
  }
  views::View* dest_view = dest->ActiveSidebarHostView();
  const gfx::Rect sidebar = dest_view && dest_view->IsDrawn()
                                ? dest_view->GetBoundsInScreen()
                                : gfx::Rect();
  const WebViewDragRect bounds = ToWebViewDragRect(host->GetWindow()->GetBounds());
  const WebViewDragRect sidebar_bounds = ToWebViewDragRect(sidebar);
  if (dest->window_id().empty() ||
      (!bounds.Contains(input.cursor_screen) &&
       !sidebar_bounds.Contains(input.cursor_screen))) {
    return;
  }
  zan::WebViewDragOtherWindow other{
      dest->window_id(), NormalizeOtherWindowTitle(title), bounds, sidebar_bounds};
  active_drag_state_.cached_other_window = other;
  active_drag_state_.cached_occluded_by_other = false;
  input.other_windows.push_back(std::move(other));
  input.occluded_by_other_local_window = false;
}

void ZanInvarSidebar::HandleTabDragUpdate(TabStripModel* model,
                                          const base::DictValue& params,
                                          int32_t reply_surface_id,
                                          uint64_t req_id) {
  const std::string* phase_ptr = params.FindString("phase");
  if (!phase_ptr || (*phase_ptr != "prepare" && *phase_ptr != "move" &&
                     *phase_ptr != "drop" && *phase_ptr != "cancel")) {
    Reply(reply_surface_id, req_id, false, base::Value("invalid_phase"));
    return;
  }
  const std::string& phase = *phase_ptr;
  if (phase == "cancel") {
    CancelActiveTabDrag(/*immediate=*/false, /*async_hide=*/true);
    base::DictValue res;
    res.Set("ok", true);
    res.Set("action", "cancel");
    Reply(reply_surface_id, req_id, true, base::Value(std::move(res)));
    return;
  }

  std::optional<int> tab_id_opt = params.FindInt("tabId");
  // (a Favorite with no tab here goes by its own id; one is made as it drops)
  const std::string* favorite_id = params.FindString("favoriteId");
  if (!tab_id_opt && favorite_id && FindFavorite(*favorite_id)) {
    tab_id_opt = kUnopenedFavoriteTabId;
  }
  if (!tab_id_opt || *tab_id_opt <= 0) {
    Reply(reply_surface_id, req_id, false, base::Value("invalid_tab_id"));
    return;
  }
  const int tab_id = *tab_id_opt;

  if (!active_drag_state_.active || active_drag_state_.tab_id != tab_id) {
    active_drag_state_.row_geom = {};
    active_drag_state_.row_active = false;
    active_drag_state_.row_half = false;
    active_drag_state_.row_discarded = false;
    active_drag_state_.row_bg.clear();
    active_drag_state_.has_cached_card_meta = false;
  }
  active_drag_state_.favorite_id =
      tab_id == kUnopenedFavoriteTabId ? *favorite_id : std::string();
  const zan::DragCardRowGeometry incoming_geom{
      params.FindDouble("rowW").value_or(0.0),
      params.FindDouble("rowH").value_or(0.0),
      params.FindDouble("grabX").value_or(0.0),
      params.FindDouble("grabY").value_or(0.0),
  };
  if (incoming_geom.IsValid()) {
    active_drag_state_.row_geom = incoming_geom;
    active_drag_state_.row_active = params.FindBool("rowActive").value_or(false);
    active_drag_state_.row_half = params.FindBool("rowHalf").value_or(false);
    active_drag_state_.row_discarded = params.FindBool("rowDiscarded").value_or(false);
    if (const std::string* bg = params.FindString("rowBg")) {
      active_drag_state_.row_bg = *bg;
    } else {
      active_drag_state_.row_bg.clear();
    }
    active_drag_state_.has_cached_card_meta = false;
  }

  if (phase == "move") {
    const int64_t now_us =
        base::TimeTicks::Now().since_origin().InMicroseconds();
    const zan::DragMoveCoalesceResult cr =
        drag_move_coalescer_.OnMoveArrived(
            now_us, GetDragFrameIntervalUs(),
            {.tab_id = tab_id,
             .reply_surface_id = reply_surface_id,
             .mount_gen = mount_gen_,
             .req_id = req_id});
    FlushSupersededDragMoveReply(cr.superseded_pending);
    if (cr.action == zan::DragMoveCoalesceAction::kDeferToFrameBoundary) {
      drag_move_flush_timer_.Start(
          FROM_HERE, base::Microseconds(cr.flush_delay_us),
          base::BindOnce(&ZanInvarSidebar::OnDragMoveFrameFlush,
                         weak_factory_.GetWeakPtr()));
      return;
    }
    if (cr.action == zan::DragMoveCoalesceAction::kReplacePending) {
      return;
    }
    drag_move_flush_timer_.Stop();
    ProcessTabDragMove(model, tab_id, reply_surface_id, req_id);
    return;
  }
  drag_move_flush_timer_.Stop();
  FlushSupersededDragMoveReply(
      drag_move_coalescer_.ConsumePendingForImmediatePhase());
  ExecuteTabDragUpdate(model, phase, tab_id, reply_surface_id, req_id);
}

void ZanInvarSidebar::ProcessTabDragMove(TabStripModel* model,
                                         int tab_id,
                                         int32_t reply_surface_id,
                                         uint64_t req_id) {
  ExecuteTabDragUpdate(model, "move", tab_id, reply_surface_id, req_id);
}

void ZanInvarSidebar::ExecuteTabDragUpdate(TabStripModel* model,
                                           std::string_view phase,
                                           int tab_id,
                                           int32_t reply_surface_id,
                                           uint64_t req_id) {
  auto* screen = display::Screen::Get();
  if (!screen) {
    CancelActiveTabDrag(/*immediate=*/true, /*async_hide=*/true);
    Reply(reply_surface_id, req_id, false, base::Value("no_screen"));
    return;
  }
  const gfx::Point cursor = screen->GetCursorScreenPoint();
  const zan::WebViewDragPoint cursor_screen{static_cast<double>(cursor.x()),
                                            static_cast<double>(cursor.y())};

  BrowserView* host_bv = browser_ ? BrowserView::GetBrowserViewForBrowser(browser_) : nullptr;
  views::View* active_view = ActiveSidebarHostView();
  views::Widget* host_w = active_view ? active_view->GetWidget() : nullptr;
  views::Widget* browser_widget =
      host_w ? host_w->GetTopLevelWidget() : (host_bv ? host_bv->GetWidget() : nullptr);
  const gfx::Rect client_rect =
      browser_widget ? browser_widget->GetClientAreaBoundsInScreen() : gfx::Rect();
  const gfx::Rect sidebar_rect =
      active_view && active_view->IsDrawn() ? active_view->GetBoundsInScreen()
                                            : gfx::Rect();
  gfx::Rect webview_rect =
      (host_bv && host_bv->contents_container())
          ? host_bv->contents_container()->GetBoundsInScreen()
          : gfx::Rect();
  if (webview_rect.IsEmpty() && !client_rect.IsEmpty()) {
    if (!sidebar_rect.IsEmpty() && sidebar_rect.x() <= client_rect.x() + client_rect.width() / 2) {
      const int left = std::max(client_rect.x(), sidebar_rect.right());
      webview_rect = gfx::Rect(left, client_rect.y(), std::max(0, client_rect.right() - left),
                               client_rect.height());
    } else if (!sidebar_rect.IsEmpty()) {
      const int right = std::min(client_rect.right(), sidebar_rect.x());
      webview_rect = gfx::Rect(client_rect.x(), client_rect.y(),
                               std::max(0, right - client_rect.x()), client_rect.height());
    } else {
      webview_rect = client_rect;
    }
  }

  const std::string pid = GetActiveProfileId();
  int active_tab_id = -1;
  if (model) {
    if (content::WebContents* awc = model->GetActiveWebContents();
        awc && !IsEmptyPlaceholderTab(awc)) {
      active_tab_id = sessions::SessionTabHelper::IdForTab(awc).id();
    }
  }

  const std::string favorite_id = active_drag_state_.favorite_id;
  const base::DictValue* unopened =
      tab_id == kUnopenedFavoriteTabId ? FindFavorite(favorite_id) : nullptr;
  zan::SplitDragTabState source_state = ReadSplitDragTabState(model, pid, tab_id);
  if (unopened) {
    source_state.exists = source_state.is_essential = source_state.pinned = true;
  }
  const zan::SplitDragTabState active_state = ReadSplitDragTabState(model, pid, active_tab_id);
  const bool can_split =
      zan::PlanSplitDragPair(source_state, active_state, zan::SplitDragSide::kRight).action ==
      zan::SplitDragPairAction::kPair;
  zan::TabTearOffPlanInput tearoff_in;
  tearoff_in.target_kind = zan::TabTearOffTargetKind::kNewWindow;
  tearoff_in.requested_ids = {tab_id};
  tearoff_in.strip_tabs = BuildStripTabsForTearOff(model);
  const bool can_detach = unopened || zan::PlanTabTearOff(tearoff_in).ok;

  zan::WebViewDragZoneInput zone_in;
  zone_in.cursor_screen = cursor_screen;
  zone_in.browser_client_screen = ToWebViewDragRect(client_rect);
  zone_in.sidebar_screen = ToWebViewDragRect(sidebar_rect);
  zone_in.webview_screen = ToWebViewDragRect(webview_rect);
  zone_in.prev_zone =
      active_drag_state_.active ? active_drag_state_.last_zone : zan::WebViewDragZone::kSidebar;
  zone_in.can_split_with_active = can_split;
  zone_in.source_is_active = tab_id == active_tab_id;
  zone_in.can_detach_to_new_window = can_detach;
  if (phase == "drop") {
    // Always query live window stacking order at release time.
    active_drag_state_.window_query_cache.valid = false;
  }
  CollectOtherWindowsForDrag(cursor, zone_in);
  const zan::WebViewDragZoneResult zone_res = zan::PlanWebViewDragZone(zone_in);
  const std::string zone_str(zan::WebViewDragZoneToString(zone_res.zone));

  if (phase == "drop") {
    // Synchronously hide drop_target_view_ before HandlePairSplitTabs opens the
    // real Split View so they never coexist for a frame (pure Views Hide(true),
    // no Invar C-ABI re-entrancy).
    CancelActiveTabDrag(/*immediate=*/true, /*async_hide=*/false);
    zan::WebViewDragDropAction drop = zan::PlanWebViewDragDropAction(
        zone_res.zone, tab_id, active_tab_id, zone_res.target_window_id);
    if (unopened && drop.kind != zan::WebViewDragDropActionKind::kNone) {
      auto self = weak_factory_.GetWeakPtr();
      const std::optional<int> opened =
          OpenFavoriteInBackground(GetActiveBrowser(), favorite_id);
      if (!self) {
        return;
      }
      if (!opened) {
        Reply(reply_surface_id, req_id, false, base::Value("tab_create_failed"));
        return;
      }
      drop.source_tab_id =
          sessions::SessionTabHelper::IdForTab(model->GetWebContentsAt(*opened)).id();
    }
    if (drop.kind == zan::WebViewDragDropActionKind::kPairLeft ||
        drop.kind == zan::WebViewDragDropActionKind::kPairRight) {
      base::DictValue p;
      p.Set("sourceId", drop.source_tab_id);
      p.Set("targetId", drop.target_tab_id);
      p.Set("side", drop.kind == zan::WebViewDragDropActionKind::kPairLeft ? "left" : "right");
      HandlePairSplitTabs(model, p, reply_surface_id, req_id);
    } else if (drop.kind == zan::WebViewDragDropActionKind::kActivate) {
      const std::optional<int> idx = FindTabIndexById(model, drop.source_tab_id);
      if (idx) {
        model->ActivateTabAt(*idx);
      }
      base::DictValue res;
      res.Set("ok", idx.has_value());
      res.Set("action", "activate");
      res.Set("zone", zone_str);
      Reply(reply_surface_id, req_id, true, base::Value(std::move(res)));
    } else if (drop.kind == zan::WebViewDragDropActionKind::kMoveToWindow) {
      base::DictValue p;
      p.Set("id", drop.source_tab_id);
      p.Set("targetWindowId", drop.target_window_id);
      HandleMoveTabToWindow(model, p, reply_surface_id, req_id);
    } else if (drop.kind == zan::WebViewDragDropActionKind::kDetachNewWindow) {
      base::DictValue p;
      p.Set("id", drop.source_tab_id);
      p.Set("dropX", static_cast<int>(cursor_screen.x));
      p.Set("dropY", static_cast<int>(cursor_screen.y));
      HandleDetachTabToNewWindow(model, p, reply_surface_id, req_id);
    } else {
      base::DictValue res;
      res.Set("ok", true);
      res.Set("action", "none");
      res.Set("zone", zone_str);
      Reply(reply_surface_id, req_id, true, base::Value(std::move(res)));
    }
    return;
  }

  content::WebContents* source =
      model && source_state.exists && source_state.index >= 0 &&
              source_state.index < model->count()
          ? model->GetWebContentsAt(source_state.index)
          : nullptr;
  if (!source && !unopened) {
    CancelActiveTabDrag(/*immediate=*/true, /*async_hide=*/true);
    Reply(reply_surface_id, req_id, false, base::Value("tab_not_found"));
    return;
  }
  if (!active_drag_state_.active || active_drag_state_.tab_id != tab_id ||
      active_drag_state_.source.get() != source) {
    ++active_drag_state_.drag_session_seq;
    active_drag_state_.thumbnail = {};
    active_drag_state_.active = true;
    active_drag_state_.tab_id = tab_id;
    active_drag_state_.prewarm_card = false;
    active_drag_state_.has_cached_card_meta = false;
    active_drag_state_.source =
        source ? source->GetWeakPtr() : base::WeakPtr<content::WebContents>();
    CaptureDragThumbnail(source);
  }
  if (phase == "prepare") {
    active_drag_state_.prewarm_card = true;
    PostDragCard(std::nullopt, base::DictValue());
    base::DictValue res;
    res.Set("ok", true);
    res.Set("zone", "sidebar");
    res.Set("cardShown", false);
    Reply(reply_surface_id, req_id, true, base::Value(std::move(res)));
    return;
  }
  active_drag_state_.last_zone = zone_res.zone;
  active_drag_state_.target_window_id = zone_res.target_window_id;
  active_drag_state_.target_window_title = zone_res.target_window_title;
  ++active_drag_state_.seq;

  std::optional<zan::SplitDropTargetSide> desired_side;
  if (zan::ShouldShowNativeDropTarget(zone_res.zone, /*active=*/true)) {
    desired_side =
        zone_res.zone == zan::WebViewDragZone::kWebViewLeft
            ? zan::SplitDropTargetSide::kLeft
            : (zone_res.zone == zan::WebViewDragZone::kWebViewRight
                   ? zan::SplitDropTargetSide::kRight
                   : zan::SplitDropTargetSide::kCenter);
  }
  if (!active_drag_state_.has_posted_drop_side ||
      active_drag_state_.last_posted_drop_side != desired_side) {
    active_drag_state_.has_posted_drop_side = true;
    active_drag_state_.last_posted_drop_side = desired_side;
    PostSplitDropTargetUpdate(desired_side, /*suppress_animation=*/false);
  }
  const zan::DragCardRowGeometry& row_geom = active_drag_state_.row_geom;
  const bool should_show = zan::ShouldShowDragCard(zone_res.zone, row_geom);
  if (!should_show) {
    active_drag_state_.prewarm_card = false;
    active_drag_state_.has_cached_card_meta = false;
    if (active_drag_state_.cursor.has_value()) {
      PostDragCard(std::nullopt, base::DictValue());
    }
  } else {
    active_drag_state_.prewarm_card = false;
    const auto told = [&](const char* key) {
      const std::string* value = unopened->FindString(key);
      return value ? *value : std::string();
    };
    const std::string title =
        source ? base::UTF16ToUTF8(source->GetTitle()) : told("title");
    const std::string url =
        source ? source->GetVisibleURL().spec() : told("url");
    const bool dark = IsHostDark(host_bv);
    const bool meta_same =
        active_drag_state_.has_cached_card_meta &&
        !active_drag_state_.card.empty() &&
        active_drag_state_.cached_card_zone == zone_res.zone &&
        active_drag_state_.cached_card_target_win_id == zone_res.target_window_id &&
        active_drag_state_.cached_card_target_win_title == zone_res.target_window_title &&
        active_drag_state_.cached_card_title == title &&
        active_drag_state_.cached_card_url == url &&
        active_drag_state_.cached_card_dark == dark;
    if (meta_same) {
      active_drag_state_.cursor = cursor;
      base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE,
          base::BindOnce(&ZanInvarSidebar::ApplyPostedDragCard,
                         weak_factory_.GetWeakPtr(), ++drag_card_post_seq_));
    } else {
      active_drag_state_.has_cached_card_meta = true;
      active_drag_state_.cached_card_zone = zone_res.zone;
      active_drag_state_.cached_card_target_win_id = zone_res.target_window_id;
      active_drag_state_.cached_card_target_win_title = zone_res.target_window_title;
      active_drag_state_.cached_card_title = title;
      active_drag_state_.cached_card_url = url;
      active_drag_state_.cached_card_dark = dark;
      base::DictValue card;
      card.Set("title", title);
      card.Set("url", url);
      card.Set("zone", zone_str);
      card.Set("targetWindowId", zone_res.target_window_id);
      card.Set("targetWindowTitle", zone_res.target_window_title);
      card.Set("iconScope", GetFaviconScopeKey());
      card.Set("dark", dark);
      card.Set("sideways", zan::DragCardIsLandscape(zone_res.zone));
      if (row_geom.IsValid()) {
        card.Set("rowW", row_geom.row_w);
        card.Set("rowH", row_geom.row_h);
        card.Set("grabX", row_geom.grab_x);
        card.Set("grabY", row_geom.grab_y);
        card.Set("rowActive", active_drag_state_.row_active);
        card.Set("rowHalf", active_drag_state_.row_half);
        card.Set("rowDiscarded", active_drag_state_.row_discarded);
        if (!active_drag_state_.row_bg.empty()) {
          card.Set("rowBg", active_drag_state_.row_bg);
        }
      }
      PostDragCard(cursor, std::move(card));
    }
  }

  base::DictValue res;
  res.Set("ok", true); res.Set("zone", zone_str);
  res.Set("targetWindowId", zone_res.target_window_id);
  res.Set("targetWindowTitle", zone_res.target_window_title);
  res.Set("canSplit", can_split); res.Set("canDetach", can_detach);
  res.Set("cardShown", should_show && drag_card_ && drag_card_->IsPresented());
  last_drag_move_reply_ = res.Clone();
  Reply(reply_surface_id, req_id, true, base::Value(std::move(res)));
}

int64_t ZanInvarSidebar::GetDragFrameIntervalUs() const {
  if (host_view_ && host_view_->GetWidget() &&
      host_view_->GetWidget()->GetCompositor()) {
    return zan::ClampDragFrameIntervalUs(
        host_view_->GetWidget()->GetCompositor()->refresh_rate());
  }
  return 16667;
}

void ZanInvarSidebar::FlushSupersededDragMoveReply(
    std::optional<zan::PendingDragMoveRequest> req) {
  if (!req.has_value()) return;
  base::DictValue res = last_drag_move_reply_.empty()
                            ? base::DictValue()
                            : last_drag_move_reply_.Clone();
  if (res.empty()) {
    res.Set("ok", true);
    res.Set("zone", zan::WebViewDragZoneToString(active_drag_state_.last_zone));
  }
  res.Set("cardShown",
          active_drag_state_.active && active_drag_state_.cursor.has_value() &&
              drag_card_ && drag_card_->IsPresented());
  ReplyForMount(req->reply_surface_id, req->mount_gen, req->req_id, true,
                base::Value(std::move(res)));
}

void ZanInvarSidebar::OnDragMoveFrameFlush() {
  const int64_t now_us =
      base::TimeTicks::Now().since_origin().InMicroseconds();
  auto req = drag_move_coalescer_.OnFrameBoundaryFlush(now_us);
  if (!req.has_value() || req->mount_gen != mount_gen_) return;
  BrowserWindowInterface* b = GetActiveBrowser();
  TabStripModel* model = b ? b->GetTabStripModel() : nullptr;
  if (!model) {
    FlushSupersededDragMoveReply(req);
    return;
  }
  ProcessTabDragMove(model, req->tab_id, req->reply_surface_id, req->req_id);
}


void ZanInvarSidebar::PlaceTornOffWindow(
    const base::DictValue& params,
    BrowserWindowCreateParams* create_params) const {
  // A tab let go outside the window: the new window opens where it fell,
  // as large as this one, whole on that display.
  const std::optional<int> drop_x = params.FindInt("dropX");
  const std::optional<int> drop_y = params.FindInt("dropY");
  views::Widget* host_w =
      host_view_ && host_view_->GetWidget()
          ? host_view_->GetWidget()->GetTopLevelWidget()
          : nullptr;
  display::Screen* screen = display::Screen::Get();
  if (!drop_x || !drop_y || !host_w || !screen) {
    return;
  }
  const gfx::Point drop(*drop_x, *drop_y);
  const gfx::Size size = host_w->GetWindowBoundsInScreen().size();
  const zan::WebViewDragRect r = zan::PlanTearOffWindowBounds(
      {static_cast<double>(drop.x()), static_cast<double>(drop.y())},
      size.width(), size.height(),
      ToWebViewDragRect(
          screen->GetDisplayNearestPoint(drop).work_area()));
  if (r.IsEmpty()) {
    return;
  }
  create_params->initial_bounds =
      gfx::Rect(static_cast<int>(r.x), static_cast<int>(r.y),
                static_cast<int>(r.w), static_cast<int>(r.h));
  create_params->initial_origin_specified =
      BrowserWindowCreateParams::ValueSpecified::kSpecified;
}

// Whether the strip a batch runs on still stands: told when it is destroyed
// (TabStripModelObserver stops observing by itself when either side goes).
class ZanTabBatchStripWatch : public TabStripModelObserver {
 public:
  explicit ZanTabBatchStripWatch(TabStripModel* model) {
    model->AddObserver(this);
  }
  void OnTabStripModelDestroyed(TabStripModel* /*model*/) override {
    gone = true;
  }
  bool gone = false;
};

class ZanSnapshotBatchGuard {
 public:
  explicit ZanSnapshotBatchGuard(base::WeakPtr<ZanInvarSidebar> weak)
      : weak_(std::move(weak)) {
    if (weak_) {
      weak_->snapshot_batch_.Begin();
    }
  }
  ZanSnapshotBatchGuard(const ZanSnapshotBatchGuard&) = delete;
  ZanSnapshotBatchGuard& operator=(const ZanSnapshotBatchGuard&) = delete;

  void RequestForcePush() { force_push_ = true; }

  void Finish() {
    if (finished_) {
      return;
    }
    finished_ = true;
    if (!weak_) {
      return;
    }
    const bool due = weak_->snapshot_batch_.End();
    if (due || weak_->snapshot_coalesce_timer_.IsRunning() || force_push_) {
      weak_->PushSnapshot();
    }
  }

  ~ZanSnapshotBatchGuard() { Finish(); }

 private:
  base::WeakPtr<ZanInvarSidebar> weak_;
  bool force_push_ = false;
  bool finished_ = false;
};

zan::SplitDragTabState ZanInvarSidebar::ReadSplitDragTabState(
    TabStripModel* model,
    const std::string& pid,
    int tab_id) const {
  zan::SplitDragTabState state;
  state.id = tab_id;
  if (!model || tab_id <= 0) {
    return state;
  }
  const std::optional<int> idx = FindTabIndexById(model, tab_id);
  if (!idx || *idx < 0 || *idx >= model->count()) {
    return state;
  }
  content::WebContents* wc = model->GetWebContentsAt(*idx);
  if (!wc) {
    return state;
  }
  state.exists = true;
  state.index = *idx;
  state.is_placeholder = IsEmptyPlaceholderTab(wc);
  state.is_essential = IsTabBoundToEssential(pid, tab_id);
  state.pinned = model->IsTabPinned(*idx);
  if (const auto split = model->GetSplitForTab(*idx); split.has_value()) {
    state.split_id = split->ToString();
  }
  state.space_id = active_space_id_;
  if (const auto p_it = tab_placements_by_profile_.find(pid);
      p_it != tab_placements_by_profile_.end()) {
    if (const auto t_it = p_it->second.find(tab_id);
        t_it != p_it->second.end()) {
      if (!t_it->second.space_id.empty()) {
        state.space_id = t_it->second.space_id;
      }
      state.folder_id = t_it->second.folder_id;
    }
  }
  return state;
}

void ZanInvarSidebar::HandlePairSplitTabs(TabStripModel* model,
                                          const base::DictValue& params,
                                          int32_t reply_surface_id,
                                          uint64_t req_id) {
  zan::SplitDragSide side = zan::SplitDragSide::kRight;
  if (const base::Value* side_val = params.Find("side");
      side_val && !side_val->is_none()) {
    if (!side_val->is_string()) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_side"));
      return;
    }
    const auto parsed = zan::ParseSplitDragSide(side_val->GetString());
    if (!parsed) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_side"));
      return;
    }
    side = *parsed;
  }

  const auto source_id = params.FindInt("sourceId");
  const auto target_id = params.FindInt("targetId");
  if (!source_id || !target_id) {
    Reply(reply_surface_id, req_id, false, base::Value("tab_not_found"));
    return;
  }

  const std::string pid = GetActiveProfileId();
  const zan::SplitDragTabState source_state =
      ReadSplitDragTabState(model, pid, *source_id);
  const zan::SplitDragTabState target_state =
      ReadSplitDragTabState(model, pid, *target_id);
  const zan::SplitDragPairPlan plan =
      zan::PlanSplitDragPair(source_state, target_state, side);
  if (plan.action == zan::SplitDragPairAction::kReject) {
    if (plan.show_limit_toast) {
      ShowToastIfActive(FormatSplitLimitToast());
    }
    Reply(reply_surface_id, req_id, false, base::Value(plan.error));
    return;
  }
  if (plan.action == zan::SplitDragPairAction::kNoOp) {
    Reply(reply_surface_id, req_id, true, base::Value(true));
    return;
  }

  if (plan.action == zan::SplitDragPairAction::kPair) {
    if (plan.align_placement) {
      BrowserWindowInterface* active = GetActiveBrowser();
      Profile* prof = active ? active->GetProfile() : nullptr;
      if (std::string err; !ProfileStoreWritable(prof, pid, &err)) {
        Reply(reply_surface_id, req_id, false, base::Value(err));
        return;
      }
    }
    if (!plan.target_folder_id.empty()) {
      content::WebContents* src_wc = model->GetWebContentsAt(source_state.index);
      const std::string src_url =
          src_wc ? src_wc->GetVisibleURL().spec() : std::string();
      if (IsBlankOrInternalNewTab(src_url)) {
        Reply(reply_surface_id, req_id, false, base::Value("invalid_url"));
        return;
      }
    }
  }

  auto weak = weak_factory_.GetWeakPtr();
  ZanTabBatchStripWatch strip(model);
  auto alive = [&]() -> bool {
    if (!weak || strip.gone) {
      return false;
    }
    BrowserWindowInterface* now = GetActiveBrowser();
    return now && now->GetTabStripModel() == model;
  };

  ZanSnapshotBatchGuard guard(weak);
  if (plan.action == zan::SplitDragPairAction::kSwap) {
    if (const auto src_idx = FindTabIndexById(model, *source_id)) {
      if (const auto split = model->GetSplitForTab(*src_idx);
          split.has_value()) {
        model->ReverseTabsInSplit(*split);
        if (!weak) {
          return;
        }
      }
    }
    guard.RequestForcePush();
    guard.Finish();
    if (!weak) {
      return;
    }
    Reply(reply_surface_id, req_id, true, base::Value(true));
    return;
  }

  content::WebContents* pre_active_wc = model->GetActiveWebContents();
  const int pre_active_tab_id =
      pre_active_wc ? sessions::SessionTabHelper::IdForTab(pre_active_wc).id()
                    : -1;
  const std::string pre_active_space_id = active_space_id_;
  int pre_left_tab_id = -1;
  int pre_right_tab_id = -1;
  if (source_state.index >= 0 && source_state.index < model->count()) {
    if (source_state.index > 0 &&
        model->IsTabPinned(source_state.index - 1) == source_state.pinned) {
      if (content::WebContents* lwc =
              model->GetWebContentsAt(source_state.index - 1);
          lwc && !IsEmptyPlaceholderTab(lwc)) {
        pre_left_tab_id = sessions::SessionTabHelper::IdForTab(lwc).id();
      }
    }
    if (source_state.index + 1 < model->count() &&
        model->IsTabPinned(source_state.index + 1) == source_state.pinned) {
      if (content::WebContents* rwc =
              model->GetWebContentsAt(source_state.index + 1);
          rwc && !IsEmptyPlaceholderTab(rwc)) {
        pre_right_tab_id = sessions::SessionTabHelper::IdForTab(rwc).id();
      }
    }
  }

  if (plan.align_pinned) {
    if (const auto src_idx = FindTabIndexById(model, *source_id)) {
      model->SetTabPinned(*src_idx, plan.target_pinned);
      if (!weak) {
        return;
      }
      if (!alive()) {
        guard.Finish();
        if (!weak) {
          return;
        }
        Reply(reply_surface_id, req_id, false, base::Value("cannot_split"));
        return;
      }
    }
  }

  if (plan.align_placement) {
    if (const auto src_idx = FindTabIndexById(model, *source_id)) {
      if (content::WebContents* src_wc = model->GetWebContentsAt(*src_idx)) {
        PlaceTabInFolder(pid, *source_id, src_wc, plan.target_space_id,
                         plan.target_folder_id);
        if (!weak) {
          return;
        }
        if (!alive()) {
          guard.Finish();
          if (!weak) {
            return;
          }
          Reply(reply_surface_id, req_id, false, base::Value("cannot_split"));
          return;
        }
      }
    }
  }

  const auto src_idx = FindTabIndexById(model, *source_id);
  const auto tgt_idx = FindTabIndexById(model, *target_id);
  if (!src_idx || !tgt_idx || *src_idx == *tgt_idx ||
      !model->GetWebContentsAt(*src_idx) ||
      !model->GetWebContentsAt(*tgt_idx) ||
      IsEmptyPlaceholderTab(model->GetWebContentsAt(*src_idx)) ||
      IsEmptyPlaceholderTab(model->GetWebContentsAt(*tgt_idx)) ||
      model->GetSplitForTab(*src_idx).has_value() ||
      model->GetSplitForTab(*tgt_idx).has_value()) {
    guard.Finish();
    if (!weak) {
      return;
    }
    Reply(reply_surface_id, req_id, false, base::Value("cannot_split"));
    return;
  }

  model->AddToNewSplit({*tgt_idx, *src_idx}, split_tabs::SplitTabVisualData(),
                       split_tabs::SplitTabCreatedSource::kDragAndDropTab);
  if (!weak) {
    return;
  }
  if (!alive()) {
    guard.RequestForcePush();
    guard.Finish();
    if (!weak) {
      return;
    }
    Reply(reply_surface_id, req_id, true, base::Value(true));
    return;
  }

  const auto src_after = FindTabIndexById(model, *source_id);
  const auto tgt_after = FindTabIndexById(model, *target_id);
  std::string created_split_id;
  if (src_after && tgt_after) {
    const auto split = model->GetSplitForTab(*src_after);
    if (split.has_value() && model->GetSplitForTab(*tgt_after) == split) {
      created_split_id = split->ToString();
      if (zan::NeedsReverseSplitOrder(*src_after, *tgt_after, side)) {
        model->ReverseTabsInSplit(*split);
        if (!weak) {
          return;
        }
        if (!alive()) {
          guard.RequestForcePush();
          guard.Finish();
          if (!weak) {
            return;
          }
          Reply(reply_surface_id, req_id, true, base::Value(true));
          return;
        }
      }
    }
  }

  if (!created_split_id.empty()) {
    zan::TabUndoEntry undo_entry;
    undo_entry.kind = zan::TabUndoOpKind::kPairSplit;
    undo_entry.pair_split.source_tab_id = *source_id;
    undo_entry.pair_split.target_tab_id = *target_id;
    undo_entry.pair_split.split_id = std::move(created_split_id);
    undo_entry.pair_split.source_prev_index = source_state.index;
    undo_entry.pair_split.source_prev_left_tab_id = pre_left_tab_id;
    undo_entry.pair_split.source_prev_right_tab_id = pre_right_tab_id;
    undo_entry.pair_split.source_prev_pinned = source_state.pinned;
    undo_entry.pair_split.source_prev_folder_id = source_state.folder_id;
    undo_entry.pair_split.source_prev_space_id = source_state.space_id;
    undo_entry.pair_split.prev_active_tab_id = pre_active_tab_id;
    undo_entry.pair_split.prev_active_space_id = pre_active_space_id;
    tab_undo_stack_.Push(pid, std::move(undo_entry));
  }

  content::WebContents* shown = model->GetActiveWebContents();
  const int shown_id =
      shown ? sessions::SessionTabHelper::IdForTab(shown).id() : -1;
  if (shown_id != *source_id && shown_id != *target_id) {
    if (const auto src_act = FindTabIndexById(model, *source_id)) {
      model->ActivateTabAt(*src_act);
      if (!weak) {
        return;
      }
    }
  }

  if (alive() && !plan.target_space_id.empty() &&
      active_space_id_ != plan.target_space_id) {
    std::set<std::string> profile_spaces;
    (void)EffectiveSpaceId(&profile_spaces);
    content::WebContents* now_shown = model->GetActiveWebContents();
    const int now_shown_id =
        now_shown ? sessions::SessionTabHelper::IdForTab(now_shown).id() : -1;
    if ((now_shown_id == *source_id || now_shown_id == *target_id) &&
        profile_spaces.contains(plan.target_space_id)) {
      active_space_id_ = plan.target_space_id;
      SaveWindowSpace(GetActiveBrowser(), active_space_id_);
    }
  }

  guard.RequestForcePush();
  guard.Finish();
  if (!weak) {
    return;
  }
  Reply(reply_surface_id, req_id, true, base::Value(true));
}

bool ZanInvarSidebar::HandleUndoTabOperationShortcut() {
  BrowserWindowInterface* active_browser = GetActiveBrowser();
  TabStripModel* model =
      active_browser ? active_browser->GetTabStripModel() : nullptr;
  if (!model) {
    return false;
  }
  const std::string pid = GetActiveProfileId();
  if (pid.empty()) {
    return false;
  }

  std::set<std::string> profile_spaces;
  (void)EffectiveSpaceId(&profile_spaces);

  auto folder_exists = [&](const std::string& folder_id) -> bool {
    if (folder_id.empty()) {
      return true;
    }
    if (cached_favorites_profile_id_ != pid) {
      return false;
    }
    for (const base::Value& fitem : cached_folders_) {
      if (const base::DictValue* fd = fitem.GetIfDict()) {
        const std::string* fid = fd->FindString("id");
        if (fid && *fid == folder_id) {
          return true;
        }
      }
    }
    return false;
  };

  while (auto entry = tab_undo_stack_.Pop(pid)) {
    if (entry->kind == zan::TabUndoOpKind::kDeleteSpace) {
      if (UndoDeleteSpace(pid, std::move(entry->delete_space))) {
        return true;
      }
      continue;
    }
    if (entry->kind == zan::TabUndoOpKind::kSpaceIntoFolder) {
      if (UndoSpaceIntoFolder(pid, std::move(entry->space_into_folder))) {
        return true;
      }
      continue;
    }
    if (entry->kind == zan::TabUndoOpKind::kCloseTab) {
      if (UndoCloseTab(pid, std::move(entry->close_tab))) {
        return true;
      }
      continue;
    }
    if (entry->kind == zan::TabUndoOpKind::kDeleteFolder) {
      if (UndoDeleteFolder(pid, std::move(entry->delete_folder))) {
        return true;
      }
      continue;
    }
    if (entry->kind != zan::TabUndoOpKind::kPairSplit) {
      continue;
    }
    const zan::PairSplitUndoRecord& rec = entry->pair_split;
    zan::UndoPairSplitLiveState live;
    live.source = ReadSplitDragTabState(model, pid, rec.source_tab_id);
    live.target = ReadSplitDragTabState(model, pid, rec.target_tab_id);
    live.prev_active_exists =
        rec.prev_active_tab_id > 0 &&
        FindTabIndexById(model, rec.prev_active_tab_id).has_value();
    live.prev_source_folder_exists = folder_exists(rec.source_prev_folder_id);
    live.prev_source_space_exists =
        rec.source_prev_space_id.empty() ||
        profile_spaces.contains(rec.source_prev_space_id);
    live.prev_active_space_exists =
        rec.prev_active_space_id.empty() ||
        profile_spaces.contains(rec.prev_active_space_id);
    live.current_active_space_id = active_space_id_;

    const zan::UndoPairSplitPlan plan = zan::PlanUndoPairSplit(rec, live);
    if (plan.decision == zan::UndoPairSplitDecision::kDiscard) {
      continue;
    }

    auto weak = weak_factory_.GetWeakPtr();
    ZanTabBatchStripWatch strip(model);
    auto alive = [&]() -> bool {
      if (!weak || strip.gone) {
        return false;
      }
      BrowserWindowInterface* now = GetActiveBrowser();
      return now && now->GetTabStripModel() == model;
    };

    ZanSnapshotBatchGuard guard(weak);
    if (plan.remove_split) {
      if (const auto idx = FindTabIndexById(model, rec.source_tab_id)) {
        if (const auto split = model->GetSplitForTab(*idx); split.has_value()) {
          model->RemoveSplit(*split);
          if (!weak) {
            return true;
          }
          if (!alive()) {
            guard.RequestForcePush();
            guard.Finish();
            return true;
          }
        }
      }
    }

    if (plan.restore_pinned) {
      if (const auto idx = FindTabIndexById(model, rec.source_tab_id)) {
        if (model->IsTabPinned(*idx) != plan.target_pinned) {
          model->SetTabPinned(*idx, plan.target_pinned);
          if (!weak) {
            return true;
          }
          if (!alive()) {
            guard.RequestForcePush();
            guard.Finish();
            return true;
          }
        }
      }
    }

    if (plan.restore_placement) {
      if (const auto idx = FindTabIndexById(model, rec.source_tab_id)) {
        if (content::WebContents* wc = model->GetWebContentsAt(*idx)) {
          PlaceTabInFolder(pid, rec.source_tab_id, wc, plan.target_space_id,
                           plan.target_folder_id);
          if (!weak) {
            return true;
          }
          if (!alive()) {
            guard.RequestForcePush();
            guard.Finish();
            return true;
          }
        }
      }
    }

    if (plan.move_source) {
      if (const auto idx = FindTabIndexById(model, rec.source_tab_id)) {
        const std::optional<int> left_idx =
            rec.source_prev_left_tab_id > 0
                ? FindTabIndexById(model, rec.source_prev_left_tab_id)
                : std::nullopt;
        const std::optional<int> right_idx =
            rec.source_prev_right_tab_id > 0
                ? FindTabIndexById(model, rec.source_prev_right_tab_id)
                : std::nullopt;
        const auto target_idx = zan::ComputeAnchoredUndoMoveIndex(
            *idx, plan.target_index, left_idx, right_idx,
            model->IsTabPinned(*idx), model->IndexOfFirstNonPinnedTab(),
            model->count());
        if (target_idx && *target_idx != *idx) {
          model->MoveWebContentsAt(*idx, *target_idx, false);
          if (!weak) {
            return true;
          }
          if (!alive()) {
            guard.RequestForcePush();
            guard.Finish();
            return true;
          }
        }
      }
    }

    if (plan.restore_active_tab) {
      if (const auto act_idx =
              FindTabIndexById(model, plan.target_active_tab_id)) {
        model->ActivateTabAt(*act_idx);
        if (!weak) {
          return true;
        }
      }
    }

    if (alive() && plan.restore_active_space &&
        !plan.target_active_space_id.empty()) {
      active_space_id_ = plan.target_active_space_id;
      SaveWindowSpace(GetActiveBrowser(), active_space_id_);
    }

    guard.RequestForcePush();
    guard.Finish();
    return true;
  }

  return false;
}

void ZanInvarSidebar::HandleUnsplitTab(TabStripModel* model,
                                       const base::DictValue& params,
                                       int32_t reply_surface_id,
                                       uint64_t req_id) {
  const auto tab_id = params.FindInt("id");
  if (!tab_id) {
    Reply(reply_surface_id, req_id, false, base::Value("invalid_move"));
    return;
  }

  std::optional<bool> desired_pinned;
  if (const base::Value* pinned_val = params.Find("pinned");
      pinned_val && !pinned_val->is_none()) {
    if (!pinned_val->is_bool()) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_move"));
      return;
    }
    desired_pinned = pinned_val->GetBool();
  }

  std::optional<std::string> desired_folder_id;
  if (const base::Value* folder_val = params.Find("folderId");
      folder_val && !folder_val->is_none()) {
    if (!folder_val->is_string()) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_move"));
      return;
    }
    desired_folder_id = folder_val->GetString();
  }

  std::optional<std::string> desired_space_id;
  if (const base::Value* space_val = params.Find("spaceId");
      space_val && !space_val->is_none()) {
    if (!space_val->is_string()) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_move"));
      return;
    }
    desired_space_id = space_val->GetString();
  }

  const std::string pid = GetActiveProfileId();
  if (std::string err = ResolveTabPlace(desired_folder_id, desired_space_id);
      !err.empty()) {
    Reply(reply_surface_id, req_id, false, base::Value(std::move(err)));
    return;
  }

  std::optional<int> before_id;
  std::optional<int> to_index;
  bool has_move_target = false;
  bool has_valid_before_id = false;
  bool before_id_is_self = false;
  bool has_valid_to_index = false;
  if (const base::Value* before_val = params.Find("beforeId");
      before_val && !before_val->is_none()) {
    has_move_target = true;
    if (before_val->is_int()) {
      before_id = before_val->GetInt();
      if (FindTabIndexById(model, *before_id).has_value()) {
        has_valid_before_id = true;
        before_id_is_self = (*before_id == *tab_id);
      }
    }
  } else if (const base::Value* to_val = params.Find("toIndex");
             to_val && !to_val->is_none()) {
    has_move_target = true;
    if (to_val->is_int()) {
      const int ti = to_val->GetInt();
      if (ti >= 0) {
        to_index = (std::min)(ti, model->count() - 1);
        has_valid_to_index = true;
      }
    }
  }

  zan::SplitDragUnsplitInput in;
  in.tab = ReadSplitDragTabState(model, pid, *tab_id);
  in.unsplit_requested = true;
  in.desired_pinned = desired_pinned;
  in.desired_folder_id = desired_folder_id;
  in.desired_space_id = desired_space_id;
  in.has_move_target = has_move_target;
  in.has_valid_before_id = has_valid_before_id;
  in.before_id_is_self = before_id_is_self;
  in.has_valid_to_index = has_valid_to_index;

  const zan::SplitDragUnsplitPlan plan = zan::PlanSplitDragUnsplit(in);
  if (!plan.valid) {
    Reply(reply_surface_id, req_id, false, base::Value(plan.error));
    return;
  }

  if (plan.update_placement) {
    BrowserWindowInterface* active = GetActiveBrowser();
    Profile* prof = active ? active->GetProfile() : nullptr;
    if (std::string err; !ProfileStoreWritable(prof, pid, &err)) {
      Reply(reply_surface_id, req_id, false, base::Value(err));
      return;
    }
  }
  if (desired_folder_id && !desired_folder_id->empty()) {
    content::WebContents* wc = model->GetWebContentsAt(in.tab.index);
    const std::string url = wc ? wc->GetVisibleURL().spec() : std::string();
    if (IsBlankOrInternalNewTab(url)) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_url"));
      return;
    }
  }

  auto weak = weak_factory_.GetWeakPtr();
  ZanTabBatchStripWatch strip(model);
  auto alive = [&]() -> bool {
    if (!weak || strip.gone) {
      return false;
    }
    BrowserWindowInterface* now = GetActiveBrowser();
    return now && now->GetTabStripModel() == model;
  };

  ZanSnapshotBatchGuard guard(weak);
  if (plan.remove_split) {
    if (const auto idx = FindTabIndexById(model, *tab_id)) {
      if (const auto split = model->GetSplitForTab(*idx); split.has_value()) {
        model->RemoveSplit(*split);
        if (!weak) {
          return;
        }
        if (!alive()) {
          guard.Finish();
          if (!weak) {
            return;
          }
          Reply(reply_surface_id, req_id, false, base::Value("invalid_move"));
          return;
        }
      }
    }
  }

  if (plan.update_pinned) {
    if (const auto idx = FindTabIndexById(model, *tab_id)) {
      if (model->IsTabPinned(*idx) != plan.target_pinned) {
        model->SetTabPinned(*idx, plan.target_pinned);
        if (!weak) {
          return;
        }
        if (!alive()) {
          guard.Finish();
          if (!weak) {
            return;
          }
          Reply(reply_surface_id, req_id, false, base::Value("invalid_move"));
          return;
        }
      }
    }
  }

  if (plan.update_placement) {
    if (const auto idx = FindTabIndexById(model, *tab_id)) {
      if (content::WebContents* wc = model->GetWebContentsAt(*idx)) {
        PlaceTabInFolder(pid, *tab_id, wc, plan.target_space_id,
                         plan.target_folder_id);
        if (!weak) {
          return;
        }
        if (!alive()) {
          guard.Finish();
          if (!weak) {
            return;
          }
          Reply(reply_surface_id, req_id, false, base::Value("invalid_move"));
          return;
        }
      }
    }
  }

  if (plan.move_tab) {
    const auto idx = FindTabIndexById(model, *tab_id);
    const auto before_idx =
        before_id ? FindTabIndexById(model, *before_id) : std::nullopt;
    if (idx) {
      const auto target_idx = zan::ComputeClampedMoveIndex(
          *idx, before_idx, to_index, model->IsTabPinned(*idx),
          model->IndexOfFirstNonPinnedTab(), model->count());
      if (target_idx && *target_idx != *idx) {
        model->MoveWebContentsAt(*idx, *target_idx, false);
        if (!weak) {
          return;
        }
      }
    }
  }

  guard.RequestForcePush();
  guard.Finish();
  if (!weak) {
    return;
  }
  Reply(reply_surface_id, req_id, true, base::Value(true));
}

void ZanInvarSidebar::CloseTabForUser(TabStripModel* model, int index) {
  model->CloseWebContentsAt(index,
                            TabCloseTypes::CLOSE_USER_GESTURE |
                                TabCloseTypes::CLOSE_CREATE_HISTORICAL_TAB);
}

void ZanInvarSidebar::PlaceTabInFolder(const std::string& pid,
                                       int tab_id,
                                       content::WebContents* wc,
                                       const std::string& space_id,
                                       const std::string& folder_id) {
  auto& placement = tab_placements_by_profile_[pid][tab_id];
  if (placement.space_id != space_id || placement.folder_id != folder_id) {
    ++placement.loc_edit_gen;
  }
  placement.space_id = space_id;
  placement.folder_id = folder_id;
  SaveSessionTab(wc);
  PushSnapshot();
}

bool ZanInvarSidebar::ProfileStoreWritable(Profile* prof,
                                           const std::string& pid,
                                           std::string* err) const {
  if (!prof || prof->IsOffTheRecord() || prof->IsGuestSession() ||
      !ZanSharedStore::IsSafeProfileId(pid) || !ZanSharedStore::GetInstance()) {
    *err = "profile_store_unavailable";
    return false;
  }
  // Not while a state file cannot be read (e.g. corrupt global.json) or the
  // gate is still to be answered: an action then would go over what may yet be
  // recovered.
  if (!GlobalProfileMigrationGate().IsWritable(pid)) {
    *err = "profile_not_ready";
    return false;
  }
  return true;
}

std::string ZanInvarSidebar::EffectiveSpaceId(
    std::set<std::string>* profile_spaces) const {
  // (zan_effective_space_id, over the Spaces BuildSnapshot tells)
  const std::string pid = GetActiveProfileId();
  std::string first_of_profile;
  std::string first_any;
  for (const base::Value& item : cached_spaces_) {
    const base::DictValue* sp = item.GetIfDict();
    const std::string* sid = sp ? sp->FindString("id") : nullptr;
    if (!sid) {
      continue;
    }
    if (first_any.empty()) {
      first_any = *sid;
    }
    const std::string owner = EffectiveSpaceProfileId(*sp);
    if (pid.empty() || owner.empty() || owner == pid) {
      if (profile_spaces) {
        profile_spaces->insert(*sid);
      }
      if (first_of_profile.empty()) {
        first_of_profile = *sid;
      }
    }
  }
  return !active_space_id_.empty()   ? active_space_id_
         : !first_of_profile.empty() ? first_of_profile
         : !first_any.empty()        ? first_any
                                     : std::string("default");
}

zan::TabBatchView ZanInvarSidebar::BuildTabBatchView(
    TabStripModel* model) const {
  // (what BuildSnapshot tells the sidebar, read the way model.pion reads it)
  zan::TabBatchView v;
  v.window_id = window_id_;
  v.profile_id = GetActiveProfileId();
  v.space_id = EffectiveSpaceId(&v.profile_spaces);
  const auto placements = tab_placements_by_profile_.find(v.profile_id);
  const int active_index = model->active_index();
  for (int i = 0; i < model->count(); ++i) {
    content::WebContents* wc = model->GetWebContentsAt(i);
    if (!wc || IsEmptyPlaceholderTab(wc)) {
      continue;
    }
    zan::TabBatchTab t;
    t.id = sessions::SessionTabHelper::IdForTab(wc).id();
    if (i == active_index) {
      v.active_id = t.id;
    }
    t.space_id = active_space_id_;
    if (placements != tab_placements_by_profile_.end()) {
      if (auto pit = placements->second.find(t.id);
          pit != placements->second.end()) {
        if (!pit->second.essential_id.empty()) {
          continue;
        }
        t.space_id = pit->second.space_id;
        t.folder_id = pit->second.folder_id;
      }
    }
    if (const auto split = model->GetSplitForTab(i); split.has_value()) {
      t.split_id = split->ToString();
    }
    t.pinned = model->IsTabPinned(i);
    t.muted = EffectiveDrmTabMuted(wc);
    const std::string url = EffectiveDrmTabUrl(wc);
    t.copyable = ShouldCopyTabUrl(url);
    t.refused_by_folder = IsBlankOrInternalNewTab(url);
    t.archive_pending = pending_archives_.contains(t.id);
    v.tabs.push_back(std::move(t));
  }
  if (cached_favorites_profile_id_ == v.profile_id) {
    for (const base::Value& item : cached_folders_) {
      const base::DictValue* f = item.GetIfDict();
      const std::string* id = f ? f->FindString("id") : nullptr;
      if (!id || id->empty()) {
        continue;
      }
      const std::string* sp = f->FindString("spaceId");
      const std::string* par = f->FindString("parentId");
      v.folders.push_back({*id, sp ? *sp : std::string(),
                           f->FindBool("collapsed").value_or(false),
                           par ? *par : std::string()});
    }
  }
  return v;
}

void ZanInvarSidebar::HandleTabBatch(TabStripModel* model,
                                     const base::DictValue& params,
                                     int32_t reply_surface_id,
                                     uint64_t req_id) {
  const std::string* op_name = params.FindString("op");
  const std::optional<zan::TabBatchOp> op =
      op_name ? zan::ParseTabBatchOp(*op_name) : std::nullopt;
  const base::ListValue* raw_ids = params.FindList("ids");
  const std::string* window = params.FindString("window");
  const std::string* profile = params.FindString("profile");
  const std::string* space = params.FindString("space");
  const std::string* folder = params.FindString("folderId");
  const std::string* to_space = params.FindString("toSpace");
  if (!op || !raw_ids || !window || !profile || !space ||
      (*op == zan::TabBatchOp::kFolder && !folder) ||
      (*op == zan::TabBatchOp::kSpace && !to_space)) {
    Reply(reply_surface_id, req_id, false, base::Value("batch_invalid"));
    return;
  }
  zan::TabBatchRequest req;
  req.op = *op;
  req.window_id = *window;
  req.profile_id = *profile;
  req.space_id = *space;
  req.folder_id = folder ? *folder : std::string();
  req.to_space = to_space ? *to_space : std::string();
  for (const base::Value& item : *raw_ids) {
    if (!item.is_int()) {
      Reply(reply_surface_id, req_id, false, base::Value("batch_invalid"));
      return;
    }
    req.ids.push_back(item.GetInt());
  }
  BrowserWindowInterface* active = GetActiveBrowser();
  Profile* prof = active ? active->GetProfile() : nullptr;
  const std::string pid = ProfileIdFor(prof);
  if (std::string err; (*op == zan::TabBatchOp::kFolder ||
                        *op == zan::TabBatchOp::kSpace) &&
                       !ProfileStoreWritable(prof, pid, &err)) {
    Reply(reply_surface_id, req_id, false, base::Value(err));
    return;
  }
  // The whole target, once: any tab short and nothing is done.
  const zan::TabBatchView view = BuildTabBatchView(model);
  std::string why;
  const std::optional<std::vector<int>> verified =
      zan::VerifyTabBatch(req, view, &why);
  if (!verified) {
    Reply(reply_surface_id, req_id, false, base::Value(why));
    return;
  }
  const std::vector<int> plan = zan::PlanTabBatch(req, view, *verified);
  // Each step is the single action's own; what they push is held and pushed
  // once at the end. A step can run observers that close or move tabs, switch
  // the window's strip, Profile or Space, or close the window and this sidebar
  // with it. So each id is found again (one gone is skipped), and the batch
  // stops, as far as it got, once the strip it was checked on is gone or no
  // longer the window's, or the window shows another Profile or Space; a
  // sidebar gone does nothing more at all, not even reply. A close the page
  // asks about (beforeunload) is left with the person: it is `waiting`, not
  // done, and its removal, when they agree, pushes as any removal does.
  // Reply: {total, done, waiting, stopped: "" | "strip" | "space"}.
  auto weak = weak_factory_.GetWeakPtr();
  ZanTabBatchStripWatch strip(model);
  const zan::SnapshotCounters before = snapshot_counters_;
  int done = 0;
  int waiting = 0;
  std::string stopped;
  auto stands = [&]() -> bool {
    BrowserWindowInterface* now = GetActiveBrowser();
    if (strip.gone || !now || now->GetTabStripModel() != model) {
      stopped = "strip";
      return false;
    }
    if (GetActiveProfileId() != req.profile_id ||
        EffectiveSpaceId(nullptr) != req.space_id) {
      stopped = "space";
      return false;
    }
    return true;
  };
  snapshot_batch_.Begin();
  // Two tabs side by side, as Chromium makes a split of two: the first in the
  // sidebar's order is the pivot, the second moves beside it and takes its
  // pinned state (checked equal). Then the split is shown, as Zen shows it: the
  // tab shown keeps the focus when it is one of the two, else the first is.
  if (req.op == zan::TabBatchOp::kSplit) {
    const std::optional<int> a = FindTabIndexById(model, plan[0]);
    const std::optional<int> b = FindTabIndexById(model, plan[1]);
    if (a && b && !model->GetSplitForTab(*a) && !model->GetSplitForTab(*b)) {
      model->AddToNewSplit({*a, *b}, split_tabs::SplitTabVisualData(),
                           split_tabs::SplitTabCreatedSource::kTabContextMenu);
      if (!weak) {
        return;
      }
      done = 2;
      // (what the split set off may have closed the window or switched its
      // strip, Profile or Space: nothing of the strip is read unless it stands)
      if (stands()) {
        content::WebContents* shown = model->GetActiveWebContents();
        const int shown_id =
            shown ? sessions::SessionTabHelper::IdForTab(shown).id() : -1;
        if (shown_id != plan[0] && shown_id != plan[1]) {
          if (const std::optional<int> first =
                  FindTabIndexById(model, plan[0])) {
            model->ActivateTabAt(*first);
            if (!weak) {
              return;
            }
          }
        }
      }
    }
  } else {
    const bool batched_close_undo = (req.op == zan::TabBatchOp::kClose);
    if (batched_close_undo) {
      BeginCloseTabUndoBatch(pid, /*is_redo=*/false);
    }
    for (int tab_id : plan) {
      if (!weak) {
        return;
      }
      if (!stands()) {
        break;
      }
      const std::optional<int> idx = FindTabIndexById(model, tab_id);
      if (!idx) {
        continue;
      }
      switch (req.op) {
        case zan::TabBatchOp::kClose:
          CloseTabForUser(model, *idx);
          if (!weak) {
            return;
          }
          if (!strip.gone && FindTabIndexById(model, tab_id)) {
            ++waiting;
            continue;
          }
          break;
        case zan::TabBatchOp::kPin:
        case zan::TabBatchOp::kUnpin:
          model->SetTabPinned(*idx, req.op == zan::TabBatchOp::kPin);
          if (const auto updated_idx = FindTabIndexById(model, tab_id)) {
            SyncPinnedUrlForTab(model, *updated_idx);
          }
          break;
        case zan::TabBatchOp::kMute:
        case zan::TabBatchOp::kUnmute:
          ApplyUserDrmTabMuted(model->GetWebContentsAt(*idx),
                               req.op == zan::TabBatchOp::kMute);
          break;
        case zan::TabBatchOp::kFolder:
          PlaceTabInFolder(pid, tab_id, model->GetWebContentsAt(*idx),
                           req.space_id, req.folder_id);
          if (!req.folder_id.empty() && !model->IsTabPinned(*idx)) {
            model->SetTabPinned(*idx, true);
            if (!weak) {
              return;
            }
            if (!strip.gone) {
              if (const auto updated_idx = FindTabIndexById(model, tab_id)) {
                SyncPinnedUrlForTab(model, *updated_idx);
              }
            }
          }
          break;
        case zan::TabBatchOp::kSpace:
          // (out of its folder, which is this Space's; pinned stays pinned)
          PlaceTabInFolder(pid, tab_id, model->GetWebContentsAt(*idx),
                           req.to_space, std::string());
          break;
        case zan::TabBatchOp::kSplit:
          break;
      }
      if (!weak) {
        return;
      }
      ++done;
    }
    if (batched_close_undo && weak) {
      EndCloseTabUndoBatch();
    }
  }
  // The tab shown went with them: the window follows it to that Space (as
  // ActivateTabById does), so it never shows a Space without its own page.
  // Also when the batch stopped after the tab shown had gone (not when the
  // window itself moved to another Space, nor when the strip is gone).
  if (req.op == zan::TabBatchOp::kSpace && stopped != "space" && !strip.gone &&
      GetActiveBrowser() && GetActiveBrowser()->GetTabStripModel() == model) {
    BrowserWindowInterface* now = GetActiveBrowser();
    content::WebContents* shown = model->GetActiveWebContents();
    const int shown_id =
        shown ? sessions::SessionTabHelper::IdForTab(shown).id() : -1;
    const auto placed = tab_placements_by_profile_[pid].find(shown_id);
    if (placed != tab_placements_by_profile_[pid].end() &&
        placed->second.space_id == req.to_space &&
        active_space_id_ != req.to_space) {
      active_space_id_ = req.to_space;
      SaveWindowSpace(now, active_space_id_);
      PushSnapshot();  // (held: pushed once below)
    }
  }
  // The batch ends (always: it closes the hold) with one push of what it
  // changed: the held pushes, and a mute's or unmute's coalesced one (16 ms
  // later otherwise), which the push takes over.
  const bool due = snapshot_batch_.End();
  if (due || snapshot_coalesce_timer_.IsRunning()) {
    PushSnapshot();
    if (!weak) {
      return;
    }
  }
  // (what the batch cost, for a run started with
  // --enable-logging=stderr --vmodule=zan_invar_sidebar=1; silent otherwise)
  VLOG(1) << "zan batchTabs op=" << *op_name << " total=" << plan.size()
          << " done=" << done << " waiting=" << waiting << " stopped="
          << stopped << " builds="
          << snapshot_counters_.builds - before.builds
          << " encodes=" << snapshot_counters_.encodes - before.encodes
          << " pushes=" << snapshot_counters_.pushes - before.pushes
          << " held=" << snapshot_counters_.held - before.held;
  base::DictValue result;
  result.Set("total", static_cast<int>(plan.size()));
  result.Set("done", done);
  result.Set("waiting", waiting);
  result.Set("stopped", stopped);
  Reply(reply_surface_id, req_id, true, base::Value(std::move(result)));
}

// Tab Tear-off (`detachTabToNewWindow`, `moveTabToWindow`).
namespace {

BrowserWindowInterface* FindBrowserForProfileOnHost(
    BrowserWindowInterface* host,
    Profile* profile) {
  if (!host || !profile) {
    return nullptr;
  }
  if (host->GetProfile() == profile) {
    return host;
  }
  if (auto* mgr = ZanWindowGroupManager::GetInstance()) {
    if (ZanWindowGroup* group = mgr->GetGroupForHost(host)) {
      if (BrowserWindowInterface* active_member = group->active_member();
          active_member && active_member->GetProfile() == profile) {
        return active_member;
      }
      for (const auto& [m_prof, m_browser] : group->GetSurvivingMembers()) {
        if (m_prof == profile && m_browser) {
          return m_browser;
        }
      }
    }
  }
  return nullptr;
}

bool ParseTearOffTabIds(const base::DictValue& params,
                        std::vector<int>* out_ids,
                        std::string* err) {
  out_ids->clear();
  if (const base::Value* ids_val = params.Find("ids");
      ids_val && !ids_val->is_none()) {
    const base::ListValue* list = ids_val->GetIfList();
    if (!list) {
      *err = "invalid_ids";
      return false;
    }
    out_ids->reserve(list->size());
    for (const base::Value& item : *list) {
      if (!item.is_int()) {
        *err = "invalid_ids";
        return false;
      }
      out_ids->push_back(item.GetInt());
    }
    return true;
  }
  if (const base::Value* id_val = params.Find("id");
      id_val && !id_val->is_none()) {
    if (!id_val->is_int()) {
      *err = "invalid_ids";
      return false;
    }
    out_ids->push_back(id_val->GetInt());
    return true;
  }
  *err = "no_tabs";
  return false;
}

std::vector<zan::TabTearOffStripTab> BuildStripTabsForTearOff(
    TabStripModel* model) {
  std::vector<zan::TabTearOffStripTab> out;
  if (!model) {
    return out;
  }
  out.reserve(static_cast<size_t>(model->count()));
  for (int i = 0; i < model->count(); ++i) {
    content::WebContents* wc = model->GetWebContentsAt(i);
    zan::TabTearOffStripTab tab;
    tab.index = i;
    tab.id = wc ? sessions::SessionTabHelper::IdForTab(wc).id() : -1;
    tab.is_placeholder = IsEmptyPlaceholderTab(wc);
    tab.pinned = model->IsTabPinned(i);
    if (const auto split = model->GetSplitForTab(i); split.has_value()) {
      tab.split_id = split->ToString();
    }
    out.push_back(std::move(tab));
  }
  return out;
}

base::DictValue MakeTearOffError(const std::string& reason) {
  base::DictValue err;
  err.Set("ok", false);
  err.Set("reason", reason);
  return err;
}

base::DictValue MakeTearOffSuccess(int moved_count,
                                   const std::string& target_window_id) {
  base::DictValue res;
  res.Set("ok", true);
  res.Set("movedCount", moved_count);
  res.Set("targetWindowId", target_window_id);
  return res;
}

bool IsBrowserClosing(BrowserWindowInterface* b) {
  const UnloadController* uc = b ? UnloadController::From(b) : nullptr;
  return uc &&
         (uc->is_attempting_to_close_browser() || uc->is_delete_scheduled());
}

void CloseEmptyTargetWindow(BrowserWindowInterface* b) {
  if (b && b->GetTabStripModel() && b->GetTabStripModel()->empty() &&
      b->GetWindow()) {
    b->GetWindow()->Close();
  }
}

std::vector<split_tabs::SplitTabId> CollectLiveSplitIdsToBreak(
    TabStripModel* model,
    const std::vector<int>& split_break_indices) {
  std::vector<split_tabs::SplitTabId> out;
  out.reserve(split_break_indices.size());
  for (int break_idx : split_break_indices) {
    if (break_idx >= 0 && break_idx < model->count()) {
      if (const auto sid = model->GetSplitForTab(break_idx); sid.has_value()) {
        if (std::find(out.begin(), out.end(), *sid) == out.end()) {
          out.push_back(*sid);
        }
      }
    }
  }
  return out;
}

}  // namespace

void ZanInvarSidebar::HandleDetachTabToNewWindow(TabStripModel* model,
                                                 const base::DictValue& params,
                                                 int32_t reply_surface_id,
                                                 uint64_t req_id) {
  std::vector<int> requested_ids;
  std::string parse_err;
  if (!ParseTearOffTabIds(params, &requested_ids, &parse_err)) {
    Reply(reply_surface_id, req_id, false,
          base::Value(MakeTearOffError(parse_err)));
    return;
  }

  BrowserWindowInterface* src_browser = GetActiveBrowser();
  Profile* src_profile = src_browser ? src_browser->GetProfile() : nullptr;
  if (!src_browser || !src_profile || !model ||
      src_browser->GetTabStripModel() != model) {
    Reply(reply_surface_id, req_id, false,
          base::Value(MakeTearOffError("no_active_browser")));
    return;
  }

  zan::TabTearOffPlanInput input;
  input.target_kind = zan::TabTearOffTargetKind::kNewWindow;
  input.requested_ids = std::move(requested_ids);
  input.strip_tabs = BuildStripTabsForTearOff(model);
  const zan::TabTearOffPlan plan = zan::PlanTabTearOff(input);
  if (!plan.ok) {
    Reply(reply_surface_id, req_id, false,
          base::Value(MakeTearOffError(plan.reason)));
    return;
  }

  if (GetBrowserWindowCreationStatusForProfile(*src_profile) !=
      BrowserWindowInterface::CreationStatus::kOk) {
    Reply(reply_surface_id, req_id, false,
          base::Value(MakeTearOffError("window_creation_blocked")));
    return;
  }

  auto weak = weak_factory_.GetWeakPtr();
  ZanTabBatchStripWatch strip(model);
  auto alive = [&]() -> bool {
    if (!weak || strip.gone) {
      return false;
    }
    BrowserWindowInterface* now = GetActiveBrowser();
    return now == src_browser && now->GetTabStripModel() == model;
  };

  const std::string pid = GetActiveProfileId();
  ZanSnapshotBatchGuard guard(weak);

  // Create the destination window BEFORE mutating/breaking any source splits so
  // a failed CreateBrowserWindow leaves the source window untouched.
  BrowserWindowCreateParams create_params(src_profile,
                                          /*from_user_gesture=*/true);
  PlaceTornOffWindow(params, &create_params);
  BrowserWindowInterface* target = CreateBrowserWindow(std::move(create_params));
  if (!weak) {
    CloseEmptyTargetWindow(target);
    return;
  }
  if (!target || !target->GetTabStripModel()) {
    CloseEmptyTargetWindow(target);
    guard.Finish();
    if (weak) {
      Reply(reply_surface_id, req_id, false,
            base::Value(MakeTearOffError("window_creation_failed")));
    }
    return;
  }
  base::WeakPtr<BrowserWindowInterface> target_browser_weak =
      target->GetWeakPtr();
  if (!alive()) {
    CloseEmptyTargetWindow(target_browser_weak.get());
    guard.Finish();
    if (weak) {
      Reply(reply_surface_id, req_id, false,
            base::Value(MakeTearOffError("strip_changed")));
    }
    return;
  }

  // Re-plan against the live strip after CreateBrowserWindow to compute fresh
  // indices, only-tab guard, and partial splits to break.
  auto replan_live = [&]() -> zan::TabTearOffPlan {
    zan::TabTearOffPlanInput live_in;
    live_in.target_kind = zan::TabTearOffTargetKind::kNewWindow;
    live_in.requested_ids = plan.movable_ids;
    live_in.strip_tabs = BuildStripTabsForTearOff(model);
    return zan::PlanTabTearOff(live_in);
  };

  zan::TabTearOffPlan live_plan = replan_live();
  if (!live_plan.ok) {
    CloseEmptyTargetWindow(target_browser_weak.get());
    guard.Finish();
    if (weak) {
      Reply(reply_surface_id, req_id, false,
            base::Value(MakeTearOffError(live_plan.reason)));
    }
    return;
  }

  for (const auto& sid :
       CollectLiveSplitIdsToBreak(model, live_plan.split_break_indices)) {
    model->RemoveSplit(sid);
    if (!weak) {
      CloseEmptyTargetWindow(target_browser_weak.get());
      return;
    }
    if (!alive() || !target_browser_weak ||
        !target_browser_weak->GetTabStripModel()) {
      CloseEmptyTargetWindow(target_browser_weak.get());
      guard.Finish();
      if (weak) {
        Reply(reply_surface_id, req_id, false,
              base::Value(MakeTearOffError("strip_changed")));
      }
      return;
    }
  }

  zan::TabTearOffPlan final_plan = replan_live();
  if (!final_plan.ok) {
    CloseEmptyTargetWindow(target_browser_weak.get());
    guard.Finish();
    if (weak) {
      Reply(reply_surface_id, req_id, false,
            base::Value(MakeTearOffError(final_plan.reason)));
    }
    return;
  }

  // Resolve primary detached tab's Space (prefer active tab if being detached,
  // else first detached tab) so the new window inherits it instead of resetting
  // to Space 1 on OnSharedStoreRead -> ReconcileActiveSpaceId.
  int primary_tid = final_plan.movable_ids.front();
  if (content::WebContents* active_wc = model->GetActiveWebContents()) {
    const int active_tid = sessions::SessionTabHelper::IdForTab(active_wc).id();
    if (std::find(final_plan.movable_ids.begin(), final_plan.movable_ids.end(),
                  active_tid) != final_plan.movable_ids.end()) {
      primary_tid = active_tid;
    }
  }
  std::string detached_space_id = active_space_id_;

  // Stash normalized cross-window placement: preserve Space (falling back to
  // active_space_id_) and clear folder_id so the new window never inherits a
  // dangling folderId; a Favorite's tab is that Favorite's there too.
  if (!pid.empty()) {
    auto pit = tab_placements_by_profile_.find(pid);
    for (int tid : final_plan.movable_ids) {
      std::string space_id = active_space_id_;
      if (pit != tab_placements_by_profile_.end()) {
        if (auto tit = pit->second.find(tid);
            tit != pit->second.end() && !tit->second.space_id.empty()) {
          space_id = tit->second.space_id;
        }
      }
      if (tid == primary_tid && !space_id.empty()) {
        detached_space_id = space_id;
      }
      HandOffPlacement(pid, tid, space_id);
    }
  }

  const int moved_count = static_cast<int>(final_plan.movable_indices.size());
  chrome::MoveTabsToExistingWindow(src_browser, target_browser_weak.get(),
                                   final_plan.movable_indices);
  if (!weak) {
    return;
  }

  if (!pid.empty()) {
    if (auto pit = tab_placements_by_profile_.find(pid);
        pit != tab_placements_by_profile_.end()) {
      for (int tid : final_plan.movable_ids) {
        pit->second.erase(tid);
      }
    }
  }

  std::string target_window_id;
  if (target_browser_weak) {
    if (target_browser_weak->GetWindow()) {
      target_browser_weak->GetWindow()->Show();
      target_browser_weak->GetWindow()->Activate();
      if (!weak) {
        return;
      }
    }
    if (target_browser_weak) {
      if (ZanInvarSidebar* target_sb =
              FindSidebarForBrowser(target_browser_weak.get())) {
        target_window_id = target_sb->window_id();
        if (target_sb->active_space_id_.empty() && !detached_space_id.empty()) {
          target_sb->active_space_id_ = detached_space_id;
          SaveWindowSpace(target_browser_weak.get(),
                          target_sb->active_space_id_);
        }
        target_sb->PushSnapshot();
        if (!weak) {
          return;
        }
      }
    }
  }

  guard.RequestForcePush();
  guard.Finish();
  if (!weak) {
    return;
  }
  Reply(reply_surface_id, req_id, true,
        base::Value(MakeTearOffSuccess(moved_count, target_window_id)));
}

void ZanInvarSidebar::HandleMoveTabToWindow(TabStripModel* model,
                                            const base::DictValue& params,
                                            int32_t reply_surface_id,
                                            uint64_t req_id) {
  std::vector<int> requested_ids;
  std::string parse_err;
  if (!ParseTearOffTabIds(params, &requested_ids, &parse_err)) {
    Reply(reply_surface_id, req_id, false,
          base::Value(MakeTearOffError(parse_err)));
    return;
  }

  const std::string* target_wid_ptr = params.FindString("targetWindowId");
  const std::string target_wid =
      target_wid_ptr ? *target_wid_ptr : std::string();

  BrowserWindowInterface* src_browser = GetActiveBrowser();
  Profile* src_profile = src_browser ? src_browser->GetProfile() : nullptr;
  if (!src_browser || !src_profile || !model ||
      src_browser->GetTabStripModel() != model) {
    Reply(reply_surface_id, req_id, false,
          base::Value(MakeTearOffError("no_active_browser")));
    return;
  }

  BrowserWindowInterface* target_host = nullptr;
  ZanInvarSidebar* target_sb = nullptr;
  if (!target_wid.empty()) {
    for (const auto& [host, sb] : LiveSidebarsByHost()) {
      if (sb && sb->window_id() == target_wid) {
        target_host = host;
        target_sb = sb;
        break;
      }
    }
  }

  zan::TabTearOffTargetWindow tw;
  tw.window_id = target_wid;
  if (!target_wid.empty() && target_wid == window_id_) {
    tw.is_self = true;
  }
  if (target_host && target_sb) {
    BrowserWindowInterface* matched_browser =
        FindBrowserForProfileOnHost(target_host, src_profile);
    tw.exists = true;
    tw.is_self = (target_host == browser_ || target_sb == this);
    tw.is_normal =
        (target_host->GetType() == BrowserWindowInterface::TYPE_NORMAL);
    tw.is_member = IsMemberBrowser(target_host);
    tw.is_closing =
        IsBrowserClosing(target_host) || IsBrowserClosing(matched_browser);
    tw.profile_matches = (matched_browser != nullptr);
  }

  zan::TabTearOffPlanInput input;
  input.target_kind = zan::TabTearOffTargetKind::kExistingWindow;
  input.requested_ids = std::move(requested_ids);
  input.strip_tabs = BuildStripTabsForTearOff(model);
  input.target_window = std::move(tw);
  const zan::TabTearOffPlan plan = zan::PlanTabTearOff(input);
  if (!plan.ok) {
    Reply(reply_surface_id, req_id, false,
          base::Value(MakeTearOffError(plan.reason)));
    return;
  }

  auto weak = weak_factory_.GetWeakPtr();
  auto target_sb_weak = target_sb->weak_factory_.GetWeakPtr();
  base::WeakPtr<BrowserWindowInterface> target_host_weak =
      target_host->GetWeakPtr();
  ZanTabBatchStripWatch strip(model);
  auto alive = [&]() -> bool {
    if (!weak || strip.gone) {
      return false;
    }
    BrowserWindowInterface* now = GetActiveBrowser();
    return now == src_browser && now->GetTabStripModel() == model;
  };

  const std::string pid = GetActiveProfileId();
  ZanSnapshotBatchGuard guard(weak);

  // Switch the destination ZanWindowGroup to `src_profile` and verify the
  // target Browser BEFORE executing any destructive RemoveSplit on the source.
  if (auto* mgr = ZanWindowGroupManager::GetInstance()) {
    if (ZanWindowGroup* target_group =
            mgr->GetGroupForHost(target_host_weak.get());
        target_group && target_group->active_profile() != src_profile) {
      if (!target_group->ShowProfile(src_profile, GURL())) {
        guard.Finish();
        if (weak) {
          Reply(reply_surface_id, req_id, false,
                base::Value(MakeTearOffError("target_window_unavailable")));
        }
        return;
      }
      if (!weak) {
        return;
      }
      if (!alive() || !target_sb_weak || !target_host_weak) {
        guard.Finish();
        if (weak) {
          Reply(reply_surface_id, req_id, false,
                base::Value(MakeTearOffError("strip_changed")));
        }
        return;
      }
    }
  }

  BrowserWindowInterface* target_browser = target_sb_weak->GetActiveBrowser();
  if (!target_browser || target_browser == src_browser ||
      target_browser->GetProfile() != src_profile ||
      !target_browser->GetTabStripModel() ||
      IsBrowserClosing(target_host_weak.get()) ||
      IsBrowserClosing(target_browser)) {
    guard.Finish();
    if (weak) {
      const bool closing = IsBrowserClosing(target_host_weak.get()) ||
                           IsBrowserClosing(target_browser);
      Reply(reply_surface_id, req_id, false,
            base::Value(MakeTearOffError(closing ? "target_window_closing"
                                                 : "target_window_unavailable")));
    }
    return;
  }
  base::WeakPtr<BrowserWindowInterface> target_browser_weak =
      target_browser->GetWeakPtr();

  auto replan_live = [&]() -> zan::TabTearOffPlan {
    zan::TabTearOffPlanInput live_in;
    live_in.target_kind = zan::TabTearOffTargetKind::kExistingWindow;
    live_in.requested_ids = plan.movable_ids;
    live_in.strip_tabs = BuildStripTabsForTearOff(model);
    live_in.target_window.window_id = target_wid;
    live_in.target_window.exists = true;
    live_in.target_window.is_normal = true;
    live_in.target_window.profile_matches = true;
    return zan::PlanTabTearOff(live_in);
  };

  zan::TabTearOffPlan live_plan = replan_live();
  if (!live_plan.ok) {
    guard.Finish();
    if (weak) {
      Reply(reply_surface_id, req_id, false,
            base::Value(MakeTearOffError(live_plan.reason)));
    }
    return;
  }

  for (const auto& sid :
       CollectLiveSplitIdsToBreak(model, live_plan.split_break_indices)) {
    model->RemoveSplit(sid);
    if (!weak) {
      return;
    }
    if (!alive() || !target_sb_weak || !target_host_weak ||
        !target_browser_weak || !target_browser_weak->GetTabStripModel() ||
        IsBrowserClosing(target_host_weak.get()) ||
        IsBrowserClosing(target_browser_weak.get())) {
      guard.Finish();
      if (weak) {
        Reply(reply_surface_id, req_id, false,
              base::Value(MakeTearOffError("strip_changed")));
      }
      return;
    }
  }

  zan::TabTearOffPlan final_plan = replan_live();
  if (!final_plan.ok) {
    guard.Finish();
    if (weak) {
      Reply(reply_surface_id, req_id, false,
            base::Value(MakeTearOffError(final_plan.reason)));
    }
    return;
  }

  // Normalize placement into the destination window's active Space with no
  // dangling folderId; a Favorite's tab is that Favorite's there too.
  if (!pid.empty()) {
    const std::string target_space = !target_sb_weak->active_space_id_.empty()
                                         ? target_sb_weak->active_space_id_
                                         : active_space_id_;
    for (int tid : final_plan.movable_ids) {
      HandOffPlacement(pid, tid, target_space);
    }
  }

  const int moved_count = static_cast<int>(final_plan.movable_indices.size());
  chrome::MoveTabsToExistingWindow(src_browser, target_browser_weak.get(),
                                   final_plan.movable_indices);
  if (!weak) {
    return;
  }

  if (!pid.empty()) {
    if (auto pit = tab_placements_by_profile_.find(pid);
        pit != tab_placements_by_profile_.end()) {
      for (int tid : final_plan.movable_ids) {
        pit->second.erase(tid);
      }
    }
  }

  if (target_host_weak && target_host_weak->GetWindow()) {
    target_host_weak->GetWindow()->Show();
    target_host_weak->GetWindow()->Activate();
    if (!weak) {
      return;
    }
  }
  if (target_browser_weak && target_browser_weak.get() != target_host_weak.get() &&
      target_browser_weak->GetWindow()) {
    target_browser_weak->GetWindow()->Show();
    if (!weak) {
      return;
    }
  }

  if (target_sb_weak) {
    target_sb_weak->PushSnapshot();
    if (!weak) {
      return;
    }
  }

  guard.RequestForcePush();
  guard.Finish();
  if (!weak) {
    return;
  }
  Reply(reply_surface_id, req_id, true,
        base::Value(MakeTearOffSuccess(moved_count, target_wid)));
}

}  // namespace zan
