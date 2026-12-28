#ifndef CHROME_BROWSER_UI_ZAN_ZAN_BOOST_MANAGER_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_BOOST_MANAGER_H_

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "base/callback_list.h"
#include "base/containers/flat_map.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "base/timer/timer.h"
#include "base/values.h"
#include "chrome/browser/profiles/profile_observer.h"
#include "chrome/browser/ui/tabs/tab_strip_model_observer.h"
#include "chrome/browser/ui/zan/zan_boost_policy.h"

class Profile;
class TabStripModel;
namespace content { class WebContents; }

namespace zan {

class ZanBoostManager : public TabStripModelObserver,
                        public ProfileObserver {
 public:
  using WriteDoneCallback = base::OnceCallback<void(bool ok, std::string err)>;

  explicit ZanBoostManager(base::RepeatingClosure on_state_changed);
  ZanBoostManager(const ZanBoostManager&) = delete;
  ZanBoostManager& operator=(const ZanBoostManager&) = delete;
  ~ZanBoostManager() override;

  void SetContext(Profile* profile, TabStripModel* tab_strip_model);
  void Reset();
  base::ListValue BuildBoostsSnapshotList(bool omit_custom_css) const;
  base::DictValue GetBoostCss(const std::string& host) const;
  base::ListValue SearchBoostCss(std::string_view query) const;
  std::string GetActiveBoostHost() const;
  bool IsZapActive() const { return zap_active_; }

  void SaveBoost(const base::DictValue& params, WriteDoneCallback callback);
  void ToggleBoost(const base::DictValue& params, WriteDoneCallback callback);
  void DeleteBoost(const base::DictValue& params, WriteDoneCallback callback);
  bool StartZap(std::string* error_out);
  void StopZap(bool notify = true, bool flush_pending = true);
  void UndoZap(const base::DictValue& params, WriteDoneCallback callback);
  void ResetZaps(const base::DictValue& params, WriteDoneCallback callback);

  void OnTabStripModelChanged(TabStripModel* tab_strip_model,
                              const TabStripModelChange& change,
                              const TabStripSelectionChange& selection) override;
  void OnTabStripModelDestroyed(TabStripModel* tab_strip_model) override;
  void OnProfileWillBeDestroyed(Profile* profile) override;

 private:
  class TabObserver;
  struct BoostEntry {
    BoostConfig config;
    int css_lines = 0;
    uint64_t css_revision = 0;
  };

  void EnsureStoreSubscription();
  struct DeferredZapOp {
    DeferredZapOp();
    DeferredZapOp(std::string host,
                  std::vector<ZapOp> ops,
                  ZapEpochToken epoch_token,
                  std::string expected_pid,
                  bool sync_overlay_if_unchanged);
    DeferredZapOp(DeferredZapOp&&);
    DeferredZapOp& operator=(DeferredZapOp&&);
    ~DeferredZapOp();

    std::string host;
    std::vector<ZapOp> ops;
    ZapEpochToken epoch_token;
    std::string expected_pid;
    bool sync_overlay_if_unchanged = false;
  };
  void OnSharedStoreChanged(uintptr_t origin_id, const base::DictValue& payload);
  bool ReloadFromStore(bool is_recovery = false);
  void OnStoreRead(uint64_t seq, uint64_t read_start_mutation_seq,
                   std::string profile_id, base::DictValue state);
  void CompleteRecoveryAndFlushDeferred();
  void ApplyBoostListFromStore(const base::ListValue* list);
  void OnWriteComplete(uint64_t write_seq, std::string expected_pid,
                       WriteDoneCallback cb, bool ok, uint64_t ver,
                       std::string err, base::DictValue applied_patch);
  void AttachTabObserver(content::WebContents* wc);
  void OnTabDestroyed(content::WebContents* wc);
  void ApplyBoostToWebContents(content::WebContents* wc, bool force_clear);
  void ApplyBoostToMatchingTabs(const std::string& host, bool force_clear);
  void ApplyAllTabs(bool force_clear);
  void UpsertLocal(BoostConfig config, const BoostEntry* previous = nullptr);
  std::string ResolveTargetHost(const base::DictValue& params) const;
  void CommitBoostUpdate(const BoostConfig& cfg, bool update_css,
                         WriteDoneCallback callback,
                         bool clear_zap_pending = false);
  void PersistPatch(base::DictValue patch, WriteDoneCallback callback);
  void ApplyPeerHostMutation(const std::string& host, bool is_delete);
  static std::vector<base::WeakPtr<ZanBoostManager>> SnapshotPeersForProfile(
      const ZanBoostManager* self,
      const std::string& pid);
  void PollZapQueue();
  void OnZapDrainResult(uint64_t generation,
                        ZapEpochToken epoch_token,
                        std::string expected_pid,
                        std::string target_host,
                        base::Value result);
  void OnZapStopDrainResult(ZapEpochToken epoch_token,
                            std::string expected_pid,
                            std::string target_host,
                            base::Value result);
  void ApplyZapOpsToHost(const std::string& host,
                         const std::vector<ZapOp>& ops,
                         const ZapEpochToken& epoch_token,
                         const std::string& expected_pid,
                         bool sync_overlay_if_unchanged);
  void SyncZapOverlayState(bool clear_pending = false);
  void NotifyStateChanged() { if (on_state_changed_) on_state_changed_.Run(); }

  base::RepeatingClosure on_state_changed_;
  raw_ptr<Profile> profile_ = nullptr;
  std::string profile_id_;
  raw_ptr<TabStripModel> tab_strip_model_ = nullptr;
  base::flat_map<std::string, BoostEntry> boosts_by_host_;
  uint64_t next_css_revision_ = 0;
  std::vector<std::string> boost_order_;
  base::flat_map<content::WebContents*, std::unique_ptr<TabObserver>> tab_observers_;
  base::CallbackListSubscription store_subscription_;
  base::ScopedObservation<Profile, ProfileObserver> profile_observation_{this};
  uint64_t store_read_seq_ = 0;
  bool recovery_reload_pending_ = false;
  std::vector<DeferredZapOp> deferred_zap_ops_;

  bool zap_active_ = false;
  bool zap_drain_in_flight_ = false;
  uint64_t zap_generation_ = 0;
  uint64_t local_profile_epoch_ = 0;
  ZapEpochMap local_host_cancel_epochs_;
  raw_ptr<content::WebContents> zap_target_wc_ = nullptr;
  std::string zap_target_host_;
  base::RepeatingTimer zap_poll_timer_;
  base::WeakPtrFactory<ZanBoostManager> weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_BOOST_MANAGER_H_
