#include "chrome/browser/ui/zan/zan_space_search.h"

#include <utility>

#include "base/strings/utf_string_conversions.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/search_engines/template_url_service_factory.h"
#include "chrome/browser/ui/zan/zan_space_search_policy.h"
#include "components/omnibox/browser/autocomplete_match.h"
#include "components/search_engines/template_url.h"
#include "components/search_engines/template_url_service.h"
#include "components/strings/grit/components_strings.h"
#include "ui/base/l10n/l10n_util.h"
#include "url/gurl.h"

namespace zan {

namespace {

SpaceEngineFacts FactsOf(const TemplateURLService& service,
                         const TemplateURL* engine) {
  return {
      .in_default_list = service.ShowInDefaultList(engine),
      .takes_terms = engine->SupportsReplacement(service.search_terms_data()),
      .by_post = !engine->search_url_post_params().empty(),
      .is_default = engine == service.GetDefaultSearchProvider(),
  };
}

TemplateURLService* ServiceForSpaces(Profile* profile) {
  TemplateURLService* service =
      profile ? TemplateURLServiceFactory::GetForProfile(profile) : nullptr;
  return service && SpacesMaySearchOnTheirOwn(
                        service->loaded(), service->is_default_search_managed())
             ? service
             : nullptr;
}

}  // namespace

base::ListValue SpaceSearchEngines(Profile* profile) {
  base::ListValue out;
  TemplateURLService* service = ServiceForSpaces(profile);
  if (!service) {
    return out;
  }
  for (const TemplateURL* engine : service->GetTemplateURLs()) {
    const SpaceEngineFacts facts = FactsOf(*service, engine);
    if (!IsSpaceEngine(facts)) {
      continue;
    }
    base::DictValue item;
    item.Set("id", engine->sync_guid());
    item.Set("name", base::UTF16ToUTF8(engine->short_name()));
    item.Set("default", facts.is_default);
    out.Append(std::move(item));
  }
  return out;
}

const TemplateURL* SpaceSearchEngine(Profile* profile,
                                     const std::string& engine_id) {
  if (engine_id.empty()) {
    return nullptr;
  }
  const TemplateURLService* service = ServiceForSpaces(profile);
  if (!service) {
    return nullptr;
  }
  const TemplateURL* engine = service->GetTemplateURLForGUID(engine_id);
  return engine && IsOwnSpaceEngine(FactsOf(*service, engine)) ? engine
                                                               : nullptr;
}

void SearchWithSpaceEngine(Profile* profile,
                           const std::string& engine_id,
                           AutocompleteMatch* match) {
  const TemplateURL* engine = SpaceSearchEngine(profile, engine_id);
  if (!engine) {
    return;
  }
  const TemplateURLService* service =
      TemplateURLServiceFactory::GetForProfile(profile);
  const TemplateURL* fallback = service->GetDefaultSearchProvider();
  if (!GoesToSpaceEngine(AutocompleteMatch::IsSearchType(match->type),
                         fallback != nullptr,
                         match->GetTemplateURL(service) == fallback)) {
    return;
  }
  // (a match kept from an earlier search may hold its address alone)
  std::u16string terms;
  if (match->search_terms_args) {
    terms = match->search_terms_args->search_terms;
  } else {
    fallback->ExtractSearchTermsFromURL(match->destination_url,
                                        service->search_terms_data(), &terms);
  }
  if (terms.empty()) {
    return;
  }
  GURL url(engine->url_ref().ReplaceSearchTerms(
      TemplateURLRef::SearchTermsArgs(terms), service->search_terms_data()));
  if (!url.is_valid()) {
    return;
  }
  match->destination_url = std::move(url);
  // (a row that says where it searches says the default's name)
  if (!match->description.empty()) {
    match->description = l10n_util::GetStringFUTF16(
        IDS_AUTOCOMPLETE_SEARCH_DESCRIPTION, engine->short_name());
  }
}

}  // namespace zan
