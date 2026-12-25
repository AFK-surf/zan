#include "chrome/browser/ui/zan/zan_omnibox_session.h"

#include <set>
#include <utility>
#include <vector>

#include "base/auto_reset.h"
#include "base/functional/bind.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/time/time.h"
#include "chrome/browser/autocomplete/chrome_autocomplete_provider_client.h"
#include "chrome/browser/autocomplete/chrome_autocomplete_scheme_classifier.h"
#include "chrome/browser/history/history_service_factory.h"
#include "chrome/browser/history/top_sites_factory.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/search_engines/template_url_service_factory.h"
#include "chrome/browser/ui/zan/zan_arc_import_proprietary.h"
#include "chrome/browser/ui/zan/zan_omnibox_policy.h"
#include "chrome/browser/ui/zan/zan_space_search.h"
#include "chrome/browser/ui/zan/zan_space_search_policy.h"
#include "components/history/core/browser/history_service.h"
#include "components/history/core/browser/top_sites.h"
#include "components/keyed_service/core/service_access_type.h"
#include "components/search_engines/template_url.h"
#include "components/search_engines/template_url_service.h"
#include "components/omnibox/browser/autocomplete_classifier.h"
#include "components/omnibox/browser/autocomplete_controller_config.h"
#include "components/omnibox/browser/autocomplete_enums.h"
#include "components/omnibox/browser/autocomplete_input.h"
#include "components/omnibox/browser/autocomplete_match.h"
#include "components/omnibox/browser/autocomplete_result.h"
#include "third_party/metrics_proto/omnibox_event.pb.h"
#include "third_party/metrics_proto/omnibox_focus_type.pb.h"

namespace zan {

namespace {
constexpr size_t kMaxOmniboxMatches = 8;

// What is typed goes to the Profile's default engine for suggestions as it is
// typed. In a Space that searches with another engine it is not sent there.
class SpaceProviderClient : public ChromeAutocompleteProviderClient {
 public:
  SpaceProviderClient(Profile* profile, bool own_engine)
      : ChromeAutocompleteProviderClient(profile), own_engine_(own_engine) {}

  bool SearchSuggestEnabled() const override {
    return MaySuggestFromDefault(
        own_engine_, ChromeAutocompleteProviderClient::SearchSuggestEnabled());
  }

 private:
  const bool own_engine_;
};
}  // namespace

ZanOmniboxSession::ZanOmniboxSession(ResultsCallback on_results)
    : on_results_(std::move(on_results)) {}

ZanOmniboxSession::~ZanOmniboxSession() {
  Reset();
}

void ZanOmniboxSession::EnsureController(Profile* profile,
                                         const std::string& space_engine) {
  if (!profile) {
    Reset();
    return;
  }
  // (an engine that stands for the Profile's default counts as none)
  const std::string own_engine =
      SpaceSearchEngine(profile, space_engine) ? space_engine : std::string();
  if (controller_ && profile_ == profile && space_engine_ == own_engine) {
    return;
  }
  Reset();
  space_engine_ = own_engine;
  AutocompleteControllerConfig config;
  config.provider_types = AutocompleteClassifier::DefaultOmniboxProviders();
  config.show_iph_matches = false;
  controller_ = std::make_unique<AutocompleteController>(
      std::make_unique<SpaceProviderClient>(profile, !space_engine_.empty()),
      config);
  observation_.Observe(controller_.get());
  profile_observation_.Observe(profile);
  profile_ = profile;
  arc::assets::RepairSearch(profile);
}

base::ListValue ZanOmniboxSession::Query(Profile* profile,
                                         const std::string& profile_id,
                                         const std::string& space_engine,
                                         uint64_t seq,
                                         const std::string& query,
                                         bool is_new_tab) {
  top_sites_weak_factory_.InvalidateWeakPtrs();
  history_task_tracker_.TryCancelAll();
  last_emitted_empty_rows_.clear();
  received_live_history_empty_rows_ = false;
  EnsureController(profile, space_engine);
  if (!controller_) {
    return base::ListValue();
  }
  active_ = true;
  active_profile_id_ = profile_id;
  active_seq_ = seq;
  active_query_ = query;

  std::string trimmed;
  base::TrimWhitespaceASCII(query, base::TRIM_ALL, &trimmed);
  if (trimmed.empty()) {
    base::AutoReset<bool> dispatching(&dispatching_query_, true);
    controller_->Stop(AutocompleteStopReason::kClobbered);
    scoped_refptr<history::TopSites> top_sites =
        TopSitesFactory::GetForProfile(profile);
    if (!top_sites) {
      return base::ListValue();
    }
    std::set<std::string> prepopulated_urls;
    for (const history::PrepopulatedPage& page :
         top_sites->GetPrepopulatedPages()) {
      if (page.most_visited.url.is_valid()) {
        prepopulated_urls.insert(page.most_visited.url.spec());
      }
    }
    std::vector<ZanTopSiteRow> sync_rows;
    {
      base::AutoReset<raw_ptr<std::vector<ZanTopSiteRow>>> sync_guard(
          &sync_top_sites_rows_out_, &sync_rows);
      top_sites->GetMostVisitedURLs(base::BindOnce(
          &ZanOmniboxSession::OnTopSitesAvailable,
          top_sites_weak_factory_.GetWeakPtr(), profile_id, seq,
          prepopulated_urls));
    }
    last_emitted_empty_rows_ = sync_rows;

    // Off-the-record profiles must never query the original profile's history
    // (HistoryServiceFactory redirects OTR to original), and shutting-down
    // profiles must not schedule backend tasks.
    if (!profile->IsOffTheRecord() && !profile->ShutdownStarted()) {
      if (history::HistoryService* history_service =
              HistoryServiceFactory::GetForProfile(
                  profile, ServiceAccessType::IMPLICIT_ACCESS)) {
        const int request_count =
            static_cast<int>(kMaxOmniboxMatches * 3) +
            top_sites->NumBlockedSites();
        history_service->QueryMostVisitedURLs(
            request_count,
            base::BindOnce(&ZanOmniboxSession::OnHistoryMostVisitedAvailable,
                           top_sites_weak_factory_.GetWeakPtr(), profile_id,
                           seq, std::move(prepopulated_urls), sync_rows),
            &history_task_tracker_);
      }
    }
    return SerializeTopSiteRows(sync_rows);
  }

  const metrics::OmniboxEventProto::PageClassification page_class =
      is_new_tab ? metrics::OmniboxEventProto::INSTANT_NTP_WITH_OMNIBOX_AS_STARTING_FOCUS
                 : metrics::OmniboxEventProto::OTHER;
  ChromeAutocompleteSchemeClassifier scheme_classifier(profile);
  AutocompleteInput input(base::UTF8ToUTF16(query), std::u16string::npos,
                          page_class, scheme_classifier);
  input.set_focus_type(metrics::OmniboxFocusType::INTERACTION_DEFAULT);
  input.set_prevent_inline_autocomplete(false);

  dispatching_query_ = true;
  controller_->Start(input);
  dispatching_query_ = false;
  return SerializeCurrentResult();
}

void ZanOmniboxSession::Stop() {
  top_sites_weak_factory_.InvalidateWeakPtrs();
  history_task_tracker_.TryCancelAll();
  last_emitted_empty_rows_.clear();
  received_live_history_empty_rows_ = false;
  active_ = false;
  active_seq_ = 0;
  active_query_.clear();
  if (controller_) {
    // M159 documents AutocompleteStopReason::kClobbered as closing the popup
    // and clearing the current result set (whereas kInteraction retains them).
    controller_->Stop(AutocompleteStopReason::kClobbered);
  }
}

void ZanOmniboxSession::Reset() {
  top_sites_weak_factory_.InvalidateWeakPtrs();
  history_task_tracker_.TryCancelAll();
  last_emitted_empty_rows_.clear();
  received_live_history_empty_rows_ = false;
  active_ = false;
  active_profile_id_.clear();
  active_seq_ = 0;
  active_query_.clear();
  last_top_sites_sync_ = base::TimeTicks();
  sync_top_sites_rows_out_ = nullptr;
  observation_.Reset();
  profile_observation_.Reset();
  if (controller_) {
    controller_->Stop(AutocompleteStopReason::kClobbered);
    controller_.reset();
  }
  profile_ = nullptr;
}

void ZanOmniboxSession::OnProfileWillBeDestroyed(Profile* /*profile*/) {
  Reset();
}

void ZanOmniboxSession::OnResultChanged(AutocompleteController* controller,
                                        bool /*default_match_changed*/) {
  if (!active_ || dispatching_query_ || !controller ||
      controller != controller_.get() || !on_results_) {
    return;
  }
  on_results_.Run(active_profile_id_, active_seq_, active_query_,
                  SerializeCurrentResult());
}

base::ListValue ZanOmniboxSession::SerializeCurrentResult() const {
  base::ListValue out;
  if (!controller_) {
    return out;
  }
  std::set<std::string> seen_urls;
  const AutocompleteResult& res = controller_->result();
  for (const AutocompleteMatch& found : res) {
    if (out.size() >= kMaxOmniboxMatches) {
      break;
    }
    AutocompleteMatch match = found;
    SearchWithSpaceEngine(profile_, space_engine_, &match);
    const bool valid_url = match.destination_url.is_valid() &&
                           !match.destination_url.is_empty();
    const ZanOmniMatchKind kind = ClassifyOmniboxMatchType(
        static_cast<int>(match.type),
        AutocompleteMatch::IsSearchType(match.type), valid_url);
    if (kind == ZanOmniMatchKind::kSkip) {
      continue;
    }
    const std::string url_spec = match.destination_url.spec();
    if (!seen_urls.insert(url_spec).second) {
      continue;
    }
    const std::string contents = base::UTF16ToUTF8(match.contents);
    const std::string description = base::UTF16ToUTF8(match.description);
    auto [title, subtitle] = FormatOmniboxRowTitleAndSubtitle(
        kind, contents, description, url_spec);

    base::DictValue item;
    item.Set("category", std::string(ZanOmniMatchCategoryName(kind)));
    item.Set("title", std::move(title));
    item.Set("url", url_spec);
    item.Set("subtitle", std::move(subtitle));
    item.Set("fillIntoEdit", base::UTF16ToUTF8(match.fill_into_edit));
    item.Set("inlineAutocompletion",
             base::UTF16ToUTF8(match.inline_autocompletion));
    item.Set("allowedToBeDefaultMatch", match.allowed_to_be_default_match);
    item.Set("relevance", match.relevance);
    out.Append(std::move(item));
  }
  return out;
}

bool ZanOmniboxSession::IsSearchResultsPage(const GURL& url) const {
  const TemplateURLService* service =
      profile_ ? TemplateURLServiceFactory::GetForProfile(profile_) : nullptr;
  if (!service) {
    return false;
  }
  const TemplateURL* own = SpaceSearchEngine(profile_, space_engine_);
  return service->IsSearchResultsPageFromDefaultSearchProvider(url) ||
         (own && own->IsSearchURL(url, service->search_terms_data()));
}

std::vector<ZanTopSiteRow> ZanOmniboxSession::BuildTopSiteRows(
    const history::MostVisitedURLList& urls,
    const std::set<std::string>& prepopulated_urls,
    history::TopSites* top_sites) const {
  std::vector<ZanTopSiteEntry> entries;
  entries.reserve(urls.size());
  for (const history::MostVisitedURL& mv : urls) {
    if (!mv.url.is_valid() || mv.url.is_empty()) {
      continue;
    }
    if (top_sites && top_sites->IsBlocked(mv.url)) {
      continue;
    }
    const std::string spec = mv.url.spec();
    const bool is_prepopulated = prepopulated_urls.contains(spec);
    const bool is_srp = IsSearchResultsPage(mv.url);
    entries.push_back(ZanTopSiteEntry{
        .url = spec,
        .title = base::UTF16ToUTF8(mv.title),
        .is_prepopulated = is_prepopulated,
        .is_default_search_results_page = is_srp,
    });
  }
  return FilterAndFormatTopSites(entries, kMaxOmniboxMatches);
}

base::ListValue ZanOmniboxSession::SerializeTopSiteRows(
    const std::vector<ZanTopSiteRow>& rows) {
  base::ListValue out;
  int relevance = 1400;
  for (const ZanTopSiteRow& row : rows) {
    base::DictValue item;
    item.Set("category", row.category);
    item.Set("title", row.title);
    item.Set("url", row.url);
    item.Set("subtitle", row.subtitle);
    item.Set("fillIntoEdit", row.url);
    item.Set("inlineAutocompletion", "");
    item.Set("allowedToBeDefaultMatch", false);
    item.Set("relevance", relevance);
    relevance -= 10;
    out.Append(std::move(item));
  }
  return out;
}

void ZanOmniboxSession::PublishEmptyRowsIfChanged(
    std::vector<ZanTopSiteRow> rows) {
  if (AreTopSiteRowsEquivalent(rows, last_emitted_empty_rows_)) {
    return;
  }
  last_emitted_empty_rows_ = std::move(rows);
  if (on_results_) {
    on_results_.Run(active_profile_id_, active_seq_, active_query_,
                    SerializeTopSiteRows(last_emitted_empty_rows_));
  }
}

void ZanOmniboxSession::OnTopSitesAvailable(
    const std::string& profile_id,
    uint64_t seq,
    std::set<std::string> prepopulated_urls,
    const history::MostVisitedURLList& urls) {
  if (!active_ || !profile_ ||
      !ShouldAcceptOmniboxResult(active_profile_id_, profile_id, active_seq_,
                                 seq)) {
    return;
  }
  scoped_refptr<history::TopSites> top_sites =
      TopSitesFactory::GetForProfile(profile_);
  std::vector<ZanTopSiteRow> rows =
      BuildTopSiteRows(urls, prepopulated_urls, top_sites.get());
  if (dispatching_query_ && sync_top_sites_rows_out_) {
    *sync_top_sites_rows_out_ = std::move(rows);
    return;
  }
  if (!ShouldApplyAsyncTopSitesResult(received_live_history_empty_rows_)) {
    return;
  }
  if (!rows.empty()) {
    PublishEmptyRowsIfChanged(std::move(rows));
  }
}

void ZanOmniboxSession::OnHistoryMostVisitedAvailable(
    const std::string& profile_id,
    uint64_t seq,
    std::set<std::string> prepopulated_urls,
    std::vector<ZanTopSiteRow> sync_top_sites_rows,
    history::MostVisitedURLList urls) {
  if (!active_ || !profile_ ||
      !ShouldAcceptOmniboxResult(active_profile_id_, profile_id, active_seq_,
                                 seq)) {
    return;
  }
  scoped_refptr<history::TopSites> top_sites =
      TopSitesFactory::GetForProfile(profile_);
  std::vector<ZanTopSiteRow> live_rows =
      BuildTopSiteRows(urls, prepopulated_urls, top_sites.get());
  if (top_sites) {
    const base::TimeTicks now = base::TimeTicks::Now();
    const int64_t elapsed_seconds =
        last_top_sites_sync_.is_null()
            ? -1
            : (now - last_top_sites_sync_).InSeconds();
    if (ShouldTriggerTopSitesSync(
            !AreTopSiteRowsEquivalent(live_rows, sync_top_sites_rows),
            top_sites->loaded(), elapsed_seconds)) {
      last_top_sites_sync_ = now;
      top_sites->SyncWithHistory();
    }
  }
  if (live_rows.size() >= kMaxOmniboxMatches || profile_->IsOffTheRecord() ||
      profile_->ShutdownStarted()) {
    received_live_history_empty_rows_ = true;
    PublishEmptyRowsIfChanged(std::move(live_rows));
    return;
  }
  history::HistoryService* history_service =
      HistoryServiceFactory::GetForProfile(profile_,
                                           ServiceAccessType::IMPLICIT_ACCESS);
  if (!history_service) {
    received_live_history_empty_rows_ = true;
    PublishEmptyRowsIfChanged(std::move(live_rows));
    return;
  }
  history::QueryOptions options;
  options.SetRecentDayRange(90);
  options.max_count = 1000;
  options.duplicate_policy = history::QueryOptions::REMOVE_ALL_DUPLICATES;
  options.policy_for_404_visits = history::VisitQuery404sPolicy::kExclude404s;
  history_service->QueryHistory(
      std::u16string(), options,
      base::BindOnce(&ZanOmniboxSession::OnHistoryFallbackAvailable,
                     top_sites_weak_factory_.GetWeakPtr(), profile_id, seq,
                     std::move(prepopulated_urls), std::move(live_rows)),
      &history_task_tracker_);
}

void ZanOmniboxSession::OnHistoryFallbackAvailable(
    const std::string& profile_id,
    uint64_t seq,
    std::set<std::string> prepopulated_urls,
    std::vector<ZanTopSiteRow> live_rows,
    history::QueryResults results) {
  if (!active_ || !profile_ ||
      !ShouldAcceptOmniboxResult(active_profile_id_, profile_id, active_seq_,
                                 seq)) {
    return;
  }
  scoped_refptr<history::TopSites> top_sites =
      TopSitesFactory::GetForProfile(profile_);
  std::vector<ZanHistoryFallbackEntry> fallback_entries;
  fallback_entries.reserve(results.size());
  for (const history::URLResult& r : results) {
    if (!r.url().is_valid() || r.url().is_empty()) {
      continue;
    }
    const std::string spec = r.url().spec();
    const bool is_prepopulated = prepopulated_urls.contains(spec);
    const bool is_srp = IsSearchResultsPage(r.url());
    const bool is_blocked = top_sites && top_sites->IsBlocked(r.url());
    fallback_entries.push_back(ZanHistoryFallbackEntry{
        .url = spec,
        .title = base::UTF16ToUTF8(r.title()),
        .visit_count = r.visit_count(),
        .typed_count = r.typed_count(),
        .last_visit_us =
            r.visit_time().ToDeltaSinceWindowsEpoch().InMicroseconds(),
        .is_prepopulated = is_prepopulated,
        .is_default_search_results_page = is_srp,
        .is_blocked = is_blocked,
    });
  }
  std::vector<ZanTopSiteRow> merged_rows = MergeTopSitesWithHistoryFallback(
      live_rows, fallback_entries,
      base::Time::Now().ToDeltaSinceWindowsEpoch().InMicroseconds(),
      kMaxOmniboxMatches);
  received_live_history_empty_rows_ = true;
  PublishEmptyRowsIfChanged(std::move(merged_rows));
}

}  // namespace zan
