#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_H_

#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>

#include "base/files/file_path.h"
#include "base/functional/callback.h"
#include "base/memory/weak_ptr.h"
#include "base/values.h"
#include "chrome/browser/ui/zan/zan_arc_import_policy.h"
#include "ui/shell_dialogs/select_file_dialog.h"

class Profile;

namespace content {
class WebContents;
}

namespace zan {

// "Import from Arc" for one window (`arcImportScan` / `Pick` / `Run` / `Dismiss` / `Extensions`, `setDefaultBrowser`).
// Arc's files are only read; what came from Arc keeps ids made from Arc's, so importing again refreshes it and adds no
// second copy. History, extensions and progress: zan_arc_import_extra.cc.
class ZanArcImport : public ui::SelectFileDialog::Listener {
 public:
  using ReplyCallback = base::OnceCallback<void(bool ok, const base::Value& result)>;
  struct Scan;
  struct Read;

  // `on_progress`: the import's progress changed (the snapshot's `arcImportProgress`); must not run it in place.
  explicit ZanArcImport(base::RepeatingClosure on_progress = base::RepeatingClosure());
  ~ZanArcImport() override;

  // Each category's state in this window's last import (`{category, status, count, error?}`), none before one.
  std::optional<base::ListValue> Progress(const std::string& profile_id) const;
  void ProfileChanged(Profile* active);

  // `favorites`: the Profile's Favorites now (new ones only fill free slots).
  void Handle(const std::string& method, const base::DictValue& params, Profile* profile, const std::string& profile_id,
              const base::ListValue& favorites, gfx::NativeWindow window,
              content::WebContents* contents, ReplyCallback reply);

 private:
  // Read the chosen source off-thread. Only a preview needs extra metadata.
  void Look(base::OnceCallback<void(std::unique_ptr<Scan>)> then, bool extras = false);
  void Scanned(ReplyCallback reply, std::unique_ptr<Scan> scan);
  void Run(arc::Kinds kinds, std::string profile_id,
           base::ListValue favorites, ReplyCallback reply, std::unique_ptr<Scan> scan);
  void ClearDialog();
  void FileSelected(const ui::SelectedFileInfo& file, int index) override;
  void FileSelectionCanceled() override;
  // Resolve all requested categories before dismissing the card.
  void Begin(const arc::Kinds& kinds, bool history, bool passwords);
  void SetProgress(const std::string& category, const char* status, int count = 0, const std::string& error = "");
  void AfterCore(ReplyCallback reply, bool ok, const base::Value& result);
  base::ListValue Categories() const;
  void FinishRun();
  void Respond(bool dismissed, uint64_t, std::string, base::DictValue);
  void Store(std::unique_ptr<Read> read);
  void Stored(int count, std::string error);
  void QueueExtensions(const base::DictValue& params, Profile* profile, ReplyCallback reply);
  static void SetDefaultBrowser(ReplyCallback reply);

  void Replied(bool is_run, ReplyCallback reply, bool ok, const base::Value& result);
  std::string source_id_, run_id_;
  base::WeakPtr<Profile> active_profile_, source_profile_, run_profile_;
  std::set<std::string> preview_;
  bool busy_ = false, updating_extensions_ = false;
  base::FilePath root_;  // the folder of the StorableSidebar.json picked here, if any
  scoped_refptr<ui::SelectFileDialog> dialog_;
  ReplyCallback pick_reply_;
  base::RepeatingClosure on_progress_;
  std::map<std::string, base::DictValue> progress_;
  base::FilePath run_root_;
  bool history_ = false;
  base::DictValue run_result_;
  ReplyCallback run_reply_;
  base::WeakPtrFactory<ZanArcImport> weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_H_
