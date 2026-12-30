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
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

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
  std::deque<OracleIntent> queue;
  std::vector<zan::ProfileScanObservation> committed_scan_obs;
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

  bool WouldApplyHelperMutate(const OracleIntent& entry,
                              const zan::InstallSyncConfig& committed) const {
    if (!entry.snap.valid || entry.snap.auth_generation < committed.auth_generation) {
      return false;
    }
    zan::InstallSyncConfig cand = committed;
    const bool a = zan::ApplyHelperInstallState(cand, entry.snap);
    bool b = false;
    if (!cand.account_email.empty()) {
      for (const auto& obs : committed_scan_obs) {
        const std::string oe = zan::ValidateExpectedSyncEmail(obs.account_email);
        if (oe.empty() || zan::SyncEmailsEqualIgnoreCase(oe, cand.account_email)) {
          continue;
        }
        for (auto& binding : cand.bucket_bindings) {
          if (binding.local_profile_dir == obs.local_profile_dir) {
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
    if (will_rerun) started_epoch = required_epoch;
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
    if (ok) {
      cfg_gen = (std::max)(cfg_gen, cand.auth_generation);
      high_water_gen = (std::max)(high_water_gen, cfg_gen);
      if (finished.kind == OracleIntentKind::kApplyHelper &&
          finished.verify_epoch > verified_epoch) {
        verified_epoch = finished.verify_epoch;
      } else if (finished.kind == OracleIntentKind::kScanComplete) {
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

  std::string QueueSignature() const {
    std::ostringstream os;
    auto encode = [&](const OracleIntent& e) {
      os << static_cast<int>(e.kind) << ':' << e.target_gen << ':'
         << e.verify_epoch << ':' << e.bool_arg << ':' << e.dir << ':'
         << e.arg << ':' << e.snap.valid << ':' << e.snap.signed_out << ':'
         << e.snap.account_email << ':' << e.snap.paused_foreign_dirs.size();
    };
    if (has_in_flight_write) {
      os << "F[";
      encode(in_flight_write);
      os << ']';
    }
    os << "Q" << queue.size() << '[';
    for (const auto& e : queue) {
      encode(e);
      os << ',';
    }
    os << ']';
    return os.str();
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

  std::vector<std::string> trace;
  std::vector<Violation> violations;

  explicit Harness(PersistMode mode) : persist_mode(mode) { BindCallbacks(); }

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

  void BeginStep(std::string label) {
    retry_emits_in_step = 0;
    if (trace.size() > 64) {
      trace.erase(trace.begin());
    }
    trace.push_back(std::move(label));
  }

  // Event wrappers mirroring ZanSyncInstallController.
  void EvHydrate(const zan::InstallSyncConfig& cfg, bool readable) {
    BeginStep("Hydrate(readable=" + std::string(readable ? "1" : "0") +
              ",gen=" + std::to_string(cfg.auth_generation) + ")");
    const uint64_t drain_before = drain_notify_count;
    oracle.OnHydrate(cfg, readable);
    (void)ctrl.HydrateFromGlobal(cfg, readable);
    CheckInvariantsAfterStep(drain_before);
  }

  void EvBeginScan(const std::vector<std::string>& dirs) {
    BeginStep("BeginScan(n=" + std::to_string(dirs.size()) + ")");
    const uint64_t drain_before = drain_notify_count;
    const auto sid = ctrl.BeginProfileScan(dirs);
    if (sid.has_value()) last_scan_id = *sid;
    CheckInvariantsAfterStep(drain_before);
  }

  void EvCancelScan(uint64_t scan_id) {
    BeginStep("CancelScan(id=" + std::to_string(scan_id) + ")");
    const uint64_t drain_before = drain_notify_count;
    ctrl.CancelProfileScan(scan_id);
    CheckInvariantsAfterStep(drain_before);
  }

  void EvReportScanObservation(uint64_t scan_id, uint64_t gen,
                               const zan::ProfileScanObservation& obs) {
    BeginStep("ReportScanObservation(id=" + std::to_string(scan_id) + ",gen=" +
              std::to_string(gen) + ",dir=" + obs.local_profile_dir + ")");
    const uint64_t drain_before = drain_notify_count;
    const uint64_t iid = oracle.next_intent_id++;
    const bool had_inflight = oracle.has_in_flight_write;
    current_sync_call_id = iid;
    current_sync_done_fired = false;
    OracleIntent oi;
    oi.id = iid;
    oi.kind = OracleIntentKind::kScanComplete;
    oi.target_gen = gen;
    oracle.queue.push_back(oi);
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
    BeginStep("CompleteScanWithHelper(id=" + std::to_string(scan_id) +
              ",gen=" + std::to_string(gen) + ",obs=" +
              std::to_string(obs.size()) + ",snap_valid=" +
              std::string(snap.valid ? "1" : "0") + ",snap_gen=" +
              std::to_string(snap.auth_generation) + ")");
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
    oracle.queue.push_back(oi);

    const uint64_t persist_before = persist_call_count;
    const zan::InstallSyncConfig cfg_before_scan = ctrl.config();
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
    if (current_sync_done_fired && current_sync_done_ok &&
        (cfg_before_scan.migrated || cfg_before_scan.explicitly_disabled)) {
      const auto& after = ctrl.config();
      const bool disabled_violated =
          cfg_before_scan.explicitly_disabled &&
          (!after.explicitly_disabled ||
           after.feature_enabled != cfg_before_scan.feature_enabled ||
           after.enabled != cfg_before_scan.enabled);
      if (disabled_violated ||
          after.feature_enabled != cfg_before_scan.feature_enabled ||
          after.tabs != cfg_before_scan.tabs ||
          after.history != cfg_before_scan.history ||
          after.spaces != cfg_before_scan.spaces ||
          after.bookmarks != cfg_before_scan.bookmarks ||
          after.extensions != cfg_before_scan.extensions ||
          (!snap.valid && after.enabled != cfg_before_scan.enabled)) {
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
    BeginStep("BeginHelperRefresh(force=" + std::string(force ? "1" : "0") +
              ")");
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
    BeginStep("FinishHelperRefresh(" + std::string(tag) + ",valid=" +
              std::string(snap.valid ? "1" : "0") + ",gen=" +
              std::to_string(snap.auth_generation) + ",out=" +
              std::string(snap.signed_out ? "1" : "0") + ")");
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
    BeginStep("ResolveOrAssignBucket(" + std::string(profile) + "," +
              std::string(obs_email) + ")");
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
      oracle.queue.push_back(oi);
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
    BeginStep("ConfirmForeignAccount(" + std::string(profile) + ",gen=" +
              std::to_string(gen) + ")");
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
    oracle.queue.push_back(oi);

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
    BeginStep("CancelForeignAccount(" + std::string(profile) + ")");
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
    BeginStep(min_target_gen.has_value()
                  ? "SignOutBrowserWide(min=" +
                        std::to_string(*min_target_gen) + ")"
                  : "SignOutBrowserWide()");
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
    oracle.queue.push_back(oi);

    (void)ctrl.SignOutBrowserWide(
        [this, iid](bool ok, std::string) {
          oracle.OnNonHelperSettledById(iid, ok, ctrl.config());
        },
        min_target_gen);
    oracle.FlushRemainingInlineHelpers(ctrl.config());
    CheckInvariantsAfterStep(drain_before);
  }

  void EvUnlinkRemoteDeletedBucket(std::string_view bucket, uint64_t gen) {
    BeginStep("UnlinkRemoteDeletedBucket(" + std::string(bucket) + ",gen=" +
              std::to_string(gen) + ")");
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
    oracle.queue.push_back(oi);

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
    BeginStep("SetFeatureEnabled(" + std::string(enabled ? "1" : "0") + ")");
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
    oracle.queue.push_back(oi);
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
    BeginStep("SetScope(" + std::string(scope) + "," +
              std::string(enabled ? "1" : "0") + ")");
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
    oracle.queue.push_back(oi);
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
    BeginStep("SetSyncEnabled(" + std::string(enabled ? "1" : "0") + ",gen=" +
              std::to_string(expected_gen) + ")");
    const uint64_t drain_before = drain_notify_count;
    const bool was_hydrated = ctrl.hydrated();
    const uint64_t eff_before = oracle.EffectiveGen();
    const auto cfg_before = ctrl.config();
    const auto committed_snap_before = ctrl.committed_helper_snapshot();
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
        !cfg_before.account_email.empty();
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
    oracle.queue.push_back(oi);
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
    BeginStep("CompleteInFlightWrite(ok=" + std::string(ok ? "1" : "0") + ")");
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
    const zan::InstallSyncConfig cfg_before_write = ctrl.config();
    InFlightWrite cur = std::move(pending_writes.front());
    pending_writes.pop_front();
    oracle.OnPersistCompleted(ok, cur.candidate);
    if (cur.done) cur.done(ok, ok ? std::string() : std::string("disk_full"));
    if (ok && was_set_sync_enabled_true && ctrl.config().enabled &&
        ctrl.config().account_email.empty()) {
      RecordViolation("I7", "SetSyncEnabled(true) commit produced enabled=true "
                            "with empty account_email");
    }
    if (ok && was_scan_commit &&
        (cfg_before_write.migrated || cfg_before_write.explicitly_disabled)) {
      const auto& after = ctrl.config();
      const bool disabled_violated =
          cfg_before_write.explicitly_disabled &&
          (!after.explicitly_disabled ||
           after.feature_enabled != cfg_before_write.feature_enabled ||
           after.enabled != cfg_before_write.enabled);
      if (disabled_violated ||
          after.feature_enabled != cfg_before_write.feature_enabled ||
          after.tabs != cfg_before_write.tabs ||
          after.history != cfg_before_write.history ||
          after.spaces != cfg_before_write.spaces ||
          after.bookmarks != cfg_before_write.bookmarks ||
          after.extensions != cfg_before_write.extensions ||
          (!scan_had_helper && after.enabled != cfg_before_write.enabled)) {
        RecordViolation("I8", "scan commit overwrote prefs despite "
                              "migrated||explicitly_disabled");
      }
    }
    oracle.FlushRemainingInlineHelpers(ctrl.config());
    CheckInvariantsAfterStep(drain_before);
  }

  void EvFireRetryTimer() {
    BeginStep("FireRetryTimer()");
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

    // I1: Uncommitted high-water generation (driven by independent oracle!)
    //     blocks upload, binding (including unbound Profile 2), and confirm.
    if (oracle.HasUncommittedHighWater()) {
      for (const auto p : kProfiles) {
        for (const auto e : kEmails) {
          if (!ctrl.ShouldBlockUpload(p, e)) {
            RecordViolation("I1", "ShouldBlockUpload=false while "
                                  "oracle.HasUncommittedHighWater()==true");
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
        RecordViolation("I1", "ResolveOrAssignBucket probe violated I1 gate");
      }
      const auto probe_confirm =
          ctrl.ConfirmForeignAccount("Profile 1", eff_gen);
      if (probe_confirm.kind !=
              zan::InstallDecisionKind::kRejectStaleGeneration ||
          ctrl.pending_write_count() != q_cnt || ctrl.write_in_flight() != wif) {
        RecordViolation("I1", "ConfirmForeignAccount probe not rejected under I1");
      }
    }

    // I2: Unverified forced refresh (driven by independent oracle!)
    //     blocks upload, binding (including unbound Profile 2), confirm, and wakeup.
    if (oracle.NeedsVerification()) {
      if (drain_notify_count != drain_before) {
        RecordViolation("I2", "on_queue_drained_ fired during step while "
                              "oracle.NeedsVerification()==true");
      }
      for (const auto p : kProfiles) {
        for (const auto e : kEmails) {
          if (!ctrl.ShouldBlockUpload(p, e)) {
            RecordViolation("I2", "ShouldBlockUpload=false while "
                                  "oracle.NeedsVerification()==true");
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
        RecordViolation("I2", "ResolveOrAssignBucket probe violated I2 gate");
      }
      const auto probe_confirm =
          ctrl.ConfirmForeignAccount("Profile 1", eff_gen);
      if (probe_confirm.kind !=
              zan::InstallDecisionKind::kRejectStaleGeneration ||
          ctrl.pending_write_count() != q_cnt || ctrl.write_in_flight() != wif) {
        RecordViolation("I2", "ConfirmForeignAccount probe not rejected under I2");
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
            eff.enabled != (cfg.feature_enabled && cfg.enabled)) {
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
      Harness h(reg.mode);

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

struct BfsNode {
  std::vector<BfsAction> path;
};

void SetupCriticalRoot(Harness& h, int root_variant) {
  zan::InstallSyncConfig init;
  init.feature_enabled = true;
  init.enabled = true;
  init.account_email = "alice@example.com";
  init.auth_generation = 5;
  init.primary_profile_slug = "default";
  init.bucket_bindings.push_back(
      {"Profile 1", "p_1111222233334444", "", false, true, false, false});
  h.EvHydrate(init, true);
  h.EvBeginScan({"Default", "Profile 1"});
  h.EvCompleteScanWithHelper(
      h.last_scan_id, 5,
      {zan::ProfileScanObservation{"Default", "alice@example.com", false},
       zan::ProfileScanObservation{"Profile 1", "alice@example.com", false}},
      {});

  if (root_variant == 0) {
    // Variant 0: gen6 unpause write already in flight (from normal refresh).
    h.EvBeginHelperRefresh(false);
    zan::HelperInstallStateSnapshot gen6;
    gen6.valid = true;
    gen6.auth_generation = 6;
    gen6.account_email = "alice@example.com";
    gen6.primary_root_slug = "default";
    h.EvFinishHelperRefresh(gen6, "root_gen6");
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
    zan::HelperInstallStateSnapshot gen6;
    gen6.valid = true;
    gen6.auth_generation = 6;
    gen6.account_email = "alice@example.com";
    gen6.primary_root_slug = "default";
    h.EvFinishHelperRefresh(gen6, "root_gen6");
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
  std::ostringstream os;
  const auto& c = h.ctrl.config();
  const unsigned scope_mask =
      (c.tabs ? 1u : 0u) | (c.history ? 2u : 0u) | (c.spaces ? 4u : 0u) |
      (c.bookmarks ? 8u : 0u) | (c.extensions ? 16u : 0u);
  os << h.ctrl.hydrated() << '|' << static_cast<int>(h.ctrl.scan_state()) << '|'
     << h.ctrl.active_scan_observation_count() << '|'
     << h.ctrl.expected_scan_slug_count() << '|'
     << h.last_scan_id << '|' << h.prev_migrated << '|'
     << h.locked_primary_slug << '|' << c.auth_generation << '|'
     << h.oracle.high_water_gen << '|' << h.oracle.EffectiveGen() << '|'
     << c.migrated << '|' << c.feature_enabled << '|' << c.enabled << '|'
     << c.explicitly_disabled << '|' << c.has_explicit_scopes << '|'
     << scope_mask << '|' << c.account_email << '|' << c.last_synced_email
     << '|' << c.device_id << '|' << c.primary_profile_slug << '|'
     << h.oracle.started_epoch << '|' << h.oracle.required_epoch << '|'
     << h.oracle.verified_epoch << '|' << h.ctrl.helper_refresh_in_flight()
     << '|' << h.ctrl.helper_refresh_rerun_needed() << '|'
     << h.retry_timer_armed << '|' << h.in_failure_backoff_streak << '|'
     << h.last_retry_delay_ms << '|' << h.oracle.QueueSignature() << '|'
     << c.bucket_bindings.size();
  for (const auto& b : c.bucket_bindings) {
    os << ';' << b.local_profile_dir << ':' << b.bucket_id << ':'
       << b.is_primary << ':' << b.foreign_account_email << ':'
       << b.foreign_account_paused << ':' << b.legacy_root_conflict_paused
       << ':' << b.unlinked_remote_delete;
  }
  const auto& hs = h.ctrl.committed_helper_snapshot();
  os << "|H" << hs.valid << ':' << hs.migrated << ':' << hs.signed_out << ':'
     << hs.auth_generation << ':' << hs.account_email << ':'
     << hs.primary_root_slug << ':' << hs.paused_foreign_dirs.size();
  for (const auto& pd : hs.paused_foreign_dirs) os << ',' << pd;
  os << "|O" << h.oracle.committed_scan_obs.size();
  for (const auto& obs : h.oracle.committed_scan_obs) {
    os << ';' << obs.local_profile_dir << ':' << obs.account_email << ':'
       << obs.has_legacy_root_data << ':' << obs.has_legacy_sync_prefs;
  }
  return os.str();
}

bool RunBoundedBfs(uint64_t* out_states_explored,
                   uint64_t* out_transitions_checked,
                   uint64_t* out_liveness_checks) {
  constexpr size_t kMaxDepth = 5;
  uint64_t states_explored = 0;
  uint64_t transitions = 0;
  uint64_t liveness_checks = 0;

  for (int variant = 0; variant < 4; ++variant) {
    std::unordered_set<std::string> visited;
    std::deque<BfsNode> queue;
    queue.push_back(BfsNode{{}});

    while (!queue.empty()) {
      BfsNode node = std::move(queue.front());
      queue.pop_front();

      Harness h(PersistMode::kAsync);
      SetupCriticalRoot(h, variant);
      for (const BfsAction act : node.path) {
        ApplyBfsAction(h, act);
      }
      if (!h.violations.empty()) {
        std::cerr << "FAIL in BFS variant=" << variant
                  << " depth=" << node.path.size() << "\n";
        PrintViolation(h.violations.front());
        *out_states_explored = states_explored;
        *out_transitions_checked = transitions;
        *out_liveness_checks = liveness_checks;
        return false;
      }

      const std::string key = CanonicalStateKey(h);
      if (!visited.insert(key).second) continue;
      ++states_explored;

      // Verify I5 liveness & strict unblocked convergence from EVERY distinct
      // reachable state (both ok & fail settle paths).
      for (const bool fail_first : {false, true}) {
        ++liveness_checks;
        Harness probe(PersistMode::kAsync);
        SetupCriticalRoot(probe, variant);
        for (const BfsAction act : node.path) {
          ApplyBfsAction(probe, act);
        }
        probe.VerifyLivenessAndRecover(fail_first,
                                       /*assert_profile1_unblocked=*/true);
        if (!probe.violations.empty()) {
          std::cerr << "FAIL in BFS liveness variant=" << variant
                    << " depth=" << node.path.size()
                    << " fail_first=" << fail_first << "\n";
          PrintViolation(probe.violations.front());
          *out_states_explored = states_explored;
          *out_transitions_checked = transitions;
          *out_liveness_checks = liveness_checks;
          return false;
        }
      }

      if (node.path.size() >= kMaxDepth) continue;

      std::vector<BfsAction> next_actions;
      next_actions.push_back(BfsAction::kBeginRefreshForce);
      if (!h.ctrl.helper_refresh_in_flight()) {
        next_actions.push_back(BfsAction::kBeginRefreshNormal);
      }
      if (h.in_flight_helper_reads > 0) {
        next_actions.push_back(BfsAction::kFinishRefreshSameGen);
        next_actions.push_back(BfsAction::kFinishRefreshHigherActive);
        next_actions.push_back(BfsAction::kFinishRefreshHigherSignedOut);
        next_actions.push_back(BfsAction::kFinishRefreshInvalid);
        next_actions.push_back(BfsAction::kFinishRefreshStale);
      }
      if (!h.pending_writes.empty()) {
        next_actions.push_back(BfsAction::kWriteOk);
        next_actions.push_back(BfsAction::kWriteFail);
      }
      if (h.retry_timer_armed) {
        next_actions.push_back(BfsAction::kFireRetry);
      }
      if (h.ctrl.config().feature_enabled && !h.ctrl.config().enabled) {
        next_actions.push_back(BfsAction::kSetSyncEnabledOn);
        next_actions.push_back(BfsAction::kSetSyncEnabledOnPrevGen);
      }
      if (node.path.size() <= 2 && !h.ctrl.config().account_email.empty()) {
        next_actions.push_back(BfsAction::kSignOutSameGen);
      }
      if (node.path.size() <= 1) {
        next_actions.push_back(BfsAction::kSignOut);
        next_actions.push_back(BfsAction::kResolveProfile1);
        next_actions.push_back(BfsAction::kConfirmProfile1);
        next_actions.push_back(BfsAction::kSetFeatureOff);
        next_actions.push_back(BfsAction::kSetFeatureOn);
        next_actions.push_back(BfsAction::kSetScopeTabsOn);
        next_actions.push_back(BfsAction::kSetSyncEnabledOn);
        next_actions.push_back(BfsAction::kSetSyncEnabledOff);
        next_actions.push_back(BfsAction::kLegacyScanWithActiveHelper);
      }

      for (const BfsAction act : next_actions) {
        ++transitions;
        BfsNode child = node;
        child.path.push_back(act);
        queue.push_back(std::move(child));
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
            << ", violations=0, elapsed_ms=" << ms << ")\n";
  return EXIT_SUCCESS;
}
