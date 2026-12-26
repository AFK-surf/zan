#ifndef CHROME_BROWSER_UI_ZAN_ZAN_DRM_INVAR_WIRE_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_DRM_INVAR_WIRE_H_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "chrome/browser/ui/zan/zan_drm_container_host_invar.h"

namespace zan {

// Shared platform-neutral JSON wire codec between `DrmInvarContainerHost`
// (`zan_drm_container_host_invar.h`) and the Pion `drm_container` surface
// (`ui/packages/zan_shell/src/drm_container_surface.pion`). Both macOS
// (WKWebView) and Windows (WebView2) surfaces use this exact codec.

inline constexpr size_t kDrmInvarMaxInvokeMethodBytes = 64;
inline constexpr size_t kDrmInvarMaxInvokePayloadBytes = 64 * 1024;
inline constexpr size_t kDrmInvarMaxPagePayloadBytes = 2 * 1024 * 1024;
inline constexpr size_t kDrmInvarMaxCookiePayloadBytes = 2 * 1024 * 1024;
inline constexpr size_t kDrmInvarMaxPageTitleBytes = 4096;
inline constexpr size_t kDrmInvarMaxPageIconBytes = 16 * 1024;
inline constexpr size_t kDrmInvarMaxCookiesPerMessage = 4096;

struct DrmInvarWireOptions {
  // Maps a bare lowercased HTTPS CHIPS partition host (e.g. "www.netflix.com")
  // to its canonical PSL registrable domain (e.g. "netflix.com"), or returns
  // empty string if invalid / public suffix. Required whenever an inbound
  // cookie carries a non-empty `partitionSite` (fails closed when unset).
  std::function<std::string(std::string_view)> normalize_partition_site;
};

// Outbound commands (C++ host -> Pion `drm_container` surface via
// `push_snapshot`). Return `std::nullopt` on invalid arguments rather than
// emitting a malformed command.

std::optional<std::string> SerializeDrmInvarOpen(const DrmInvarOpen& open);

std::optional<std::string> SerializeDrmInvarClose(uint64_t generation);

std::optional<std::string> SerializeDrmInvarDropPartition(
    std::string_view partition);

std::optional<std::string> SerializeDrmInvarCommand(uint64_t generation,
                                                    DrmInvarCommand command,
                                                    std::string_view url,
                                                    double number);

std::optional<std::string> SerializeDrmInvarCornerRadii(
    uint64_t generation,
    const DrmCornerRadii& radii);

std::optional<std::string> SerializeDrmInvarReadCookiesForUrl(
    uint64_t generation,
    uint64_t req_id,
    std::string_view partition,
    bool persistent,
    std::string_view url,
    bool include_values = false);

std::optional<std::string> SerializeDrmInvarDeleteCookies(
    uint64_t generation,
    uint64_t req_id,
    std::string_view partition,
    bool persistent,
    const std::vector<DrmCookieRecord>& cookies);

std::optional<std::string> SerializeDrmInvarWriteCookies(
    uint64_t generation,
    uint64_t req_id,
    std::string_view partition,
    bool persistent,
    const std::vector<DrmCookieRecord>& cookies);

// Inbound events (Pion `drm_container` surface -> C++ host via `invoke`).
// Returns true if the message was a recognized method with a valid outer
// envelope (including fail-closed cookie rejections forwarded to `host`),
// false if rejected for size, malformed JSON, missing `gen`, wrong optional
// field type, or unknown method. `drmPage` accepts payloads up to
// `kDrmInvarMaxPagePayloadBytes` (2 MiB) so long URLs or `data:` favicons
// never freeze navigation state: `url` is preserved intact, `title` is
// UTF-8-safely truncated to `kDrmInvarMaxPageTitleBytes`, and `icon` above
// `kDrmInvarMaxPageIconBytes` is cleared to empty.
bool DispatchDrmInvarInvoke(std::string_view method,
                            std::string_view params_json,
                            DrmInvarContainerHost& host,
                            const DrmInvarWireOptions& options = {});

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_DRM_INVAR_WIRE_H_
