#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_PROPRIETARY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_PROPRIETARY_H_

#include "base/files/file_path.h"
#include "base/functional/callback.h"
#include "base/values.h"
#include "chrome/browser/ui/zan/zan_arc_import_proprietary_policy.h"

class Profile;

namespace zan::arc::assets {

struct Assets {
  Boosts boosts;
  std::vector<Route> routes;
  std::vector<Engine> engines;
  std::map<std::string, std::string> icons;
  std::optional<int> width;

  void Count(base::DictValue& counts) const;
  void SetIcon(const Space& space, base::DictValue& record) const;
  // Returns false when the selected search service is unavailable.
  bool Apply(Profile* profile, base::DictValue& global, base::DictValue& own,
             base::DictValue& receipt) const;
};

using Decode = std::optional<Json> (*)(std::string_view);
Assets Read(const base::FilePath& root, const Json& sidebar, const Kinds& kinds, Decode decode);
void WithSearchLoaded(Profile* profile, base::OnceClosure run);
// Rewrites search engines an earlier import stored with a literal `%s`.
void RepairSearch(Profile* profile);
void RecordInserted(const base::DictValue& applied, base::DictValue& receipt);

}  // namespace zan::arc::assets

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_PROPRIETARY_H_
