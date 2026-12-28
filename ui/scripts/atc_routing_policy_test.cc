#include <cassert>
#include <iostream>
#include <string>
#include <vector>

#include "chrome/browser/ui/zan/zan_atc_routing_policy.h"

namespace {

using zan::AtcCondition;
using zan::AtcMatchKind;
using zan::AtcRule;
using zan::AtcSpace;

void TestMatchKinds() {
  // Contains (Arc StorableLinkRouting default).
  assert(zan::MatchAtcCondition({AtcMatchKind::kContains, "github.com/AFK-surf"},
                                "https://GitHub.com/afk-surf/zan/pull/1"));
  assert(!zan::MatchAtcCondition({AtcMatchKind::kContains, "gitlab.com"},
                                 "https://github.com/AFK-surf/zan"));

  // Equals (exact URL with optional scheme & trailing slash normalization).
  assert(zan::MatchAtcCondition({AtcMatchKind::kEquals, "https://linear.app"},
                                "https://LINEAR.APP/"));
  assert(zan::MatchAtcCondition({AtcMatchKind::kEquals, "linear.app/team"},
                                "https://linear.app/team/"));
  assert(!zan::MatchAtcCondition({AtcMatchKind::kEquals, "https://linear.app"},
                                 "https://linear.app/team"));

  // Domain (exact host + subdomains, never suffix collision).
  assert(zan::MatchAtcCondition({AtcMatchKind::kDomain, "github.com"},
                                "https://github.com/org/repo"));
  assert(zan::MatchAtcCondition({AtcMatchKind::kDomain, "github.com"},
                                "https://api.github.com:443/v1"));
  assert(zan::MatchAtcCondition({AtcMatchKind::kDomain, "*.github.com"},
                                "https://gist.github.com/user"));
  assert(zan::MatchAtcCondition({AtcMatchKind::kDomain, "https://github.com/foo"},
                                "https://docs.github.com/en"));
  assert(!zan::MatchAtcCondition({AtcMatchKind::kDomain, "github.com"},
                                 "https://notgithub.com/org"));

  // Prefix (with or without scheme).
  assert(zan::MatchAtcCondition({AtcMatchKind::kPrefix, "github.com/afk-surf/"},
                                "https://github.com/AFK-surf/zan"));
  assert(zan::MatchAtcCondition({AtcMatchKind::kPrefix, "https://docs.google.com/"},
                                "https://docs.google.com/document/d/1"));
  assert(!zan::MatchAtcCondition({AtcMatchKind::kPrefix, "https://docs.google.com/"},
                                 "http://docs.google.com/document/d/1"));

  // Wildcard (pure `*` wildcard; `?` is literal so query strings match naturally).
  assert(zan::MatchAtcCondition({AtcMatchKind::kWildcard, "*.linear.app/*/issue/*"},
                                "https://app.linear.app/afk/issue/ZAN-42"));
  assert(zan::MatchAtcCondition({AtcMatchKind::kWildcard, "https://example.com/open?id=*"},
                                "https://example.com/open?id=42"));
  assert(!zan::MatchAtcCondition({AtcMatchKind::kWildcard, "https://example.com/open?id=*"},
                                 "https://example.com/openXid=42"));
  assert(zan::MatchAtcCondition({AtcMatchKind::kWildcard, "example.com/*"},
                                "https://example.com/*abc"));
  assert(zan::MatchAtcCondition({AtcMatchKind::kWildcard, "example.com/*xyz"},
                                "https://example.com/*abc*xyz"));
  assert(!zan::MatchAtcCondition({AtcMatchKind::kWildcard, "*.linear.app/work/*"},
                                 "https://app.linear.app/personal/1"));
  // Short URL vs long pattern & suffix overlap boundaries (no size_t underflow).
  assert(!zan::MatchAtcCondition(
      {AtcMatchKind::kWildcard, "*longsegmentthatiswaylongerthantheurl*tail"},
      "https://a.co"));
  assert(!zan::MatchAtcCondition({AtcMatchKind::kWildcard, "foo*foo"}, "https://foo"));
  assert(zan::MatchAtcCondition({AtcMatchKind::kWildcard, "foo*foo"}, "https://foofoo"));
  // Pathological & long-URL wildcard inputs must run in strictly linear O(n + m)
  // time with zero false negatives.
  const std::string long_a(4000, 'a');
  assert(!zan::MatchAtcCondition({AtcMatchKind::kWildcard, "*a*a*a*a*a*a*a*a*b"},
                                 "https://example.com/" + long_a));
  assert(!zan::MatchAtcCondition(
      {AtcMatchKind::kWildcard, "*" + std::string(100, 'a') + "b"},
      "https://example.com/" + long_a));
  assert(zan::MatchAtcCondition(
      {AtcMatchKind::kWildcard, "*" + std::string(500, 'a') + "?b*"},
      "https://example.com/" + std::string(2000, 'a') + "?b"));
  assert(!zan::MatchAtcCondition(
      {AtcMatchKind::kWildcard, "*" + std::string(500, 'a') + "?b*"},
      "https://example.com/" + std::string(2000, 'a')));
  assert(zan::MatchAtcCondition(
      {AtcMatchKind::kWildcard, "example.com/***" + std::string(100, 'a') + "*"},
      "https://example.com/" + long_a));
}

void TestPriorityMultiConditionAndFailOpen() {
  const std::vector<AtcSpace> spaces = {
      {"sp-personal", "Personal", "Default"},
      {"sp-work", "Work", "Profile 1"},
      {"sp-oss", "Open Source", ""},
  };

  const std::vector<AtcRule> rules = {
      // Disabled rule must be skipped.
      {"r-disabled", "sp-personal", "", false,
       {{AtcMatchKind::kDomain, "github.com"}}},
      // Deleted target Space must fail-open and allow later rules to match.
      {"r-deleted", "sp-gone", "", true,
       {{AtcMatchKind::kDomain, "github.com"}}},
      // Multi-condition AND rule (Arc sourceComponents): both must match.
      {"r-and", "sp-work", "", true,
       {{AtcMatchKind::kDomain, "github.com"},
        {AtcMatchKind::kContains, "/afk-surf/"}}},
      // Broader fallback rule later in priority order.
      {"r-fallback", "sp-oss", "", true,
       {{AtcMatchKind::kDomain, "github.com"}}},
      // Target by name fallback when ID is omitted.
      {"r-by-name", "", "work", true,
       {{AtcMatchKind::kDomain, "linear.app"}}},
      // Corrupted empty/control-char rule must fail-open.
      {"r-corrupt", "sp-work", "", true,
       {{AtcMatchKind::kContains, "bad\npattern"}}},
      {"r-empty", "sp-work", "", true, {}},
  };

  // Multi-condition AND matches Work in Profile 1.
  auto d1 = zan::ResolveAtcRoute("https://github.com/AFK-surf/zan", rules, spaces);
  assert(d1.has_value());
  assert(d1->rule_id == "r-and");
  assert(d1->space_id == "sp-work");
  assert(d1->profile_id == "Profile 1");

  // Only one condition of r-and matches -> falls through to r-fallback (default profile).
  auto d2 = zan::ResolveAtcRoute("https://github.com/torvalds/linux", rules, spaces);
  assert(d2.has_value());
  assert(d2->rule_id == "r-fallback");
  assert(d2->space_id == "sp-oss");
  assert(d2->profile_id == "Default");

  // Name-based target resolution.
  auto d3 = zan::ResolveAtcRoute("https://linear.app/afk", rules, spaces);
  assert(d3.has_value());
  assert(d3->rule_id == "r-by-name");
  assert(d3->space_id == "sp-work");
  assert(d3->profile_id == "Profile 1");

  // Unmatched URL -> nullopt (fail-open to default Space).
  assert(!zan::ResolveAtcRoute("https://news.ycombinator.com", rules, spaces).has_value());

  // Non-HTTP(S) URLs never route.
  assert(!zan::ResolveAtcRoute("chrome://settings", rules, spaces).has_value());
  assert(!zan::ResolveAtcRoute("file:///etc/passwd", rules, spaces).has_value());
  assert(!zan::ResolveAtcRoute("javascript:alert(1)", rules, spaces).has_value());
  assert(!zan::ResolveAtcRoute("", rules, spaces).has_value());

  // Simulate cold-start cache lifecycle: unloaded -> loaded -> matched -> disabled -> non-match.
  std::vector<AtcRule> live_rules;
  assert(!zan::ResolveAtcRoute("https://github.com/AFK-surf/zan", live_rules, spaces).has_value());
  live_rules.push_back({"r-live", "sp-work", "", true, {{AtcMatchKind::kDomain, "github.com"}}});
  auto live_hit = zan::ResolveAtcRoute("https://github.com/AFK-surf/zan", live_rules, spaces);
  assert(live_hit.has_value() && live_hit->space_id == "sp-work");
  live_rules[0].enabled = false;
  assert(!zan::ResolveAtcRoute("https://github.com/AFK-surf/zan", live_rules, spaces).has_value());
}

void TestParsingAndEligibility() {
  assert(zan::ParseAtcMatchKind("contains") == AtcMatchKind::kContains);
  assert(zan::ParseAtcMatchKind("EQUALS") == AtcMatchKind::kEquals);
  assert(zan::ParseAtcMatchKind("exact") == AtcMatchKind::kEquals);
  assert(zan::ParseAtcMatchKind("domain") == AtcMatchKind::kDomain);
  assert(zan::ParseAtcMatchKind("host") == AtcMatchKind::kDomain);
  assert(zan::ParseAtcMatchKind("startsWith") == AtcMatchKind::kPrefix);
  assert(zan::ParseAtcMatchKind("prefix") == AtcMatchKind::kPrefix);
  assert(zan::ParseAtcMatchKind("wildcard") == AtcMatchKind::kWildcard);
  assert(zan::ParseAtcMatchKind("glob") == AtcMatchKind::kWildcard);
  assert(!zan::ParseAtcMatchKind("unknown").has_value());
  assert(!zan::ParseAtcMatchKind("").has_value());

  assert(zan::AtcMatchKindToString(AtcMatchKind::kContains) == "contains");
  assert(zan::AtcMatchKindToString(AtcMatchKind::kEquals) == "equals");
  assert(zan::AtcMatchKindToString(AtcMatchKind::kDomain) == "domain");
  assert(zan::AtcMatchKindToString(AtcMatchKind::kPrefix) == "prefix");
  assert(zan::AtcMatchKindToString(AtcMatchKind::kWildcard) == "wildcard");

  assert(zan::ShouldAllowAtcExternalLink("https", false, true, false));
  assert(zan::ShouldAllowAtcExternalLink("HTTP", false, true, false));
  assert(!zan::ShouldAllowAtcExternalLink("file", false, true, false));
  assert(!zan::ShouldAllowAtcExternalLink("https", true, true, false));
  assert(!zan::ShouldAllowAtcExternalLink("https", false, false, false));
  assert(!zan::ShouldAllowAtcExternalLink("https", false, true, true));

  assert(!zan::IsValidAtcPattern(""));
  assert(!zan::IsValidAtcPattern("   "));
  assert(!zan::IsValidAtcPattern(std::string(zan::kMaxAtcPatternBytes + 1, 'x')));
  assert(!zan::IsValidAtcPattern("foo\tbar"));
  assert(zan::IsValidAtcPattern("github.com/AFK-surf"));
}

}  // namespace

int main() {
  TestMatchKinds();
  TestPriorityMultiConditionAndFailOpen();
  TestParsingAndEligibility();
  std::cout << "atc_routing_policy_test: PASS\n";
  return 0;
}
