#ifndef CHROME_BROWSER_UI_ZAN_ZAN_TEXTURE_EMBED_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_TEXTURE_EMBED_POLICY_H_

#include <array>
#include <cstdint>
#include <utility>

namespace zan {

inline constexpr int kTextureSlotCount = 3;

struct TextureFrameQuad {
  int32_t surface_id = 0, slot_idx = -1;
  uint64_t gen = 0, frame_serial = 0;
};

struct TextureFrameDesc {
  int32_t surface_id = 0, slot_idx = -1;
  uintptr_t nt_handle = 0;
  uint64_t gen = 0;
  int32_t pixel_w = 0, pixel_h = 0;
  uint64_t frame_serial = 0;
  int32_t dip_w = 0, dip_h = 0;
};

struct LuidSnapshot {
  bool hardware_enabled = false, uses_swiftshader = false;
  uint32_t low = 0;
  int32_t high = 0;
};

inline bool IsValidHardwareLuid(const LuidSnapshot& s) {
  return s.hardware_enabled && !s.uses_swiftshader &&
         !(s.low == 0u && s.high == 0);
}

// Bind RasterContextProvider first, then read and verify Chromium's active LUID
// before attaching Invar, so an adapter switch inside Bind cannot slip past.
template <typename AttachOps>
bool BindAndVerifyAdapterBeforeAttach(AttachOps& ops) {
  ops.BindContextProvider();
  if (!ops.IsContextReady()) { ops.UnbindContextProvider(); return false; }
  const LuidSnapshot luid = ops.QueryChromiumLuid();
  if (!IsValidHardwareLuid(luid) || !ops.AttachWithLuid(luid.low, luid.high)) {
    ops.UnbindContextProvider();
    return false;
  }
  return true;
}

template <typename SharedImageHandle>
struct TextureSlotCache {
  struct Slot { SharedImageHandle si{}; uint64_t gen = 0; int32_t pw = 0, ph = 0; };
  std::array<Slot, kTextureSlotCount> slots{};
  bool retired = false;

  bool Matches(int idx, uint64_t gen, int32_t pw, int32_t ph) const {
    const Slot& s = slots[static_cast<size_t>(idx)];
    return static_cast<bool>(s.si) && s.gen == gen && s.pw == pw && s.ph == ph;
  }
  void Clear() { for (auto& s : slots) s = Slot{}; }
  void Retire() { retired = true; Clear(); }
};

// Handles one Invar frame; triggers SubmitAndSchedulePaint ONLY on new frames.
template <typename SharedImageHandle, typename FrameOps>
bool HandleTextureFrameReady(TextureSlotCache<SharedImageHandle>& cache,
                             const TextureFrameDesc& f, FrameOps& ops) {
  if (cache.retired) return false;
  const TextureFrameQuad q{f.surface_id, f.slot_idx, f.gen, f.frame_serial};
  if (f.slot_idx < 0 || f.slot_idx >= kTextureSlotCount || f.pixel_w <= 0 ||
      f.pixel_h <= 0 || f.dip_w <= 0 || f.dip_h <= 0 || f.nt_handle == 0 ||
      !ops.IsContextReady()) {
    ops.ReleaseInvarSlot(q);
    return false;
  }
  auto& slot = cache.slots[static_cast<size_t>(f.slot_idx)];
  if (!cache.Matches(f.slot_idx, f.gen, f.pixel_w, f.pixel_h)) {
    slot = {};
    auto si = ops.ImportSharedTexture(f.nt_handle, f.pixel_w, f.pixel_h);
    if (!si) { ops.ReleaseInvarSlot(q); return false; }
    slot = {std::move(si), f.gen, f.pixel_w, f.pixel_h};
  }
  ops.SubmitAndSchedulePaint(slot.si, q, f.dip_w, f.dip_h);
  return true;
}

// Handles Viz release_cb for PR-a: a lost resource (`is_lost == true`) must
// only be destroyed — never returned as writable and never reused.
template <typename SharedImageHandle, typename ReleaseOps>
void HandleTextureResourceReleased(TextureSlotCache<SharedImageHandle>& cache,
                                   const TextureFrameQuad& q,
                                   bool is_lost, ReleaseOps& ops) {
  if (is_lost) {
    const bool first_retire = !cache.retired;
    cache.Retire();
    if (first_retire) ops.OnRetiredAfterLost();
    return;
  }
  if (cache.retired) return;
  ops.ReleaseInvarSlot(q);
}

}  // namespace zan
#endif  // CHROME_BROWSER_UI_ZAN_ZAN_TEXTURE_EMBED_POLICY_H_
