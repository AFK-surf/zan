#include "chrome/browser/ui/zan/zan_mru_switcher.h"

namespace zan {
bool IsMruModifierCurrentlyDownPlatform() { return false; }
std::unique_ptr<ZanMruSwitcherPlatformMonitor> CreateMruSwitcherPlatformMonitor(
    const std::vector<views::Widget*>&, MruSwitcherMonitorCallbacks) { return nullptr; }
}  // namespace zan
