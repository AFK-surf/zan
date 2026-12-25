#ifndef CHROME_BROWSER_UI_ZAN_ZAN_OMNIBOX_SESSION_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_OMNIBOX_SESSION_H_

#include <cstdint>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "base/task/cancelable_task_tracker.h"
#include "base/time/time.h"
#include "base/values.h"
#include "chrome/browser/profiles/profile_observer.h"
#include "chrome/browser/ui/zan/zan_omnibox_policy.h"
#include "components/history/core/browser/history_types.h"
#include "components/omnibox/browser/autocomplete_controller.h"

class GURL;
class Profile;

namespace history {
class TopSites;
}  // namespace history

namespace zan {

// Manages a single window's live Chromium `AutocompleteController` instance
// scoped strictly to the active `Profile*`. Rebuilds cleanly on Profile switch
// and stops all async providers on overlay close or teardown.
class ZanOmniboxSession : public AutocompleteController::Observer,
                          public ProfileObserver {
 public:
  using ResultsCallback = base::RepeatingCallback<void(
      const std::string& profile_id,
      uint64_t seq,
      const std::string& query,
      base::ListValue matches)>;

  explicit ZanOmniboxSession(ResultsCallback on_results);
  ZanOmniboxSession(const ZanOmniboxSession&) = delete;
  ZanOmniboxSession& operator=(const ZanOmniboxSession&) = delete;
  ~ZanOmniboxSession() override;

  // Starts a new synchronous + asynchronous autocomplete query for `profile`.
  // Returns the synchronous snapshot of matches available immediately.
  // `space_engine`: the engine the window's Space searches with
  // (zan_space_search.h), "" for the Profile's default.
  base::ListValue Query(Profile* profile,
                        const std::string& profile_id,
                        const std::string& space_engine,
                        uint64_t seq,
                        const std::string& query,
                        bool is_new_tab);

  // Stops in-flight providers and clears active session metadata.
  void Stop();

  // Destroys the controller immediately (call before Profile teardown/switch).
  void Reset();

  // AutocompleteController::Observer:
  void OnResultChanged(AutocompleteController* controller,
                       bool default_match_changed) override;

  // ProfileObserver:
  void OnProfileWillBeDestroyed(Profile* profile) override;

 private:
  void EnsureController(Profile* profile, const std::string& space_engine);
  bool IsSearchResultsPage(const GURL& url) const;
  base::ListValue SerializeCurrentResult() const;
  std::vector<ZanTopSiteRow> BuildTopSiteRows(
      const history::MostVisitedURLList& urls,
      const std::set<std::string>& prepopulated_urls,
      history::TopSites* top_sites) const;
  static base::ListValue SerializeTopSiteRows(
      const std::vector<ZanTopSiteRow>& rows);
  void PublishEmptyRowsIfChanged(std::vector<ZanTopSiteRow> rows);
  void OnTopSitesAvailable(const std::string& profile_id,
                           uint64_t seq,
                           std::set<std::string> prepopulated_urls,
                           const history::MostVisitedURLList& urls);
  void OnHistoryMostVisitedAvailable(
      const std::string& profile_id,
      uint64_t seq,
      std::set<std::string> prepopulated_urls,
      std::vector<ZanTopSiteRow> sync_top_sites_rows,
      history::MostVisitedURLList urls);
  void OnHistoryFallbackAvailable(const std::string& profile_id,
                                  uint64_t seq,
                                  std::set<std::string> prepopulated_urls,
                                  std::vector<ZanTopSiteRow> live_rows,
                                  history::QueryResults results);

  ResultsCallback on_results_;
  raw_ptr<Profile> profile_ = nullptr;
  base::ScopedObservation<Profile, ProfileObserver> profile_observation_{this};
  std::unique_ptr<AutocompleteController> controller_;
  base::ScopedObservation<AutocompleteController,
                          AutocompleteController::Observer>
      observation_{this};

  bool active_ = false;
  bool dispatching_query_ = false;
  bool received_live_history_empty_rows_ = false;
  raw_ptr<std::vector<ZanTopSiteRow>> sync_top_sites_rows_out_ = nullptr;
  std::vector<ZanTopSiteRow> last_emitted_empty_rows_;
  std::string active_profile_id_;
  uint64_t active_seq_ = 0;
  std::string active_query_;
  std::string space_engine_;
  base::TimeTicks last_top_sites_sync_;
  base::CancelableTaskTracker history_task_tracker_;
  base::WeakPtrFactory<ZanOmniboxSession> top_sites_weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_OMNIBOX_SESSION_H_
