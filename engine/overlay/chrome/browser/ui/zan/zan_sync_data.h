#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SYNC_DATA_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SYNC_DATA_H_

#include <cstdint>
#include <string>
#include <vector>

#include "base/values.h"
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
  std::vector<SyncOpenTabInput> open_tabs;
};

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

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SYNC_DATA_H_
