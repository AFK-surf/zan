#ifndef CHROME_BROWSER_UI_ZAN_ZAN_LIVE_PAGES_POOL_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_LIVE_PAGES_POOL_H_

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "base/callback_list.h"
#include "base/functional/callback.h"
#include "base/memory/memory_pressure_listener.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "base/supports_user_data.h"
#include "base/values.h"
#include "chrome/browser/media/webrtc/media_stream_capture_indicator.h"
#include "chrome/browser/ui/tabs/tab_strip_model_observer.h"
#include "chrome/browser/ui/zan/zan_live_pages_policy.h"
#include "chrome/browser/ui/zan/zan_session_placement.h"

class BrowserWindowInterface;
class GURL;
class PrefRegistrySimple;
class Profile;
class TabStripModel;
namespace content {
class WebContents;
}

namespace zan {

inline constexpr char kLivePagesExplicitlyDisabledPref[] =
    "zan.live_pages.explicitly_disabled";

void RegisterLivePagesProfilePrefs(PrefRegistrySimple* registry);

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
void RestoreLivePageTabToSession(BrowserWindowInterface* browser,
                                 TabStripModel* model,
                                 content::WebContents* wc,
                                 bool already_inserted);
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
class ZanLivePagesPool final
    : public base::SupportsUserData::Data,
      public base::MemoryPressureListener,
      public TabStripModelObserver,
      public MediaStreamCaptureIndicator::Observer {
 public:
  enum class MountKind { kWarm, kOverlay, kSplit };
  using OpCallback = base::OnceCallback<void(std::string)>;

  struct BoundPinInfo {
    BoundPinInfo();
    BoundPinInfo(std::string id, std::string u, std::string t);
    BoundPinInfo(const BoundPinInfo&);
    BoundPinInfo(BoundPinInfo&&);
    BoundPinInfo& operator=(const BoundPinInfo&);
    BoundPinInfo& operator=(BoundPinInfo&&);
    ~BoundPinInfo();
    bool operator==(const BoundPinInfo&) const = default;
    std::string pin_id;
    std::string url;
    std::string title;
  };

  static ZanLivePagesPool* Get(Profile* profile);
  static ZanLivePagesPool* GetIfExists(Profile* profile);

  explicit ZanLivePagesPool(Profile* profile);
  ZanLivePagesPool(const ZanLivePagesPool&) = delete;
  ZanLivePagesPool& operator=(const ZanLivePagesPool&) = delete;
  ~ZanLivePagesPool() override;

  base::CallbackListSubscription RegisterChangedCallback(
      base::RepeatingClosure cb);
  base::CallbackListSubscription RegisterItemStateChangedCallback(
      base::RepeatingClosure cb);

  bool RegisterBrowser(BrowserWindowInterface* browser);
  void HandleCompanionInserted(BrowserWindowInterface* target_browser,
                               TabStripModel* model,
                               content::WebContents* wc);
  void SyncFromStore(const base::ListValue& folders,
                     const base::ListValue& pinned_tabs);
  void BindFolderAsync(const std::string& folder_id, OpCallback cb);
  void UnbindFolderAsync(bool user_initiated, OpCallback cb);
  void SetEnabled(bool enabled);
  void SetCardWidthDip(int width_dip);
  void NotifyOverlayStateChanged() { NotifyItemStateChanged(); }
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
  content::WebContents* FindMountedContents(const std::string& pin_id) const;
  std::optional<MountKind> GetMountKind(const std::string& pin_id) const;
  std::optional<std::string_view> FindBoundPinUrl(
      const std::string& pin_id) const;
  std::optional<std::string_view> FindBoundPinTitle(
      const std::string& pin_id) const;
  base::ListValue BuildItemsSnapshot(const std::string& overlay_pin_id,
                                     const std::string& split_pin_id) const;

  bool enabled() const { return bind_state_.enabled; }
  bool HasActiveBoundFolder() const {
    return bind_state_.enabled && !bind_state_.bound_folder_id.empty();
  }
  int card_width_dip() const { return card_width_dip_; }
  const std::string& bound_folder_id() const {
    return bind_state_.bound_folder_id;
  }
  const std::string& bound_folder_name() const { return bound_folder_name_; }

 private:
  class MountedObserver;
  struct Entry;
  struct StoreFolderMeta {
    bool is_live = false;
    bool live_pages = false;
    double updated_at_ms = 0.0;
    std::string name;
  };
  struct BrowserReg {
    base::CallbackListSubscription close_sub;
    raw_ptr<TabStripModel> model = nullptr;
  };
  enum class PendingOpKind { kBind, kUnbind };
  struct PendingOp {
    PendingOp();
    PendingOp(PendingOp&&);
    PendingOp& operator=(PendingOp&&);
    ~PendingOp();
    PendingOpKind kind = PendingOpKind::kBind;
    std::string folder_id;
    uint64_t intent_seq = 0;
    bool user_initiated = false;
    OpCallback cb;
  };

  void OnSplitTabChanged(const SplitTabChange& change) override;
  void OnTabStripModelDestroyed(TabStripModel* model) override;
  void OnBrowserDidClose(BrowserWindowInterface* browser);
  void OnIsCapturingVideoChanged(content::WebContents* wc, bool) override;
  void OnIsCapturingAudioChanged(content::WebContents* wc, bool) override;
  void OnIsBeingMirroredChanged(content::WebContents* wc, bool) override;
  void OnIsCapturingTabChanged(content::WebContents* wc, bool) override;
  void OnIsCapturingWindowChanged(content::WebContents* wc, bool) override;
  void OnIsCapturingDisplayChanged(content::WebContents* wc, bool) override;
  void OnMediaCaptureChanged(content::WebContents* wc);
  void RebuildBoundPinsFromStore();
  void SyncFromStoreImpl(const base::ListValue& folders,
                         const base::ListValue& pinned_tabs,
                         bool cleanup_losers,
                         bool from_reload);
  void QueuePendingOp(PendingOp op);
  void DrainQueuedOp();
  void StartBindWrite(const std::string& folder_id,
                      uint64_t intent_seq,
                      OpCallback cb);
  void StartUnbindWrite(bool user_initiated,
                        uint64_t intent_seq,
                        OpCallback cb);
  void WriteFolderFlagsPatch(const std::string& bind_folder_id,
                             const std::vector<std::string>& clear_folder_ids,
                             const std::string& expect_winner_id,
                             base::OnceCallback<void(bool, std::string)> cb);
  void CommitBindWrite(std::string folder_id,
                       std::vector<std::string> cleared_ids,
                       uint64_t intent_seq,
                       OpCallback cb,
                       bool ok,
                       std::string error);
  void CommitUnbindWrite(std::vector<std::string> cleared_ids,
                         bool user_initiated,
                         uint64_t intent_seq,
                         OpCallback cb,
                         bool ok,
                         std::string error);
  void CommitCleanupWrite(std::vector<std::string> cleared_ids,
                          bool ok,
                          std::string error);
  void ReloadFromStoreAndDrain();
  void PersistExplicitlyDisabled();
  void EnforceWarmLimit(size_t limit);
  void OnMemoryPressure(base::MemoryPressureLevel level) override;
  void NotifyChanged();
  void NotifyItemStateChanged();

  raw_ptr<Profile> profile_;
  bool destroying_ = false;
  LivePagesBindIntentState bind_state_;
  bool pending_write_ = false;
  std::optional<PendingOp> queued_op_;
  int card_width_dip_ = kLivePagesCardDefaultWidthDip;
  std::string bound_folder_name_;
  bool last_notified_enabled_ = false;
  std::string last_notified_bound_id_;
  std::string last_notified_folder_name_;
  std::vector<BoundPinInfo> last_notified_pins_;
  uint64_t seq_ = 0;
  std::map<std::string, StoreFolderMeta> store_folders_;
  std::map<std::string, std::vector<BoundPinInfo>> store_pins_by_folder_;
  std::set<std::string> bound_pin_ids_;
  std::vector<BoundPinInfo> bound_pins_;
  std::map<std::string, Entry> entries_;
  std::map<BrowserWindowInterface*, BrowserReg> browsers_;
  base::RepeatingClosureList changed_callbacks_;
  base::RepeatingClosureList item_state_callbacks_;
  base::MemoryPressureListenerRegistration pressure_reg_;
  scoped_refptr<MediaStreamCaptureIndicator> media_indicator_;
  base::ScopedObservation<MediaStreamCaptureIndicator,
                          MediaStreamCaptureIndicator::Observer>
      media_obs_{this};
  base::WeakPtrFactory<ZanLivePagesPool> weak_{this};
};

}  // namespace zan
#endif  // CHROME_BROWSER_UI_ZAN_ZAN_LIVE_PAGES_POOL_H_
