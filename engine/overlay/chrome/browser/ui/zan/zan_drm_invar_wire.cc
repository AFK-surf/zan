#include "chrome/browser/ui/zan/zan_drm_invar_wire.h"

#include <cmath>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/values.h"

namespace zan {
namespace {

// Upper bound for cookie expiry (9999-12-31T23:59:59Z): finite and exact in
// IEEE-754 double and int64_t.
inline constexpr double kMaxCookieExpiresUnixSec = 253402300799.0;
inline constexpr int64_t kMaxCookieExpiresInt = 253402300799LL;

bool IsValidWireId(uint64_t id) {
  return id >= 1 && id <= kDrmInvarMaxGeneration;
}

size_t MaxPayloadBytesForMethod(std::string_view method) {
  if (method == "drmCookiesRead" || method == "drmCookiesDeleted" ||
      method == "drmCookiesWritten" || method == "drmCookiesChanged") {
    return kDrmInvarMaxCookiePayloadBytes;
  }
  if (method == "drmPage") {
    return kDrmInvarMaxPagePayloadBytes;
  }
  return kDrmInvarMaxInvokePayloadBytes;
}

std::string TruncateUtf8(std::string_view text, size_t max_bytes) {
  if (text.size() <= max_bytes) {
    return std::string(text);
  }
  size_t end = max_bytes;
  // Back off across any trailing UTF-8 continuation bytes (10xxxxxx).
  while (end > 0 && (static_cast<unsigned char>(text[end - 1]) & 0xC0u) == 0x80u) {
    --end;
  }
  // If the byte at end-1 starts a multi-byte sequence that no longer fits,
  // drop that incomplete leading byte as well.
  if (end > 0) {
    const unsigned char lead = static_cast<unsigned char>(text[end - 1]);
    size_t seq_len = 1;
    if ((lead & 0xE0u) == 0xC0u) {
      seq_len = 2;
    } else if ((lead & 0xF0u) == 0xE0u) {
      seq_len = 3;
    } else if ((lead & 0xF8u) == 0xF0u) {
      seq_len = 4;
    }
    if (seq_len > 1) {
      if ((end - 1) + seq_len > max_bytes) {
        --end;
      } else {
        end = (end - 1) + seq_len;
      }
    }
  }
  return std::string(text.substr(0, end));
}

bool ReadOptionalString(const base::DictValue& dict,
                        std::string_view key,
                        std::string_view& out) {
  const base::Value* val = dict.Find(key);
  if (!val) {
    out = std::string_view{};
    return true;
  }
  const std::string* s = val->GetIfString();
  if (!s) {
    return false;
  }
  out = *s;
  return true;
}

bool ReadOptionalBool(const base::DictValue& dict,
                      std::string_view key,
                      bool default_value,
                      bool& out) {
  const base::Value* val = dict.Find(key);
  if (!val) {
    out = default_value;
    return true;
  }
  std::optional<bool> b = val->GetIfBool();
  if (!b) {
    return false;
  }
  out = *b;
  return true;
}

bool AreValidOutboundCookies(const std::vector<DrmCookieRecord>& cookies) {
  if (cookies.size() > kDrmInvarMaxCookiesPerMessage ||
      !AreWellFormedDrmCookies(cookies)) {
    return false;
  }
  for (const DrmCookieRecord& cookie : cookies) {
    if (cookie.name.empty() || cookie.expires_unix_sec < 0 ||
        cookie.expires_unix_sec > kMaxCookieExpiresInt) {
      return false;
    }
  }
  return true;
}

std::string_view SameSiteToWire(DrmSameSite same_site) {
  switch (same_site) {
    case DrmSameSite::kUnspecified:
      return "unspecified";
    case DrmSameSite::kNone:
      return "none";
    case DrmSameSite::kLax:
      return "lax";
    case DrmSameSite::kStrict:
      return "strict";
  }
  return "unspecified";
}

std::optional<DrmSameSite> SameSiteFromWire(std::string_view wire) {
  if (wire == "unspecified") {
    return DrmSameSite::kUnspecified;
  }
  if (wire == "none") {
    return DrmSameSite::kNone;
  }
  if (wire == "lax") {
    return DrmSameSite::kLax;
  }
  if (wire == "strict") {
    return DrmSameSite::kStrict;
  }
  return std::nullopt;
}

std::string CanonicalizeWireDomain(std::string_view raw) {
  if (!raw.empty() && raw.front() == '.') {
    raw.remove_prefix(1);
  }
  std::string out;
  out.reserve(raw.size());
  for (char ch : raw) {
    out.push_back(DrmAsciiToLower(ch));
  }
  return out;
}

base::DictValue EncodeFullCookie(const DrmCookieRecord& cookie) {
  base::DictValue dict;
  dict.Set("name", cookie.name);
  dict.Set("value", cookie.value);
  dict.Set("domain", cookie.domain);
  dict.Set("hostOnly", cookie.host_only);
  dict.Set("path", cookie.path);
  dict.Set("secure", cookie.secure);
  dict.Set("httpOnly", cookie.http_only);
  dict.Set("expires", static_cast<double>(cookie.expires_unix_sec));
  dict.Set("sameSite", SameSiteToWire(cookie.same_site));
  if (!cookie.partition_site.empty()) {
    dict.Set("partitionSite", cookie.partition_site);
    dict.Set("partitionCrossSiteAncestor",
             cookie.partition_cross_site_ancestor);
  }
  return dict;
}

base::DictValue EncodeCookieId(const DrmCookieRecord& cookie) {
  base::DictValue dict;
  dict.Set("name", cookie.name);
  dict.Set("domain", cookie.domain);
  dict.Set("hostOnly", cookie.host_only);
  dict.Set("path", cookie.path);
  if (!cookie.partition_site.empty()) {
    dict.Set("partitionSite", cookie.partition_site);
    dict.Set("partitionCrossSiteAncestor",
             cookie.partition_cross_site_ancestor);
  }
  return dict;
}

std::optional<uint64_t> ReadWireId(const base::DictValue& dict,
                                   std::string_view key) {
  std::optional<int> value = dict.FindInt(key);
  if (!value || *value <= 0) {
    return std::nullopt;
  }
  const uint64_t id = static_cast<uint64_t>(*value);
  if (!IsValidWireId(id)) {
    return std::nullopt;
  }
  return id;
}

std::optional<DrmCookieRecord> ParseCookieRecord(
    const base::DictValue& dict,
    const DrmInvarWireOptions& options) {
  const std::string* name = dict.FindString("name");
  const std::string* value = dict.FindString("value");
  const std::string* raw_domain = dict.FindString("domain");
  const std::string* path = dict.FindString("path");
  const std::string* same_site_str = dict.FindString("sameSite");
  const std::optional<bool> host_only = dict.FindBool("hostOnly");
  const std::optional<bool> secure = dict.FindBool("secure");
  const std::optional<bool> http_only = dict.FindBool("httpOnly");
  const std::optional<double> expires = dict.FindDouble("expires");
  if (!name || name->empty() || !value || !raw_domain || !path ||
      !same_site_str || !host_only || !secure || !http_only || !expires) {
    return std::nullopt;
  }
  if (!std::isfinite(*expires) || *expires < 0.0 ||
      (*expires > 0.0 && *expires < 1.0) ||
      *expires > kMaxCookieExpiresUnixSec) {
    return std::nullopt;
  }
  if (*host_only && !raw_domain->empty() && raw_domain->front() == '.') {
    return std::nullopt;
  }
  const std::optional<DrmSameSite> same_site =
      SameSiteFromWire(*same_site_str);
  if (!same_site) {
    return std::nullopt;
  }

  std::string_view raw_partition;
  bool cross_site_ancestor = false;
  if (!ReadOptionalString(dict, "partitionSite", raw_partition) ||
      !ReadOptionalBool(dict, "partitionCrossSiteAncestor", false,
                        cross_site_ancestor)) {
    return std::nullopt;
  }

  DrmCookieRecord record;
  record.name = *name;
  record.value = *value;
  record.domain = CanonicalizeWireDomain(*raw_domain);
  record.path = *path;
  record.secure = *secure;
  record.http_only = *http_only;
  record.same_site = *same_site;
  record.expires_unix_sec = static_cast<int64_t>(*expires);
  record.host_only = *host_only;

  if (!raw_partition.empty()) {
    // Non-HTTPS CHIPS partitions keep their scheme (e.g. "http://...") from
    // the Pion surface so we reject them instead of mistaking them for HTTPS.
    if (raw_partition.find("://") != std::string_view::npos ||
        raw_partition.front() == '.') {
      return std::nullopt;
    }
    if (!options.normalize_partition_site) {
      return std::nullopt;
    }
    std::string normalized =
        options.normalize_partition_site(raw_partition);
    if (normalized.empty() || !IsCanonicalDrmDomain(normalized)) {
      return std::nullopt;
    }
    record.partition_site = std::move(normalized);
    record.partition_cross_site_ancestor = cross_site_ancestor;
  } else if (cross_site_ancestor) {
    return std::nullopt;
  }

  if (!IsWellFormedDrmCookie(record)) {
    return std::nullopt;
  }
  return record;
}

bool ParseCookieList(const base::ListValue& list,
                     const DrmInvarWireOptions& options,
                     std::vector<DrmCookieRecord>& out) {
  if (list.size() > kDrmInvarMaxCookiesPerMessage) {
    return false;
  }
  out.clear();
  out.reserve(list.size());
  for (const base::Value& item : list) {
    const base::DictValue* dict = item.GetIfDict();
    if (!dict) {
      return false;
    }
    std::optional<DrmCookieRecord> rec = ParseCookieRecord(*dict, options);
    if (!rec) {
      return false;
    }
    out.push_back(std::move(*rec));
  }
  return true;
}

bool IsValidCornerRadii(const DrmCornerRadii& radii) {
  return std::isfinite(radii.top_left) && radii.top_left >= 0.0f &&
         std::isfinite(radii.top_right) && radii.top_right >= 0.0f &&
         std::isfinite(radii.bottom_right) && radii.bottom_right >= 0.0f &&
         std::isfinite(radii.bottom_left) && radii.bottom_left >= 0.0f;
}

base::ListValue EncodeCornerRadii(const DrmCornerRadii& radii) {
  base::ListValue list;
  list.Append(static_cast<double>(radii.top_left));
  list.Append(static_cast<double>(radii.top_right));
  list.Append(static_cast<double>(radii.bottom_right));
  list.Append(static_cast<double>(radii.bottom_left));
  return list;
}

}  // namespace

std::optional<std::string> SerializeDrmInvarOpen(const DrmInvarOpen& open) {
  const DrmCornerRadii corners = open.EffectiveCornerRadii();
  if (!IsValidWireId(open.generation) || open.url.empty() ||
      open.partition.empty() || open.corner_radius_dip < 0 ||
      !IsValidCornerRadii(corners) || !AreValidOutboundCookies(open.cookies)) {
    return std::nullopt;
  }
  base::DictValue root;
  root.Set("op", "open");
  root.Set("gen", static_cast<int>(open.generation));
  root.Set("url", open.url);
  root.Set("partition", open.partition);
  root.Set("persistent", open.persistent);
  const int legacy_corner =
      corners.IsUniform() ? static_cast<int>(std::lround(corners.top_left)) : 0;
  root.Set("cornerRadius", legacy_corner);
  root.Set("cornerRadii", EncodeCornerRadii(corners));
  root.Set("initiallyMuted", open.initially_muted);
  root.Set("reportCookies", open.report_cookies);
  base::ListValue cookies;
  for (const DrmCookieRecord& cookie : open.cookies) {
    cookies.Append(EncodeFullCookie(cookie));
  }
  root.Set("cookies", std::move(cookies));
  return base::WriteJson(root);
}

std::optional<std::string> SerializeDrmInvarClose(uint64_t generation) {
  if (!IsValidWireId(generation)) {
    return std::nullopt;
  }
  base::DictValue root;
  root.Set("op", "close");
  root.Set("gen", static_cast<int>(generation));
  return base::WriteJson(root);
}

std::optional<std::string> SerializeDrmInvarDropPartition(
    std::string_view partition) {
  if (partition.empty()) {
    return std::nullopt;
  }
  base::DictValue root;
  root.Set("op", "dropPartition");
  root.Set("partition", partition);
  return base::WriteJson(root);
}

std::optional<std::string> SerializeDrmInvarCommand(uint64_t generation,
                                                    DrmInvarCommand command,
                                                    std::string_view url,
                                                    double number) {
  if (!IsValidWireId(generation)) {
    return std::nullopt;
  }
  base::DictValue root;
  root.Set("gen", static_cast<int>(generation));
  switch (command) {
    case DrmInvarCommand::kLoad:
      if (url.empty()) {
        return std::nullopt;
      }
      root.Set("op", "load");
      root.Set("url", url);
      break;
    case DrmInvarCommand::kBack:
      root.Set("op", "back");
      break;
    case DrmInvarCommand::kForward:
      root.Set("op", "forward");
      break;
    case DrmInvarCommand::kReload:
      root.Set("op", "reload");
      root.Set("bypassCache", false);
      break;
    case DrmInvarCommand::kReloadBypassCache:
      root.Set("op", "reload");
      root.Set("bypassCache", true);
      break;
    case DrmInvarCommand::kStop:
      root.Set("op", "stop");
      break;
    case DrmInvarCommand::kZoom:
      if (!std::isfinite(number) || !(number > 0.0)) {
        return std::nullopt;
      }
      root.Set("op", "zoom");
      root.Set("value", number);
      break;
    case DrmInvarCommand::kCornerRadius:
      if (!std::isfinite(number) || number < 0.0) {
        return std::nullopt;
      }
      root.Set("op", "corner");
      root.Set("value", number);
      break;
    case DrmInvarCommand::kMute:
      root.Set("op", "mute");
      root.Set("muted", number != 0.0);
      break;
    case DrmInvarCommand::kFocus:
      root.Set("op", "focus");
      break;
    case DrmInvarCommand::kReportCookies:
      root.Set("op", "reportCookies");
      if (!url.empty()) {
        root.Set("url", url);
      }
      break;
  }
  return base::WriteJson(root);
}

std::optional<std::string> SerializeDrmInvarCornerRadii(
    uint64_t generation,
    const DrmCornerRadii& radii) {
  if (!IsValidWireId(generation) || !IsValidCornerRadii(radii)) {
    return std::nullopt;
  }
  base::DictValue root;
  root.Set("op", "corner");
  root.Set("gen", static_cast<int>(generation));
  const double legacy_corner =
      radii.IsUniform() ? static_cast<double>(radii.top_left) : 0.0;
  root.Set("value", legacy_corner);
  root.Set("radii", EncodeCornerRadii(radii));
  return base::WriteJson(root);
}

std::optional<std::string> SerializeDrmInvarReadCookiesForUrl(
    uint64_t generation,
    uint64_t req_id,
    std::string_view partition,
    bool persistent,
    std::string_view url,
    bool include_values) {
  if (!IsValidWireId(generation) || !IsValidWireId(req_id) ||
      partition.empty() || url.empty()) {
    return std::nullopt;
  }
  base::DictValue root;
  root.Set("op", "readCookiesForUrl");
  root.Set("gen", static_cast<int>(generation));
  root.Set("reqId", static_cast<int>(req_id));
  root.Set("partition", partition);
  root.Set("persistent", persistent);
  root.Set("url", url);
  root.Set("includeValues", include_values);
  return base::WriteJson(root);
}

std::optional<std::string> SerializeDrmInvarDeleteCookies(
    uint64_t generation,
    uint64_t req_id,
    std::string_view partition,
    bool persistent,
    const std::vector<DrmCookieRecord>& cookies) {
  if (!IsValidWireId(generation) || !IsValidWireId(req_id) ||
      partition.empty() || !AreValidOutboundCookies(cookies)) {
    return std::nullopt;
  }
  base::DictValue root;
  root.Set("op", "deleteCookies");
  root.Set("gen", static_cast<int>(generation));
  root.Set("reqId", static_cast<int>(req_id));
  root.Set("partition", partition);
  root.Set("persistent", persistent);
  base::ListValue items;
  for (const DrmCookieRecord& cookie : cookies) {
    items.Append(EncodeCookieId(cookie));
  }
  root.Set("cookies", std::move(items));
  return base::WriteJson(root);
}

std::optional<std::string> SerializeDrmInvarWriteCookies(
    uint64_t generation,
    uint64_t req_id,
    std::string_view partition,
    bool persistent,
    const std::vector<DrmCookieRecord>& cookies) {
  if (!IsValidWireId(generation) || !IsValidWireId(req_id) ||
      partition.empty() || !AreValidOutboundCookies(cookies)) {
    return std::nullopt;
  }
  base::DictValue root;
  root.Set("op", "writeCookies");
  root.Set("gen", static_cast<int>(generation));
  root.Set("reqId", static_cast<int>(req_id));
  root.Set("partition", partition);
  root.Set("persistent", persistent);
  base::ListValue items;
  for (const DrmCookieRecord& cookie : cookies) {
    items.Append(EncodeFullCookie(cookie));
  }
  root.Set("cookies", std::move(items));
  return base::WriteJson(root);
}

bool DispatchDrmInvarInvoke(std::string_view method,
                            std::string_view params_json,
                            DrmInvarContainerHost& host,
                            const DrmInvarWireOptions& options) {
  if (method.empty() || method.size() > kDrmInvarMaxInvokeMethodBytes) {
    return false;
  }
  const size_t max_payload = MaxPayloadBytesForMethod(method);
  if (params_json.size() > max_payload) {
    return false;
  }

  std::optional<base::DictValue> parsed =
      base::JSONReader::ReadDict(params_json, base::JSON_PARSE_RFC);
  if (!parsed) {
    return false;
  }
  const base::DictValue& dict = *parsed;
  const std::optional<uint64_t> gen = ReadWireId(dict, "gen");
  if (!gen) {
    return false;
  }

  if (method == "drmActivated") {
    const std::optional<bool> ok = dict.FindBool("ok");
    std::string_view reason;
    if (!ok || !ReadOptionalString(dict, "reason", reason)) {
      return false;
    }
    host.OnSurfaceActivated(*gen, *ok, reason);
    return true;
  }

  if (method == "drmPage") {
    const std::string* url = dict.FindString("url");
    const std::optional<bool> loading = dict.FindBool("loading");
    std::string_view title;
    std::string_view icon;
    bool can_back = false;
    bool can_forward = false;
    bool audible = false;
    if (!url || !loading ||
        !ReadOptionalString(dict, "title", title) ||
        !ReadOptionalString(dict, "icon", icon) ||
        !ReadOptionalBool(dict, "can_back", false, can_back) ||
        !ReadOptionalBool(dict, "can_forward", false, can_forward) ||
        !ReadOptionalBool(dict, "audible", false, audible)) {
      return false;
    }
    DrmNavigationState state;
    state.url = *url;
    state.title = TruncateUtf8(title, kDrmInvarMaxPageTitleBytes);
    state.favicon_url =
        icon.size() <= kDrmInvarMaxPageIconBytes ? std::string(icon)
                                                 : std::string{};
    state.can_go_back = can_back;
    state.can_go_forward = can_forward;
    state.is_loading = *loading;
    state.is_audible = audible;
    host.OnSurfaceNavigationState(*gen, std::move(state));
    return true;
  }

  if (method == "drmFailed") {
    std::string_view reason;
    if (!ReadOptionalString(dict, "reason", reason)) {
      return false;
    }
    const DrmInvarFailure failure =
        (reason == "renderer_exited")
            ? DrmInvarFailure::kRendererExited
            : DrmInvarFailure::kBrowserExited;
    host.OnSurfaceFailed(*gen, failure);
    return true;
  }

  if (method == "drmFocus") {
    const std::optional<bool> value = dict.FindBool("value");
    if (!value) {
      return false;
    }
    host.OnSurfaceFocusChanged(*gen, *value);
    return true;
  }

  if (method == "drmFullscreen") {
    const std::optional<bool> value = dict.FindBool("value");
    if (!value) {
      return false;
    }
    // macOS WKWebView handles native fullscreen presentation itself; Windows
    // WebView2 only expands inside its child HWND and relies on the browser
    // window entering/exiting tab fullscreen.
    if (host.backend() == DrmContainerBackend::kWebView2) {
      host.OnSurfaceFullscreenChanged(*gen, *value);
    }
    return true;
  }

  if (method == "drmOpenTab") {
    const std::string* url = dict.FindString("url");
    bool gesture = false;
    if (!url || !ReadOptionalBool(dict, "gesture", false, gesture)) {
      return false;
    }
    host.OnSurfaceOpenTab(*gen, *url, gesture);
    return true;
  }

  if (method == "drmShortcut") {
    const std::string* key = dict.FindString("key");
    const std::optional<bool> ctrl = dict.FindBool("ctrl");
    const std::optional<bool> shift = dict.FindBool("shift");
    const std::optional<bool> alt = dict.FindBool("alt");
    const std::optional<bool> cmd = dict.FindBool("cmd");
    if (!key || !ctrl || !shift || !alt || !cmd) {
      return false;
    }
    DrmHostShortcut shortcut = DrmHostShortcut::kNone;
    if (host.backend() == DrmContainerBackend::kWebKitFairPlay) {
      shortcut = ClassifyMacDrmKey(*key, *cmd, *ctrl, *shift, *alt);
    } else if (host.backend() == DrmContainerBackend::kWebView2 && !*cmd) {
      shortcut = ClassifyWindowsDrmKey(*key, *ctrl, *shift, *alt);
    }
    if (shortcut != DrmHostShortcut::kNone) {
      host.OnSurfaceShortcut(*gen, shortcut);
    }
    return true;
  }

  if (method == "drmCookiesRead") {
    const std::optional<uint64_t> req_id = ReadWireId(dict, "reqId");
    const std::optional<bool> ok = dict.FindBool("ok");
    if (!req_id || !ok) {
      return false;
    }
    if (!*ok) {
      host.OnSurfaceCookiesRead(*gen, *req_id, false, {});
      return true;
    }
    const base::ListValue* list = dict.FindList("cookies");
    std::vector<DrmCookieRecord> cookies;
    if (!list || !ParseCookieList(*list, options, cookies)) {
      host.OnSurfaceCookiesRead(*gen, *req_id, false, {});
      return true;
    }
    host.OnSurfaceCookiesRead(*gen, *req_id, true, std::move(cookies));
    return true;
  }

  if (method == "drmCookiesDeleted") {
    const std::optional<uint64_t> req_id = ReadWireId(dict, "reqId");
    const std::optional<bool> ok = dict.FindBool("ok");
    if (!req_id || !ok) {
      return false;
    }
    if (!*ok) {
      host.OnSurfaceCookiesDeleted(*gen, *req_id, false, {});
      return true;
    }
    const base::ListValue* list = dict.FindList("statuses");
    if (!list || list->size() > kDrmInvarMaxCookiesPerMessage) {
      host.OnSurfaceCookiesDeleted(*gen, *req_id, false, {});
      return true;
    }
    std::vector<DrmCookieDeletion> statuses;
    statuses.reserve(list->size());
    for (const base::Value& item : *list) {
      const std::string* s = item.GetIfString();
      if (!s) {
        host.OnSurfaceCookiesDeleted(*gen, *req_id, false, {});
        return true;
      }
      if (*s == "deleted") {
        statuses.push_back(DrmCookieDeletion::kDeleted);
      } else if (*s == "wasAbsent") {
        statuses.push_back(DrmCookieDeletion::kWasAbsent);
      } else if (*s == "stillThere") {
        statuses.push_back(DrmCookieDeletion::kStillThere);
      } else {
        host.OnSurfaceCookiesDeleted(*gen, *req_id, false, {});
        return true;
      }
    }
    host.OnSurfaceCookiesDeleted(*gen, *req_id, true, std::move(statuses));
    return true;
  }

  if (method == "drmCookiesWritten") {
    const std::optional<uint64_t> req_id = ReadWireId(dict, "reqId");
    const std::optional<bool> ok = dict.FindBool("ok");
    if (!req_id || !ok) {
      return false;
    }
    if (!*ok) {
      host.OnSurfaceCookiesWritten(*gen, *req_id, false, {});
      return true;
    }
    const base::ListValue* list = dict.FindList("statuses");
    if (!list || list->size() > kDrmInvarMaxCookiesPerMessage) {
      host.OnSurfaceCookiesWritten(*gen, *req_id, false, {});
      return true;
    }
    std::vector<DrmCookieWrite> statuses;
    statuses.reserve(list->size());
    for (const base::Value& item : *list) {
      const std::string* s = item.GetIfString();
      if (!s) {
        host.OnSurfaceCookiesWritten(*gen, *req_id, false, {});
        return true;
      }
      if (*s == "written") {
        statuses.push_back(DrmCookieWrite::kWritten);
      } else if (*s == "notWritten") {
        statuses.push_back(DrmCookieWrite::kNotWritten);
      } else {
        host.OnSurfaceCookiesWritten(*gen, *req_id, false, {});
        return true;
      }
    }
    host.OnSurfaceCookiesWritten(*gen, *req_id, true, std::move(statuses));
    return true;
  }

  if (method == "drmCookiesChanged") {
    const std::string* url = dict.FindString("url");
    const base::ListValue* list = dict.FindList("cookies");
    if (!url || url->empty() || !list) {
      return false;
    }
    std::vector<DrmCookieRecord> cookies;
    if (!ParseCookieList(*list, options, cookies)) {
      return true;
    }
    host.OnSurfaceCookiesChanged(*gen, *url, std::move(cookies));
    return true;
  }

  return false;
}

}  // namespace zan
