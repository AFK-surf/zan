#include "chrome/browser/ui/zan/zan_omnibox_session.h"

#include <set>
#include <utility>
#include <vector>

#include "base/auto_reset.h"
#include "base/functional/bind.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "chrome/browser/autocomplete/chrome_autocomplete_provider_client.h"
#include "chrome/browser/autocomplete/chrome_autocomplete_scheme_classifier.h"
#include "chrome/browser/history/top_sites_factory.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/search_engines/template_url_service_factory.h"
#include "chrome/browser/ui/zan/zan_arc_import_proprietary.h"
#include "chrome/browser/ui/zan/zan_omnibox_policy.h"
#include "components/history/core/browser/top_sites.h"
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
}  // namespace

ZanOmniboxSession::ZanOmniboxSession(ResultsCallback on_results)
    : on_results_(std::move(on_results)) {}

ZanOmniboxSession::~ZanOmniboxSession() {
  Reset();
}

void ZanOmniboxSession::EnsureController(Profile* profile) {
  if (!profile) {
    Reset();
    return;
  }
  if (controller_ && profile_ == profile) {
    return;
  }
  Reset();
  AutocompleteControllerConfig config;
  config.provider_types = AutocompleteClassifier::DefaultOmniboxProviders();
  config.show_iph_matches = false;
  controller_ = std::make_unique<AutocompleteController>(
      std::make_unique<ChromeAutocompleteProviderClient>(profile), config);
  observation_.Observe(controller_.get());
  profile_observation_.Observe(profile);
  profile_ = profile;
  arc::assets::RepairSearch(profile);
}

base::ListValue ZanOmniboxSession::Query(Profile* profile,
                                         const std::string& profile_id,
                                         uint64_t seq,
                                         const std::string& query,
                                         bool is_new_tab) {
  top_sites_weak_factory_.InvalidateWeakPtrs();
  EnsureController(profile);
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
    base::ListValue sync_out;
    base::AutoReset<raw_ptr<base::ListValue>> sync_guard(&sync_top_sites_out_,
                                                         &sync_out);
    top_sites->GetMostVisitedURLs(base::BindOnce(
        &ZanOmniboxSession::OnTopSitesAvailable,
        top_sites_weak_factory_.GetWeakPtr(), profile_id, seq,
        std::move(prepopulated_urls)));
    return sync_out;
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
  active_ = false;
  active_profile_id_.clear();
  active_seq_ = 0;
  active_query_.clear();
  sync_top_sites_out_ = nullptr;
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
  for (const AutocompleteMatch& match : res) {
    if (out.size() >= kMaxOmniboxMatches) {
      break;
    }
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

base::ListValue ZanOmniboxSession::SerializeTopSites(
    const history::MostVisitedURLList& urls,
    const std::set<std::string>& prepopulated_urls) const {
  TemplateURLService* template_url_service =
      profile_ ? TemplateURLServiceFactory::GetForProfile(profile_) : nullptr;
  std::vector<ZanTopSiteEntry> entries;
  entries.reserve(urls.size());
  for (const history::MostVisitedURL& mv : urls) {
    if (!mv.url.is_valid() || mv.url.is_empty()) {
      continue;
    }
    const std::string spec = mv.url.spec();
    const bool is_prepopulated = prepopulated_urls.contains(spec);
    const bool is_srp =
        template_url_service &&
        template_url_service->IsSearchResultsPageFromDefaultSearchProvider(
            mv.url);
    entries.push_back(ZanTopSiteEntry{
        .url = spec,
        .title = base::UTF16ToUTF8(mv.title),
        .is_prepopulated = is_prepopulated,
        .is_default_search_results_page = is_srp,
    });
  }
  const std::vector<ZanTopSiteRow> rows =
      FilterAndFormatTopSites(entries, kMaxOmniboxMatches);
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

void ZanOmniboxSession::OnTopSitesAvailable(
    const std::string& profile_id,
    uint64_t seq,
    std::set<std::string> prepopulated_urls,
    const history::MostVisitedURLList& urls) {
  if (!active_ ||
      !ShouldAcceptOmniboxResult(active_profile_id_, profile_id, active_seq_,
                                 seq)) {
    return;
  }
  base::ListValue matches = SerializeTopSites(urls, prepopulated_urls);
  if (dispatching_query_ && sync_top_sites_out_) {
    *sync_top_sites_out_ = std::move(matches);
    return;
  }
  if (on_results_) {
    on_results_.Run(active_profile_id_, active_seq_, active_query_,
                    std::move(matches));
  }
}

}  // namespace zan
