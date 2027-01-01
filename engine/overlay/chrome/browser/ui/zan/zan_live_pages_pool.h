#ifndef CHROME_BROWSER_UI_ZAN_ZAN_LIVE_PAGES_POOL_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_LIVE_PAGES_POOL_H_

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>

#include "base/callback_list.h"
#include "base/memory/memory_pressure_listener.h"
#include "base/memory/raw_ptr.h"
#include "base/supports_user_data.h"
#include "base/values.h"
#include "chrome/browser/ui/tabs/tab_strip_model_observer.h"
#include "chrome/browser/ui/zan/zan_live_pages_policy.h"
#include "chrome/browser/ui/zan/zan_session_placement.h"

class BrowserWindowInterface;
class GURL;
class Profile;
class TabStripModel;
namespace content {
class WebContents;
}

namespace zan {

void MarkWebContentsAsLivePageCompanion(BrowserWindowInterface* browser,
                                        content::WebContents* wc,
                                        const std::string& pin_id);
inline bool IsLivePageCompanionWebContents(const content::WebContents* wc) {
  return IsTabLivePageCompanion(wc);
}
bool IsSameOriginLivePageNavigation(const GURL& base_url,
                                    const GURL& target_url);
bool CloseLivePageCompanionTab(BrowserWindowInterface* browser,
                               TabStripModel* model,
                               int index,
                               bool unload_requested = false);
void SyncLivePagesFromStoreIfReady(Profile* profile,
                                   bool folders_loaded,
                                   bool profile_matches,
                                   const base::ListValue& folders,
                                   const base::ListValue& pinned_tabs);
bool TransferLivePageCompanionOnReplace(BrowserWindowInterface* browser,
                                        content::WebContents* old_wc,
                                        content::WebContents* new_wc);
bool HandleLivePageCompanionInserted(BrowserWindowInterface* target_browser,
                                     TabStripModel* model,
                                     content::WebContents* wc);
bool HandleLivePageCompanionInvoke(const std::string& method,
                                   base::DictValue* mutable_params,
                                   BrowserWindowInterface* browser,
                                   TabStripModel* model);

// Regular-Profile-only single-live WebContents pool (OTR/Guest get nullptr).
class ZanLivePagesPool final : public base::SupportsUserData::Data,
                               public base::MemoryPressureListener,
                               public TabStripModelObserver {
 public:
  enum class MountKind { kWarm, kOverlay, kSplit };

  static ZanLivePagesPool* Get(Profile* profile);
  static ZanLivePagesPool* GetIfExists(Profile* profile);

  explicit ZanLivePagesPool(Profile* profile);
  ZanLivePagesPool(const ZanLivePagesPool&) = delete;
  ZanLivePagesPool& operator=(const ZanLivePagesPool&) = delete;
  ~ZanLivePagesPool() override;

  base::CallbackListSubscription RegisterChangedCallback(
      base::RepeatingClosure cb);

  bool RegisterBrowser(BrowserWindowInterface* browser);
  void HandleCompanionInserted(BrowserWindowInterface* target_browser,
                               TabStripModel* model,
                               content::WebContents* wc);
  void SyncFromStore(const base::ListValue& folders,
                     const base::ListValue& pinned_tabs);
  std::string_view BindFolder(const std::string& folder_id);
  void UnbindFolder(bool user_initiated = true);
  void SetEnabled(bool enabled);
  void ParkWarm(const std::string& pin_id,
                std::unique_ptr<content::WebContents> wc);
  std::unique_ptr<content::WebContents> TakeWarm(const std::string& pin_id);
  void NoteMounted(const std::string& pin_id,
                   MountKind kind,
                   BrowserWindowInterface* browser,
                   content::WebContents* wc);
  void ClearMounted(const std::string& pin_id, const content::WebContents* wc);
  bool UnloadWarm(const std::string& pin_id);
  void UnloadAllWarm();

  bool IsPinInBoundFolder(const std::string& pin_id) const {
    return bound_pin_ids_.contains(pin_id);
  }
  bool HasLiveInstance(const std::string& pin_id) const;
  BrowserWindowInterface* FindMountedBrowser(const std::string& pin_id) const;
  std::optional<MountKind> GetMountKind(const std::string& pin_id) const;
  std::optional<std::string_view> FindBoundPinUrl(
      const std::string& pin_id) const;

  bool enabled() const { return enabled_; }
  int card_width_dip() const { return card_width_dip_; }
  const std::string& bound_folder_id() const { return bound_folder_id_; }

 private:
  class MountedObserver;
  struct Entry;
  struct BrowserReg {
    base::CallbackListSubscription close_sub;
    raw_ptr<TabStripModel> model = nullptr;
  };

  void OnSplitTabChanged(const SplitTabChange& change) override;
  void OnTabStripModelDestroyed(TabStripModel* model) override;
  void OnBrowserDidClose(BrowserWindowInterface* browser);
  void RebuildBoundPinsFromStore();
  void EnforceWarmLimit(size_t limit);
  void OnMemoryPressure(base::MemoryPressureLevel level) override;
  void NotifyChanged();

  raw_ptr<Profile> profile_;
  bool enabled_ = false;
  bool explicitly_unbound_ = false;
  int card_width_dip_ = kLivePagesCardDefaultWidthDip;
  std::string bound_folder_id_;
  uint64_t seq_ = 0;
  std::map<std::string, bool> store_folder_is_live_;
  std::map<std::string, std::set<std::string>> store_pins_by_folder_;
  std::map<std::string, std::string> store_pin_urls_;
  std::set<std::string> bound_pin_ids_;
  std::map<std::string, Entry> entries_;
  std::map<BrowserWindowInterface*, BrowserReg> browsers_;
  base::RepeatingClosureList changed_callbacks_;
  base::MemoryPressureListenerRegistration pressure_reg_;
};

}  // namespace zan
#endif  // CHROME_BROWSER_UI_ZAN_ZAN_LIVE_PAGES_POOL_H_
