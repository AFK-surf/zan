#ifndef CONTENT_PUBLIC_BROWSER_ZAN_DRM_EME_OBSERVER_H_
#define CONTENT_PUBLIC_BROWSER_ZAN_DRM_EME_OBSERVER_H_

#include <cstdint>
#include <memory>
#include <string>
#include <utility>

#include "base/functional/callback.h"
#include "base/supports_user_data.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/web_contents.h"
#include "net/base/schemeful_site.h"
#include "url/origin.h"

namespace zan {

// Browser-process UI-thread bridge from Chromium's content/media EME failure
// sites (`MediaInterfaceProxy`, `MediaMetricsProvider`) to `ZanDrmTabHelper`
// without adding `content/` -> `chrome/` link dependencies or new Mojo IPCs.
//
// Attached as `WebContents` user data only while `ZanDrmTabHelper` is alive
// (i.e. never on platforms where `IsSystemDrmAvailable()` is false).
enum class DrmEmeSignalKind {
  kCdmCreationResult,
  kPipelineError,
  kWaitingForKeyStalled,
  kWaitingForKeyTeardown,
  kPlaybackHealthy,
};

struct DrmEmeSignal {
  DrmEmeSignalKind kind = DrmEmeSignalKind::kCdmCreationResult;
  uint64_t navigation_serial = 0;
  std::string key_system;
  int status_code = 0;
  bool cdm_created = false;
  bool has_waiting_for_key = false;
  bool has_reached_have_enough = false;
  bool has_first_frame = false;
};

struct DrmEmeObserverHost : public base::SupportsUserData::Data {
  static constexpr char kUserDataKey[] = "zan.drm_eme_observer_host";

  base::RepeatingCallback<uint64_t()> get_navigation_serial;
  base::RepeatingCallback<void(const DrmEmeSignal&)> on_signal;
};

inline void SetDrmEmeObserverHost(
    base::SupportsUserData* contents,
    base::RepeatingCallback<uint64_t()> get_navigation_serial,
    base::RepeatingCallback<void(const DrmEmeSignal&)> on_signal) {
  if (!contents) {
    return;
  }
  auto host = std::make_unique<DrmEmeObserverHost>();
  host->get_navigation_serial = std::move(get_navigation_serial);
  host->on_signal = std::move(on_signal);
  contents->SetUserData(DrmEmeObserverHost::kUserDataKey, std::move(host));
}

inline void ClearDrmEmeObserverHost(base::SupportsUserData* contents) {
  if (contents) {
    contents->RemoveUserData(DrmEmeObserverHost::kUserDataKey);
  }
}

inline const DrmEmeObserverHost* GetDrmEmeObserverHost(
    const base::SupportsUserData* contents) {
  return contents
             ? static_cast<const DrmEmeObserverHost*>(
                   contents->GetUserData(DrmEmeObserverHost::kUserDataKey))
             : nullptr;
}

inline bool HasDrmEmeObserverHost(const base::SupportsUserData* contents) {
  return GetDrmEmeObserverHost(contents) != nullptr;
}

inline uint64_t GetDrmEmeNavigationSerial(
    const base::SupportsUserData* contents) {
  const auto* host = GetDrmEmeObserverHost(contents);
  return (host && host->get_navigation_serial)
             ? host->get_navigation_serial.Run()
             : 0;
}

inline void NotifyDrmEmeObserver(base::SupportsUserData* contents,
                                 const DrmEmeSignal& signal) {
  const auto* host = GetDrmEmeObserverHost(contents);
  if (host && host->on_signal) {
    // Copy callback before invoking in case the observer tears down the host
    // reentrantly.
    auto cb = host->on_signal;
    cb.Run(signal);
  }
}

// Returns the owning `WebContents` iff `rfh` is an active, live (non-crashed),
// non-ad frame inside the primary page, has an attached `DrmEmeObserverHost`,
// and is either the primary main frame or a non-opaque subframe same-site with
// the primary main frame (so cross-site embeds / ads / crashed renderers never
// trigger DRM handoff on the host tab).
inline content::WebContents* EligibleDrmEmeWebContents(
    content::RenderFrameHost* rfh) {
  if (!rfh || !rfh->IsActive() || !rfh->IsRenderFrameLive() ||
      rfh->IsAdFrame()) {
    return nullptr;
  }
  content::WebContents* wc = content::WebContents::FromRenderFrameHost(rfh);
  if (!wc || !HasDrmEmeObserverHost(wc)) {
    return nullptr;
  }
  content::RenderFrameHost* primary_main = wc->GetPrimaryMainFrame();
  if (!primary_main || rfh->GetOutermostMainFrame() != primary_main) {
    return nullptr;
  }
  if (rfh == primary_main) {
    return wc;
  }
  const url::Origin& frame_origin = rfh->GetLastCommittedOrigin();
  const url::Origin& main_origin = primary_main->GetLastCommittedOrigin();
  if (frame_origin.opaque() || main_origin.opaque()) {
    return nullptr;
  }
  if (net::SchemefulSite(frame_origin) != net::SchemefulSite(main_origin)) {
    return nullptr;
  }
  return wc;
}

}  // namespace zan

#endif  // CONTENT_PUBLIC_BROWSER_ZAN_DRM_EME_OBSERVER_H_
