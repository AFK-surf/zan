#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SYNC_PIN_TRANSACTIONS_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SYNC_PIN_TRANSACTIONS_H_

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/functional/function_ref.h"
#include "base/values.h"
#include "chrome/browser/ui/zan/zan_pin_adapter_policy.h"
#include "chrome/browser/ui/zan/zan_pin_reconciler.h"
#include "chrome/browser/ui/zan/zan_pin_restore_sm.h"
#include "chrome/browser/ui/zan/zan_pinned_tab_policy.h"

namespace zan {

class ZanInvarSidebar;

using PinKey = std::pair<std::string, std::string>;

struct PinReplacement {
  PinReplacement();
  PinReplacement(std::string new_id,
                 std::string url,
                 std::string persist_space,
                 std::string folder_id);
  PinReplacement(const PinReplacement&);
  PinReplacement& operator=(const PinReplacement&);
  PinReplacement(PinReplacement&&) noexcept;
  PinReplacement& operator=(PinReplacement&&) noexcept;
  ~PinReplacement();

  std::string new_id;
  std::string url;
  std::string persist_space;
  std::string folder_id;
  uint64_t confirmed_ver = 0;
};

struct MadePinEntry {
  MadePinEntry();
  MadePinEntry(std::string pin_id,
               std::string url,
               std::string title,
               uint64_t gen,
               int tab_id,
               uint64_t user_pin_intent_gen,
               uint64_t bind_gen,
               uint64_t loc_edit_gen);
  MadePinEntry(const MadePinEntry&);
  MadePinEntry& operator=(const MadePinEntry&);
  MadePinEntry(MadePinEntry&&) noexcept;
  MadePinEntry& operator=(MadePinEntry&&) noexcept;
  ~MadePinEntry();

  std::string pin_id;
  std::string url;
  std::string title;
  uint64_t gen = 0;
  int tab_id = 0;
  uint64_t user_pin_intent_gen = 0;
  uint64_t bind_gen = 0;
  uint64_t loc_edit_gen = 0;
};

struct ParsedCreateBatchApplied {
  ParsedCreateBatchApplied();
  ParsedCreateBatchApplied(const ParsedCreateBatchApplied&);
  ParsedCreateBatchApplied& operator=(const ParsedCreateBatchApplied&);
  ParsedCreateBatchApplied(ParsedCreateBatchApplied&&) noexcept;
  ParsedCreateBatchApplied& operator=(ParsedCreateBatchApplied&&) noexcept;
  ~ParsedCreateBatchApplied();

  std::set<std::string> inserted_ids;
  std::set<std::string> skipped_ids;
  std::set<std::string> tombstoned_ids;
};

struct AutoTitleWriteOutcome {
  bool adopt_title_in_cache = false;
  bool reconcile_from_disk = false;
  bool erase_title_state_and_resync = false;
  bool schedule_snapshot = false;
};

// Single-source-of-truth cross-window pin reconciler and read-epoch tracking.
PinReconciler& GlobalPinReconciler();
PinRestoreStateMachine& GlobalPinRestoreSM();
bool HasPendingPinRestoreSM(const std::string& profile_id);
bool IsTabProtectedByPinRestoreSM(const std::string& profile_id, int tab_id);
std::string EffectiveSpaceProfileId(const base::DictValue& sp);
std::map<PinKey, std::vector<PinReplacement>>& TombstoneReplacements();
std::set<PinKey>& ReconcilerRetiredPinIds();

uint64_t AllocProfileReadEpoch(const std::string& profile_id,
                               uint64_t min_epoch = 0);
std::optional<uint64_t> LastStartedProfileReadEpoch(
    const std::string& profile_id);
uint64_t NextRequiredReadbackEpoch(const std::string& profile_id);

void RecordPinSnapshot(const std::string& profile_id,
                       const std::string& pin_id,
                       base::DictValue snapshot);
void ErasePinSnapshot(const std::string& profile_id,
                      const std::string& pin_id);
bool HasPinSnapshot(const std::string& profile_id,
                    const std::string& pin_id);
void RecordPinUndoReceipt(const std::string& profile_id,
                          const std::string& pin_id,
                          PinTombstoneStamp stamp);
void ErasePinUndoReceipt(const std::string& profile_id,
                         const std::string& pin_id);
std::optional<PinTombstoneStamp> FindPinUndoReceipt(
    const std::string& profile_id,
    const std::string& pin_id);
void MarkPendingRemoveUndo(const std::string& profile_id,
                           const std::string& pin_id,
                           uint64_t op_gen);
void SetDeferredRemoveUndo(const std::string& profile_id,
                           const std::string& pin_id,
                           bool save_undo);
void ClearDeferredRemoveUndo(const std::string& profile_id,
                             const std::string& pin_id);
bool HasPendingRemoveUndo(const std::string& profile_id,
                          const std::string& pin_id);
void BeginProfileSpaceMigration(const std::string& profile_id);
void EndProfileSpaceMigration(
    const std::string& profile_id,
    const std::string& migrated_space_id = std::string(),
    const std::vector<std::string>& moved_pin_ids = {});
void QueueDeferredMigrationDelete(const std::string& profile_id,
                                  const std::string& pin_id,
                                  const std::string& pin_url,
                                  const std::string& origin_space_id,
                                  bool save_undo,
                                  std::optional<base::DictValue> undo_snapshot);
void CancelDeferredMigrationDelete(const std::string& profile_id,
                                   const std::string& pin_id);
bool HasActiveProfileSpaceMigration(const std::string& profile_id);
bool DispatchBackgroundProfileRead(const std::string& profile_id,
                                   uint64_t min_epoch);

bool HasActivePinWorkInProfile(const std::string& profile_id);
bool IsPinManaged(const std::string& profile_id, const std::string& pin_id);
bool IsPinRemoveInFlight(const std::string& profile_id,
                         const std::string& pin_id);
bool IsPinSuppressedByReconciler(const std::string& profile_id,
                                 const std::string& pin_id);

// Deterministic pin ID keyed by (persist_space, folder_id, url); empty
// `folder_id` preserves legacy `"<space> <url>"` hashing.
std::string DeterministicPinId(std::string_view persist_space,
                               std::string_view folder_id,
                               std::string_view url);

bool DoesDiskPinMatchReplacement(const base::DictValue& disk_pin,
                                 std::string_view target_url,
                                 std::string_view target_space,
                                 std::string_view target_folder);

std::string ResolveOrMintReplacementPinId(
    const std::string& profile_id,
    const std::string& old_pin_id,
    const std::string& url,
    const std::string& persist_space,
    const std::string& folder_id,
    base::FunctionRef<bool(const std::string&)> is_live_or_busy,
    base::FunctionRef<bool(const std::string&)> is_locally_occupied);

ParsedCreateBatchApplied ParseCreateBatchApplied(
    bool ok,
    const base::DictValue& applied);

const base::DictValue* FindPinDictInAppliedList(const base::DictValue& applied,
                                                const char* key,
                                                const std::string& id);

bool DoesDiskPinMatchInitialCreate(const base::DictValue* disk_pin,
                                   std::string_view expected_url,
                                   std::string_view expected_title);

// Evaluates an auto-title write callback against `tracker` and updates
// `cached_pin` in place when adopting the confirmed title or reconciling disk.
AutoTitleWriteOutcome ApplyAutoTitleWriteResult(
    PinTitleTracker& tracker,
    uint64_t gen,
    bool ok,
    uint64_t ver,
    uint64_t cached_store_ver,
    const std::string& pin_id,
    std::string expected_url,
    std::string title,
    const base::DictValue& applied,
    base::DictValue* cached_pin);

bool ShouldClearPinFolderAfterRead(
    const std::string& pin_folder,
    const std::string& pin_space,
    const std::map<std::string, std::string>& folder_spaces,
    const base::DictValue* disk_pin);

struct FavoriteReleaseReceipt {
  FavoriteReleaseReceipt();
  FavoriteReleaseReceipt(const FavoriteReleaseReceipt&) = delete;
  FavoriteReleaseReceipt& operator=(const FavoriteReleaseReceipt&) = delete;
  FavoriteReleaseReceipt(FavoriteReleaseReceipt&&) noexcept;
  FavoriteReleaseReceipt& operator=(FavoriteReleaseReceipt&&) noexcept;
  ~FavoriteReleaseReceipt();

  bool claimed = false;
  base::DictValue removed_favorite;
  std::optional<base::DictValue> removed_tombstone;
  std::string removed_prev_id;
  int removed_index = 0;
};

base::DictValue BuildFavoriteReleasePatch(const std::string& fav_id,
                                          const std::string& pin_id,
                                          const std::string& url,
                                          const std::string& title,
                                          const std::string& persist_space,
                                          const std::string& folder_id,
                                          bool pinned);

FavoriteReleaseReceipt ParseFavoriteReleaseApplied(
    const std::string& fav_id,
    bool ok,
    const base::DictValue& applied,
    const base::DictValue& fallback_favorite,
    size_t fallback_slot);

base::DictValue BuildFavoriteReleaseCompensationPatch(
    const std::string& fav_id,
    base::DictValue removed_favorite,
    std::optional<base::DictValue> removed_tombstone,
    const std::string& removed_prev_id,
    int removed_index,
    const std::string& pre_created_pin_id);

void ClearGlobalPinTxnStateForProfile(const std::string& profile_id);
void ErasePinTxnTombstone(const std::string& profile_id,
                          const std::string& pin_id);

bool ClaimRemovedArchivedTabBackup(const base::DictValue& applied,
                                   const std::string& archive_id,
                                   base::DictValue* backup_item,
                                   std::string* restore_url,
                                   std::string* archived_space_id);

std::optional<base::DictValue> BuildArchivedTabCompensationPatch(
    const base::DictValue& applied,
    const std::string& archive_id,
    base::DictValue backup_item);
}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SYNC_PIN_TRANSACTIONS_H_
