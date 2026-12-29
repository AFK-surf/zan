#ifndef CHROME_BROWSER_UI_ZAN_ZAN_UPDATER_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_UPDATER_POLICY_H_

#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace zan {

struct UpdateStatusInfo {
  std::string state = "idle";
  std::string current_version;
  std::string available_version;
  std::string layer;
  int64_t downloaded_bytes = 0;
  int64_t full_archive_bytes = 0;
  // Size of the download in progress while `state` is "downloading".
  int64_t total_bytes = 0;
  std::string checked_at;
  std::string message;
  std::string source;
};

// On-disk verified Layer B staged target (`updates/pending.json` + staged bundle
// on macOS, or `<install_root>/current.json` promoted version on Windows).
struct StagedAppTarget {
  bool valid = false;
  std::string version;
  std::string method;  // "delta" or "full"
  int64_t downloaded_bytes = 0;
  int64_t full_archive_bytes = 0;
  // A per-machine Setup left this very version half installed and the updater
  // staged it again to finish it (pending.json "resume"): offered although
  // bundle_version, read from the half-installed tree, already names it.
  bool resume = false;
};

inline std::string NormalizeUpdateState(std::string_view raw) {
  if (raw == "ready" || raw == "staged_app" || raw == "staged_shell") {
    return "ready";
  }
  if (raw == "up-to-date" || raw == "up_to_date") {
    return "up-to-date";
  }
  if (raw == "error" || raw == "manifest_expired" ||
      raw == "permission_required" || raw == "readonly_install") {
    return "error";
  }
  if (raw == "idle" || raw == "checking" || raw == "downloading" ||
      raw == "installing" || raw == "unsupported") {
    return std::string(raw);
  }
  return "idle";
}

// Applies a polled `ReadUpdateStatusBlocking` result to the sidebar's cached
// status. Preserves an already-loaded non-empty `current_version` if `incoming`
// omits it, and returns true iff any snapshot-visible field changed.
inline bool ApplyLoadedUpdateStatus(UpdateStatusInfo& cached,
                                    UpdateStatusInfo incoming) {
  if (incoming.current_version.empty() && !cached.current_version.empty()) {
    incoming.current_version = cached.current_version;
  }
  const bool changed =
      cached.total_bytes != incoming.total_bytes ||
      cached.state != incoming.state ||
      cached.current_version != incoming.current_version ||
      cached.available_version != incoming.available_version ||
      cached.layer != incoming.layer ||
      cached.downloaded_bytes != incoming.downloaded_bytes ||
      cached.full_archive_bytes != incoming.full_archive_bytes ||
      cached.checked_at != incoming.checked_at ||
      cached.message != incoming.message;
  if (!changed) {
    return false;
  }
  cached = std::move(incoming);
  return true;
}

// Applies an in-flight `ReadInFlightUpdateStatusBlocking` poll while a user-
// initiated `checkForUpdates` is running. Only the updater's active progress
// (`downloading` / `installing`) replaces progress fields (settlement belongs
// to `OnCheckForUpdatesFinished`), while a non-empty `current_version` is
// always adopted and never overwritten with empty. Returns true iff the cached
// status changed and warrants a snapshot push.
inline bool ApplyInFlightUpdateStatus(UpdateStatusInfo& cached,
                                      UpdateStatusInfo incoming) {
  if (incoming.state == "downloading" || incoming.state == "installing") {
    if (incoming.current_version.empty() && !cached.current_version.empty()) {
      incoming.current_version = cached.current_version;
    }
    const bool changed =
        cached.state != incoming.state ||
        cached.current_version != incoming.current_version ||
        cached.available_version != incoming.available_version ||
        cached.layer != incoming.layer ||
        cached.downloaded_bytes != incoming.downloaded_bytes ||
        cached.total_bytes != incoming.total_bytes;
    if (!changed) {
      return false;
    }
    cached = std::move(incoming);
    return true;
  }
  if (!incoming.current_version.empty() &&
      cached.current_version != incoming.current_version) {
    cached.current_version = std::move(incoming.current_version);
    return true;
  }
  return false;
}

// Applies the settled result of `RunCheckForUpdatesBlocking`, preserving an
// already-loaded non-empty `current_version` if `incoming` omits it.
inline void ApplyFinishedUpdateCheckStatus(UpdateStatusInfo& cached,
                                           UpdateStatusInfo incoming) {
  if (incoming.current_version.empty() && !cached.current_version.empty()) {
    incoming.current_version = cached.current_version;
  }
  cached = std::move(incoming);
}

// True while zan-updater is still working on an update: the host keeps reading
// `status.json` and passing what it says on to the UI.
inline bool IsUpdateInProgressState(std::string_view state) {
  return state == "checking" || state == "downloading" ||
         state == "installing";
}

// `check.lock` is held: zan-updater is running. What the status file says of
// its own progress ("downloading", "installing") or of a staged update
// ("ready") stands; anything else is an older run's result and reads as
// "checking".
inline void ApplyUpdateCheckLockHeld(UpdateStatusInfo& info) {
  if (info.state == "ready" || info.state == "downloading" ||
      info.state == "installing") {
    return;
  }
  info.state = "checking";
  info.message = "An update check is already running in the background.";
  info.source.clear();
}

// How long a status that says the updater is working may go unwritten before
// it is taken for one a dead run left behind. zan-updater writes "checking" as
// it starts, rewrites "downloading" as bytes arrive, and writes "installing"
// once before it applies a delta or unpacks a full archive.
inline constexpr int64_t kUpdateCheckingStaleSeconds = 120;
inline constexpr int64_t kUpdateDownloadingStaleSeconds = 120;
inline constexpr int64_t kUpdateInstallingStaleSeconds = 900;

inline constexpr int64_t kBackgroundCheckIntervalSec = 4 * 3600;
inline constexpr int64_t kBackgroundSpawnCooldownSec = 15 * 60;

// Parses an RFC 3339 UTC/offset timestamp (e.g. "2026-12-23T02:05:29Z",
// "2026-12-23T02:05:29.123456Z", "2026-12-23T10:05:29+08:00") into seconds
// since the Unix epoch (1970-01-01T00:00:00Z). Pure C++20, no platform deps.
inline std::optional<int64_t> ParseRfc3339UtcEpochSeconds(
    std::string_view raw) {
  if (raw.size() < 20) {
    return std::nullopt;
  }
  auto parse_digits = [&](size_t pos, size_t count, int& out) -> bool {
    if (pos + count > raw.size()) {
      return false;
    }
    int val = 0;
    for (size_t i = 0; i < count; ++i) {
      const char ch = raw[pos + i];
      if (ch < '0' || ch > '9') {
        return false;
      }
      val = val * 10 + (ch - '0');
    }
    out = val;
    return true;
  };
  int year = 0;
  int month = 0;
  int day = 0;
  int hour = 0;
  int minute = 0;
  int second = 0;
  if (!parse_digits(0, 4, year) || raw[4] != '-' ||
      !parse_digits(5, 2, month) || raw[7] != '-' ||
      !parse_digits(8, 2, day) || (raw[10] != 'T' && raw[10] != 't') ||
      !parse_digits(11, 2, hour) || raw[13] != ':' ||
      !parse_digits(14, 2, minute) || raw[16] != ':' ||
      !parse_digits(17, 2, second)) {
    return std::nullopt;
  }
  if (month < 1 || month > 12 || hour < 0 || hour > 23 || minute < 0 ||
      minute > 59 || second < 0 || second > 59) {
    return std::nullopt;
  }
  const bool is_leap = (year % 4 == 0 && (year % 100 != 0 || year % 400 == 0));
  int max_day = 31;
  switch (month) {
    case 2:
      max_day = is_leap ? 29 : 28;
      break;
    case 4:
    case 6:
    case 9:
    case 11:
      max_day = 30;
      break;
    default:
      max_day = 31;
      break;
  }
  if (day < 1 || day > max_day) {
    return std::nullopt;
  }
  size_t idx = 19;
  if (idx < raw.size() && raw[idx] == '.') {
    ++idx;
    const size_t frac_start = idx;
    while (idx < raw.size() && raw[idx] >= '0' && raw[idx] <= '9') {
      ++idx;
    }
    if (idx == frac_start) {
      return std::nullopt;
    }
  }
  if (idx >= raw.size()) {
    return std::nullopt;
  }
  int64_t tz_offset_sec = 0;
  if (raw[idx] == 'Z' || raw[idx] == 'z') {
    ++idx;
  } else if (raw[idx] == '+' || raw[idx] == '-') {
    const int64_t sign = (raw[idx] == '+') ? 1 : -1;
    ++idx;
    int tz_hour = 0;
    int tz_min = 0;
    if (idx + 5 != raw.size() || raw[idx + 2] != ':' ||
        !parse_digits(idx, 2, tz_hour) || !parse_digits(idx + 3, 2, tz_min) ||
        tz_hour > 23 || tz_min > 59) {
      return std::nullopt;
    }
    tz_offset_sec = sign * (static_cast<int64_t>(tz_hour) * 3600 +
                            static_cast<int64_t>(tz_min) * 60);
    idx += 5;
  } else {
    return std::nullopt;
  }
  if (idx != raw.size()) {
    return std::nullopt;
  }

  // Howard Hinnant's civil-from-days inverse (Gregorian calendar).
  const int64_t y = static_cast<int64_t>(year) - (month <= 2 ? 1 : 0);
  const int64_t era = (y >= 0 ? y : y - 399) / 400;
  const uint32_t yoe = static_cast<uint32_t>(y - era * 400);
  const uint32_t m_adj = static_cast<uint32_t>(month + (month > 2 ? -3 : 9));
  const uint32_t doy = (153 * m_adj + 2) / 5 + static_cast<uint32_t>(day) - 1;
  const uint32_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  const int64_t days = era * 146097 + static_cast<int64_t>(doe) - 719468;
  const int64_t local_sec =
      days * 86400 + static_cast<int64_t>(hour) * 3600 +
      static_cast<int64_t>(minute) * 60 + static_cast<int64_t>(second);
  return local_sec - tz_offset_sec;
}

// Exponential backoff for persistent `error` states: 15m -> 30m -> 60m ->
// 120m -> 240m (capped at `kBackgroundCheckIntervalSec`).
inline int64_t BackgroundErrorRetryCooldownSeconds(
    int consecutive_error_spawns) {
  if (consecutive_error_spawns <= 1) {
    return kBackgroundSpawnCooldownSec;
  }
  const int shift = (consecutive_error_spawns - 1) > 4
                        ? 4
                        : (consecutive_error_spawns - 1);
  const int64_t cooldown = kBackgroundSpawnCooldownSec << shift;
  return cooldown > kBackgroundCheckIntervalSec ? kBackgroundCheckIntervalSec
                                                : cooldown;
}

// Updates the consecutive `error`-retry counter. Resets to 0 only on explicit
// success (`ready` or `up-to-date`) so in-progress states (`checking`,
// `downloading`, `installing`) observed by interleaved ticks or other windows
// during a slow retry never wipe the backoff counter.
inline int NextBackgroundErrorSpawns(std::string_view state,
                                     int current_error_spawns,
                                     bool spawned) {
  if (state == "ready" || state == "up-to-date") {
    return 0;
  }
  const int clamped =
      current_error_spawns < 0
          ? 0
          : (current_error_spawns > 8 ? 8 : current_error_spawns);
  if (spawned && state == "error") {
    return clamped < 8 ? clamped + 1 : 8;
  }
  return clamped;
}

// Decides whether the long-running browser should spawn a detached background
// `zan-updater check --min-interval 4h`. Guards against spawning while an
// update is staged/in-progress/unsupported, enforces an in-process cooldown
// (with exponential backoff up to 4h for persistent `error` states), and skips
// forking while `status.checked_at` (or `status.json` mtime fallback for
// `up-to-date`) is within `kBackgroundCheckIntervalSec`.
inline bool ShouldTriggerBackgroundUpdateCheck(
    const UpdateStatusInfo& status,
    bool check_lock_held,
    int64_t now_epoch_sec,
    int64_t status_file_age_sec,
    int64_t last_spawn_mono_sec,
    int64_t now_mono_sec,
    int consecutive_error_spawns = 0) {
  if (check_lock_held || status.state == "ready" ||
      status.state == "unsupported" || IsUpdateInProgressState(status.state)) {
    return false;
  }
  const int64_t effective_cooldown_sec =
      (status.state == "error")
          ? BackgroundErrorRetryCooldownSeconds(consecutive_error_spawns)
          : kBackgroundSpawnCooldownSec;
  if (last_spawn_mono_sec >= 0 && now_mono_sec >= last_spawn_mono_sec &&
      (last_spawn_mono_sec >
           (std::numeric_limits<int64_t>::max)() - effective_cooldown_sec ||
       now_mono_sec < last_spawn_mono_sec + effective_cooldown_sec)) {
    return false;
  }
  // `zan-updater` does not advance `state.json`'s `lastCheckAt` on failure, so
  // the host applies exponential backoff (15m -> 30m -> 60m -> 120m -> 4h cap)
  // for persistent `error` states instead of repeatedly retrying every 15m.
  if (status.state == "error") {
    return true;
  }
  if (const std::optional<int64_t> checked_epoch =
          ParseRfc3339UtcEpochSeconds(status.checked_at)) {
    const int64_t checked = *checked_epoch;
    if (now_epoch_sec >= checked &&
        (checked > (std::numeric_limits<int64_t>::max)() -
                       kBackgroundCheckIntervalSec ||
         now_epoch_sec < checked + kBackgroundCheckIntervalSec)) {
      return false;
    }
    return true;
  }
  if (status.state == "up-to-date" && status_file_age_sec >= 0 &&
      status_file_age_sec < kBackgroundCheckIntervalSec) {
    return false;
  }
  return true;
}

// For a status read while no updater was seen running (`check.lock` free): one
// still saying the updater is working, last written `seconds_since_written`
// ago (negative: not known), is left as it is while fresh (a run that finished
// between the two reads: the next read has its result) and read as an error
// to try again once stale (a run that died). Never applied to a running
// updater's progress.
inline void SettleStaleUpdateProgress(UpdateStatusInfo& info,
                                      int64_t seconds_since_written) {
  int64_t limit = 0;
  if (info.state == "checking") {
    limit = kUpdateCheckingStaleSeconds;
  } else if (info.state == "downloading") {
    limit = kUpdateDownloadingStaleSeconds;
  } else if (info.state == "installing") {
    limit = kUpdateInstallingStaleSeconds;
  } else {
    return;
  }
  if (seconds_since_written < 0 || seconds_since_written <= limit) {
    return;
  }
  info.state = "error";
  info.message = "The last update did not finish. Check again.";
  info.source.clear();
  info.downloaded_bytes = 0;
  info.total_bytes = 0;
}

inline std::string NormalizeUpdateLayer(std::string_view raw) {
  if (raw == "delta" || raw == "shell" || raw == "full") {
    return std::string(raw);
  }
  if (raw == "installer") {
    return "full";
  }
  return std::string();
}

// SemVer 2.0.0 comparison (`major.minor.patch` + dot-separated prerelease
// identifiers with unbounded digit-string numeric comparison so arbitrary
// numeric prereleases like `preview.99999999999999 < preview.100000000000000`
// match Go's `manifest.CompareSemver` without integer overflow).
inline int CompareSemverSimple(std::string_view a, std::string_view b) {
  auto is_all_digits = [](std::string_view tok) -> bool {
    if (tok.empty()) {
      return false;
    }
    for (char ch : tok) {
      if (ch < '0' || ch > '9') {
        return false;
      }
    }
    return true;
  };
  auto compare_numeric_tokens = [](std::string_view x,
                                   std::string_view y) -> int {
    while (x.size() > 1 && x.front() == '0') {
      x.remove_prefix(1);
    }
    while (y.size() > 1 && y.front() == '0') {
      y.remove_prefix(1);
    }
    if (x.size() != y.size()) {
      return x.size() < y.size() ? -1 : 1;
    }
    if (x == y) {
      return 0;
    }
    return x < y ? -1 : 1;
  };
  auto parse = [&](std::string_view s, std::string_view& maj,
                   std::string_view& min, std::string_view& pat,
                   std::string_view& pre) -> bool {
    if (!s.empty() && (s.front() == 'v' || s.front() == 'V')) {
      s.remove_prefix(1);
    }
    if (const size_t plus = s.find('+'); plus != std::string_view::npos) {
      s = s.substr(0, plus);
    }
    const size_t dash = s.find('-');
    pre = (dash != std::string_view::npos) ? s.substr(dash + 1)
                                           : std::string_view();
    std::string_view core =
        (dash != std::string_view::npos) ? s.substr(0, dash) : s;
    std::string_view parts[3] = {"0", "0", "0"};
    int idx = 0;
    size_t pos = 0;
    while (pos < core.size() && idx < 3) {
      const size_t dot = core.find('.', pos);
      const std::string_view tok = dot == std::string_view::npos
                                       ? core.substr(pos)
                                       : core.substr(pos, dot - pos);
      if (!is_all_digits(tok)) {
        return false;
      }
      if (idx == 0) {
        parts[0] = tok;
      } else if (idx == 1) {
        parts[1] = tok;
      } else {
        parts[2] = tok;
      }
      ++idx;
      if (dot == std::string_view::npos) {
        break;
      }
      pos = dot + 1;
    }
    if (idx < 2 || (pos < core.size() && core.find('.', pos) != std::string_view::npos && idx == 3)) {
      return false;
    }
    maj = parts[0];
    min = parts[1];
    pat = parts[2];
    return true;
  };
  std::string_view a0, a1, a2, apre;
  std::string_view b0, b1, b2, bpre;
  if (!parse(a, a0, a1, a2, apre) || !parse(b, b0, b1, b2, bpre)) {
    return a == b ? 0 : (a < b ? -1 : 1);
  }
  if (const int c = compare_numeric_tokens(a0, b0); c != 0) return c;
  if (const int c = compare_numeric_tokens(a1, b1); c != 0) return c;
  if (const int c = compare_numeric_tokens(a2, b2); c != 0) return c;
  if (apre.empty() && bpre.empty()) return 0;
  if (apre.empty() != bpre.empty()) return apre.empty() ? 1 : -1;
  size_t apos = 0;
  size_t bpos = 0;
  while (apos < apre.size() && bpos < bpre.size()) {
    const size_t adot = apre.find('.', apos);
    const size_t bdot = bpre.find('.', bpos);
    const std::string_view atok = adot == std::string_view::npos
                                      ? apre.substr(apos)
                                      : apre.substr(apos, adot - apos);
    const std::string_view btok = bdot == std::string_view::npos
                                      ? bpre.substr(bpos)
                                      : bpre.substr(bpos, bdot - bpos);
    const bool ais = is_all_digits(atok);
    const bool bis = is_all_digits(btok);
    if (ais && bis) {
      if (const int c = compare_numeric_tokens(atok, btok); c != 0) return c;
    } else if (ais != bis) {
      return ais ? -1 : 1;
    } else if (atok != btok) {
      return atok < btok ? -1 : 1;
    }
    const bool aend = (adot == std::string_view::npos);
    const bool bend = (bdot == std::string_view::npos);
    if (aend && bend) return 0;
    if (aend != bend) return aend ? -1 : 1;
    apos = adot + 1;
    bpos = bdot + 1;
  }
  return 0;
}

// Reconciles persisted updater `status.json` with the running packaged native
// GPU bundle's authoritative `zan-version.json` and on-disk Layer B staged
// target (`pending.json` + staged bundle on macOS; `current.json` or
// `staged_app` on Windows):
//  - Packaged native GPU builds always load their bundled native library and
//    skip retired WebUI Layer A (`Resources/zan-shell/`), so `bundle_version`
//    is strictly authoritative for `current_version` and retired `layer=="shell"`
//    records never surface a false restart or unbooted version claim.
//  - When a verified Layer B staged target newer than `bundle_version` exists
//    on disk (e.g., valid `pending.json` on macOS or promoted `current.json` on
//    Windows), subsequent transient check errors (`manifest_expired`, offline)
//    NEVER hide the `ready` Restart action; only `source == "relaunch"` error
//    text and source are preserved alongside `ready`, while background check
//    errors (`source == ""`) clear `message` and `source`.
inline UpdateStatusInfo ReconcileUpdateStatus(
    std::string_view bundle_version,
    UpdateStatusInfo info,
    const StagedAppTarget& staged,
    bool /*is_macos*/ = false,
    bool check_running = false) {
  if (!bundle_version.empty()) {
    info.current_version = std::string(bundle_version);
  }

  // Retired WebUI Layer A records cannot be activated by packaged native GPU
  // builds (no `Resources/zan-shell/`); drop stale shell claims cleanly.
  if (info.layer == "shell") {
    info.layer.clear();
    if (info.state == "ready") {
      info.state = "up-to-date";
      info.available_version.clear();
      info.downloaded_bytes = 0;
      info.full_archive_bytes = 0;
      info.message.clear();
      info.source.clear();
    }
  }

  const bool staged_newer =
      staged.valid && !staged.version.empty() &&
      (bundle_version.empty() ||
       CompareSemverSimple(staged.version, bundle_version) > 0 ||
       (staged.resume &&
        CompareSemverSimple(staged.version, bundle_version) == 0));
  if (staged_newer) {
    if (staged.method.empty() && check_running &&
        (info.state == "downloading" || info.state == "installing") &&
        !info.available_version.empty() &&
        CompareSemverSimple(info.available_version, staged.version) > 0) {
      return info;
    }
    const bool keep_relaunch_error =
        (info.state == "error" && info.source == "relaunch");
    const bool version_mismatch = (info.available_version != staged.version);
    info.state = "ready";
    info.available_version = staged.version;
    if (!staged.method.empty()) {
      info.layer = NormalizeUpdateLayer(staged.method);
    } else if (version_mismatch) {
      info.layer.clear();
      info.downloaded_bytes = 0;
      info.full_archive_bytes = 0;
      info.total_bytes = 0;
    }
    if (staged.downloaded_bytes > 0) {
      info.downloaded_bytes = staged.downloaded_bytes;
    }
    if (staged.full_archive_bytes > 0) {
      info.full_archive_bytes = staged.full_archive_bytes;
    }
    if (!keep_relaunch_error) {
      info.message.clear();
      info.source.clear();
    }
    return info;
  }

  if (info.state == "ready") {
    const bool already_on_target =
        !bundle_version.empty() && !info.available_version.empty() &&
        CompareSemverSimple(bundle_version, info.available_version) >= 0;
    if (already_on_target || !staged_newer) {
      info.state = "up-to-date";
      info.available_version.clear();
      info.layer.clear();
      info.downloaded_bytes = 0;
      info.full_archive_bytes = 0;
      info.message.clear();
      info.source.clear();
    }
  } else if (info.state == "error" && info.source == "relaunch" &&
             !bundle_version.empty() && !info.available_version.empty() &&
             CompareSemverSimple(bundle_version, info.available_version) >= 0) {
    info.state = "up-to-date";
    info.available_version.clear();
    info.layer.clear();
    info.downloaded_bytes = 0;
    info.full_archive_bytes = 0;
    info.message.clear();
    info.source.clear();
  }
  return info;
}

inline int ComputeUpdateSavingsPercent(int64_t downloaded_bytes,
                                       int64_t full_archive_bytes) {
  if (downloaded_bytes <= 0 || full_archive_bytes <= 0 ||
      downloaded_bytes >= full_archive_bytes) {
    return 0;
  }
  const int64_t saved = full_archive_bytes - downloaded_bytes;
  const int pct = static_cast<int>((saved * 100) / full_archive_bytes);
  return pct > 0 ? pct : 0;
}

inline std::string_view TrimTrailingSeparators(std::string_view path) {
  while (path.size() > 1 &&
         (path.back() == '/' || path.back() == '\\')) {
    path.remove_suffix(1);
  }
  return path;
}

inline std::string_view PathParent(std::string_view path) {
  path = TrimTrailingSeparators(path);
  const size_t sep = path.find_last_of("/\\");
  if (sep == std::string_view::npos) {
    return std::string_view();
  }
  if (sep == 0) {
    return path.substr(0, 1);
  }
  return path.substr(0, sep);
}

inline std::string_view PathBasename(std::string_view path) {
  path = TrimTrailingSeparators(path);
  const size_t sep = path.find_last_of("/\\");
  if (sep == std::string_view::npos) {
    return path;
  }
  return path.substr(sep + 1);
}

inline std::string JoinPath(std::string_view dir,
                            std::string_view child,
                            char sep) {
  if (dir.empty()) {
    return std::string(child);
  }
  std::string out(TrimTrailingSeparators(dir));
  if (out.empty() || (out.back() != '/' && out.back() != '\\')) {
    out.push_back(sep);
  }
  out.append(child);
  return out;
}

struct ResolvedUpdaterPaths {
  std::string updater_exe;
  std::string bundle_dir;
  std::string install_root;
  std::string running_bundle_dir;
  std::string version_file;
  std::string relaunch_target;
  bool is_machine_install = false;
};

inline bool IsMacReadOnlyOrTranslocatedPath(std::string_view path_raw) {
  const std::string_view path = TrimTrailingSeparators(path_raw);
  if (path.empty()) {
    return false;
  }
  if (path == "/Volumes" || path.starts_with("/Volumes/")) {
    return true;
  }
  return path.find("/AppTranslocation/") != std::string_view::npos;
}

inline bool IsUsableMacOriginalBundle(std::string_view candidate_raw) {
  const std::string_view path = TrimTrailingSeparators(candidate_raw);
  if (path.size() <= 5 || path.front() != '/' || !path.ends_with(".app")) {
    return false;
  }
  return !IsMacReadOnlyOrTranslocatedPath(path);
}

inline bool MacPendingMatchesInstallRoot(
    std::string_view pending_install_path,
    std::string_view running_install_root) {
  const std::string_view pending = TrimTrailingSeparators(pending_install_path);
  const std::string_view running = TrimTrailingSeparators(running_install_root);
  if (pending.empty() || running.empty()) {
    return false;
  }
  return pending == running;
}

inline bool EqualsIgnoreAsciiCase(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) {
    return false;
  }
  for (size_t i = 0; i < a.size(); ++i) {
    char ca = a[i];
    char cb = b[i];
    if (ca >= 'A' && ca <= 'Z') ca = static_cast<char>(ca - 'A' + 'a');
    if (cb >= 'A' && cb <= 'Z') cb = static_cast<char>(cb - 'A' + 'a');
    if (ca != cb) {
      return false;
    }
  }
  return true;
}

inline bool WinPathsEqual(std::string_view a_raw, std::string_view b_raw) {
  const std::string_view a = TrimTrailingSeparators(a_raw);
  const std::string_view b = TrimTrailingSeparators(b_raw);
  if (a.size() != b.size()) {
    return false;
  }
  for (size_t i = 0; i < a.size(); ++i) {
    char ca = (a[i] == '/') ? '\\' : a[i];
    char cb = (b[i] == '/') ? '\\' : b[i];
    if (ca >= 'A' && ca <= 'Z') ca = static_cast<char>(ca - 'A' + 'a');
    if (cb >= 'A' && cb <= 'Z') cb = static_cast<char>(cb - 'A' + 'a');
    if (ca != cb) {
      return false;
    }
  }
  return true;
}

inline bool IsNewerMachineApp(std::string_view bundle,
                              const std::string& version,
                              std::string_view dir) {
  // CompareSemverSimple has a lexical fallback for old status records.
  // Never use that fallback to turn a malformed pointer into a restart.
  std::string_view core(version);
  if (core.starts_with("v")) core.remove_prefix(1);
  const size_t dash = core.find('-');
  if (dash != std::string_view::npos) {
    if (dash + 1 == core.size()) return false;
    core = core.substr(0, dash);
  }
  if (core.empty() || core.front() == '.' || core.back() == '.' ||
      core.find_first_not_of("0123456789.") != std::string_view::npos ||
      std::count(core.begin(), core.end(), '.') != 2) {
    return false;
  }
  const bool valid_dir =
      dir == "app-" + version || EqualsIgnoreAsciiCase(dir, "Application");
  return !bundle.empty() && version.size() <= 32 &&
         version.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyz"
                                   "ABCDEFGHIJKLMNOPQRSTUVWXYZ.-") ==
             std::string::npos &&
         version.find("..") == std::string::npos && version.back() != '.' &&
         valid_dir && CompareSemverSimple(version, bundle) > 0;
}

enum class MachineInstallLayout {
  kNone,
  kApplicationV1,
  kVersionedV2,
};

struct MachineInstalledMarker {
  MachineInstallLayout layout = MachineInstallLayout::kNone;
  std::string version;
};

inline MachineInstalledMarker ParseMachineInstalledMarker(
    std::string_view raw) {
  MachineInstalledMarker out;
  if (raw.size() >= 3 && raw[0] == '\xef' && raw[1] == '\xbb' &&
      raw[2] == '\xbf') {
    raw.remove_prefix(3);
  }
  std::string_view found_version;
  while (!raw.empty()) {
    const size_t nl = raw.find('\n');
    std::string_view line =
        (nl == std::string_view::npos) ? raw : raw.substr(0, nl);
    while (!line.empty() &&
           (line.front() == ' ' || line.front() == '\t' ||
            line.front() == '\r')) {
      line.remove_prefix(1);
    }
    while (!line.empty() &&
           (line.back() == ' ' || line.back() == '\t' ||
            line.back() == '\r')) {
      line.remove_suffix(1);
    }
    if (line == "layout=machine-application-v1") {
      out.layout = MachineInstallLayout::kApplicationV1;
    } else if (line == "layout=machine-versioned-v2") {
      out.layout = MachineInstallLayout::kVersionedV2;
    } else if (line.starts_with("zan=")) {
      found_version = line.substr(4);
    }
    if (nl == std::string_view::npos) {
      break;
    }
    raw.remove_prefix(nl + 1);
  }
  if (out.layout != MachineInstallLayout::kNone) {
    out.version = std::string(found_version);
  }
  return out;
}

inline bool HasMachineLayoutMarker(std::string_view raw) {
  return ParseMachineInstalledMarker(raw).layout != MachineInstallLayout::kNone;
}

inline bool IsApplicableMachinePendingTarget(std::string_view bundle_version,
                                             const StagedAppTarget& pending) {
  return pending.valid && !pending.version.empty() &&
         (bundle_version.empty() ||
          CompareSemverSimple(pending.version, bundle_version) > 0 ||
          (pending.resume &&
           CompareSemverSimple(pending.version, bundle_version) == 0));
}

inline StagedAppTarget SelectMachineStagedTarget(
    std::string_view bundle_version,
    const StagedAppTarget& pending,
    bool staging_exists,
    const MachineInstalledMarker& marker,
    std::string_view application_version,
    bool application_complete,
    std::string_view current_version,
    std::string_view current_app_dir,
    bool current_complete) {
  if (IsApplicableMachinePendingTarget(bundle_version, pending)) {
    return pending;
  }
  if (staging_exists) {
    return StagedAppTarget{};
  }
  if (marker.layout == MachineInstallLayout::kApplicationV1) {
    if (application_complete && !application_version.empty() &&
        marker.version == application_version &&
        IsNewerMachineApp(bundle_version, std::string(application_version),
                          "Application")) {
      StagedAppTarget out;
      out.valid = true;
      out.version = std::string(application_version);
      return out;
    }
    return StagedAppTarget{};
  }
  const bool safe_dir =
      !current_app_dir.empty() && current_app_dir.starts_with("app-") &&
      current_app_dir.find('/') == std::string_view::npos &&
      current_app_dir.find('\\') == std::string_view::npos &&
      current_app_dir.find("..") == std::string_view::npos &&
      IsNewerMachineApp(bundle_version, std::string(current_version),
                        current_app_dir);
  if (current_complete && !current_version.empty() && safe_dir) {
    StagedAppTarget out;
    out.valid = true;
    out.version = std::string(current_version);
    return out;
  }
  return StagedAppTarget{};
}

inline ResolvedUpdaterPaths ResolveUpdaterPaths(
    std::string_view exe_dir_raw,
    bool is_macos,
    std::string_view confirmed_machine_root_raw = "",
    std::string_view macos_original_app_bundle_raw = "") {
  ResolvedUpdaterPaths out;
  const std::string_view exe_dir = TrimTrailingSeparators(exe_dir_raw);
  if (exe_dir.empty()) {
    return out;
  }
  if (is_macos) {
    out.updater_exe = JoinPath(exe_dir, "zan-updater", '/');
    const std::string_view contents_dir = PathParent(exe_dir);
    const std::string_view app_bundle = PathParent(contents_dir);
    if (!app_bundle.empty() && PathBasename(contents_dir) == "Contents") {
      out.running_bundle_dir = std::string(app_bundle);
      std::string effective_bundle(app_bundle);
      if (IsMacReadOnlyOrTranslocatedPath(app_bundle) &&
          IsUsableMacOriginalBundle(macos_original_app_bundle_raw)) {
        effective_bundle =
            std::string(TrimTrailingSeparators(macos_original_app_bundle_raw));
      }
      out.bundle_dir = effective_bundle;
      out.install_root = effective_bundle;
      out.version_file = JoinPath(JoinPath(contents_dir, "Resources", '/'),
                                  "zan-version.json", '/');
      out.relaunch_target = effective_bundle;
    }
    return out;
  }

  const char sep = (exe_dir.find('\\') != std::string_view::npos) ? '\\' : '/';
  out.updater_exe = JoinPath(exe_dir, "zan-updater.exe", sep);
  out.bundle_dir = std::string(exe_dir);
  out.version_file = JoinPath(exe_dir, "zan-version.json", sep);
  const std::string_view base = PathBasename(exe_dir);
  const std::string_view parent = PathParent(exe_dir);
  if (!confirmed_machine_root_raw.empty() &&
      (EqualsIgnoreAsciiCase(base, "Application") || base.starts_with("app-")) &&
      !parent.empty() &&
      WinPathsEqual(parent, confirmed_machine_root_raw)) {
    out.is_machine_install = true;
    out.install_root = std::string(parent);
    out.updater_exe = JoinPath(parent, "zan-updater.exe", sep);
    out.relaunch_target = JoinPath(parent, "ZanLauncher.exe", sep);
  } else if (base.starts_with("app-") && !parent.empty()) {
    out.install_root = std::string(parent);
    out.relaunch_target = JoinPath(parent, "ZanLauncher.exe", sep);
  } else {
    out.install_root = std::string(exe_dir);
    out.relaunch_target = JoinPath(exe_dir, "ZanLauncher.exe", sep);
  }
  return out;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_UPDATER_POLICY_H_
