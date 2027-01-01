#ifndef CHROME_BROWSER_UI_TABS_ZAN_TAB_LIFECYCLE_H_
#define CHROME_BROWSER_UI_TABS_ZAN_TAB_LIFECYCLE_H_

#include <cstdint>
#include <map>
#include <optional>
#include <vector>

#include "base/auto_reset.h"
#include "base/containers/span.h"
#include "base/memory/weak_ptr.h"
#include "components/tabs/public/tab_interface.h"

class TabStripModel;
class TabStripModelChange;
struct TabStripSelectionChange;

namespace split_tabs {
class SplitTabId;
}

namespace zan {

bool IsCompanionSplit(const TabStripModel& strip,
                      const split_tabs::SplitTabId& split_id);
int SessionSelectedIndex(const TabStripModel& strip);

// Owned by one tab strip. Handles survive a discard, and are forgotten on
// detach so moving a tab back to its original window cannot revive an owner.
class TabLifecycle {
 public:
  TabLifecycle();
  TabLifecycle(const TabLifecycle&) = delete;
  TabLifecycle& operator=(const TabLifecycle&) = delete;
  ~TabLifecycle();

  void RememberPreview(content::WebContents* preview, tabs::TabInterface* parent);
  content::WebContents* LinkSource(const TabStripModel& strip,
                                   content::WebContents* source) const;
  int OpenRelated(const TabStripModel& strip, content::WebContents* source,
                  tabs::TabInterface* child, bool foreground);
  void OnChange(const TabStripModelChange& change,
                const TabStripSelectionChange& selection);
  base::AutoReset<std::vector<tabs::TabHandle>> ClosingBatch(
      base::span<content::WebContents* const> contents);
  int PreviousTabIndex(const TabStripModel& strip) const;
  std::optional<int> AfterClosing(const TabStripModel& strip, int index) const;
  // nullopt delegates to the normal Chromium command when Zan is disabled.
  static std::optional<bool> BackWithoutHistory(content::WebContents* contents,
                                                 bool close);

 private:
  std::map<tabs::TabHandle, tabs::TabHandle> owner_;
  std::map<tabs::TabHandle, tabs::TabHandle> sibling_group_;
  std::map<tabs::TabHandle, tabs::TabHandle> last_related_;
  std::optional<tabs::TabHandle> previous_tab_;
  bool closing_back_without_history_ = false;
  std::vector<tabs::TabHandle> closing_;
  base::WeakPtr<content::WebContents> preview_;
  std::optional<tabs::TabHandle> preview_parent_;
};

}  // namespace zan
#endif  // CHROME_BROWSER_UI_TABS_ZAN_TAB_LIFECYCLE_H_
