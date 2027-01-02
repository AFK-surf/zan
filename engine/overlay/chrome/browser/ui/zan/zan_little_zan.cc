#include "chrome/browser/ui/zan/zan_little_zan_policy.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/command_line.h"
#include "base/files/file_path.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/i18n/rtl.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/location.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/no_destructor.h"
#include "base/scoped_observation.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/bind_post_task.h"
#include "base/task/sequenced_task_runner.h"
#include "build/build_config.h"
#include "chrome/app/chrome_command_ids.h"
#include "chrome/browser/autocomplete/autocomplete_classifier_factory.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/devtools/devtools_toggle_action.h"
#include "chrome/browser/devtools/devtools_window.h"
#include "chrome/browser/file_select_helper.h"
#include "chrome/browser/lifetime/application_lifetime_desktop.h"
#include "chrome/browser/lifetime/browser_shutdown.h"
#include "chrome/browser/media/webrtc/media_capture_devices_dispatcher.h"
#include "chrome/browser/picture_in_picture/picture_in_picture_window_manager.h"
#include "chrome/browser/profiles/keep_alive/profile_keep_alive_types.h"
#include "chrome/browser/profiles/keep_alive/scoped_profile_keep_alive.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_attributes_entry.h"
#include "chrome/browser/profiles/profile_attributes_storage.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/ui/browser_commands.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/create_browser_window.h"
#include "chrome/browser/ui/browser_window/public/global_browser_collection.h"
#include "chrome/browser/ui/navigator/browser_navigator.h"
#include "chrome/browser/ui/navigator/browser_navigator_params.h"
#include "chrome/browser/ui/startup/startup_tab.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/zan/zan_bubble_anchor_policy.h"
#include "chrome/browser/ui/zan/zan_context_menu_widget.h"
#include "chrome/browser/ui/zan/zan_copy_url_policy.h"
#include "chrome/browser/ui/zan/zan_download_flight_policy.h"
#include "chrome/browser/ui/zan/zan_download_flight_widget.h"
#include "chrome/browser/ui/zan/zan_download_observer.h"
#include "chrome/browser/ui/zan/zan_frame_spacing.h"
#include "chrome/browser/ui/zan/zan_frame_theme_policy.h"
#include "chrome/browser/ui/zan/zan_frame_theme_view.h"
#include "chrome/browser/ui/zan/zan_inset_corner_policy.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "chrome/browser/ui/zan/zan_little_zan_download_policy.h"
#include "chrome/browser/ui/zan/zan_omnibox_policy.h"
#include "chrome/browser/ui/zan/zan_omnibox_session.h"
#include "chrome/browser/ui/zan/zan_overlay_widget.h"
#include "chrome/browser/ui/zan/zan_peek_entry_points.h"
#include "chrome/browser/ui/zan/zan_shared_store.h"
#include "chrome/browser/ui/zan/zan_sidebar_mode_policy.h"
#include "chrome/browser/ui/zan/zan_standalone_web_contents_host.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "chrome/browser/ui/zan/zan_toast_policy.h"
#include "chrome/browser/ui/zan/zan_toast_widget.h"
#include "chrome/browser/ui/zan/zan_window_backdrop.h"
#include "chrome/browser/ui/zan/zan_window_group.h"
#include "chrome/common/chrome_switches.h"
#include "chrome/common/pref_names.h"
#include "chrome/common/webui_url_constants.h"
#include "components/input/native_web_keyboard_event.h"
#include "components/javascript_dialogs/app_modal_dialog_manager.h"
#include "components/keep_alive_registry/keep_alive_registry.h"
#include "components/keep_alive_registry/keep_alive_types.h"
#include "components/keep_alive_registry/scoped_keep_alive.h"
#include "components/omnibox/browser/autocomplete_classifier.h"
#include "components/omnibox/browser/autocomplete_match.h"
#include "components/permissions/permission_request_manager.h"
#include "components/prefs/pref_service.h"
#include "components/zoom/page_zoom.h"
#include "components/zoom/zoom_controller.h"
#include "components/zoom/zoom_observer.h"
#include "content/public/browser/browser_context.h"
#include "content/public/browser/download_item_utils.h"
#include "content/public/browser/file_select_listener.h"
#include "content/public/browser/invalidate_type.h"
#include "content/public/browser/keyboard_event_processing_result.h"
#include "content/public/browser/media_stream_request.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/permission_controller.h"
#include "content/public/browser/permission_descriptor_util.h"
#include "content/public/browser/reload_type.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/site_instance.h"
#include "content/public/browser/weak_document_ptr.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_delegate.h"
#include "content/public/browser/zan_created_window_info.h"
#include "content/public/common/content_switches.h"
#include "content/public/common/page_zoom.h"
#include "content/public/common/referrer.h"
#include "third_party/blink/public/common/input/web_input_event.h"
#include "third_party/blink/public/common/page/page_zoom.h"
#include "third_party/blink/public/common/permissions/permission_utils.h"
#include "third_party/blink/public/mojom/frame/fullscreen.mojom.h"
#include "third_party/blink/public/mojom/manifest/display_mode.mojom.h"
#include "third_party/blink/public/mojom/mediastream/media_stream.mojom.h"
#include "third_party/blink/public/mojom/window_features/window_features.mojom.h"
#include "third_party/metrics_proto/omnibox_event.pb.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/base/accelerators/accelerator.h"
#include "ui/base/base_window.h"
#include "ui/base/clipboard/clipboard.h"
#include "ui/base/clipboard/scoped_clipboard_writer.h"
#include "ui/base/page_transition_types.h"
#include "ui/base/window_open_disposition.h"
#include "ui/color/color_id.h"
#include "ui/color/color_provider.h"
#include "ui/compositor/layer.h"
#include "ui/compositor/layer_solid_color.h"
#include "ui/content_accelerators/accelerator_util.h"
#include "ui/display/display.h"
#include "ui/display/screen.h"
#include "ui/display/types/display_constants.h"
#include "ui/events/event_constants.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/gfx/animation/animation.h"
#include "ui/gfx/color_utils.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/rounded_corners_f.h"
#include "ui/gfx/geometry/size.h"
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/controls/webview/unhandled_keyboard_event_handler.h"
#include "ui/views/controls/webview/webview.h"
#include "ui/views/focus/focus_manager.h"
#include "ui/views/view.h"
#include "ui/views/view_observer.h"
#include "ui/views/widget/widget.h"
#include "ui/views/widget/widget_delegate.h"
#include "ui/views/widget/widget_observer.h"
#include "url/gurl.h"
#include "url/origin.h"

#if BUILDFLAG(IS_MAC)
#include "chrome/browser/ui/zan/zan_remote_gpu_mac.h"

namespace zan {
views::NativeWidget* CreateLittleZanNativeWidget(
    views::Widget*,
    base::RepeatingClosure on_fullscreen_complete);
std::pair<int, int> LittleZanCaptionInsets(views::Widget*);
void PrepareLittleZanExternalOpen();
void RegisterLittleZan(views::Widget*);
void PresentLittleZan(views::Widget*, bool from_outside);
void ReleaseLittleZanFront(views::Widget*);
// Shrinks the window back into the link it came from, then runs `done`; false
// when it closes as it is (Reduce Motion, hidden, full screen, ...).
bool DismissLittleZan(views::Widget*, base::RepeatingClosure done);
}  // namespace zan
#elif BUILDFLAG(IS_WIN)
#include <windows.h>

#include "base/path_service.h"
#include "base/scoped_observation.h"
#include "chrome/browser/ui/zan/zan_remote_gpu_win.h"
#include "chrome/browser/ui/zan/zan_win_identity_policy.h"
#include "chrome/install_static/install_util.h"
#include "content/public/browser/gpu_data_manager.h"
#include "content/public/browser/gpu_data_manager_observer.h"
#include "ui/aura/window.h"
#include "ui/base/win/shell.h"
#include "ui/views/widget/desktop_aura/desktop_native_widget_aura.h"
#include "ui/views/widget/desktop_aura/desktop_window_tree_host_win.h"
#include "ui/views/win/hwnd_util.h"
#endif

namespace zan {
namespace {

constexpr char kBarKind[] = "little_zan_bar";

ZanInvarLoader* LoaderFor(std::string_view kind) {
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  return ZanInvarLoader::ForSurface(kind);
#else
  return ZanInvarLoader::Get();
#endif
}

bool BarAvailable() {
  auto* loader = LoaderFor(kBarKind);
  return loader->EnsureLoaded() && loader->attach_ex() &&
         loader->HasCapability(ZAN_INVAR_CAP_LITTLE_ZAN_BAR);
}

constexpr int kCommand =
    BUILDFLAG(IS_MAC) ? ui::EF_COMMAND_DOWN : ui::EF_CONTROL_DOWN;

#if BUILDFLAG(IS_WIN)
void ApplyLittleZanTaskbarIdentityWin(HWND hwnd) {
  if (!hwnd) {
    return;
  }
  const std::wstring app_id = install_static::GetBaseAppId();
  base::FilePath exe_path;
  if (base::PathService::Get(base::FILE_EXE, &exe_path)) {
    const auto is_regular_file = [](const std::wstring& path) {
      if (path.empty()) {
        return false;
      }
      const DWORD attrs = ::GetFileAttributesW(path.c_str());
      return attrs != INVALID_FILE_ATTRIBUTES &&
             !(attrs & FILE_ATTRIBUTE_DIRECTORY);
    };
    const WinLauncherPaths candidates =
        ResolveWinLauncherPaths(exe_path.value());
    const bool launcher_exists = is_regular_file(candidates.launcher_exe);
    const bool icon_exists =
        launcher_exists && is_regular_file(candidates.icon_ico);
    const WinRelaunchDetails details =
        ResolveWinRelaunchDetails(exe_path.value(), launcher_exists,
                                  icon_exists);
    if (!details.command_line.empty()) {
      ui::win::SetAppDetailsForWindow(app_id, base::FilePath(details.icon_path),
                                      0, details.command_line,
                                      details.pinned_name, hwnd);
      return;
    }
  }
  ui::win::SetAppIdForWindow(app_id, hwnd);
}

// Chromium's extended client frame with the whole top row the bar's: the bar
// draws the window's buttons (winCaptionButtons), DWM only a 1 px top frame.
class LittleZanFrame final : public views::DesktopWindowTreeHostWin,
                             public content::GpuDataManagerObserver {
 public:
  using DesktopWindowTreeHostWin::DesktopWindowTreeHostWin;

  void ApplyTaskbarIdentity() {
    ApplyLittleZanTaskbarIdentityWin(GetHWND());
  }
  void WatchBackdrop(base::RepeatingClosure refresh) {
    refresh_backdrop_ = std::move(refresh);
    gpu_observation_.Observe(content::GpuDataManager::GetInstance());
    RefreshBackdrop();
  }
  void WatchFullscreen(base::RepeatingClosure on_fullscreen_changed) {
    on_fullscreen_changed_ = std::move(on_fullscreen_changed);
  }
  void SetBarHiddenForFullscreen(bool hidden) {
    bar_hidden_for_fullscreen_ = hidden;
  }
  void OnGpuInfoUpdate() override { RefreshBackdrop(); }

  void SetBackgroundColor(SkColor color) override {
    // Chromium writes the system dark mode here, after the view theme change.
    DesktopWindowTreeHostWin::SetBackgroundColor(color);
    RefreshBackdrop();
  }
  void PostHandleMSG(UINT message, WPARAM w_param, LPARAM l_param) override {
    DesktopWindowTreeHostWin::PostHandleMSG(message, w_param, l_param);
    if (message == WM_SETTINGCHANGE || message == WM_DWMCOMPOSITIONCHANGED) {
      RefreshBackdrop();
    }
  }
  void SetFullscreen(bool fullscreen, int64_t target_display_id) override {
    auto refresh = refresh_backdrop_;
    auto on_fs = on_fullscreen_changed_;
    DesktopWindowTreeHostWin::SetFullscreen(fullscreen, target_display_id);
    if (refresh) {
      refresh.Run();
    }
    if (on_fs) {
      on_fs.Run();
    }
  }
  void HandleDestroying() override {
    gpu_observation_.Reset();
    refresh_backdrop_.Reset();
    on_fullscreen_changed_.Reset();
    DetachStandaloneWindowBackdropWin(GetHWND());
    ui::win::ClearWindowPropertyStore(GetHWND());
    DesktopWindowTreeHostWin::HandleDestroying();
  }

  bool GetClientAreaInsets(gfx::Insets* insets, int border) const override {
    const auto ci =
        LittleZanWinClientAreaInsets(border, IsMaximized(), IsFullscreen());
    *insets = gfx::Insets::TLBR(ci.top, ci.left, ci.bottom, ci.right);
    return true;
  }
  bool GetDwmFrameInsetsInPixels(gfx::Insets* insets) const override {
    // (as tall as the bar, DWM would hit-test buttons it no longer draws there)
    *insets = gfx::Insets::TLBR(LittleZanWinDwmTopInset(IsFullscreen()), 0, 0,
                                0);
    return true;
  }
  int GetNonClientComponent(const gfx::Point& point) const override {
    HWND hwnd = GetHWND();
    UINT dpi = GetDpiForWindow(hwnd);
    if (dpi == 0) {
      dpi = 96;
    }
    const int raw_top =
        MulDiv(kLittleZanTopResizeDip, static_cast<int>(dpi), 96);
    const int top_resize_px = raw_top > 1 ? raw_top : 1;
    const int corner_px =
        MulDiv(kLittleZanTopResizeCornerDip, static_cast<int>(dpi), 96);
    const int bar_px = bar_hidden_for_fullscreen_
                           ? 0
                           : MulDiv(kLittleZanBarHeight, static_cast<int>(dpi), 96);
    RECT client{};
    const int width = GetClientRect(hwnd, &client)
                          ? static_cast<int>(client.right - client.left)
                          : 0;
    const bool can_resize =
        (GetWindowLongW(hwnd, GWL_STYLE) & WS_THICKFRAME) != 0;
    const int hit = LittleZanWinNonClientHit(
        point.x(), point.y(), width, bar_px, top_resize_px, corner_px,
        IsMaximized(), IsFullscreen(), can_resize, HTTOP, HTTOPLEFT, HTTOPRIGHT,
        HTCAPTION, HTNOWHERE);
    return hit != HTNOWHERE
               ? hit
               : DesktopWindowTreeHostWin::GetNonClientComponent(point);
  }

 private:
  void RefreshBackdrop() {
    if (refresh_backdrop_) {
      refresh_backdrop_.Run();
    }
  }

  bool bar_hidden_for_fullscreen_ = false;
  base::RepeatingClosure refresh_backdrop_;
  base::RepeatingClosure on_fullscreen_changed_;
  base::ScopedObservation<content::GpuDataManager, content::GpuDataManagerObserver>
      gpu_observation_{this};
};
#endif

// The frame a new window draws before its bar has said its Space's: the last
// one a Little Zan drew.
FrameThemeSpec& LastFrame() {
  static FrameThemeSpec frame;
  return frame;
}

std::string Field(const base::DictValue& dict, const char* key) {
  const auto* value = dict.FindString(key);
  return value ? *value : std::string();
}

class LittleZan;

std::vector<LittleZan*>& LiveLittleZanWindows() {
  static base::NoDestructor<std::vector<LittleZan*>> windows;
  return *windows;
}

// A top-level OS window independent of the lifetime, visibility and desktop of
// any BrowserView. Its only children are the live page and Invar's native view.
class LittleZan final : public views::WidgetDelegate,
                        public views::WidgetObserver,
                        public views::ViewObserver,
                        public content::WebContentsDelegate,
                        public ui::AcceleratorTarget,
                        public zoom::ZoomObserver {
 public:
  LittleZan(Profile* profile, std::unique_ptr<ScopedProfileKeepAlive> keep)
      : keep_profile_(std::move(keep)),
        profile_(profile),
        profile_id_(profile->GetPath().BaseName().AsUTF8Unsafe()),
        contents_(content::WebContents::Create(
            content::WebContents::CreateParams(profile))) {
    LiveLittleZanWindows().push_back(this);
  }

  ~LittleZan() override {
    std::erase(LiveLittleZanWindows(), this);
    ResetDownloadFeedback();
    if (toast_) {
      toast_->Dismiss();
      toast_.reset();
    }
    if (omnibox_session_) {
      omnibox_session_->Reset();
    }
    DetachBar();
    zoom_observation_.Reset();
    standalone_host_.DetachForPromoteOrDestroy();
    // Init may fail before the widget observer owns teardown.
    if (contents_) {
      contents_->SetDelegate(nullptr);
    }
    page_ = nullptr;
    bar_ = nullptr;
    backing_ = nullptr;
#if BUILDFLAG(IS_WIN)
    win_frame_ = nullptr;
#endif
#if BUILDFLAG(IS_MAC)
    DetachStandaloneWindowBackdrop(widget_.get());
#endif
    widget_.reset();
  }

  bool Init() {
    owner_ = LoaderFor(kBarKind);
    static constexpr ZanInvarHostVtable kHost = {
        sizeof(ZanInvarHostVtable), ZAN_INVAR_HOST_FLAG_UNHANDLED_KEY_CONSUMES,
        &Invoke, nullptr, &UnhandledKey};
    do {
      surface_ = owner_->attach_ex()(kBarKind, sizeof(kBarKind) - 1,
                                     /*clear_bg=*/1, /*flags=*/0, &kHost, this);
    } while (surface_ <= 0 && ReclaimBarSlot());
    if (surface_ <= 0) {
      return false;
    }
    ++mount_gen_;
    SetTitle(u"Little Zan");
    // (CanMinimize, CanMaximize and CanResize: the bar's window buttons ask them)
    SetHasWindowSizeControls(true);
    // The Space-colored frame, and on it the page as a rounded card. No
    // shadow: one as wide as the frame would tint it under the page only, and
    // show where the bar, drawn over it, ends.
    auto* root = SetContentsView(std::make_unique<views::View>());
    // (the page may not have a frame yet)
    backing_ = root->AddChildView(std::make_unique<views::View>());
    backing_->SetPaintToLayer(ui::LAYER_SOLID_COLOR);
    page_ = root->AddChildView(std::make_unique<views::WebView>(profile_));
    page_->SetPaintToLayer();
    page_->layer()->SetFillsBoundsOpaquely(false);
    ApplyFrame();
#if BUILDFLAG(IS_WIN)
    // (the window's least size is its contents': its buttons and the capsule)
    root->SetPreferredSize(gfx::Size(kLittleZanMinWidth, kLittleZanBarHeight));
#endif
    bar_ = root->AddChildView(std::make_unique<views::NativeViewHost>());
    SetInitiallyFocusedView(page_);
    widget_ = std::make_unique<views::Widget>();
    views::Widget::InitParams params(
        views::Widget::InitParams::CLIENT_OWNS_WIDGET);
    params.name = "LittleZan";
    params.delegate = this;
#if BUILDFLAG(IS_MAC)
    params.native_widget = CreateLittleZanNativeWidget(
        widget_.get(),
        base::BindRepeating(&LittleZan::OnFullscreenTransitionComplete,
                            weak_.GetWeakPtr()));
#elif BUILDFLAG(IS_WIN)
    auto* native = new views::DesktopNativeWidgetAura(widget_.get());
    params.native_widget = native;
    auto* host = new LittleZanFrame(widget_.get(), native);
    win_frame_ = host;
    params.desktop_window_tree_host = host;
#endif
    widget_->Init(std::move(params));
#if BUILDFLAG(IS_MAC)
    window_translucent_ =
        SyncStandaloneWindowBackdrop(widget_.get(), frame_.dark);
    if (bar_) {
      if (!bar_->layer()) {
        bar_->SetPaintToLayer();
      }
      bar_->layer()->SetFillsBoundsOpaquely(false);
    }
#elif BUILDFLAG(IS_WIN)
    host->ApplyTaskbarIdentity();
    host->WatchBackdrop(
        base::BindRepeating(&LittleZan::ApplyFrame, weak_.GetWeakPtr()));
    host->WatchFullscreen(base::BindRepeating(
        &LittleZan::OnFullscreenTransitionComplete, weak_.GetWeakPtr()));
#endif
    widget_->CenterWindow(gfx::Size(1080, 760));
    contents_->SetDelegate(this);
    page_->SetWebContents(contents_.get());
    standalone_host_.Attach(contents_.get(), profile_, widget_.get(), page_);
    if (auto* zoom_ctrl =
            zoom::ZoomController::FromWebContents(contents_.get())) {
      zoom_observation_.Observe(zoom_ctrl);
    }
    AttachPeekLinkArming(contents_.get());
    download_observer_ = std::make_unique<ZanDownloadObserver>(
        base::DoNothing(),
        base::BindRepeating(&LittleZan::OnDownloadToast, weak_.GetWeakPtr()),
        base::BindRepeating(&LittleZan::OnDownloadStarted, weak_.GetWeakPtr()),
        base::BindRepeating(
            [](base::WeakPtr<LittleZan> self, download::DownloadItem* item) {
              return self && self->OwnsDownloadItem(item);
            },
            weak_.GetWeakPtr()));
    download_observer_->SetProfile(profile_);
    if (!AttachInvarNativeViewPlatform(bar_, NativeBar(), false,
                                       SurfaceKey())) {
      return false;
    }
    mounted_ = true;
#if BUILDFLAG(IS_MAC)
    if (owner_ == ZanInvarLoader::RemoteIfLoaded()) {
      if (!bar_->layer()) {
        bar_->SetPaintToLayer();
      }
      bar_->layer()->SetFillsBoundsOpaquely(false);
    }
#elif BUILDFLAG(IS_WIN)
    SetInvarChildTopResizePassthroughDip(NativeBar(), kLittleZanTopResizeDip);
    if (owner_ == ZanInvarLoader::RemoteIfLoaded()) {
      remote_fallback_sub_ = RegisterWinRemoteFallbackCallback(
          base::BindRepeating(&LittleZan::OnWinRemoteFallback,
                              weak_.GetWeakPtr()));
    }
#endif
    root->AddObserver(this);
    widget_->AddObserver(this);
    auto* focus = widget_->GetFocusManager();
    static_assert(ui::VKEY_C == kStandaloneKeyC &&
                  ui::VKEY_D == kStandaloneKeyD &&
                  ui::VKEY_F == kStandaloneKeyF &&
                  ui::VKEY_I == kStandaloneKeyI &&
                  ui::VKEY_J == kStandaloneKeyJ &&
                  ui::VKEY_L == kStandaloneKeyL &&
                  ui::VKEY_O == kStandaloneKeyO &&
                  ui::VKEY_P == kStandaloneKeyP &&
                  ui::VKEY_R == kStandaloneKeyR &&
                  ui::VKEY_S == kStandaloneKeyS &&
                  ui::VKEY_W == kStandaloneKeyW &&
                  ui::VKEY_0 == kStandaloneKey0 &&
                  ui::VKEY_NUMPAD0 == kStandaloneKeyNumpad0 &&
                  ui::VKEY_ADD == kStandaloneKeyAdd &&
                  ui::VKEY_SUBTRACT == kStandaloneKeySubtract &&
                  ui::VKEY_F5 == kStandaloneKeyF5 &&
                  ui::VKEY_F12 == kStandaloneKeyF12 &&
                  ui::VKEY_OEM_PLUS == kStandaloneKeyOemPlus &&
                  ui::VKEY_OEM_MINUS == kStandaloneKeyOemMinus &&
                  ui::VKEY_OEM_4 == kStandaloneKeyOem4 &&
                  ui::VKEY_OEM_6 == kStandaloneKeyOem6 &&
                  ui::VKEY_LEFT == kStandaloneKeyLeft &&
                  ui::VKEY_RIGHT == kStandaloneKeyRight &&
                  ui::VKEY_ESCAPE == kStandaloneKeyEscape);
    for (auto key :
         {ui::Accelerator(ui::VKEY_W, kCommand),
          ui::Accelerator(ui::VKEY_O, kCommand),
          ui::Accelerator(ui::VKEY_OEM_4, kCommand),
          ui::Accelerator(ui::VKEY_OEM_6, kCommand),
          ui::Accelerator(ui::VKEY_R, kCommand),
          ui::Accelerator(ui::VKEY_L, kCommand),
          ui::Accelerator(ui::VKEY_R, kCommand | ui::EF_SHIFT_DOWN),
          ui::Accelerator(ui::VKEY_C, kCommand | ui::EF_SHIFT_DOWN),
          ui::Accelerator(ui::VKEY_OEM_PLUS, kCommand),
          ui::Accelerator(ui::VKEY_OEM_PLUS, kCommand | ui::EF_SHIFT_DOWN),
          ui::Accelerator(ui::VKEY_OEM_MINUS, kCommand),
          ui::Accelerator(ui::VKEY_OEM_MINUS, kCommand | ui::EF_SHIFT_DOWN),
          ui::Accelerator(ui::VKEY_ADD, kCommand),
          ui::Accelerator(ui::VKEY_SUBTRACT, kCommand),
          ui::Accelerator(ui::VKEY_0, kCommand),
          ui::Accelerator(ui::VKEY_NUMPAD0, kCommand)}) {
      focus->RegisterAccelerator(key, ui::AcceleratorManager::kHighPriority,
                                 this);
    }
#if !BUILDFLAG(IS_MAC)
    for (auto key : {ui::Accelerator(ui::VKEY_F5, ui::EF_NONE),
                     ui::Accelerator(ui::VKEY_F5, kCommand),
                     ui::Accelerator(ui::VKEY_LEFT, ui::EF_ALT_DOWN),
                     ui::Accelerator(ui::VKEY_RIGHT, ui::EF_ALT_DOWN),
                     ui::Accelerator(ui::VKEY_D, ui::EF_ALT_DOWN)}) {
      focus->RegisterAccelerator(key, ui::AcceleratorManager::kHighPriority,
                                 this);
    }
#endif
    // Page-level shortcuts register at kNormalPriority so web pages receive
    // keydown first and may call preventDefault() before Little Zan handles them.
    for (auto key : {ui::Accelerator(ui::VKEY_F, kCommand),
                     ui::Accelerator(ui::VKEY_P, kCommand),
                     ui::Accelerator(ui::VKEY_S, kCommand)}) {
      focus->RegisterAccelerator(key, ui::AcceleratorManager::kNormalPriority,
                                 this);
    }
#if BUILDFLAG(IS_MAC)
    for (auto key :
         {ui::Accelerator(ui::VKEY_S, kCommand | ui::EF_SHIFT_DOWN),
          ui::Accelerator(ui::VKEY_I, kCommand | ui::EF_ALT_DOWN),
          ui::Accelerator(ui::VKEY_J, kCommand | ui::EF_ALT_DOWN)}) {
      focus->RegisterAccelerator(key, ui::AcceleratorManager::kNormalPriority,
                                 this);
    }
#else
    for (auto key :
         {ui::Accelerator(ui::VKEY_F12, ui::EF_NONE),
          ui::Accelerator(ui::VKEY_I, kCommand | ui::EF_SHIFT_DOWN),
          ui::Accelerator(ui::VKEY_J, kCommand | ui::EF_SHIFT_DOWN)}) {
      focus->RegisterAccelerator(key, ui::AcceleratorManager::kNormalPriority,
                                 this);
    }
#endif
    closing_ = chrome::AddClosingAllBrowsersCallback(
        base::BindRepeating(&LittleZan::OnClosingAll, weak_.GetWeakPtr()));
    return true;
  }

  void Show(const GURL& url,
            const content::Referrer& referrer,
            const std::optional<url::Origin>& initiator,
            bool from_outside) {
    auto self = weak_.GetWeakPtr();
    changes_ = ZanSharedStore::GetInstance()->RegisterChangeCallback(
        base::BindRepeating(&LittleZan::OnStoreChanged, self));
    OnStoreChanged(0, base::DictValue());
    Layout();
    content::NavigationController::LoadURLParams params(url);
    params.referrer = referrer;
    params.initiator_origin = initiator;
    params.transition_type = ui::PAGE_TRANSITION_LINK;
    contents_->GetController().LoadURLWithParams(params);
    if (self) {
      Push();
#if BUILDFLAG(IS_MAC)
      RegisterLittleZan(widget_.get());
#endif
      widget_->Show();
    }
#if BUILDFLAG(IS_MAC)
    if (self) {
      PresentLittleZan(widget_.get(), from_outside);
      Layout();
    }
#else
    if (self) {
      Layout();
      widget_->Activate();
    }
#endif
  }

  std::optional<LittleZanBubbleAnchorSnapshot> BubbleAnchorForContents(
      const content::WebContents* wc) const {
    if (!wc || contents_.get() != wc || !widget_ || widget_->IsClosed()) {
      return std::nullopt;
    }
    LittleZanBubbleAnchorSnapshot out;
    const bool tab_fullscreen = fullscreen_.IsTabFullscreen();
    const bool bar_drawn = mounted_ && bar_ && bar_->IsDrawn();
    out.geometry.bar_visible = LittleZanBarVisible(tab_fullscreen) && bar_drawn;
    if (out.geometry.bar_visible) {
      const gfx::Rect bar_screen = bar_->GetBoundsInScreen();
      if (!bar_screen.IsEmpty()) {
        out.geometry.bar_bounds = BubbleRect{
            bar_screen.x(), bar_screen.y(), bar_screen.width(),
            (std::min)(kLittleZanBarHeight, bar_screen.height())};
      }
    }
    out.geometry.leading_caption_inset = insets_.first;
    out.geometry.trailing_caption_inset = insets_.second;
    out.geometry.can_go_back = contents_->GetController().CanGoBack();
    out.geometry.is_mac = !!BUILDFLAG(IS_MAC);
    out.geometry.win_caption_buttons = !!BUILDFLAG(IS_WIN);

    gfx::Rect page_screen = contents_->GetContainerBounds();
    if (page_screen.IsEmpty() && page_) {
      page_screen = page_->GetBoundsInScreen();
    }
    out.page_bounds = BubbleRect{page_screen.x(), page_screen.y(),
                                 page_screen.width(), page_screen.height()};
    return out;
  }

 private:
  bool ReclaimBarSlot() const {
    return (owner_ == LoaderFor("context_menu") &&
            ZanContextMenuWidget::ReclaimOneWarmMenu()) ||
           ZanOverlayWidget::ReclaimHiddenFor(owner_) ||
           (owner_ == LoaderFor("toast") && ZanToastWidget::ReclaimOneToast());
  }

  uint64_t SurfaceKey() const { return reinterpret_cast<uint64_t>(this); }
  void* NativeBar() const {
    return (owner_ && owner_->is_loaded() && surface_ > 0)
               ? owner_->native_view()(surface_)
               : nullptr;
  }
  void ReplyIfCurrent(uint64_t mount_gen,
                      int32_t sid,
                      uint64_t request,
                      bool ok) {
    if (request && mounted_ && owner_ && owner_->is_loaded() &&
        mount_gen == mount_gen_ && sid == surface_) {
      owner_->invoke_reply()(surface_, request, ok, ok ? "true" : "false",
                             ok ? 4 : 5);
    }
  }
  void Kick() {}

  void DetachBar() {
    if (surface_ <= 0) {
      return;
    }
    ++mount_gen_;
    url_edit_open_seq_ = 0;
    int id = std::exchange(surface_, -1);
    ZanInvarLoader* owner = owner_.get();
    owner_ = nullptr;
#if BUILDFLAG(IS_WIN)
    remote_fallback_sub_ = {};
#endif
    if (mounted_) {
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
      SyncRemoteLayer(owner, id, nullptr, 0);
#endif
      if (owner && owner->is_loaded()) {
        DetachInvarNativeViewPlatform(bar_, owner->native_view()(id));
      }
      mounted_ = false;
    }
    if (owner && owner->is_loaded()) {
      owner->detach()(id);
    }
  }

#if BUILDFLAG(IS_WIN)
  void OnWinRemoteFallback() {
    remote_fallback_sub_ = {};
    if (surface_ <= 0 || !owner_ || owner_ == ZanInvarLoader::Get()) {
      return;
    }
    DetachBar();
    if (bar_) {
      bar_->SetVisible(false);
    }
  }
#endif

  void Layout() {
    if (!mounted_) {
      return;
    }
    auto previous = insets_;
#if BUILDFLAG(IS_MAC)
    insets_ = LittleZanCaptionInsets(widget_.get());
#endif
    // (Windows: none, {0, 0}; the bar draws the window's buttons in its row)
    auto bounds = GetContentsView()->GetLocalBounds();
    int top = std::min(kLittleZanBarHeight, bounds.height());
    const bool tab_fullscreen = fullscreen_.IsTabFullscreen();
    const auto card = LittleZanCardBoundsForState(
        bounds.width(), bounds.height(), kPageFrameInsetDip,
        kZanInsetCornerRadius, tab_fullscreen);
    const gfx::Rect page(card.x, card.y, card.w, card.h);
    const gfx::RoundedCornersF corners(card.radius);
    backing_->SetBoundsRect(page);
    backing_->layer()->SetRoundedCornerRadius(corners);
    page_->SetBoundsRect(page);
    page_->layer()->SetRoundedCornerRadius(corners);
    // The overlay's transparent dismiss layer covers the page without reflow.
    const bool bar_visible = LittleZanBarVisible(tab_fullscreen);
    const bool overlay_open = bar_visible && OverlayOpen();
    bar_->SetVisible(bar_visible);
    if (bar_visible) {
      bar_->SetBounds(0, 0, bounds.width(),
                      overlay_open ? bounds.height() : top);
    } else {
      bar_->SetBounds(0, 0, 0, 0);
    }
#if BUILDFLAG(IS_WIN)
    if (win_frame_) {
      win_frame_->SetBarHiddenForFullscreen(!bar_visible);
    }
#endif
    SyncInvarNativeViewBoundsPlatform(bar_, NativeBar(), 0, 0, overlay_open,
                                      false, /*force_raise=*/overlay_open,
                                      insets_.second, kLittleZanBarHeight);
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
    SyncRemoteLayer(owner_, surface_, bar_, 0);
#endif
    // (the bar draws its part of a frame as tall as the window)
    const bool resized =
        std::exchange(height_, bounds.height()) != bounds.height();
    if (previous != insets_) {
      Push();
    } else if (resized) {
      Push();
    }
    Kick();
  }

  bool OverlayOpen() const {
    return LittleZanOverlayOpen(menu_open_, url_edit_open_);
  }

  void StopOmnibox() {
    if (omnibox_session_) {
      omnibox_session_->Stop();
    }
    omnibox_seq_ = 0;
    omnibox_query_.clear();
    omnibox_matches_.clear();
  }

  void OnOmniboxResults(const std::string& profile_id,
                        uint64_t seq,
                        const std::string& query,
                        base::ListValue matches) {
    if (!url_edit_open_ ||
        !ShouldAcceptOmniboxResult(profile_id_, profile_id, omnibox_seq_,
                                   seq)) {
      return;
    }
    omnibox_query_ = query;
    omnibox_matches_ = std::move(matches);
    Push();
  }

  GURL ResolveLittleZanNavUrl(const std::string& raw) const {
    std::string trimmed;
    base::TrimWhitespaceASCII(raw, base::TRIM_ALL, &trimmed);
    if (trimmed.empty() || !profile_) {
      return GURL();
    }
    AutocompleteClassifier* classifier =
        AutocompleteClassifierFactory::GetForProfile(profile_);
    if (!classifier) {
      return GURL();
    }
    AutocompleteMatch match;
    classifier->Classify(base::UTF8ToUTF16(trimmed),
                         /*in_keyword_mode=*/false,
                         /*allow_exact_keyword_match=*/true,
                         metrics::OmniboxEventProto::OTHER, &match,
                         /*alternate_nav_url=*/nullptr);
    return match.destination_url.is_valid() ? match.destination_url : GURL();
  }

  void OnViewBoundsChanged(views::View*) override { Layout(); }
  void OnViewThemeChanged(views::View*) override { Push(); }

  void OnWidgetBoundsChanged(views::Widget*, const gfx::Rect&) override {
    SyncExternalFullscreenExit(/*transition_complete=*/false);
    // (maximized or restored: the bar's middle window button says which)
    if (maximized_ != widget_->IsMaximized()) {
      Push();
    }
    if (contents_) {
      if (auto* permissions =
              permissions::PermissionRequestManager::FromWebContents(
                  contents_.get())) {
        permissions->UpdateAnchor();
      }
    }
  }

  void OnWidgetActivationChanged(views::Widget*, bool active) override {
    active_ = active;
    if (!active && OverlayOpen()) {
      ++menu_close_seq_;
      StopOmnibox();
    } else if (active) {
      Layout();
    }
    // (the window buttons' glyphs are quieter while the window is not active)
    Push();
  }

  void OnWidgetDestroying(views::Widget* widget) override {
    widget->RemoveObserver(this);
    GetContentsView()->RemoveObserver(this);
    ResetDownloadFeedback();
    weak_.InvalidateWeakPtrs();
    if (toast_) {
      toast_->Dismiss();
      toast_.reset();
    }
    if (omnibox_session_) {
      omnibox_session_->Reset();
    }
    DetachBar();
    zoom_observation_.Reset();
    standalone_host_.DetachForPromoteOrDestroy();
    if (contents_) {
      page_->SetWebContents(nullptr);
      contents_.reset();
    }
    page_ = nullptr;
    bar_ = nullptr;
    backing_ = nullptr;
#if BUILDFLAG(IS_WIN)
    win_frame_ = nullptr;
#endif
    base::SequencedTaskRunner::GetCurrentDefault()->DeleteSoon(FROM_HERE, this);
  }

  void OnClosingAll(bool closing) {
    if (closing) {
      discard_ = true;
      widget_->Close();
    }
  }

  bool OnCloseRequested(views::Widget::ClosedReason) override {
    if (!contents_ || discard_) {
      return true;
    }
    if (!unloaded_ && !before_unload_ && contents_->NeedToFireBeforeUnload()) {
      before_unload_ = true;
      contents_->DispatchBeforeUnload(/*auto_cancel=*/false);
      return false;
    }
    return !before_unload_ && Shrunk();
  }

  // Little Zan goes back into the link it came out of before it closes.
  bool Shrunk() {
#if BUILDFLAG(IS_MAC)
    if (shrunk_) {
      return true;
    }
    if (!shrinking_) {
      shrinking_ = DismissLittleZan(
          widget_.get(), base::BindPostTaskToCurrentDefault(base::BindRepeating(
                             &LittleZan::OnShrunk, weak_.GetWeakPtr())));
    }
    return !shrinking_;
#else
    return true;
#endif
  }

  void OnShrunk() {
    shrunk_ = true;
    widget_->Close();
  }

  void BeforeUnloadFired(content::WebContents*,
                         bool proceed,
                         bool* proceed_to_fire_unload) override {
    *proceed_to_fire_unload = false;
    before_unload_ = false;
    if (proceed) {
      unloaded_ = true;
      widget_->Close();
    }
  }

  content::JavaScriptDialogManager* GetJavaScriptDialogManager(
      content::WebContents*) override {
    return javascript_dialogs::AppModalDialogManager::GetInstance();
  }

  void CloseContents(content::WebContents*) override { widget_->Close(); }

  void RequestMediaAccessPermission(
      content::WebContents* web_contents,
      const content::MediaStreamRequest& request,
      content::MediaResponseCallback callback) override {
    if (before_unload_ || !web_contents || web_contents != contents_.get()) {
      std::move(callback).Run(
          blink::mojom::StreamDevicesSet(),
          blink::mojom::MediaStreamRequestResult::INVALID_STATE, nullptr);
      return;
    }
    MediaCaptureDevicesDispatcher::GetInstance()->ProcessMediaAccessRequest(
        web_contents, request, std::move(callback));
  }

  bool CheckMediaAccessPermission(
      content::RenderFrameHost* render_frame_host,
      const url::Origin& security_origin,
      blink::mojom::MediaStreamType type) override {
    return MediaCaptureDevicesDispatcher::GetInstance()
        ->CheckMediaAccessPermission(render_frame_host, security_origin, type);
  }

  int64_t CurrentDisplayId() const {
    if (!widget_ || widget_->IsClosed()) {
      return display::kInvalidDisplayId;
    }
    if (auto* screen = display::Screen::Get()) {
      return screen->GetDisplayNearestWindow(widget_->GetNativeWindow()).id();
    }
    return display::kInvalidDisplayId;
  }

  bool IsDisplayOnline(int64_t display_id) const {
    if (display_id == display::kInvalidDisplayId) {
      return false;
    }
    auto* screen = display::Screen::Get();
    display::Display unused;
    return screen && screen->GetDisplayWithDisplayId(display_id, &unused);
  }

  void OnFullscreenTransitionComplete() {
    SyncExternalFullscreenExit(/*transition_complete=*/true);
  }

  void SyncExternalFullscreenExit(bool transition_complete) {
    if (!widget_ || widget_->IsClosed() || in_fullscreen_sync_) {
      return;
    }
    const auto tr = fullscreen_.OnWidgetFullscreenObserved(
        widget_->IsFullscreen(), transition_complete, CurrentDisplayId());
    if (!tr.notify_web_contents_exit && !tr.layout_changed) {
      return;
    }
    in_fullscreen_sync_ = true;
    if (tr.notify_web_contents_exit && contents_) {
      contents_->ExitFullscreen(/*will_cause_resize=*/false);
    }
    in_fullscreen_sync_ = false;
    if (tr.layout_changed) {
      Layout();
      Push();
      if (contents_) {
        contents_->NotifyPreferencesChanged();
      }
    }
  }

  void ExitTabFullscreenFromUser() {
    if (!fullscreen_.IsTabFullscreen()) {
      return;
    }
    if (contents_) {
      contents_->ExitFullscreen(/*will_cause_resize=*/false);
    }
    if (fullscreen_.IsTabFullscreen()) {
      ExitFullscreenModeForTab(contents_.get());
    }
  }

  bool CanEnterFullscreenModeForTab(
      content::RenderFrameHost* requesting_frame) override {
    if (before_unload_ || !contents_ || !widget_ || widget_->IsClosed() ||
        !requesting_frame || !requesting_frame->IsActive() ||
        content::WebContents::FromRenderFrameHost(requesting_frame) !=
            contents_.get()) {
      return false;
    }
#if !BUILDFLAG(IS_MAC)
    if (!profile_ || !profile_->GetPrefs()->GetBoolean(prefs::kFullscreenAllowed)) {
      return false;
    }
#endif
    return true;
  }

  void EnterFullscreenModeForTab(
      content::RenderFrameHost* requesting_frame,
      const blink::mojom::FullscreenOptions& options) override {
    static_assert(kLittleZanInvalidDisplayId == display::kInvalidDisplayId);
    if (!CanEnterFullscreenModeForTab(requesting_frame)) {
      return;
    }
    if (OverlayOpen()) {
      menu_open_ = url_edit_open_ = false;
      ++menu_close_seq_;
      StopOmnibox();
    }
    bool has_window_management = false;
    if (options.display_id != display::kInvalidDisplayId) {
      if (auto* browser_context = requesting_frame->GetBrowserContext()) {
        if (auto* permissions = browser_context->GetPermissionController()) {
          has_window_management =
              permissions->GetPermissionStatusForCurrentDocument(
                  content::PermissionDescriptorUtil::
                      CreatePermissionDescriptorForPermissionType(
                          blink::PermissionType::WINDOW_MANAGEMENT),
                  requesting_frame) == blink::mojom::PermissionStatus::GRANTED;
        }
      }
    }
    int64_t target_display_id = LittleZanFullscreenDisplayId(
        options.display_id, has_window_management);
    if (target_display_id != display::kInvalidDisplayId &&
        !IsDisplayOnline(target_display_id)) {
      target_display_id = display::kInvalidDisplayId;
    }
    const auto tr = fullscreen_.EnterFromTab(
        widget_->IsFullscreen(), CurrentDisplayId(), target_display_id);
    if (tr.enter_os_fullscreen) {
      in_fullscreen_sync_ = true;
      widget_->SetFullscreen(true, tr.target_display_id);
      in_fullscreen_sync_ = false;
      if (widget_ && !widget_->IsClosed()) {
        fullscreen_.OnWidgetFullscreenObserved(widget_->IsFullscreen(),
                                               /*transition_complete=*/false,
                                               CurrentDisplayId());
      }
    }
    if (tr.layout_changed || tr.enter_os_fullscreen) {
      Layout();
      Push();
    }
    if (contents_) {
      contents_->NotifyPreferencesChanged();
    }
  }

  void ExitFullscreenModeForTab(content::WebContents* web_contents) override {
    if (web_contents && web_contents != contents_.get()) {
      return;
    }
    const bool widget_fs =
        widget_ && !widget_->IsClosed() && widget_->IsFullscreen();
    const auto tr = fullscreen_.ExitFromTab(widget_fs, CurrentDisplayId());
    if (widget_ && !widget_->IsClosed()) {
      if (tr.exit_os_fullscreen) {
        in_fullscreen_sync_ = true;
        widget_->SetFullscreen(false);
        in_fullscreen_sync_ = false;
      } else if (tr.enter_os_fullscreen &&
                 IsDisplayOnline(tr.target_display_id)) {
        in_fullscreen_sync_ = true;
        widget_->SetFullscreen(true, tr.target_display_id);
        in_fullscreen_sync_ = false;
      }
    }
    if (tr.layout_changed) {
      Layout();
      Push();
      if (contents_) {
        contents_->NotifyPreferencesChanged();
      }
    }
  }

  bool IsFullscreenForTabOrPending(
      const content::WebContents* web_contents) override {
    return web_contents && web_contents == contents_.get() &&
           fullscreen_.IsTabFullscreen();
  }

  blink::mojom::DisplayMode GetDisplayMode(
      const content::WebContents* web_contents) override {
    const bool widget_fs =
        widget_ && !widget_->IsClosed() && widget_->IsFullscreen();
    return web_contents && web_contents == contents_.get() &&
                   (fullscreen_.IsTabFullscreen() || widget_fs)
               ? blink::mojom::DisplayMode::kFullscreen
               : blink::mojom::DisplayMode::kBrowser;
  }

  void ActivateContents(content::WebContents* contents) override {
    if (!contents || contents != contents_.get() || !widget_ ||
        widget_->IsClosed()) {
      return;
    }
    if (widget_->IsMinimized()) {
      widget_->Restore();
    }
    widget_->Show();
    widget_->Activate();
  }

  void RunFileChooser(content::RenderFrameHost* render_frame_host,
                      scoped_refptr<content::FileSelectListener> listener,
                      const blink::mojom::FileChooserParams& params) override {
    if (before_unload_ || !render_frame_host || !contents_ ||
        content::WebContents::FromRenderFrameHost(render_frame_host) !=
            contents_.get()) {
      if (listener) {
        listener->FileSelectionCanceled();
      }
      return;
    }
    FileSelectHelper::RunFileChooser(render_frame_host, std::move(listener),
                                     params);
  }

  void EnumerateDirectory(content::WebContents* web_contents,
                          scoped_refptr<content::FileSelectListener> listener,
                          const base::FilePath& path) override {
    if (before_unload_ || !web_contents || web_contents != contents_.get()) {
      if (listener) {
        listener->FileSelectionCanceled();
      }
      return;
    }
    FileSelectHelper::EnumerateDirectory(web_contents, std::move(listener),
                                         path);
  }

  content::PictureInPictureResult EnterPictureInPicture(
      content::WebContents* web_contents) override {
    if (before_unload_ || !web_contents || web_contents != contents_.get()) {
      return content::PictureInPictureResult::kNotSupported;
    }
    return PictureInPictureWindowManager::GetInstance()
        ->EnterVideoPictureInPicture(web_contents);
  }

  void ExitPictureInPicture() override {
    PictureInPictureWindowManager::GetInstance()->ExitPictureInPicture();
  }

  void OnStoreChanged(uintptr_t, const base::DictValue&) {
    ZanSharedStore::GetInstance()->ReadState(
        profile_id_, base::BindOnce(&LittleZan::OnSpaces, weak_.GetWeakPtr()));
  }

  void OnSpaces(base::DictValue state) {
    auto* global = state.FindDict("global");
    auto* spaces = global ? global->FindList("spaces") : nullptr;
    spaces_.clear();
    if (spaces) {
      for (const auto& value : *spaces) {
        auto* item = value.GetIfDict();
        if (!item ||
            !LittleZanSpaceMatches(profile_id_, Field(*item, "profileId"),
                                   Field(*item, "id"))) {
          continue;
        }
        base::DictValue space;
        for (auto key : {"id", "name", "icon"}) {
          space.Set(key, Field(*item, key));
        }
        space.Set("accentHex", Field(*item, "accentColor"));
        if (const auto* theme = item->FindDict("theme")) {
          space.Set("theme", theme->Clone());
        }
        spaces_.Append(std::move(space));
      }
    }
    const auto current = ZanInvarSidebar::LittleZanSpace(profile_);
    target_ = HasSpace(current) ? current
              : spaces_.empty() ? std::string()
                                : Field(spaces_.front().GetDict(), "id");
    for (auto& space : spaces_) {
      space.GetDict().Set("active", Field(space.GetDict(), "id") == target_);
    }
    Push();
  }

  bool HasSpace(const std::string& id) const {
    return std::ranges::any_of(spaces_, [&](const base::Value& space) {
      return Field(space.GetDict(), "id") == id;
    });
  }

  // The bar says the frame of the Space the page opens in, as the sidebar
  // says a browser window's.
  bool SetFrame(const base::DictValue& params) {
    auto r = params.FindInt("r"), g = params.FindInt("g"),
         b = params.FindInt("b");
    if (!r || !g || !b) {
      return false;
    }
    std::vector<int> stops;
    if (const auto* list = params.FindList("stops")) {
      for (const auto& entry : *list) {
        if (auto rgb = entry.GetIfInt()) {
          stops.push_back(*rgb);
        }
      }
    }
    const auto frame = MakeFrameThemeSpec(
        *r, *g, *b, params.FindBool("paper").value_or(false),
        params.FindBool("dark").value_or(false),
        params.FindDouble("grain").value_or(0.0), stops,
        params.FindBool("translucent").value_or(false),
        params.FindDouble("alpha").value_or(1.0));
    if (frame != frame_) {
      frame_ = LastFrame() = frame;
      ApplyFrame();
    }
    return true;
  }

  void ApplyFrame() {
    auto* root = GetContentsView();
    auto frame = frame_;
#if BUILDFLAG(IS_WIN)
    const bool before = window_translucent_;
    if (widget_) {
      window_translucent_ =
          SyncStandaloneWindowBackdropWin(widget_.get(), profile_, frame.dark);
      // Aura already makes the native frame and compositor transparent, but
      // assumes the content repaints every pixel, even after fullscreen.
      widget_->GetNativeWindow()->SetFillsBoundsCompletely(!window_translucent_);
    }
    frame.alpha = LittleZanFrameAlpha(window_translucent_, frame.translucent,
                                     frame.alpha);
    frame.translucent = window_translucent_;
#endif
    root->SetBackground(CreateZanFrameThemeBackground(frame));
    root->SchedulePaint();
#if BUILDFLAG(IS_MAC)
    if (widget_) {
      window_translucent_ =
          SyncStandaloneWindowBackdrop(widget_.get(), frame_.dark);
    }
#endif
    backing_->layer()->AsSolidColor()->SetColor(SkColor4f::FromColor(
        frame_.dark ? SkColorSetRGB(0x1B, 0x1D, 0x1F) : SK_ColorWHITE));
#if BUILDFLAG(IS_WIN)
    if (before != window_translucent_) {
      Push();
    }
#endif
  }

  void Push() {
    if (!mounted_ || !contents_) {
      return;
    }
    const auto& url = contents_->GetVisibleURL();
    base::DictValue snap;
    snap.Set("url", url.spec());
    snap.Set("host", std::string(url.host()));
    snap.Set("title", base::UTF16ToUTF8(contents_->GetTitle()));
    snap.Set("loading", contents_->IsLoading());
    auto* colors = bar_->GetColorProvider();
    snap.Set("dark", colors && color_utils::IsDark(colors->GetColor(
                                   ui::kColorDialogBackground)));
    snap.Set("isMac", !!BUILDFLAG(IS_MAC));
    snap.Set("windowTranslucent", window_translucent_);
    snap.Set("leadingCaptionInset", insets_.first);
    snap.Set("trailingCaptionInset", insets_.second);
    // (an older bar reads none of these and keeps the insets above)
    snap.Set("winCaptionButtons", !!BUILDFLAG(IS_WIN));
    maximized_ = widget_->IsMaximized();
    snap.Set("maximized", maximized_);
    snap.Set("windowActive", active_);
    snap.Set("windowHeight", GetContentsView()->height());
    auto* manager =
        g_browser_process ? g_browser_process->profile_manager() : nullptr;
    auto* entry = manager
                      ? manager->GetProfileAttributesStorage()
                            .GetProfileAttributesWithPath(profile_->GetPath())
                      : nullptr;
    snap.Set("profileName",
             entry ? base::UTF16ToUTF8(entry->GetName()) : profile_id_);
    snap.Set("targetSpaceId", target_);
    snap.Set("menuCloseSeq", menu_close_seq_);
    snap.Set("urlEditOpenSeq", url_edit_open_seq_);
    snap.Set("canEditUrl", true);
    snap.Set("canGoBack", contents_->GetController().CanGoBack());
    snap.Set("canGoForward", contents_->GetController().CanGoForward());
    if (omnibox_seq_ > 0) {
      base::DictValue omni;
      omni.Set("seq", static_cast<int>(omnibox_seq_));
      omni.Set("query", omnibox_query_);
      omni.Set("matches", omnibox_matches_.Clone());
      snap.Set("omnibox", std::move(omni));
    }
    snap.Set("spaces", spaces_.Clone());
    if (auto json = base::WriteJson(snap)) {
      owner_->push_snapshot()(surface_, json->data(), json->size());
      Kick();
    }
  }

  void NavigationStateChanged(content::WebContents*,
                              content::InvalidateTypes) override {
    Push();
  }
  void LoadingStateChanged(content::WebContents*, bool) override { Push(); }

  void RunUnhandledKey(LittleZanUnhandledKey act) {
    if (!widget_ || widget_->IsClosed() || !widget_->IsActive()) {
      return;
    }
    switch (act) {
      case LittleZanUnhandledKey::kNone:
        return;
      case LittleZanUnhandledKey::kClose:
        AcceleratorPressed(ui::Accelerator(ui::VKEY_W, kCommand));
        return;
      case LittleZanUnhandledKey::kExitFullscreen:
        ExitTabFullscreenFromUser();
        return;
      case LittleZanUnhandledKey::kPromote:
        AcceleratorPressed(ui::Accelerator(ui::VKEY_O, kCommand));
        return;
      case LittleZanUnhandledKey::kCopyUrl:
        AcceleratorPressed(
            ui::Accelerator(ui::VKEY_C, kCommand | ui::EF_SHIFT_DOWN));
        return;
      case LittleZanUnhandledKey::kFocusUrl:
        AcceleratorPressed(ui::Accelerator(ui::VKEY_L, kCommand));
        return;
      case LittleZanUnhandledKey::kBack:
        AcceleratorPressed(ui::Accelerator(ui::VKEY_OEM_4, kCommand));
        return;
      case LittleZanUnhandledKey::kForward:
        AcceleratorPressed(ui::Accelerator(ui::VKEY_OEM_6, kCommand));
        return;
      case LittleZanUnhandledKey::kReload:
        AcceleratorPressed(ui::Accelerator(ui::VKEY_R, kCommand));
        return;
      case LittleZanUnhandledKey::kReloadBypassCache:
        AcceleratorPressed(
            ui::Accelerator(ui::VKEY_R, kCommand | ui::EF_SHIFT_DOWN));
        return;
      case LittleZanUnhandledKey::kZoomIn:
        AcceleratorPressed(ui::Accelerator(ui::VKEY_OEM_PLUS, kCommand));
        return;
      case LittleZanUnhandledKey::kZoomOut:
        AcceleratorPressed(ui::Accelerator(ui::VKEY_OEM_MINUS, kCommand));
        return;
      case LittleZanUnhandledKey::kZoomReset:
        AcceleratorPressed(ui::Accelerator(ui::VKEY_0, kCommand));
        return;
      case LittleZanUnhandledKey::kFind:
        AcceleratorPressed(ui::Accelerator(ui::VKEY_F, kCommand));
        return;
      case LittleZanUnhandledKey::kPrint:
        AcceleratorPressed(ui::Accelerator(ui::VKEY_P, kCommand));
        return;
      case LittleZanUnhandledKey::kSavePage:
        AcceleratorPressed(ui::Accelerator(ui::VKEY_S, kCommand));
        return;
      case LittleZanUnhandledKey::kDevTools:
        AcceleratorPressed(ui::Accelerator(
            ui::VKEY_I,
            kCommand | (BUILDFLAG(IS_MAC) ? ui::EF_ALT_DOWN
                                          : ui::EF_SHIFT_DOWN)));
        return;
      case LittleZanUnhandledKey::kDevToolsConsole:
        AcceleratorPressed(ui::Accelerator(
            ui::VKEY_J,
            kCommand | (BUILDFLAG(IS_MAC) ? ui::EF_ALT_DOWN
                                          : ui::EF_SHIFT_DOWN)));
        return;
    }
  }

  static int32_t UnhandledKey(void* ctx, uint32_t code, uint32_t mods) {
    auto* self = static_cast<LittleZan*>(ctx);
    if (!self || !self->widget_ || self->widget_->IsClosed() ||
        !self->widget_->IsActive()) {
      return 0;
    }
    const auto act = LittleZanUnhandledKeyFor(
        BUILDFLAG(IS_MAC), code, mods, self->OverlayOpen(),
        self->fullscreen_.IsTabFullscreen());
    if (act == LittleZanUnhandledKey::kNone) {
      return 0;
    }
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(&LittleZan::RunUnhandledKey, self->weak_.GetWeakPtr(),
                       act));
    return 1;
  }

  static void Invoke(void* ctx,
                     uint64_t request,
                     const char* method,
                     uint32_t length,
                     const char* params,
                     uint32_t size) {
    auto* self = static_cast<LittleZan*>(ctx);
    if (!method || self->surface_ <= 0) {
      return;
    }
    // Never detach the surface or mutate the tree from its own callback.
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(&LittleZan::Handle, self->weak_.GetWeakPtr(),
                       self->mount_gen_, self->surface_, request,
                       std::string(method, length),
                       params ? std::string(params, size) : "{}"));
  }

  void Handle(uint64_t mount_gen,
              int32_t sid,
              uint64_t request,
              std::string method,
              std::string json) {
    if (!contents_ || widget_->IsClosed() || !mounted_ || !owner_ ||
        mount_gen != mount_gen_ || sid != surface_) {
      return;
    }
    Kick();
    auto params = base::JSONReader::ReadDict(json, base::JSON_PARSE_RFC);
    if (method == "setFrameColor") {
      // (not an action of the person's: focus stays where it is)
      bool set = params && SetFrame(*params);
      ReplyIfCurrent(mount_gen, sid, request, set);
      return;
    }
    if (method == "copyUrl") {
      const bool keep_bar_focus =
          params && params->FindBool("keepBarFocus").value_or(false);
      CopyCurrentUrl(base::BindOnce(
          [](base::WeakPtr<LittleZan> self, uint64_t mg, int32_t s,
             uint64_t req, bool keep_focus, bool copied_ok) {
            if (!self) {
              return;
            }
            self->ReplyIfCurrent(mg, s, req, copied_ok);
            if (copied_ok && self->contents_ && self->widget_ &&
                !self->widget_->IsClosed() && self->widget_->IsActive() &&
                !self->OverlayOpen() && !keep_focus) {
              self->page_->RequestFocus();
              self->contents_->Focus();
            }
          },
          weak_.GetWeakPtr(), mount_gen, sid, request, keep_bar_focus));
      return;
    }
    bool ok = false;
    if (method == "openInSpace" && params &&
        params->FindString("spaceId")) {
      ok = Promote(Field(*params, "spaceId"));
    } else if (method == "setSpaceMenuOpen" && params &&
               params->FindBool("open")) {
      bool open = *params->FindBool("open");
      ok = ValidLittleZanMenu(open, params->FindInt("height").value_or(-1));
      if (ok) {
        menu_open_ = open;
        if (open) {
          url_edit_open_ = false;
          StopOmnibox();
        }
        Layout();
        if (open && widget_->IsActive()) {
          FocusInvarNativeViewPlatform(bar_, NativeBar());
        }
      }
    } else if (method == "setUrlEditOpen" && params &&
               params->FindBool("open")) {
      bool open = *params->FindBool("open");
      url_edit_open_ = open;
      if (open) {
        menu_open_ = false;
      } else {
        StopOmnibox();
      }
      Layout();
      if (open && widget_->IsActive()) {
        FocusInvarNativeViewPlatform(bar_, NativeBar());
      }
      ok = true;
    } else if (method == "omniboxQuery" && params) {
      const std::string query = Field(*params, "query");
      const int raw_seq = params->FindInt("seq").value_or(0);
      const uint64_t seq = raw_seq > 0 ? static_cast<uint64_t>(raw_seq) : 0;
      if (seq > 0 && seq >= omnibox_seq_ && profile_) {
        if (!omnibox_session_) {
          omnibox_session_ = std::make_unique<ZanOmniboxSession>(
              base::BindRepeating(&LittleZan::OnOmniboxResults,
                                  weak_.GetWeakPtr()));
        }
        omnibox_seq_ = seq;
        omnibox_query_ = query;
        // (its window is no Space's: the Profile's default engine)
        omnibox_matches_ = omnibox_session_->Query(
            profile_, profile_id_, /*space_engine=*/std::string(), seq, query,
            /*is_new_tab=*/false);
        Push();
        ok = true;
      }
      ReplyIfCurrent(mount_gen, sid, request, ok);
      return;
    } else if (method == "omniboxStop") {
      StopOmnibox();
      ReplyIfCurrent(mount_gen, sid, request, true);
      return;
    } else if (method == "navigate" && params && params->FindString("text")) {
      const GURL target = ResolveLittleZanNavUrl(Field(*params, "text"));
      if (target.is_valid() && AllowLittleZanNavigation(target.scheme())) {
        content::NavigationController::LoadURLParams nav(target);
        nav.transition_type = ui::PAGE_TRANSITION_TYPED;
        contents_->GetController().LoadURLWithParams(nav);
        url_edit_open_ = false;
        ++menu_close_seq_;
        StopOmnibox();
        Layout();
        Push();
        ok = true;
      }
    } else if (method == "goBack" || method == "goForward") {
      ok = GoHistory(method == "goBack" ? -1 : 1,
                     StandaloneHistorySource::kBarClick);
    } else if (method == "close") {
      ok = true;
    } else if (LittleZanWindowActFor(method, false) !=
               LittleZanWindowAct::kNone) {
      // (done once the bar has its reply, below)
      ok = true;
    }
    ReplyIfCurrent(mount_gen, sid, request, ok);
    // (maximized or restored, the bar is told by OnWidgetBoundsChanged, as it
    // is when the window is maximized another way: Win+Up, a double click)
    const auto act = LittleZanWindowActFor(method, widget_->IsMaximized());
    if (ok && act == LittleZanWindowAct::kMaximize) {
      widget_->Maximize();
    } else if (ok && act == LittleZanWindowAct::kRestore) {
      widget_->Restore();
    }
    if (ok && (method == "close" || method == "openInSpace")) {
      widget_->Close();
    } else if (ok && act == LittleZanWindowAct::kMinimize) {
      // (no focus asked of a window put away: the page keeps its own for when
      // it comes back)
      widget_->Minimize();
    } else if (ok && contents_ && widget_->IsActive() && !OverlayOpen() &&
               !(params && params->FindBool("keepBarFocus").value_or(false))) {
      page_->RequestFocus();
      contents_->Focus();
    }
  }

  bool Promote(
      std::string id,
      base::WeakPtr<BrowserWindowInterface>* out_target = nullptr) {
    if (!contents_ || widget_->IsClosed() || before_unload_ ||
        (!id.empty() && !HasSpace(id))) {
      return false;
    }
    if (fullscreen_.IsTabFullscreen()) {
      ExitTabFullscreenFromUser();
      if (!contents_ || widget_->IsClosed()) {
        return false;
      }
    }
    GetJavaScriptDialogManager(contents_.get())
        ->CancelDialogs(contents_.get(), /*reset_state=*/true);
    if (!contents_ || widget_->IsClosed()) {
      return false;
    }
    base::WeakPtr<BrowserWindowInterface> window;
    auto* target = ZanInvarSidebar::PrepareLittleZanTarget(
        profile_, id.empty() ? target_ : id, &window);
    if (!target || !contents_ || !window) {
      return false;
    }
    auto weak_target = target->GetWeakPtr();
    page_->SetWebContents(nullptr);
    if (!weak_target || !window || !contents_) {
      if (contents_) {
        page_->SetWebContents(contents_.get());
      }
      return false;
    }
    auto promoted = contents_->GetWeakPtr();
    ResetDownloadFeedback();
    zoom_observation_.Reset();
    standalone_host_.DetachForPromoteOrDestroy(/*for_promote=*/true);
    contents_->SetDelegate(nullptr);
#if BUILDFLAG(IS_MAC)
    ReleaseLittleZanFront(widget_.get());
#endif
    weak_target->GetTabStripModel()->AppendWebContents(std::move(contents_),
                                                       true);
    if (window && window->GetWindow() && window->GetWindow()->IsMinimized()) {
      window->GetWindow()->Restore();
    }
    if (window && window->GetWindow()) {
      window->GetWindow()->Show();
      if (window) {
        window->GetWindow()->Activate();
      }
    }
    if (promoted) {
      if (auto* permissions =
              permissions::PermissionRequestManager::FromWebContents(
                  promoted.get())) {
        permissions->UpdateAnchor();
      }
    }
    if (out_target) {
      *out_target = weak_target;
    }
    return true;
  }

  // One step back (-1) or forward (1) in the page's history; false at its end.
  bool GoHistory(int step, StandaloneHistorySource source) {
    standalone_host_.LogHistoryRequest(source, step);
    if (!contents_ || widget_->IsClosed() || before_unload_) {
      return false;
    }
    auto& history = contents_->GetController();
    if (step < 0 ? !history.CanGoBack() : !history.CanGoForward()) {
      return false;
    }
    if (OverlayOpen()) {
      menu_open_ = url_edit_open_ = false;
      ++menu_close_seq_;
      StopOmnibox();
      Layout();
    }
    if (step < 0) {
      history.GoBack();
    } else {
      history.GoForward();
    }
    Push();
    return true;
  }

  bool ReloadPage(bool bypass_cache) {
    if (!contents_ || widget_->IsClosed() || before_unload_) {
      return false;
    }
    if (OverlayOpen()) {
      menu_open_ = url_edit_open_ = false;
      ++menu_close_seq_;
      StopOmnibox();
      Layout();
    }
    contents_->GetController().Reload(
        bypass_cache ? content::ReloadType::BYPASSING_CACHE
                     : content::ReloadType::NORMAL,
        /*check_for_repost=*/true);
    Push();
    return true;
  }

  void ShowToast(const std::string& message, bool notice = false) {
    if (!widget_ || widget_->IsClosed() || message.empty()) {
      return;
    }
    if (!toast_) {
      toast_ = std::make_unique<ZanToastWidget>();
    }
    toast_->Show(widget_.get(), message, frame_.solid_argb,
                 LittleZanToastTopInsetDip(fullscreen_.IsTabFullscreen()),
                 /*action_kind=*/std::string(),
                 /*action_tab_id=*/std::nullopt,
                 /*on_action=*/base::OnceClosure(), notice);
  }

  void ResetDownloadFeedback() {
    if (download_observer_) {
      download_observer_->Reset();
      download_observer_.reset();
    }
    if (download_flight_) {
      download_flight_->End();
      download_flight_.reset();
    }
    if (download_dock_) {
      download_dock_->End();
      download_dock_.reset();
    }
  }

  bool OwnsDownloadItem(download::DownloadItem* item) const {
    return ShouldLittleZanObserveDownloadItem(
        item != nullptr, contents_ != nullptr,
        item && contents_ &&
            content::DownloadItemUtils::GetWebContents(item) ==
                contents_.get());
  }

  LittleZanDownloadFeedbackInput BuildDownloadFeedbackInput() const {
    return {
        .has_contents = contents_ != nullptr,
        .widget_alive = widget_ != nullptr,
        .widget_closed = !widget_ || widget_->IsClosed(),
        .widget_minimized = widget_ && widget_->IsMinimized(),
        .widget_active = widget_ && widget_->IsActive(),
        .before_unload = before_unload_,
        .discard = discard_,
        .shrinking = shrinking_,
        .pending_auto_close_for_download =
            standalone_host_.IsPendingAutoCloseForDownload(),
    };
  }

  void HandoffDownloadToastToMainWindow(const std::string& message, bool held) {
    if (!profile_ || message.empty()) {
      return;
    }
    base::WeakPtr<BrowserWindowInterface> host_weak;
    GlobalBrowserCollection::GetInstance()->ForEach(
        [&](BrowserWindowInterface* browser) {
          ui::BaseWindow* bw = browser ? browser->GetWindow() : nullptr;
          ZanInvarSidebar* sidebar =
              browser ? ZanInvarSidebar::ForMenuBar(browser) : nullptr;
          if (!CanHandoffLittleZanToastToBrowser({
                  .browser_alive = browser != nullptr,
                  .is_normal_type =
                      browser &&
                      browser->GetType() == BrowserWindowInterface::TYPE_NORMAL,
                  .is_delete_scheduled =
                      browser && browser->IsDeleteScheduled(),
                  .profile_matches =
                      browser && browser->GetProfile() == profile_,
                  .window_visible_not_minimized =
                      bw && bw->IsVisible() && !bw->IsMinimized(),
                  .has_invar_sidebar = sidebar != nullptr,
                  .sidebar_active_browser_matches =
                      sidebar && sidebar->GetActiveBrowser() == browser,
              })) {
            return true;
          }
          host_weak = browser->GetWeakPtr();
          return false;
        },
        BrowserCollection::Order::kActivation);
    if (!host_weak) {
      return;
    }
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(
            [](base::WeakPtr<BrowserWindowInterface> host, std::string msg,
               bool is_held) {
              if (!host) {
                return;
              }
              ui::BaseWindow* bw = host->GetWindow();
              ZanInvarSidebar* sidebar = ZanInvarSidebar::ForMenuBar(host.get());
              if (!CanHandoffLittleZanToastToBrowser({
                      .browser_alive = true,
                      .is_normal_type = host->GetType() ==
                                        BrowserWindowInterface::TYPE_NORMAL,
                      .is_delete_scheduled = host->IsDeleteScheduled(),
                      .profile_matches = true,
                      .window_visible_not_minimized =
                          bw && bw->IsVisible() && !bw->IsMinimized(),
                      .has_invar_sidebar = sidebar != nullptr,
                      .sidebar_active_browser_matches =
                          sidebar && sidebar->GetActiveBrowser() == host.get(),
                  })) {
                return;
              }
              sidebar->ShowHandoffDownloadToast(msg, is_held);
            },
            host_weak, message, held));
  }

  void OnDownloadToast(const std::string& message, bool held) {
    if (message.empty()) {
      return;
    }
    switch (ResolveLittleZanDownloadFeedback(BuildDownloadFeedbackInput())) {
      case LittleZanDownloadFeedbackAction::kSuppress:
        return;
      case LittleZanDownloadFeedbackAction::kHandoffToMainWindow:
        HandoffDownloadToastToMainWindow(message, held);
        return;
      case LittleZanDownloadFeedbackAction::kShowInLittleZan:
        ShowToast(message, /*notice=*/held);
        return;
    }
  }

  void OnDownloadStarted() {
    const LittleZanDownloadStartPlan start_plan = ResolveLittleZanDownloadStart(
        BuildDownloadFeedbackInput(), ZanDownloadFlightWidget::IsAvailable(),
        gfx::Animation::PrefersReducedMotion(), base::i18n::IsRTL());
    if (!start_plan.show_dock) {
      return;
    }
    const ToastColors colors = ComputeToastColors(frame_.solid_argb);
    const uint32_t fill = ArgbToRgba(colors.fill_argb);
    const uint32_t ink = ArgbToRgba(colors.ink_argb);
    const auto rect = [](const gfx::Rect& r) {
      return FlightRect{static_cast<double>(r.x()), static_cast<double>(r.y()),
                        static_cast<double>(r.width()),
                        static_cast<double>(r.height())};
    };
    const FlightRect client = rect(widget_->GetClientAreaBoundsInScreen());
    const FlightRect popup = DownloadDockPopup(client, start_plan.dock_at_right);
    const FlightRect target = DownloadDockTile(client, start_plan.dock_at_right);
    if (!download_dock_ || download_dock_->parent() != widget_.get()) {
      download_dock_ = std::make_unique<ZanDownloadFlightWidget>(
          widget_.get(),
          base::BindRepeating(&LittleZan::OpenDownloadsInMainWindow,
                              weak_.GetWeakPtr()));
    }
    download_dock_->Dock(
        gfx::Rect(static_cast<int>(popup.x), static_cast<int>(popup.y),
                  static_cast<int>(popup.w), static_cast<int>(popup.h)),
        start_plan.dock_at_right, fill, ink);
    if (!start_plan.run_flight) {
      return;
    }
    const FlightRect window = rect(widget_->GetWindowBoundsInScreen());
    gfx::Rect page_screen = contents_->GetContainerBounds();
    if (page_screen.IsEmpty() && page_) {
      page_screen = page_->GetBoundsInScreen();
    }
    std::optional<FlightPoint> press;
    int64_t press_age_ms = 0;
    if (const auto last = GetLastPagePress(profile_)) {
      press = FlightPoint{last->screen.x(), last->screen.y()};
      press_age_ms = (base::TimeTicks::Now() - last->time).InMilliseconds();
    }
    const auto plan = PlanDownloadFlight(
        DownloadFlightOrigin(press, press_age_ms, window, rect(page_screen)),
        target, window);
    if (!plan) {
      return;
    }
    if (!download_flight_ || download_flight_->parent() != widget_.get()) {
      download_flight_ =
          std::make_unique<ZanDownloadFlightWidget>(widget_.get());
    }
    download_flight_->Fly(*plan, ink, fill);
  }

  void OpenDownloadsInMainWindow() {
    if (!profile_ || !widget_ || widget_->IsClosed()) {
      return;
    }
    auto self = weak_.GetWeakPtr();
    base::WeakPtr<BrowserWindowInterface> window;
    BrowserWindowInterface* target = ZanInvarSidebar::PrepareLittleZanTarget(
        profile_, std::string(), &window);
    if (!self || !profile_) {
      return;
    }
    base::WeakPtr<BrowserWindowInterface> target_weak =
        target ? target->GetWeakPtr() : nullptr;
    ZanInvarSidebar* sidebar =
        window ? ZanInvarSidebar::ForMenuBar(window.get()) : nullptr;
    const LittleZanDockClickAction action = ResolveLittleZanDockClickAction(
        target_weak != nullptr, window && window->GetWindow() != nullptr,
        sidebar != nullptr);
    if (action == LittleZanDockClickAction::kNone) {
      return;
    }
    if (PrefService* prefs = profile_->GetPrefs()) {
      prefs->SetString(kLibrarySectionPref, "downloads");
    }
#if BUILDFLAG(IS_MAC)
    if (widget_ && !widget_->IsClosed()) {
      ReleaseLittleZanFront(widget_.get());
    }
#endif
    if (!self || !window || !window->GetWindow()) {
      return;
    }
    if (window->GetWindow()->IsMinimized()) {
      window->GetWindow()->Restore();
      if (!self || !window || !window->GetWindow()) {
        return;
      }
    }
    window->GetWindow()->Show();
    if (!self || !window || !window->GetWindow()) {
      return;
    }
    window->GetWindow()->Activate();
    if (!self || !window || !window->GetWindow() || !target_weak ||
        !target_weak->GetWindow()) {
      return;
    }
    if (action == LittleZanDockClickAction::kOpenSidebarDownloads) {
      if (auto* live_sidebar = ZanInvarSidebar::ForMenuBar(window.get());
          live_sidebar &&
          live_sidebar->GetActiveBrowser() == target_weak.get()) {
        live_sidebar->PushHostUiAction("library:downloads");
      }
      return;
    }
    NavigateParams nav_params(target_weak.get(),
                              GURL(chrome::kChromeUIDownloadsURL),
                              ui::PAGE_TRANSITION_AUTO_TOPLEVEL);
    nav_params.disposition = WindowOpenDisposition::kSingletonTab;
    nav_params.window_action = NavigateParams::WindowAction::kShowWindow;
    ::Navigate(&nav_params);
  }

  void CopyCurrentUrl(base::OnceCallback<void(bool)> done) {
    auto finish = [&done](bool ok) {
      if (done) {
        std::move(done).Run(ok);
      }
    };
    if (!contents_ || !widget_ || widget_->IsClosed() || before_unload_) {
      finish(false);
      return;
    }
#if !BUILDFLAG(IS_ANDROID) && !BUILDFLAG(IS_CHROMEOS)
    const PrefService* prefs = profile_ ? profile_->GetPrefs() : nullptr;
    if (!prefs || !prefs->GetBoolean(prefs::kDesktopSharingHubEnabled)) {
      finish(false);
      return;
    }
#endif
    const GURL& visible = contents_->GetVisibleURL();
    const GURL& committed = contents_->GetLastCommittedURL();
    const std::string_view resolved = ResolveStandaloneCopyUrl(
        /*sharing_hub_enabled=*/true, visible.spec(), visible.is_valid(),
        committed.spec(), committed.is_valid());
    if (resolved.empty()) {
      finish(false);
      return;
    }
    ui::Clipboard* clipboard = ui::Clipboard::GetForCurrentThread();
    if (!clipboard) {
      finish(false);
      return;
    }
    const std::string expected_utf8 = StripTrackingParams(resolved);
    const std::u16string expected = base::UTF8ToUTF16(expected_utf8);
    const ui::ClipboardSequenceNumberToken before =
        clipboard->GetSequenceNumber(ui::ClipboardBuffer::kCopyPaste);
    {
      ui::ScopedClipboardWriter writer(ui::ClipboardBuffer::kCopyPaste);
      writer.WriteText(expected);
    }
    const bool seq_changed =
        clipboard->GetSequenceNumber(ui::ClipboardBuffer::kCopyPaste) != before;
    if (!seq_changed) {
      finish(false);
      return;
    }
    clipboard->ReadText(
        ui::ClipboardBuffer::kCopyPaste, std::nullopt,
        base::BindOnce(&LittleZan::OnCopyCurrentUrlVerified, weak_.GetWeakPtr(),
                       seq_changed, expected_utf8, std::move(done)));
  }

  void OnCopyCurrentUrlVerified(bool seq_changed,
                                std::string expected_utf8,
                                base::OnceCallback<void(bool)> done,
                                std::u16string actual) {
    const std::string actual_utf8 = base::UTF16ToUTF8(actual);
    const bool ok =
        contents_ && widget_ && !widget_->IsClosed() && !before_unload_ &&
        ShouldShowVerifiedCopyUrlToast(seq_changed, expected_utf8, actual_utf8);
    if (ok) {
      ShowToast(std::string(kZanCopyUrlToastMessage));
    }
    if (done) {
      std::move(done).Run(ok);
    }
  }

  void OpenUrlEditFromShortcut() {
    if (!contents_ || !widget_ || widget_->IsClosed() || before_unload_ ||
        !mounted_ || !StandaloneCanOpenUrlEdit(fullscreen_.IsTabFullscreen())) {
      return;
    }
    ++url_edit_open_seq_;
    Push();
    if (widget_->IsActive()) {
      FocusInvarNativeViewPlatform(bar_, NativeBar());
    }
  }

  void ZoomPage(content::PageZoom zoom) {
    if (!contents_ || !widget_ || widget_->IsClosed() || before_unload_) {
      return;
    }
    zoom::PageZoom::Zoom(contents_.get(), zoom);
  }

  void SavePage() {
    if (!contents_ || !widget_ || widget_->IsClosed() || before_unload_) {
      return;
    }
    contents_->OnSavePage();
  }

  void OpenDevTools(bool show_console) {
    if (!contents_ || !widget_ || widget_->IsClosed() || before_unload_) {
      return;
    }
    if (show_console) {
      DevToolsWindow::OpenDevToolsWindow(
          contents_.get(), DevToolsToggleAction::ShowConsolePanel(),
          DevToolsOpenedByAction::kMainMenuOrMainShortcut);
    } else {
      DevToolsWindow::OpenDevToolsWindow(
          contents_.get(), DevToolsOpenedByAction::kMainMenuOrMainShortcut);
    }
  }

  void PromoteAndRunCommand(int command_id) {
    if (!contents_ || !widget_ || widget_->IsClosed() || before_unload_) {
      return;
    }
    base::WeakPtr<BrowserWindowInterface> target;
    if (!Promote(target_, &target)) {
      return;
    }
    widget_->Close();
    if (target && !target->IsDeleteScheduled()) {
      chrome::ExecuteCommand(target.get(), command_id);
    }
  }

  void OnZoomControllerDestroyed(zoom::ZoomController* /*source*/) override {
    zoom_observation_.Reset();
  }

  void OnZoomChanged(
      const zoom::ZoomController::ZoomChangedEventData& data) override {
    if (!contents_ || data.web_contents != contents_.get() || !widget_ ||
        widget_->IsClosed() || before_unload_) {
      return;
    }
    const GURL& visible = contents_->GetVisibleURL();
    const GURL& url =
        !visible.is_valid() ? contents_->GetLastCommittedURL() : visible;
    const int old_percent = static_cast<int>(
        std::lround(blink::ZoomLevelToZoomFactor(data.old_zoom_level) * 100.0));
    const int new_percent = static_cast<int>(
        std::lround(blink::ZoomLevelToZoomFactor(data.new_zoom_level) * 100.0));
    ZoomToastInput input;
    input.is_active_tab = true;
    input.is_active_host_window = widget_->IsActive();
    input.is_empty_placeholder = false;
    input.is_blank_or_internal_ntp = !url.is_valid() || url.IsAboutBlank() ||
                                     IsAboutBlankSpec(url.spec()) ||
                                     IsInternalNewTabUrlSpec(url.spec());
    input.is_pdf_document = IsPdfMimeType(contents_->GetContentsMimeType());
    input.has_persistent_zoom_indicator = false;
    input.sidebar_collapsed = false;
    input.can_show_bubble = data.can_show_bubble;
    input.old_zoom_percent = old_percent;
    input.new_zoom_percent = new_percent;
    if (ShouldShowZoomToast(input)) {
      ShowToast(FormatZoomToast(new_percent));
    }
  }

  void ContentsZoomChange(bool zoom_in) override {
    ZoomPage(zoom_in ? content::PAGE_ZOOM_IN : content::PAGE_ZOOM_OUT);
  }

  bool CanHandleAccelerators() const override { return contents_ != nullptr; }

  bool AcceleratorPressed(const ui::Accelerator& key) override {
    const bool command = (key.modifiers() & kCommand) != 0;
    const bool shift = key.IsShiftDown();
    const bool alt = key.IsAltDown();
    const int other_mask =
        BUILDFLAG(IS_MAC) ? ui::EF_CONTROL_DOWN : ui::EF_COMMAND_DOWN;
    const bool other_mod = (key.modifiers() & other_mask) != 0;
    if (key.key_code() == ui::VKEY_ESCAPE && !command && !shift && !alt &&
        !other_mod) {
      if (!key.IsRepeat() && contents_) {
        widget_->Close();
      }
      return true;
    }
    const StandaloneShortcutAction act = ResolveStandaloneShortcut(
        key.key_code(), command, shift, alt, other_mod, BUILDFLAG(IS_MAC),
        /*allow_focus_url=*/true);
    if (act == StandaloneShortcutAction::kNone) {
      return false;
    }
    if (key.IsRepeat()) {
      return true;
    }
    switch (act) {
      case StandaloneShortcutAction::kNone:
        return false;
      case StandaloneShortcutAction::kClose:
        if (contents_) {
          widget_->Close();
        }
        return true;
      case StandaloneShortcutAction::kPromote:
        if (contents_ && Promote(target_)) {
          widget_->Close();
        }
        return true;
      case StandaloneShortcutAction::kCopyUrl:
        CopyCurrentUrl(base::NullCallback());
        return true;
      case StandaloneShortcutAction::kFocusUrl:
        OpenUrlEditFromShortcut();
        return true;
      case StandaloneShortcutAction::kBack:
        GoHistory(-1, StandaloneHistorySource::kShortcut);
        return true;
      case StandaloneShortcutAction::kForward:
        GoHistory(1, StandaloneHistorySource::kShortcut);
        return true;
      case StandaloneShortcutAction::kReload:
        ReloadPage(false);
        return true;
      case StandaloneShortcutAction::kReloadBypassCache:
        ReloadPage(true);
        return true;
      case StandaloneShortcutAction::kZoomIn:
        ZoomPage(content::PAGE_ZOOM_IN);
        return true;
      case StandaloneShortcutAction::kZoomOut:
        ZoomPage(content::PAGE_ZOOM_OUT);
        return true;
      case StandaloneShortcutAction::kZoomReset:
        ZoomPage(content::PAGE_ZOOM_RESET);
        return true;
      case StandaloneShortcutAction::kFind:
        PromoteAndRunCommand(IDC_FIND);
        return true;
      case StandaloneShortcutAction::kPrint:
        PromoteAndRunCommand(IDC_PRINT);
        return true;
      case StandaloneShortcutAction::kSavePage:
        SavePage();
        return true;
      case StandaloneShortcutAction::kDevTools:
        OpenDevTools(/*show_console=*/false);
        return true;
      case StandaloneShortcutAction::kDevToolsConsole:
        OpenDevTools(/*show_console=*/true);
        return true;
    }
  }

  content::KeyboardEventProcessingResult PreHandleKeyboardEvent(
      content::WebContents*,
      const input::NativeWebKeyboardEvent& event) override {
    using Result = content::KeyboardEventProcessingResult;
    if (event.GetType() == blink::WebInputEvent::Type::kRawKeyDown) {
      auto key = ui::GetAcceleratorFromNativeWebKeyboardEvent(event);
      if (key.key_code() == ui::VKEY_ESCAPE) {
        if (key.modifiers() != ui::EF_NONE) {
          return Result::NOT_HANDLED;
        }
        switch (LittleZanEscapeActionFor(OverlayOpen(),
                                         fullscreen_.IsTabFullscreen())) {
          case LittleZanEscapeAction::kCloseOverlay:
            ++menu_close_seq_;
            Push();
            return Result::HANDLED;
          case LittleZanEscapeAction::kExitTabFullscreen:
            ExitTabFullscreenFromUser();
            return Result::HANDLED;
          case LittleZanEscapeAction::kCloseWindow:
          case LittleZanEscapeAction::kNone:
            return Result::NOT_HANDLED;
        }
      }
      auto* focus = widget_->GetFocusManager();
      if (focus && focus->HasPriorityHandler(key) &&
          focus->ProcessAccelerator(key)) {
        return Result::HANDLED;
      }
    }
    return Result::NOT_HANDLED;
  }

  bool HandleKeyboardEvent(
      content::WebContents*,
      const input::NativeWebKeyboardEvent& event) override {
    if (!widget_) {
      return false;
    }
    if (event.GetType() == blink::WebInputEvent::Type::kRawKeyDown) {
      auto key = ui::GetAcceleratorFromNativeWebKeyboardEvent(event);
      if (key.key_code() == ui::VKEY_ESCAPE &&
          key.modifiers() == ui::EF_NONE) {
        switch (LittleZanEscapeActionFor(OverlayOpen(),
                                         fullscreen_.IsTabFullscreen())) {
          case LittleZanEscapeAction::kCloseOverlay:
          case LittleZanEscapeAction::kNone:
            break;
          case LittleZanEscapeAction::kExitTabFullscreen:
            ExitTabFullscreenFromUser();
            return true;
          case LittleZanEscapeAction::kCloseWindow:
            if (AcceleratorPressed(key)) {
              return true;
            }
            break;
        }
      }
    }
    return unhandled_keyboard_event_handler_.HandleKeyboardEvent(
        event, widget_->GetFocusManager());
  }

  content::WebContents* OpenURLFromTab(
      content::WebContents* source,
      const content::OpenURLParams& params,
      base::OnceCallback<void(content::NavigationHandle&)> callback) override {
    if (source != contents_.get() || before_unload_) {
      return nullptr;
    }
    if (ZanStandaloneWebContentsHost::MaybeLaunchExternalProtocol(
            source, params.url, params.transition, params.user_gesture,
            params.initiator_origin, content::WeakDocumentPtr())) {
      return nullptr;
    }
    const LittleZanOpenAction action = ResolveLittleZanOpenUrl(
        params.url.scheme(), TargetOf(params.disposition), params.user_gesture);
    if (action == LittleZanOpenAction::kDeny) {
      return nullptr;
    }
    if (action == LittleZanOpenAction::kOpenPopup) {
      if (!profile_ || !widget_ || widget_->IsClosed()) {
        return nullptr;
      }
#if BUILDFLAG(IS_MAC)
      ReleaseLittleZanFront(widget_.get());
#endif
      NavigateParams nav_params(profile_, params.url, params.transition);
      nav_params.FillNavigateParamsFromOpenURLParams(params);
      nav_params.initiating_profile = profile_;
      nav_params.source_contents = source;
      nav_params.disposition = WindowOpenDisposition::kNewPopup;
      nav_params.window_action = NavigateParams::WindowAction::kShowWindow;
      nav_params.should_trigger_session_restore = false;
      base::WeakPtr<content::NavigationHandle> navigation =
          ::Navigate(&nav_params);
      base::WeakPtr<content::WebContents> opened =
          nav_params.navigated_or_inserted_contents
              ? nav_params.navigated_or_inserted_contents->GetWeakPtr()
              : nullptr;
      if (navigation && callback) {
        std::move(callback).Run(*navigation);
      }
      return opened.get();
    }
    auto navigation = source->GetController().LoadURLWithParams(
        content::NavigationController::LoadURLParams(params));
    if (navigation && callback) {
      std::move(callback).Run(*navigation);
    }
    return source;
  }

  // Ordinary target=_blank links load in-place; popups, opener-retaining
  // windows (e.g. OAuth / Google Sign-In), and cross-window POST forms open in
  // a real Chromium popup window so `new_contents` and `window.opener` survive.
  content::WebContents* AddNewContents(
      content::WebContents* source,
      std::unique_ptr<content::WebContents> new_contents,
      const GURL& target_url,
      WindowOpenDisposition disposition,
      const blink::mojom::WindowFeatures& window_features,
      bool user_gesture,
      bool* was_blocked) override {
    if (was_blocked) {
      *was_blocked = true;
    }
    if (source != contents_.get() || !new_contents || !profile_ || !widget_ ||
        widget_->IsClosed() || before_unload_) {
      return nullptr;
    }
    if (ZanStandaloneWebContentsHost::MaybeLaunchExternalProtocol(
            source, target_url, ui::PAGE_TRANSITION_LINK, user_gesture,
            std::nullopt, content::WeakDocumentPtr())) {
      return nullptr;
    }
    const CreatedWindowInfo* created_info =
        GetCreatedWindowInfo(new_contents.get());
    const bool has_opener = new_contents->HasOpener();
    const bool has_popup_features =
        window_features.is_popup || window_features.has_x ||
        window_features.has_y || window_features.has_width ||
        window_features.has_height;
    const bool has_post_data = created_info && created_info->has_post_data;
    const LittleZanOpenAction action = ResolveLittleZanAddNewContents({
        .scheme = target_url.scheme(),
        .is_empty_or_about_blank =
            target_url.is_empty() || target_url.IsAboutBlank(),
        .target = TargetOf(disposition),
        .user_gesture = user_gesture,
        .has_opener = has_opener,
        .has_popup_features = has_popup_features,
        .has_post_data = has_post_data,
    });
    if (action == LittleZanOpenAction::kDeny) {
      return nullptr;
    }
    if (action == LittleZanOpenAction::kOpenPopup) {
#if BUILDFLAG(IS_MAC)
      ReleaseLittleZanFront(widget_.get());
#endif
      base::WeakPtr<content::WebContents> weak_new =
          new_contents->GetWeakPtr();
      NavigateParams nav_params(profile_, target_url, ui::PAGE_TRANSITION_LINK);
      nav_params.contents_to_insert = std::move(new_contents);
      nav_params.source_contents = source;
      nav_params.disposition = WindowOpenDisposition::kNewPopup;
      nav_params.window_features = window_features;
      nav_params.window_action = NavigateParams::WindowAction::kShowWindow;
      nav_params.user_gesture = true;
      nav_params.original_user_gesture = user_gesture;
      nav_params.opened_by_another_window = true;
      nav_params.should_trigger_session_restore = false;
      ::Navigate(&nav_params);
      content::WebContents* inserted =
          weak_new ? nav_params.navigated_or_inserted_contents.get() : nullptr;
      if (inserted && was_blocked) {
        *was_blocked = false;
      }
      return inserted;
    }
    // As the link itself would navigate: from the page, not typed by a person
    // (SameSite cookies, Sec-Fetch-Site), and with no referrer.
    auto* frame = source->GetPrimaryMainFrame();
    if (!frame) {
      return nullptr;
    }
    content::NavigationController::LoadURLParams load(target_url);
    load.transition_type = ui::PAGE_TRANSITION_LINK;
    load.is_renderer_initiated = true;
    load.has_user_gesture = true;
    load.initiator_origin = frame->GetLastCommittedOrigin();
    load.source_site_instance = frame->GetSiteInstance();
    source->GetController().LoadURLWithParams(load);
    return nullptr;
  }

  static LittleZanTarget TargetOf(WindowOpenDisposition disposition) {
    switch (disposition) {
      case WindowOpenDisposition::kCurrentTab:
        return LittleZanTarget::kCurrent;
      case WindowOpenDisposition::kNewForegroundTab:
      case WindowOpenDisposition::kNewBackgroundTab:
      case WindowOpenDisposition::kNewWindow:
        return LittleZanTarget::kNewTabOrWindow;
      case WindowOpenDisposition::kNewPopup:
        return LittleZanTarget::kPopup;
      default:
        return LittleZanTarget::kOther;
    }
  }

  ScopedKeepAlive keep_alive_{KeepAliveOrigin::PANEL,
                              KeepAliveRestartOption::DISABLED};
  std::unique_ptr<ScopedProfileKeepAlive> keep_profile_;
  raw_ptr<Profile> profile_;
  const std::string profile_id_;
  std::unique_ptr<content::WebContents> contents_;
  ZanStandaloneWebContentsHost standalone_host_;
  std::unique_ptr<views::Widget> widget_;
  raw_ptr<views::WebView> page_ = nullptr;
  raw_ptr<views::NativeViewHost> bar_ = nullptr;
  raw_ptr<views::View> backing_ = nullptr;
#if BUILDFLAG(IS_WIN)
  raw_ptr<LittleZanFrame> win_frame_ = nullptr;
#endif
  FrameThemeSpec frame_ = LastFrame();
  LittleZanFullscreenState fullscreen_;
  bool in_fullscreen_sync_ = false;
  bool window_translucent_ = false;
  // Surface IDs are unique only within the loader that attached the bar.
  raw_ptr<ZanInvarLoader> owner_ = nullptr;
  int32_t surface_ = -1;
  uint64_t mount_gen_ = 0;
  bool mounted_ = false;
  bool before_unload_ = false;
  bool discard_ = false;
  bool unloaded_ = false;
  bool shrinking_ = false;
  bool shrunk_ = false;
  std::pair<int, int> insets_;
  int height_ = 0;
  // What the bar was last told of the window (Push).
  bool maximized_ = false;
  bool active_ = true;
  bool menu_open_ = false;
  bool url_edit_open_ = false;
  int menu_close_seq_ = 0;
  int url_edit_open_seq_ = 0;
  std::unique_ptr<ZanToastWidget> toast_;
  std::unique_ptr<ZanDownloadFlightWidget> download_flight_;
  std::unique_ptr<ZanDownloadFlightWidget> download_dock_;
  std::unique_ptr<ZanDownloadObserver> download_observer_;
  std::unique_ptr<ZanOmniboxSession> omnibox_session_;
  uint64_t omnibox_seq_ = 0;
  std::string omnibox_query_;
  base::ListValue omnibox_matches_;
  std::string target_;
  base::ListValue spaces_;
  base::CallbackListSubscription changes_;
  base::CallbackListSubscription closing_;
#if BUILDFLAG(IS_WIN)
  base::CallbackListSubscription remote_fallback_sub_;
#endif
  views::UnhandledKeyboardEventHandler unhandled_keyboard_event_handler_;
  base::ScopedObservation<zoom::ZoomController, zoom::ZoomObserver>
      zoom_observation_{this};
  base::WeakPtrFactory<LittleZan> weak_{this};
};

}  // namespace

std::optional<LittleZanBubbleAnchorSnapshot> LittleZanBubbleAnchorForContents(
    const content::WebContents* web_contents) {
  if (!web_contents) {
    return std::nullopt;
  }
  for (LittleZan* win : LiveLittleZanWindows()) {
    if (auto info = win->BubbleAnchorForContents(web_contents)) {
      return info;
    }
  }
  return std::nullopt;
}

bool CanOpenLittleZan(Profile* profile, const GURL& url) {
  return profile && profile->IsRegularProfile() && url.is_valid() &&
         AllowLittleZan(url.scheme(), LittleZanSource::kMenu, false) &&
         IsInvarUiEnabled() && !browser_shutdown::HasShutdownStarted() &&
         !browser_shutdown::IsTryingToQuit() &&
         !KeepAliveRegistry::GetInstance()->IsShuttingDown() &&
         !IsProfileDeletionInFlight(profile) &&
         GetBrowserWindowCreationStatusForProfile(*profile) ==
             BrowserWindowInterface::CreationStatus::kOk &&
         BarAvailable();
}

namespace {

bool Open(Profile* profile,
          const GURL& url,
          const content::Referrer& referrer,
          const std::optional<url::Origin>& initiator_origin,
          bool from_outside) {
  if (!CanOpenLittleZan(profile, url)) {
    return false;
  }
  auto keep = ScopedProfileKeepAlive::TryAcquire(
      profile, ProfileKeepAliveOrigin::kBrowserWindow);
  if (!keep) {
    return false;
  }
#if BUILDFLAG(IS_MAC)
  if (from_outside) {
    PrepareLittleZanExternalOpen();
  }
#endif
  auto window = std::make_unique<LittleZan>(profile, std::move(keep));
  if (!window->Init()) {
    return false;
  }
  // Once initialized, OnWidgetDestroying schedules destruction of the owner.
  window.release()->Show(url, referrer, initiator_origin, from_outside);
  return true;
}

}  // namespace

bool OpenLittleZan(Profile* profile,
                   const GURL& url,
                   const content::Referrer& referrer,
                   const std::optional<url::Origin>& initiator_origin) {
  return Open(profile, url, referrer, initiator_origin,
              /*from_outside=*/false);
}

bool RouteLittleZanExternalLinks(Profile* profile,
                                 StartupTabs& tabs,
                                 const base::CommandLine& command) {
  if (!profile || !profile->IsRegularProfile() ||
      !profile->GetPrefs()->GetBoolean(kLittleZanExternalLinks)) {
    return false;
  }
  // Use Chromium's parsed tabs as authority. Only explicit web arguments are
  // eligible on Windows, never a search term or a file fixed up into a URL.
  std::vector<GURL> direct;
  for (auto flag :
       {switches::kKioskMode, switches::kOpenInNewWindow, switches::kSameTab,
        switches::kOpenInBackground, switches::kNoStartupWindow,
        switches::kSilentLaunch, switches::kApp, switches::kAppId,
        switches::kTestType, switches::kEnableAutomation,
        switches::kRemoteDebuggingPort, switches::kRemoteDebuggingPipe}) {
    if (command.HasSwitch(flag)) {
      return false;
    }
  }
  if (BUILDFLAG(IS_WIN)) {
    for (const auto& arg : command.GetArgs()) {
      GURL url(base::FilePath(arg).AsUTF8Unsafe());
      if (url.is_valid() && url.SchemeIsHTTPOrHTTPS()) {
        direct.push_back(std::move(url));
      }
    }
  }
  return std::erase_if(tabs, [&](const StartupTab& tab) {
           auto it = std::ranges::find(direct, tab.url);
           bool indirect = tab.is_untrusted_launch ||
                           (BUILDFLAG(IS_WIN) && it == direct.end());
           if (!AllowLittleZan(tab.url.scheme(),
                               indirect ? LittleZanSource::kIndirect
                                        : LittleZanSource::kExternal,
                               true)) {
             return false;
           }
           if (it != direct.end()) {
             direct.erase(it);
           }
           return Open(profile, tab.url, content::Referrer(), std::nullopt,
                       /*from_outside=*/true);
         }) != 0;
}

}  // namespace zan
