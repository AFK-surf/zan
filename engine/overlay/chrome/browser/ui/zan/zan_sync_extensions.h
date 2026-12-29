#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SYNC_EXTENSIONS_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SYNC_EXTENSIONS_H_

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "base/files/file_path.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "base/task/sequenced_task_runner.h"
#include "base/timer/timer.h"
#include "base/values.h"
#include "chrome/browser/ui/zan/zan_sync_extensions_policy.h"
#include "extensions/browser/extension_registry.h"
#include "extensions/browser/extension_registry_observer.h"

class Profile;
namespace extensions { class Extension; }

namespace zan {

struct ExtensionsStateReadResult {
  enum class Status { kOk, kNotFound, kError };
  Status status = Status::kNotFound;
  std::string raw;
};

// Per-Original-Profile adapter bridging Chromium extension services with Zan's
// `ExtensionsDoc` (`schema.pion`). Off-UI-thread sequenced MayBlock I/O.
class ZanSyncExtensionsAdapter : public extensions::ExtensionRegistryObserver {
 public:
  ZanSyncExtensionsAdapter(
      Profile* profile,
      base::RepeatingClosure on_structural_changed,
      base::FilePath state_file_path = base::FilePath(),
      scoped_refptr<base::SequencedTaskRunner> io_task_runner = nullptr);
  ZanSyncExtensionsAdapter(const ZanSyncExtensionsAdapter&) = delete;
  ZanSyncExtensionsAdapter& operator=(const ZanSyncExtensionsAdapter&) = delete;
  ~ZanSyncExtensionsAdapter() override;

  bool IsActive() const;
  bool HasStateLoadError() const { return state_load_failed_; }
  std::optional<base::DictValue> ExportExtensionsDoc(int64_t now_ms);
  bool ApplyExtensionsDoc(const base::DictValue& doc, int64_t now_ms);

  void OnExtensionInstalled(content::BrowserContext*, const extensions::Extension*,
                            bool is_update) override;
  void OnExtensionUninstalled(content::BrowserContext*, const extensions::Extension*,
                              extensions::UninstallReason) override;
  void OnExtensionLoaded(content::BrowserContext*, const extensions::Extension*) override;
  void OnExtensionUnloaded(content::BrowserContext*, const extensions::Extension*,
                           extensions::UnloadedExtensionReason) override;
  void OnShutdown(extensions::ExtensionRegistry*) override;

 private:
  bool GetUserIntentEnabled(const std::string& id, bool fallback_enabled) const;
  int64_t GetFirstInstallMs(const std::string& id) const;
  std::vector<LocalExtensionSnapshot> CollectLocalSnapshots(
      int include_mask, bool syncable_only) const;
  void OnStateLoaded(ExtensionsStateReadResult result);
  void SchedulePersistState(bool is_retry = false);
  void OnStatePersisted(bool ok);
  void FlushPendingPersistForShutdown();
  void DisablePendingExtensionAsync(std::string id, SyncExtensionEntry intent);
  void RollbackPreDisableIfUninstalled(const std::string& id);
  void RevokeQueuedPendingInstalls();
  void SyncCancelledPredicateSet();
  void SeedObservedStateFromRegistry();
  void RecordLocalToggle(const std::string& id, bool enabled);

  raw_ptr<Profile> profile_ = nullptr;
  raw_ptr<extensions::ExtensionRegistry> registry_ = nullptr;
  base::RepeatingClosure on_structural_changed_;
  base::FilePath state_file_path_;
  scoped_refptr<base::SequencedTaskRunner> io_task_runner_;
  bool shutting_down_ = false, applying_remote_ = false;
  bool state_loaded_ = false, state_load_failed_ = false;
  bool persist_in_flight_ = false, persist_dirty_ = false;
  int persist_retry_count_ = 0;
  base::OneShotTimer persist_retry_timer_;
  std::optional<std::pair<base::DictValue, int64_t>> deferred_apply_doc_;
  SyncExtensionLocalTracker tracker_;
  std::map<std::string, bool> observed_enabled_state_;
  std::set<std::string> pre_disabled_by_us_;
  std::set<std::string> pending_added_by_us_;
  base::ScopedObservation<extensions::ExtensionRegistry,
                          extensions::ExtensionRegistryObserver>
      registry_observation_{this};
  base::WeakPtrFactory<ZanSyncExtensionsAdapter> weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SYNC_EXTENSIONS_H_
