#ifndef CHROME_BROWSER_UI_ZAN_ZAN_WINDOW_BACKDROP_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_WINDOW_BACKDROP_H_

#include <cstdint>
#include <optional>

#include "base/functional/callback.h"
#include "build/build_config.h"
#include "chrome/browser/ui/zan/zan_window_backdrop_policy.h"

class BrowserWindowInterface;
#if BUILDFLAG(IS_WIN)
#include "chrome/browser/ui/zan/zan_win_occlusion_policy.h"
class Profile;
struct HWND__;
namespace ui {
class Compositor;
}  // namespace ui
#endif

namespace views {
class Widget;
#if BUILDFLAG(IS_MAC)
class NativeWidgetMacNSWindowHost;
#endif
}  // namespace views

namespace zan {

#if BUILDFLAG(IS_MAC)
void AttachWindowBackdrop(const BrowserWindowInterface* browser,
                          views::Widget* widget,
                          views::NativeWidgetMacNSWindowHost* host);
void SyncWindowBackdrop(const BrowserWindowInterface* browser,
                        bool is_fullscreen);
void DetachWindowBackdrop(const BrowserWindowInterface* browser);
bool SyncStandaloneWindowBackdrop(views::Widget* widget,
                                  std::optional<bool> forced_dark);
void DetachStandaloneWindowBackdrop(views::Widget* widget);
#elif BUILDFLAG(IS_WIN)
bool SyncStandaloneWindowBackdropWin(views::Widget* widget,
                                     const Profile* profile,
                                     bool dark);
void DetachStandaloneWindowBackdropWin(HWND__* hwnd);
void AttachWindowBackdropWin(const BrowserWindowInterface* browser,
                             views::Widget* widget,
                             HWND__* hwnd,
                             ui::Compositor* compositor,
                             base::RepeatingClosure update_dwm_frame);
void SyncWindowBackdropWin(const BrowserWindowInterface* browser,
                           bool is_fullscreen);
void DetachWindowBackdropWin(const BrowserWindowInterface* browser);
void WakeNativeWindowOcclusionWin(HWND__* hwnd);
#endif

bool IsWindowBackdropTranslucent(const BrowserWindowInterface* browser);
void SyncWindowBackdropAppearance(const BrowserWindowInterface* browser,
                                  std::optional<bool> forced_dark);
uint64_t RegisterWindowBackdropChangedCallback(
    const BrowserWindowInterface* browser,
    base::RepeatingClosure callback);
void UnregisterWindowBackdropChangedCallback(
    const BrowserWindowInterface* browser,
    uint64_t token);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_WINDOW_BACKDROP_H_
