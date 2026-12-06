#include "chrome/browser/ui/zan/zan_switches.h"

#include "base/command_line.h"

namespace zan {

bool IsShellEnabled() {
  const auto* cmd = base::CommandLine::ForCurrentProcess();
  return !cmd->HasSwitch(kDisableZanShellSwitch);
}

base::FilePath GetShellDir() {
  const auto* cmd = base::CommandLine::ForCurrentProcess();
  if (!cmd->HasSwitch(kZanShellDirSwitch)) {
    return base::FilePath();
  }
  return cmd->GetSwitchValuePath(kZanShellDirSwitch);
}

}  // namespace zan
