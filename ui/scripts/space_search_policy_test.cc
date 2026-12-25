// Pure C++20 unit tests for `zan_space_search_policy.h`.

#include <cassert>

#include "chrome/browser/ui/zan/zan_space_search_policy.h"

using namespace zan;

int main() {
  // The engines a Space may pick: those offered as a default that take a
  // search in their address.
  const SpaceEngineFacts plain{.in_default_list = true, .takes_terms = true};
  assert(IsSpaceEngine(plain) && IsOwnSpaceEngine(plain));
  SpaceEngineFacts engine = plain;
  engine.is_default = true;
  assert(IsSpaceEngine(engine) && !IsOwnSpaceEngine(engine));
  engine = plain;
  engine.by_post = true;
  assert(!IsSpaceEngine(engine) && !IsOwnSpaceEngine(engine));
  engine = plain;
  engine.takes_terms = false;
  assert(!IsSpaceEngine(engine));
  engine = plain;
  engine.in_default_list = false;
  assert(!IsSpaceEngine(engine));

  // None while they are not loaded or where a policy decides the default.
  assert(SpacesMaySearchOnTheirOwn(true, false));
  assert(!SpacesMaySearchOnTheirOwn(false, false));
  assert(!SpacesMaySearchOnTheirOwn(true, true));

  // Only a search with the default engine goes to the Space's.
  assert(GoesToSpaceEngine(true, true, true));
  assert(!GoesToSpaceEngine(false, true, true));   // An address.
  assert(!GoesToSpaceEngine(true, true, false));   // One named by keyword.
  assert(!GoesToSpaceEngine(true, false, true));   // No default: null == null.

  // No suggestion is asked of the default for a Space of another engine.
  assert(MaySuggestFromDefault(false, true));
  assert(!MaySuggestFromDefault(true, true));
  assert(!MaySuggestFromDefault(false, false));
  return 0;
}
