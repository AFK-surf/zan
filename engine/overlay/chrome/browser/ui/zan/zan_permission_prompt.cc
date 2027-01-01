#include "chrome/browser/ui/zan/zan_permission_prompt.h"

#include <cstdint>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "base/feature_list.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/no_destructor.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "build/build_config.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/web_applications/app_browser_controller.h"
#include "chrome/browser/ui/webui/webui_embedding_context.h"
#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "chrome/browser/ui/zan/zan_prompt_media.h"
#include "chrome/browser/ui/zan/zan_prompt_widget.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "components/content_settings/core/common/features.h"
#include "components/permissions/permission_request.h"
#include "components/permissions/permission_util.h"
#include "components/permissions/request_type.h"
#include "components/tabs/public/tab_interface.h"
#include "content/public/browser/web_contents.h"
#include "url/gurl.h"
#include "url/origin.h"

namespace zan {
namespace {

struct FallbackGuard {
  uintptr_t delegate_key = 0;
  uintptr_t first_request_key = 0;
};

// S10 anti-loop guard: prevents RecreateView() from re-entering Zan.
std::vector<FallbackGuard>& NativeFallbackGuards() {
  static base::NoDestructor<std::vector<FallbackGuard>> guards;
  return *guards;
}

uintptr_t FirstReqKey(const permissions::PermissionPrompt::Delegate* d) {
  return (d && !d->Requests().empty())
             ? reinterpret_cast<uintptr_t>(d->Requests().front().get())
             : 0;
}

void RecordNativeFallback(const permissions::PermissionPrompt::Delegate* d) {
  const uintptr_t dk = reinterpret_cast<uintptr_t>(d);
  const uintptr_t fk = FirstReqKey(d);
  if (!dk || !fk) return;
  auto& g = NativeFallbackGuards();
  for (const auto& e : g)
    if (e.delegate_key == dk && e.first_request_key == fk) return;
  g.push_back({dk, fk});
}

bool ConsumeNativeFallbackGuard(const permissions::PermissionPrompt::Delegate* d) {
  const uintptr_t dk = reinterpret_cast<uintptr_t>(d);
  const uintptr_t fk = FirstReqKey(d);
  auto& g = NativeFallbackGuards();
  for (auto it = g.begin(); it != g.end();) {
    if (it->delegate_key == dk) {
      const bool hit = (fk != 0 && it->first_request_key == fk);
      it = g.erase(it);
      if (hit) return true;
    } else {
      ++it;
    }
  }
  return false;
}

BrowserWindowInterface* ResolveBrowser(content::WebContents* wc) {
  if (!wc) return nullptr;
  if (auto* tab = tabs::TabInterface::MaybeGetFromContents(wc))
    if (auto* b = tab->GetBrowserWindowInterface()) return b;
  return webui::GetBrowserWindowInterface(wc);
}

PermissionRequestKind MapKind(const permissions::PermissionRequest* r) {
  if (!r) return PermissionRequestKind::kGeneric;
  if (r->IsEmbeddedPermissionElementInitiated())
    return PermissionRequestKind::kEmbeddedPermission;
  using RT = permissions::RequestType;
  switch (r->request_type()) {
    case RT::kMicStream: return PermissionRequestKind::kMic;
    case RT::kCameraStream:
    case RT::kCameraPanTiltZoom: return PermissionRequestKind::kCamera;
    case RT::kNotifications: return PermissionRequestKind::kNotifications;
    case RT::kGeolocation: return PermissionRequestKind::kLocation;
    case RT::kStorageAccess: return PermissionRequestKind::kStorageAccess;
#if BUILDFLAG(ENABLE_SMART_CARD)
    case RT::kSmartCard: return PermissionRequestKind::kSmartCard;
#endif
    case RT::kKeyboardLock:
    case RT::kPointerLock: return PermissionRequestKind::kExclusiveAccess;
    default: return PermissionRequestKind::kGeneric;
  }
}

std::string MapWireKey(const permissions::PermissionRequest* r) {
  if (!r) return "generic";
  using RT = permissions::RequestType;
  switch (r->request_type()) {
    case RT::kNotifications: return "notifications";
    case RT::kMicStream: return "microphone";
    case RT::kCameraStream:
    case RT::kCameraPanTiltZoom: return "camera";
    case RT::kGeolocation: return "geolocation";
    case RT::kClipboard: return "clipboard";
    case RT::kStorageAccess: return "storage_access";
    case RT::kMultipleDownloads: return "multiple_downloads";
    case RT::kLocalNetwork:
    case RT::kLoopbackNetwork: return "local_network";
    case RT::kLocalFonts: return "local_fonts";
    case RT::kMidiSysex: return "midi";
    case RT::kWindowManagement: return "window_management";
    case RT::kIdleDetection: return "idle_detection";
    case RT::kRegisterProtocolHandler: return "protocol_handler";
    case RT::kSensors: return "sensors";
    case RT::kArSession: return "ar";
    case RT::kVrSession: return "vr";
    default: return "generic";
  }
}

std::string FormatOrigin(const GURL& u) {
  if (!u.is_valid()) return "";
  if (u.SchemeIs(url::kHttpsScheme) && u.port().empty())
    return std::string(u.host());
  return url::Origin::Create(u).Serialize();
}

PermissionPromptClassification ClassifyDelegate(
    content::WebContents* wc,
    permissions::PermissionPrompt::Delegate* d,
    std::vector<PermissionRequestKind>* out_kinds) {
  if (!wc || !d) return {};
  auto* browser = ResolveBrowser(wc);
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  auto* loader = ZanInvarLoader::ForSurface(permission_prompt_wire::kSurfaceKind);
#else
  auto* loader = ZanInvarLoader::Get();
#endif
  const bool loaded = loader && loader->EnsureLoaded() && loader->is_loaded();
  PermissionPromptEligibilityInput env;
  env.shell_enabled = IsShellEnabled() && IsInvarUiEnabled();
  env.remote_gpu_available = loaded;
  env.ui_capabilities = loaded ? loader->capabilities() : 0u;
  env.is_web_app_window = browser && web_app::AppBrowserController::IsWebApp(browser);
  env.is_quiet_prompt = d->ShouldCurrentRequestUseQuietUI();
  env.allow_quiet_prompt = false;  // PR 7.
  env.allow_media_prompt = true;   // PR 5 (device picker + mic level).

  std::vector<PermissionRequestKind> kinds;
  kinds.reserve(d->Requests().size());
  const bool approx_geo = base::FeatureList::IsEnabled(
      content_settings::features::kApproximateGeolocationPermission);
  for (const auto& req : d->Requests()) {
    // Keep PTZ camera requests on Chromium native bubble.
    if (req &&
        req->request_type() == permissions::RequestType::kCameraPanTiltZoom) {
      return {};
    }
    // P1-3: Until precision selector UI lands, fall back to Chromium native
    // bubble so GeolocationPermissionResolver receives GeolocationPromptOptions.
    if (approx_geo && req &&
        req->request_type() == permissions::RequestType::kGeolocation) {
      return {};
    }
    const auto k = MapKind(req.get());
    if (k == PermissionRequestKind::kExclusiveAccess) env.has_exclusive_access = true;
    if (k == PermissionRequestKind::kEmbeddedPermission) env.is_embedded_permission = true;
    kinds.push_back(k);
  }
  if (out_kinds) *out_kinds = kinds;
  return ClassifyPermissionPrompt(env, kinds);
}

}  // namespace

bool CanShowPermissionPrompt(content::WebContents* wc,
                             permissions::PermissionPrompt::Delegate* d) {
  return wc && d && !ConsumeNativeFallbackGuard(d) &&
         ClassifyDelegate(wc, d, nullptr).ShouldUseZan();
}

std::unique_ptr<permissions::PermissionPrompt> CreateZanPermissionPrompt(
    content::WebContents* wc,
    permissions::PermissionPrompt::Delegate* d) {
  if (!wc || !d) return nullptr;
  std::vector<PermissionRequestKind> kinds;
  const auto cls = ClassifyDelegate(wc, d, &kinds);
  if (!cls.ShouldUseZan()) return nullptr;
  const auto anchor = ResolveZanPromptAnchor(ResolveBrowser(wc), wc);
  if (!anchor.valid || !anchor.parent_widget) return nullptr;

  const size_t n = d->Requests().size();
  std::vector<std::string> allow_buf, block_buf;
  allow_buf.reserve(n);
  block_buf.reserve(n);
  std::vector<PermissionRequestButtonSpec> specs;
  specs.reserve(n);
  ZanPromptPayload payload;
  payload.origin = FormatOrigin(d->GetRequestingOrigin());
  const bool is_multi =
      (cls.presentation == PermissionPromptPresentation::kMultiList);
  if (is_multi) payload.item_keys.reserve(n);
  std::vector<std::string> eligible_cameras;
  std::vector<std::string> eligible_mics;

  for (size_t i = 0; i < n; ++i) {
    const auto& req = d->Requests()[i];
    if (is_multi) payload.item_keys.push_back(MapWireKey(req.get()));
    if (kinds[i] == PermissionRequestKind::kCamera) {
      payload.has_camera = true;
      if (req) {
        const auto& ids = req->GetRequestedVideoCaptureDeviceIds();
        eligible_cameras.insert(eligible_cameras.end(), ids.begin(), ids.end());
      }
    } else if (kinds[i] == PermissionRequestKind::kMic) {
      payload.has_mic = true;
      if (req) {
        const auto& ids = req->GetRequestedAudioCaptureDeviceIds();
        eligible_mics.insert(eligible_mics.end(), ids.begin(), ids.end());
      }
    } else if (kinds[i] == PermissionRequestKind::kStorageAccess) {
      payload.has_note = true;
    }
    if (payload.title.empty() && req)
      payload.title = base::UTF16ToUTF8(req->GetMessageTextFragment());
    auto ao = req ? req->GetAllowAlwaysText() : std::nullopt;
    auto bo = req ? req->GetBlockText() : std::nullopt;
    allow_buf.push_back(ao ? base::UTF16ToUTF8(*ao) : "");
    block_buf.push_back(bo ? base::UTF16ToUTF8(*bo) : "");
    specs.push_back({kinds[i],
                     req && permissions::PermissionUtil::DoesSupportTemporaryGrants(
                                req->GetContentSettingsType()),
                     allow_buf.back(), block_buf.back()});
  }
  payload.buttons = ComputePermissionButtons(specs);
  payload.allow_label_utf8 = std::string(payload.buttons.allow_label);
  payload.allow_once_label_utf8 = std::string(payload.buttons.allow_once_label);
  payload.block_label_utf8 = std::string(payload.buttons.block_label);
  payload.kind_wire = std::string(PermissionPromptKindWireName(cls.presentation));
  if (payload.has_camera || payload.has_mic) {
    Profile* profile = Profile::FromBrowserContext(wc->GetBrowserContext());
    payload.media = std::make_unique<ZanPromptMedia>(
        profile ? profile->GetPrefs() : nullptr, payload.has_camera,
        payload.has_mic, std::move(eligible_cameras), std::move(eligible_mics));
  }

  auto prompt = std::make_unique<ZanPermissionPrompt>(
      wc, d, std::make_unique<ZanPromptWidget>());
  return prompt->Show(anchor, std::move(payload)) ? std::move(prompt) : nullptr;
}

ZanPermissionPrompt::ZanPermissionPrompt(
    content::WebContents* wc,
    Delegate* d,
    std::unique_ptr<ZanPromptWidget> widget)
    : PermissionPromptDesktop(wc, d),
      delegate_weak_(d ? d->GetWeakPtr() : nullptr),
      widget_(std::move(widget)) {
  if (wc)
    disallowed_custom_cursors_scope_ =
        wc->CreateDisallowCustomCursorScope(/*max_dimension_dips=*/0);
}

ZanPermissionPrompt::~ZanPermissionPrompt() {
  disallowed_custom_cursors_scope_.RunAndReset();
  if (widget_) widget_->Close();
  widget_.reset();
}

bool ZanPermissionPrompt::Show(const ZanPromptAnchorSnapshot& anchor,
                               ZanPromptPayload payload) {
  return widget_ &&
         widget_->Show(anchor, std::move(payload),
                       base::BindOnce(&ZanPermissionPrompt::HandleDecision,
                                      weak_factory_.GetWeakPtr()),
                       base::BindOnce(&ZanPermissionPrompt::HandleFallbackToNative,
                                      weak_factory_.GetWeakPtr()));
}

bool ZanPermissionPrompt::UpdateAnchor() {
  PermissionPromptDesktop::UpdateAnchor();
  if (!widget_ || !web_contents()) return false;
  const auto anchor =
      ResolveZanPromptAnchor(ResolveBrowser(web_contents()), web_contents());
  if (!anchor.valid || !widget_->UpdateAnchor(anchor)) {
    if (delegate_weak_) RecordNativeFallback(delegate_weak_.get());
    return false;
  }
  return true;
}

permissions::PermissionPromptDisposition
ZanPermissionPrompt::GetPromptDisposition() const {
  return permissions::PermissionPromptDisposition::ANCHORED_BUBBLE;
}

std::optional<gfx::Rect> ZanPermissionPrompt::GetViewBoundsInScreen() const {
  return widget_ ? widget_->GetBoundsInScreen() : std::nullopt;
}

views::Widget* ZanPermissionPrompt::GetPromptBubbleWidgetForTesting() {
  return widget_ ? widget_->widget() : nullptr;
}

void ZanPermissionPrompt::HandleDecision(PermissionDelegateOutcome outcome) {
  auto weak_self = weak_factory_.GetWeakPtr();
  auto d = delegate_weak_;
  if (!d) return;
  switch (outcome) {
    case PermissionDelegateOutcome::kAccept: d->Accept(std::monostate()); break;
    case PermissionDelegateOutcome::kAcceptThisTime:
      d->AcceptThisTime(std::monostate());
      break;
    case PermissionDelegateOutcome::kDeny: d->Deny(std::monostate()); break;
    case PermissionDelegateOutcome::kDismiss: d->Dismiss(std::monostate()); break;
    case PermissionDelegateOutcome::kNone: break;
  }
  if (!weak_self) return;
}

void ZanPermissionPrompt::HandleFallbackToNative() {
  auto weak_self = weak_factory_.GetWeakPtr();
  auto d = delegate_weak_;
  disallowed_custom_cursors_scope_.RunAndReset();
  if (!d) return;
  RecordNativeFallback(d.get());
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(
                     [](base::WeakPtr<ZanPermissionPrompt> self,
                        base::WeakPtr<Delegate> x) {
                       if (self && x) x->RecreateView();
                     },
                     std::move(weak_self), std::move(d)));
}

}  // namespace zan
