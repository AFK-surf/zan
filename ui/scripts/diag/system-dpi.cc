#include <windows.h>
#include <cstdio>
#include <vector>

int main() {
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  UINT32 paths = 0, modes = 0;
  LONG err = GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &paths, &modes);
  if (err != ERROR_SUCCESS) { std::printf("GetDisplayConfigBufferSizes %ld\n", err); return 1; }
  std::vector<DISPLAYCONFIG_PATH_INFO> path(paths);
  std::vector<DISPLAYCONFIG_MODE_INFO> mode(modes);
  err = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &paths, path.data(), &modes, mode.data(), nullptr);
  if (err != ERROR_SUCCESS || !paths) { std::printf("QueryDisplayConfig %ld\n", err); return 2; }
  struct ReadScale { DISPLAYCONFIG_DEVICE_INFO_HEADER header; INT32 minimum, current, maximum; };
  struct SetScale { DISPLAYCONFIG_DEVICE_INFO_HEADER header; INT32 scale; };
  const auto source = path[0].sourceInfo;
  ReadScale read{{static_cast<DISPLAYCONFIG_DEVICE_INFO_TYPE>(-3), sizeof(ReadScale), source.adapterId, source.id}};
  err = DisplayConfigGetDeviceInfo(&read.header);
  std::printf("display scale status %ld range %d..%d current %d\n",err,read.minimum,read.maximum,read.current);
  if (err || read.minimum + 2 > read.maximum) return 3;
  SetScale set{{static_cast<DISPLAYCONFIG_DEVICE_INFO_TYPE>(-4), sizeof(SetScale), source.adapterId, source.id},read.minimum + 2};
  err = DisplayConfigSetDeviceInfo(&set.header);
  std::printf("setting 150 percent returned %ld\n",err);
  return err ? 4 : 0;
}
