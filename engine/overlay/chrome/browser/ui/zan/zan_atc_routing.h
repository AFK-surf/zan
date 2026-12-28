#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ATC_ROUTING_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ATC_ROUTING_H_

#include <string>
#include <vector>

#include "base/functional/bind.h"
#include "base/functional/callback.h"
#include "base/memory/weak_ptr.h"
#include "base/values.h"
#include "chrome/browser/ui/startup/startup_tab.h"
#include "chrome/browser/ui/zan/zan_atc_routing_policy.h"

class Profile;
namespace base { class CommandLine; }

namespace zan {

inline constexpr char kAtcRulesCachePref[] = "zan.atc_rules_cache";
using AtcFallbackCallback = base::RepeatingCallback<void(StartupTab)>;

std::vector<AtcRule> ParseAtcRulesFromList(const base::ListValue& list);
std::vector<AtcSpace> ParseAtcSpacesFromList(const base::ListValue& list);
base::DictValue SerializeAtcRuleForSnapshot(const AtcRule& rule);
base::DictValue SerializeAtcRuleForStore(const AtcRule& rule,
                                         const std::string& profile_id);
void UpdateAtcCacheFromGlobalDict(const base::DictValue& global);
void UpdateAtcRulesFromList(const base::ListValue& rules);
bool IsAtcSpaceOwnedByProfile(const std::string& space_id,
                              const std::string& profile_id);
bool RouteAtcExternalLinks(Profile* profile,
                           StartupTabs& tabs,
                           const base::CommandLine& command,
                           bool defer_after_restore,
                           AtcFallbackCallback fallback);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ATC_ROUTING_H_
