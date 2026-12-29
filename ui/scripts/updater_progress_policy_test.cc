// Offline unit test for the update-progress wire between zan-updater's status
// file and the UI: the states that mean "still working", and what a held
// check.lock may and may not overwrite.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "chrome/browser/ui/zan/zan_updater_policy.h"

namespace {

int g_checks = 0;

void Check(bool ok, const char* what) {
  ++g_checks;
  if (!ok) {
    std::fprintf(stderr, "UPDATER_PROGRESS_POLICY_FAIL: %s\n", what);
    std::exit(1);
  }
}

zan::UpdateStatusInfo WithState(const std::string& state) {
  zan::UpdateStatusInfo info;
  info.state = state;
  info.available_version = "0.4.0";
  info.downloaded_bytes = 1002676;
  info.total_bytes = 2387324;
  info.message = "kept";
  return info;
}

}  // namespace

int main() {
  // The updater's progress states reach the UI under their own names.
  Check(zan::NormalizeUpdateState("downloading") == "downloading",
        "downloading passes through");
  Check(zan::NormalizeUpdateState("installing") == "installing",
        "installing passes through");
  Check(zan::NormalizeUpdateState("no-such-state") == "idle",
        "unknown states still collapse to idle");

  Check(zan::IsUpdateInProgressState("checking"), "checking is in progress");
  Check(zan::IsUpdateInProgressState("downloading"),
        "downloading is in progress");
  Check(zan::IsUpdateInProgressState("installing"),
        "installing is in progress");
  for (const char* done : {"ready", "up-to-date", "error", "idle",
                           "unsupported"}) {
    Check(!zan::IsUpdateInProgressState(done), "settled states are not");
  }

  // A held check.lock never hides the updater's own progress or a staged
  // update, and turns every older result into "checking".
  for (const char* kept : {"downloading", "installing", "ready"}) {
    zan::UpdateStatusInfo info = WithState(kept);
    zan::ApplyUpdateCheckLockHeld(info);
    Check(info.state == kept, "progress and ready survive a held lock");
    Check(info.message == "kept" && info.downloaded_bytes == 1002676 &&
              info.total_bytes == 2387324,
          "their fields are left as read");
  }
  for (const char* stale : {"up-to-date", "error", "idle", "checking"}) {
    zan::UpdateStatusInfo info = WithState(stale);
    zan::ApplyUpdateCheckLockHeld(info);
    Check(info.state == "checking", "older results read as checking");
    Check(!info.message.empty() && info.message != "kept",
          "with the running-check message");
  }

  // A status still saying the updater is working is believed while it is
  // fresh and read as an error to try again once it has gone unwritten too
  // long; the limit depends on how often that state is rewritten.
  struct Stale {
    const char* state;
    int64_t limit;
  };
  for (const Stale& c :
       {Stale{"checking", zan::kUpdateCheckingStaleSeconds},
        Stale{"downloading", zan::kUpdateDownloadingStaleSeconds},
        Stale{"installing", zan::kUpdateInstallingStaleSeconds}}) {
    for (int64_t fresh : {int64_t{-1}, int64_t{0}, c.limit}) {
      zan::UpdateStatusInfo info = WithState(c.state);
      zan::SettleStaleUpdateProgress(info, fresh);
      Check(info.state == c.state && info.message == "kept" &&
                info.downloaded_bytes == 1002676,
            "fresh or unknown-age progress is left as read");
    }
    zan::UpdateStatusInfo info = WithState(c.state);
    zan::SettleStaleUpdateProgress(info, c.limit + 1);
    Check(info.state == "error" && !info.message.empty() &&
              info.message != "kept",
          "stale progress reads as an error");
    Check(info.downloaded_bytes == 0 && info.total_bytes == 0,
          "with no progress left to show");
    Check(!zan::IsUpdateInProgressState(info.state),
          "so the host stops polling and the UI offers Check again");
  }
  Check(zan::kUpdateInstallingStaleSeconds > zan::kUpdateDownloadingStaleSeconds,
        "an install is written once and may run long");
  for (const char* settled : {"ready", "up-to-date", "error", "idle",
                              "unsupported"}) {
    zan::UpdateStatusInfo info = WithState(settled);
    zan::SettleStaleUpdateProgress(info, 1000000);
    Check(info.state == settled && info.message == "kept",
          "settled states are left as read however old");
  }

  // macOS App Translocation path resolution policy:
  // 1. Translocated bundle with a resolved real /Applications/Zan.app uses the
  //    real install root/relaunch target while keeping running_bundle_dir.
  const std::string trans_app =
      "/private/var/folders/4x/abc/T/AppTranslocation/UUID-1/d/Zan.app";
  const std::string trans_exe = trans_app + "/Contents/MacOS";
  Check(zan::IsMacReadOnlyOrTranslocatedPath(trans_app),
        "AppTranslocation path is detected");
  Check(zan::IsMacReadOnlyOrTranslocatedPath("/Volumes/Zan 0.5.3/Zan.app"),
        "/Volumes path is detected");
  Check(!zan::IsMacReadOnlyOrTranslocatedPath("/Applications/Zan.app"),
        "/Applications/Zan.app is writable location");

  Check(zan::IsUsableMacOriginalBundle("/Applications/Zan.app"),
        "/Applications/Zan.app is usable original bundle");
  Check(!zan::IsUsableMacOriginalBundle("/Volumes/Zan 0.5.3/Zan.app"),
        "/Volumes original bundle is rejected");
  Check(!zan::IsUsableMacOriginalBundle(trans_app),
        "nested AppTranslocation original bundle is rejected");
  Check(!zan::IsUsableMacOriginalBundle("/Applications/Zan"),
        "non-.app original bundle is rejected");
  Check(!zan::IsUsableMacOriginalBundle("/.app"),
        "root .app is rejected");

  {
    const zan::ResolvedUpdaterPaths p = zan::ResolveUpdaterPaths(
        trans_exe, /*is_macos=*/true, "", "/Applications/Zan.app");
    Check(p.install_root == "/Applications/Zan.app",
          "translocated bundle adopts resolved /Applications/Zan.app");
    Check(p.bundle_dir == "/Applications/Zan.app",
          "bundle_dir adopts resolved /Applications/Zan.app");
    Check(p.relaunch_target == "/Applications/Zan.app",
          "relaunch_target adopts resolved /Applications/Zan.app");
    Check(p.running_bundle_dir == trans_app,
          "running_bundle_dir preserves translocated bundle for process check");
    Check(p.updater_exe == trans_exe + "/zan-updater",
          "updater_exe stays inside running bundle");
    Check(p.version_file == trans_app + "/Contents/Resources/zan-version.json",
          "version_file stays inside running bundle");
  }

  // 2. Translocated bundle whose original path is on /Volumes/ (DMG) or empty
  //    keeps the translocated path so zan-updater reports readonly_install.
  for (const char* bad_orig :
       {"", "/Volumes/Zan 0.5.3/Zan.app",
        "/private/var/folders/4x/abc/T/AppTranslocation/UUID-2/d/Zan.app",
        "/Applications/NotABundle"}) {
    const zan::ResolvedUpdaterPaths p = zan::ResolveUpdaterPaths(
        trans_exe, /*is_macos=*/true, "", bad_orig);
    Check(p.install_root == trans_app && p.relaunch_target == trans_app,
          "unusable original bundle falls back to translocated path");
    Check(p.running_bundle_dir == trans_app,
          "running_bundle_dir stays translocated path");
  }

  // 3. Normal non-translocated /Applications/Zan.app ignores any override.
  {
    const zan::ResolvedUpdaterPaths p = zan::ResolveUpdaterPaths(
        "/Applications/Zan.app/Contents/MacOS", /*is_macos=*/true, "",
        "/Users/test/Other.app");
    Check(p.install_root == "/Applications/Zan.app" &&
              p.relaunch_target == "/Applications/Zan.app" &&
              p.running_bundle_dir == "/Applications/Zan.app",
          "non-translocated bundle is never redirected");
  }

  // In-flight update status merge policy:
  // 1. During "checking", a non-empty current_version from the polled file is
  //    adopted immediately without disturbing state/message.
  {
    zan::UpdateStatusInfo cached;
    cached.state = "checking";
    zan::UpdateStatusInfo polled;
    polled.state = "checking";
    polled.current_version = "0.6.7";
    polled.message = "background";
    Check(zan::ApplyInFlightUpdateStatus(cached, polled),
          "in-flight checking adopts newly loaded current_version");
    Check(cached.current_version == "0.6.7" && cached.state == "checking" &&
              cached.message.empty(),
          "only current_version is updated while checking");
    Check(!zan::ApplyInFlightUpdateStatus(cached, polled),
          "repeat checking poll with same current_version is a no-op");
  }

  // 2. Non-progress states observed during an in-flight poll never settle
  //    cached.state early, but still adopt a newly loaded current_version.
  {
    zan::UpdateStatusInfo cached;
    cached.state = "checking";
    zan::UpdateStatusInfo polled;
    polled.state = "up-to-date";
    polled.current_version = "0.6.7";
    Check(zan::ApplyInFlightUpdateStatus(cached, polled),
          "in-flight settled-file poll adopts current_version");
    Check(cached.state == "checking" && cached.current_version == "0.6.7",
          "in-flight poll keeps checking state until check finishes");
  }

  // 3. An empty current_version in a polled snapshot never wipes an already
  //    loaded non-empty current_version (neither while checking nor while
  //    downloading/installing).
  {
    zan::UpdateStatusInfo cached;
    cached.state = "checking";
    cached.current_version = "0.6.7";
    zan::UpdateStatusInfo empty_checking;
    empty_checking.state = "checking";
    Check(!zan::ApplyInFlightUpdateStatus(cached, empty_checking),
          "empty current_version while checking does not overwrite or push");
    Check(cached.current_version == "0.6.7",
          "cached current_version survives empty checking poll");

    zan::UpdateStatusInfo dl = WithState("downloading");
    dl.current_version.clear();
    Check(zan::ApplyInFlightUpdateStatus(cached, dl),
          "downloading transition still pushes");
    Check(cached.state == "downloading" && cached.current_version == "0.6.7",
          "downloading poll with empty current_version preserves loaded version");
  }

  // 4. During downloading/installing, a current_version change alone triggers
  //    a snapshot push even if all progress fields are identical.
  {
    zan::UpdateStatusInfo cached = WithState("downloading");
    cached.current_version.clear();
    zan::UpdateStatusInfo polled = cached;
    polled.current_version = "0.6.7";
    Check(zan::ApplyInFlightUpdateStatus(cached, polled),
          "downloading poll detects current_version change");
    Check(cached.current_version == "0.6.7",
          "downloading poll stores new current_version");
    Check(!zan::ApplyInFlightUpdateStatus(cached, polled),
          "identical downloading poll is a no-op");
  }

  // 5. ApplyLoadedUpdateStatus and ApplyFinishedUpdateCheckStatus preserve
  //    non-empty current_version when incoming omits it.
  {
    zan::UpdateStatusInfo cached;
    cached.state = "idle";
    cached.current_version = "0.6.7";

    zan::UpdateStatusInfo loaded;
    loaded.state = "idle";
    Check(!zan::ApplyLoadedUpdateStatus(cached, loaded),
          "loaded poll with empty version and same state is a no-op");
    Check(cached.current_version == "0.6.7",
          "loaded poll preserves non-empty current_version");

    loaded.state = "up-to-date";
    Check(zan::ApplyLoadedUpdateStatus(cached, loaded),
          "loaded poll with state change pushes");
    Check(cached.state == "up-to-date" && cached.current_version == "0.6.7",
          "loaded state transition preserves non-empty current_version");

    zan::UpdateStatusInfo finished;
    finished.state = "error";
    finished.message = "offline";
    zan::ApplyFinishedUpdateCheckStatus(cached, finished);
    Check(cached.state == "error" && cached.current_version == "0.6.7" &&
              cached.message == "offline",
          "finished check preserves non-empty current_version");
  }

  std::printf("UPDATER_PROGRESS_POLICY_PASS checks=%d\n", g_checks);
  return 0;
}
