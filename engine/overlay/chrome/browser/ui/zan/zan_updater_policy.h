#ifndef CHROME_BROWSER_UI_ZAN_ZAN_UPDATER_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_UPDATER_POLICY_H_

#include <cstdint>
#include <string>
#include <string_view>

namespace zan {

struct UpdateStatusInfo {
  std::string state = "idle";
  std::string current_version;
  std::string available_version;
  std::string layer;
  int64_t downloaded_bytes = 0;
  int64_t full_archive_bytes = 0;
  std::string checked_at;
  std::string message;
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
      raw == "unsupported") {
    return std::string(raw);
  }
  return "idle";
}

// Reconciles the persisted updater `status.json` with the running bundle's
// authoritative `zan-version.json` and live `pending.json` presence so an
// already-applied upgrade never shows a stale version or lingering Restart pill.
inline UpdateStatusInfo ReconcileUpdateStatus(std::string_view bundle_version,
                                              UpdateStatusInfo info,
                                              bool has_pending_file) {
  if (!bundle_version.empty()) {
    info.current_version = std::string(bundle_version);
  }
  if (info.state == "ready") {
    const bool already_on_target =
        !bundle_version.empty() && !info.available_version.empty() &&
        bundle_version == info.available_version;
    const bool app_pending_cleared =
        info.layer != "shell" && !has_pending_file;
    if (already_on_target || app_pending_cleared) {
      info.state = "up-to-date";
      info.available_version.clear();
      info.layer.clear();
      info.downloaded_bytes = 0;
      info.full_archive_bytes = 0;
      info.message.clear();
    }
  }
  return info;
}

inline std::string NormalizeUpdateLayer(std::string_view raw) {
  if (raw == "delta" || raw == "shell" || raw == "full") {
    return std::string(raw);
  }
  return std::string();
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
                            std::string_view leaf,
                            char sep) {
  dir = TrimTrailingSeparators(dir);
  if (dir.empty()) {
    return std::string(leaf);
  }
  std::string out;
  out.reserve(dir.size() + 1 + leaf.size());
  out.append(dir);
  if (out.back() != '/' && out.back() != '\\') {
    out.push_back(sep);
  }
  out.append(leaf);
  return out;
}

// Given the running Chromium executable directory:
// - macOS: `.../Zan.app/Contents/MacOS` -> bundle & install root `.../Zan.app`
// - Windows: `...\\Zan\\app-0.3.4` -> bundle `app-0.3.4`, install root `...\\Zan`
struct ResolvedUpdaterPaths {
  std::string updater_exe;
  std::string bundle_dir;
  std::string install_root;
  std::string version_file;
  std::string relaunch_target;
};

inline ResolvedUpdaterPaths ResolveUpdaterPaths(std::string_view exe_dir,
                                                bool is_macos) {
  ResolvedUpdaterPaths out;
  const std::string_view dir = TrimTrailingSeparators(exe_dir);
  if (dir.empty()) {
    return out;
  }
  const char sep = is_macos ? '/' : '\\';
  out.updater_exe =
      JoinPath(dir, is_macos ? "zan-updater" : "zan-updater.exe", sep);
  if (is_macos) {
    const std::string_view base = PathBasename(dir);
    const std::string_view contents = PathParent(dir);
    if (base == "MacOS" && PathBasename(contents) == "Contents") {
      const std::string_view app_dir = PathParent(contents);
      out.bundle_dir = std::string(app_dir);
      out.install_root = std::string(app_dir);
      out.version_file =
          JoinPath(JoinPath(contents, "Resources", sep), "zan-version.json", sep);
      out.relaunch_target = std::string(app_dir);
    } else {
      out.bundle_dir = std::string(dir);
      out.install_root = std::string(dir);
      out.version_file = JoinPath(dir, "zan-version.json", sep);
      out.relaunch_target = std::string();
    }
    return out;
  }

  out.bundle_dir = std::string(dir);
  const std::string_view base = PathBasename(dir);
  if (base.starts_with("app-") && !PathParent(dir).empty()) {
    out.install_root = std::string(PathParent(dir));
    out.relaunch_target = JoinPath(out.install_root, "ZanLauncher.exe", sep);
  } else {
    out.install_root = std::string(dir);
    out.relaunch_target = JoinPath(dir, "ZanLauncher.exe", sep);
  }
  out.version_file = JoinPath(dir, "zan-version.json", sep);
  return out;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_UPDATER_POLICY_H_
