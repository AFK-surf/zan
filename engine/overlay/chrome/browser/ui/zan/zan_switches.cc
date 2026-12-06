#include "chrome/browser/ui/zan/zan_switches.h"

#include "base/base_paths.h"
#include "base/command_line.h"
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

  // Compute bundled zan-shell directory purely from DIR_EXE (no blocking disk I/O on UI thread).
  // ZanShellDataSource verifies file existence on the ThreadPool and falls back to the built-in shell.
  base::FilePath exe_dir;
  if (!base::PathService::Get(base::DIR_EXE, &exe_dir)) {
    return base::FilePath();
  }
#if BUILDFLAG(IS_MAC)
  return exe_dir.DirName().AppendASCII("Resources").AppendASCII("zan-shell");
#else
  return exe_dir.AppendASCII("zan-shell");
#endif
}

}  // namespace zan
