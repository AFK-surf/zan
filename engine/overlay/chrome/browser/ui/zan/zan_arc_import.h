#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_H_

#include <memory>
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

// "Import from Arc" for one window (`arcImportScan` / `Pick` / `Run` / `Dismiss`). Arc's files are only read;
// what came from Arc keeps ids made from Arc's, so importing again refreshes it and adds no second copy.
class ZanArcImport : public ui::SelectFileDialog::Listener {
 public:
  using ReplyCallback = base::OnceCallback<void(bool ok, const base::Value& result)>;
  struct Scan;

  ZanArcImport();
  ~ZanArcImport() override;

  // `favorites`: the Profile's Favorites now (new ones only fill free slots).
  void Handle(const std::string& method, const base::DictValue& params, Profile* profile, const std::string& profile_id,
              const base::ListValue& favorites, gfx::NativeWindow window,
              content::WebContents* contents, ReplyCallback reply);

 private:
  // Reads Arc's data (where it was picked, else where Arc keeps it) off this thread.
  void Look(base::OnceCallback<void(std::unique_ptr<Scan>)> then);
  void Run(arc::Kinds kinds, base::FilePath profile_path, std::string profile_id,
           base::ListValue favorites, ReplyCallback reply, std::unique_ptr<Scan> scan);
  void ClearDialog();
  void FileSelected(const ui::SelectedFileInfo& file, int index) override;
  void FileSelectionCanceled() override;

  base::FilePath root_;  // the folder of the StorableSidebar.json picked here, if any
  scoped_refptr<ui::SelectFileDialog> dialog_;
  ReplyCallback pick_reply_;
  base::WeakPtrFactory<ZanArcImport> weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_H_
