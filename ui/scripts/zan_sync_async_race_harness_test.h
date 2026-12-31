#ifndef UI_SCRIPTS_ZAN_SYNC_ASYNC_RACE_HARNESS_TEST_H_
#define UI_SCRIPTS_ZAN_SYNC_ASYNC_RACE_HARNESS_TEST_H_

// Reusable two-phase ("disk atomic commit" vs "UI completion receipt") async
// race harness driving the real `zan::InstallSyncControllerCore`. Shared by
// Part 2B-1a (remote-delete unlink), Part 2B-1b (async shell creation), and
// subsequent multi-profile sync PRs.

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_sync_install_controller_policy.h"

namespace zan::test_support {

struct GlobalWriteOp {
  uint64_t id = 0;
  InstallSyncConfig candidate;
  InstallSyncControllerCore::PersistDoneCallback done;
  bool disk_settled = false;
  bool disk_ok = false;
  std::string disk_error;
  bool ui_delivered = false;
};

struct HelperUnlinkOp {
  uint64_t id = 0;
  std::string profile_slug;
  std::string bucket_id;
  std::string account_email;
  InstallSyncControllerCore::PersistDoneCallback done;
  bool disk_settled = false;
  bool disk_ok = false;
  std::string disk_error;
  bool ui_delivered = false;
};

struct ProfileProvisionOp {
  uint64_t id = 0;
  MissingLocalProfilePlanItem item;
  std::string account_email;
  uint64_t auth_generation = 0;
  std::function<void(bool, std::string, std::string)> done;
  bool completed = false;
};

class SyncAsyncRaceHarness {
 public:
  SyncAsyncRaceHarness() {
    ctrl_.SetPersistFn([this](const InstallSyncConfig& cand,
                              InstallSyncControllerCore::PersistDoneCallback done) {
      GlobalWriteOp op;
      op.id = ++next_op_id_;
      op.candidate = cand;
      op.done = std::move(done);
      global_ops_.push_back(std::move(op));
      const size_t active = CountActiveGlobalOps();
      if (active > max_concurrent_global_writes_) max_concurrent_global_writes_ = active;
    });
    ctrl_.SetUnlinkHelperFn([this](const std::string& slug,
                                   const std::string& bucket_id,
                                   const std::string& email,
                                   InstallSyncControllerCore::PersistDoneCallback done) {
      HelperUnlinkOp op;
      op.id = ++next_op_id_;
      op.profile_slug = slug;
      op.bucket_id = bucket_id;
      op.account_email = email;
      op.done = std::move(done);
      unlink_ops_.push_back(std::move(op));
      const size_t active = CountActiveUnlinkOps();
      if (active > max_concurrent_helper_unlinks_) max_concurrent_helper_unlinks_ = active;
    });
    ctrl_.SetQueueDrainedCallback([this]() { ++drain_count_; });
    ctrl_.SetNowMsFn([this]() { return now_ms_; });
    ctrl_.SetProfileProvisionRetryCallback([this](int64_t delay_ms) { provision_retry_delays_.push_back(delay_ms); });
    ctrl_.SetProvisionedProfileBoundCallback([this](const std::string& dir, const std::string& bid) {
      bound_profiles_.emplace_back(dir, bid);
    });
  }

  void EnableLocalProfileProvisioning() {
    ctrl_.SetCreateLocalProfileFn([this](const MissingLocalProfilePlanItem& item, const std::string& email, uint64_t gen,
                                         std::function<void(bool, std::string, std::string)> done) {
      ProfileProvisionOp op;
      op.id = ++next_op_id_;
      op.item = item;
      op.account_email = email;
      op.auth_generation = gen;
      op.done = std::move(done);
      provision_ops_.push_back(std::move(op));
      ++profile_provision_attempts_;
    });
  }

  std::optional<uint64_t> FinishNextProfileProvision(bool ok, std::string local_dir = {}, std::string err = {}) {
    for (auto& op : provision_ops_) {
      if (!op.completed) {
        op.completed = true;
        if (ok && local_dir.empty()) local_dir = "Profile " + std::to_string(++next_profile_num_);
        if (ok) local_profile_dirs_[MapProfileDirToSyncSlug(local_dir)] = true;
        auto cb = std::move(op.done);
        if (cb) cb(ok, std::move(local_dir), std::move(err));
        return op.id;
      }
    }
    return std::nullopt;
  }

  void AdvanceClockMs(int64_t delta_ms) { now_ms_ += delta_ms; }
  size_t PendingProfileProvisions() const {
    size_t n = 0;
    for (const auto& op : provision_ops_) if (!op.completed) ++n;
    return n;
  }
  uint64_t profile_provision_attempts() const { return profile_provision_attempts_; }
  const std::vector<int64_t>& provision_retry_delays() const { return provision_retry_delays_; }
  const std::vector<std::pair<std::string, std::string>>& bound_profiles() const { return bound_profiles_; }
  const std::deque<ProfileProvisionOp>& provision_ops() const { return provision_ops_; }

  InstallSyncControllerCore& ctrl() { return ctrl_; }
  const InstallSyncControllerCore& ctrl() const { return ctrl_; }

  void SeedDiskAndHydrate(const InstallSyncConfig& initial,
                          const std::map<std::string, std::string>& helper_bindings,
                          const std::map<std::string, std::string>& helper_prefixes) {
    disk_global_ = initial;
    helper_dir_bindings_ = helper_bindings;
    helper_dir_prefixes_ = helper_prefixes;
    for (const auto& [slug, _] : helper_bindings) local_profile_dirs_[slug] = true;
    (void)ctrl_.HydrateFromGlobal(initial, true);
  }

  void CompleteInitialScan(const std::vector<std::string>& dirs,
                           const std::vector<ProfileScanObservation>& obs,
                           const HelperInstallStateSnapshot& snap = {}) {
    const auto scan_id = ctrl_.BeginProfileScan(dirs);
    if (!scan_id) return;
    (void)ctrl_.CompleteProfileScanWithHelper(
        *scan_id, ctrl_.effective_auth_generation(), obs, snap);
    DrainAllOk();
  }

  // Phase 1 (IO thread): atomically commits or fails the earliest unsettled global write.
  std::optional<uint64_t> CommitNextGlobalDisk(bool ok, std::string error = {}) {
    for (auto& op : global_ops_) {
      if (!op.disk_settled) {
        op.disk_settled = true;
        op.disk_ok = ok;
        op.disk_error = std::move(error);
        if (ok) {
          disk_global_ = op.candidate;
          ++global_disk_commits_;
        }
        return op.id;
      }
    }
    return std::nullopt;
  }

  // Phase 2 (UI thread): delivers the completion receipt for a disk-settled global write.
  bool DeliverGlobalUiReply(uint64_t id) {
    for (auto& op : global_ops_) {
      if (op.id == id && op.disk_settled && !op.ui_delivered) {
        op.ui_delivered = true;
        auto cb = std::move(op.done);
        if (cb) cb(op.disk_ok, op.disk_error);
        return true;
      }
    }
    return false;
  }

  // Phase 1 (IO thread): runs helper `unlink-profile` against simulated install_state.json.
  std::optional<uint64_t> CommitNextHelperUnlinkDisk(bool ok, std::string error = {}) {
    for (auto& op : unlink_ops_) {
      if (!op.disk_settled) {
        op.disk_settled = true;
        op.disk_ok = ok;
        op.disk_error = std::move(error);
        ++helper_unlink_attempts_;
        if (ok) {
          helper_dir_bindings_.erase(op.profile_slug);
          helper_dir_prefixes_.erase(op.profile_slug);
          ++helper_unlink_commits_;
        }
        return op.id;
      }
    }
    return std::nullopt;
  }

  // Phase 2 (UI thread): delivers the helper unlink completion receipt.
  bool DeliverHelperUnlinkUiReply(uint64_t id) {
    for (auto& op : unlink_ops_) {
      if (op.id == id && op.disk_settled && !op.ui_delivered) {
        op.ui_delivered = true;
        auto cb = std::move(op.done);
        if (cb) cb(op.disk_ok, op.disk_error);
        return true;
      }
    }
    return false;
  }

  void DrainAllOk() {
    while (true) {
      bool progressed = false;
      if (const auto id = CommitNextHelperUnlinkDisk(true)) {
        DeliverHelperUnlinkUiReply(*id);
        progressed = true;
      }
      if (const auto id = CommitNextGlobalDisk(true)) {
        DeliverGlobalUiReply(*id);
        progressed = true;
      }
      if (!progressed) break;
    }
  }

  size_t PendingGlobalWrites() const { return CountActiveGlobalOps(); }
  size_t PendingHelperUnlinks() const { return CountActiveUnlinkOps(); }
  size_t max_concurrent_global_writes() const { return max_concurrent_global_writes_; }
  size_t max_concurrent_helper_unlinks() const { return max_concurrent_helper_unlinks_; }
  uint64_t global_disk_commits() const { return global_disk_commits_; }
  uint64_t helper_unlink_attempts() const { return helper_unlink_attempts_; }
  uint64_t helper_unlink_commits() const { return helper_unlink_commits_; }
  uint64_t drain_count() const { return drain_count_; }
  const InstallSyncConfig& disk_global() const { return disk_global_; }
  const std::map<std::string, std::string>& helper_dir_bindings() const { return helper_dir_bindings_; }
  const std::map<std::string, std::string>& helper_dir_prefixes() const { return helper_dir_prefixes_; }
  const std::map<std::string, bool>& local_profile_dirs() const { return local_profile_dirs_; }

 private:
  size_t CountActiveGlobalOps() const {
    size_t n = 0;
    for (const auto& op : global_ops_) if (!op.ui_delivered) ++n;
    return n;
  }
  size_t CountActiveUnlinkOps() const {
    size_t n = 0;
    for (const auto& op : unlink_ops_) if (!op.ui_delivered) ++n;
    return n;
  }

  InstallSyncControllerCore ctrl_;
  InstallSyncConfig disk_global_;
  std::map<std::string, std::string> helper_dir_bindings_;
  std::map<std::string, std::string> helper_dir_prefixes_;
  std::map<std::string, bool> local_profile_dirs_;
  std::deque<GlobalWriteOp> global_ops_;
  std::deque<HelperUnlinkOp> unlink_ops_;
  std::deque<ProfileProvisionOp> provision_ops_;
  uint64_t next_op_id_ = 0;
  uint64_t next_profile_num_ = 10;
  int64_t now_ms_ = 1000;
  uint64_t global_disk_commits_ = 0;
  uint64_t helper_unlink_attempts_ = 0;
  uint64_t helper_unlink_commits_ = 0;
  uint64_t profile_provision_attempts_ = 0;
  uint64_t drain_count_ = 0;
  std::vector<int64_t> provision_retry_delays_;
  std::vector<std::pair<std::string, std::string>> bound_profiles_;
  size_t max_concurrent_global_writes_ = 0;
  size_t max_concurrent_helper_unlinks_ = 0;
};

}  // namespace zan::test_support

#endif  // UI_SCRIPTS_ZAN_SYNC_ASYNC_RACE_HARNESS_TEST_H_
