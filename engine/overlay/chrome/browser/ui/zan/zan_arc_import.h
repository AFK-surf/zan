#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_H_

#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "base/functional/callback.h"
#include "base/functional/callback_helpers.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "base/task/cancelable_task_tracker.h"
#include "base/values.h"
#include "chrome/browser/profiles/profile_observer.h"
#include "chrome/browser/ui/zan/zan_arc_import_extdata_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_open_tabs_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_policy.h"
#include "chrome/browser/ui/zan/zan_import_sources_policy.h"
#include "components/password_manager/core/browser/password_store/password_store_consumer.h"
#include "components/password_manager/core/browser/password_store/password_store_interface.h"
#include "components/services/storage/public/mojom/storage_usage_info.mojom-forward.h"
#include "net/cookies/canonical_cookie.h"
#include "ui/shell_dialogs/select_file_dialog.h"

class Profile;

namespace content {
class WebContents;
}

namespace zan {

// "Import from Arc" for one window (`arcImportScan` / `Pick` / `Run` / `Dismiss` / `Extensions`, `setDefaultBrowser`).
// Arc's files are only read; what came from Arc keeps ids made from Arc's, so importing again refreshes it and adds no
// second copy. History, extensions and progress: zan_arc_import_extra.cc; saved passwords:
// zan_arc_import_passwords.cc.
class ZanArcImport : public ui::SelectFileDialog::Listener,
                     public password_manager::PasswordStoreConsumer,
                     public ProfileObserver {
 public:
  using ReplyCallback = base::OnceCallback<void(bool ok, const base::Value& result)>;
  using OpenTabsWriter = base::OnceCallback<arc::OpenTabsWriteResult(const std::vector<arc::OpenTab>&)>;
  struct Scan;
  struct Read;
  struct Logins;
  struct CookiesRead;
  struct LocalStorageReadData;
  struct IndexedDbRunData;
  struct SitePermissionsReadData;
  struct AddressesReadData;
  struct FormHistoryReadData;
  class AddressLoadWaiter;
  struct AddressWaiterDeleter {
    void operator()(AddressLoadWaiter* p) const;
  };
  struct ExtDataRunData;
  struct OpenTabsReadData;
  struct SecretsBundle;

  // `on_progress`: the import's progress changed (the snapshot's `arcImportProgress`); must not run it in place.
  explicit ZanArcImport(base::RepeatingClosure on_progress = base::RepeatingClosure());
  ~ZanArcImport() override;

  // Each category's state in this window's last import (`{category, status, count, error?}`), none before one.
  std::optional<base::ListValue> Progress(const std::string& profile_id) const;
  void ProfileChanged(Profile* active);

  // `favorites`: the Profile's Favorites now (new ones only fill free slots).
  void Handle(const std::string& method, const base::DictValue& params, Profile* profile, const std::string& profile_id,
              const base::ListValue& favorites, gfx::NativeWindow window,
              content::WebContents* contents, ReplyCallback reply,
              OpenTabsWriter open_tabs_writer = OpenTabsWriter());

 private:
  // Read the chosen source off-thread. Only a preview needs extra metadata.
  void Look(const arc::BrowserSource* source,
            std::string profile_dir,
            bool detect_sources,
            bool quiet,
            base::OnceCallback<void(std::unique_ptr<Scan>)> then,
            bool extras = false);
  void Scanned(ReplyCallback reply, std::unique_ptr<Scan> scan);
  void Run(arc::Kinds kinds, std::string profile_id,
           base::ListValue favorites, ReplyCallback reply, std::unique_ptr<Scan> scan);
  void ClearDialog();
  void FileSelected(const ui::SelectedFileInfo& file, int index) override;
  void FileSelectionCanceled() override;
  // Resolve all requested categories before dismissing the card.
  void Begin(const arc::Kinds& kinds, bool history, bool passwords, bool cookies, bool local_storage, bool indexed_db,
             bool site_permissions, bool addresses, bool form_history, bool open_tabs);
  void SetProgress(const std::string& category, const char* status, int count = 0, const std::string& error = "");
  void AfterCore(ReplyCallback reply, bool ok, const base::Value& result);
  base::ListValue Categories() const;
  void FinishRun();
  void Respond(bool dismissed, uint64_t, std::string, base::DictValue);
  void Store(std::unique_ptr<Read> read);
  void Stored(int count, bool refresh_top_sites, std::string error);
  // Saved logins and cookies share one off-thread Keychain / DPAPI read so macOS prompts at most once per run.
  void Secrets();
  void SecretsRead(std::unique_ptr<SecretsBundle> bundle);
  void PasswordsRead(std::unique_ptr<Logins> read);
  void PasswordsDone(std::string status, int count, std::string error);
  void Cookies();
  void CookiesExisting(const net::CookieList& existing);
  void CookiesDone(std::string status, int count, std::string error);
  void LocalStorage();
  void LocalStorageRead(std::unique_ptr<LocalStorageReadData> read);
  void LocalStorageExisting(std::vector<storage::mojom::StorageUsageInfoPtr> usage);
  void LocalStorageDone(std::string status, int count, std::string error);
  void IndexedDb();
  void IndexedDbCopied(std::unique_ptr<IndexedDbRunData> data);
  void IndexedDbDone(std::string status, int count, std::string error);
  void SitePermissions();
  void SitePermissionsRead(std::unique_ptr<SitePermissionsReadData> data);
  void SitePermissionsDone(std::string status, int count, std::string error);
  void Addresses();
  void AddressesRead(std::unique_ptr<AddressesReadData> data);
  void AddressesApply();
  void AddressesDone(std::string status, int count, std::string error);
  void FormHistory();
  void FormHistoryRead(std::unique_ptr<FormHistoryReadData> data);
  void FormHistoryDone(std::string status, int count, std::string error);
  void OpenTabs();
  void OpenTabsRead(std::unique_ptr<OpenTabsReadData> data);
  void OpenTabsDone(std::string status, int count, std::string error);
  // What the run's password store already holds, so that nothing there is replaced.
  void OnGetPasswordStoreResultsOrErrorFrom(
      password_manager::PasswordStoreInterface* store,
      base::expected<std::vector<password_manager::StoredCredential>, password_manager::PasswordStoreBackendError>
          existing) override;
  // The run's Profile goes while its store is asked what it holds: the store drops that question as it shuts down
  // (after this), so the run answers now and lets go of the opened logins.
  void OnProfileWillBeDestroyed(Profile* profile) override;
  void QueueExtensions(const base::DictValue& params, Profile* profile, ReplyCallback reply);
  void OnExtensionDataCopied(base::WeakPtr<Profile> profile,
                             base::ScopedClosureRunner copy_guard,
                             ReplyCallback reply,
                             std::unique_ptr<ExtDataRunData> data);
  static void SetDefaultBrowser(ReplyCallback reply);

  void Replied(bool is_run, ReplyCallback reply, bool ok, const base::Value& result);
  std::string source_id_, run_id_;
  base::WeakPtr<Profile> active_profile_, source_profile_, run_profile_;
  std::set<std::string> preview_;
  std::map<std::string, base::FilePath> preview_ext_profiles_;
  bool busy_ = false, updating_extensions_ = false, custom_root_ = false;
  arc::ExtDataCopyGate copying_extension_data_;
  raw_ptr<const arc::BrowserSource> source_ = &arc::DefaultSource();
  std::string source_profile_dir_;
  base::FilePath root_;  // the folder of the StorableSidebar.json picked here, if any
  scoped_refptr<ui::SelectFileDialog> dialog_;
  ReplyCallback pick_reply_;
  base::RepeatingClosure on_progress_;
  std::map<std::string, base::DictValue> progress_;
  raw_ptr<const arc::BrowserSource> run_source_ = &arc::DefaultSource();
  std::string run_profile_dir_;
  base::FilePath run_root_;
  bool history_ = false, passwords_ = false, cookies_ = false, local_storage_ = false, indexed_db_ = false,
       site_permissions_ = false, addresses_ = false, form_history_ = false, open_tabs_ = false;
  std::string core_error_;            // why the core import read nothing (then neither do history and passwords)
  base::DictValue passwords_result_;  // passwordsDenied / Skipped / SkippedAppBound / Existing / Hint, for the answer
  base::DictValue cookies_result_;    // cookiesDenied / Skipped / SkippedAppBound / Existing / Expired / Rejected / Error
  base::DictValue local_storage_result_;  // localStorageSites / Entries / Existing / OverQuota / Skipped / LimitReached / Error
  base::DictValue indexed_db_result_;     // indexedDbSites / Existing / Skipped / Failed / NonDefaultSkipped / LimitReached / Error
  base::DictValue site_permissions_result_;  // sitePermissions / Existing / Skipped / Error
  base::DictValue addresses_result_;         // addresses / addressesExisting / addressesError
  base::DictValue form_history_result_;      // formHistory / formHistorySkipped / formHistoryError
  base::DictValue open_tabs_result_;      // openTabsPinned / Skipped / Truncated / Error
  std::set<std::string> imported_site_origins_;  // union of origins imported via localStorage and/or IndexedDB
  std::unique_ptr<CookiesRead> pending_cookies_;
  std::unique_ptr<LocalStorageReadData> pending_local_storage_;
  std::unique_ptr<AddressesReadData> pending_addresses_;
  std::unique_ptr<AddressLoadWaiter, AddressWaiterDeleter> address_waiter_;
  scoped_refptr<password_manager::PasswordStoreInterface> pending_store_;  // asked what it holds
  std::vector<password_manager::StoredCredential> pending_logins_;         // Arc's, opened, to add after
  std::string pending_status_, pending_error_;
  base::ScopedObservation<Profile, ProfileObserver> pending_profile_obs_{this};  // while the store is asked
  base::DictValue run_result_;
  OpenTabsWriter run_open_tabs_writer_;
  ReplyCallback run_reply_;
  base::CancelableTaskTracker history_task_tracker_;
  base::WeakPtrFactory<ZanArcImport> history_weak_factory_{this};
  base::WeakPtrFactory<ZanArcImport> weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_H_
