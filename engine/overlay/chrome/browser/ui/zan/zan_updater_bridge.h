#ifndef CHROME_BROWSER_UI_ZAN_ZAN_UPDATER_BRIDGE_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_UPDATER_BRIDGE_H_

#include <string>

#include "base/files/file_path.h"
#include "base/values.h"
#include "chrome/browser/ui/zan/zan_updater_policy.h"

namespace zan {

// Resolves Zan's User Data root directory (the parent of Profile directories).
base::FilePath GetZanUserDataDir();

// Resolves the directory containing the running Chromium executable.
base::FilePath GetZanExecutableDir();

// Reads and caches the packaged bundle's `zan-version.json` version once per
// process (empty string for unpackaged development builds). Safe to call on
// the UI thread without triggering Chromium's blocking-call DCHECK.
const std::string& GetBundledZanVersion();

// Blocking helper (call on ThreadPool with MayBlock): reads
// `<UserData>/updates/status.json` and `<bundle>/zan-version.json`.
UpdateStatusInfo ReadUpdateStatusBlocking(const base::FilePath& user_data_dir,
                                          const base::FilePath& exe_dir);

// The same read while this process waits for the `zan-updater check` it
// launched: the updater is known to be running, so `check.lock` is not probed
// (the probe takes the lock for an instant, which a starting updater's own
// non-blocking attempt could lose to).
UpdateStatusInfo ReadInFlightUpdateStatusBlocking(
    const base::FilePath& user_data_dir,
    const base::FilePath& exe_dir);

// Blocking helper (call on ThreadPool with MayBlock): runs sibling
// `zan-updater check --force ...` (if packaged) and reloads `status.json`.
UpdateStatusInfo RunCheckForUpdatesBlocking(const base::FilePath& user_data_dir,
                                            const base::FilePath& exe_dir);

// Blocking helper (call on ThreadPool with MayBlock + BEST_EFFORT): checks
// whether a periodic background update check is due and, if so, spawns a
// detached `zan-updater check --min-interval 4h ...` without waiting for exit.
// Returns true iff a new background updater process was spawned.
bool LaunchBackgroundUpdateCheckIfDue(const base::FilePath& user_data_dir,
                                      const base::FilePath& exe_dir);

// Spawns detached `zan-updater relaunch --wait-pid <pid> ...` to apply any
// pending update after browser exit and relaunch `ZanLauncher.exe` (Windows)
// or `Zan.app` (macOS). Returns true if the helper was launched cleanly.
bool LaunchUpdaterRelaunch(const base::FilePath& user_data_dir,
                           const base::FilePath& exe_dir);

// Serializes `UpdateStatusInfo` into the snapshot / RPC dict format.
base::DictValue UpdateStatusToDict(const UpdateStatusInfo& info);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_UPDATER_BRIDGE_H_
