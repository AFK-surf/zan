#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SYNC_BRIDGE_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SYNC_BRIDGE_H_

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "base/feature_list.h"
#include "base/files/file_path.h"
#include "base/functional/callback.h"
#include "base/time/time.h"
#include "base/values.h"
#include "chrome/browser/ui/zan/zan_sync_install_policy.h"
#include "chrome/browser/ui/zan/zan_sync_policy.h"

namespace zan {

// Feature gate isolating PDR-014/016 multi-profile install-wide sync bridging.
// Disabled by default until Part 1B/Part 2 end-to-end validation completes;
// toggleable via `--enable-features=ZanMultiProfileSync`.
BASE_DECLARE_FEATURE(kZanMultiProfileSync);
bool IsMultiProfileSyncEnabled();

// All `*Blocking` helpers below perform disk I/O or subprocess execution and
// MUST be called only on a ThreadPool task runner with `base::MayBlock()`.

// Reads OAuth client configuration (`googleOAuthClientId` and
// `googleOAuthClientSecret`) from `<bundle>/zan-version.json`. Never logs any
// secret values.
SyncOAuthConfig ReadSyncOAuthConfigBlocking(const base::FilePath& exe_dir);

// Pure local read of
// `<UserData>/sync/profiles/<profile>/{status.json,inbox.json}` without
// spawning `zan-sync`. Invalid `profile_id` fails closed with an error state.
// Note: Chromium profile directory names like `"Profile 1"` must be mapped to a
// valid lowercase `[a-z0-9._-]` slug by Step 3b before calling these helpers.
SyncStatusInfo ReadSyncStatusBlocking(const base::FilePath& user_data_dir,
                                      const base::FilePath& exe_dir,
                                      std::string_view profile_id,
                                      bool enabled,
                                      bool allow_avatar_read = false);

// Pure local read of `<UserData>/sync/profiles/<profile>/inbox.json`
// (`other_devices[]` and `synced_scopes[]`). Invalid `profile_id` returns empty.
SyncInboxInfo ReadSyncInboxBlocking(const base::FilePath& user_data_dir,
                                    std::string_view profile_id);

struct SyncInboxSpacesReadResult {
  SyncInboxSpacesReadResult();
  SyncInboxSpacesReadResult(SyncInboxSpacesReadResult&&);
  SyncInboxSpacesReadResult& operator=(SyncInboxSpacesReadResult&&);
  ~SyncInboxSpacesReadResult();
  // True iff `inbox.json` was missing (`has_spaces == false`) or parsed cleanly
  // without secret keys / syntax errors / mistyped `"spaces"`.
  bool ok = true;
  bool has_spaces = false;
  std::string error;
  base::DictValue spaces;
};

// Pure local read of the `"spaces"` object from
// `<UserData>/sync/profiles/<profile>/inbox.json`. Strictly distinguishes
// missing/empty (`ok == true, has_spaces == false`) from unreadable, corrupt,
// secret-bearing, or mistyped payloads (`ok == false`).
SyncInboxSpacesReadResult ReadSyncInboxSpacesBlocking(
    const base::FilePath& user_data_dir,
    std::string_view profile_id);

// Dedicated ZanSharedStore origin ID for sync writes (prevents echo loops).
static_assert(sizeof(uintptr_t) >= 8,
              "Zan desktop sync requires 64-bit uintptr_t");
inline constexpr uintptr_t kSyncStoreOriginId = 0x5A414E53594E4301ULL;

// Reads/writes per-profile `syncPrefs` stored in `ZanSharedStore`
// (`profiles/<id>.json`). Defaults to all-off when absent.
SyncPrefs SyncPrefsFromProfileDict(const base::DictValue* profile_dict,
                                   const std::string& profile_id);
base::DictValue SyncPrefsToDict(const SyncPrefs& prefs);

// Atomically writes `outbox_json` (temp file + atomic rename) to
// `<UserData>/sync/profiles/<profile>/outbox.json`. Fails closed on invalid
// `profile_id`, invalid/overly-deep JSON, or payloads containing secret field
// names (`access_token`, `refresh_token`, `client_secret`, `id_token`,
// `authorization`).
bool WriteSyncOutboxBlocking(const base::FilePath& user_data_dir,
                             std::string_view profile_id,
                             std::string_view outbox_json);

// Runs sibling `zan-sync` (`Contents/MacOS/zan-sync` on macOS, `zan-sync.exe`
// on Windows) with bounded timeout (`login` 180s, `sync` 120s,
// `logout`/`delete-remote`/`status` 30s when `timeout` is non-positive), then
// reloads `<UserData>/sync/profiles/<profile>/{status.json,inbox.json}`.
// When `subcommand == "sync"` and `scopes_csv` is empty (all categories off),
// skips spawning `zan-sync` and returns the current local status directly.
// OAuth credentials are passed exclusively via child process environment
// variables (`ZAN_SYNC_GOOGLE_CLIENT_ID`, `ZAN_SYNC_GOOGLE_CLIENT_SECRET`),
// never on the command line.
// When `subcommand == "delete-remote"`, `confirm` must be true and
// `expected_email` must be a valid non-empty single-`@` email (passed as
// `--expected-email <email>`); otherwise fails closed without spawning.
// State values shared between `RunSyncCommandBlocking` and the UI-thread
// `on_auth_url` handler for `login --no-browser` in-Zan OAuth tab opening.
inline constexpr int kAuthUrlOpenPending = 0;
inline constexpr int kAuthUrlOpenSucceeded = 1;
inline constexpr int kAuthUrlOpenRejected = 2;

using OAuthLaunchCallback = base::OnceCallback<void(
    std::string auth_url,
    std::shared_ptr<std::atomic<int>> open_state)>;

// Validates `--zan-sync-loopback-base` on the current process (if present)
// BEFORE any disk mutation (`outbox.json`) or helper spawn. Returns true when
// either no loopback switch is set (`resolved_loopback_base` empty) or the
// switch is valid in a non-official build with an explicit `--user-data-dir`.
bool ValidateLoopbackSyncOverrideForCurrentProcess(
    const base::FilePath& user_data_dir,
    std::string* resolved_loopback_base = nullptr,
    std::string* error_message = nullptr);

SyncStatusInfo RunSyncCommandBlocking(
    std::string_view subcommand,
    const base::FilePath& user_data_dir,
    const base::FilePath& exe_dir,
    std::string_view profile_id,
    std::string_view scopes_csv,
    bool confirm,
    base::TimeDelta timeout = base::TimeDelta(),
    bool enabled = true,
    std::string_view expected_email = {},
    std::shared_ptr<std::atomic<bool>> cancel_flag = nullptr,
    OAuthLaunchCallback on_auth_url = {},
    bool allow_avatar_read = false,
    const SyncInstallArgs& install_args = {},
    const SyncMoveSpaceArgs& move_args = {},
    const SyncStagedSwitchArgs& staged_args = {});

// Serializes `SyncStatusInfo` + per-category `SyncPrefs` into the snapshot /
// RPC dict format (`syncStatus`).
base::DictValue SyncStatusToDict(const SyncStatusInfo& info,
                                 const SyncPrefs& prefs = SyncPrefs{});

// Serializes `OtherDeviceInfo` entries into the snapshot / RPC list format.
base::ListValue OtherDevicesToList(const std::vector<OtherDeviceInfo>& devices);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SYNC_BRIDGE_H_
