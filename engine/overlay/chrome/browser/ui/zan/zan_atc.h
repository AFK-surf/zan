#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ATC_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ATC_H_

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/callback_list.h"
#include "base/containers/flat_map.h"
#include "base/files/file_path.h"
#include "base/memory/weak_ptr.h"
#include "base/no_destructor.h"
#include "base/values.h"
#include "chrome/browser/ui/zan/zan_atc_matcher.h"
#include "url/gurl.h"

class BrowserWindowInterface;
class Profile;
class ScopedKeepAlive;

namespace zan {

struct AtcRouteTarget {
  std::string rule_id;
  std::string pattern;
  std::string space_id;
  std::string profile_id;
};

struct PendingRoutedSpace {
  std::string space_id;
  std::string profile_id;
  int tab_id = 0;
  bool activate_space = true;
};

// Process-wide Air Traffic Control (ATC) router.
// Subscribes to ZanSharedStore `global.json` (`atcRules` + `spaces`), hooks
// `zan::RegisterExternalUrlRouter`, and routes matching external HTTP(S) links
// into the target Space/Profile inside a live Route D ZanWindowGroup (or opens
// a new Host window directly in the target Profile when zero windows are open,
// with safe non-dropping fallback if an async Profile load fails).
class ZanAtcRouter {
 public:
  using SpaceRoutedCallbackList =
      base::RepeatingCallbackList<void(BrowserWindowInterface* host,
                                       const std::string& space_id,
                                       const std::string& profile_id,
                                       int tab_id,
                                       bool activate_space)>;

  static ZanAtcRouter* GetInstance();

  // Ensures the router is subscribed to ZanSharedStore and registered with
  // zan_hooks. Safe to call multiple times (idempotent).
  void EnsureInitialized();

  // Matches `url` against enabled ATC rules and resolves target Space/Profile.
  std::optional<AtcRouteTarget> ResolveRoute(const GURL& url) const;

  // Routes `url` if it matches an enabled ATC rule whose target Profile is
  // registered, non-omitted, non-Guest, and not deleting. Returns true when
  // ATC consumes the URL.
  bool TryRouteExternalUrl(const GURL& url,
                           BrowserWindowInterface* source_browser,
                           bool is_untrusted_launch,
                           bool open_in_background = false);

  // Consumes a pending Space routing intent attached to a newly created Host
  // window (e.g. cold-start or 0-window launch where the sidebar attaches after
  // OpenInNewHostWindow returns).
  std::optional<PendingRoutedSpace> TakePendingRoutedSpace(
      const BrowserWindowInterface* host);

  base::CallbackListSubscription RegisterSpaceRoutedCallback(
      SpaceRoutedCallbackList::CallbackType callback);

 private:
  friend class base::NoDestructor<ZanAtcRouter>;
  ZanAtcRouter();
  ~ZanAtcRouter();

  void LoadInitialRulesSync();
  void RefreshFromStore();
  void OnStoreRead(uint64_t seq, base::DictValue state);
  void ApplyGlobalPatch(const base::DictValue& global, bool replace_missing);
  void RecordPendingRoutedSpace(const BrowserWindowInterface* host,
                                const std::string& space_id,
                                const std::string& profile_id,
                                int tab_id,
                                bool activate_space);
  bool RouteIntoHost(BrowserWindowInterface* host,
                     Profile* target_profile,
                     const AtcRouteTarget& target,
                     const GURL& url,
                     bool is_untrusted_launch,
                     bool open_in_background);
  bool OpenInNewHostWindow(Profile* target_profile,
                           const AtcRouteTarget& target,
                           const GURL& url,
                           bool is_untrusted_launch);
  void OpenFallbackUrl(const GURL& url,
                       bool is_untrusted_launch,
                       bool open_in_background,
                       const base::FilePath& fallback_profile_path,
                       bool allow_async_reload);
  void OnTargetProfileLoaded(AtcRouteTarget target,
                             GURL url,
                             bool is_untrusted_launch,
                             bool open_in_background,
                             base::FilePath fallback_profile_path,
                             std::unique_ptr<ScopedKeepAlive> keep_alive,
                             Profile* loaded_profile);
  void OnFallbackProfileLoaded(GURL url,
                               bool is_untrusted_launch,
                               bool open_in_background,
                               std::unique_ptr<ScopedKeepAlive> keep_alive,
                               Profile* loaded_profile);

  bool initialized_ = false;
  bool has_initial_load_ = false;
  uint64_t read_seq_ = 0;
  std::vector<AtcRule> rules_;
  base::flat_map<std::string, std::string> space_to_profile_;
  base::flat_map<const BrowserWindowInterface*, PendingRoutedSpace>
      pending_routed_spaces_;
  base::CallbackListSubscription store_subscription_;
  SpaceRoutedCallbackList space_routed_callbacks_;
  base::WeakPtrFactory<ZanAtcRouter> weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ATC_H_
