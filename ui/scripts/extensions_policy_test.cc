#include "chrome/browser/ui/zan/zan_extensions_policy.h"

#include <cassert>
#include <iostream>

namespace {

void TestExtensionActionIconTracker() {
  zan::ExtensionActionIconTracker tracker;

  // Invalid dimensions never trigger encoding.
  assert(!tracker.ShouldEncodeFor(/*tab_id=*/1, /*gen_id=*/10, 0, 16, false));
  assert(!tracker.ShouldEncodeFor(/*tab_id=*/1, /*gen_id=*/10, 16, -1, false));

  // Initial uncached 1x bitmap encodes; once marked & cached, same bitmap skips.
  assert(tracker.ShouldEncodeFor(/*tab_id=*/1, /*gen_id=*/10, 16, 16, false));
  tracker.MarkEncoded(/*tab_id=*/1, /*gen_id=*/10, 16, 16);
  assert(!tracker.ShouldEncodeFor(/*tab_id=*/1, /*gen_id=*/10, 16, 16, true));

  // Higher-resolution 2x rep triggers re-encode even if gen_id were reused.
  assert(tracker.ShouldEncodeFor(/*tab_id=*/1, /*gen_id=*/10, 32, 32, true));
  assert(tracker.ShouldEncodeFor(/*tab_id=*/1, /*gen_id=*/11, 32, 32, true));
  tracker.MarkEncoded(/*tab_id=*/1, /*gen_id=*/11, 32, 32);
  assert(!tracker.ShouldEncodeFor(/*tab_id=*/1, /*gen_id=*/11, 32, 32, true));

  // Switching tabs re-encodes so per-tab dynamic icons (e.g. locked/unlocked) update.
  assert(tracker.ShouldEncodeFor(/*tab_id=*/2, /*gen_id=*/11, 32, 32, true));
  tracker.MarkEncoded(/*tab_id=*/2, /*gen_id=*/12, 19, 19);
  assert(!tracker.ShouldEncodeFor(/*tab_id=*/2, /*gen_id=*/12, 19, 19, true));

  // Async icon load / toolbar action update invalidates cached identity.
  tracker.Invalidate();
  assert(tracker.ShouldEncodeFor(/*tab_id=*/2, /*gen_id=*/12, 19, 19, true));
  tracker.MarkEncoded(/*tab_id=*/2, /*gen_id=*/12, 19, 19);

  // Host cache eviction forces re-encode even on unchanged tab & bitmap.
  assert(tracker.ShouldEncodeFor(/*tab_id=*/2, /*gen_id=*/12, 19, 19, false));
}

void TestWindowExtensionIconKeyIsolation() {
  assert(zan::FormatWindowExtensionIconKey("", "ext1") == "ext:ext1");
  assert(zan::FormatWindowExtensionIconKey("w1", "ext1") == "ext:w1:ext1");
  assert(zan::FormatWindowExtensionIconKey("w2", "ext1") == "ext:w2:ext1");
  assert(zan::FormatWindowExtensionIconKey("w1", "ext1") !=
         zan::FormatWindowExtensionIconKey("w2", "ext1"));
}

}  // namespace

int main() {
  TestExtensionActionIconTracker();
  TestWindowExtensionIconKeyIsolation();
  std::cout << "EXTENSIONS_POLICY_TESTS_OK\n";
  return 0;
}
