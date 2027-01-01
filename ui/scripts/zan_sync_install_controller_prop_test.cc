// Deterministic property-based fuzzer & bounded exhaustive state-space model
// checker for InstallSyncControllerCore (PDR-014/016).
// Pure C++20, zero Chromium/OS headers, clean under -Wunsafe-buffer-usage
// -Werror and ASan/UBSan.

#include "chrome/browser/ui/zan/zan_sync_install_controller_policy.h"
#include "chrome/browser/ui/zan/zan_sync_scheduler.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

inline void AppendU64(std::string& out, uint64_t v) {
  std::array<char, 24> buf{};
  size_t n = 0;
  do {
    buf[n++] = static_cast<char>('0' + (v % 10));
    v /= 10;
  } while (v != 0);
  while (n > 0) {
    out.push_back(buf[--n]);
  }
}

inline void AppendI64(std::string& out, int64_t v) {
  if (v < 0) {
    out.push_back('-');
    const uint64_t mag = static_cast<uint64_t>(-(v + 1)) + 1ULL;
    AppendU64(out, mag);
    return;
  }
  AppendU64(out, static_cast<uint64_t>(v));
}

inline void AppendBool(std::string& out, bool v) {
  out.push_back(v ? '1' : '0');
}

constexpr std::array<std::string_view, 3> kProfiles = {
    "Default", "Profile 1", "Profile 2"};
constexpr std::array<std::string_view, 3> kEmails = {
    "", "alice@example.com", "bob@example.com"};
constexpr std::array<std::string_view, 6> kSecondaryBuckets = {
    "p_1111222233334444", "p_5555666677778888",
    "p_9999aaaabbbbcccc", "p_ddddeeeeffff0000",
    "default",            "primary"};

constexpr std::array<std::string_view, 6> kScopes = {
    "tabs", "history", "spaces", "bookmarks", "extensions", "invalid_scope"};

enum class PersistMode { kAsync, kSyncOk, kSyncFail };

struct Rng {
  uint64_t state;
  explicit Rng(uint64_t seed) : state(seed ? seed : 0x9e3779b97f4a7c15ULL) {}
  uint64_t NextU64() {
    uint64_t x = state;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    state = x;
    return x * 2685821657736338717ULL;
  }
  uint32_t Range(uint32_t n) {
    return n == 0 ? 0 : static_cast<uint32_t>(NextU64() % n);
  }
  bool Chance(uint32_t num, uint32_t den) { return Range(den) < num; }
};

bool BindingEqual(const zan::ProfileBucketBinding& a,
                  const zan::ProfileBucketBinding& b) {
  return a.local_profile_dir == b.local_profile_dir &&
         a.bucket_id == b.bucket_id &&
         a.foreign_account_email == b.foreign_account_email &&
         a.is_primary == b.is_primary &&
         a.foreign_account_paused == b.foreign_account_paused &&
         a.legacy_root_conflict_paused == b.legacy_root_conflict_paused &&
         a.unlinked_remote_delete == b.unlinked_remote_delete;
}

bool ConfigEqual(const zan::InstallSyncConfig& a,
                 const zan::InstallSyncConfig& b) {
  if (a.schema_version != b.schema_version || a.migrated != b.migrated ||
      a.explicitly_disabled != b.explicitly_disabled ||
      a.feature_enabled != b.feature_enabled || a.enabled != b.enabled ||
      a.has_explicit_scopes != b.has_explicit_scopes || a.tabs != b.tabs ||
      a.history != b.history || a.spaces != b.spaces ||
      a.bookmarks != b.bookmarks || a.extensions != b.extensions ||
      a.account_email != b.account_email ||
      a.last_synced_email != b.last_synced_email ||
      a.device_id != b.device_id ||
      a.primary_profile_slug != b.primary_profile_slug ||
      a.auth_generation != b.auth_generation ||
      a.bucket_bindings.size() != b.bucket_bindings.size()) {
    return false;
  }
  for (size_t i = 0; i < a.bucket_bindings.size(); ++i) {
    if (!BindingEqual(a.bucket_bindings[i], b.bucket_bindings[i])) {
      return false;
    }
  }
  return true;
}

struct Violation {
  std::string invariant;
  std::string detail;
  std::vector<std::string> trace;
};

// Independent ghost model (ExpectedOracle): tracks expected verification epochs,
// high-water generation, and write queue purely from external driver inputs and
// persist callbacks — never trusting the SUT's own status getters to self-certify.
enum class OracleIntentKind : uint8_t {
  kApplyHelper,
  kScanComplete,
  kBindBucket,
  kConfirmForeign,
  kSignOut,
  kUnlinkRemote,
  kSetFeatureEnabled,
  kSetScope,
  kSetSyncEnabled,
};

struct OracleIntent {
  uint64_t id = 0;
  OracleIntentKind kind = OracleIntentKind::kApplyHelper;
  uint64_t target_gen = 0;
  uint64_t verify_epoch = 0;
  bool bool_arg = false;
  std::string dir;
  std::string arg;
  zan::HelperInstallStateSnapshot snap;
  std::vector<zan::ProfileScanObservation> scan_obs;
};

struct ExpectedOracle {
  bool hydrated = false;
  uint64_t cfg_gen = 0;
  uint64_t high_water_gen = 0;
  uint64_t required_epoch = 0;
  uint64_t verified_epoch = 0;
  bool in_flight = false;
  uint64_t started_epoch = 0;

  uint64_t next_intent_id = 1;
  bool has_in_flight_write = false;
  OracleIntent in_flight_write;
  uint64_t in_flight_cand_gen = 0;
  std::string in_flight_prev_email;
  std::string in_flight_prev_last_email;
  std::deque<OracleIntent> queue;
  std::vector<zan::ProfileScanObservation> committed_scan_obs;
  zan::HelperInstallStateSnapshot committed_helper_snap;
  std::vector<std::string> legacy_conflict_slugs;

  bool NeedsVerification() const { return verified_epoch < required_epoch; }
  bool HasUncommittedHighWater() const { return cfg_gen < high_water_gen; }

  uint64_t EffectiveGen() const {
    uint64_t g = (std::max)(high_water_gen, cfg_gen);
    if (has_in_flight_write) {
      g = (std::max)(g, (std::max)(in_flight_cand_gen, in_flight_write.target_gen));
    }
    for (const auto& e : queue) {
      g = (std::max)(g, e.target_gen);
    }
    return g;
  }

  bool HasPendingBindForDir(std::string_view dir) const {
    if (has_in_flight_write &&
        in_flight_write.kind == OracleIntentKind::kBindBucket &&
        in_flight_write.dir == dir) {
      return true;
    }
    for (const auto& e : queue) {
      if (e.kind == OracleIntentKind::kBindBucket && e.dir == dir) return true;
    }
    return false;
  }

  static bool HasBindingBySlug(const zan::InstallSyncConfig& cfg, std::string_view slug) {
    if (slug.empty()) return false;
    for (const auto& b : cfg.bucket_bindings) {
      if (zan::install_sync_detail::BucketIdEqualsIgnoreCase(
              zan::MapProfileDirToSyncSlug(b.local_profile_dir), slug)) {
        return true;
      }
    }
    return false;
  }

  std::vector<std::string> CollectAuthorizedUnpausedSlugs(
      const zan::InstallSyncConfig& cand,
      const zan::HelperInstallStateSnapshot& snap,
      uint64_t prev_gen,
      std::string_view prev_email,
      std::string_view prev_last_email = {}) const {
    std::vector<std::string> slugs;
    const std::string snap_email = zan::ValidateExpectedSyncEmail(snap.account_email);
    if (!snap.valid || snap.signed_out || snap.has_pending_auth ||
        snap.has_staged_switch || snap_email.empty()) {
      return slugs;
    }
    const std::string prior_email =
        !prev_email.empty()
            ? zan::ValidateExpectedSyncEmail(prev_email)
            : (!prev_last_email.empty()
                   ? zan::ValidateExpectedSyncEmail(prev_last_email)
                   : (committed_helper_snap.valid
                          ? zan::ValidateExpectedSyncEmail(committed_helper_snap.account_email)
                          : std::string()));
    const bool id_or_gen_changed =
        snap.auth_generation > prev_gen ||
        (!prev_email.empty() && !zan::SyncEmailsEqualIgnoreCase(prev_email, snap_email)) ||
        (committed_helper_snap.valid &&
         (snap.auth_generation > committed_helper_snap.auth_generation ||
          (!committed_helper_snap.account_email.empty() &&
           !zan::SyncEmailsEqualIgnoreCase(committed_helper_snap.account_email, snap_email))));
    for (const auto& obs : committed_scan_obs) {
      const std::string slug = zan::MapProfileDirToSyncSlug(obs.local_profile_dir);
      if (slug.empty() || zan::install_sync_detail::ContainsSlug(snap.paused_foreign_dirs, slug)) {
        continue;
      }
      const bool bound_or_primary =
          HasBindingBySlug(cand, slug) ||
          (!cand.primary_profile_slug.empty() &&
           zan::install_sync_detail::BucketIdEqualsIgnoreCase(slug, cand.primary_profile_slug));
      if (!bound_or_primary) continue;
      const bool removed_from_paused =
          committed_helper_snap.valid &&
          zan::install_sync_detail::ContainsSlug(committed_helper_snap.paused_foreign_dirs, slug);
      const std::string obs_email = zan::ValidateExpectedSyncEmail(obs.account_email);
      const bool matches_prior_email =
          !obs_email.empty() && !prior_email.empty() &&
          zan::SyncEmailsEqualIgnoreCase(obs_email, prior_email);
      if (removed_from_paused || (id_or_gen_changed && matches_prior_email)) {
        slugs.push_back(slug);
      }
    }
    return slugs;
  }

  void ApplyCommittedHelperSnapToScanObs(const zan::InstallSyncConfig& cand,
                                         const zan::HelperInstallStateSnapshot& snap,
                                         uint64_t prev_gen,
                                         std::string_view prev_email,
                                         std::string_view prev_last_email = {}) {
    const auto unpaused = CollectAuthorizedUnpausedSlugs(
        cand, snap, prev_gen, prev_email, prev_last_email);
    if (snap.valid && snap.auth_generation >= committed_helper_snap.auth_generation) {
      committed_helper_snap = snap;
    }
    if (!unpaused.empty()) {
      const std::string snap_email = zan::ValidateExpectedSyncEmail(snap.account_email);
      for (auto& obs : committed_scan_obs) {
        const std::string slug = zan::MapProfileDirToSyncSlug(obs.local_profile_dir);
        if (zan::install_sync_detail::ContainsSlug(unpaused, slug)) {
          obs.account_email = snap_email;
        }
      }
    }
  }

  bool WouldApplyHelperMutate(const OracleIntent& entry,
                              const zan::InstallSyncConfig& committed) const {
    if (!entry.snap.valid || entry.snap.auth_generation < committed.auth_generation) {
      return false;
    }
    const uint64_t prev_gen = committed.auth_generation;
    const std::string prev_email = committed.account_email;
    const std::string prev_last_email = committed.last_synced_email;
    zan::InstallSyncConfig cand = committed;
    const bool a = zan::ApplyHelperInstallState(cand, entry.snap);
    const auto skip = CollectAuthorizedUnpausedSlugs(
        cand, entry.snap, prev_gen, prev_email, prev_last_email);
    bool b = false;
    if (!cand.account_email.empty()) {
      for (const auto& obs : committed_scan_obs) {
        const std::string oe = zan::ValidateExpectedSyncEmail(obs.account_email);
        if (oe.empty() || zan::SyncEmailsEqualIgnoreCase(oe, cand.account_email)) {
          continue;
        }
        const std::string oslug = zan::MapProfileDirToSyncSlug(obs.local_profile_dir);
        if (zan::install_sync_detail::ContainsSlug(skip, oslug)) {
          continue;
        }
        for (auto& binding : cand.bucket_bindings) {
          if (zan::install_sync_detail::BucketIdEqualsIgnoreCase(
                  zan::MapProfileDirToSyncSlug(binding.local_profile_dir), oslug)) {
            if (!binding.foreign_account_paused ||
                binding.foreign_account_email != oe) {
              b = true;
            }
          }
        }
      }
    }
    return a || b;
  }

  void SettleFrontInlineHelpers(const zan::InstallSyncConfig& committed,
                                bool stop_at_mutating) {
    while (!queue.empty() && queue.front().kind == OracleIntentKind::kApplyHelper) {
      const OracleIntent& front = queue.front();
      if (stop_at_mutating && WouldApplyHelperMutate(front, committed)) {
        break;
      }
      OracleIntent settled = std::move(queue.front());
      queue.pop_front();
      if (settled.snap.valid && settled.snap.auth_generation >= cfg_gen) {
        ApplyCommittedHelperSnapToScanObs(committed, settled.snap, committed.auth_generation,
                                          committed.account_email, committed.last_synced_email);
        if (settled.verify_epoch > verified_epoch) {
          verified_epoch = settled.verify_epoch;
        }
      }
    }
  }

  void OnHydrate(const zan::InstallSyncConfig& loaded, bool readable) {
    if (!readable || hydrated) return;
    hydrated = true;
    cfg_gen = loaded.auth_generation;
    high_water_gen = (std::max)(high_water_gen, cfg_gen);
  }

  void OnBeginHelperRefresh(bool force) {
    if (force) ++required_epoch;
    if (!in_flight) {
      in_flight = true;
      started_epoch = required_epoch;
    }
  }

  // Returns completed_epoch for FinishHelperRefresh.
  uint64_t OnFinishHelperRefreshStart(const zan::HelperInstallStateSnapshot& snap) {
    const uint64_t completed_epoch = started_epoch;
    const bool will_rerun = completed_epoch < required_epoch;
    in_flight = will_rerun;
    if (will_rerun) {
      started_epoch = required_epoch;
      return completed_epoch;
    }
    if (snap.valid && snap.auth_generation >= EffectiveGen()) {
      high_water_gen = (std::max)(high_water_gen, snap.auth_generation);
      OracleIntent oi;
      oi.id = next_intent_id++;
      oi.kind = OracleIntentKind::kApplyHelper;
      oi.target_gen = snap.auth_generation;
      oi.verify_epoch = completed_epoch;
      oi.snap = snap;
      queue.push_back(std::move(oi));
    }
    return completed_epoch;
  }

  void OnPersistStarted(const zan::InstallSyncConfig& cand,
                        const zan::InstallSyncConfig& committed) {
    SettleFrontInlineHelpers(committed, /*stop_at_mutating=*/true);
    if (!queue.empty()) {
      in_flight_write = std::move(queue.front());
      queue.pop_front();
      has_in_flight_write = true;
      in_flight_cand_gen = cand.auth_generation;
      in_flight_prev_email = committed.account_email;
      in_flight_prev_last_email = committed.last_synced_email;
    }
  }

  void ClearConfirmedSlug(std::string_view dir, std::string_view account_email) {
    const std::string slug = zan::MapProfileDirToSyncSlug(dir);
    for (auto& obs : committed_scan_obs) {
      if (zan::install_sync_detail::BucketIdEqualsIgnoreCase(
              zan::MapProfileDirToSyncSlug(obs.local_profile_dir), slug)) {
        obs.account_email = std::string(account_email);
      }
    }
  }

  void OnPersistCompleted(bool ok, const zan::InstallSyncConfig& cand) {
    if (!has_in_flight_write) return;
    OracleIntent finished = std::move(in_flight_write);
    has_in_flight_write = false;
    in_flight_cand_gen = 0;
    const std::string prev_email = std::move(in_flight_prev_email);
    const std::string prev_last_email = std::move(in_flight_prev_last_email);
    in_flight_prev_email.clear();
    in_flight_prev_last_email.clear();
    if (ok) {
      const uint64_t prev_gen = cfg_gen;
      cfg_gen = (std::max)(cfg_gen, cand.auth_generation);
      high_water_gen = (std::max)(high_water_gen, cfg_gen);
      if (finished.kind == OracleIntentKind::kApplyHelper) {
        ApplyCommittedHelperSnapToScanObs(cand, finished.snap, prev_gen, prev_email, prev_last_email);
        if (finished.verify_epoch > verified_epoch) {
          verified_epoch = finished.verify_epoch;
        }
      } else if (finished.kind == OracleIntentKind::kScanComplete) {
        if (finished.snap.valid &&
            finished.snap.auth_generation >= committed_helper_snap.auth_generation) {
          committed_helper_snap = finished.snap;
        }
        committed_scan_obs = finished.scan_obs;
      } else if (finished.kind == OracleIntentKind::kConfirmForeign) {
        ClearConfirmedSlug(finished.dir, cand.account_email);
      }
    }
  }

  void OnNonHelperSettledById(uint64_t intent_id, bool ok,
                              const zan::InstallSyncConfig& committed,
                              bool erase_only = false) {
    // If intent_id was already popped into in_flight_write by OnPersistStarted,
    // its settlement was already handled in OnPersistCompleted.
    bool found = false;
    for (const auto& e : queue) {
      if (e.id == intent_id) {
        found = true;
        break;
      }
    }
    if (!found) return;
    if (erase_only) {
      for (auto it = queue.begin(); it != queue.end(); ++it) {
        if (it->id == intent_id) {
          queue.erase(it);
          return;
        }
      }
      return;
    }
    // Any helper intents queued ahead of intent_id that did not persist must
    // have settled inline.
    while (!queue.empty() && queue.front().id != intent_id) {
      if (queue.front().kind == OracleIntentKind::kApplyHelper) {
        OracleIntent settled = std::move(queue.front());
        queue.pop_front();
        if (settled.snap.valid && settled.snap.auth_generation >= cfg_gen) {
          ApplyCommittedHelperSnapToScanObs(committed, settled.snap, committed.auth_generation,
                                            committed.account_email, committed.last_synced_email);
          if (settled.verify_epoch > verified_epoch) {
            verified_epoch = settled.verify_epoch;
          }
        }
      } else {
        break;
      }
    }
    if (!queue.empty() && queue.front().id == intent_id) {
      OracleIntent settled = std::move(queue.front());
      queue.pop_front();
      if (ok && settled.kind == OracleIntentKind::kScanComplete) {
        committed_scan_obs = settled.scan_obs;
      } else if (ok && settled.kind == OracleIntentKind::kConfirmForeign) {
        ClearConfirmedSlug(settled.dir, committed.account_email);
      }
    }
    (void)committed;
  }

  void FlushRemainingInlineHelpers(const zan::InstallSyncConfig& committed) {
    if (!has_in_flight_write) {
      SettleFrontInlineHelpers(committed, /*stop_at_mutating=*/false);
    }
  }

  bool HasForeignScannedEmailFor(std::string_view slug,
                                 std::string_view install_email) const {
    if (install_email.empty()) return false;
    for (const auto& obs : committed_scan_obs) {
      if (zan::install_sync_detail::BucketIdEqualsIgnoreCase(
              zan::MapProfileDirToSyncSlug(obs.local_profile_dir), slug)) {
        const std::string oe = zan::ValidateExpectedSyncEmail(obs.account_email);
        if (!oe.empty() && !zan::SyncEmailsEqualIgnoreCase(oe, install_email)) {
          return true;
        }
      }
    }
    return false;
  }

  void AppendQueueSignature(std::string& out) const {
    auto encode = [&](const OracleIntent& e) {
      AppendI64(out, static_cast<int>(e.kind));
      out.push_back(':');
      AppendU64(out, e.target_gen);
      out.push_back(':');
      AppendU64(out, e.verify_epoch);
      out.push_back(':');
      AppendBool(out, e.bool_arg);
      out.push_back(':');
      out.append(e.dir);
      out.push_back(':');
      out.append(e.arg);
      out.push_back(':');
      AppendBool(out, e.snap.valid);
      out.push_back(':');
      AppendBool(out, e.snap.signed_out);
      out.push_back(':');
      out.append(e.snap.account_email);
      out.push_back(':');
      AppendU64(out, e.snap.paused_foreign_dirs.size());
    };
    if (has_in_flight_write) {
      out.append("F[");
      encode(in_flight_write);
      out.push_back(']');
    }
    out.push_back('Q');
    AppendU64(out, queue.size());
    out.push_back('[');
    for (const auto& e : queue) {
      encode(e);
      out.push_back(',');
    }
    out.push_back(']');
  }
};

struct Harness {
  struct InFlightWrite {
    zan::InstallSyncConfig candidate;
    zan::InstallSyncControllerCore::PersistDoneCallback done;
  };

  zan::InstallSyncControllerCore ctrl;
  ExpectedOracle oracle;
  PersistMode persist_mode = PersistMode::kAsync;
  std::deque<InFlightWrite> pending_writes;
  size_t max_concurrent_writes = 0;

  int in_flight_helper_reads = 0;
  int max_concurrent_helper_reads = 0;
  bool retry_timer_armed = false;
  uint64_t drain_notify_count = 0;

  // Per-step accounting for I2 & I6.
  int retry_emits_in_step = 0;
  int64_t last_retry_delay_ms = 0;
  bool in_failure_backoff_streak = false;

  // Monotonicity & immutability trackers for I3, I4 & I8.
  uint64_t prev_cfg_gen = 0;
  uint64_t prev_eff_gen = 0;
  bool prev_migrated = false;
  std::string locked_primary_slug;
  uint64_t last_scan_id = 0;

  // Synchronous-call tracking for async-safe callbacks (zero stack captures).
  uint64_t current_sync_call_id = 0;
  bool current_sync_done_fired = false;
  bool current_sync_done_ok = false;
  uint64_t persist_call_count = 0;

  bool record_trace = false;
  bool replay_mode = false;
  std::vector<std::string> trace;
  std::vector<Violation> violations;

  explicit Harness(PersistMode mode, bool record_trace_in = false)
      : persist_mode(mode), record_trace(record_trace_in) {
    BindCallbacks();
  }

  void BindCallbacks() {
    ctrl.SetPersistFn(
        [this](const zan::InstallSyncConfig& cand,
               zan::InstallSyncControllerCore::PersistDoneCallback done) {
          ++persist_call_count;
          oracle.OnPersistStarted(cand, ctrl.config());
          if (persist_mode == PersistMode::kSyncOk) {
            oracle.OnPersistCompleted(true, cand);
            if (done) done(true, {});
            return;
          }
          if (persist_mode == PersistMode::kSyncFail) {
            oracle.OnPersistCompleted(false, cand);
            if (done) done(false, "disk_full");
            return;
          }
          pending_writes.push_back(InFlightWrite{cand, std::move(done)});
          if (pending_writes.size() > max_concurrent_writes) {
            max_concurrent_writes = pending_writes.size();
          }
        });
    ctrl.SetQueueDrainedCallback([this]() {
      ++drain_notify_count;
      oracle.FlushRemainingInlineHelpers(ctrl.config());
      if (ctrl.needs_helper_verification() || oracle.NeedsVerification()) {
        RecordViolation("I2", "on_queue_drained_ fired while helper "
                              "verification still pending");
      }
      if (ctrl.has_pending_writes()) {
        RecordViolation("I2", "on_queue_drained_ fired while "
                              "has_pending_writes()==true");
      }
    });
    ctrl.SetRefreshRetryCallback([this](int64_t delay_ms) {
      OnRetryEmitted(delay_ms, "callback");
    });
  }

  void RecordViolation(std::string inv, std::string detail) {
    if (violations.size() < 5) {
      violations.push_back(Violation{std::move(inv), std::move(detail), trace});
    }
  }

  void OnRetryEmitted(int64_t delay_ms, std::string_view source) {
    ++retry_emits_in_step;
    if (retry_emits_in_step > 1) {
      RecordViolation("I6", "multiple retry triggers in single step (" +
                                std::string(source) + ", count=" +
                                std::to_string(retry_emits_in_step) + ")");
    }
    if (delay_ms < 500 || delay_ms > 30000) {
      RecordViolation("I6", "retry delay out of [500, 30000] ms: " +
                                std::to_string(delay_ms));
    }
    if (in_failure_backoff_streak && delay_ms < last_retry_delay_ms) {
      RecordViolation("I6", "retry delay decreased during backoff streak: " +
                                std::to_string(last_retry_delay_ms) + " -> " +
                                std::to_string(delay_ms));
    }
    in_failure_backoff_streak = true;
    last_retry_delay_ms = delay_ms;
    if (!ctrl.helper_refresh_in_flight()) {
      retry_timer_armed = true;
    }
  }

  void ResetStep() { retry_emits_in_step = 0; }

  void PushTrace(std::string label) {
    if (trace.size() > 64) {
      trace.erase(trace.begin());
    }
    trace.push_back(std::move(label));
  }

  // Event wrappers mirroring ZanSyncInstallController.
  void EvHydrate(const zan::InstallSyncConfig& cfg, bool readable) {
    ResetStep();
    if (record_trace) {
      PushTrace("Hydrate(readable=" + std::string(readable ? "1" : "0") +
                ",gen=" + std::to_string(cfg.auth_generation) + ")");
    }
    const uint64_t drain_before = drain_notify_count;
    oracle.OnHydrate(cfg, readable);
    (void)ctrl.HydrateFromGlobal(cfg, readable);
    CheckInvariantsAfterStep(drain_before);
  }

  void EvBeginScan(const std::vector<std::string>& dirs) {
    ResetStep();
    if (record_trace) {
      PushTrace("BeginScan(n=" + std::to_string(dirs.size()) + ")");
    }
    const uint64_t drain_before = drain_notify_count;
    const auto sid = ctrl.BeginProfileScan(dirs);
    if (sid.has_value()) last_scan_id = *sid;
    CheckInvariantsAfterStep(drain_before);
  }

  void EvCancelScan(uint64_t scan_id) {
    ResetStep();
    if (record_trace) {
      PushTrace("CancelScan(id=" + std::to_string(scan_id) + ")");
    }
    const uint64_t drain_before = drain_notify_count;
    ctrl.CancelProfileScan(scan_id);
    CheckInvariantsAfterStep(drain_before);
  }

  void EvReportScanObservation(uint64_t scan_id, uint64_t gen,
                               const zan::ProfileScanObservation& obs) {
    ResetStep();
    if (record_trace) {
      PushTrace("ReportScanObservation(id=" + std::to_string(scan_id) + ",gen=" +
                std::to_string(gen) + ",dir=" + obs.local_profile_dir + ")");
    }
    const uint64_t drain_before = drain_notify_count;
    const uint64_t iid = oracle.next_intent_id++;
    const bool had_inflight = oracle.has_in_flight_write;
    current_sync_call_id = iid;
    current_sync_done_fired = false;
    OracleIntent oi;
    oi.id = iid;
    oi.kind = OracleIntentKind::kScanComplete;
    oi.target_gen = gen;
    oracle.queue.push_back(std::move(oi));
    const auto d = ctrl.ReportProfileScanObservation(
        scan_id, gen, obs, [this, iid, had_inflight](bool ok, std::string) {
          const bool is_sync = (current_sync_call_id == iid);
          if (is_sync) current_sync_done_fired = true;
          oracle.OnNonHelperSettledById(iid, ok, ctrl.config(),
                                        /*erase_only=*/is_sync && had_inflight);
        });
    current_sync_call_id = 0;
    if (!current_sync_done_fired &&
        d.kind != zan::InstallDecisionKind::kDeferWritePending) {
      oracle.OnNonHelperSettledById(iid, false, ctrl.config(),
                                    /*erase_only=*/true);
    }
    oracle.FlushRemainingInlineHelpers(ctrl.config());
    CheckInvariantsAfterStep(drain_before);
  }

  void EvCompleteScanWithHelper(
      uint64_t scan_id, uint64_t gen,
      const std::vector<zan::ProfileScanObservation>& obs,
      const zan::HelperInstallStateSnapshot& snap) {
    ResetStep();
    if (record_trace) {
      PushTrace("CompleteScanWithHelper(id=" + std::to_string(scan_id) +
                ",gen=" + std::to_string(gen) + ",obs=" +
                std::to_string(obs.size()) + ",snap_valid=" +
                std::string(snap.valid ? "1" : "0") + ",snap_gen=" +
                std::to_string(snap.auth_generation) + ")");
    }
    const uint64_t drain_before = drain_notify_count;
    const uint64_t iid = oracle.next_intent_id++;
    const bool had_inflight = oracle.has_in_flight_write;
    current_sync_call_id = iid;
    current_sync_done_fired = false;
    current_sync_done_ok = false;
    OracleIntent oi;
    oi.id = iid;
    oi.kind = OracleIntentKind::kScanComplete;
    oi.target_gen = snap.valid ? (std::max)(gen, snap.auth_generation) : gen;
    oi.snap = snap;
    oi.scan_obs = obs;
    oracle.queue.push_back(std::move(oi));

    const uint64_t persist_before = persist_call_count;
    const bool check_i8 =
        !replay_mode &&
        (ctrl.config().migrated || ctrl.config().explicitly_disabled);
    const bool pre_explicitly_disabled = ctrl.config().explicitly_disabled;
    const bool pre_feature_enabled = ctrl.config().feature_enabled;
    const bool pre_enabled = ctrl.config().enabled;
    const bool pre_tabs = ctrl.config().tabs;
    const bool pre_history = ctrl.config().history;
    const bool pre_spaces = ctrl.config().spaces;
    const bool pre_bookmarks = ctrl.config().bookmarks;
    const bool pre_extensions = ctrl.config().extensions;
    const auto d = ctrl.CompleteProfileScanWithHelper(
        scan_id, gen, obs, snap,
        [this, iid, had_inflight](bool ok, std::string) {
          const bool is_sync = (current_sync_call_id == iid);
          if (is_sync) {
            current_sync_done_fired = true;
            current_sync_done_ok = ok;
          }
          oracle.OnNonHelperSettledById(iid, ok, ctrl.config(),
                                        /*erase_only=*/is_sync && had_inflight);
        });
    current_sync_call_id = 0;
    if (check_i8 && current_sync_done_fired && current_sync_done_ok) {
      const auto& after = ctrl.config();
      const bool disabled_violated =
          pre_explicitly_disabled &&
          (!after.explicitly_disabled ||
           after.feature_enabled != pre_feature_enabled ||
           after.enabled != pre_enabled);
      if (disabled_violated ||
          after.feature_enabled != pre_feature_enabled ||
          after.tabs != pre_tabs ||
          after.history != pre_history ||
          after.spaces != pre_spaces ||
          after.bookmarks != pre_bookmarks ||
          after.extensions != pre_extensions ||
          (!snap.valid && after.enabled != pre_enabled)) {
        RecordViolation("I8", "sync scan commit overwrote prefs despite "
                              "migrated||explicitly_disabled");
      }
    }

    const bool accepted_into_queue =
        (persist_call_count > persist_before) ||
        ((d.kind == zan::InstallDecisionKind::kAccept ||
          d.kind == zan::InstallDecisionKind::kDeferWritePending) &&
         !(current_sync_done_fired && !current_sync_done_ok));
    if (accepted_into_queue && snap.valid) {
      oracle.high_water_gen = (std::max)(oracle.high_water_gen, snap.auth_generation);
    }
    if (!accepted_into_queue && !current_sync_done_fired) {
      oracle.OnNonHelperSettledById(iid, false, ctrl.config(),
                                    /*erase_only=*/true);
    }
    oracle.FlushRemainingInlineHelpers(ctrl.config());
    CheckInvariantsAfterStep(drain_before);
  }

  void EvBeginHelperRefresh(bool force) {
    ResetStep();
    if (record_trace) {
      PushTrace("BeginHelperRefresh(force=" + std::string(force ? "1" : "0") +
                ")");
    }
    const uint64_t drain_before = drain_notify_count;
    retry_timer_armed = false;
    oracle.OnBeginHelperRefresh(force);
    if (ctrl.BeginHelperRefresh(force)) {
      ++in_flight_helper_reads;
      if (in_flight_helper_reads > max_concurrent_helper_reads) {
        max_concurrent_helper_reads = in_flight_helper_reads;
      }
    }
    CheckInvariantsAfterStep(drain_before);
  }

  void EvFinishHelperRefresh(const zan::HelperInstallStateSnapshot& snap,
                             std::string_view tag) {
    ResetStep();
    if (record_trace) {
      PushTrace("FinishHelperRefresh(" + std::string(tag) + ",valid=" +
                std::string(snap.valid ? "1" : "0") + ",gen=" +
                std::to_string(snap.auth_generation) + ",out=" +
                std::string(snap.signed_out ? "1" : "0") + ")");
    }
    if (in_flight_helper_reads <= 0) return;
    const uint64_t drain_before = drain_notify_count;
    --in_flight_helper_reads;
    (void)oracle.OnFinishHelperRefreshStart(snap);
    const zan::HelperRefreshStep step = ctrl.FinishHelperRefresh(snap);
    oracle.FlushRemainingInlineHelpers(ctrl.config());

    if (step.action == zan::HelperRefreshAction::kDispatchNow) {
      // Strict I6: kDispatchNow must NEVER have emitted a retry callback or
      // armed a retry timer in the same step (kills R8 clear-in_flight-before-Apply).
      if (retry_emits_in_step != 0 || retry_timer_armed) {
        RecordViolation("I6", "FinishHelperRefresh returned kDispatchNow but "
                              "also emitted retry callback or armed retry timer");
      }
      retry_timer_armed = false;
      ++in_flight_helper_reads;
      if (in_flight_helper_reads > max_concurrent_helper_reads) {
        max_concurrent_helper_reads = in_flight_helper_reads;
      }
    } else if (step.action == zan::HelperRefreshAction::kScheduleRetry) {
      OnRetryEmitted(step.retry_delay_ms, "step");
    }
    CheckInvariantsAfterStep(drain_before);
  }

  void EvResolveOrAssignBucket(std::string_view profile,
                               std::string_view sec_id,
                               std::string_view obs_email) {
    ResetStep();
    if (record_trace) {
      PushTrace("ResolveOrAssignBucket(" + std::string(profile) + "," +
                std::string(obs_email) + ")");
    }
    const uint64_t drain_before = drain_notify_count;
    const bool blocked_hwg = oracle.HasUncommittedHighWater();
    const bool blocked_verify = oracle.NeedsVerification();
    const size_t bindings_before = ctrl.config().bucket_bindings.size();
    const auto* existing =
        zan::FindProfileBucketBinding(ctrl.config(), profile);
    const bool existing_paused =
        existing && (existing->foreign_account_paused ||
                     existing->legacy_root_conflict_paused ||
                     existing->unlinked_remote_delete);

    const bool coalesced = oracle.HasPendingBindForDir(profile);
    const bool had_inflight = oracle.has_in_flight_write;
    const uint64_t iid = oracle.next_intent_id++;
    current_sync_call_id = iid;
    current_sync_done_fired = false;
    if (!coalesced) {
      OracleIntent oi;
      oi.id = iid;
      oi.kind = OracleIntentKind::kBindBucket;
      oi.dir = std::string(profile);
      oracle.queue.push_back(std::move(oi));
    }

    const zan::InstallDecision d = ctrl.ResolveOrAssignBucketForProfile(
        profile, sec_id, obs_email,
        [this, iid, coalesced, had_inflight](bool ok, std::string) {
          const bool is_sync = (current_sync_call_id == iid);
          if (is_sync) current_sync_done_fired = true;
          if (!coalesced) {
            oracle.OnNonHelperSettledById(
                iid, ok, ctrl.config(),
                /*erase_only=*/is_sync && had_inflight);
          }
        });
    current_sync_call_id = 0;
    if (!coalesced && !current_sync_done_fired &&
        d.kind != zan::InstallDecisionKind::kDeferWritePending) {
      oracle.OnNonHelperSettledById(iid, false, ctrl.config(),
                                    /*erase_only=*/true);
    }
    oracle.FlushRemainingInlineHelpers(ctrl.config());

    if (blocked_hwg &&
        (d.allow_upload ||
         ctrl.config().bucket_bindings.size() != bindings_before)) {
      RecordViolation(
          "I1", "ResolveOrAssignBucket allowed upload or added binding while "
                "oracle.HasUncommittedHighWater()==true");
    }
    if (blocked_verify &&
        (d.allow_upload ||
         ctrl.config().bucket_bindings.size() != bindings_before)) {
      RecordViolation(
          "I2", "ResolveOrAssignBucket allowed upload or added binding while "
                "oracle.NeedsVerification()==true");
    }
    if (existing_paused && d.allow_upload) {
      RecordViolation(
          "I4", "ResolveOrAssignBucket allowed upload for paused/unlinked "
                "profile " +
                    std::string(profile));
    }
    CheckInvariantsAfterStep(drain_before);
  }

  void EvConfirmForeignAccount(std::string_view profile, uint64_t gen) {
    ResetStep();
    if (record_trace) {
      PushTrace("ConfirmForeignAccount(" + std::string(profile) + ",gen=" +
                std::to_string(gen) + ")");
    }
    const uint64_t drain_before = drain_notify_count;
    const bool blocked_hwg = oracle.HasUncommittedHighWater();
    const bool blocked_verify = oracle.NeedsVerification();
    const uint64_t iid = oracle.next_intent_id++;
    const bool had_inflight = oracle.has_in_flight_write;
    current_sync_call_id = iid;
    current_sync_done_fired = false;
    OracleIntent oi;
    oi.id = iid;
    oi.kind = OracleIntentKind::kConfirmForeign;
    oi.target_gen = gen;
    oi.dir = std::string(profile);
    oracle.queue.push_back(std::move(oi));

    const zan::InstallDecision d = ctrl.ConfirmForeignAccount(
        profile, gen, [this, iid, had_inflight](bool ok, std::string) {
          const bool is_sync = (current_sync_call_id == iid);
          if (is_sync) current_sync_done_fired = true;
          oracle.OnNonHelperSettledById(iid, ok, ctrl.config(),
                                        /*erase_only=*/is_sync && had_inflight);
        });
    current_sync_call_id = 0;
    if (!current_sync_done_fired &&
        d.kind != zan::InstallDecisionKind::kDeferWritePending) {
      oracle.OnNonHelperSettledById(iid, false, ctrl.config(),
                                    /*erase_only=*/true);
    }
    oracle.FlushRemainingInlineHelpers(ctrl.config());

    if (blocked_hwg &&
        d.kind != zan::InstallDecisionKind::kRejectStaleGeneration) {
      RecordViolation("I1", "ConfirmForeignAccount not rejected while "
                            "oracle.HasUncommittedHighWater()==true");
    }
    if (blocked_verify &&
        d.kind != zan::InstallDecisionKind::kRejectStaleGeneration) {
      RecordViolation("I2", "ConfirmForeignAccount not rejected while "
                            "oracle.NeedsVerification()==true");
    }
    CheckInvariantsAfterStep(drain_before);
  }

  void EvCancelForeignAccount(std::string_view profile) {
    ResetStep();
    if (record_trace) {
      PushTrace("CancelForeignAccount(" + std::string(profile) + ")");
    }
    const uint64_t drain_before = drain_notify_count;
    const zan::InstallSyncConfig cfg_before = ctrl.config();
    const uint64_t writes_before = ctrl.persisted_write_count();
    const size_t pending_before = ctrl.pending_write_count();
    const zan::InstallDecision d = ctrl.CancelForeignAccount(profile);
    if (d.allow_upload || d.state_mutated || d.should_persist ||
        d.kind != zan::InstallDecisionKind::kCancelZeroUpload ||
        !ConfigEqual(cfg_before, ctrl.config()) ||
        ctrl.persisted_write_count() != writes_before ||
        ctrl.pending_write_count() != pending_before) {
      RecordViolation("I4", "CancelForeignAccount mutated state or allowed upload");
    }
    CheckInvariantsAfterStep(drain_before);
  }

  void EvSignOutBrowserWide(
      std::optional<uint64_t> min_target_gen = std::nullopt) {
    ResetStep();
    if (record_trace) {
      PushTrace(min_target_gen.has_value()
                    ? "SignOutBrowserWide(min=" +
                          std::to_string(*min_target_gen) + ")"
                    : std::string("SignOutBrowserWide()"));
    }
    const uint64_t drain_before = drain_notify_count;
    const uint64_t eff = oracle.EffectiveGen();
    if (min_target_gen.has_value() && *min_target_gen > 0 &&
        eff > *min_target_gen) {
      (void)ctrl.SignOutBrowserWide({}, min_target_gen);
      oracle.FlushRemainingInlineHelpers(ctrl.config());
      CheckInvariantsAfterStep(drain_before);
      return;
    }
    const uint64_t target_gen =
        min_target_gen.has_value() ? *min_target_gen : (eff + 1);
    oracle.high_water_gen = (std::max)(oracle.high_water_gen, target_gen);
    const uint64_t iid = oracle.next_intent_id++;
    OracleIntent oi;
    oi.id = iid;
    oi.kind = OracleIntentKind::kSignOut;
    oi.target_gen = target_gen;
    oracle.queue.push_back(std::move(oi));

    (void)ctrl.SignOutBrowserWide(
        [this, iid](bool ok, std::string) {
          oracle.OnNonHelperSettledById(iid, ok, ctrl.config());
        },
        min_target_gen);
    oracle.FlushRemainingInlineHelpers(ctrl.config());
    CheckInvariantsAfterStep(drain_before);
  }

  void EvUnlinkRemoteDeletedBucket(std::string_view bucket, uint64_t gen) {
    ResetStep();
    if (record_trace) {
      PushTrace("UnlinkRemoteDeletedBucket(" + std::string(bucket) + ",gen=" +
                std::to_string(gen) + ")");
    }
    const uint64_t drain_before = drain_notify_count;
    const uint64_t iid = oracle.next_intent_id++;
    const bool had_inflight = oracle.has_in_flight_write;
    current_sync_call_id = iid;
    current_sync_done_fired = false;
    OracleIntent oi;
    oi.id = iid;
    oi.kind = OracleIntentKind::kUnlinkRemote;
    oi.target_gen = gen;
    oi.dir = std::string(bucket);
    oracle.queue.push_back(std::move(oi));

    const auto d = ctrl.UnlinkRemoteDeletedBucket(
        bucket, gen, [this, iid, had_inflight](bool ok, std::string) {
          const bool is_sync = (current_sync_call_id == iid);
          if (is_sync) current_sync_done_fired = true;
          oracle.OnNonHelperSettledById(iid, ok, ctrl.config(),
                                        /*erase_only=*/is_sync && had_inflight);
        });
    current_sync_call_id = 0;
    if (!current_sync_done_fired &&
        d.kind == zan::InstallDecisionKind::kRejectStaleGeneration) {
      oracle.OnNonHelperSettledById(iid, false, ctrl.config(),
                                    /*erase_only=*/true);
    }
    oracle.FlushRemainingInlineHelpers(ctrl.config());
    CheckInvariantsAfterStep(drain_before);
  }

  void EvSetFeatureEnabled(bool enabled) {
    ResetStep();
    if (record_trace) {
      PushTrace("SetFeatureEnabled(" + std::string(enabled ? "1" : "0") + ")");
    }
    const uint64_t drain_before = drain_notify_count;
    const bool was_hydrated = ctrl.hydrated();
    const uint64_t gen_before = oracle.EffectiveGen();
    const uint64_t iid = oracle.next_intent_id++;
    const bool had_inflight = oracle.has_in_flight_write;
    current_sync_call_id = iid;
    current_sync_done_fired = false;
    OracleIntent oi;
    oi.id = iid;
    oi.kind = OracleIntentKind::kSetFeatureEnabled;
    oi.bool_arg = enabled;
    oracle.queue.push_back(std::move(oi));
    const auto d = ctrl.SetFeatureEnabled(
        enabled, [this, iid, had_inflight](bool ok, std::string) {
          const bool is_sync = (current_sync_call_id == iid);
          if (is_sync) current_sync_done_fired = true;
          oracle.OnNonHelperSettledById(iid, ok, ctrl.config(),
                                        /*erase_only=*/is_sync && had_inflight);
        });
    current_sync_call_id = 0;
    if (!current_sync_done_fired &&
        d.kind != zan::InstallDecisionKind::kDeferWritePending) {
      oracle.OnNonHelperSettledById(iid, false, ctrl.config(),
                                    /*erase_only=*/true);
    }
    if (!was_hydrated && d.kind != zan::InstallDecisionKind::kDeferScanIncomplete) {
      RecordViolation("I7", "SetFeatureEnabled accepted while !hydrated");
    }
    if (ctrl.effective_auth_generation() != gen_before) {
      RecordViolation("I9", "SetFeatureEnabled mutated effective_auth_generation");
    }
    oracle.FlushRemainingInlineHelpers(ctrl.config());
    CheckInvariantsAfterStep(drain_before);
  }

  void EvSetScope(std::string_view scope, bool enabled) {
    ResetStep();
    if (record_trace) {
      PushTrace("SetScope(" + std::string(scope) + "," +
                std::string(enabled ? "1" : "0") + ")");
    }
    const uint64_t drain_before = drain_notify_count;
    const bool was_hydrated = ctrl.hydrated();
    const bool had_pending_before = ctrl.has_pending_writes();
    const bool feature_before = ctrl.config().feature_enabled;
    const uint64_t iid = oracle.next_intent_id++;
    const bool had_inflight = oracle.has_in_flight_write;
    current_sync_call_id = iid;
    current_sync_done_fired = false;
    OracleIntent oi;
    oi.id = iid;
    oi.kind = OracleIntentKind::kSetScope;
    oi.arg = std::string(scope);
    oi.bool_arg = enabled;
    oracle.queue.push_back(std::move(oi));
    const auto d = ctrl.SetScope(
        scope, enabled, [this, iid, had_inflight](bool ok, std::string) {
          const bool is_sync = (current_sync_call_id == iid);
          if (is_sync) current_sync_done_fired = true;
          oracle.OnNonHelperSettledById(iid, ok, ctrl.config(),
                                        /*erase_only=*/is_sync && had_inflight);
        });
    current_sync_call_id = 0;
    if (!current_sync_done_fired &&
        d.kind != zan::InstallDecisionKind::kDeferWritePending) {
      oracle.OnNonHelperSettledById(iid, false, ctrl.config(),
                                    /*erase_only=*/true);
    }
    if (!was_hydrated && d.kind != zan::InstallDecisionKind::kDeferScanIncomplete) {
      RecordViolation("I7", "SetScope accepted while !hydrated");
    }
    if (was_hydrated && !zan::IsValidSyncScopeName(scope) &&
        d.kind != zan::InstallDecisionKind::kRejectInvalidProfile) {
      RecordViolation("I7", "SetScope accepted invalid scope name");
    }
    if (was_hydrated && zan::IsValidSyncScopeName(scope) && !had_pending_before &&
        !feature_before && d.kind != zan::InstallDecisionKind::kRejectInvalidProfile) {
      RecordViolation("I7", "SetScope accepted while !feature_enabled");
    }
    oracle.FlushRemainingInlineHelpers(ctrl.config());
    CheckInvariantsAfterStep(drain_before);
  }

  void EvSetSyncEnabled(bool enabled, uint64_t expected_gen,
                        std::string_view email = {}) {
    ResetStep();
    if (record_trace) {
      PushTrace("SetSyncEnabled(" + std::string(enabled ? "1" : "0") + ",gen=" +
                std::to_string(expected_gen) + ")");
    }
    const uint64_t drain_before = drain_notify_count;
    const bool was_hydrated = ctrl.hydrated();
    const uint64_t eff_before = oracle.EffectiveGen();
    const bool had_account_email_before = !ctrl.config().account_email.empty();
    const auto& committed_snap_before = ctrl.committed_helper_snapshot();
    bool has_pending_signout_at_next = false;
    bool has_pending_own_helper_at_next = false;
    auto inspect_pending = [&](const OracleIntent& e) {
      if (e.kind == OracleIntentKind::kSignOut &&
          e.target_gen >= expected_gen + 1) {
        has_pending_signout_at_next = true;
      }
      if (e.kind == OracleIntentKind::kApplyHelper && e.snap.valid &&
          e.snap.auth_generation >= expected_gen + 1) {
        if (!e.snap.signed_out && e.snap.auth_generation == expected_gen + 1 &&
            zan::SyncEmailsEqualIgnoreCase(e.snap.account_email, email)) {
          has_pending_own_helper_at_next = true;
        } else {
          has_pending_signout_at_next = true;
        }
      }
    };
    if (oracle.has_in_flight_write) inspect_pending(oracle.in_flight_write);
    for (const auto& e : oracle.queue) inspect_pending(e);
    const bool committed_own_helper_ok =
        committed_snap_before.valid && !committed_snap_before.signed_out &&
        committed_snap_before.auth_generation == expected_gen + 1 &&
        zan::SyncEmailsEqualIgnoreCase(committed_snap_before.account_email,
                                       email) &&
        had_account_email_before;
    const uint64_t iid = oracle.next_intent_id++;
    const bool had_inflight = oracle.has_in_flight_write;
    current_sync_call_id = iid;
    current_sync_done_fired = false;
    OracleIntent oi;
    oi.id = iid;
    oi.kind = OracleIntentKind::kSetSyncEnabled;
    oi.target_gen = expected_gen;
    oi.bool_arg = enabled;
    oi.dir = std::string(email);
    oracle.queue.push_back(std::move(oi));
    const auto d = ctrl.SetSyncEnabled(
        enabled, expected_gen,
        [this, iid, had_inflight](bool ok, std::string) {
          const bool is_sync = (current_sync_call_id == iid);
          if (is_sync) current_sync_done_fired = true;
          oracle.OnNonHelperSettledById(iid, ok, ctrl.config(),
                                        /*erase_only=*/is_sync && had_inflight);
        },
        email);
    current_sync_call_id = 0;
    if (!current_sync_done_fired &&
        d.kind != zan::InstallDecisionKind::kDeferWritePending) {
      oracle.OnNonHelperSettledById(iid, false, ctrl.config(),
                                    /*erase_only=*/true);
    }
    if (!was_hydrated && d.kind != zan::InstallDecisionKind::kDeferScanIncomplete) {
      RecordViolation("I7", "SetSyncEnabled accepted while !hydrated");
    }
    const bool allowed_own_refresh_ahead =
        enabled && expected_gen + 1 == eff_before && !email.empty() &&
        !has_pending_signout_at_next &&
        (committed_own_helper_ok || has_pending_own_helper_at_next);
    if (was_hydrated && expected_gen != eff_before && !allowed_own_refresh_ahead &&
        d.kind != zan::InstallDecisionKind::kRejectStaleGeneration) {
      RecordViolation("I7", "SetSyncEnabled accepted stale expected_auth_gen");
    }
    if (enabled && ctrl.config().enabled && ctrl.config().account_email.empty()) {
      RecordViolation("I7", "SetSyncEnabled(true) produced enabled=true with "
                            "empty account_email");
    }
    oracle.FlushRemainingInlineHelpers(ctrl.config());
    CheckInvariantsAfterStep(drain_before);
  }

  void EvCompleteInFlightWrite(bool ok) {
    ResetStep();
    if (record_trace) {
      PushTrace("CompleteInFlightWrite(ok=" + std::string(ok ? "1" : "0") +
                ")");
    }
    if (pending_writes.empty()) return;
    const uint64_t drain_before = drain_notify_count;
    const bool was_scan_commit =
        oracle.has_in_flight_write &&
        oracle.in_flight_write.kind == OracleIntentKind::kScanComplete;
    const bool was_set_sync_enabled_true =
        oracle.has_in_flight_write &&
        oracle.in_flight_write.kind == OracleIntentKind::kSetSyncEnabled &&
        oracle.in_flight_write.bool_arg;
    const bool scan_had_helper =
        was_scan_commit && oracle.in_flight_write.snap.valid;
    const bool check_i8 =
        !replay_mode && ok && was_scan_commit &&
        (ctrl.config().migrated || ctrl.config().explicitly_disabled);
    const bool pre_explicitly_disabled = ctrl.config().explicitly_disabled;
    const bool pre_feature_enabled = ctrl.config().feature_enabled;
    const bool pre_enabled = ctrl.config().enabled;
    const bool pre_tabs = ctrl.config().tabs;
    const bool pre_history = ctrl.config().history;
    const bool pre_spaces = ctrl.config().spaces;
    const bool pre_bookmarks = ctrl.config().bookmarks;
    const bool pre_extensions = ctrl.config().extensions;
    InFlightWrite cur = std::move(pending_writes.front());
    pending_writes.pop_front();
    oracle.OnPersistCompleted(ok, cur.candidate);
    if (cur.done) cur.done(ok, ok ? std::string() : std::string("disk_full"));
    if (ok && was_set_sync_enabled_true && ctrl.config().enabled &&
        ctrl.config().account_email.empty()) {
      RecordViolation("I7", "SetSyncEnabled(true) commit produced enabled=true "
                            "with empty account_email");
    }
    if (check_i8) {
      const auto& after = ctrl.config();
      const bool disabled_violated =
          pre_explicitly_disabled &&
          (!after.explicitly_disabled ||
           after.feature_enabled != pre_feature_enabled ||
           after.enabled != pre_enabled);
      if (disabled_violated ||
          after.feature_enabled != pre_feature_enabled ||
          after.tabs != pre_tabs ||
          after.history != pre_history ||
          after.spaces != pre_spaces ||
          after.bookmarks != pre_bookmarks ||
          after.extensions != pre_extensions ||
          (!scan_had_helper && after.enabled != pre_enabled)) {
        RecordViolation("I8", "scan commit overwrote prefs despite "
                              "migrated||explicitly_disabled");
      }
    }
    oracle.FlushRemainingInlineHelpers(ctrl.config());
    CheckInvariantsAfterStep(drain_before);
  }

  void EvFireRetryTimer() {
    ResetStep();
    if (record_trace) {
      PushTrace("FireRetryTimer()");
    }
    if (!retry_timer_armed) return;
    const uint64_t drain_before = drain_notify_count;
    retry_timer_armed = false;
    oracle.OnBeginHelperRefresh(/*force=*/false);
    if (ctrl.BeginHelperRefresh(/*force_rerun=*/false)) {
      ++in_flight_helper_reads;
      if (in_flight_helper_reads > max_concurrent_helper_reads) {
        max_concurrent_helper_reads = in_flight_helper_reads;
      }
    }
    CheckInvariantsAfterStep(drain_before);
  }

  void CheckInvariantsAfterStep(uint64_t drain_before) {
    const auto& cfg = ctrl.config();
    const uint64_t eff_gen = ctrl.effective_auth_generation();

    if (replay_mode) {
      if (!oracle.NeedsVerification() && !oracle.HasUncommittedHighWater() &&
          !ctrl.has_pending_writes()) {
        in_failure_backoff_streak = false;
        last_retry_delay_ms = 0;
      }
      prev_cfg_gen = cfg.auth_generation;
      prev_eff_gen = eff_gen;
      if (locked_primary_slug.empty() && !cfg.primary_profile_slug.empty()) {
        locked_primary_slug = cfg.primary_profile_slug;
      }
      if (cfg.migrated) prev_migrated = true;
      return;
    }

    // Two-way consistency between SUT flags and independent ExpectedOracle
    // (kills self-certification tautologies: R6 idle-force-no-bump,
    // R6 premature-verify, and constant-false has_uncommitted_high_water).
    if (ctrl.needs_helper_verification() != oracle.NeedsVerification()) {
      RecordViolation(
          "I2", "needs_helper_verification() mismatch vs ExpectedOracle: sut=" +
                    std::string(ctrl.needs_helper_verification() ? "1" : "0") +
                    " oracle=" +
                    std::string(oracle.NeedsVerification() ? "1" : "0") +
                    " (req=" + std::to_string(oracle.required_epoch) +
                    " ver=" + std::to_string(oracle.verified_epoch) + ")");
    }
    if (ctrl.has_uncommitted_high_water_generation() !=
        (cfg.auth_generation < oracle.high_water_gen)) {
      RecordViolation(
          "I1", "has_uncommitted_high_water_generation() mismatch vs "
                "ExpectedOracle: sut=" +
                    std::string(ctrl.has_uncommitted_high_water_generation()
                                    ? "1"
                                    : "0") +
                    " cfg_gen=" + std::to_string(cfg.auth_generation) +
                    " oracle_hwg=" + std::to_string(oracle.high_water_gen));
    }
    if (cfg.auth_generation != oracle.cfg_gen) {
      RecordViolation("I3", "cfg.auth_generation mismatch vs ExpectedOracle: "
                            "sut=" +
                                std::to_string(cfg.auth_generation) +
                                " oracle=" + std::to_string(oracle.cfg_gen));
    }
    if (eff_gen != oracle.EffectiveGen()) {
      RecordViolation("I3", "effective_auth_generation() mismatch vs "
                            "ExpectedOracle: sut=" +
                                std::to_string(eff_gen) + " oracle=" +
                                std::to_string(oracle.EffectiveGen()));
    }
    if (ctrl.helper_refresh_in_flight() != oracle.in_flight) {
      RecordViolation("I6", "helper_refresh_in_flight() mismatch vs ExpectedOracle");
    }

    // Update backoff streak tracker: once fully converged (verified + high-water
    // committed + queue drained), controller resets helper_refresh_retry_count_.
    if (!oracle.NeedsVerification() && !oracle.HasUncommittedHighWater() &&
        !ctrl.has_pending_writes()) {
      in_failure_backoff_streak = false;
      last_retry_delay_ms = 0;
    }

    // I3: Monotonic generations & cfg.auth_generation <= high_water_gen.
    if (cfg.auth_generation < prev_cfg_gen) {
      RecordViolation("I3", "cfg.auth_generation regressed: " +
                                std::to_string(prev_cfg_gen) + " -> " +
                                std::to_string(cfg.auth_generation));
    }
    if (eff_gen < prev_eff_gen) {
      RecordViolation("I3", "effective_auth_generation regressed: " +
                                std::to_string(prev_eff_gen) + " -> " +
                                std::to_string(eff_gen));
    }
    if (cfg.auth_generation > eff_gen || cfg.auth_generation > oracle.high_water_gen) {
      RecordViolation("I3", "cfg.auth_generation > high_water_generation");
    }
    prev_cfg_gen = cfg.auth_generation;
    prev_eff_gen = eff_gen;

    // I1 & I2: Uncommitted high-water generation (I1) or unverified forced
    // refresh (I2) — both driven by independent oracle! — block upload,
    // binding (including unbound Profile 2), confirm, and (for I2) wakeup.
    const bool blocked_hwg = oracle.HasUncommittedHighWater();
    const bool blocked_verify = oracle.NeedsVerification();
    if (blocked_verify && drain_notify_count != drain_before) {
      RecordViolation("I2", "on_queue_drained_ fired during step while "
                            "oracle.NeedsVerification()==true");
    }
    if (blocked_hwg || blocked_verify) {
      const char* inv = blocked_hwg ? "I1" : "I2";
      const char* reason = blocked_hwg
                               ? "oracle.HasUncommittedHighWater()==true"
                               : "oracle.NeedsVerification()==true";
      for (const auto p : kProfiles) {
        for (const auto e : kEmails) {
          if (!ctrl.ShouldBlockUpload(p, e)) {
            RecordViolation(inv, std::string("ShouldBlockUpload=false while ") +
                                     reason);
          }
        }
      }
      const size_t b_cnt = cfg.bucket_bindings.size();
      const size_t q_cnt = ctrl.pending_write_count();
      const bool wif = ctrl.write_in_flight();
      const auto probe_bind = ctrl.ResolveOrAssignBucketForProfile(
          "Profile 2", "p_aabbccdd11223344", "alice@example.com");
      if (probe_bind.allow_upload || probe_bind.state_mutated ||
          probe_bind.should_persist || cfg.bucket_bindings.size() != b_cnt ||
          ctrl.pending_write_count() != q_cnt || ctrl.write_in_flight() != wif) {
        RecordViolation(
            inv, std::string("ResolveOrAssignBucket probe violated ") + inv +
                     " gate");
      }
      const auto probe_confirm =
          ctrl.ConfirmForeignAccount("Profile 1", eff_gen);
      if (probe_confirm.kind !=
              zan::InstallDecisionKind::kRejectStaleGeneration ||
          ctrl.pending_write_count() != q_cnt || ctrl.write_in_flight() != wif) {
        RecordViolation(
            inv, std::string("ConfirmForeignAccount probe not rejected under ") +
                     inv);
      }
    }

    // I4: Scan incomplete / empty primary blocks upload; non-empty primary
    //     never drifts AND never gets silently cleared; secondary never binds
    //     to "default" (or "primary" unless sole legacy root); paused/unlinked
    //     profiles never allow upload.
    if (ctrl.scan_state() != zan::ScanCompleteness::kComplete ||
        cfg.primary_profile_slug.empty()) {
      for (const auto p : kProfiles) {
        for (const auto e : kEmails) {
          if (!ctrl.ShouldBlockUpload(p, e)) {
            RecordViolation("I4", "ShouldBlockUpload=false while scan incomplete "
                                  "or primary_profile_slug empty");
          }
        }
      }
    }
    if (!locked_primary_slug.empty()) {
      if (cfg.primary_profile_slug.empty()) {
        RecordViolation("I4", "committed primary_profile_slug silently cleared "
                              "(was " +
                                  locked_primary_slug + ")");
      } else if (!zan::install_sync_detail::BucketIdEqualsIgnoreCase(
                     locked_primary_slug, cfg.primary_profile_slug)) {
        RecordViolation("I4", "primary_profile_slug drifted: " +
                                  locked_primary_slug + " -> " +
                                  cfg.primary_profile_slug);
      }
    } else if (!cfg.primary_profile_slug.empty()) {
      locked_primary_slug = cfg.primary_profile_slug;
    }
    for (const auto& b : cfg.bucket_bindings) {
      if (zan::install_sync_detail::BucketIdEqualsIgnoreCase(
              b.bucket_id, zan::kReservedDefaultBucketId)) {
        RecordViolation("I4", "profile bound to reserved 'default' bucket: " +
                                  b.local_profile_dir);
      }
      const std::string pslug = zan::MapProfileDirToSyncSlug(b.local_profile_dir);
      if (!zan::install_sync_detail::BucketIdEqualsIgnoreCase(
              pslug, zan::kReservedDefaultBucketId) &&
          zan::install_sync_detail::BucketIdEqualsIgnoreCase(
              b.bucket_id, zan::kPrimarySyncBucketId) &&
          !zan::install_sync_detail::BucketIdEqualsIgnoreCase(
              cfg.primary_profile_slug, pslug)) {
        RecordViolation("I4", "secondary profile bound to primary bucket without "
                              "being primary_profile_slug: " +
                                  b.local_profile_dir);
      }
      if (b.foreign_account_paused || b.legacy_root_conflict_paused ||
          b.unlinked_remote_delete) {
        for (const auto e : kEmails) {
          if (!ctrl.ShouldBlockUpload(b.local_profile_dir, e)) {
            RecordViolation("I4", "ShouldBlockUpload=false for paused/unlinked "
                                  "profile: " +
                                      b.local_profile_dir);
          }
        }
      }
    }

    // I6: Bounded concurrency (<=1 helper read, <=1 in-flight write, no timer
    //     armed while helper read in flight).
    if (in_flight_helper_reads < 0 || in_flight_helper_reads > 1) {
      RecordViolation("I6", "in_flight_helper_reads out of [0,1]: " +
                                std::to_string(in_flight_helper_reads));
    }
    if ((in_flight_helper_reads == 1) != ctrl.helper_refresh_in_flight()) {
      RecordViolation("I6", "in_flight_helper_reads desynced from "
                            "ctrl.helper_refresh_in_flight()");
    }
    if (pending_writes.size() > 1 || max_concurrent_writes > 1) {
      RecordViolation("I6", "concurrent in-flight writes > 1");
    }
    if (retry_timer_armed && ctrl.helper_refresh_in_flight()) {
      RecordViolation("I6", "retry_timer_armed while helper_refresh_in_flight");
    }
    if (drain_notify_count - drain_before > 1) {
      RecordViolation("I5", "single step fired on_queue_drained_ multiple times (" +
                                std::to_string(drain_notify_count - drain_before) +
                                ")");
    }

    // I7: Unhydrated EffectiveSyncPrefs fail-closed; hydrated projection matches cfg.
    for (const auto p : kProfiles) {
      const zan::SyncPrefs eff = ctrl.EffectiveSyncPrefs(p);
      if (eff.profile_id != p) {
        RecordViolation("I7", "EffectiveSyncPrefs profile_id mismatch");
      }
      if (!ctrl.hydrated()) {
        if (eff.feature_enabled || eff.enabled) {
          RecordViolation("I7", "EffectiveSyncPrefs returned true while !hydrated");
        }
      } else {
        if (eff.feature_enabled != cfg.feature_enabled ||
            eff.enabled != cfg.enabled) {
          RecordViolation("I7", "EffectiveSyncPrefs projection mismatch");
        }
      }
    }

    // I8: Monotonic migrated flag (once migrated==true, never reverts to false).
    if (prev_migrated && !cfg.migrated) {
      RecordViolation("I8", "cfg.migrated reverted from true to false");
    }
    if (cfg.migrated) prev_migrated = true;
  }

  // I5: Stop external events, settle in-flight reads & writes, verify retry
  //     timer is armed if still blocked, then drive recovery to convergence
  //     with strict assertions: !retry_timer_armed, exact drain_notify_delta==1,
  //     and eligible bound profiles actually allow upload.
  void VerifyLivenessAndRecover(bool fail_inflight_first,
                                bool assert_profile1_unblocked = false) {
    // Phase 1: Settle currently in-flight writes & helper reads.
    int guard = 0;
    while ((in_flight_helper_reads > 0 || !pending_writes.empty()) &&
           guard < 32) {
      ++guard;
      if (in_flight_helper_reads > 0) {
        zan::HelperInstallStateSnapshot snap;
        if (!fail_inflight_first) {
          snap.valid = true;
          snap.auth_generation = oracle.EffectiveGen();
          snap.account_email = "alice@example.com";
          snap.primary_root_slug = ctrl.config().primary_profile_slug.empty()
                                       ? "default"
                                       : ctrl.config().primary_profile_slug;
        }
        EvFinishHelperRefresh(snap, fail_inflight_first ? "settle_invalid"
                                                        : "settle_valid");
      }
      if (!pending_writes.empty()) {
        EvCompleteInFlightWrite(!fail_inflight_first);
      }
    }
    if (in_flight_helper_reads > 0 || !pending_writes.empty()) {
      RecordViolation("I5", "in-flight reads/writes failed to settle in 32 steps");
      return;
    }

    const bool still_blocked =
        oracle.NeedsVerification() || oracle.HasUncommittedHighWater();
    if (still_blocked && !retry_timer_armed) {
      RecordViolation(
          "I5", "DEADLOCK: settled with oracle.NeedsVerification=" +
                    std::string(oracle.NeedsVerification() ? "1" : "0") +
                    " oracle.HasUncommittedHighWater=" +
                    std::string(oracle.HasUncommittedHighWater() ? "1" : "0") +
                    " but retry_timer_armed==false!");
      return;
    }

    if (!still_blocked) {
      // If a pre-existing retry timer was armed before an independent write
      // (e.g. SignOut) converged the state, firing it with a valid snapshot
      // must settle cleanly without re-arming a lingering retry timer.
      if (retry_timer_armed) {
        EvFireRetryTimer();
        if (in_flight_helper_reads > 0) {
          zan::HelperInstallStateSnapshot fresh;
          fresh.valid = true;
          fresh.auth_generation = oracle.EffectiveGen();
          fresh.account_email = "alice@example.com";
          fresh.primary_root_slug = ctrl.config().primary_profile_slug.empty()
                                        ? "default"
                                        : ctrl.config().primary_profile_slug;
          EvFinishHelperRefresh(fresh, "drain_leftover_timer");
        }
        while (!pending_writes.empty()) {
          EvCompleteInFlightWrite(true);
        }
        if (retry_timer_armed) {
          RecordViolation("I5", "converged idle state re-armed lingering "
                                "retry_timer_armed==true");
        }
      }
      return;
    }

    // Phase 2: Disk recovers -> drive retry timer + latest valid snapshot to
    // convergence within bounded steps, asserting exact recovery semantics.
    const PersistMode saved_mode = persist_mode;
    if (persist_mode == PersistMode::kSyncFail) {
      persist_mode = PersistMode::kSyncOk;
    }
    const uint64_t drain_before_recovery = drain_notify_count;

    int rounds = 0;
    while ((oracle.NeedsVerification() || oracle.HasUncommittedHighWater() ||
            ctrl.has_pending_writes() || ctrl.helper_refresh_in_flight()) &&
           rounds < 12) {
      ++rounds;
      if (retry_timer_armed && in_flight_helper_reads == 0) {
        EvFireRetryTimer();
      }
      if (in_flight_helper_reads > 0) {
        zan::HelperInstallStateSnapshot fresh;
        fresh.valid = true;
        fresh.auth_generation = oracle.EffectiveGen();
        fresh.account_email = "alice@example.com";
        fresh.primary_root_slug = ctrl.config().primary_profile_slug.empty()
                                      ? "default"
                                      : ctrl.config().primary_profile_slug;
        EvFinishHelperRefresh(fresh, "recover_fresh");
      }
      while (!pending_writes.empty()) {
        EvCompleteInFlightWrite(true);
      }
    }

    persist_mode = saved_mode;

    if (oracle.NeedsVerification() || oracle.HasUncommittedHighWater() ||
        ctrl.needs_helper_verification() ||
        ctrl.has_uncommitted_high_water_generation() ||
        ctrl.has_pending_writes() || ctrl.helper_refresh_in_flight()) {
      RecordViolation("I5", "failed to converge after recovery in 12 rounds");
      return;
    }
    if (retry_timer_armed) {
      RecordViolation("I5", "lingering retry_timer_armed==true after convergence");
      return;
    }
    const uint64_t drain_delta = drain_notify_count - drain_before_recovery;
    if (drain_delta != 1) {
      RecordViolation("I5", "expected exact drain_notify_delta==1 on recovery, "
                            "got " +
                                std::to_string(drain_delta));
      return;
    }

    // Strict non-triviality check: eligible bound profiles MUST actually allow
    // upload after convergence (kills permanent-upload-block mutations).
    const auto& cfg = ctrl.config();
    if (assert_profile1_unblocked && cfg.feature_enabled && cfg.enabled &&
        ctrl.scan_state() == zan::ScanCompleteness::kComplete &&
        !cfg.primary_profile_slug.empty()) {
      if (const auto* b = zan::FindProfileBucketBinding(cfg, "Profile 1");
          b && !b->foreign_account_paused && !b->legacy_root_conflict_paused &&
          !b->unlinked_remote_delete) {
        if (ctrl.ShouldBlockUpload("Profile 1", cfg.account_email)) {
          RecordViolation("I5", "eligible Profile 1 still blocked by "
                                "ShouldBlockUpload after convergence");
        }
        const auto d = ctrl.ResolveOrAssignBucketForProfile(
            "Profile 1", "", cfg.account_email);
        if (!d.allow_upload || d.kind != zan::InstallDecisionKind::kAccept) {
          RecordViolation("I5", "eligible Profile 1 ResolveOrAssignBucket did "
                                "not allow_upload after convergence");
        }
      }
    }
  }
};

zan::HelperInstallStateSnapshot MakeSnapshot(uint64_t eff_gen, int kind,
                                             Rng* rng = nullptr) {
  zan::HelperInstallStateSnapshot snap;
  const std::string_view email =
      (rng && rng->Range(2) == 1) ? "bob@example.com" : "alice@example.com";
  switch (kind) {
    case 0:  // valid_same_gen
      snap.valid = true;
      snap.auth_generation = eff_gen;
      snap.account_email = std::string(email);
      snap.primary_root_slug = "default";
      if (rng && rng->Chance(1, 3)) {
        snap.paused_foreign_dirs = {"profile-1"};
      }
      if (rng && rng->Chance(1, 3)) {
        snap.dir_bindings = {{"profile-2", "p_5555666677778888"}};
      }
      break;
    case 1:  // valid_higher_gen_active
      snap.valid = true;
      snap.auth_generation = eff_gen + 1;
      snap.account_email = std::string(email);
      snap.primary_root_slug = "default";
      if (rng && rng->Chance(1, 4)) {
        snap.paused_foreign_dirs = {"profile-1"};
      }
      break;
    case 2:  // valid_higher_gen_signed_out
      snap.valid = true;
      snap.auth_generation = eff_gen + 1;
      snap.signed_out = true;
      snap.primary_root_slug = "default";
      break;
    case 3:  // invalid_io
      snap.valid = false;
      break;
    case 4:  // stale_lower_gen
    default:
      snap.valid = true;
      snap.auth_generation = eff_gen > 0 ? eff_gen - 1 : 0;
      snap.account_email = "stale@example.com";
      snap.primary_root_slug = "default";
      break;
  }
  return snap;
}

void PrintViolation(const Violation& v) {
  std::cerr << "INVARIANT VIOLATION [" << v.invariant << "]: " << v.detail
            << "\nTrace (" << v.trace.size() << " recent steps):\n";
  for (size_t i = 0; i < v.trace.size(); ++i) {
    std::cerr << "  " << i << ": " << v.trace[i] << "\n";
  }
}

// Engine A: Deterministic randomized interleaving (100,000 steps across 5
// persistence/fault regimes, with periodic I5 liveness checks every 250 steps
// plus end-of-seed liveness check).
bool RunRandomFuzzer(uint64_t* out_total_steps,
                     uint64_t* out_liveness_checks) {
  struct Regime {
    const char* name;
    PersistMode mode;
    uint32_t seeds;
    uint32_t steps_per_seed;
    uint32_t fail_write_pct;
    bool heavy_refresh_contention;
  };
  constexpr std::array<Regime, 5> kRegimes = {{
      {"async_mixed_intermittent_disk_full", PersistMode::kAsync, 5, 7000, 28,
       false},
      {"sync_ok", PersistMode::kSyncOk, 4, 5000, 0, false},
      {"sync_fail_with_recovery", PersistMode::kSyncFail, 3, 5000, 100, true},
      {"async_adversarial_refresh_burst", PersistMode::kAsync, 4, 5000, 45,
       true},
      {"async_scan_conflict_foreign_unlink", PersistMode::kAsync, 2, 5000, 20,
       false},
  }};

  uint64_t total_steps = 0;
  uint64_t liveness_checks = 0;
  for (size_t r = 0; r < kRegimes.size(); ++r) {
    const Regime& reg = kRegimes[r];
    for (uint32_t s = 0; s < reg.seeds; ++s) {
      const uint64_t seed =
          0x20261230ULL ^ (static_cast<uint64_t>(r + 1) * 0x9e3779b97f4a7c15ULL) ^
          (static_cast<uint64_t>(s + 1) * 0xbf58476d1ce4e5b9ULL);
      Rng rng(seed);
      Harness h(reg.mode, /*record_trace_in=*/true);

      zan::InstallSyncConfig init;
      const bool start_disabled = (s == 0 && (r == 1 || r == 4));
      const bool start_unmigrated_off = (s == 1 && r == 4);
      init.feature_enabled = !start_disabled && !start_unmigrated_off;
      init.enabled = init.feature_enabled;
      init.explicitly_disabled = start_disabled;
      init.account_email = init.feature_enabled ? "alice@example.com" : "";
      init.auth_generation = rng.Range(3) * 2;
      if (rng.Chance(1, 2)) init.primary_profile_slug = "default";
      if (rng.Chance(1, 2)) {
        init.bucket_bindings.push_back(
            {"Profile 1", "p_1111222233334444", "", false,
             rng.Chance(1, 2), false, false});
      }
      // Exercise unhydrated fail-closed before hydration on every seed.
      h.EvSetFeatureEnabled(true);
      h.EvSetScope("tabs", true);
      h.EvSetSyncEnabled(true, 0);
      if (rng.Chance(1, 3)) {
        h.EvHydrate(init, false);
      }
      h.EvHydrate(init, true);
      if (start_disabled) {
        // Exercise explicitly_disabled guardrail on first scan before any pref write.
        h.EvBeginScan({"Default"});
        zan::SyncPrefs active_lp;
        active_lp.feature_enabled = true;
        active_lp.enabled = true;
        active_lp.tabs = true;
        active_lp.spaces = true;
        h.EvCompleteScanWithHelper(
            h.last_scan_id, h.oracle.EffectiveGen(),
            {zan::ProfileScanObservation{"Default", "alice@example.com", true,
                                         true, active_lp}},
            {});
        while (!h.pending_writes.empty()) {
          h.EvCompleteInFlightWrite(true);
        }
        if (!h.violations.empty()) {
          std::cerr << "FAIL in regime=" << reg.name << " seed=" << seed
                    << " (explicitly_disabled guardrail)\n";
          PrintViolation(h.violations.front());
          *out_total_steps = total_steps;
          *out_liveness_checks = liveness_checks;
          return false;
        }
      }

      for (uint32_t step = 0; step < reg.steps_per_seed; ++step) {
        ++total_steps;

        // Periodic liveness & recovery check (I5) every 250 steps.
        if (step > 0 && step % 250 == 0) {
          ++liveness_checks;
          h.VerifyLivenessAndRecover(/*fail_inflight_first=*/(step % 500 == 0),
                                     /*assert_profile1_unblocked=*/false);
          if (!h.violations.empty()) {
            std::cerr << "FAIL in regime=" << reg.name << " seed=" << seed
                      << " step=" << step << "\n";
            PrintViolation(h.violations.front());
            *out_total_steps = total_steps;
            *out_liveness_checks = liveness_checks;
            return false;
          }
          continue;
        }

        // Occasional 10x force_rerun burst.
        if (reg.heavy_refresh_contention && rng.Chance(1, 40)) {
          for (int b = 0; b < 10; ++b) {
            h.EvBeginHelperRefresh(/*force=*/true);
          }
          if (!h.violations.empty()) {
            std::cerr << "FAIL in regime=" << reg.name << " seed=" << seed
                      << " step=" << step << " (force burst)\n";
            PrintViolation(h.violations.front());
            *out_total_steps = total_steps;
            *out_liveness_checks = liveness_checks;
            return false;
          }
          continue;
        }

        const uint32_t pick = rng.Range(100);
        if (pick < 3) {
          zan::InstallSyncConfig bogus = init;
          bogus.auth_generation = h.oracle.EffectiveGen() + 5;
          h.EvHydrate(bogus, rng.Chance(1, 2));
        } else if (pick < 10) {
          std::vector<std::string> dirs;
          const uint32_t mask = rng.Range(8);
          for (size_t i = 0; i < kProfiles.size(); ++i) {
            if ((mask & (1u << i)) != 0u) dirs.emplace_back(kProfiles[i]);
          }
          h.EvBeginScan(dirs);
        } else if (pick < 14) {
          const uint64_t sid =
              (h.last_scan_id > 0 && rng.Chance(2, 3)) ? h.last_scan_id
                                                       : h.last_scan_id + 9;
          h.EvCancelScan(sid);
        } else if (pick < 18) {
          const uint64_t eff = h.oracle.EffectiveGen();
          const uint64_t gen =
              (eff > 0 && rng.Chance(1, 5)) ? eff - 1 : eff;
          const uint64_t sid =
              (h.last_scan_id > 0 && rng.Chance(4, 5)) ? h.last_scan_id
                                                       : h.last_scan_id + 3;
          zan::ProfileScanObservation obs{
              std::string(kProfiles[rng.Range(3)]),
              std::string(kEmails[rng.Range(3)]), rng.Chance(1, 3)};
          h.EvReportScanObservation(sid, gen, obs);
        } else if (pick < 24) {
          std::vector<zan::ProfileScanObservation> obs;
          if (!rng.Chance(1, 8)) {
            const bool multi_legacy = rng.Chance(1, 3);
            const bool p1_only_legacy = !multi_legacy && rng.Chance(1, 4);
            for (size_t i = 0; i < kProfiles.size(); ++i) {
              if (rng.Chance(4, 5)) {
                const bool leg =
                    multi_legacy ? (i <= 1) : (p1_only_legacy ? (i == 1) : (i == 0));
                const bool has_lp = rng.Chance(1, 3);
                zan::SyncPrefs lp;
                if (has_lp) {
                  lp.feature_enabled = rng.Chance(2, 3);
                  lp.enabled = lp.feature_enabled && rng.Chance(2, 3);
                  lp.tabs = rng.Chance(1, 2);
                  lp.history = rng.Chance(1, 2);
                  lp.spaces = rng.Chance(1, 2);
                  lp.bookmarks = rng.Chance(1, 2);
                  lp.extensions = rng.Chance(1, 2);
                }
                obs.push_back(zan::ProfileScanObservation{
                    std::string(kProfiles[i]),
                    std::string(kEmails[rng.Range(3)]), leg, has_lp, lp});
              }
            }
          }
          const uint64_t eff = h.oracle.EffectiveGen();
          const uint64_t gen =
              (eff > 0 && rng.Chance(1, 5)) ? eff - 1 : eff;
          zan::HelperInstallStateSnapshot snap;
          if (rng.Chance(1, 2)) {
            snap = MakeSnapshot(eff, static_cast<int>(rng.Range(5)), &rng);
          }
          const uint64_t sid =
              (h.last_scan_id > 0 && rng.Chance(4, 5)) ? h.last_scan_id
                                                       : h.last_scan_id + 3;
          h.EvCompleteScanWithHelper(sid, gen, obs, snap);
        } else if (pick < 38) {
          const bool force = reg.heavy_refresh_contention ? rng.Chance(2, 3)
                                                          : rng.Chance(1, 2);
          h.EvBeginHelperRefresh(force);
        } else if (pick < 54 && h.in_flight_helper_reads > 0) {
          const int kind = static_cast<int>(rng.Range(5));
          constexpr std::array<std::string_view, 5> kTags = {
              "same_gen", "higher_active", "higher_signed_out", "invalid_io",
              "stale_lower"};
          const auto snap = MakeSnapshot(h.oracle.EffectiveGen(), kind, &rng);
          h.EvFinishHelperRefresh(snap, kTags[static_cast<size_t>(kind)]);
        } else if (pick < 68 && !h.pending_writes.empty()) {
          const bool ok = rng.Range(100) >= reg.fail_write_pct;
          h.EvCompleteInFlightWrite(ok);
        } else if (pick < 75 && h.retry_timer_armed) {
          h.EvFireRetryTimer();
        } else if (pick < 82) {
          const auto prof = kProfiles[rng.Range(3)];
          const auto sec = kSecondaryBuckets[rng.Range(
              static_cast<uint32_t>(kSecondaryBuckets.size()))];
          const auto email = kEmails[rng.Range(3)];
          h.EvResolveOrAssignBucket(prof, sec, email);
        } else if (pick < 86) {
          const auto prof = kProfiles[rng.Range(3)];
          const uint64_t eff = h.oracle.EffectiveGen();
          const uint64_t gen =
              (eff > 0 && rng.Chance(1, 3)) ? eff - 1 : eff;
          h.EvConfirmForeignAccount(prof, gen);
        } else if (pick < 89) {
          h.EvCancelForeignAccount(kProfiles[rng.Range(3)]);
        } else if (pick < 92) {
          const uint64_t eff = h.oracle.EffectiveGen();
          if (eff > 0 && rng.Chance(1, 2)) {
            h.EvSignOutBrowserWide(eff);
          } else {
            h.EvSignOutBrowserWide();
          }
        } else if (pick < 94) {
          h.EvSetFeatureEnabled(rng.Chance(1, 2));
        } else if (pick < 97) {
          const auto sc = kScopes[rng.Range(static_cast<uint32_t>(kScopes.size()))];
          h.EvSetScope(sc, rng.Chance(1, 2));
        } else if (pick < 99) {
          const uint64_t eff = h.oracle.EffectiveGen();
          const uint64_t gen =
              (eff > 0 && rng.Chance(1, 3)) ? eff - 1 : eff;
          h.EvSetSyncEnabled(rng.Chance(1, 2), gen,
                             rng.Chance(1, 2) ? kEmails[rng.Range(3)] : "");
        } else {
          const auto bucket = kSecondaryBuckets[rng.Range(4)];
          const uint64_t eff = h.oracle.EffectiveGen();
          const uint64_t gen =
              (eff > 0 && rng.Chance(1, 3)) ? eff - 1 : eff;
          h.EvUnlinkRemoteDeletedBucket(bucket, gen);
        }

        if (!h.violations.empty()) {
          std::cerr << "FAIL in regime=" << reg.name << " seed=" << seed
                    << " step=" << step << "\n";
          PrintViolation(h.violations.front());
          *out_total_steps = total_steps;
          *out_liveness_checks = liveness_checks;
          return false;
        }
      }

      ++liveness_checks;
      h.VerifyLivenessAndRecover(/*fail_inflight_first=*/true,
                                 /*assert_profile1_unblocked=*/false);
      if (!h.violations.empty()) {
        std::cerr << "FAIL in regime=" << reg.name << " seed=" << seed
                  << " (final liveness)\n";
        PrintViolation(h.violations.front());
        *out_total_steps = total_steps;
        *out_liveness_checks = liveness_checks;
        return false;
      }
    }
  }
  *out_total_steps = total_steps;
  *out_liveness_checks = liveness_checks;
  return true;
}

// Engine B: Bounded exhaustive BFS over the critical interleaving subspace
// with collision-free state keys (including exact pending write queue intent
// kinds, signed_out/account payload, verification epoch delta, and backoff).
enum class BfsAction : uint8_t {
  kBeginRefreshNormal,
  kBeginRefreshForce,
  kFinishRefreshSameGen,
  kFinishRefreshHigherActive,
  kFinishRefreshHigherSignedOut,
  kFinishRefreshInvalid,
  kFinishRefreshStale,
  kWriteOk,
  kWriteFail,
  kFireRetry,
  kSignOut,
  kSignOutSameGen,
  kResolveProfile1,
  kConfirmProfile1,
  kSetFeatureOff,
  kSetFeatureOn,
  kSetScopeTabsOn,
  kSetSyncEnabledOn,
  kSetSyncEnabledOnPrevGen,
  kSetSyncEnabledOff,
  kLegacyScanWithActiveHelper,
};

constexpr size_t kBfsMaxDepth = 5;

struct BfsNode {
  std::array<BfsAction, kBfsMaxDepth> path{};
  uint8_t len = 0;
};

void SetupCriticalRoot(Harness& h, int root_variant) {
  static const zan::InstallSyncConfig kInit = [] {
    zan::InstallSyncConfig init;
    init.feature_enabled = true;
    init.enabled = true;
    init.account_email = "alice@example.com";
    init.auth_generation = 5;
    init.primary_profile_slug = "default";
    init.bucket_bindings.push_back(
        {"Profile 1", "p_1111222233334444", "", false, true, false, false});
    return init;
  }();
  static const std::vector<std::string> kScanDirs = {"Default", "Profile 1"};
  static const std::vector<zan::ProfileScanObservation> kScanObs = {
      zan::ProfileScanObservation{"Default", "alice@example.com", false},
      zan::ProfileScanObservation{"Profile 1", "alice@example.com", false}};
  static const zan::HelperInstallStateSnapshot kEmptySnap{};
  static const zan::HelperInstallStateSnapshot kGen6 = [] {
    zan::HelperInstallStateSnapshot gen6;
    gen6.valid = true;
    gen6.auth_generation = 6;
    gen6.account_email = "alice@example.com";
    gen6.primary_root_slug = "default";
    return gen6;
  }();

  h.EvHydrate(kInit, true);
  h.EvBeginScan(kScanDirs);
  h.EvCompleteScanWithHelper(h.last_scan_id, 5, kScanObs, kEmptySnap);

  if (root_variant == 0) {
    // Variant 0: gen6 unpause write already in flight (from normal refresh).
    h.EvBeginHelperRefresh(false);
    h.EvFinishHelperRefresh(kGen6, "root_gen6");
  } else if (root_variant == 1) {
    // Variant 1: SignOut (gen6) write already in flight.
    h.EvSignOutBrowserWide();
  } else if (root_variant == 2) {
    // Variant 2: Profile 2 binding write already in flight.
    h.EvResolveOrAssignBucket("Profile 2", "p_5555666677778888",
                              "alice@example.com");
  } else {
    // Variant 3: gen6 unpause write AND forced helper refresh both in flight.
    h.EvBeginHelperRefresh(false);
    h.EvFinishHelperRefresh(kGen6, "root_gen6");
    h.EvBeginHelperRefresh(true);
  }
}

void ApplyBfsAction(Harness& h, BfsAction act) {
  const uint64_t eff = h.oracle.EffectiveGen();
  switch (act) {
    case BfsAction::kBeginRefreshNormal:
      h.EvBeginHelperRefresh(false);
      break;
    case BfsAction::kBeginRefreshForce:
      h.EvBeginHelperRefresh(true);
      break;
    case BfsAction::kFinishRefreshSameGen:
      h.EvFinishHelperRefresh(MakeSnapshot(eff, 0), "bfs_same");
      break;
    case BfsAction::kFinishRefreshHigherActive:
      h.EvFinishHelperRefresh(MakeSnapshot(eff, 1), "bfs_higher_active");
      break;
    case BfsAction::kFinishRefreshHigherSignedOut:
      h.EvFinishHelperRefresh(MakeSnapshot(eff, 2), "bfs_higher_out");
      break;
    case BfsAction::kFinishRefreshInvalid:
      h.EvFinishHelperRefresh(MakeSnapshot(eff, 3), "bfs_invalid");
      break;
    case BfsAction::kFinishRefreshStale:
      h.EvFinishHelperRefresh(MakeSnapshot(eff, 4), "bfs_stale");
      break;
    case BfsAction::kWriteOk:
      h.EvCompleteInFlightWrite(true);
      break;
    case BfsAction::kWriteFail:
      h.EvCompleteInFlightWrite(false);
      break;
    case BfsAction::kFireRetry:
      h.EvFireRetryTimer();
      break;
    case BfsAction::kSignOut:
      h.EvSignOutBrowserWide();
      break;
    case BfsAction::kSignOutSameGen:
      if (eff > 0) h.EvSignOutBrowserWide(eff);
      break;
    case BfsAction::kResolveProfile1:
      h.EvResolveOrAssignBucket("Profile 1", "p_1111222233334444",
                                "alice@example.com");
      break;
    case BfsAction::kConfirmProfile1:
      h.EvConfirmForeignAccount("Profile 1", eff);
      break;
    case BfsAction::kSetFeatureOff:
      h.EvSetFeatureEnabled(false);
      break;
    case BfsAction::kSetFeatureOn:
      h.EvSetFeatureEnabled(true);
      break;
    case BfsAction::kSetScopeTabsOn:
      h.EvSetScope("tabs", true);
      break;
    case BfsAction::kSetSyncEnabledOn:
      h.EvSetSyncEnabled(true, eff, "alice@example.com");
      break;
    case BfsAction::kSetSyncEnabledOnPrevGen:
      h.EvSetSyncEnabled(true, eff > 0 ? eff - 1 : 0, "alice@example.com");
      break;
    case BfsAction::kSetSyncEnabledOff:
      h.EvSetSyncEnabled(false, eff);
      break;
    case BfsAction::kLegacyScanWithActiveHelper: {
      h.EvBeginScan({"Default"});
      zan::SyncPrefs lp;
      lp.feature_enabled = true;
      lp.enabled = true;
      lp.tabs = true;
      zan::HelperInstallStateSnapshot active_snap = MakeSnapshot(eff, 1);
      h.EvCompleteScanWithHelper(
          h.last_scan_id, active_snap.auth_generation,
          {zan::ProfileScanObservation{"Default", "alice@example.com", true,
                                       true, lp}},
          active_snap);
      break;
    }
  }
}

std::string CanonicalStateKey(const Harness& h) {
  std::string out;
  out.reserve(384);
  const auto& c = h.ctrl.config();
  const unsigned scope_mask =
      (c.tabs ? 1u : 0u) | (c.history ? 2u : 0u) | (c.spaces ? 4u : 0u) |
      (c.bookmarks ? 8u : 0u) | (c.extensions ? 16u : 0u);
  AppendBool(out, h.ctrl.hydrated());
  out.push_back('|');
  AppendI64(out, static_cast<int>(h.ctrl.scan_state()));
  out.push_back('|');
  AppendU64(out, h.ctrl.active_scan_observation_count());
  out.push_back('|');
  AppendU64(out, h.ctrl.expected_scan_slug_count());
  out.push_back('|');
  AppendU64(out, h.last_scan_id);
  out.push_back('|');
  AppendBool(out, h.prev_migrated);
  out.push_back('|');
  out.append(h.locked_primary_slug);
  out.push_back('|');
  AppendU64(out, c.auth_generation);
  out.push_back('|');
  AppendU64(out, h.oracle.high_water_gen);
  out.push_back('|');
  AppendU64(out, h.oracle.EffectiveGen());
  out.push_back('|');
  AppendBool(out, c.migrated);
  out.push_back('|');
  AppendBool(out, c.feature_enabled);
  out.push_back('|');
  AppendBool(out, c.enabled);
  out.push_back('|');
  AppendBool(out, c.explicitly_disabled);
  out.push_back('|');
  AppendBool(out, c.has_explicit_scopes);
  out.push_back('|');
  AppendU64(out, scope_mask);
  out.push_back('|');
  out.append(c.account_email);
  out.push_back('|');
  out.append(c.last_synced_email);
  out.push_back('|');
  out.append(c.device_id);
  out.push_back('|');
  out.append(c.primary_profile_slug);
  out.push_back('|');
  AppendU64(out, h.oracle.started_epoch);
  out.push_back('|');
  AppendU64(out, h.oracle.required_epoch);
  out.push_back('|');
  AppendU64(out, h.oracle.verified_epoch);
  out.push_back('|');
  AppendBool(out, h.ctrl.helper_refresh_in_flight());
  out.push_back('|');
  AppendBool(out, h.ctrl.helper_refresh_rerun_needed());
  out.push_back('|');
  AppendBool(out, h.retry_timer_armed);
  out.push_back('|');
  AppendBool(out, h.in_failure_backoff_streak);
  out.push_back('|');
  AppendI64(out, h.last_retry_delay_ms);
  out.push_back('|');
  h.oracle.AppendQueueSignature(out);
  out.push_back('|');
  AppendU64(out, c.bucket_bindings.size());
  for (const auto& b : c.bucket_bindings) {
    out.push_back(';');
    out.append(b.local_profile_dir);
    out.push_back(':');
    out.append(b.bucket_id);
    out.push_back(':');
    AppendBool(out, b.is_primary);
    out.push_back(':');
    out.append(b.foreign_account_email);
    out.push_back(':');
    AppendBool(out, b.foreign_account_paused);
    out.push_back(':');
    AppendBool(out, b.legacy_root_conflict_paused);
    out.push_back(':');
    AppendBool(out, b.unlinked_remote_delete);
  }
  const auto& hs = h.ctrl.committed_helper_snapshot();
  out.append("|H");
  AppendBool(out, hs.valid);
  out.push_back(':');
  AppendBool(out, hs.migrated);
  out.push_back(':');
  AppendBool(out, hs.signed_out);
  out.push_back(':');
  AppendU64(out, hs.auth_generation);
  out.push_back(':');
  out.append(hs.account_email);
  out.push_back(':');
  out.append(hs.primary_root_slug);
  out.push_back(':');
  AppendU64(out, hs.paused_foreign_dirs.size());
  for (const auto& pd : hs.paused_foreign_dirs) {
    out.push_back(',');
    out.append(pd);
  }
  out.append("|O");
  AppendU64(out, h.oracle.committed_scan_obs.size());
  for (const auto& obs : h.oracle.committed_scan_obs) {
    out.push_back(';');
    out.append(obs.local_profile_dir);
    out.push_back(':');
    out.append(obs.account_email);
    out.push_back(':');
    AppendBool(out, obs.has_legacy_root_data);
    out.push_back(':');
    AppendBool(out, obs.has_legacy_sync_prefs);
  }
  return out;
}

bool RunBoundedBfs(uint64_t* out_states_explored,
                   uint64_t* out_transitions_checked,
                   uint64_t* out_liveness_checks) {
  uint64_t states_explored = 0;
  uint64_t transitions = 0;
  uint64_t liveness_checks = 0;

  auto replay_with_trace = [&](int variant, const BfsNode& node,
                               std::optional<bool> liveness_fail_first) {
    Harness diag(PersistMode::kAsync, /*record_trace_in=*/true);
    SetupCriticalRoot(diag, variant);
    for (uint8_t i = 0; i < node.len; ++i) {
      ApplyBfsAction(diag, node.path[i]);
    }
    if (liveness_fail_first.has_value()) {
      diag.VerifyLivenessAndRecover(*liveness_fail_first,
                                    /*assert_profile1_unblocked=*/true);
    }
    return diag;
  };

  for (int variant = 0; variant < 4; ++variant) {
    std::unordered_set<std::string> visited;
    visited.reserve(16384);
    std::deque<BfsNode> queue;
    queue.push_back(BfsNode{});

    while (!queue.empty()) {
      const BfsNode node = queue.front();
      queue.pop_front();

      // Parent prefix was already invariant-checked when popped; replay it in
      // fast tracker-only mode and run full invariant checks on the new step
      // (or on SetupCriticalRoot for the root node).
      Harness h(PersistMode::kAsync);
      if (node.len == 0) {
        SetupCriticalRoot(h, variant);
      } else {
        h.replay_mode = true;
        SetupCriticalRoot(h, variant);
        for (uint8_t i = 0; i + 1 < node.len; ++i) {
          ApplyBfsAction(h, node.path[i]);
        }
        h.replay_mode = false;
        ApplyBfsAction(h, node.path[static_cast<size_t>(node.len - 1)]);
      }
      if (!h.violations.empty()) {
        std::cerr << "FAIL in BFS variant=" << variant
                  << " depth=" << static_cast<unsigned>(node.len) << "\n";
        const Harness diag = replay_with_trace(variant, node, std::nullopt);
        PrintViolation(!diag.violations.empty() ? diag.violations.front()
                                                : h.violations.front());
        *out_states_explored = states_explored;
        *out_transitions_checked = transitions;
        *out_liveness_checks = liveness_checks;
        return false;
      }

      const std::string key = CanonicalStateKey(h);
      if (!visited.insert(key).second) continue;
      ++states_explored;

      // Enqueue children before reusing `h` for the first liveness probe.
      if (node.len < kBfsMaxDepth) {
        auto enqueue = [&](BfsAction act) {
          ++transitions;
          BfsNode child = node;
          child.path[child.len++] = act;
          queue.push_back(child);
        };
        enqueue(BfsAction::kBeginRefreshForce);
        if (!h.ctrl.helper_refresh_in_flight()) {
          enqueue(BfsAction::kBeginRefreshNormal);
        }
        if (h.in_flight_helper_reads > 0) {
          enqueue(BfsAction::kFinishRefreshSameGen);
          enqueue(BfsAction::kFinishRefreshHigherActive);
          enqueue(BfsAction::kFinishRefreshHigherSignedOut);
          enqueue(BfsAction::kFinishRefreshInvalid);
          enqueue(BfsAction::kFinishRefreshStale);
        }
        if (!h.pending_writes.empty()) {
          enqueue(BfsAction::kWriteOk);
          enqueue(BfsAction::kWriteFail);
        }
        if (h.retry_timer_armed) {
          enqueue(BfsAction::kFireRetry);
        }
        if (h.ctrl.config().feature_enabled && !h.ctrl.config().enabled) {
          enqueue(BfsAction::kSetSyncEnabledOn);
          enqueue(BfsAction::kSetSyncEnabledOnPrevGen);
        }
        if (node.len <= 2 && !h.ctrl.config().account_email.empty()) {
          enqueue(BfsAction::kSignOutSameGen);
        }
        if (node.len <= 1) {
          enqueue(BfsAction::kSignOut);
          enqueue(BfsAction::kResolveProfile1);
          enqueue(BfsAction::kConfirmProfile1);
          enqueue(BfsAction::kSetFeatureOff);
          enqueue(BfsAction::kSetFeatureOn);
          enqueue(BfsAction::kSetScopeTabsOn);
          enqueue(BfsAction::kSetSyncEnabledOn);
          enqueue(BfsAction::kSetSyncEnabledOff);
          enqueue(BfsAction::kLegacyScanWithActiveHelper);
        }
      }

      // Verify I5 liveness & strict unblocked convergence from EVERY distinct
      // reachable state (both ok & fail settle paths). Reuse `h` for
      // fail_first=false; replay prefix in tracker-only mode for fail_first=true.
      ++liveness_checks;
      h.VerifyLivenessAndRecover(/*fail_inflight_first=*/false,
                                 /*assert_profile1_unblocked=*/true);
      if (!h.violations.empty()) {
        std::cerr << "FAIL in BFS liveness variant=" << variant
                  << " depth=" << static_cast<unsigned>(node.len)
                  << " fail_first=0\n";
        const Harness diag = replay_with_trace(variant, node, false);
        PrintViolation(!diag.violations.empty() ? diag.violations.front()
                                                : h.violations.front());
        *out_states_explored = states_explored;
        *out_transitions_checked = transitions;
        *out_liveness_checks = liveness_checks;
        return false;
      }

      ++liveness_checks;
      Harness probe(PersistMode::kAsync);
      probe.replay_mode = true;
      SetupCriticalRoot(probe, variant);
      for (uint8_t i = 0; i < node.len; ++i) {
        ApplyBfsAction(probe, node.path[i]);
      }
      probe.replay_mode = false;
      probe.VerifyLivenessAndRecover(/*fail_inflight_first=*/true,
                                     /*assert_profile1_unblocked=*/true);
      if (!probe.violations.empty()) {
        std::cerr << "FAIL in BFS liveness variant=" << variant
                  << " depth=" << static_cast<unsigned>(node.len)
                  << " fail_first=1\n";
        const Harness diag = replay_with_trace(variant, node, true);
        PrintViolation(!diag.violations.empty() ? diag.violations.front()
                                                : probe.violations.front());
        *out_states_explored = states_explored;
        *out_transitions_checked = transitions;
        *out_liveness_checks = liveness_checks;
        return false;
      }
    }
  }

  *out_states_explored = states_explored;
  *out_transitions_checked = transitions;
  *out_liveness_checks = liveness_checks;
  return true;
}

// Engine C: Startup scan IO failure injection fuzzer (1/3 scan failure rate,
// randomized ordering between disk scan, local state load, and async write
// failures). Verifies 0 stuck sessions across 5,000 randomized runs.
bool RunStartupScanFailureInjectionFuzz(uint64_t* out_runs,
                                        uint64_t* out_stuck) {
  constexpr uint64_t kRuns = 5000;
  uint64_t stuck = 0;

  for (uint64_t run = 0; run < kRuns; ++run) {
    Rng rng(0x5CA1F00DULL ^ (run * 0x9e3779b97f4a7c15ULL));
    struct PendingWrite {
      zan::InstallSyncConfig cand;
      zan::InstallSyncControllerCore::PersistDoneCallback done;
    };
    std::deque<PendingWrite> writes;
    zan::InstallSyncControllerCore ctrl(
        [&](const zan::InstallSyncConfig& cand,
            zan::InstallSyncControllerCore::PersistDoneCallback done) {
          writes.push_back({cand, std::move(done)});
        });

    bool scan_retry_armed = false;
    int64_t scan_retry_due_ms = 0;
    int64_t now_ms = 100000;
    bool notify_pending = false;

    ctrl.SetScanRetryCallback([&](int64_t delay_ms) {
      scan_retry_armed = true;
      scan_retry_due_ms = now_ms + delay_ms;
    });
    ctrl.SetQueueDrainedCallback([&]() { notify_pending = true; });

    zan::InstallSyncConfig init;
    init.feature_enabled = true;
    init.enabled = true;
    init.migrated = rng.Chance(1, 2);
    init.account_email = "alice@example.com";
    if (rng.Chance(1, 2)) init.primary_profile_slug = "default";
    (void)ctrl.HydrateFromGlobal(init, true);

    bool local_state_loaded = false;
    bool local_load_queued = true;
    bool install_paused = false;
    bool scan_in_flight = false;
    uint64_t active_scan_id = 0;
    uint64_t active_scan_gen = 0;
    zan::SyncScheduler sched;

    auto start_scan = [&]() {
      if (scan_in_flight || scan_retry_armed ||
          ctrl.scan_state() != zan::ScanCompleteness::kNotStarted ||
          ctrl.has_pending_scan_commit()) {
        return;
      }
      const auto sid = ctrl.BeginProfileScan({"Default"});
      if (sid.has_value()) {
        scan_in_flight = true;
        active_scan_id = *sid;
        active_scan_gen = ctrl.effective_auth_generation();
      }
    };

    auto run_local_load = [&]() {
      local_load_queued = false;
      local_state_loaded = true;
      const auto eff = ctrl.EffectiveSyncPrefs("Default");
      const bool block = ctrl.ShouldBlockUpload("Default", "alice@example.com");
      const auto res = zan::ResolveLocalProfileAccountOnLoad(
          true, eff.enabled, ctrl.hydrated(), ctrl.config(), block,
          "alice@example.com", "synced");
      install_paused = zan::ShouldPauseInstallSync(true, eff.enabled, block);
      if (res.action == zan::LocalProfileAccountAction::kActivate) {
        const auto act = zan::EvaluateOwnerVerifiedAction(
            res.resolved_state, sched.is_signed_in());
        install_paused = zan::ShouldPauseInstallSync(true, eff.enabled, block);
        if (act == zan::OwnerVerifiedSchedulerAction::kActivateAndArm) {
          sched.OnSessionActivated(now_ms, /*schedule_startup_pull=*/true);
        }
      } else {
        sched.SignOut();
      }
    };

    auto process_notify = [&]() {
      notify_pending = false;
      const auto eff = ctrl.EffectiveSyncPrefs("Default");
      const bool block = ctrl.ShouldBlockUpload("Default", "alice@example.com");
      const auto plan = zan::EvaluateInstallControllerChange({
          .feature_active = eff.feature_enabled,
          .install_hydrated = ctrl.hydrated(),
          .install_enabled = ctrl.config().enabled,
          .install_explicitly_disabled = ctrl.config().explicitly_disabled,
          .effective_enabled = eff.enabled,
          .install_auth_gen = ctrl.config().auth_generation,
          .auth_gen_initialized = true,
          .last_observed_auth_gen = ctrl.config().auth_generation,
          .scheduler_signed_in = sched.is_signed_in(),
          .status_enabled = eff.enabled,
          .local_state_loaded = local_state_loaded,
          .install_paused = install_paused,
          .should_block_upload = block,
          .has_pending_writes = ctrl.has_pending_writes(),
          .needs_helper_verification = ctrl.needs_helper_verification(),
          .scan_state = ctrl.scan_state(),
          .install_account_email = ctrl.config().account_email,
      });
      install_paused = zan::ShouldPauseInstallSync(true, eff.enabled, block);
      if (plan.should_refresh_local_state) local_load_queued = true;
    };

    start_scan();
    bool synced = false;
    for (int step = 0; step < 64 && !synced; ++step) {
      // Phase 1 (steps 0..24): inject 1/3 scan IO failure + 1/4 write failure.
      // Phase 2 (steps 25..63): IO stabilizes so self-healing MUST complete.
      const bool inject_faults = (step < 25);
      std::vector<int> ready;
      if (scan_in_flight) ready.push_back(0);
      if (local_load_queued) ready.push_back(1);
      if (!writes.empty()) ready.push_back(2);
      if (notify_pending) ready.push_back(3);
      if (scan_retry_armed) ready.push_back(4);

      if (!ready.empty()) {
        const int act = ready[rng.Range(static_cast<uint32_t>(ready.size()))];
        if (act == 0) {
          scan_in_flight = false;
          const bool scan_ok = !inject_faults || !rng.Chance(1, 3);
          if (!scan_ok) {
            ctrl.CancelProfileScan(active_scan_id, /*schedule_retry=*/true);
          } else {
            const auto d = ctrl.CompleteProfileScan(
                active_scan_id, active_scan_gen,
                {zan::ProfileScanObservation{"Default", "alice@example.com",
                                             false}});
            if (d.kind != zan::InstallDecisionKind::kAccept &&
                d.kind != zan::InstallDecisionKind::kDeferWritePending) {
              ctrl.CancelProfileScan(active_scan_id, /*schedule_retry=*/true);
            }
          }
        } else if (act == 1) {
          run_local_load();
        } else if (act == 2) {
          auto pw = std::move(writes.front());
          writes.pop_front();
          const bool ok = !inject_faults || !rng.Chance(1, 4);
          if (pw.done) pw.done(ok, ok ? "" : "io_err");
        } else if (act == 3) {
          process_notify();
        } else if (act == 4) {
          scan_retry_armed = false;
          now_ms = (std::max)(now_ms, scan_retry_due_ms);
          start_scan();
        }
      } else {
        // Check if sync can arm & run now.
        const auto eff = ctrl.EffectiveSyncPrefs("Default");
        if (zan::ShouldArmSyncTimer(false, false, install_paused, false, 0,
                                    eff.feature_enabled, eff.enabled,
                                    sched.is_signed_in()) &&
            sched.NextDueMs(now_ms).has_value()) {
          now_ms = (std::max)(now_ms, *sched.NextDueMs(now_ms));
          if (sched.PollDue(now_ms).has_value()) {
            const uint64_t ep = sched.OnSyncStarted();
            const auto b = ctrl.ResolveOrAssignBucketForProfile(
                "Default", "p_1111222233334444", "alice@example.com");
            if (b.kind == zan::InstallDecisionKind::kAccept && b.allow_upload) {
              (void)sched.OnSyncSuccess(ep, now_ms + 10);
              synced = true;
            } else if (zan::IsTransientInstallDeferral(b)) {
              (void)sched.CancelInFlightSync(ep);
            }
          }
        } else {
          break;  // Stuck with no pending events and unable to sync!
        }
      }
    }
    if (!synced) ++stuck;
  }

  *out_runs = kRuns;
  *out_stuck = stuck;
  if (stuck != 0) {
    std::cerr << "FAIL in startup scan failure injection fuzz: stuck=" << stuck
              << "/" << kRuns << "\n";
    return false;
  }
  return true;
}

bool RunMinimalSwitchGateAndSpaceMoveAdversarialSuite(
    uint64_t* out_reconcile_runs, uint64_t* out_move_runs) {
  auto make_healthy_cfg = [](const std::string& email, uint64_t gen) {
    zan::InstallSyncConfig cfg;
    cfg.migrated = true;
    cfg.feature_enabled = true;
    cfg.enabled = true;
    cfg.spaces = true;
    cfg.account_email = email;
    cfg.last_synced_email = email;
    cfg.primary_profile_slug = "default";
    cfg.auth_generation = gen;
    cfg.bucket_bindings.push_back({"Default", "primary", {}, true, false, false, false});
    cfg.bucket_bindings.push_back({"Profile 1", "p_1111222233334444", {}, false, false, false, false});
    return cfg;
  };
  auto make_scan_obs = [](const std::string& email) {
    return std::vector<zan::ProfileScanObservation>{
        {"Default", email, false, false, {}},
        {"Profile 1", email, false, false, {}},
    };
  };

  // 1. Invert R3's 500/500 pending_auth stall into a strict finite-step liveness invariant.
  constexpr uint64_t kReconcileRuns = 500;
  Rng rng(0x2c1b0202ULL);
  for (uint64_t run = 0; run < kReconcileRuns; ++run) {
    const bool commit_to_bob = (run % 2 == 0);
    const bool inject_stale_g4_during_refresh = rng.Chance(2, 3);
    const uint32_t reconcile_transient_fails = rng.Range(3);

    zan::InstallSyncConfig disk_cfg = make_healthy_cfg("alice@example.com", 4);
    zan::HelperInstallStateSnapshot disk_snap;
    disk_snap.valid = true;
    disk_snap.migrated = true;
    disk_snap.account_email = "alice@example.com";
    disk_snap.auth_generation = 4;
    disk_snap.has_pending_auth = true;

    // Simulate browser restart with residual pending_auth on disk.
    zan::InstallSyncControllerCore ctrl;
    std::deque<std::pair<zan::InstallSyncConfig, zan::InstallSyncControllerCore::PersistDoneCallback>> writes;
    ctrl.SetPersistFn([&](const zan::InstallSyncConfig& cand,
                          zan::InstallSyncControllerCore::PersistDoneCallback done) {
      writes.emplace_back(cand, std::move(done));
    });
    (void)ctrl.HydrateFromGlobal(disk_cfg, true);
    const auto sid = ctrl.BeginProfileScan({"Default", "Profile 1"});
    if (!sid) { std::cerr << "FAIL: BeginProfileScan failed\n"; return false; }
    (void)ctrl.CompleteProfileScanWithHelper(*sid, 4, make_scan_obs("alice@example.com"), disk_snap);
    while (!writes.empty()) {
      auto [cand, done] = std::move(writes.front());
      writes.pop_front();
      disk_cfg = cand;
      done(true, {});
    }

    // While pending_auth is on disk, upload MUST be blocked and non-reconcile ops MUST fail closed.
    if (!ctrl.ShouldBlockUpload("Default") || !ctrl.NeedsPendingAuthReconcile()) {
      std::cerr << "FAIL: expected upload blocked & reconcile needed on startup\n";
      return false;
    }
    std::string reject_err;
    if (ctrl.BeginSwitchOp(zan::SwitchOpKind::kConfirmAccountSwitch,
                           "alice@example.com", "bob@example.com", "Default", {}, 4, &reject_err).has_value() ||
        reject_err != "pending_auth_reconcile_required") {
      std::cerr << "FAIL: non-reconcile op must be rejected under pending_auth\n";
      return false;
    }

    // Optional stale g4 refresh started BEFORE reconcile finishes; must be discarded by will_rerun!
    bool stale_refresh_in_flight = false;
    if (inject_stale_g4_during_refresh) {
      stale_refresh_in_flight = ctrl.BeginHelperRefresh(false);
    }

    // Run reconcile (with optional transient failures + backoff) until it succeeds.
    uint32_t fails_left = reconcile_transient_fails;
    bool converged = false;
    for (int step = 0; step < 32; ++step) {
      if (ctrl.NeedsPendingAuthReconcile()) {
        auto op = ctrl.BeginSwitchOp(zan::SwitchOpKind::kReconcile);
        if (!op) { std::cerr << "FAIL: BeginSwitchOp(kReconcile) failed\n"; return false; }
        if (!ctrl.ShouldBlockUpload("Default")) {
          std::cerr << "FAIL: upload unblocked during reconcile\n";
          return false;
        }
        const bool ok = (fails_left == 0);
        if (!ok) --fails_left;
        if (ok) {
          disk_snap.has_pending_auth = false;
          if (commit_to_bob) {
            disk_snap.account_email = "bob@example.com";
            disk_snap.auth_generation = 5;
            disk_snap.paused_foreign_dirs = {"profile-1"};
          }
        }
        const auto plan = (ok && commit_to_bob)
                              ? ctrl.FinishSwitchOp(op->op_id, ok, "default", "bob@example.com")
                              : ctrl.FinishSwitchOp(op->op_id, ok);
        if (!plan.matched || !ctrl.ShouldBlockUpload("Default")) {
          std::cerr << "FAIL: refresh barrier must keep upload blocked after FinishSwitchOp\n";
          return false;
        }
        if (!ok) {
          if (plan.should_refresh_now || plan.retry_delay_ms <= 0) {
            std::cerr << "FAIL: failed reconcile must backoff, not busy-loop refresh\n";
            return false;
          }
          continue;
        }
        if (!plan.should_refresh_now) {
          std::cerr << "FAIL: succeeded reconcile must request refresh\n";
          return false;
        }
        if (stale_refresh_in_flight) {
          // Stale g4 snapshot arrives AFTER FinishSwitchOp bumped refresh_required_epoch_:
          // will_rerun MUST return kDispatchNow BEFORE applying stale g4!
          zan::HelperInstallStateSnapshot stale_g4;
          stale_g4.valid = true;
          stale_g4.migrated = true;
          stale_g4.account_email = "alice@example.com";
          stale_g4.auth_generation = 4;
          stale_g4.has_pending_auth = true;
          const auto rstep = ctrl.FinishHelperRefresh(stale_g4);
          if (rstep.action != zan::HelperRefreshAction::kDispatchNow || !writes.empty()) {
            std::cerr << "FAIL: will_rerun must discard stale g4 snapshot without writing\n";
            return false;
          }
          stale_refresh_in_flight = false;
        } else {
          (void)ctrl.BeginHelperRefresh(false);
        }
        // Fresh post-reconcile snapshot arrives.
        const auto fstep = ctrl.FinishHelperRefresh(disk_snap);
        if (fstep.action == zan::HelperRefreshAction::kDispatchNow) {
          (void)ctrl.FinishHelperRefresh(disk_snap);
        }
        while (!writes.empty()) {
          auto [cand, done] = std::move(writes.front());
          writes.pop_front();
          disk_cfg = cand;
          done(true, {});
        }
      }
      const std::string want_email = commit_to_bob ? "bob@example.com" : "alice@example.com";
      const uint64_t want_gen = commit_to_bob ? 5 : 4;
      if (!ctrl.ShouldBlockUpload("Default") &&
          (!commit_to_bob || ctrl.ShouldBlockUpload("Profile 1")) &&
          ctrl.config().account_email == want_email &&
          ctrl.config().auth_generation == want_gen &&
          !ctrl.has_pending_auth_on_disk()) {
        converged = true;
        break;
      }
    }
    if (!converged) {
      std::cerr << "FAIL: pending_auth reconcile did not converge on run " << run << "\n";
      return false;
    }
  }

  // 2. UI close / disable / sign-out concurrent with confirm-profile-combine must NEVER release slot early.
  {
    zan::InstallSyncControllerCore ctrl;
    (void)ctrl.HydrateFromGlobal(make_healthy_cfg("alice@example.com", 4), true);
    const auto sid = ctrl.BeginProfileScan({"Default", "Profile 1"});
    zan::HelperInstallStateSnapshot snap;
    snap.valid = true; snap.migrated = true; snap.account_email = "alice@example.com"; snap.auth_generation = 4;
    (void)ctrl.CompleteProfileScanWithHelper(*sid, 4, make_scan_obs("alice@example.com"), snap);
    auto op = ctrl.BeginSwitchOp(zan::SwitchOpKind::kConfirmProfileCombine,
                                 "old@example.com", "alice@example.com", "Profile 1", {}, 4);
    if (!op) { std::cerr << "FAIL: BeginSwitchOp(kConfirmProfileCombine) failed\n"; return false; }
    (void)ctrl.SetFeatureEnabled(false);
    (void)ctrl.SetSyncEnabled(false, 4);
    if (!ctrl.has_in_flight_switch_op() || ctrl.in_flight_switch_op()->op_id != op->op_id) {
      std::cerr << "FAIL: SetFeatureEnabled(false)/SetSyncEnabled(false) must not release in_flight_switch_op_\n";
      return false;
    }
    std::string busy_err;
    if (ctrl.BeginSwitchOp(zan::SwitchOpKind::kProbeAccount, {}, {}, {}, {}, 0, &busy_err).has_value() ||
        busy_err != "switch_op_in_flight") {
      std::cerr << "FAIL: concurrent switch op must be rejected while confirm is in flight\n";
      return false;
    }
    const auto plan = ctrl.FinishSwitchOp(op->op_id, true);
    if (!plan.matched || ctrl.has_in_flight_switch_op() || !ctrl.needs_helper_verification()) {
      std::cerr << "FAIL: FinishSwitchOp must raise refresh barrier and release slot\n";
      return false;
    }
    (void)ctrl.SetFeatureEnabled(true);
    (void)ctrl.SetSyncEnabled(true, 4, {}, "alice@example.com");
    if (!ctrl.ShouldBlockUpload("Default")) {
      std::cerr << "FAIL: upload must stay blocked until post-switch refresh commits\n";
      return false;
    }
    (void)ctrl.BeginHelperRefresh(false);
    (void)ctrl.FinishHelperRefresh(snap);
    if (ctrl.ShouldBlockUpload("Default")) {
      std::cerr << "FAIL: upload must unblock after fresh snapshot commits\n";
      return false;
    }
  }

  // 3. QueueSpaceMove / OnMoveSpaceFinished / retry interleaved with account switch & sign-out.
  constexpr uint64_t kMoveRuns = 500;
  for (uint64_t run = 0; run < kMoveRuns; ++run) {
    zan::InstallSyncControllerCore ctrl;
    int64_t now_ms = 1000;
    int state_changed_count = 0;
    ctrl.SetNowMsFn([&]() { return now_ms; });
    ctrl.SetMoveSpaceStateChangedCallback([&]() { ++state_changed_count; });
    struct DispatchedMove {
      uint64_t move_id = 0, gen = 0;
      std::string email;
      std::shared_ptr<std::atomic<bool>> cancel_flag;
      zan::InstallSyncControllerCore::MoveSpaceDoneCallback cb;
    };
    std::vector<DispatchedMove> dispatched;
    ctrl.SetMoveSpaceHelperFn(
        [&](uint64_t mid, uint64_t gen, const std::string&, const zan::SyncMoveSpaceArgs&,
            const std::string& email, std::shared_ptr<std::atomic<bool>> cancel,
            zan::InstallSyncControllerCore::MoveSpaceDoneCallback cb) {
          dispatched.push_back({mid, gen, email, std::move(cancel), std::move(cb)});
        });
    (void)ctrl.HydrateFromGlobal(make_healthy_cfg("alice@example.com", 4), true);
    const auto sid = ctrl.BeginProfileScan({"Default", "Profile 1"});
    zan::HelperInstallStateSnapshot snap;
    snap.valid = true; snap.migrated = true; snap.account_email = "alice@example.com"; snap.auth_generation = 4;
    (void)ctrl.CompleteProfileScanWithHelper(*sid, 4, make_scan_obs("alice@example.com"), snap);

    if (!ctrl.QueueSpaceMove("sp-1", "Default", "Profile 1", now_ms) || dispatched.size() != 1) {
      std::cerr << "FAIL: initial QueueSpaceMove failed\n";
      return false;
    }
    // Optional transient retry before switch/sign-out.
    if (run % 3 == 0) {
      auto first = std::move(dispatched.back());
      dispatched.pop_back();
      first.cb(false, "transient_net", 0);
      now_ms += 10000;
      if (!ctrl.PumpSpaceMoves(now_ms) || dispatched.size() != 1) {
        std::cerr << "FAIL: space move retry did not re-dispatch\n";
        return false;
      }
    }
    auto in_flight_alice = std::move(dispatched.back());
    dispatched.pop_back();

    // Interleave with either account switch or sign-out while Alice's move is in flight.
    const bool do_switch = (run % 2 == 0);
    if (do_switch) {
      auto sop = ctrl.BeginSwitchOp(zan::SwitchOpKind::kConfirmAccountSwitch,
                                    "alice@example.com", "bob@example.com", "Default", {}, 4);
      if (!sop) { std::cerr << "FAIL: BeginSwitchOp during move failed\n"; return false; }
      if (!in_flight_alice.cancel_flag->load(std::memory_order_acquire)) {
        std::cerr << "FAIL: BeginSwitchOp(confirm) must cancel in-flight old-gen move\n";
        return false;
      }
      // Late old-gen move finishes while switch op is still in flight -> must NOT unlock gate!
      if (run % 4 == 0) {
        in_flight_alice.cb(true, {}, 5000);
        if (!ctrl.has_in_flight_switch_op() || !ctrl.ShouldBlockUpload("Default")) {
          std::cerr << "FAIL: late OnMoveSpaceFinished unlocked switch gate\n";
          return false;
        }
      }
      const auto plan = ctrl.FinishSwitchOp(sop->op_id, true);
      if (!plan.matched) { std::cerr << "FAIL: FinishSwitchOp mismatch\n"; return false; }
      zan::HelperInstallStateSnapshot bob_snap;
      bob_snap.valid = true; bob_snap.migrated = true;
      bob_snap.account_email = "bob@example.com"; bob_snap.auth_generation = 5;
      (void)ctrl.BeginHelperRefresh(false);
      (void)ctrl.FinishHelperRefresh(bob_snap);

      // If old-gen Alice move is STILL draining after Bob's snapshot landed, upload & new moves MUST stay blocked!
      if (run % 4 != 0) {
        if (!ctrl.ShouldBlockUpload("Default") || ctrl.PumpSpaceMoves(now_ms)) {
          std::cerr << "FAIL: draining cancelled move must block upload and new moves\n";
          return false;
        }
        const int before_notify = state_changed_count;
        in_flight_alice.cb(true, {}, 5000);
        if (state_changed_count <= before_notify) {
          std::cerr << "FAIL: clearing last draining cancelled move must fire on_space_move_state_changed_\n";
          return false;
        }
      }
      if (!dispatched.empty()) {
        std::cerr << "FAIL: old-gen Alice move was forwarded across account switch to Bob\n";
        return false;
      }
      if (ctrl.ShouldBlockUpload("Default") || ctrl.config().account_email != "bob@example.com") {
        std::cerr << "FAIL: Bob upload must unblock after draining move + fresh snapshot\n";
        return false;
      }
    } else {
      (void)ctrl.SignOutBrowserWide();
      if (!in_flight_alice.cancel_flag->load(std::memory_order_acquire)) {
        std::cerr << "FAIL: SignOut must cancel in-flight move\n";
        return false;
      }
      in_flight_alice.cb(true, {}, 5000);
      if (!dispatched.empty() || !ctrl.ShouldBlockUpload("Default")) {
        std::cerr << "FAIL: late move callback after SignOut must not forward or unblock\n";
        return false;
      }
    }
  }

  // 4. Signed-out A (signed_out=true) -> staged login B -> view preserved -> confirm B -> enabled=true & upload unblocked.
  {
    zan::InstallSyncConfig cfg = make_healthy_cfg("alice@example.com", 4);
    cfg.account_email.clear();
    cfg.enabled = false;
    cfg.explicitly_disabled = true;
    zan::InstallSyncControllerCore ctrl;
    (void)ctrl.HydrateFromGlobal(cfg, true);
    const auto sid = ctrl.BeginProfileScan({"Default", "Profile 1"});
    zan::HelperInstallStateSnapshot staged_snap;
    staged_snap.valid = true;
    staged_snap.migrated = true;
    staged_snap.signed_out = true;
    staged_snap.auth_generation = 4;
    staged_snap.has_staged_switch = true;
    staged_snap.staged_from_email = "alice@example.com";
    staged_snap.staged_to_email = "bob@example.com";
    staged_snap.staged_expected_generation = 4;
    (void)ctrl.CompleteProfileScanWithHelper(*sid, 4, make_scan_obs("alice@example.com"), staged_snap);
    if (zan::ResolvePendingSwitchViewAction(
            ctrl.config().feature_enabled, ctrl.config().enabled, ctrl.config().auth_generation,
            ctrl.config().account_email, ctrl.committed_helper_snapshot(), "", "", "", 0) !=
        zan::PendingSwitchViewAction::kShowAccount) {
      std::cerr << "FAIL: signed_out=true with valid same-gen staged_switch must show account view\n";
      return false;
    }
    auto op = ctrl.BeginSwitchOp(zan::SwitchOpKind::kConfirmAccountSwitch,
                                 "alice@example.com", "bob@example.com", "Default", {}, 4);
    if (!op) { std::cerr << "FAIL: BeginSwitchOp(confirm from signed_out) failed\n"; return false; }
    const auto plan = ctrl.FinishSwitchOp(op->op_id, true);
    if (!plan.matched || !plan.should_refresh_now) {
      std::cerr << "FAIL: FinishSwitchOp(confirm from signed_out) unexpected plan\n";
      return false;
    }
    zan::HelperInstallStateSnapshot bob_snap;
    bob_snap.valid = true; bob_snap.migrated = true; bob_snap.signed_out = false;
    bob_snap.account_email = "bob@example.com"; bob_snap.auth_generation = 5;
    bob_snap.paused_foreign_dirs = {"profile-1"};
    (void)ctrl.BeginHelperRefresh(false);
    (void)ctrl.FinishHelperRefresh(bob_snap);
    bool enable_ok = false;
    (void)ctrl.SetSyncEnabled(true, op->auth_generation,
                              [&](bool ok, std::string) { enable_ok = ok; },
                              op->to_email);
    if (!enable_ok || !ctrl.config().enabled ||
        ctrl.config().account_email != "bob@example.com" ||
        ctrl.ShouldBlockUpload("Default") || !ctrl.ShouldBlockUpload("Profile 1")) {
      std::cerr << "FAIL: signed_out -> staged B -> confirm B did not enable & unblock Default\n";
      return false;
    }
  }

  // 5. Reconcile backoff under persistent has_pending_auth_on_disk() for 10 consecutive rounds (no zero-delay hot loop).
  {
    zan::InstallSyncControllerCore ctrl;
    (void)ctrl.HydrateFromGlobal(make_healthy_cfg("alice@example.com", 4), true);
    const auto sid = ctrl.BeginProfileScan({"Default", "Profile 1"});
    zan::HelperInstallStateSnapshot stuck_snap;
    stuck_snap.valid = true; stuck_snap.migrated = true;
    stuck_snap.account_email = "alice@example.com"; stuck_snap.auth_generation = 4;
    stuck_snap.has_pending_auth = true;
    (void)ctrl.CompleteProfileScanWithHelper(*sid, 4, make_scan_obs("alice@example.com"), stuck_snap);
    int64_t prev_delay = 0;
    for (int round = 0; round < 10; ++round) {
      auto op = ctrl.BeginSwitchOp(zan::SwitchOpKind::kReconcile);
      if (!op) { std::cerr << "FAIL: reconcile round " << round << " BeginSwitchOp failed\n"; return false; }
      const auto fplan = ctrl.FinishSwitchOp(op->op_id, true);
      if (!fplan.matched || !fplan.should_refresh_now) {
        std::cerr << "FAIL: reconcile round " << round << " FinishSwitchOp failed\n";
        return false;
      }
      (void)ctrl.BeginHelperRefresh(false);
      const auto rstep = ctrl.FinishHelperRefresh(stuck_snap);
      if (rstep.action != zan::HelperRefreshAction::kScheduleRetry ||
          rstep.retry_delay_ms <= 0 || rstep.retry_delay_ms < prev_delay) {
        std::cerr << "FAIL: persistent pending_auth must schedule non-decreasing backoff (round="
                  << round << ", delay=" << rstep.retry_delay_ms << ", prev=" << prev_delay << ")\n";
        return false;
      }
      prev_delay = rstep.retry_delay_ms;
    }
    if (prev_delay < 15000) {
      std::cerr << "FAIL: backoff did not escalate over 10 rounds: " << prev_delay << "\n";
      return false;
    }
  }

  // 6. P3-1 + P3-2 unified recovery: post-commit failure/timeout, tombstone-clear failure,
  //    reconcile retry returning committed:false, and post-commit confirm-profile-combine failure
  //    must all recover the confirmed profile on the next authoritative helper snapshot while
  //    keeping unconfirmed Profile 1 strictly paused (0 cross-write).
  for (int path = 0; path < 3; ++path) {
    zan::InstallSyncControllerCore ctrl;
    std::deque<std::pair<zan::InstallSyncConfig, zan::InstallSyncControllerCore::PersistDoneCallback>> writes;
    ctrl.SetPersistFn([&](const zan::InstallSyncConfig& cand,
                          zan::InstallSyncControllerCore::PersistDoneCallback done) {
      writes.emplace_back(cand, std::move(done));
    });
    (void)ctrl.HydrateFromGlobal(make_healthy_cfg("alice@example.com", 4), true);
    const auto sid = ctrl.BeginProfileScan({"Default", "Profile 1"});
    zan::HelperInstallStateSnapshot alice_snap;
    alice_snap.valid = true; alice_snap.migrated = true;
    alice_snap.account_email = "alice@example.com"; alice_snap.auth_generation = 4;
    if (path == 2) alice_snap.has_pending_auth = true;
    (void)ctrl.CompleteProfileScanWithHelper(*sid, 4, make_scan_obs("alice@example.com"), alice_snap);
    while (!writes.empty()) { auto d = std::move(writes.front().second); writes.pop_front(); d(true, {}); }

    // Path 0: confirm-account-switch fails/times out after helper committed Bob gen 5.
    // Path 1: confirm-account-switch helper ok, ClearSyncTombstones fails -> FinishSwitchOp(false).
    // Path 2: reconcile first output lost; retry reconcile returns committed:false -> FinishSwitchOp(true, "", "").
    const auto op_kind = (path == 2) ? zan::SwitchOpKind::kReconcile
                                     : zan::SwitchOpKind::kConfirmAccountSwitch;
    auto op = ctrl.BeginSwitchOp(op_kind, "alice@example.com", "bob@example.com", "Default", {}, 4);
    if (!op) { std::cerr << "FAIL: P3 recovery BeginSwitchOp failed (path=" << path << ")\n"; return false; }
    const bool finish_ok = (path == 2);
    const auto plan = ctrl.FinishSwitchOp(op->op_id, finish_ok);
    if (!plan.matched || !plan.should_refresh_now || !ctrl.ShouldBlockUpload("Default")) {
      std::cerr << "FAIL: P3 recovery FinishSwitchOp barrier failed (path=" << path << ")\n";
      return false;
    }

    // Authoritative post-commit snapshot arrives: Bob gen 5, Profile 1 paused, Default unpaused.
    zan::HelperInstallStateSnapshot bob_snap;
    bob_snap.valid = true; bob_snap.migrated = true;
    bob_snap.account_email = "bob@example.com"; bob_snap.auth_generation = 5;
    bob_snap.paused_foreign_dirs = {"profile-1"};
    (void)ctrl.BeginHelperRefresh(false);
    (void)ctrl.FinishHelperRefresh(bob_snap);

    // First inject a persist failure on path 0 to verify transactional rollback (no premature unblock).
    if (path == 0 && !writes.empty()) {
      auto d = std::move(writes.front().second); writes.pop_front(); d(false, "disk_full");
      if (!ctrl.ShouldBlockUpload("Default")) {
        std::cerr << "FAIL: persist failure must not prematurely unblock Default\n";
        return false;
      }
      (void)ctrl.BeginHelperRefresh(false);
      (void)ctrl.FinishHelperRefresh(bob_snap);
    }
    while (!writes.empty()) { auto d = std::move(writes.front().second); writes.pop_front(); d(true, {}); }

    if (ctrl.config().account_email != "bob@example.com" || ctrl.config().auth_generation != 5 ||
        ctrl.ShouldBlockUpload("Default") || !ctrl.ShouldBlockUpload("Profile 1")) {
      std::cerr << "FAIL: P3 recovery path=" << path
                << " did not unblock Default while keeping Profile 1 paused\n";
      return false;
    }
    const auto* def_b = zan::FindProfileBucketBinding(ctrl.config(), "Default");
    const auto* p1_b = zan::FindProfileBucketBinding(ctrl.config(), "Profile 1");
    if (!def_b || def_b->foreign_account_paused || !p1_b || !p1_b->foreign_account_paused) {
      std::cerr << "FAIL: P3 recovery path=" << path << " binding pause flags mismatch\n";
      return false;
    }

    // Now test post-commit confirm-profile-combine failure on Profile 1 (same gen 5, same Bob,
    // helper removed "profile-1" from paused_foreign_dirs before post-commit error).
    if (path == 0) {
      auto cop = ctrl.BeginSwitchOp(zan::SwitchOpKind::kConfirmProfileCombine,
                                    "alice@example.com", "bob@example.com", "Profile 1", {}, 5);
      if (!cop) { std::cerr << "FAIL: confirm-profile-combine BeginSwitchOp failed\n"; return false; }
      (void)ctrl.FinishSwitchOp(cop->op_id, false);
      zan::HelperInstallStateSnapshot combined_snap = bob_snap;
      combined_snap.paused_foreign_dirs.clear();
      (void)ctrl.BeginHelperRefresh(false);
      (void)ctrl.FinishHelperRefresh(combined_snap);
      while (!writes.empty()) { auto d = std::move(writes.front().second); writes.pop_front(); d(true, {}); }
      if (ctrl.ShouldBlockUpload("Profile 1")) {
        std::cerr << "FAIL: post-commit confirm-profile-combine failure did not recover Profile 1\n";
        return false;
      }
    }
  }

  // 6b. Production disk-slug naming ("default" / "profile-1") vs Chromium dir bindings ("Default" / "Profile 1"),
  //     non-primary Profile 1 switch & combine recovery, third-party email fail-closed protection (P2-a),
  //     and mutation-killing regressions (same-gen/same-account pause retention & unbound non-primary isolation).
  {
    auto make_disk_slug_obs = [](const std::string& def_email, const std::string& p1_email) {
      return std::vector<zan::ProfileScanObservation>{
          {"default", def_email, false, false, {}},
          {"profile-1", p1_email, false, false, {}},
      };
    };

    // (a) Non-primary "Profile 1" initiates confirm-account-switch -> post-commit failure/timeout ->
    //     next snapshot has paused_foreign_dirs={"default"} -> Profile 1 recovers, Default stays BLOCKED;
    //     then confirm-profile-combine on Default fails post-commit -> paused_foreign_dirs={} -> Default recovers.
    {
      zan::InstallSyncControllerCore ctrl;
      (void)ctrl.HydrateFromGlobal(make_healthy_cfg("alice@example.com", 4), true);
      const auto sid = ctrl.BeginProfileScan({"Default", "Profile 1"});
      zan::HelperInstallStateSnapshot alice_snap;
      alice_snap.valid = true; alice_snap.migrated = true;
      alice_snap.account_email = "alice@example.com"; alice_snap.auth_generation = 4;
      (void)ctrl.CompleteProfileScanWithHelper(*sid, 4, make_disk_slug_obs("alice@example.com", "alice@example.com"), alice_snap);

      auto op = ctrl.BeginSwitchOp(zan::SwitchOpKind::kConfirmAccountSwitch,
                                   "alice@example.com", "bob@example.com", "Profile 1", {}, 4);
      if (!op) { std::cerr << "FAIL: non-primary switch BeginSwitchOp failed\n"; return false; }
      (void)ctrl.FinishSwitchOp(op->op_id, false);
      zan::HelperInstallStateSnapshot bob_snap;
      bob_snap.valid = true; bob_snap.migrated = true;
      bob_snap.account_email = "bob@example.com"; bob_snap.auth_generation = 5;
      bob_snap.paused_foreign_dirs = {"default"};
      (void)ctrl.BeginHelperRefresh(false);
      (void)ctrl.FinishHelperRefresh(bob_snap);
      const auto* p1_b = zan::FindProfileBucketBinding(ctrl.config(), "Profile 1");
      const auto* def_b = zan::FindProfileBucketBinding(ctrl.config(), "Default");
      if (ctrl.ShouldBlockUpload("Profile 1") || !ctrl.ShouldBlockUpload("Default") ||
          !p1_b || p1_b->foreign_account_paused || !def_b || !def_b->foreign_account_paused) {
        std::cerr << "FAIL: production-slug non-primary Profile 1 confirm-account-switch did not recover\n";
        return false;
      }

      // Now confirm-profile-combine on Profile 1 (starting from paused state under disk slug "profile-1")
      // after switching from Default.
      auto op2 = ctrl.BeginSwitchOp(zan::SwitchOpKind::kConfirmAccountSwitch,
                                    "bob@example.com", "dave@example.com", "Default", {}, 5);
      if (!op2) { std::cerr << "FAIL: second switch BeginSwitchOp failed\n"; return false; }
      (void)ctrl.FinishSwitchOp(op2->op_id, false);
      zan::HelperInstallStateSnapshot dave_snap;
      dave_snap.valid = true; dave_snap.migrated = true;
      dave_snap.account_email = "dave@example.com"; dave_snap.auth_generation = 6;
      dave_snap.paused_foreign_dirs = {"profile-1"};
      (void)ctrl.BeginHelperRefresh(false);
      (void)ctrl.FinishHelperRefresh(dave_snap);
      if (!ctrl.ShouldBlockUpload("Profile 1")) {
        std::cerr << "FAIL: Profile 1 must be paused under Dave gen 6\n";
        return false;
      }
      auto cop = ctrl.BeginSwitchOp(zan::SwitchOpKind::kConfirmProfileCombine,
                                    "bob@example.com", "dave@example.com", "Profile 1", {}, 6);
      if (!cop) { std::cerr << "FAIL: prod-slug confirm-profile-combine BeginSwitchOp failed\n"; return false; }
      (void)ctrl.FinishSwitchOp(cop->op_id, false);
      zan::HelperInstallStateSnapshot dave_combined = dave_snap;
      dave_combined.paused_foreign_dirs.clear();
      (void)ctrl.BeginHelperRefresh(false);
      (void)ctrl.FinishHelperRefresh(dave_combined);
      if (ctrl.ShouldBlockUpload("Profile 1")) {
        std::cerr << "FAIL: prod-slug confirm-profile-combine post-commit failure did not recover Profile 1\n";
        return false;
      }
    }

    // (b) Third-party email protection (P2-a): profile-1 scanned as carol@example.com,
    //     same-account re-login advances alice@example.com g4->g5 with paused_foreign_dirs={} ->
    //     Profile 1 MUST stay strictly BLOCKED (never mis-rewritten to alice@example.com).
    {
      zan::InstallSyncControllerCore ctrl;
      (void)ctrl.HydrateFromGlobal(make_healthy_cfg("alice@example.com", 4), true);
      const auto sid = ctrl.BeginProfileScan({"Default", "Profile 1"});
      zan::HelperInstallStateSnapshot alice_g4;
      alice_g4.valid = true; alice_g4.migrated = true;
      alice_g4.account_email = "alice@example.com"; alice_g4.auth_generation = 4;
      (void)ctrl.CompleteProfileScanWithHelper(
          *sid, 4, make_disk_slug_obs("alice@example.com", "carol@example.com"), alice_g4);
      if (!ctrl.ShouldBlockUpload("Profile 1")) {
        std::cerr << "FAIL: third-party carol@example.com on profile-1 must be blocked at g4\n";
        return false;
      }
      // Mutant-killer 1: same-gen g4, same-account alice, not in paused_foreign_dirs -> must stay BLOCKED.
      (void)ctrl.BeginHelperRefresh(true);
      (void)ctrl.FinishHelperRefresh(alice_g4);
      const auto* p1_same = zan::FindProfileBucketBinding(ctrl.config(), "Profile 1");
      if (!ctrl.ShouldBlockUpload("Profile 1") || !p1_same || !p1_same->foreign_account_paused ||
          p1_same->foreign_account_email != "carol@example.com") {
        std::cerr << "FAIL: same-gen/same-account refresh cleared third-party foreign pause\n";
        return false;
      }
      // P2-a: same-account re-login advances g4->g5 with paused_foreign_dirs={} -> still BLOCKED!
      zan::HelperInstallStateSnapshot alice_g5 = alice_g4;
      alice_g5.auth_generation = 5;
      (void)ctrl.BeginHelperRefresh(true);
      (void)ctrl.FinishHelperRefresh(alice_g5);
      const auto* p1_g5 = zan::FindProfileBucketBinding(ctrl.config(), "Profile 1");
      if (ctrl.ShouldBlockUpload("Default") || !ctrl.ShouldBlockUpload("Profile 1") ||
          !p1_g5 || !p1_g5->foreign_account_paused ||
          p1_g5->foreign_account_email != "carol@example.com") {
        std::cerr << "FAIL: P2-a gen bump g4->g5 mis-released third-party carol@example.com on profile-1\n";
        return false;
      }
    }

    // (c) Mutant-killer 2: unbound non-primary profile "profile-2" scanned as alice@example.com ->
    //     gen bump g4->g5 to bob@example.com with paused_foreign_dirs={} MUST NOT rewrite profile-2's
    //     scan observation because profile-2 is neither bound nor primary_profile_slug.
    {
      zan::InstallSyncControllerCore ctrl;
      (void)ctrl.HydrateFromGlobal(make_healthy_cfg("alice@example.com", 4), true);
      const auto sid = ctrl.BeginProfileScan({"Default", "Profile 1", "Profile 2"});
      zan::HelperInstallStateSnapshot alice_g4;
      alice_g4.valid = true; alice_g4.migrated = true;
      alice_g4.account_email = "alice@example.com"; alice_g4.auth_generation = 4;
      std::vector<zan::ProfileScanObservation> obs = make_disk_slug_obs("alice@example.com", "alice@example.com");
      obs.push_back({"profile-2", "alice@example.com", false, false, {}});
      (void)ctrl.CompleteProfileScanWithHelper(*sid, 4, obs, alice_g4);

      zan::HelperInstallStateSnapshot bob_g5;
      bob_g5.valid = true; bob_g5.migrated = true;
      bob_g5.account_email = "bob@example.com"; bob_g5.auth_generation = 5;
      (void)ctrl.BeginHelperRefresh(true);
      (void)ctrl.FinishHelperRefresh(bob_g5);
      const auto dec = ctrl.ResolveOrAssignBucketForProfile("Profile 2", "p_2222333344445555");
      if (!ctrl.ShouldBlockUpload("Profile 2") ||
          dec.kind != zan::InstallDecisionKind::kPauseForeignAccount) {
        std::cerr << "FAIL: unbound non-primary profile-2 observation was rewritten on gen bump\n";
        return false;
      }
    }
  }

  // 7. Lowered controller glue planners + zero spurious `probe-account` after confirm/cancel.
  {
    zan::InstallSyncConfig cfg = make_healthy_cfg("alice@example.com", 4);
    zan::HelperInstallStateSnapshot stale_staged_snap;
    stale_staged_snap.valid = true; stale_staged_snap.migrated = true;
    stale_staged_snap.account_email = "alice@example.com"; stale_staged_snap.auth_generation = 4;
    stale_staged_snap.has_staged_switch = true;
    stale_staged_snap.staged_from_email = "alice@example.com";
    stale_staged_snap.staged_to_email = "bob@example.com";
    stale_staged_snap.staged_expected_generation = 4;

    // Right after confirm clears view and raises needs_helper_verification (or while write is pending),
    // stale committed snapshot MUST NOT re-show account view or trigger spurious `probe-account`!
    const auto p_verifying = zan::PlanPendingSwitchViewSync(
        cfg, stale_staged_snap, std::nullopt, /*needs_helper_verification=*/true, false, false);
    const auto p_writing = zan::PlanPendingSwitchViewSync(
        cfg, stale_staged_snap, std::nullopt, false, false, /*has_pending_writes=*/true);
    const auto p_inflight = zan::PlanPendingSwitchViewSync(
        cfg, stale_staged_snap, std::nullopt, false, /*has_in_flight_switch_op=*/true, false);
    if (p_verifying.view_changed || p_verifying.should_start_account_probe ||
        p_writing.view_changed || p_writing.should_start_account_probe ||
        p_inflight.view_changed || p_inflight.should_start_account_probe) {
      std::cerr << "FAIL: stale snapshot triggered spurious probe-account while pending\n";
      return false;
    }
    // Once verification & writes are clear, genuine staged switch DOES show view and start probe.
    const auto p_show = zan::PlanPendingSwitchViewSync(
        cfg, stale_staged_snap, std::nullopt, false, false, false);
    if (!p_show.view_changed || !p_show.should_start_account_probe ||
        !p_show.next_view.has_value() || p_show.next_view->kind != "account" ||
        p_show.next_view->to_email != "bob@example.com") {
      std::cerr << "FAIL: fresh staged snapshot must project account view and start probe\n";
      return false;
    }

    // Start & defer planners (confirm/cancel account switch, probe/cancel/confirm profile combine).
    zan::InFlightSwitchOp probe_acc_op;
    probe_acc_op.op_id = 1; probe_acc_op.kind = zan::SwitchOpKind::kProbeAccount;
    probe_acc_op.from_email = "alice@example.com"; probe_acc_op.to_email = "bob@example.com";
    const auto c_defer = zan::PlanCancelAccountSwitchStart(cfg, probe_acc_op, false);
    const auto c_busy = zan::PlanCancelAccountSwitchStart(cfg, probe_acc_op, true);
    const auto a_defer = zan::PlanConfirmAccountSwitchStart(
        cfg, p_show.next_view, probe_acc_op, false, "Default", true, "alice@example.com", "bob@example.com");
    const auto a_bad = zan::PlanConfirmAccountSwitchStart(
        cfg, p_show.next_view, std::nullopt, false, "Default", false, "alice@example.com", "bob@example.com");
    if (c_defer.kind != zan::SwitchActionPlanKind::kDeferAfterCancelProbe || !c_defer.cancel_in_flight_probe ||
        c_busy.kind != zan::SwitchActionPlanKind::kReject || c_busy.error != "switch_action_busy" ||
        a_defer.kind != zan::SwitchActionPlanKind::kDeferAfterCancelProbe ||
        a_bad.kind != zan::SwitchActionPlanKind::kReject || a_bad.error != "confirm_account_switch_mismatch") {
      std::cerr << "FAIL: account switch start/defer planner mismatch\n";
      return false;
    }

    cfg.bucket_bindings[1].foreign_account_paused = true;
    cfg.bucket_bindings[1].foreign_account_email = "carol@example.com";
    const auto pp_blocked = zan::PlanProbeProfileCombineStart(cfg, p_show.next_view, "Profile 1", "Work");
    const auto pp_ok = zan::PlanProbeProfileCombineStart(cfg, std::nullopt, "Profile 1", "Work");
    {
      zan::InstallSyncConfig cfg_feature_off = cfg;
      cfg_feature_off.feature_enabled = false;
      cfg_feature_off.enabled = true;
      const auto pp_feat_off = zan::PlanProbeProfileCombineStart(
          cfg_feature_off, std::nullopt, "Profile 1", "Work");
      if (pp_feat_off.kind != zan::SwitchActionPlanKind::kReject ||
          pp_feat_off.error != "sync_not_enabled") {
        std::cerr << "FAIL: PlanProbeProfileCombineStart must reject with sync_not_enabled when feature_enabled=false\n";
        return false;
      }
      const auto cp_feat_off = zan::PlanConfirmProfileCombineStart(
          cfg_feature_off, pp_ok.next_view, std::nullopt, false, "Profile 1", true, "alice@example.com");
      if (cp_feat_off.kind != zan::SwitchActionPlanKind::kReject ||
          cp_feat_off.error != "sync_not_enabled") {
        std::cerr << "FAIL: PlanConfirmProfileCombineStart must reject with sync_not_enabled when feature_enabled=false\n";
        return false;
      }
      zan::InstallSyncConfig cfg_sync_off = cfg;
      cfg_sync_off.feature_enabled = true;
      cfg_sync_off.enabled = false;
      const auto cp_sync_off = zan::PlanConfirmProfileCombineStart(
          cfg_sync_off, pp_ok.next_view, std::nullopt, false, "Profile 1", true, "alice@example.com");
      if (cp_sync_off.kind != zan::SwitchActionPlanKind::kReject ||
          cp_sync_off.error != "sync_not_enabled") {
        std::cerr << "FAIL: PlanConfirmProfileCombineStart must reject with sync_not_enabled when enabled=false\n";
        return false;
      }

      // PlanConfirmAccountSwitchStart: reject when feature_enabled=false,
      // but MUST still allow when feature_enabled=true && enabled=false (signed-out staged switch).
      const auto a_feat_off = zan::PlanConfirmAccountSwitchStart(
          cfg_feature_off, p_show.next_view, std::nullopt, false, "Default", true,
          "alice@example.com", "bob@example.com");
      if (a_feat_off.kind != zan::SwitchActionPlanKind::kReject ||
          a_feat_off.error != "sync_not_enabled") {
        std::cerr << "FAIL: PlanConfirmAccountSwitchStart must reject with sync_not_enabled when feature_enabled=false\n";
        return false;
      }
      const auto a_sync_off = zan::PlanConfirmAccountSwitchStart(
          cfg_sync_off, p_show.next_view, std::nullopt, false, "Default", true,
          "alice@example.com", "bob@example.com");
      if (a_sync_off.kind != zan::SwitchActionPlanKind::kStartOp) {
        std::cerr << "FAIL: PlanConfirmAccountSwitchStart must allow feature_enabled=true && enabled=false\n";
        return false;
      }

      // feature_enabled=false must clear pending switch view even while verification/switch op is in flight.
      const auto p_clear_off = zan::PlanPendingSwitchViewSync(
          cfg_feature_off, stale_staged_snap, p_show.next_view,
          /*needs_helper_verification=*/true, /*has_in_flight_switch_op=*/true,
          /*has_pending_writes=*/false);
      if (!p_clear_off.view_changed || p_clear_off.next_view.has_value()) {
        std::cerr << "FAIL: PlanPendingSwitchViewSync must clear view immediately when feature_enabled=false\n";
        return false;
      }

      // BeginSwitchOp must reject active probes/confirms when feature_enabled=false,
      // while allowing kCancelAccountSwitch and kReconcile.
      zan::InstallSyncControllerCore ctrl_off;
      (void)ctrl_off.HydrateFromGlobal(cfg_feature_off, true);
      std::string err_probe, err_conf, err_cancel, err_rec;
      const auto op_probe_rej = ctrl_off.BeginSwitchOp(
          zan::SwitchOpKind::kProbeAccount, "alice@example.com", "bob@example.com",
          "Default", {}, 4, &err_probe);
      const auto op_conf_rej = ctrl_off.BeginSwitchOp(
          zan::SwitchOpKind::kConfirmAccountSwitch, "alice@example.com", "bob@example.com",
          "Default", {}, 4, &err_conf);
      if (op_probe_rej.has_value() || err_probe != "sync_not_enabled" ||
          op_conf_rej.has_value() || err_conf != "sync_not_enabled") {
        std::cerr << "FAIL: BeginSwitchOp must reject kProbeAccount/kConfirmAccountSwitch when feature_enabled=false\n";
        return false;
      }
      const auto op_cancel_ok = ctrl_off.BeginSwitchOp(
          zan::SwitchOpKind::kCancelAccountSwitch, {}, {}, "Default", {}, 0, &err_cancel);
      if (!op_cancel_ok.has_value()) {
        std::cerr << "FAIL: BeginSwitchOp must allow kCancelAccountSwitch when feature_enabled=false\n";
        return false;
      }
      (void)ctrl_off.FinishSwitchOp(op_cancel_ok->op_id, true);
      const auto op_rec_ok = ctrl_off.BeginSwitchOp(
          zan::SwitchOpKind::kReconcile, {}, {}, "Default", {}, 0, &err_rec);
      if (!op_rec_ok.has_value()) {
        std::cerr << "FAIL: BeginSwitchOp must allow kReconcile when feature_enabled=false\n";
        return false;
      }
      (void)ctrl_off.FinishSwitchOp(op_rec_ok->op_id, true);

      // SetFeatureEnabled(false) cancels in-flight kProbeAccount, but MUST NOT cancel in-flight kConfirmAccountSwitch.
      zan::InstallSyncControllerCore ctrl_probe;
      (void)ctrl_probe.HydrateFromGlobal(cfg, true);
      const auto live_probe = ctrl_probe.BeginSwitchOp(
          zan::SwitchOpKind::kProbeAccount, "alice@example.com", "bob@example.com", "Default", {}, 4);
      if (!live_probe || !live_probe->cancel_flag) {
        std::cerr << "FAIL: BeginSwitchOp kProbeAccount failed\n";
        return false;
      }
      (void)ctrl_probe.SetFeatureEnabled(false);
      if (!live_probe->cancel_flag->load(std::memory_order_acquire)) {
        std::cerr << "FAIL: SetFeatureEnabled(false) must cancel in-flight kProbeAccount\n";
        return false;
      }

      zan::InstallSyncControllerCore ctrl_confirm;
      (void)ctrl_confirm.HydrateFromGlobal(cfg, true);
      const auto live_confirm = ctrl_confirm.BeginSwitchOp(
          zan::SwitchOpKind::kConfirmAccountSwitch, "alice@example.com", "bob@example.com", "Default", {}, 4);
      if (!live_confirm || !live_confirm->cancel_flag) {
        std::cerr << "FAIL: BeginSwitchOp kConfirmAccountSwitch failed\n";
        return false;
      }
      (void)ctrl_confirm.SetFeatureEnabled(false);
      if (live_confirm->cancel_flag->load(std::memory_order_acquire)) {
        std::cerr << "FAIL: SetFeatureEnabled(false) must NOT cancel in-flight kConfirmAccountSwitch\n";
        return false;
      }
    }
    zan::InFlightSwitchOp probe_prof_op;
    probe_prof_op.op_id = 2; probe_prof_op.kind = zan::SwitchOpKind::kProbeProfile;
    probe_prof_op.profile_dir = "Profile 1";
    const auto cp_defer = zan::PlanConfirmProfileCombineStart(
        cfg, pp_ok.next_view, probe_prof_op, false, "Profile 1", true, "alice@example.com");
    const auto cp_cancel = zan::PlanCancelProfileCombine(pp_ok.next_view, probe_prof_op, "Profile 1");
    zan::InFlightSwitchOp confirm_prof_op;
    confirm_prof_op.op_id = 3; confirm_prof_op.kind = zan::SwitchOpKind::kConfirmProfileCombine;
    const auto cp_cancel_rej = zan::PlanCancelProfileCombine(pp_ok.next_view, confirm_prof_op, "Profile 1");
    if (pp_blocked.error != "account_switch_pending" ||
        pp_ok.kind != zan::SwitchActionPlanKind::kStartOp || !pp_ok.update_view ||
        cp_defer.kind != zan::SwitchActionPlanKind::kDeferAfterCancelProbe ||
        cp_cancel.kind != zan::SwitchActionPlanKind::kCompleteNow || !cp_cancel.cancel_in_flight_probe ||
        !cp_cancel.update_view || cp_cancel.next_view.has_value() ||
        cp_cancel_rej.kind != zan::SwitchActionPlanKind::kReject || cp_cancel_rej.error != "confirm_in_flight") {
      std::cerr << "FAIL: profile combine start/cancel planner mismatch\n";
      return false;
    }

    // Outcome planners: reconcile dedicated fields, confirm tombstone gating, probe view updates.
    zan::InFlightSwitchOp rec_op; rec_op.op_id = 4; rec_op.kind = zan::SwitchOpKind::kReconcile;
    zan::SyncStatusInfo rec_st;
    rec_st.state = "ok"; rec_st.reconcile_committed = true;
    rec_st.reconcile_confirm_profile = "default"; rec_st.reconcile_account_email = "bob@example.com";
    const auto rec_out = zan::PlanSwitchHelperOpOutcome(rec_op, rec_st, std::nullopt, true);
    if (!rec_out.finish_op_ok || rec_out.reconcile_confirmed_slug != "default" ||
        rec_out.reconcile_confirmed_email != "bob@example.com") {
      std::cerr << "FAIL: reconcile outcome planner did not read dedicated fields\n";
      return false;
    }
    zan::InFlightSwitchOp conf_op; conf_op.op_id = 5; conf_op.kind = zan::SwitchOpKind::kConfirmAccountSwitch;
    zan::SyncStatusInfo conf_ok; conf_ok.state = "ok";
    const auto conf_need_tomb = zan::PlanSwitchHelperOpOutcome(conf_op, conf_ok, p_show.next_view, true);
    const auto conf_no_store = zan::PlanSwitchHelperOpOutcome(conf_op, conf_ok, p_show.next_view, false);
    const auto tomb_fail = zan::PlanConfirmTombstonesOutcome(conf_op, false, "", true);
    const auto tomb_enable = zan::PlanConfirmTombstonesOutcome(conf_op, true, "", false);
    if (!conf_need_tomb.need_clear_tombstones || conf_no_store.need_clear_tombstones ||
        conf_no_store.rpc_error != "tombstone_clear_failed" ||
        tomb_fail.finish_op_ok || tomb_fail.rpc_error != "tombstone_clear_failed" ||
        !tomb_enable.finish_op_ok || !tomb_enable.clear_view || !tomb_enable.enable_sync_after) {
      std::cerr << "FAIL: confirm/tombstone outcome planner mismatch\n";
      return false;
    }
  }

  *out_reconcile_runs = kReconcileRuns;
  *out_move_runs = kMoveRuns;
  return true;
}

}  // namespace

int main() {
  const auto t0 = std::chrono::steady_clock::now();

  uint64_t random_steps = 0;
  uint64_t random_liveness = 0;
  if (!RunRandomFuzzer(&random_steps, &random_liveness)) {
    return EXIT_FAILURE;
  }

  uint64_t bfs_states = 0;
  uint64_t bfs_transitions = 0;
  uint64_t bfs_liveness = 0;
  if (!RunBoundedBfs(&bfs_states, &bfs_transitions, &bfs_liveness)) {
    return EXIT_FAILURE;
  }

  uint64_t scan_fuzz_runs = 0;
  uint64_t scan_fuzz_stuck = 0;
  if (!RunStartupScanFailureInjectionFuzz(&scan_fuzz_runs, &scan_fuzz_stuck)) {
    return EXIT_FAILURE;
  }

  uint64_t reconcile_runs = 0;
  uint64_t move_runs = 0;
  if (!RunMinimalSwitchGateAndSpaceMoveAdversarialSuite(&reconcile_runs, &move_runs)) {
    return EXIT_FAILURE;
  }

  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - t0)
                      .count();
  std::cout << "zan_sync_install_controller_prop_test: ALL PASSED "
            << "(random_steps=" << random_steps
            << ", random_liveness_checks=" << random_liveness
            << ", bfs_states=" << bfs_states
            << ", bfs_transitions=" << bfs_transitions
            << ", bfs_liveness_checks=" << bfs_liveness
            << ", scan_fail_fuzz_runs=" << scan_fuzz_runs
            << ", scan_fail_fuzz_stuck=" << scan_fuzz_stuck
            << ", reconcile_liveness_runs=" << reconcile_runs
            << ", space_move_interleave_runs=" << move_runs
            << ", violations=0, elapsed_ms=" << ms << ")\n";
  return EXIT_SUCCESS;
}
