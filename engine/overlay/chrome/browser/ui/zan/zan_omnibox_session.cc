#include "chrome/browser/ui/zan/zan_omnibox_session.h"

#include <set>
#include <utility>

#include "base/strings/utf_string_conversions.h"
#include "chrome/browser/autocomplete/chrome_autocomplete_provider_client.h"
#include "chrome/browser/autocomplete/chrome_autocomplete_scheme_classifier.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/zan/zan_omnibox_policy.h"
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
}

base::ListValue ZanOmniboxSession::Query(Profile* profile,
                                         const std::string& profile_id,
                                         uint64_t seq,
                                         const std::string& query,
                                         bool is_new_tab) {
  EnsureController(profile);
  if (!controller_) {
    return base::ListValue();
  }
  active_ = true;
  active_profile_id_ = profile_id;
  active_seq_ = seq;
  active_query_ = query;

  const metrics::OmniboxEventProto::PageClassification page_class =
      is_new_tab ? metrics::OmniboxEventProto::INSTANT_NTP_WITH_OMNIBOX_AS_STARTING_FOCUS
                 : metrics::OmniboxEventProto::OTHER;
  ChromeAutocompleteSchemeClassifier scheme_classifier(profile);
  AutocompleteInput input(base::UTF8ToUTF16(query), std::u16string::npos,
                          page_class, scheme_classifier);
  input.set_focus_type(query.empty()
                           ? metrics::OmniboxFocusType::INTERACTION_FOCUS
                           : metrics::OmniboxFocusType::INTERACTION_DEFAULT);
  input.set_prevent_inline_autocomplete(false);

  dispatching_query_ = true;
  controller_->Start(input);
  dispatching_query_ = false;
  return SerializeCurrentResult();
}

void ZanOmniboxSession::Stop() {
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
  active_ = false;
  active_profile_id_.clear();
  active_seq_ = 0;
  active_query_.clear();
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

}  // namespace zan
