// Offline C++20 unit tests for `BuildLocalProfileMetaHint` (`zan_sync_data.h`).

#define ZAN_SYNC_DATA_PURE_POLICY_ONLY
#include "chrome/browser/ui/zan/zan_sync_data.h"

#include <cassert>
#include <cstdio>
#include <optional>
#include <string>

namespace {

using zan::BuildLocalProfileMetaHint;
using zan::LocalProfileMetaHint;

void TestMultiProfileValidHintWithTrimmedNameAndOrder() {
  const std::optional<LocalProfileMetaHint> hint =
      BuildLocalProfileMetaHint("p-work01", "  Work Profile  ", 1);
  assert(hint.has_value());
  assert(hint->name == "Work Profile");
  assert(hint->order == std::optional<int64_t>(1));

  const std::optional<LocalProfileMetaHint> primary =
      BuildLocalProfileMetaHint("primary", "Personal", 0);
  assert(primary.has_value());
  assert(primary->name == "Personal");
  assert(primary->order == std::optional<int64_t>(0));
}

void TestBlankOrInvalidUtf8DisplayNameOmitsNameField() {
  const auto blank_with_order =
      BuildLocalProfileMetaHint("p-work01", "   \t\r\n  ", 2);
  assert(blank_with_order.has_value());
  assert(!blank_with_order->name.has_value());
  assert(blank_with_order->order == std::optional<int64_t>(2));

  // Neither valid name nor valid order -> omit local_profile_meta altogether.
  const std::string bad_utf8("\xFF\xFE", 2);
  const auto invalid_no_order =
      BuildLocalProfileMetaHint("primary", bad_utf8, std::nullopt);
  assert(!invalid_no_order.has_value());

  const auto blank_no_order =
      BuildLocalProfileMetaHint("primary", "   ", std::nullopt);
  assert(!blank_no_order.has_value());
}

void TestNonAsciiChineseAndEmojiNamesPreserved() {
  const auto cjk_emoji =
      BuildLocalProfileMetaHint("p-work01", "  工作空间 🚀  ", 3);
  assert(cjk_emoji.has_value());
  assert(cjk_emoji->name == std::optional<std::string>("工作空间 🚀"));
  assert(cjk_emoji->order == std::optional<int64_t>(3));
}

void TestSingleProfileOrInvalidBucketEmitsNothing() {
  assert(!BuildLocalProfileMetaHint("", "Default", 0).has_value());
  assert(!BuildLocalProfileMetaHint("default", "Default", 0).has_value());
  assert(!BuildLocalProfileMetaHint("../bad", "Bad", 0).has_value());
  assert(!BuildLocalProfileMetaHint("UPPER", "Upper", 0).has_value());
}

void TestNegativeOrOutOfRangeOrderOmitted() {
  const auto neg = BuildLocalProfileMetaHint("p-work01", "Work", -1);
  assert(neg.has_value());
  assert(neg->name == std::optional<std::string>("Work"));
  assert(!neg->order.has_value());

  const auto huge =
      BuildLocalProfileMetaHint("p-work01", "Work", zan::kSyncMaxSafeJsonInt + 1);
  assert(huge.has_value());
  assert(!huge->order.has_value());
}

}  // namespace

int main() {
  TestMultiProfileValidHintWithTrimmedNameAndOrder();
  TestBlankOrInvalidUtf8DisplayNameOmitsNameField();
  TestNonAsciiChineseAndEmojiNamesPreserved();
  TestSingleProfileOrInvalidBucketEmitsNothing();
  TestNegativeOrOutOfRangeOrderOmitted();
  std::printf("zan_sync_data_test: all passed\n");
  return 0;
}
