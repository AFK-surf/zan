#ifndef CHROME_BROWSER_UI_ZAN_ZAN_FAVICON_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_FAVICON_POLICY_H_

#include <cstddef>
#include <cstdint>
#include <deque>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace zan {

// Normalizes an HTTP(S) URL or web hostname into the exact canonical site-icon
// key expected by `proto::favicon_host_key` in `ui/packages/proto/favicon.pion`
// (lowercased host without scheme, path/query/fragment, userinfo, port,
// trailing dots, or leading `www.` when longer than 4 chars). Returns empty for
// non-HTTP(S) schemes (e.g. `chrome://`, `about:`, `data:`, `file://`).
inline std::string NormalizeFaviconHostKey(std::string_view input) {
  while (!input.empty() && (input.front() == ' ' || input.front() == '\t' ||
                            input.front() == '\r' || input.front() == '\n')) {
    input.remove_prefix(1);
  }
  while (!input.empty() && (input.back() == ' ' || input.back() == '\t' ||
                            input.back() == '\r' || input.back() == '\n')) {
    input.remove_suffix(1);
  }
  if (input.empty()) {
    return std::string();
  }

  std::string_view h = input;
  const size_t sch = h.find("://");
  if (sch != std::string_view::npos) {
    std::string scheme;
    scheme.reserve(sch);
    for (size_t i = 0; i < sch; ++i) {
      const unsigned char c = static_cast<unsigned char>(h[i]);
      scheme.push_back(
          static_cast<char>((c >= 'A' && c <= 'Z') ? (c + 32) : c));
    }
    if (scheme != "http" && scheme != "https") {
      return std::string();
    }
    h.remove_prefix(sch + 3);
  }

  const size_t cut = h.find_first_of("/?#");
  if (cut != std::string_view::npos) {
    h = h.substr(0, cut);
  }
  const size_t at = h.rfind('@');
  if (at != std::string_view::npos) {
    h.remove_prefix(at + 1);
  }
  if (!h.empty() && h.front() == '[') {
    const size_t close = h.find(']');
    if (close != std::string_view::npos) {
      h = h.substr(0, close + 1);
    }
  } else {
    const size_t colon = h.find(':');
    if (colon != std::string_view::npos) {
      // Without an explicit `http(s)://` scheme, a non-numeric suffix after `:`
      // indicates a non-HTTP scheme such as `about:blank`, `data:...`, or
      // `javascript:...` rather than a `host:port` pair.
      if (sch == std::string_view::npos) {
        const std::string_view suffix = h.substr(colon + 1);
        if (suffix.empty()) {
          return std::string();
        }
        for (char c : suffix) {
          if (c < '0' || c > '9') {
            return std::string();
          }
        }
      }
      h = h.substr(0, colon);
    }
  }
  while (!h.empty() && h.back() == '.') {
    h.remove_suffix(1);
  }
  if (h.empty()) {
    return std::string();
  }

  std::string out;
  out.reserve(h.size());
  for (char ch : h) {
    const unsigned char c = static_cast<unsigned char>(ch);
    out.push_back(static_cast<char>((c >= 'A' && c <= 'Z') ? (c + 32) : c));
  }
  if (out.size() > 4 && out.compare(0, 4, "www.") == 0) {
    out.erase(0, 4);
  }
  return out;
}

// Builds the wire/cache key isolating favicons by Profile / OTR scope.
// Uses ASCII Unit Separator (0x1F) so Pion splits scope and already-normalized
// host without running `www.` normalization a second time.
inline std::string MakeScopedFaviconKey(std::string_view scope,
                                        std::string_view normalized_host) {
  if (normalized_host.empty()) {
    return std::string();
  }
  if (scope.empty()) {
    return std::string(normalized_host);
  }
  std::string out;
  out.reserve(scope.size() + 1 + normalized_host.size());
  out.append(scope);
  out.push_back('\x1f');
  out.append(normalized_host);
  return out;
}

// 64-bit FNV-1a lowercase hex digest matching `proto::favicon_hash` in
// `ui/packages/proto/favicon.pion` byte-for-byte.
inline std::string ComputeFaviconHash64Hex(std::span<const uint8_t> bytes) {
  uint64_t h = 0xCBF29CE484222325ull;
  for (uint8_t b : bytes) {
    h ^= static_cast<uint64_t>(b);
    h *= 0x100000001B3ull;
  }
  std::string out(16, '0');
  for (int i = 15; i >= 0; --i) {
    const uint8_t nibble = static_cast<uint8_t>(h & 0xFu);
    out[static_cast<size_t>(i)] =
        static_cast<char>(nibble < 10u ? ('0' + nibble) : ('a' + (nibble - 10u)));
    h >>= 4;
  }
  return out;
}

inline constexpr size_t kMaxFaviconCacheEntries = 512;

// Exact 512-entry FIFO deduplication map mirroring Pion's `fav_order` in
// `ui/packages/shell_ui/favicon_tile.pion` 1:1 so C++ never considers a host
// cached after Pion has evicted it.
template <size_t kMaxEntries = kMaxFaviconCacheEntries>
class FaviconFifoMapT {
 public:
  bool Contains(const std::string& key) const {
    return hash_by_key_.contains(key);
  }

  bool Matches(const std::string& key, std::string_view hash_hex) const {
    auto it = hash_by_key_.find(key);
    return it != hash_by_key_.end() && it->second == hash_hex;
  }

  // Records `key -> hash_hex` and returns true iff the caller should push over
  // the C ABI. Updating an existing key preserves its original FIFO slot
  // (matching Pion's `fav_put_internal`).
  bool RecordAndShouldPush(const std::string& key,
                           const std::string& hash_hex,
                           bool overwrite_existing) {
    if (key.empty() || hash_hex.empty()) {
      return false;
    }
    auto it = hash_by_key_.find(key);
    if (it != hash_by_key_.end()) {
      if (!overwrite_existing || it->second == hash_hex) {
        return false;
      }
      it->second = hash_hex;
      return true;
    }
    while (order_.size() >= kMaxEntries) {
      std::string oldest = std::move(order_.front());
      order_.pop_front();
      hash_by_key_.erase(oldest);
    }
    order_.push_back(key);
    hash_by_key_[key] = hash_hex;
    return true;
  }

  void ErasePrefix(std::string_view prefix) {
    for (auto it = hash_by_key_.begin(); it != hash_by_key_.end();) {
      if (it->first.starts_with(prefix)) {
        it = hash_by_key_.erase(it);
      } else {
        ++it;
      }
    }
    std::erase_if(order_,
                  [&](const std::string& k) { return k.starts_with(prefix); });
  }

  size_t size() const { return hash_by_key_.size(); }

 private:
  std::unordered_map<std::string, std::string> hash_by_key_;
  std::deque<std::string> order_;
};

using FaviconFifoMap = FaviconFifoMapT<>;

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_FAVICON_POLICY_H_
