#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SYNC_INSTALL_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SYNC_INSTALL_POLICY_H_

// Pure C++20 policy primitives for PDR-014/016 browser-wide single sync account,
// per-profile bucket binding, and CLI helper argument construction.
// Zero Chromium/OS headers, zero raw pointers, clean under -Wunsafe-buffer-usage.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_sync_policy.h"

namespace zan {

inline constexpr std::string_view kPrimarySyncBucketId = "primary";
inline constexpr std::string_view kReservedDefaultBucketId = "default";
inline constexpr std::string_view kDefaultChromiumProfileDir = "Default";

struct ProfileBucketBinding {
  std::string local_profile_dir, bucket_id, foreign_account_email;
  bool is_primary = false, foreign_account_paused = false;
  bool legacy_root_conflict_paused = false, unlinked_remote_delete = false;
};

struct InstallSyncConfig {
  int schema_version = 1;
  bool migrated = false, explicitly_disabled = false, feature_enabled = false, enabled = false;
  bool has_explicit_scopes = false;
  bool tabs = false, history = false, spaces = false, bookmarks = false, extensions = false;
  std::string account_email, last_synced_email, device_id, primary_profile_slug;
  uint64_t auth_generation = 0;
  std::vector<ProfileBucketBinding> bucket_bindings;
};

struct HelperInstallStateSnapshot {
  bool valid = false, migrated = false, signed_out = false;
  std::string account_email, device_id, primary_root_slug;
  uint64_t auth_generation = 0;
  std::vector<std::string> paused_foreign_dirs;
  std::vector<std::pair<std::string, std::string>> dir_bindings;
};

struct LegacyRootScanResult {
  bool scanned = false;
  std::vector<std::string> legacy_root_slugs;
};

struct SyncInstallArgs {
  std::string install_dir, bucket_id, primary_profile_slug;
};

struct SyncHelperCommandInput {
  std::string_view subcommand, user_data_dir, profile_slug, scopes_csv;
  bool confirm = false, no_browser = false;
  std::string_view expected_email, loopback_base, loopback_keyring_file;
  SyncInstallArgs install_args;
};

struct BrowserWideSignOutPlan {
  uint64_t new_auth_generation = 0;
  std::string last_synced_email;
  std::vector<std::string> affected_profile_dirs;
};

namespace install_sync_detail {
inline bool BucketIdEqualsIgnoreCase(std::string_view a, std::string_view b) {
  return sync_policy_detail::EqualsIgnoreCaseAscii(a, b);
}
inline bool IsReservedSecondaryBucketId(std::string_view id) {
  return BucketIdEqualsIgnoreCase(id, kPrimarySyncBucketId) ||
         BucketIdEqualsIgnoreCase(id, kReservedDefaultBucketId);
}
inline bool HasBucketIdCollision(const InstallSyncConfig& cfg, std::string_view id) {
  if (IsReservedSecondaryBucketId(id)) return true;
  for (const auto& b : cfg.bucket_bindings) if (BucketIdEqualsIgnoreCase(b.bucket_id, id)) return true;
  return false;
}
inline bool HasAnyScopeEnabled(const InstallSyncConfig& cfg) {
  return cfg.tabs || cfg.history || cfg.spaces || cfg.bookmarks || cfg.extensions;
}
inline bool ContainsSlug(const std::vector<std::string>& list, std::string_view slug) {
  for (const auto& s : list) if (BucketIdEqualsIgnoreCase(s, slug)) return true;
  return false;
}
}  // namespace install_sync_detail

// Applies default 4 scopes ONLY when no explicit scope choice exists yet.
// Preserves an existing user's explicit all-5-OFF selection across migration/re-login.
inline void ApplyDefaultScopesIfUnset(InstallSyncConfig& cfg) {
  if (cfg.has_explicit_scopes) return;
  if (!install_sync_detail::HasAnyScopeEnabled(cfg)) {
    cfg.tabs = cfg.history = cfg.spaces = cfg.bookmarks = true;
    cfg.extensions = false;
  }
  cfg.has_explicit_scopes = true;
}

// Matches `sync/pion/src/install.pion:731-738` (`is_legacy_root_device_path`):
// requires `v1/devices/<dev>/<rel>` with `<rel>` != meta.json/index.json and not `profiles/*`.
inline bool IsLegacyRootDevicePath(std::string_view key) {
  constexpr std::string_view kPrefix = "v1/devices/";
  if (key.size() <= kPrefix.size() || key.substr(0, kPrefix.size()) != kPrefix) return false;
  const std::string_view rest = key.substr(kPrefix.size());
  const size_t sl = rest.find('/');
  if (sl == std::string_view::npos || sl == 0 || sl + 1 >= rest.size()) return false;
  const std::string_view rel = rest.substr(sl + 1);
  return rel != "meta.json" && rel != "index.json" && rel.substr(0, 9) != "profiles/";
}

inline std::string ValidateSecondaryBucketId(std::string_view raw) {
  const std::string v = ValidateSyncProfileId(raw);
  return (v.empty() || install_sync_detail::IsReservedSecondaryBucketId(v)) ? std::string() : v;
}
inline bool IsValidSyncBucketArg(std::string_view id) {
  return id == kPrimarySyncBucketId || !ValidateSecondaryBucketId(id).empty();
}

inline uint32_t PackEffectiveSyncScopesMask(const InstallSyncConfig& cfg) {
  if (!cfg.feature_enabled || !cfg.enabled) return 0u;
  return 1u | (cfg.tabs ? 2u : 0u) | (cfg.history ? 4u : 0u) | (cfg.spaces ? 8u : 0u) |
         (cfg.bookmarks ? 16u : 0u) | (cfg.extensions ? 32u : 0u);
}
inline std::string ScopesCsvFromEffectiveMask(uint32_t m) {
  if ((m & 1u) == 0u) return {};
  SyncPrefs p;
  p.tabs = (m & 2u) != 0u; p.history = (m & 4u) != 0u; p.spaces = (m & 8u) != 0u;
  p.bookmarks = (m & 16u) != 0u; p.extensions = (m & 32u) != 0u;
  return ComputeEnabledScopesCsv(p);
}

inline const ProfileBucketBinding* FindProfileBucketBinding(
    const InstallSyncConfig& cfg, std::string_view dir) {
  for (const auto& b : cfg.bucket_bindings) if (b.local_profile_dir == dir) return &b;
  return nullptr;
}
inline std::optional<std::string> FindBucketIdForLocalProfile(
    const InstallSyncConfig& cfg, std::string_view dir) {
  const ProfileBucketBinding* b = FindProfileBucketBinding(cfg, dir);
  return (b && !b->bucket_id.empty()) ? std::optional<std::string>(b->bucket_id) : std::nullopt;
}

inline std::string ResolvePrimaryProfileSlug(const InstallSyncConfig& cfg,
                                             const HelperInstallStateSnapshot& helper_state,
                                             const LegacyRootScanResult& legacy_scan) {
  if (!cfg.primary_profile_slug.empty()) return cfg.primary_profile_slug;
  if (helper_state.valid && helper_state.auth_generation >= cfg.auth_generation &&
      !helper_state.primary_root_slug.empty()) {
    return helper_state.primary_root_slug;
  }
  if (!legacy_scan.legacy_root_slugs.empty()) {
    if (install_sync_detail::ContainsSlug(legacy_scan.legacy_root_slugs, kReservedDefaultBucketId)) {
      return std::string(kReservedDefaultBucketId);
    }
    std::vector<std::string> sorted = legacy_scan.legacy_root_slugs;
    std::sort(sorted.begin(), sorted.end());
    if (const std::string valid = ValidateSyncProfileId(sorted.front()); !valid.empty()) return valid;
  }
  return std::string(kReservedDefaultBucketId);
}

// Aligns with `install.pion:814-815`: directory `default` may ONLY bind to
// `primary` and is never assigned a secondary bucket.
inline std::optional<ProfileBucketBinding> ResolveOrAssignSyncBucket(
    InstallSyncConfig& cfg, std::string_view dir, std::string_view random_sec_id = {}) {
  const std::string slug = MapProfileDirToSyncSlug(dir);
  if (slug.empty()) return std::nullopt;
  if (const ProfileBucketBinding* ex = FindProfileBucketBinding(cfg, dir)) return *ex;
  const std::string primary_slug =
      cfg.primary_profile_slug.empty() ? std::string(kReservedDefaultBucketId)
                                       : cfg.primary_profile_slug;
  ProfileBucketBinding binding;
  binding.local_profile_dir = std::string(dir);
  if (install_sync_detail::BucketIdEqualsIgnoreCase(slug, primary_slug)) {
    cfg.primary_profile_slug = primary_slug;
    binding.bucket_id = std::string(kPrimarySyncBucketId);
    binding.is_primary = true;
  } else {
    if (install_sync_detail::BucketIdEqualsIgnoreCase(slug, kReservedDefaultBucketId)) return std::nullopt;
    const std::string sec_id = ValidateSecondaryBucketId(random_sec_id);
    if (sec_id.empty() || install_sync_detail::HasBucketIdCollision(cfg, sec_id)) return std::nullopt;
    binding.bucket_id = sec_id;
  }
  cfg.bucket_bindings.push_back(binding);
  return binding;
}

inline bool UnlinkRemoteDeletedProfile(InstallSyncConfig& cfg, std::string_view bucket_id) {
  if (bucket_id.empty()) return false;
  for (auto& b : cfg.bucket_bindings) {
    if (install_sync_detail::BucketIdEqualsIgnoreCase(b.bucket_id, bucket_id)) {
      b.unlinked_remote_delete = true;
      return true;
    }
  }
  return false;
}

inline bool ShouldBlockUploadForProfile(const InstallSyncConfig& cfg, std::string_view dir) {
  if (!cfg.feature_enabled || !cfg.enabled) return true;
  const ProfileBucketBinding* b = FindProfileBucketBinding(cfg, dir);
  if (!b) {
    const std::string slug = MapProfileDirToSyncSlug(dir);
    return !cfg.primary_profile_slug.empty() &&
           install_sync_detail::BucketIdEqualsIgnoreCase(slug, kReservedDefaultBucketId) &&
           !install_sync_detail::BucketIdEqualsIgnoreCase(cfg.primary_profile_slug,
                                                          kReservedDefaultBucketId);
  }
  return b->foreign_account_paused || b->legacy_root_conflict_paused || b->unlinked_remote_delete;
}

// Strict monotonic `auth_generation`: rejects stale snapshots (`snap.auth_generation <
// cfg.auth_generation`) in full. Only updates `foreign_account_paused`, never clearing
// `legacy_root_conflict_paused`.
inline bool ApplyHelperInstallState(InstallSyncConfig& cfg,
                                    const HelperInstallStateSnapshot& snap) {
  if (!snap.valid || snap.auth_generation < cfg.auth_generation) return false;
  const bool newer_gen = snap.auth_generation > cfg.auth_generation;
  bool changed = false;
  if (cfg.primary_profile_slug.empty() && !snap.primary_root_slug.empty()) {
    cfg.primary_profile_slug = snap.primary_root_slug; changed = true;
  }
  if (!snap.device_id.empty() && cfg.device_id != snap.device_id) {
    cfg.device_id = snap.device_id; changed = true;
  }
  if (newer_gen) { cfg.auth_generation = snap.auth_generation; changed = true; }
  if (snap.signed_out) {
    if (!cfg.account_email.empty()) {
      cfg.last_synced_email = cfg.account_email; cfg.account_email.clear(); changed = true;
    }
    if (cfg.enabled || !cfg.explicitly_disabled) {
      cfg.enabled = false; cfg.explicitly_disabled = true; changed = true;
    }
  } else {
    if (const std::string ve = ValidateExpectedSyncEmail(snap.account_email);
        !ve.empty() && !SyncEmailsEqualIgnoreCase(cfg.account_email, ve)) {
      cfg.account_email = cfg.last_synced_email = ve;
      if (newer_gen) cfg.explicitly_disabled = false;
      changed = true;
    } else if (newer_gen && cfg.explicitly_disabled) {
      cfg.explicitly_disabled = false; changed = true;
    }
  }
  for (auto& b : cfg.bucket_bindings) {
    const bool hp = install_sync_detail::ContainsSlug(
        snap.paused_foreign_dirs, MapProfileDirToSyncSlug(b.local_profile_dir));
    if (b.foreign_account_paused != hp) {
      b.foreign_account_paused = hp;
      if (!hp) b.foreign_account_email.clear();
      changed = true;
    }
  }
  return changed;
}

inline BrowserWideSignOutPlan ApplyBrowserWideAccountSignOut(InstallSyncConfig& cfg) {
  BrowserWideSignOutPlan plan;
  if (!cfg.account_email.empty()) cfg.last_synced_email = cfg.account_email;
  plan.last_synced_email = cfg.last_synced_email;
  cfg.account_email.clear();
  cfg.enabled = false;
  cfg.migrated = cfg.explicitly_disabled = true;
  plan.new_auth_generation = ++cfg.auth_generation;
  for (const auto& b : cfg.bucket_bindings) {
    if (!b.local_profile_dir.empty()) plan.affected_profile_dirs.push_back(b.local_profile_dir);
  }
  return plan;
}

inline std::string ResolveLoopbackKeyringFileName(
    std::string_view subcommand,
    std::string_view valid_profile,
    const SyncInstallArgs& install_args,
    bool install_keyring_exists,
    bool primary_keyring_exists,
    bool profile_keyring_exists) {
  const std::string profile_name =
      "loopback-keyring-" + std::string(valid_profile) + ".json";
  if (install_args.install_dir.empty()) return profile_name;
  const std::string install_name = "loopback-keyring-install.json";
  if (install_keyring_exists || subcommand == "login") return install_name;
  if (!install_args.primary_profile_slug.empty()) {
    const std::string valid_primary =
        ValidateSyncProfileId(install_args.primary_profile_slug);
    if (!valid_primary.empty() && primary_keyring_exists) {
      return "loopback-keyring-" + valid_primary + ".json";
    }
  }
  if (profile_keyring_exists) return profile_name;
  return install_name;
}

inline std::vector<std::string> BuildSyncHelperArgv(const SyncHelperCommandInput& in) {
  std::vector<std::string> argv;
  if (!IsAllowedSyncSubcommand(in.subcommand) || in.profile_slug.empty()) return argv;
  auto kv = [&](std::string_view k, std::string_view v) {
    argv.emplace_back(k); argv.emplace_back(v);
  };
  argv.emplace_back(in.subcommand);
  if (!in.user_data_dir.empty()) kv("--data-dir", in.user_data_dir);
  if (!in.install_args.install_dir.empty()) kv("--install-dir", in.install_args.install_dir);
  kv("--profile", in.profile_slug);
  if (in.subcommand == "sync" && !in.install_args.install_dir.empty() &&
      IsValidSyncBucketArg(in.install_args.bucket_id)) kv("--bucket", in.install_args.bucket_id);
  if (in.no_browser && in.subcommand == "login") argv.emplace_back("--no-browser");
  if (!in.loopback_base.empty()) {
    const std::string lb(in.loopback_base);
    kv("--auth-url", lb + "/oauth2/auth"); kv("--token-url", lb + "/oauth2/token");
    kv("--api-base", lb + "/drive/v3"); kv("--upload-base", lb + "/upload/drive/v3");
    if (!in.loopback_keyring_file.empty()) kv("--keyring-file", in.loopback_keyring_file);
  }
  if (!in.scopes_csv.empty()) kv("--enabled-scopes", in.scopes_csv);
  if (in.confirm) argv.emplace_back("--confirm");
  if (in.subcommand == "delete-remote" && !in.expected_email.empty()) {
    if (const std::string ve = ValidateExpectedSyncEmail(in.expected_email); !ve.empty()) {
      kv("--expected-email", ve);
    }
  }
  return argv;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SYNC_INSTALL_POLICY_H_
