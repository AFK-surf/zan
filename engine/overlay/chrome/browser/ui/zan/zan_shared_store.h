#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SHARED_STORE_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SHARED_STORE_H_

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>

#include "base/callback_list.h"
#include "base/containers/flat_map.h"
#include "base/files/file_path.h"
#include "base/functional/callback.h"
#include "base/memory/scoped_refptr.h"
#include "base/no_destructor.h"
#include "base/task/sequenced_task_runner.h"
#include "base/values.h"

namespace zan {

struct ZanFileIdentity {
  enum class Status { kFound, kNotFound, kError };
  Status status = Status::kNotFound;
  uint64_t dev = 0;
  uint64_t ino_hi = 0;
  uint64_t ino_lo = 0;

  bool SameAs(const ZanFileIdentity& other) const {
    return status == Status::kFound && other.status == Status::kFound &&
           dev == other.dev && ino_hi == other.ino_hi && ino_lo == other.ino_lo;
  }
};

// Resolves OS file or directory identity on a blocking IO thread without
// collapsing permission/traversal errors into `kNotFound`.
ZanFileIdentity GetZanFileIdentityOnIo(const base::FilePath& path);

// Process-wide single-writer store for Zan shell state split by ownership:
//   <User Data>/Zan/global.json         (Spaces w/ profileId, ATC rules, global prefs)
//   <User Data>/Zan/profiles/<id>.json  (per-Profile Arc Favorites, Folders, pinnedTabs, Archived, Boosts, tabMetaByUrl)
// All file reads, patch merges, 8 MiB size checks, and atomic writes run in strict
// FIFO order on a single BLOCK_SHUTDOWN sequenced task runner so concurrent windows
// editing disjoint keys (or migrating concurrently) never clobber each other on disk,
// and read/parse errors stay distinct from missing files ("ok" | "not_found" | "error").
class ZanSharedStore {
 public:
  using ReadCallback = base::OnceCallback<void(base::DictValue)>;
  using WriteCallback = base::OnceCallback<void(bool ok,
                                                uint64_t version,
                                                std::string error,
                                                base::DictValue applied_patch)>;
  using MergeCallback = base::OnceCallback<void(bool ok,
                                                uint64_t version,
                                                std::string error,
                                                base::DictValue applied_patch,
                                                bool resync_needed)>;
  using ChangeCallbackList =
      base::RepeatingCallbackList<void(uintptr_t, const base::DictValue&)>;

  static ZanSharedStore* GetInstance();
  static bool IsSafeProfileId(const std::string& profile_id);

  void ReadState(const std::string& profile_id, ReadCallback callback);
  void WriteGlobal(base::DictValue patch,
                   uintptr_t origin_id,
                   WriteCallback callback);
  void WriteProfile(const std::string& profile_id,
                    base::DictValue patch,
                    uintptr_t origin_id,
                    WriteCallback callback);
  void DeleteProfile(const std::string& profile_id,
                     uintptr_t origin_id,
                     WriteCallback callback,
                     const std::string& fallback_profile_id = std::string(),
                     bool permanent_profile_removal = false);
  // Reconciles Zan shared state against the live Chromium Profile IDs on the
  // FIFO io_runner_: removes orphan `profiles/<id>.json` files, spaces, and
  // ATC rules whose owners are no longer registered, while preserving any file
  // whose OS file identity aliases a live Profile (case-insensitive volumes)
  // and failing closed on unreadable directories or `global.json`.
  void ReconcileOrphanedProfiles(std::set<std::string> live_profile_ids,
                                 std::string fallback_profile_id,
                                 uintptr_t origin_id,
                                 WriteCallback callback);
  // Atomically deletes a Space on the FIFO io_runner_: refuses deleting a
  // Profile's last Space even across concurrent windows, and removes folders
  // (including nested subfolders), tabMetaByUrl entries, pinnedTabs and archivedTabs
  // belonging to that Space in its ACTUAL owner Profile before updating
  // global.json. Global Favorites are untouched.
  void DeleteSpace(const std::string& space_id,
                   uintptr_t origin_id,
                   WriteCallback callback);

  // Puts back what a DeleteSpace removed, from the `deletedSnapshot` its
  // callback was given, on the FIFO io_runner_: the Space at its old place,
  // its folders, tabMetaByUrl entries, pinnedTabs, archivedTabs and ATC rules, each only
  // where nothing with that id (or key) has taken its place since. Fails with
  // `space_exists` when the Space is already there. From a MoveSpaceIntoFolder's
  // snapshot the folder made goes first, with what went into it; what was put
  // in it since stays in that Space, in no folder. The callback is given the
  // Profile's keys it wrote, as `profile`.
  void RestoreSpace(base::DictValue snapshot,
                    uintptr_t origin_id,
                    WriteCallback callback);

  // Atomically gives a Space to Profile `profile_id` on the FIFO io_runner_:
  // its folders (nested subfolders too), tabMetaByUrl entries, pinnedTabs and
  // archivedTabs go with it, its ATC rules follow it, and its place among the
  // Spaces stays. Fails with `cannot_move_last_space` for a Profile's last
  // one, which it keeps as DeleteSpace does. Every window is told by a
  // `spaceProfile` event.
  void SetSpaceProfile(const std::string& space_id,
                       const std::string& profile_id,
                       uintptr_t origin_id,
                       WriteCallback callback);

  // Atomically turns a Space into a folder of Space `to_space_id`, another of
  // the same Profile, on the FIFO io_runner_. The folder has the Space's name
  // and id `folder_id`; the Space's own folders are its subfolders, and its
  // tabMetaByUrl entries, pinnedTabs and ATC rules are in it (its archivedTabs
  // in `to_space_id`). The Space is gone. Every window is told by a
  // `spaceIntoFolder` event; the callback alone is given what went, as
  // `deletedSnapshot`, which RestoreSpace takes to put all of it back.
  void MoveSpaceIntoFolder(const std::string& space_id,
                           const std::string& to_space_id,
                           const std::string& folder_id,
                           uintptr_t origin_id,
                           WriteCallback callback);

  // Atomically deletes a folder of `profile_id` on the FIFO io_runner_, as it
  // is on disk: its subfolders go with it (nested ones too), and the
  // tabMetaByUrl entries filed in them are left in no folder. Fails with
  // `folder_not_found` when no such folder is saved and, asked for
  // `only_if_empty` (a caller that saw nothing saved in it and deletes
  // unasked), with `folder_not_empty` when it holds a saved link or a
  // subfolder by then: nothing is deleted. The callback alone is given what
  // went, as `deletedSnapshot`.
  void DeleteFolder(const std::string& profile_id,
                    const std::string& folder_id,
                    bool only_if_empty,
                    uintptr_t origin_id,
                    WriteCallback callback);

  // Puts back what a DeleteFolder removed, from its `deletedSnapshot`, on the
  // FIFO io_runner_: the folder and its subfolders, each at its old place and
  // only where nothing with that id has taken it since, and the tabMetaByUrl
  // entries filed in them again where they are in no folder since. Fails with
  // `folder_exists` when the folder is already there and with
  // `profile_not_found` when the Profile has no saved state any more; a folder
  // whose parent is gone comes back at the top of its Space, and one whose
  // Space is gone or another Profile's as it was saved (the sidebar shows such
  // a folder in every Space of the Profile).
  void RestoreFolder(const std::string& profile_id,
                     base::DictValue snapshot,
                     uintptr_t origin_id,
                     WriteCallback callback);

  // Merges validated `archivedTabs` and `boosts` from an `inbox.json` `spaces`
  // patch (produced by `PrepareSyncInboxSpacesPatch`) into `profiles/<id>.json`
  // on the FIFO `io_runner_` using 2-way LWW (single-key `h-<sha256(norm_host)>`
  // LWW for `boosts`), bounded 30d/500-entry (clock-range, effective-ts,
  // id) tombstones, local-space `spaceId` validation against `global.json`, and
  // 200-item archivedTabs retention. Commits only the Profile file
  // (`global_updated` is false; `RollbackProfileOnIo` is used by local
  // `DeleteSpaceOnIo`/`RestoreSpaceOnIo`).
  void MergeSyncedSpaces(const std::string& profile_id,
                         base::DictValue normalized_spaces_patch,
                         uintptr_t origin_id,
                         std::shared_ptr<std::atomic<bool>> cancel_flag,
                         std::optional<uint64_t> export_sync_rev,
                         MergeCallback callback,
                         std::map<std::string, int64_t> owned_space_min_ts = {});

  // Atomically clears LWW `syncTombstones` (and any inline deleted rows with
  // positive integer `deleted_at_ms`) belonging to `profile_id` across
  // `profiles/<profile_id>.json` and `global.json` on the FIFO `io_runner_`,
  // strictly isolating other Profiles' tombstones and unknown keys.
  void ClearSyncTombstones(const std::string& profile_id,
                           uintptr_t origin_id,
                           WriteCallback callback);

  base::CallbackListSubscription RegisterChangeCallback(
      ChangeCallbackList::CallbackType callback);

 private:
  friend class base::NoDestructor<ZanSharedStore>;

  enum class FileStatus { kOk, kNotFound, kError };

  struct IoReadResult {
    IoReadResult();
    IoReadResult(IoReadResult&&);
    IoReadResult& operator=(IoReadResult&&);
    ~IoReadResult();
    FileStatus global_status = FileStatus::kNotFound;
    base::DictValue global;
    std::string profile_id;
    FileStatus profile_status = FileStatus::kNotFound;
    base::DictValue profile;
    uint64_t sync_rev = 0;
  };

  struct IoWriteResult {
    IoWriteResult();
    IoWriteResult(IoWriteResult&&);
    IoWriteResult& operator=(IoWriteResult&&);
    ~IoWriteResult();
    bool ok = false;
    bool wrote_profile = false;
    std::string error;
    base::DictValue effective_patch;
    bool global_updated = false;
    bool resync_needed = false;
    // Not `ok`, and what was written of it could not be written back.
    bool left_changed = false;
    base::DictValue updated_global_patch;
    // DeleteSpaceOnIo, DeleteFolderOnIo: all it removed (RestoreSpace's,
    // RestoreFolder's input). RestoreSpaceOnIo: the owner Profile's keys it
    // wrote, for that Profile's change event.
    base::DictValue deleted_snapshot;
    base::DictValue restored_profile_patch;
    std::string restored_profile_id;
  };

  ZanSharedStore();
  ~ZanSharedStore();

  // Has every window read anew after a failure that left things `left_changed`.
  void TellIfLeftChanged(uintptr_t origin_id, const IoWriteResult& res);
  void NotifyDualWriteResult(const std::string& profile_id,
                             uintptr_t origin_id,
                             IoWriteResult& res);

  static const char* StatusToString(FileStatus status);
  base::FilePath ResolveRootDir();

  // Sequence-confined helpers — ONLY invoked on `io_runner_`.
  void EnsureGlobalLoadedOnIo(const base::FilePath& root);
  void EnsureProfileLoadedOnIo(const base::FilePath& root,
                               const std::string& profile_id);
  IoReadResult ReadOnIo(base::FilePath root, std::string profile_id);
  IoWriteResult WriteGlobalOnIo(base::FilePath root, base::DictValue patch);
  IoWriteResult WriteProfileOnIo(base::FilePath root,
                                 std::string profile_id,
                                 base::DictValue patch);
  IoWriteResult DeleteProfileOnIo(base::FilePath root,
                                  std::string profile_id,
                                  std::string fallback_profile_id);
  IoWriteResult ReconcileOrphanedProfilesOnIo(
      base::FilePath root,
      std::set<std::string> live_profile_ids,
      std::string fallback_profile_id);
  IoWriteResult DeleteSpaceOnIo(base::FilePath root, std::string space_id);
  IoWriteResult RestoreSpaceOnIo(base::FilePath root, base::DictValue snapshot);
  IoWriteResult SetSpaceProfileOnIo(base::FilePath root,
                                    std::string space_id,
                                    std::string profile_id);
  IoWriteResult MoveSpaceIntoFolderOnIo(base::FilePath root,
                                        std::string space_id,
                                        std::string to_space_id,
                                        std::string folder_id);
  IoWriteResult DeleteFolderOnIo(base::FilePath root,
                                 std::string profile_id,
                                 std::string folder_id,
                                 bool only_if_empty);
  IoWriteResult RestoreFolderOnIo(base::FilePath root,
                                  std::string profile_id,
                                  base::DictValue snapshot);
  IoWriteResult MergeSyncedSpacesOnIo(
      base::FilePath root,
      std::string profile_id,
      base::DictValue incoming,
      std::shared_ptr<std::atomic<bool>> cancel_flag,
      std::optional<uint64_t> export_sync_rev = std::nullopt,
      std::map<std::string, int64_t> owned_space_min_ts = {});
  IoWriteResult ClearSyncTombstonesOnIo(base::FilePath root,
                                        std::string profile_id);
  // Writes `candidate` as the state of `profile_id` and keeps it (every
  // Profile write's last step); false, with `error` set, when it cannot be
  // written.
  bool CommitProfileOnIo(const base::FilePath& root,
                         const std::string& profile_id,
                         base::DictValue candidate,
                         std::string* error);
  void BumpSyncRevOnIo(std::string_view scope, std::string_view col);
  void RollbackProfileOnIo(const base::FilePath& root,
                           const std::string& profile_id,
                           FileStatus prev_status,
                           const base::DictValue* prev_prof,
                           const char* op_name,
                           IoWriteResult* out);
  // The reply to both folder writes, on the UI thread: versions the change,
  // tells every window of it and answers the caller.
  void OnFolderWriteDone(std::string profile_id,
                         uintptr_t origin_id,
                         WriteCallback callback,
                         IoWriteResult result);

  scoped_refptr<base::SequencedTaskRunner> io_runner_;
  base::FilePath root_dir_;

  // UI-thread-only state:
  uint64_t version_ = 0;
  ChangeCallbackList change_callbacks_;

  // `io_runner_`-only authoritative state (single-threaded, lock-free):
  bool io_global_loaded_ = false;
  uint64_t io_sync_rev_ = 0;
  uint64_t io_invalidated_rev_ = 0;
  std::map<std::pair<std::string, std::string>, uint64_t> io_col_sync_rev_;
  std::map<std::string, uint64_t> io_profile_deleted_rev_;
  FileStatus io_global_status_ = FileStatus::kNotFound;
  base::DictValue io_global_;
  base::flat_map<std::string, FileStatus> io_profile_status_;
  base::flat_map<std::string, base::DictValue> io_profiles_;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SHARED_STORE_H_
