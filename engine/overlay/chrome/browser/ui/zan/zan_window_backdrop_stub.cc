#include "chrome/browser/ui/zan/zan_window_backdrop.h"

namespace zan {

bool IsWindowBackdropTranslucent(const BrowserWindowInterface* /*browser*/) {
  return false;
}

void SyncWindowBackdropAppearance(const BrowserWindowInterface* /*browser*/,
                                  std::optional<bool> /*forced_dark*/) {}

uint64_t RegisterWindowBackdropChangedCallback(
    const BrowserWindowInterface* /*browser*/,
    base::RepeatingClosure /*callback*/) {
  return 0;
}

void UnregisterWindowBackdropChangedCallback(
    const BrowserWindowInterface* /*browser*/,
    uint64_t /*token*/) {}

}  // namespace zan
