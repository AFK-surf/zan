#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SHARED_STORE_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SHARED_STORE_H_

#include <cstdint>
#include <set>
#include <string>

#include "base/callback_list.h"
#include "base/containers/flat_map.h"
#include "base/files/file_path.h"
#include "base/functional/callback.h"
#include "base/memory/scoped_refptr.h"
#include "base/no_destructor.h"
#include "base/task/sequenced_task_runner.h"
#include "base/values.h"

namespace zan {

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
  // `space_exists` when the Space is already there.
  void RestoreSpace(base::DictValue snapshot,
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
  };

  struct IoWriteResult {
    IoWriteResult();
    IoWriteResult(IoWriteResult&&);
    IoWriteResult& operator=(IoWriteResult&&);
    ~IoWriteResult();
    bool ok = false;
    std::string error;
    base::DictValue effective_patch;
    bool global_updated = false;
    base::DictValue updated_global_patch;
    // DeleteSpaceOnIo: all it removed (RestoreSpace's input). RestoreSpaceOnIo:
    // the owner Profile's keys it wrote, for that Profile's change event.
    base::DictValue deleted_snapshot;
    base::DictValue restored_profile_patch;
    std::string restored_profile_id;
  };

  ZanSharedStore();
  ~ZanSharedStore();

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

  scoped_refptr<base::SequencedTaskRunner> io_runner_;
  base::FilePath root_dir_;

  // UI-thread-only state:
  uint64_t version_ = 0;
  ChangeCallbackList change_callbacks_;

  // `io_runner_`-only authoritative state (single-threaded, lock-free):
  bool io_global_loaded_ = false;
  FileStatus io_global_status_ = FileStatus::kNotFound;
  base::DictValue io_global_;
  base::flat_map<std::string, FileStatus> io_profile_status_;
  base::flat_map<std::string, base::DictValue> io_profiles_;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SHARED_STORE_H_
