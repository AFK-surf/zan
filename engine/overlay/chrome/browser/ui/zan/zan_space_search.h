#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SPACE_SEARCH_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SPACE_SEARCH_H_

#include <string>

#include "base/values.h"

class Profile;
class TemplateURL;
struct AutocompleteMatch;

namespace zan {

// A Space may search with an engine of its own (`searchEngine` in its record:
// the engine's sync GUID, the same in every Profile for the engines Chromium
// ships). The Profile's default engine itself is never changed: other Spaces
// and windows of the Profile use it at the same time.

// The engines a Space of `profile` may pick, as {id, name, default}: those
// Chromium offers as a default. Empty while they are not loaded, or where a
// policy decides the default.
base::ListValue SpaceSearchEngines(Profile* profile);

// The engine `engine_id` names in `profile`; null where the Profile's default
// is to be used: none is named, it is that one, or it is not (or no longer)
// one a Space may pick.
const TemplateURL* SpaceSearchEngine(Profile* profile,
                                     const std::string& engine_id);

// Points `match` at Space engine `engine_id` if it is a search with the
// Profile's default engine. A search with an engine named by its keyword, and
// anything but a search, stays as it is.
void SearchWithSpaceEngine(Profile* profile,
                           const std::string& engine_id,
                           AutocompleteMatch* match);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SPACE_SEARCH_H_
