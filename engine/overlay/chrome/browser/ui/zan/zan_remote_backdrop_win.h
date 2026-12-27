#ifndef CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_BACKDROP_WIN_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_BACKDROP_WIN_H_

#include <cstdint>
#include <memory>

#include "chrome/browser/ui/zan/zan_remote_backdrop_policy.h"

struct HWND__;

namespace zan {

// INFRA-WORKAROUND(invar): Re-implements Invar's Windows lower-target
// HostBackdropBrush manager (`packages/host/native/win_panel_backdrop.cpp` +
// `win_app.c` `DWMWA_USE_HOSTBACKDROPBRUSH`) in Chromium's browser process
// because popup HWNDs belong to Chromium while `zan_remote.dll` stays
// windowless (zero GPU/DComp imports) and Invar's backdrop helper is neither
// multi-side (`AFK-surf/invar#2867`) nor exposed as a standalone browser-side
// C module.
// Exit: remove once Invar ships a windowless-host-consumable multi-side
// Windows backdrop library that Chromium can call directly.
class ZanRemoteBackdropWin {
 public:
  ZanRemoteBackdropWin();
  ~ZanRemoteBackdropWin();
  ZanRemoteBackdropWin(const ZanRemoteBackdropWin&) = delete;
  ZanRemoteBackdropWin& operator=(const ZanRemoteBackdropWin&) = delete;

  bool HasSurface(int32_t sid) const;
  bool HasActiveSides(int32_t sid) const;
  void InvalidateSupportCache();
  bool SetBackdropRect(int32_t sid, ::HWND__* hwnd, int side,
                       const WinRemoteBackdropRectDip& rect_dip,
                       double scale, bool software_renderer);
  bool SetBackdropOpacity(int32_t sid, double opacity);
  void SyncSurface(int32_t sid, ::HWND__* hwnd, double scale, bool software_renderer);
  void ClearSurface(int32_t sid);
  void ReleaseSurface(int32_t sid);
  void ReleaseAll();
  void Shutdown();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_BACKDROP_WIN_H_
