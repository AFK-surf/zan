#ifndef CHROME_BROWSER_UI_ZAN_ZAN_DRM_CONTAINER_PARTITION_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_DRM_CONTAINER_PARTITION_H_

#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>

#include "chrome/browser/ui/zan/zan_drm_tab_policy.h"

namespace zan {

// Where a Mixed DRM Tab container keeps its cookies and site data, the same
// rule on every platform (the name is the system engine's store or partition
// name): a Profile's containers share one store that is kept on the device,
// and every container of an incognito or unknown Profile has a store of its
// own that is never kept, so nothing of one reaches another.

// The partition a Profile's container keeps its cookies in. Only
// [A-Za-z0-9_-] of the id are kept as they are; every other byte is written
// as `.XX`, so two ids never share a partition.
inline std::string DrmContainerPartitionForProfile(std::string_view profile_id) {
  static constexpr std::string_view kHex = "0123456789abcdef";
  std::string out = "zan-drm-profile-";
  for (const char c : profile_id) {
    const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                       (c >= '0' && c <= '9') || c == '_' || c == '-';
    if (plain) {
      out.push_back(c);
    } else {
      const auto byte = static_cast<unsigned char>(c);
      out.push_back('.');
      out.push_back(kHex[byte >> 4]);
      out.push_back(kHex[byte & 0xF]);
    }
  }
  return out;
}

struct DrmContainerPartition {
  std::string name;
  bool persistent = false;
};

// Asked once for a container, when it is opened. A store that is not kept
// gets a name this function gives to no other call in the life of the
// process, so a store one container still has open, or left behind, is never
// the store another opens: the number is taken here, not passed in.
inline DrmContainerPartition DrmContainerPartitionFor(
    const DrmStoragePolicy& storage) {
  // Kept only for a Profile that is known and not incognito.
  if (storage.persistent && !storage.profile_storage_id.empty()) {
    return {DrmContainerPartitionForProfile(storage.profile_storage_id), true};
  }
  static std::atomic<uint64_t> last{0};
  return {"zan-drm-private-" + std::to_string(++last), false};
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_DRM_CONTAINER_PARTITION_H_
