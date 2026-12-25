#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SPACE_SEARCH_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SPACE_SEARCH_POLICY_H_

namespace zan {

// Pure C++20 decisions on a Space's own search engine (zan_space_search.cc),
// without Chromium headers so that offline tests run them as they are.

// What a Profile's list of engines says of one.
struct SpaceEngineFacts {
  bool in_default_list = false;  // Offered as a default.
  bool takes_terms = false;      // Has a search address with a place for them.
  bool by_post = false;
  bool is_default = false;  // The Profile's default now.
};

// Whether the Spaces of a Profile may have engines of their own: not before
// its list is loaded, nor where a policy decides the default.
inline bool SpacesMaySearchOnTheirOwn(bool loaded, bool managed) {
  return loaded && !managed;
}

// Whether a Space may pick the engine. A search is opened as a plain URL, so
// one that takes it by POST only is left out.
inline bool IsSpaceEngine(const SpaceEngineFacts& engine) {
  return engine.in_default_list && engine.takes_terms && !engine.by_post;
}

// Whether a Space that names the engine searches elsewhere than its Profile
// does: naming the default is as naming none.
inline bool IsOwnSpaceEngine(const SpaceEngineFacts& engine) {
  return IsSpaceEngine(engine) && !engine.is_default;
}

// Whether a row of the address bar goes to the Space's engine: a search with
// the default one. An engine named by its keyword, and an address, stay.
inline bool GoesToSpaceEngine(bool is_search,
                              bool profile_has_default,
                              bool with_default) {
  return is_search && profile_has_default && with_default;
}

// Whether the default engine may be asked for suggestions as one types: never
// for a Space that searches elsewhere.
inline bool MaySuggestFromDefault(bool own_engine, bool profile_allows) {
  return !own_engine && profile_allows;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SPACE_SEARCH_POLICY_H_
