#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ATC_ROUTING_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ATC_ROUTING_H_

#include <cstdint>
#include <string>
#include <vector>

#include "base/values.h"
#include "chrome/browser/ui/startup/startup_tab.h"
#include "chrome/browser/ui/zan/zan_atc_routing_policy.h"

class Profile;
namespace base { class CommandLine; }

namespace zan {

inline constexpr char kAtcRulesCachePref[] = "zan.atc_rules_cache";

std::vector<AtcRule> ParseAtcRulesFromList(const base::ListValue& list,
                                           bool require_target_profile_id = false);
std::vector<AtcSpace> ParseAtcSpacesFromList(const base::ListValue& list);
base::DictValue SerializeAtcRuleForSnapshot(const AtcRule& rule);
base::DictValue SerializeAtcRuleForStore(const AtcRule& rule,
                                         const std::string& profile_id);
void EnsureAtcStoreSubscribed();
uint64_t CurrentAtcCacheEpoch();
void UpdateAtcCacheFromGlobalRead(uint64_t req_epoch,
                                  const std::string& global_status,
                                  const base::DictValue* global);
void UpdateAtcRulesFromStorageCommit(const base::ListValue& rules);
bool IsAtcSpaceOwnedByProfile(const std::string& space_id,
                              const std::string& profile_id);
bool OpenAtcFallbackTabWithGuarantee(Profile* target,
                                     const StartupTab& tab,
                                     const base::CommandLine& command);
bool RouteAtcExternalLinks(Profile* profile,
                           StartupTabs& tabs,
                           const base::CommandLine& command,
                           bool defer_after_restore);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ATC_ROUTING_H_
