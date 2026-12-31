#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SYNC_INSTALL_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SYNC_INSTALL_POLICY_H_

// Pure C++20 policy primitives for PDR-014/016 browser-wide single sync account,
// per-profile bucket binding, and CLI helper argument construction.
// Zero Chromium/OS headers, zero raw pointers, clean under -Wunsafe-buffer-usage.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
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

struct RemoteUnlinkRecord { std::string bucket_id, account_email; bool helper_unlink_pending = false; };

struct InstallSyncConfig {
  int schema_version = 1;
  bool migrated = false, explicitly_disabled = false, feature_enabled = false, enabled = false;
  bool has_explicit_scopes = false;
  bool tabs = false, history = false, spaces = false, bookmarks = false, extensions = false;
  std::string account_email, last_synced_email, device_id, primary_profile_slug;
  uint64_t auth_generation = 0;
  std::vector<ProfileBucketBinding> bucket_bindings;
  std::vector<RemoteUnlinkRecord> remote_unlinks;
};

struct HelperInstallStateSnapshot {
  bool valid = false, migrated = false, signed_out = false;
  bool has_pending_auth = false, has_staged_switch = false;
  std::string account_email, device_id, primary_root_slug;
  std::string staged_from_email, staged_to_email;
  uint64_t auth_generation = 0, staged_expected_generation = 0;
  std::vector<std::string> paused_foreign_dirs;
  std::vector<std::pair<std::string, std::string>> dir_bindings;
};

struct StagedSwitchOutput {
  std::string from_email, to_email;
  uint64_t expected_generation = 0;
};

struct ProbeAccountOutput {
  std::string probe;  // "has_data" | "empty"
  std::string from_email, to_email;
  int device_count = 0;
  uint64_t expected_generation = 0;
};

struct ProbeProfileOutput {
  std::string probe;  // "has_data" | "empty"
  std::string email, profile_id;
  bool has_matching_profile = false;
  int device_count = 0;
};

struct SyncProfileProjection {
  std::string state;  // "synced" | "syncing" | "syncs_when_opened" | "paused_mismatch" | "deleted_remotely" | "local_only"
  std::string paused_email;
};

struct LegacyRootScanResult {
  bool scanned = false;
  std::vector<std::string> legacy_root_slugs;
};

struct SyncInstallArgs {
  std::string install_dir, bucket_id, primary_profile_slug, login_hint;
};
struct SyncMoveSpaceArgs {
  std::string space_id, from_bucket, to_bucket;
};
struct SyncStagedSwitchArgs {
  bool stage_switch = false;
  std::string from_email, profile_name;
};

struct SyncHelperCommandInput {
  std::string_view subcommand, user_data_dir, profile_slug, scopes_csv;
  bool confirm = false, no_browser = false, stage_switch = false;
  std::string_view expected_email, from_email, profile_name;
  std::string_view loopback_base, loopback_keyring_file;
  SyncInstallArgs install_args;
  std::string_view move_space_id, move_from_bucket, move_to_bucket;
};

struct InboxProfileEntry { std::string id, name; int64_t updated_at_ms = 0, deleted_at_ms = 0; std::optional<int64_t> order; };
struct InboxSpaceOwnerEntry { std::string space_id, profile_id; int64_t updated_at_ms = 0, deleted_at_ms = 0; };
struct InboxProfileIndexDoc {
  int schema_version = 1;
  int64_t updated_at_ms = 0;
  std::string primary_profile_id;
  std::vector<InboxProfileEntry> profiles;
  std::vector<InboxSpaceOwnerEntry> space_owners;
};
struct MissingLocalProfilePlanItem { std::string bucket_id, display_name; std::optional<int64_t> order; };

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

inline const RemoteUnlinkRecord* FindRemoteUnlinkRecord(
    const InstallSyncConfig& cfg, std::string_view bucket_id, std::string_view account_email = {}) {
  const std::string_view eff = !account_email.empty() ? account_email
      : (!cfg.account_email.empty() ? std::string_view(cfg.account_email) : std::string_view(cfg.last_synced_email));
  const RemoteUnlinkRecord* legacy = nullptr;
  for (const auto& r : cfg.remote_unlinks) {
    if (!install_sync_detail::BucketIdEqualsIgnoreCase(r.bucket_id, bucket_id)) continue;
    if (eff.empty()) return &r;
    if (SyncEmailsEqualIgnoreCase(r.account_email, eff)) return &r;
    if (r.account_email.empty() && !legacy) legacy = &r;
  }
  return legacy;
}
inline bool IsHelperUnlinkPending(
    const InstallSyncConfig& cfg, std::string_view bid, std::string_view account_email = {}) {
  const RemoteUnlinkRecord* r = FindRemoteUnlinkRecord(cfg, bid, account_email);
  return r && r->helper_unlink_pending;
}
inline bool IsUnlinkedRemoteDeleteActiveForAccount(const InstallSyncConfig& cfg, const ProfileBucketBinding& b) {
  if (!b.unlinked_remote_delete) return false;
  bool has_any = false;
  for (const auto& r : cfg.remote_unlinks)
    if (install_sync_detail::BucketIdEqualsIgnoreCase(r.bucket_id, b.bucket_id)) { has_any = true; break; }
  return !has_any || FindRemoteUnlinkRecord(cfg, b.bucket_id) != nullptr;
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
  return b->foreign_account_paused || b->legacy_root_conflict_paused ||
         IsUnlinkedRemoteDeleteActiveForAccount(cfg, *b);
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

// Validates `--profile-name` (aligned with `sync/pion/src/util.pion` `validate_profile_name_arg`).
inline std::string ValidateSyncProfileNameArg(std::string_view raw) {
  const std::string_view trimmed = sync_policy_detail::TrimAsciiWhitespace(raw);
  if (trimmed.empty() || trimmed.size() > 256 || !sync_policy_detail::IsValidUtf8(trimmed)) return {};
  for (char ch : trimmed) {
    const unsigned char b = static_cast<unsigned char>(ch);
    if (b < 0x20u || b == 0x7Fu) return {};
  }
  return std::string(trimmed);
}

inline std::vector<std::string> BuildSyncHelperArgv(const SyncHelperCommandInput& in) {
  std::vector<std::string> argv;
  if (!IsAllowedSyncSubcommand(in.subcommand) || in.profile_slug.empty()) return argv;
  auto kv = [&](std::string_view k, std::string_view v) {
    argv.emplace_back(k); argv.emplace_back(v);
  };
  argv.emplace_back(in.subcommand);
  if (in.subcommand == "reconcile" && in.install_args.install_dir.empty()) return {};
  if (!in.user_data_dir.empty()) kv("--data-dir", in.user_data_dir);
  if (!in.install_args.install_dir.empty()) kv("--install-dir", in.install_args.install_dir);
  kv("--profile", in.profile_slug);
  if ((in.subcommand == "sync" || in.subcommand == "unlink-profile") &&
      !in.install_args.install_dir.empty() &&
      IsValidSyncBucketArg(in.install_args.bucket_id)) kv("--bucket", in.install_args.bucket_id);
  if (in.no_browser && in.subcommand == "login") argv.emplace_back("--no-browser");
  if (in.stage_switch) {
    if (in.subcommand != "login" || in.install_args.install_dir.empty()) return {};
    argv.emplace_back("--stage-switch");
  }
  if (in.subcommand == "login" && !in.install_args.login_hint.empty()) {
    if (const std::string lh = ValidateExpectedSyncEmail(in.install_args.login_hint); !lh.empty()) {
      kv("--login-hint", lh);
    }
  }
  if (!in.loopback_base.empty()) {
    const std::string lb(in.loopback_base);
    kv("--auth-url", lb + "/oauth2/auth"); kv("--token-url", lb + "/oauth2/token");
    kv("--api-base", lb + "/drive/v3"); kv("--upload-base", lb + "/upload/drive/v3");
    if (!in.loopback_keyring_file.empty()) kv("--keyring-file", in.loopback_keyring_file);
  }
  if (!in.scopes_csv.empty()) kv("--enabled-scopes", in.scopes_csv);
  if (in.confirm) argv.emplace_back("--confirm");
  if (in.subcommand == "confirm-account-switch" && !in.from_email.empty()) {
    if (const std::string fe = ValidateExpectedSyncEmail(in.from_email); !fe.empty()) {
      kv("--from-email", fe);
    }
  }
  if ((in.subcommand == "delete-remote" || in.subcommand == "unlink-profile" ||
       in.subcommand == "move-space" || in.subcommand == "confirm-account-switch" ||
       in.subcommand == "confirm-profile-combine") &&
      !in.expected_email.empty()) {
    if (const std::string ve = ValidateExpectedSyncEmail(in.expected_email); !ve.empty()) {
      kv("--expected-email", ve);
    }
  }
  if (in.subcommand == "probe-profile" && !in.profile_name.empty()) {
    const std::string pn = ValidateSyncProfileNameArg(in.profile_name);
    if (pn.empty()) return {};
    argv.push_back("--profile-name=" + pn);
  }
  if (in.subcommand == "move-space") {
    if (!in.move_space_id.empty()) kv("--space-id", in.move_space_id);
    if (IsValidSyncBucketArg(in.move_from_bucket)) kv("--from-bucket", in.move_from_bucket);
    if (IsValidSyncBucketArg(in.move_to_bucket)) kv("--to-bucket", in.move_to_bucket);
  }
  return argv;
}

// Strict parser for `login --stage-switch` stdout JSON (`stagedSwitch` object).
enum class StagedLoginJsonKind { kNoStagedSwitch, kStagedSwitch, kInvalid };

inline StagedLoginJsonKind ParseStagedSwitchLoginJsonStrict(
    std::string_view raw_json, StagedSwitchOutput* out) {
  const std::string_view trimmed = sync_policy_detail::TrimAsciiWhitespace(raw_json);
  if (trimmed.empty() || !IsSafeSyncJsonPayload(trimmed)) return StagedLoginJsonKind::kInvalid;
  sync_policy_detail::JsonScanner sc(trimmed);
  StagedSwitchOutput parsed;
  bool found_staged = false;
  bool bad_staged = false;
  const bool ok = sync_policy_detail::ForEachObjectField(sc, [&](const std::string& key) -> bool {
    if (key != "stagedSwitch") return sc.SkipValue(1);
    if (!sc.Peek('{')) { bad_staged = true; return false; }
    std::string fe, te;
    int64_t gen = -1;
    const bool sw_ok = sync_policy_detail::ForEachObjectField(sc, [&](const std::string& sk) -> bool {
      if (sk == "fromEmail") return sc.ParseString(&fe);
      if (sk == "toEmail") return sc.ParseString(&te);
      if (sk == "expectedGeneration") return sc.ParseInt64(&gen);
      return sc.SkipValue(2);
    });
    if (!sw_ok || gen < 0 || gen > kSyncMaxSafeJsonInt) { bad_staged = true; return false; }
    fe = ValidateExpectedSyncEmail(fe);
    te = ValidateExpectedSyncEmail(te);
    if (fe.empty() || te.empty() || SyncEmailsEqualIgnoreCase(fe, te)) { bad_staged = true; return false; }
    found_staged = true;
    parsed.from_email = std::move(fe);
    parsed.to_email = std::move(te);
    parsed.expected_generation = static_cast<uint64_t>(gen);
    return true;
  });
  if (!ok || bad_staged || !sc.AtEnd()) return StagedLoginJsonKind::kInvalid;
  if (!found_staged) return StagedLoginJsonKind::kNoStagedSwitch;
  if (out) *out = std::move(parsed);
  return StagedLoginJsonKind::kStagedSwitch;
}

inline std::optional<StagedSwitchOutput> ParseStagedSwitchLoginJson(std::string_view raw_json) {
  StagedSwitchOutput out;
  if (ParseStagedSwitchLoginJsonStrict(raw_json, &out) != StagedLoginJsonKind::kStagedSwitch) {
    return std::nullopt;
  }
  return out;
}

inline std::optional<ProbeAccountOutput> ParseProbeAccountJson(std::string_view raw_json) {
  const std::string_view trimmed = sync_policy_detail::TrimAsciiWhitespace(raw_json);
  if (trimmed.empty() || !IsSafeSyncJsonPayload(trimmed)) return std::nullopt;
  sync_policy_detail::JsonScanner sc(trimmed);
  ProbeAccountOutput out;
  bool has_probe = false, has_from = false, has_to = false, has_dev = false, has_gen = false;
  int64_t dev_cnt = -1, exp_gen = -1;
  const bool ok = sync_policy_detail::ForEachObjectField(sc, [&](const std::string& key) -> bool {
    if (key == "probe") { has_probe = true; return sc.ParseString(&out.probe); }
    if (key == "fromEmail") { has_from = true; return sc.ParseString(&out.from_email); }
    if (key == "toEmail") { has_to = true; return sc.ParseString(&out.to_email); }
    if (key == "deviceCount") { has_dev = true; return sc.ParseInt64(&dev_cnt); }
    if (key == "expectedGeneration") { has_gen = true; return sc.ParseInt64(&exp_gen); }
    return sc.SkipValue(1);
  });
  if (!ok || !sc.AtEnd() || !has_probe || !has_from || !has_to || !has_dev || !has_gen ||
      (out.probe != "has_data" && out.probe != "empty") || dev_cnt < 0 || exp_gen < 0 || exp_gen > kSyncMaxSafeJsonInt)
    return std::nullopt;
  out.from_email = ValidateExpectedSyncEmail(out.from_email);
  out.to_email = ValidateExpectedSyncEmail(out.to_email);
  if (out.from_email.empty() || out.to_email.empty() ||
      SyncEmailsEqualIgnoreCase(out.from_email, out.to_email)) {
    return std::nullopt;
  }
  out.device_count = dev_cnt > 1000000 ? 1000000 : static_cast<int>(dev_cnt);
  out.expected_generation = static_cast<uint64_t>(exp_gen);
  return out;
}

inline std::optional<ProbeProfileOutput> ParseProbeProfileJson(std::string_view raw_json) {
  const std::string_view trimmed = sync_policy_detail::TrimAsciiWhitespace(raw_json);
  if (trimmed.empty() || !IsSafeSyncJsonPayload(trimmed)) return std::nullopt;
  sync_policy_detail::JsonScanner sc(trimmed);
  ProbeProfileOutput out;
  bool has_probe = false, has_email = false, has_pid = false, has_match = false, has_dev = false;
  int64_t dev_cnt = -1;
  const bool ok = sync_policy_detail::ForEachObjectField(sc, [&](const std::string& key) -> bool {
    if (key == "probe") { has_probe = true; return sc.ParseString(&out.probe); }
    if (key == "email") { has_email = true; return sc.ParseString(&out.email); }
    if (key == "profileId") { has_pid = true; return sc.ParseString(&out.profile_id); }
    if (key == "hasMatchingProfile") { has_match = true; return sc.ParseBool(&out.has_matching_profile); }
    if (key == "deviceCount") { has_dev = true; return sc.ParseInt64(&dev_cnt); }
    return sc.SkipValue(1);
  });
  if (!ok || !sc.AtEnd() || !has_probe || !has_email || !has_pid || !has_match || !has_dev ||
      (out.probe != "has_data" && out.probe != "empty") || dev_cnt < 0 || out.profile_id.empty())
    return std::nullopt;
  out.email = ValidateExpectedSyncEmail(out.email);
  out.profile_id = ValidateSyncProfileId(out.profile_id);
  if (out.email.empty() || out.profile_id.empty()) return std::nullopt;
  out.device_count = dev_cnt > 1000000 ? 1000000 : static_cast<int>(dev_cnt);
  return out;
}

inline bool ParseCancelAccountSwitchJson(std::string_view raw_json) {
  const std::string_view trimmed = sync_policy_detail::TrimAsciiWhitespace(raw_json);
  if (trimmed.empty() || !IsSafeSyncJsonPayload(trimmed)) return false;
  sync_policy_detail::JsonScanner sc(trimmed);
  bool has_cancelled = false, cancelled = false;
  const bool ok = sync_policy_detail::ForEachObjectField(sc, [&](const std::string& key) -> bool {
    if (key == "cancelled") { has_cancelled = true; return sc.ParseBool(&cancelled); }
    return sc.SkipValue(1);
  });
  return ok && sc.AtEnd() && has_cancelled && cancelled;
}

struct ReconcileOutput {
  bool committed = false;
  std::string confirm_profile, account_email;
};

inline std::optional<ReconcileOutput> ParseReconcileOutputJson(std::string_view raw_json) {
  const std::string_view trimmed = sync_policy_detail::TrimAsciiWhitespace(raw_json);
  if (trimmed.empty() || !IsSafeSyncJsonPayload(trimmed)) return std::nullopt;
  sync_policy_detail::JsonScanner sc(trimmed);
  ReconcileOutput out;
  bool has_reconciled = false, reconciled = false;
  const bool ok = sync_policy_detail::ForEachObjectField(sc, [&](const std::string& key) -> bool {
    if (key == "reconciled") { has_reconciled = true; return sc.ParseBool(&reconciled); }
    if (key == "committed") return sc.ParseBool(&out.committed);
    if (key == "confirmProfile") return sc.ParseString(&out.confirm_profile);
    if (key == "accountEmail") return sc.ParseString(&out.account_email);
    return sc.SkipValue(1);
  });
  if (!ok || !sc.AtEnd() || !has_reconciled || !reconciled) return std::nullopt;
  if (out.committed) {
    out.account_email = ValidateExpectedSyncEmail(out.account_email);
    if (out.account_email.empty()) return std::nullopt;
    if (!out.confirm_profile.empty()) {
      out.confirm_profile = ValidateSyncProfileId(out.confirm_profile);
      if (out.confirm_profile.empty()) return std::nullopt;
    }
  } else {
    out.confirm_profile.clear();
    out.account_email.clear();
  }
  return out;
}

inline bool ParseReconcileJson(std::string_view raw_json) {
  return ParseReconcileOutputJson(raw_json).has_value();
}

inline SyncStatusInfo ResolveReconcileCommandResult(
    int exit_code, bool timed_out, bool cancelled,
    std::string_view captured_stdout, bool stdout_truncated) {
  SyncStatusInfo st;
  if (timed_out || cancelled || exit_code != 0 || stdout_truncated) {
    st.state = "error";
    st.message = timed_out
                     ? "sync_command_timeout"
                     : (cancelled
                            ? "sync_command_cancelled"
                            : (stdout_truncated ? "sync_output_truncated"
                                                : "sync_command_failed"));
    return st;
  }
  if (auto r = ParseReconcileOutputJson(captured_stdout)) {
    st.state = "ok";
    st.reconcile_committed = r->committed;
    st.reconcile_confirm_profile = std::move(r->confirm_profile);
    st.reconcile_account_email = std::move(r->account_email);
    return st;
  }
  st.state = "error";
  st.message = "reconcile_invalid_output";
  return st;
}

inline SyncStatusInfo ResolveStagedLoginCommandResult(
    int exit_code, bool timed_out, bool cancelled, bool aborted,
    const SyncStatusInfo& disk_status, std::string_view captured_stdout,
    bool stdout_truncated) {
  SyncStatusInfo out = disk_status;
  if (timed_out) {
    out.staged_switch_error = "sync_command_timeout";
    return out;
  }
  if (cancelled) {
    out.staged_switch_error = "sync_command_cancelled";
    return out;
  }
  if (aborted) {
    out.staged_switch_error = "sync_command_aborted";
    return out;
  }
  if (exit_code != 0) {
    out.staged_switch_error = "sync_command_failed";
    return out;
  }
  if (stdout_truncated) {
    out.staged_switch_error = "sync_output_truncated";
    return out;
  }
  StagedSwitchOutput sw;
  const StagedLoginJsonKind kind = ParseStagedSwitchLoginJsonStrict(captured_stdout, &sw);
  if (kind == StagedLoginJsonKind::kStagedSwitch) {
    out.staged_switch_active = true;
    out.staged_from_email = std::move(sw.from_email);
    out.staged_to_email = std::move(sw.to_email);
    out.staged_expected_generation = sw.expected_generation;
  } else if (kind == StagedLoginJsonKind::kInvalid) {
    out.staged_switch_error = "staged_switch_invalid_output";
  }
  return out;
}

inline SyncStatusInfo ResolveConfirmSwitchCommandResult(
    int exit_code, bool timed_out, bool cancelled,
    const SyncStatusInfo& disk_status, std::string_view expected_email) {
  SyncStatusInfo st;
  if (timed_out || cancelled || exit_code != 0) {
    st.state = "error";
    st.message = timed_out ? "sync_command_timeout" : (cancelled ? "sync_command_cancelled" : "sync_command_failed");
    return st;
  }
  const std::string ve = ValidateExpectedSyncEmail(expected_email);
  if (disk_status.state == "error" || disk_status.state == "signed_out" ||
      disk_status.state == "paused_reauth" || ve.empty() ||
      !SyncEmailsEqualIgnoreCase(disk_status.account_email, ve)) {
    st.state = "error"; st.message = "confirm_status_mismatch"; return st;
  }
  st = disk_status; st.state = "ok"; return st;
}

// Projects per-profile sync state for `syncStatus.profiles[]` (aligned with `sync_ui.pion:424-455`).
inline SyncProfileProjection ProjectSyncProfileItemState(
    const InstallSyncConfig& cfg,
    std::string_view local_profile_dir,
    bool is_loaded,
    bool is_syncing,
    bool is_foreign_paused_mem,
    std::string_view fallback_foreign_email = {}) {
  if (!cfg.feature_enabled || !cfg.enabled || cfg.account_email.empty()) {
    return {"local_only", {}};
  }
  const ProfileBucketBinding* b = FindProfileBucketBinding(cfg, local_profile_dir);
  if ((b && b->foreign_account_paused) || is_foreign_paused_mem) {
    std::string pe = (b && !b->foreign_account_email.empty())
                         ? b->foreign_account_email
                         : ValidateExpectedSyncEmail(fallback_foreign_email);
    return {"paused_mismatch", std::move(pe)};
  }
  if (b && IsUnlinkedRemoteDeleteActiveForAccount(cfg, *b)) {
    return {"deleted_remotely", {}};
  }
  if (ShouldBlockUploadForProfile(cfg, local_profile_dir)) {
    return {"local_only", {}};
  }
  if (is_syncing) return {"syncing", {}};
  if (!is_loaded) return {"syncs_when_opened", {}};
  return {"synced", {}};
}

enum class PendingSwitchViewAction { kKeep, kClear, kShowAccount };

// Pure view-projection rule for `pendingSwitch`: preserves a valid same-generation
// staged account switch even when `snap.signed_out == true`.
inline PendingSwitchViewAction ResolvePendingSwitchViewAction(
    bool feature_enabled,
    bool enabled,
    uint64_t cfg_auth_generation,
    std::string_view cfg_account_email,
    const HelperInstallStateSnapshot& snap,
    std::string_view cur_kind,
    std::string_view cur_from_email,
    std::string_view cur_to_email,
    uint64_t cur_expected_generation) {
  if (!feature_enabled || (snap.valid && snap.has_pending_auth)) {
    return PendingSwitchViewAction::kClear;
  }
  if (snap.valid && snap.has_staged_switch &&
      snap.staged_expected_generation == cfg_auth_generation) {
    const bool same = cur_kind == "account" &&
                      SyncEmailsEqualIgnoreCase(cur_from_email, snap.staged_from_email) &&
                      SyncEmailsEqualIgnoreCase(cur_to_email, snap.staged_to_email) &&
                      cur_expected_generation == snap.staged_expected_generation;
    return same ? PendingSwitchViewAction::kKeep : PendingSwitchViewAction::kShowAccount;
  }
  if (snap.valid && snap.signed_out) {
    return PendingSwitchViewAction::kClear;
  }
  if (cur_kind == "account" && snap.valid &&
      (!snap.has_staged_switch || snap.staged_expected_generation != cfg_auth_generation)) {
    return PendingSwitchViewAction::kClear;
  }
  if (cur_kind == "profile" &&
      (!enabled || cfg_account_email.empty() ||
       !SyncEmailsEqualIgnoreCase(cur_to_email, cfg_account_email))) {
    return PendingSwitchViewAction::kClear;
  }
  return PendingSwitchViewAction::kKeep;
}

namespace install_sync_detail {

// Aligns with `sync/pion/core/src/profiles.pion:39-57` (`validate_index_space_id`).
inline bool IsValidIndexSpaceId(std::string_view id) {
  if (id.empty() || sync_policy_detail::TrimAsciiWhitespace(id).size() != id.size()) return false;
  if (id == "." || id == ".." || id.find("..") != std::string_view::npos) return false;
  std::string lower; lower.reserve(id.size());
  for (char ch : id) {
    const unsigned char b = static_cast<unsigned char>(ch);
    if (b < 0x20u || b == 0x7Fu || ch == '/' || ch == '\\') return false;
    lower.push_back(sync_policy_detail::ToLowerAscii(ch));
  }
  const size_t dot = lower.find('.');
  const std::string_view base = dot == std::string_view::npos ? std::string_view(lower) : std::string_view(lower).substr(0, dot);
  if (base == "con" || base == "prn" || base == "aux" || base == "nul") return false;
  if (base.size() == 4 && (base.substr(0, 3) == "com" || base.substr(0, 3) == "lpt") && base[3] >= '1' && base[3] <= '9') return false;
  return true;
}

inline bool ConsumeNull(sync_policy_detail::JsonScanner& sc) { sc.SkipWhitespace(); return sc.Peek('n') && sc.SkipValue(0); }

inline bool HasCaseCollidingId(const std::vector<std::string>& seen, std::string_view id) {
  for (const auto& prev : seen) if (BucketIdEqualsIgnoreCase(prev, id) && prev != id) return true;
  return false;
}

inline bool ParseProfileIndexEntry(sync_policy_detail::JsonScanner& sc, bool is_space_owner,
                                   InboxProfileEntry* out_prof, InboxSpaceOwnerEntry* out_owner, std::string* out_id) {
  if (!sc.Consume('{')) return false;
  bool has_id = false, has_upd = false, has_name = false, has_pid = false;
  std::string id, name, pid;
  int64_t upd_ms = 0, del_ms = 0;
  std::optional<int64_t> order;
  std::vector<std::string> seen;
  if (!sc.Consume('}')) {
    while (true) {
      std::string k;
      if (!sc.ParseString(&k) || !sc.Consume(':')) return false;
      for (const auto& sk : seen) if (sk == k) return false;
      seen.push_back(k);
      if (k == "id") { if (!sc.ParseString(&id)) return false; has_id = true; }
      else if (k == "updated_at_ms") { if (!sc.ParseInt64(&upd_ms) || upd_ms < 0 || upd_ms > kSyncMaxSafeJsonInt) return false; has_upd = true; }
      else if (k == "deleted_at_ms") { if (!ConsumeNull(sc) && (!sc.ParseInt64(&del_ms) || del_ms <= 0 || del_ms > kSyncMaxSafeJsonInt)) return false; }
      else if (k == "order") { int64_t ov = 0; if (!ConsumeNull(sc)) { if (!sc.ParseInt64(&ov)) return false; order = ov; } }
      else if (!is_space_owner && k == "name") { if (!ConsumeNull(sc)) { if (!sc.ParseString(&name)) return false; has_name = true; } }
      else if (is_space_owner && k == "profile_id") { if (!ConsumeNull(sc)) { if (!sc.ParseString(&pid)) return false; has_pid = true; } }
      else if (!sc.SkipValue(1)) return false;
      if (sc.Consume('}')) break;
      if (!sc.Consume(',')) return false;
    }
  }
  if (!has_id || !has_upd) return false;
  if (is_space_owner) {
    if (!IsValidIndexSpaceId(id) || (del_ms == 0 && (!has_pid || pid.empty() || ValidateSyncProfileId(pid).empty()))) return false;
    if (out_owner) *out_owner = {id, std::move(pid), upd_ms, del_ms};
  } else {
    if (id.empty() || ValidateSyncProfileId(id).empty() || (del_ms == 0 && !has_name)) return false;
    if (out_prof) *out_prof = {id, std::move(name), upd_ms, del_ms, order};
  }
  if (out_id) *out_id = std::move(id);
  return true;
}

}  // namespace install_sync_detail

// Strict `profile_index` parser aligned with `sync/pion/core/src/schema.pion:375-415`
// and `sync/pion/core/src/profiles.pion:39-57,150-158`.
inline std::optional<InboxProfileIndexDoc> ParseInboxProfileIndexDoc(std::string_view raw_json) {
  if (raw_json.empty() || !IsSafeSyncJsonPayload(raw_json)) return std::nullopt;
  sync_policy_detail::JsonScanner sc(raw_json);
  if (!sc.Consume('{')) return std::nullopt;
  InboxProfileIndexDoc doc;
  bool has_ver = false, has_upd = false, has_prim = false, has_profs = false, has_owners = false;
  std::vector<std::string> seen_top, seen_prof_ids, seen_space_ids;
  if (!sc.Consume('}')) {
    while (true) {
      std::string k;
      if (!sc.ParseString(&k) || !sc.Consume(':')) return std::nullopt;
      for (const auto& sk : seen_top) if (sk == k) return std::nullopt;
      seen_top.push_back(k);
      if (k == "schema_version") { int64_t v = 0; if (!sc.ParseInt64(&v) || v != 1) return std::nullopt; doc.schema_version = 1; has_ver = true; }
      else if (k == "updated_at_ms") { if (!sc.ParseInt64(&doc.updated_at_ms) || doc.updated_at_ms < 0 || doc.updated_at_ms > kSyncMaxSafeJsonInt) return std::nullopt; has_upd = true; }
      else if (k == "primary_profile_id") { std::string pid; if (!sc.ParseString(&pid) || pid.empty() || ValidateSyncProfileId(pid).empty()) return std::nullopt; doc.primary_profile_id = std::move(pid); has_prim = true; }
      else if (k == "profiles" || k == "space_owners") {
        const bool is_owner = (k == "space_owners");
        if (!sc.Consume('[')) return std::nullopt;
        if (!sc.Consume(']')) {
          while (true) {
            InboxProfileEntry pe; InboxSpaceOwnerEntry so; std::string eid;
            if (!install_sync_detail::ParseProfileIndexEntry(sc, is_owner, is_owner ? nullptr : &pe, is_owner ? &so : nullptr, &eid)) return std::nullopt;
            auto& id_list = is_owner ? seen_space_ids : seen_prof_ids;
            if (install_sync_detail::HasCaseCollidingId(id_list, eid)) return std::nullopt;
            id_list.push_back(std::move(eid));
            if (is_owner) doc.space_owners.push_back(std::move(so));
            else doc.profiles.push_back(std::move(pe));
            if (sc.Consume(']')) break;
            if (!sc.Consume(',')) return std::nullopt;
          }
        }
        if (is_owner) has_owners = true; else has_profs = true;
      } else if (!sc.SkipValue(1)) return std::nullopt;
      if (sc.Consume('}')) break;
      if (!sc.Consume(',')) return std::nullopt;
    }
  }
  if (!sc.AtEnd() || !has_ver || !has_upd || !has_prim || !has_profs || !has_owners) return std::nullopt;
  return doc;
}

// Returns 1 if profile_id is live in index.profiles, -1 if tombstoned, 0 if missing.
inline int LookupProfileStatusInIndex(const InboxProfileIndexDoc& index, std::string_view profile_id) {
  if (profile_id.empty()) return 0;
  bool found = false, best_deleted = false;
  int64_t best_ts = -1;
  for (const auto& p : index.profiles) {
    if (!install_sync_detail::BucketIdEqualsIgnoreCase(p.id, profile_id)) continue;
    const int64_t eff_ts = SyncLwwEffectiveTs(p.updated_at_ms, p.deleted_at_ms);
    const bool is_del = p.deleted_at_ms > 0;
    if (!found || eff_ts > best_ts || (eff_ts == best_ts && is_del && !best_deleted)) {
      found = true; best_ts = eff_ts; best_deleted = is_del;
    }
  }
  return !found ? 0 : (best_deleted ? -1 : 1);
}

inline bool IsProfileIdTombstonedInIndex(const InboxProfileIndexDoc& index, std::string_view profile_id) {
  return LookupProfileStatusInIndex(index, profile_id) < 0;
}

// Primary-bucket alias hard isolation: cloud primary identity is exclusively `index.primary_profile_id`.
// Primary binding is remote-deleted iff `index.primary_profile_id` itself is tombstoned (never by literal `"primary"`).
inline bool IsBindingRemoteDeletedInIndex(const ProfileBucketBinding& binding, const InboxProfileIndexDoc& index) {
  if (binding.is_primary ||
      install_sync_detail::BucketIdEqualsIgnoreCase(binding.bucket_id, kPrimarySyncBucketId) ||
      install_sync_detail::BucketIdEqualsIgnoreCase(binding.bucket_id, index.primary_profile_id)) {
    return IsProfileIdTombstonedInIndex(index, index.primary_profile_id);
  }
  return IsProfileIdTombstonedInIndex(index, binding.bucket_id);
}

inline bool IsBucketBoundLocally(const InstallSyncConfig& cfg, std::string_view bucket_id) {
  for (const auto& b : cfg.bucket_bindings)
    if (install_sync_detail::BucketIdEqualsIgnoreCase(b.bucket_id, bucket_id)) return true;
  return false;
}

// Computes remote live non-primary profiles missing local profile bindings.
// Matches strictly by `entry.id` (never merges different IDs with identical `display_name`).
inline std::vector<MissingLocalProfilePlanItem> ComputeMissingRemoteProfiles(
    const InstallSyncConfig& committed, const InstallSyncConfig* in_flight,
    const InboxProfileIndexDoc& index, std::string_view account_email) {
  std::vector<InboxProfileEntry> winners;
  for (const auto& p : index.profiles) {
    if (p.id.empty() || ValidateSecondaryBucketId(p.id).empty()) continue;
    if (install_sync_detail::BucketIdEqualsIgnoreCase(p.id, index.primary_profile_id)) continue;
    const int64_t pts = SyncLwwEffectiveTs(p.updated_at_ms, p.deleted_at_ms);
    bool merged = false;
    for (auto& w : winners) {
      if (!install_sync_detail::BucketIdEqualsIgnoreCase(w.id, p.id)) continue;
      merged = true;
      const int64_t wts = SyncLwwEffectiveTs(w.updated_at_ms, w.deleted_at_ms);
      if (pts > wts || (pts == wts && p.deleted_at_ms > 0 && w.deleted_at_ms <= 0)) w = p;
      break;
    }
    if (!merged) winners.push_back(p);
  }
  std::vector<MissingLocalProfilePlanItem> out;
  for (const auto& w : winners) {
    if (w.deleted_at_ms > 0) continue;
    if (IsBucketBoundLocally(committed, w.id) || (in_flight && IsBucketBoundLocally(*in_flight, w.id))) continue;
    if (FindRemoteUnlinkRecord(committed, w.id, account_email) != nullptr ||
        (in_flight && FindRemoteUnlinkRecord(*in_flight, w.id, account_email) != nullptr)) continue;
    out.push_back({w.id, w.name, w.order});
  }
  std::sort(out.begin(), out.end(), [](const MissingLocalProfilePlanItem& a, const MissingLocalProfilePlanItem& b) {
    const int64_t oa = a.order.value_or(kSyncMaxSafeJsonInt), ob = b.order.value_or(kSyncMaxSafeJsonInt);
    return oa != ob ? oa < ob : a.bucket_id < b.bucket_id;
  });
  return out;
}

enum class SpaceOwnerLookupKind { kUnowned, kTombstoned, kOwned };
struct SpaceOwnerLookupResult {
  SpaceOwnerLookupKind kind = SpaceOwnerLookupKind::kUnowned;
  std::string bucket_id;
  int64_t updated_at_ms = 0;
};

inline SpaceOwnerLookupResult LookupAuthoritativeSpaceOwner(
    const InboxProfileIndexDoc& index, std::string_view space_id) {
  if (space_id.empty()) return {};
  const InboxSpaceOwnerEntry* best = nullptr;
  int64_t best_ts = -1;
  for (const auto& so : index.space_owners) {
    if (so.space_id != space_id) continue;
    const int64_t ts = SyncLwwEffectiveTs(so.updated_at_ms, so.deleted_at_ms);
    if (!best || ts > best_ts || (ts == best_ts && so.deleted_at_ms > 0 && best->deleted_at_ms <= 0)) {
      best = &so; best_ts = ts;
    }
  }
  if (!best) return {};
  if (best->deleted_at_ms > 0) return {SpaceOwnerLookupKind::kTombstoned, {}, best_ts};
  if (best->profile_id.empty()) return {};
  return {SpaceOwnerLookupKind::kOwned, best->profile_id, best->updated_at_ms};
}

inline std::optional<std::string> ResolveAuthoritativeSpaceOwnerBucket(
    const InboxProfileIndexDoc& index, std::string_view space_id) {
  const auto res = LookupAuthoritativeSpaceOwner(index, space_id);
  return res.kind == SpaceOwnerLookupKind::kOwned ? std::optional<std::string>(res.bucket_id) : std::nullopt;
}

// Fail-closed `space_owners` isolation gate: holds live remote spaces whose owner
// entry is tombstoned (`kTombstoned`) or owned by any unprovisioned, unbound, other,
// or remote-deleted/unlinked bucket so they never leak/resurrect into `Default`.
inline bool ShouldHoldRemoteSpaceForOwnerIsolation(
    const InstallSyncConfig& cfg, std::string_view target_local_profile_dir,
    const InboxProfileIndexDoc& index, std::string_view space_id) {
  const auto lookup = LookupAuthoritativeSpaceOwner(index, space_id);
  if (lookup.kind == SpaceOwnerLookupKind::kUnowned) return false;
  if (lookup.kind == SpaceOwnerLookupKind::kTombstoned) return true;
  const std::string& owner = lookup.bucket_id;
  const ProfileBucketBinding* b = FindProfileBucketBinding(cfg, target_local_profile_dir);
  if (!b) return true;
  const bool owner_is_primary = !index.primary_profile_id.empty()
      ? install_sync_detail::BucketIdEqualsIgnoreCase(owner, index.primary_profile_id)
      : install_sync_detail::BucketIdEqualsIgnoreCase(owner, kPrimarySyncBucketId);
  if (owner_is_primary) {
    const bool target_is_primary =
        b->is_primary || install_sync_detail::BucketIdEqualsIgnoreCase(b->bucket_id, kPrimarySyncBucketId);
    return !target_is_primary || IsUnlinkedRemoteDeleteActiveForAccount(cfg, *b) ||
           (!index.primary_profile_id.empty() && LookupProfileStatusInIndex(index, index.primary_profile_id) != 1);
  }
  if (LookupProfileStatusInIndex(index, owner) != 1) return true;
  if (b->is_primary || !install_sync_detail::BucketIdEqualsIgnoreCase(b->bucket_id, owner)) return true;
  return IsUnlinkedRemoteDeleteActiveForAccount(cfg, *b) ||
         b->foreign_account_paused || b->legacy_root_conflict_paused;
}

// Pure inbox patch entry filter: always allows deletion tombstones (`is_tombstone == true`)
// so cross-bucket move Step 3 tombstones can clear stale copies in old profiles, while
// strictly holding live entries owned by unprovisioned/unbound/other/unlinked buckets.
inline bool ShouldFilterRemoteSpacePatchEntry(
    const InstallSyncConfig& cfg, std::string_view target_local_profile_dir,
    const InboxProfileIndexDoc& index, std::string_view space_id, bool is_tombstone) {
  if (is_tombstone || space_id.empty()) return false;
  return ShouldHoldRemoteSpaceForOwnerIsolation(cfg, target_local_profile_dir, index, space_id);
}

// Collects `space_id -> owner_updated_at_ms` for spaces authoritatively owned by
// `target_local_profile_dir` (active, bound, non-tombstoned, non-unlinked).
inline std::map<std::string, int64_t> CollectAuthoritativelyOwnedSpacesForProfile(
    const InstallSyncConfig& cfg, std::string_view target_local_profile_dir,
    const InboxProfileIndexDoc& index) {
  std::map<std::string, int64_t> out;
  for (const auto& so : index.space_owners) {
    if (so.space_id.empty() || out.contains(so.space_id)) continue;
    const auto lookup = LookupAuthoritativeSpaceOwner(index, so.space_id);
    if (lookup.kind != SpaceOwnerLookupKind::kOwned || lookup.updated_at_ms <= 0) continue;
    if (!ShouldHoldRemoteSpaceForOwnerIsolation(cfg, target_local_profile_dir, index, so.space_id)) {
      out[so.space_id] = lookup.updated_at_ms;
    }
  }
  return out;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SYNC_INSTALL_POLICY_H_
