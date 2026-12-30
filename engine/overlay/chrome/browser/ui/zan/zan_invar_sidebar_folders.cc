#include "chrome/browser/ui/zan/zan_invar_sidebar.h"

#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>

#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/strings/string_util.h"
#include "base/time/time.h"
#include "base/uuid.h"
#include "base/values.h"
#include "build/build_config.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "chrome/browser/ui/zan/zan_live_folders.h"
#include "chrome/browser/ui/zan/zan_shared_store.h"
#include "chrome/browser/ui/zan/zan_shell_view.h"
#include "chrome/browser/ui/zan/zan_tab_undo_policy.h"
#include "chrome/browser/ui/zan/zan_toast_policy.h"
#include "components/sessions/content/session_tab_helper.h"
#include "content/public/browser/web_contents.h"

namespace zan {

bool ZanInvarSidebar::HandleFolderInvoke(
    const std::string& method,
    const base::DictValue& params,
    BrowserWindowInterface* active_browser,
    TabStripModel* model,
    Profile* prof,
    const std::string& pid,
    ZanSharedStore* store,
    int32_t reply_surface_id,
    uint64_t req_id,
    ZanSharedStore::WriteCallback* send_write_reply) {
  if (method == "createFolder") {
    const std::string* raw_name = params.FindString("name");
    std::string name = raw_name ? *raw_name : std::string();
    base::TrimWhitespaceASCII(name, base::TRIM_ALL, &name);
    if (name.empty()) {
      Reply(reply_surface_id, req_id, false, base::Value("missing_name"));
      return true;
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
        return true;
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
        pid, MakeStoreUpsertPatch("folders", std::move(folder)),
        reinterpret_cast<uintptr_t>(this), std::move(*send_write_reply));
    return true;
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
      return true;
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
                  ZanInvarSidebar::MakeStoreUpsertPatch(
                      "folders",
                      MakeLiveFolder(
                          base::Uuid::GenerateRandomV4().AsLowercaseString(),
                          space_id, source, std::move(*feed),
                          base::Time::Now())),
                  reinterpret_cast<uintptr_t>(self.get()), std::move(done));
            },
            weak_factory_.GetWeakPtr(), pid,
            space && !space->empty() ? *space : active_space_id_, source,
            std::move(*send_write_reply)));
    return true;
  }

  if (method == "refreshLiveFolder") {
    const std::string* id = params.FindString("id");
    auto* live = ZanLiveFolders::Get(prof);
    const bool ok = id && live && live->Refresh(*id);
    Reply(reply_surface_id, req_id, ok,
          ok ? base::Value(true) : base::Value("folder_not_found"));
    return true;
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
      return true;
    }
    // (here at once: another taken out before this is written adds to it)
    base::ListValue dismissed = DismissedLiveItems(*folder, *item_id);
    folder->Set("liveDismissed", dismissed.Clone());
    store->WriteProfile(
        pid,
        MakeStoreFieldPatch("folders", *folder_id, "liveDismissed",
                            base::Value(std::move(dismissed))),
        reinterpret_cast<uintptr_t>(this), std::move(*send_write_reply));
    return true;
  }

  if (method == "toggleFolderCollapsed") {
    const std::string* id = params.FindString("id");
    auto collapsed = params.FindBool("collapsed");
    if (!id || id->empty() || !collapsed ||
        cached_favorites_profile_id_ != pid) {
      Reply(reply_surface_id, req_id, false, base::Value("folder_not_found"));
      return true;
    }
    // Patch ONLY the `collapsed` field on the single-threaded io_runner_ so
    // a stale window can never resurrect an already-deleted Folder or
    // overwrite a concurrent DeleteSpace spaceId re-home.
    store->WriteProfile(
        pid,
        MakeStoreFieldPatch("folders", *id, "collapsed",
                            base::Value(*collapsed)),
        reinterpret_cast<uintptr_t>(this), std::move(*send_write_reply));
    return true;
  }

  if (method == "renameFolder") {
    const std::string* id = params.FindString("id");
    const std::string* raw_name = params.FindString("name");
    if (!id || id->empty() || cached_favorites_profile_id_ != pid) {
      Reply(reply_surface_id, req_id, false, base::Value("folder_not_found"));
      return true;
    }
    std::string name = raw_name ? *raw_name : std::string();
    base::TrimWhitespaceASCII(name, base::TRIM_ALL, &name);
    if (name.empty()) {
      Reply(reply_surface_id, req_id, false, base::Value("missing_name"));
      return true;
    }
    // Patch ONLY the `name` field on the single-threaded io_runner_ so a
    // stale window can never resurrect a deleted Folder or overwrite a
    // concurrent DeleteSpace spaceId / parentId / collapsed update.
    store->WriteProfile(
        pid,
        MakeStoreFieldPatch("folders", *id, "name",
                            base::Value(std::move(name))),
        reinterpret_cast<uintptr_t>(this), std::move(*send_write_reply));
    return true;
  }

  if (method == "deleteFolder") {
    const std::string* id = params.FindString("id");
    if (!id || id->empty()) {
      Reply(reply_surface_id, req_id, false, base::Value("missing_id"));
      return true;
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
    DeleteFolderForUser(pid, *id, only_if_empty, std::move(*send_write_reply));
    return true;
  }

  if (method == "moveTabToFolder") {
    auto id = params.FindInt("id");
    auto idx = id ? FindTabIndexById(model, *id)
                  : std::optional<int>(model->active_index());
    if (!idx || *idx < 0 || *idx >= model->count()) {
      Reply(reply_surface_id, req_id, false, base::Value("tab_not_found"));
      return true;
    }
    content::WebContents* wc = model->GetWebContentsAt(*idx);
    const int tid = wc ? sessions::SessionTabHelper::IdForTab(wc).id() : -1;
    const std::string url = wc ? wc->GetVisibleURL().spec() : std::string();
    if (tid <= 0 || IsBlankOrInternalTabUrl(url)) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_url"));
      return true;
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
        return true;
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
        MarkExplicitUserPinIntent(pid, tid);
        model->SetTabPinned(*pin_idx, true);
        if (!self) {
          return true;
        }
        if (target_browser && target_browser->GetTabStripModel() == model) {
          if (const auto updated_idx = FindTabIndexById(model, tid)) {
            SyncPinnedUrlForTab(model, *updated_idx);
          }
        }
      }
    }
    if (!self) {
      return true;
    }
    if (snapshot_batch_.End()) {
      PushSnapshot();
      if (!self) {
        return true;
      }
    }
    Reply(reply_surface_id, req_id, true, base::Value(true));
    return true;
  }

  return false;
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

}  // namespace zan
