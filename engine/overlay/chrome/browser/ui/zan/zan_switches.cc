#include "chrome/browser/ui/zan/zan_switches.h"

#include "base/base_paths.h"
#include "base/command_line.h"
#include "base/files/file_util.h"
#include "base/path_service.h"
#include "build/build_config.h"

namespace zan {

bool IsShellEnabled() {
  const auto* cmd = base::CommandLine::ForCurrentProcess();
  return !cmd->HasSwitch(kDisableZanShellSwitch);
}

base::FilePath GetShellDir() {
  const auto* cmd = base::CommandLine::ForCurrentProcess();
  if (cmd->HasSwitch(kZanShellDirSwitch)) {
    return cmd->GetSwitchValuePath(kZanShellDirSwitch);
  }

  // Auto-discover bundled zan-shell directory in standalone release apps:
  // macOS: Zan.app/Contents/Resources/zan-shell/
  // Windows/Linux: <exe_dir>/zan-shell/
  base::FilePath exe_dir;
  if (!base::PathService::Get(base::DIR_EXE, &exe_dir)) {
    return base::FilePath();
  }
#if BUILDFLAG(IS_MAC)
  base::FilePath bundled =
      exe_dir.DirName().AppendASCII("Resources").AppendASCII("zan-shell");
#else
  base::FilePath bundled = exe_dir.AppendASCII("zan-shell");
#endif
  if (base::PathExists(bundled.AppendASCII("index.html"))) {
    return bundled;
  }
  return base::FilePath();
}

}  // namespace zan
