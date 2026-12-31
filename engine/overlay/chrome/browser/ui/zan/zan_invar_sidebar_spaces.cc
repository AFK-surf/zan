#include "chrome/browser/ui/zan/zan_invar_sidebar.h"

#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/uuid.h"
#include "base/values.h"
#include "build/build_config.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_attributes_entry.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/zan/zan_session_placement.h"
#include "chrome/browser/ui/zan/zan_shared_store.h"
#include "chrome/browser/ui/zan/zan_shell_view.h"
#include "chrome/browser/ui/zan/zan_space_theme_policy.h"
#include "chrome/browser/ui/zan/zan_sync_install_controller.h"
#include "chrome/browser/ui/zan/zan_sync_pin_transactions.h"
#include "chrome/browser/ui/zan/zan_tab_undo_policy.h"
#include "chrome/browser/ui/zan/zan_toast_policy.h"
#include "chrome/browser/ui/zan/zan_updater_bridge.h"
#include "chrome/browser/ui/zan/zan_window_group.h"
#include "url/gurl.h"

namespace zan {

bool ZanInvarSidebar::HandleSpaceInvoke(
    const std::string& method,
    const base::DictValue& params,
    BrowserWindowInterface* active_browser,
    int32_t reply_surface_id,
    uint64_t req_id) {
  if (method == "createSpace" || method == "deleteSpace") {
    Profile* host_profile = browser_->GetProfile();
    auto* store = ZanSharedStore::GetInstance();
    if (!host_profile || host_profile->IsOffTheRecord() ||
        host_profile->IsGuestSession() || !store) {
      Reply(reply_surface_id, req_id, false,
            base::Value("global_store_unavailable"));
      return true;
    }
    if (method == "createSpace") {
      const std::string* raw_name = params.FindString("name");
      std::string name = raw_name ? *raw_name : std::string();
      if (std::string err = ValidateSpaceName(name); !err.empty()) {
        Reply(reply_surface_id, req_id, false, base::Value(std::move(err)));
        return true;
      }
      std::string target_pid;
      if (const base::Value* raw_pid = params.Find("profileId");
          raw_pid && !raw_pid->is_none()) {
        if (!raw_pid->is_string()) {
          Reply(reply_surface_id, req_id, false,
                base::Value("invalid_profile_id"));
          return true;
        }
        const std::string& pid_str = raw_pid->GetString();
        if (!pid_str.empty()) {
          if (!ZanSharedStore::IsSafeProfileId(pid_str)) {
            Reply(reply_surface_id, req_id, false,
                  base::Value("invalid_profile_id"));
            return true;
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
      if (std::string err = ValidateSpaceOwnerProfile(target_pid);
          !err.empty()) {
        Reply(reply_surface_id, req_id, false, base::Value(std::move(err)));
        return true;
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
          return true;
        }
        sp.Set("icon", std::move(icon));
      }
      if (const base::Value* raw_theme = params.Find("theme");
          raw_theme && !raw_theme->is_none()) {
        if (std::string err =
                ParseSpaceThemeFields(raw_theme->GetIfDict(), &sp);
            !err.empty()) {
          Reply(reply_surface_id, req_id, false, base::Value(std::move(err)));
          return true;
        }
      }
      std::string new_id = base::Uuid::GenerateRandomV4().AsLowercaseString();
      sp.Set("id", new_id);
      sp.Set("name", name);
      sp.Set("profileId", target_pid);
      store->WriteGlobal(
          MakeStoreUpsertPatch("spaces", std::move(sp)),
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
      return true;
    }
    const std::string* id = params.FindString("id");
    if (!id || id->empty()) {
      Reply(reply_surface_id, req_id, false, base::Value("missing_id"));
      return true;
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
    return true;
  }

  if (method == "moveSpaceIntoFolder") {
    // A Space of the Profile this window shows, turned into a folder of another
    // (ZanSharedStore::MoveSpaceIntoFolder): its tabs stay open, in the folder.
    const std::string* id = params.FindString("id");
    const std::string* to = params.FindString("toSpaceId");
    Profile* active_profile = active_browser->GetProfile();
    const std::string pid = ProfileIdForProfile(active_profile);
    if (std::string err; !ProfileStoreWritable(active_profile, pid, &err)) {
      Reply(reply_surface_id, req_id, false, base::Value(std::move(err)));
      return true;
    }
    std::set<std::string> own_spaces;
    EffectiveSpaceId(&own_spaces);
    if (!id || !to || *id == *to || !own_spaces.contains(*id) ||
        !own_spaces.contains(*to)) {
      Reply(reply_surface_id, req_id, false, base::Value("space_not_found"));
      return true;
    }
    if (HasActivePinWorkInProfile(pid)) {
      Reply(reply_surface_id, req_id, false, base::Value("pin_sync_busy"));
      return true;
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
    return true;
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
      return true;
    }
    std::set<std::string> own_spaces;
    if (!id || EffectiveSpaceId(&own_spaces) != *id ||
        !own_spaces.contains(*id)) {
      Reply(reply_surface_id, req_id, false, base::Value("space_not_shown"));
      return true;
    }
    if (!to || !ZanSharedStore::IsSafeProfileId(*to)) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_profile_id"));
      return true;
    }
    const std::string source_pid = ProfileIdForProfile(active_profile);
    std::string err;
    if (ProfileStoreWritable(active_profile, source_pid, &err)) {
      err = ValidateSpaceOwnerProfile(*to);
    }
    if (err.empty() && HasActivePinWorkInProfile(source_pid)) {
      err = "pin_sync_busy";
    }
    if (!err.empty()) {
      Reply(reply_surface_id, req_id, false, base::Value(std::move(err)));
      return true;
    }
    // (loaded first: a Profile that will not load is given nothing)
    ProfileManager* pm = g_browser_process->profile_manager();
    pm->LoadProfileByPath(
        FindProfileAttributesById(pm, *to)->GetPath(), /*incognito=*/false,
        base::BindOnce(
            [](base::WeakPtr<ZanInvarSidebar> self, int32_t sid, uint64_t gen,
               uint64_t rid, std::string source_pid, std::string space_id,
               std::string profile_id, Profile* loaded) {
              if (!self || !self->browser_) {
                return;
              }
              // (what may have changed while it loaded; one move at a time)
              std::string err;
              std::set<std::string> own_spaces;
              if (!loaded || loaded->ShutdownStarted()) {
                err = "profile_load_failed";
              } else if (self->space_moving_ ||
                         self->GetActiveProfileId() != source_pid ||
                         self->EffectiveSpaceId(&own_spaces) != space_id ||
                         !own_spaces.contains(space_id)) {
                err = "space_not_shown";
              } else if (BrowserWindowInterface* active =
                             self->GetActiveBrowser();
                         self->ProfileStoreWritable(
                             active ? active->GetProfile() : nullptr,
                             source_pid, &err)) {
                err = ValidateSpaceOwnerProfile(profile_id);
              }
              if (err.empty() && HasActivePinWorkInProfile(source_pid)) {
                err = "pin_sync_busy";
              }
              if (!err.empty()) {
                self->ReplyForMount(sid, gen, rid, false,
                                    base::Value(std::move(err)));
                return;
              }
              self->space_moving_ = true;
              BeginProfileSpaceMigration(source_pid);
              ZanSharedStore::GetInstance()->SetSpaceProfile(
                  space_id, profile_id, reinterpret_cast<uintptr_t>(self.get()),
                  base::BindOnce(
                      [](base::WeakPtr<ZanInvarSidebar> self,
                         std::string src_pid, std::string target_pid,
                         int32_t sid, uint64_t gen,
                         uint64_t rid, base::WeakPtr<Profile> target,
                         std::string space_id, bool ok, uint64_t /*ver*/,
                         std::string err, base::DictValue applied) {
                        std::vector<std::string> moved_pin_ids;
                        if (ok) {
                          if (const base::ListValue* mp =
                                  applied.FindList("movedPins")) {
                            for (const base::Value& pv : *mp) {
                              if (const base::DictValue* pd = pv.GetIfDict()) {
                                if (const std::string* mid =
                                        pd->FindString("id");
                                    mid && !mid->empty()) {
                                  moved_pin_ids.push_back(*mid);
                                }
                              }
                            }
                          }
                        }
                        EndProfileSpaceMigration(
                            src_pid, ok ? space_id : std::string(),
                            moved_pin_ids);
                        if (ok) {
                          const std::string* applied_from =
                              applied.FindString("fromProfileId");
                          const std::string* applied_to =
                              applied.FindString("toProfileId");
                          ZanSyncInstallController::GetInstance()
                              ->OnSpaceMovedAcrossProfiles(
                                  GetZanUserDataDir(), space_id,
                                  (applied_from && !applied_from->empty())
                                      ? *applied_from
                                      : src_pid,
                                  (applied_to && !applied_to->empty())
                                      ? *applied_to
                                      : target_pid);
                        }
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
                      self, source_pid, profile_id, sid, gen, rid,
                      loaded->GetWeakPtr(), space_id));
            },
            weak_factory_.GetWeakPtr(), reply_surface_id, mount_gen_, req_id,
            source_pid, *id, *to));
    return true;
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
      return true;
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
      return true;
    }
    store->WriteGlobal(
        MakeStoreOrderPatch("spaces", std::move(order), active_pid),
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
    return true;
  }

  return false;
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
        placement.loc_edit_gen = NextPinGeneration();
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
  PinFiledTabsForSpaceIntoFolder(*pid, *folder_id, shows_profile, browser,
                                 filed);
  if (!self) {
    return;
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
      pending_filed_pins_.erase({*pid, tid});
      if (placement.space_id != *space_id ||
          placement.folder_id != pin->second) {
        placement.loc_edit_gen = NextPinGeneration();
      }
      placement.space_id = *space_id;
      placement.folder_id = pin->second;
      placement.AgreeWithPin();
    } else if (folders_back.contains(placement.folder_id)) {
      pending_filed_pins_.erase({*pid, tid});
      if (placement.space_id != *space_id) {
        placement.loc_edit_gen = NextPinGeneration();
      }
      placement.space_id = *space_id;
    }
  }
  for (const int tid : here.filed) {
    pending_filed_pins_.erase({*pid, tid});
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
        placement->loc_edit_gen = NextPinGeneration();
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
      placement->loc_edit_gen = NextPinGeneration();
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

}  // namespace zan
