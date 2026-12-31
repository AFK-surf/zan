#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SYNC_DATA_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SYNC_DATA_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "base/files/file_path.h"
#include "base/values.h"
#include "chrome/browser/ui/zan/zan_sync_install_policy.h"
#include "chrome/browser/ui/zan/zan_sync_policy.h"

class Profile;

namespace zan {

struct SyncOpenTabInput {
  std::string title;
  std::string url;
  std::string space_id;
  std::string favicon_url;
  bool pinned = false;
  int64_t last_active_ms = 0;
};

struct SyncStoreSnapshotInput {
  SyncStoreSnapshotInput();
  SyncStoreSnapshotInput(SyncStoreSnapshotInput&&);
  SyncStoreSnapshotInput& operator=(SyncStoreSnapshotInput&&);
  ~SyncStoreSnapshotInput();

  std::string profile_id;
  std::string account_email;
  std::string device_id;
  std::string device_name;
  std::string app_version;
  int64_t now_ms = 0;
  SyncPrefs prefs;
  base::ListValue spaces;
  base::ListValue favorites;
  base::ListValue folders;
  base::ListValue pinned_tabs;
  base::ListValue archived_tabs;
  base::ListValue boosts;
  // Persisted `syncTombstones` dicts from `global.json` and `profiles/<id>.json`.
  base::DictValue global_tombstones;
  base::DictValue profile_tombstones;
  std::vector<SyncOpenTabInput> open_tabs;
  // Optional adapter exports (omitted when disabled or not yet loaded).
  std::optional<base::ListValue> history_visits;
  std::optional<base::ListValue> history_deletes;
  std::optional<base::DictValue> bookmarks;
  std::optional<base::DictValue> extensions;
};

struct SyncInboxData {
  SyncInboxData();
  SyncInboxData(SyncInboxData&&);
  SyncInboxData& operator=(SyncInboxData&&);
  ~SyncInboxData();

  bool ok = true;
  std::string error;
  SyncScopeMask synced_scopes;
  std::vector<OtherDeviceInfo> other_devices;
  bool has_spaces = false;
  bool has_history_visits = false;
  bool has_history_deletes = false;
  bool has_bookmarks = false;
  bool has_extensions = false;
  bool has_profile_index = false;
  base::DictValue spaces;
  base::ListValue history_visits;
  base::ListValue history_deletes;
  base::DictValue bookmarks;
  base::DictValue extensions;
  InboxProfileIndexDoc profile_index;
};

SyncInboxData ParseSyncInboxData(const base::DictValue& root,
                                 bool strict = false);

// Single-read strict parser for `sync` success paths (16 MiB cap).
SyncInboxData ReadSyncInboxStrictBlocking(const base::FilePath& user_data_dir,
                                          std::string_view profile_id);

// Collects open tabs across all normal windows belonging to `profile`'s
// original Profile (returns empty for OTR / Guest / System / shutting-down
// profiles). Filters URLs through `ShouldSyncUrl`.
std::vector<SyncOpenTabInput> CollectOpenTabsForProfile(Profile* profile);

// Builds an `outbox.json` string conforming to `sync/pion/core/src/schema.pion`
// (`OutboxDoc`) for Slice 1 (`ZanSharedStore` + open `tabs`). Uses
// `OPTIONS_OMIT_DOUBLE_TYPE_PRESERVATION` so integer timestamps never emit
// `.0`, validates exact 2^53-1 integer bounds before converting doubles, rebuilds
// canonical snake_case fields from local camelCase fields, filters URLs &
// favicons through `ShouldSyncUrl`, and preserves unknown fields.
std::string BuildSyncOutboxJson(const SyncStoreSnapshotInput& input);

// Validates and normalizes the entire `inbox_spaces` batch for PR 2b-2
// `MergeSyncedSpaces`, aligned with `sync/pion/core/src/schema.pion`
// (`parse_inbox_spaces`). Requires top-level `updated_at_ms` (exact non-neg
// safe integer) and all 6 required list keys (`spaces`, `favorites`,
// `folders`, `pinnedTabs`, `archivedTabs`, `boosts`). Fails closed
// (`std::nullopt`) on ANY mistyped collection, non-object item, missing/empty/
// non-UTF-8 `id`, explicit `updated_at_ms: null` or invalid `updated_at_ms`,
// invalid `order` (including on tombstones), invalid `deleted_at_ms` (`0`,
// negative, or non-integer; `deleted_at_ms: null` is live per `opt_null_i64`),
// or live `pinnedTabs` missing trimmed non-empty `url` / `space_id`.
std::optional<base::DictValue> PrepareSyncInboxSpacesPatch(
    const base::DictValue& inbox_spaces);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SYNC_DATA_H_
