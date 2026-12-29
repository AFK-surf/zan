#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SYNC_BOOKMARKS_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SYNC_BOOKMARKS_H_

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>
#include "base/files/file_path.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "base/task/sequenced_task_runner.h"
#include "base/timer/timer.h"
#include "base/values.h"
#include "chrome/browser/ui/zan/zan_sync_bookmarks_policy.h"
#include "components/bookmarks/browser/bookmark_model.h"
#include "components/bookmarks/browser/bookmark_model_observer.h"

class Profile;
namespace bookmarks { class BookmarkNode; }
namespace zan {

enum class BookmarkStateReadStatus { kOk, kNotFound, kError };
struct BookmarkStateReadResult {
  BookmarkStateReadStatus status = BookmarkStateReadStatus::kOk;
  BookmarkSyncPersistedState state;
};

class ZanSyncBookmarksAdapter : public bookmarks::BookmarkModelObserver {
 public:
  explicit ZanSyncBookmarksAdapter(
      Profile* profile,
      base::RepeatingClosure on_structural_changed = {},
      base::FilePath state_path_override = {},
      scoped_refptr<base::SequencedTaskRunner> io_task_runner = nullptr);
  ZanSyncBookmarksAdapter(const ZanSyncBookmarksAdapter&) = delete;
  ZanSyncBookmarksAdapter& operator=(const ZanSyncBookmarksAdapter&) = delete;
  ~ZanSyncBookmarksAdapter() override;

  void Shutdown();
  bool IsActive() const { return model_ != nullptr; }
  bool IsModelLoaded() const { return model_ != nullptr && model_->loaded(); }
  bool IsStateLoaded() const { return state_loaded_; }
  bool HasStateLoadError() const { return state_load_failed_; }
  std::optional<base::DictValue> ExportBookmarksDoc(int64_t now_ms);
  bool ApplyBookmarksDoc(const base::DictValue& doc);
  bool ApplyBookmarksDoc(const base::DictValue& doc, int64_t now_ms);
  const std::vector<BookmarkTombstone>& Tombstones() const { return tracker_.Tombstones(); }
  void RestoreTombstones(std::vector<BookmarkTombstone> tombstones, int64_t now_ms);
  void BookmarkModelLoaded(bool ids_reassigned) override;
  void BookmarkModelBeingDeleted() override;
  void BookmarkNodeMoved(const bookmarks::BookmarkNode* old_parent, size_t old_index,
                         const bookmarks::BookmarkNode* new_parent, size_t new_index) override;
  void BookmarkNodeAdded(const bookmarks::BookmarkNode* parent, size_t index, bool added_by_user) override;
  void BookmarkNodeRemoved(const bookmarks::BookmarkNode* parent, size_t old_index,
                           const bookmarks::BookmarkNode* node,
                           const std::set<GURL>& no_longer_bookmarked, const base::Location& location) override;
  void BookmarkNodeChanged(const bookmarks::BookmarkNode* node) override;
  void BookmarkNodeFaviconChanged(const bookmarks::BookmarkNode* node) override;
  void BookmarkNodeChildrenReordered(const bookmarks::BookmarkNode* node) override;
  void OnWillRemoveAllUserBookmarks(const base::Location& location) override;
  void BookmarkAllUserNodesRemoved(const std::set<GURL>& removed_urls, const base::Location& location) override;
 private:
  static int64_t CurrentEpochMs();
  std::array<const bookmarks::BookmarkNode*, 3> SyncableRoots() const;
  void OnStateLoaded(BookmarkStateReadResult disk_result);
  void OnStatePersisted(uint64_t generation, bool ok);
  void MaybeReplayPendingDoc(int64_t now_ms);
  // Both return true when a duplicated `zan_sync_id` was repaired, i.e. a local
  // node changed identity and still has to be pushed.
  bool DeduplicateSyncIdMetaAcrossSyncableRoots(int64_t now_ms);
  bool FreezeUntrackedLocalBaselines(int64_t now_ms);
  void PersistState();
  void FinishLocalMutation();
  bool IsSyncableParentOrDescendant(const bookmarks::BookmarkNode* node) const;
  bool IsUnderSyncableRoot(const bookmarks::BookmarkNode* node) const;
  std::vector<LocalBookmarkNodeSnapshot> CollectLocalSnapshots() const;
  const bookmarks::BookmarkNode* ResolveParentNode(const std::string& parent_id) const;
  const bookmarks::BookmarkNode* FindNodeBySyncId(const std::string& sync_id) const;
  void EvacuateUnsyncedChildrenBeforeRemove(const bookmarks::BookmarkNode* folder);
  void ClearCollidingSyncIdMetaInSubtree(const bookmarks::BookmarkNode* node, int64_t now_ms, int depth);
  // `live_by_sync_id`, when given, indexes the nodes that stay under the
  // syncable roots: an ID one of them still owns is never tombstoned.
  void RecordSubtreeRemoval(
      const bookmarks::BookmarkNode* node, int64_t now_ms, int depth,
      const std::unordered_map<std::string, const bookmarks::BookmarkNode*>* live_by_sync_id);
  std::unordered_map<std::string, const bookmarks::BookmarkNode*> IndexLiveBySyncId() const;

  raw_ptr<bookmarks::BookmarkModel> model_ = nullptr;
  base::FilePath state_path_;
  scoped_refptr<base::SequencedTaskRunner> io_task_runner_;
  bool state_loaded_ = false, state_load_failed_ = false, dirty_before_load_ = false;
  bool persist_in_flight_ = false, persist_dirty_ = false, applying_remote_ = false;
  uint64_t persist_gen_ = 0, persisted_gen_ = 0; int persist_retry_count_ = 0;
  base::OneShotTimer persist_retry_timer_;
  base::ScopedObservation<bookmarks::BookmarkModel, bookmarks::BookmarkModelObserver> observation_{this};
  BookmarkTombstoneTracker tracker_; base::RepeatingClosure on_structural_changed_;
  std::optional<base::DictValue> pending_inbox_doc_; base::DictValue unknown_doc_fields_;
  std::map<std::string, base::DictValue> unknown_entry_fields_;
  base::WeakPtrFactory<ZanSyncBookmarksAdapter> weak_factory_{this};
};

}  // namespace zan
#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SYNC_BOOKMARKS_H_
