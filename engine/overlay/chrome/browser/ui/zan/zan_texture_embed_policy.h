#ifndef CHROME_BROWSER_UI_ZAN_ZAN_TEXTURE_EMBED_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_TEXTURE_EMBED_POLICY_H_

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>

#include "chrome/browser/ui/zan/zan_win_layout_policy.h"

namespace zan {

inline bool TextureTextInputSupported(bool pointer,
                                      bool capability,
                                      bool key,
                                      bool text,
                                      bool focus,
                                      bool ime) {
  return pointer && capability && key && text && focus && ime;
}

inline int TextureKeyMods(bool shift, bool ctrl, bool alt, bool win) {
  return shift | (ctrl << 1) | (alt << 2) | (win << 3);
}

// InputMethodWinBase also delivers WM_SYSCHAR through InsertChar.
inline constexpr bool ShouldInsertTextureChar(bool alt,
                                               bool ctrl,
                                               bool cmd,
                                               bool altgr) {
  return altgr || (!alt && !ctrl && !cmd);
}

enum class TextureKeyRoute {
  kBrowser,
  kCharacter,
  kKey,
  kPaste,
  kModifier,
  kIgnore
};
struct TextureKey {
  TextureKeyRoute route;
  int code = 0;

  bool SkipDefault(bool editable, bool composing, bool altgr) const {
    using R = TextureKeyRoute;
    return composing || altgr || route == R::kKey || route == R::kPaste ||
           (editable && route == R::kCharacter);
  }
  int InjectionMods(int mods) const {
    if (code == 40)
      return 0;  // WM_SYSKEYDOWN Alt+Right.
    return route == TextureKeyRoute::kPaste && mods == 1 ? 2 : mods;
  }
};

// win_app.c key_down and win_keys.h mods_now. The layout-specific printable
// value comes from MapVirtualKeyW; actual text comes only from the IME.
inline TextureKey RouteTextureKey(int vk,
                                  int mods,
                                  bool editable,
                                  bool composing,
                                  bool altgr,
                                  int ch,
                                  bool shortcut_recording = false) {
  using R = TextureKeyRoute;
  const bool shift = mods & 1;
  const bool ctrl = mods & 2;
  const bool alt = mods & 4;
  if (vk == 0x10 || vk == 0x11 || vk == 0x12)
    return {R::kModifier};
  if (altgr || vk == 0xe5)
    return {R::kCharacter};
  if (composing)
    return {R::kCharacter};
  if (!shortcut_recording) {
    if (alt && !ctrl) {
      if (vk == 0x73 || vk == 0x25 ||
          (!shift && (vk == 'D' || vk == 'F' || vk == 'E')))
        return {R::kBrowser};
      if (vk == 0x27)
        return {R::kKey, 40};
      return {R::kIgnore};
    }
    if (ShouldForwardChildHwndKeyToParent(vk, ctrl, alt, shift, alt) ||
        (ctrl && !alt && (vk == 0x21 || vk == 0x22 || vk == 0x73)))
      return {R::kBrowser};
    if (mods == 1 && vk == 0x2d)
      return {R::kPaste};
    if (ctrl && (shift || alt)) {
      // Leave accelerators unhandled before the printable-key fallback can
      // inject them into Invar. Ctrl+Shift+Z stays local for redo.
      const bool edit_key = vk == 'A' || vk == 'C' || vk == 'X' || vk == 'V';
      if (edit_key || (!alt && vk >= 'A' && vk < 'Z'))
        return {R::kIgnore};
    } else if (ctrl) {
      if (vk == 'V')
        return {R::kPaste};
      if (vk == 'A')
        return {R::kKey, 12};
      if (vk == 'C')
        return {R::kKey, 13};
      if (vk == 'X')
        return {R::kKey, 14};
    }
  }
  switch (vk) {
    case 0x08:
      return {R::kKey, 1};
    case 0x2e:
      return {R::kKey, 2};
    case 0x25:
      return {R::kKey, 3};
    case 0x27:
      return {R::kKey, 4};
    case 0x26:
      return {R::kKey, 5};
    case 0x28:
      return {R::kKey, 6};
    case 0x0d:
      return {R::kKey, 7};
    case 0x24:
      return {R::kKey, 8};
    case 0x23:
      return {R::kKey, 9};
    case 0x21:
      if (shortcut_recording || !editable)
        return {R::kKey, 15};
      break;
    case 0x22:
      if (shortcut_recording || !editable)
        return {R::kKey, 16};
      break;
    case 0x1b:
      return {R::kKey, 17};
    case 0x09:
      return {R::kKey, 18};
    case 0x2d:
      if (shortcut_recording)
        return {R::kKey, 41};
      break;
    case 0x5d:
      return {R::kKey, 54};
  }
  if (vk >= 0x70 && vk <= 0x7b)
    return {R::kKey, 42 + vk - 0x70};
  if ((shortcut_recording || ctrl || !editable) && ch >= 32) {
    if (ch >= 'A' && ch <= 'Z')
      ch += 'a' - 'A';
    return {R::kKey, 1000 + ch};
  }
  return {R::kCharacter};
}

struct TextureCaret {
  int x = 0, y = 0, w = 0, h = 0;
  bool operator==(const TextureCaret&) const = default;
};

inline TextureCaret TextureScreenCaret(int left,
                                       int top,
                                       double x,
                                       double y,
                                       double w,
                                       double h) {
  auto dip = [](double value) {
    return std::isfinite(value)
               ? static_cast<int>(std::lround(std::clamp(value, -1e8, 1e8)))
               : 0;
  };
  return {dip(left + (std::isfinite(x) ? x : 0)),
          dip(top + (std::isfinite(y) ? y : 0)), std::max(1, dip(w)),
          std::max(1, dip(h))};
}

// Mirrors Invar `hostapi::ime_action_*` (`0..7`).
inline constexpr int32_t kInvarImeActionNone = 0;
inline constexpr int32_t kInvarImeActionSearch = 1;
inline constexpr int32_t kInvarImeActionGo = 2;
inline constexpr int32_t kInvarImeActionNumber = 3;
inline constexpr int32_t kInvarImeActionSecret = 4;
inline constexpr int32_t kInvarImeActionEmail = 5;
inline constexpr int32_t kInvarImeActionPlain = 6;
inline constexpr int32_t kInvarImeActionDecimal = 7;

enum class TextureTextInputKind {
  kNone,
  kText,
  kSearch,
  kUrl,
  kNumber,
  kPassword,
  kEmail,
  kDecimal,
};

inline TextureTextInputKind MapInvarImeActionToInputKind(
    bool reports_text_input,
    int32_t ime_action) {
  if (!reports_text_input)
    return TextureTextInputKind::kNone;
  switch (ime_action) {
    case kInvarImeActionSearch:
      return TextureTextInputKind::kSearch;
    case kInvarImeActionGo:
      return TextureTextInputKind::kUrl;
    case kInvarImeActionNumber:
      return TextureTextInputKind::kNumber;
    case kInvarImeActionSecret:
      return TextureTextInputKind::kPassword;
    case kInvarImeActionEmail:
      return TextureTextInputKind::kEmail;
    case kInvarImeActionDecimal:
      return TextureTextInputKind::kDecimal;
    case kInvarImeActionNone:
    case kInvarImeActionPlain:
    default:
      return TextureTextInputKind::kText;
  }
}

inline bool ImeActionAllowsComposition(int32_t ime_action) {
  return ime_action != kInvarImeActionNumber &&
         ime_action != kInvarImeActionSecret &&
         ime_action != kInvarImeActionDecimal;
}

inline uint32_t TextureEmbedVkLparam(bool has_native_key_lparam,
                                     uint32_t native_lparam,
                                     uint32_t scan_code,
                                     bool alt_down,
                                     bool ctrl_down,
                                     bool altgr_down,
                                     bool is_repeat,
                                     bool is_up) {
  if (has_native_key_lparam)
    return native_lparam;
  uint32_t lp = 1u | ((scan_code & 0xFFu) << 16);
  if ((scan_code & 0xE000u) == 0xE000u)
    lp |= (1u << 24);
  if (alt_down && !ctrl_down && !altgr_down)
    lp |= (1u << 29);
  if (is_repeat || is_up)
    lp |= (1u << 30);
  if (is_up)
    lp |= (1u << 31);
  return lp;
}

// Matches Invar `packages/host/native/non_mod_keys.h` `mb_win_phys_key`.
inline uint32_t TextureEmbedPhysKey(uint32_t vk, uint32_t lparam) {
  const uint32_t sc = (lparam >> 16) & 0x1ffu;
  return sc ? sc : (0x10000u | vk);
}

// Matches Invar `packages/host/native/non_mod_keys.h` `mb_win_scancode_is_modifier`.
inline bool TextureEmbedScancodeIsModifier(uint32_t lparam) {
  switch ((lparam >> 16) & 0x1ffu) {
    case 0x02au:  // Left Shift
    case 0x036u:  // Right Shift
    case 0x136u:  // Right Shift (extended bit set on some drivers)
    case 0x01du:  // Left Control
    case 0x11du:  // Right Control
    case 0x038u:  // Left Alt
    case 0x138u:  // Right Alt (AltGr)
    case 0x15bu:  // Left Windows
    case 0x15cu:  // Right Windows
    case 0x03au:  // Caps Lock
    case 0x145u:  // Num Lock
    case 0x046u:  // Scroll Lock
      return true;
    default:
      return false;
  }
}

struct HeldPhysKey {
  uint32_t phys = 0;
  bool handle_up = false;
};

struct HeldPhysKeySet {
  static constexpr size_t kCap = 64;
  std::array<HeldPhysKey, kCap> entries{};
  size_t count = 0;

  void Clear() { count = 0; }

  void Record(uint32_t phys, bool handle_up) {
    if (phys == 0u)
      return;
    for (size_t i = 0; i < count; ++i) {
      if (entries[i].phys == phys) {
        entries[i].handle_up = entries[i].handle_up || handle_up;
        return;
      }
    }
    if (count < kCap) {
      entries[count++] = {phys, handle_up};
    } else {
      for (size_t i = 1; i < kCap; ++i)
        entries[i - 1] = entries[i];
      entries[kCap - 1] = {phys, handle_up};
    }
  }

  bool Take(uint32_t phys, bool* out_handle_up) {
    for (size_t i = 0; i < count; ++i) {
      if (entries[i].phys == phys) {
        if (out_handle_up)
          *out_handle_up = entries[i].handle_up;
        for (size_t j = i + 1; j < count; ++j)
          entries[j - 1] = entries[j];
        --count;
        return true;
      }
    }
    return false;
  }

  bool Contains(uint32_t phys) const {
    for (size_t i = 0; i < count; ++i) {
      if (entries[i].phys == phys)
        return true;
    }
    return false;
  }
};

struct TextureImeState {
  bool focused = false;
  bool active = false;
  int32_t ime_action = kInvarImeActionNone;
  TextureCaret caret;
  std::u16string marked;
  char16_t high = 0;
  std::array<int, 256> held{};
  HeldPhysKeySet held_phys;

  bool Begin(bool accepts_keyboard, bool view_focused) {
    return accepts_keyboard && view_focused && SetFocused(true);
  }

  bool ReportsTextInput() const { return focused && active; }

  TextureTextInputKind InputKind() const {
    return MapInvarImeActionToInputKind(ReportsTextInput(), ime_action);
  }

  bool AllowsImeComposition() const {
    return ReportsTextInput() && ImeActionAllowsComposition(ime_action);
  }

  bool SetFocused(bool value) {
    if (focused == value)
      return false;
    if (!value)
      *this = {};
    focused = value;
    return true;
  }

  bool HasCompositionAnchor(size_t index) const {
    return active && index < marked.size() && caret.h > 0;
  }

  template <typename InputMethod, typename Client>
  bool Detach(InputMethod* input, Client* client) {
    // Clear first: the input method may synchronously try to confirm the
    // old composition on detach. Invar cancels the mark on focus loss.
    if (!SetFocused(false))
      return false;
    if (input)
      input->DetachTextInputClient(client);
    return true;
  }

  struct Changes {
    bool type;
    bool bounds;
    bool canceled_composition;
  };
  Changes Update(bool editable,
                 TextureCaret next,
                 int32_t next_ime_action = kInvarImeActionNone) {
    if (!focused)
      return {false, false, false};
    const int32_t clamped_action =
        editable ? next_ime_action : kInvarImeActionNone;
    const TextureTextInputKind prev_kind = InputKind();
    const TextureTextInputKind next_kind =
        MapInvarImeActionToInputKind(editable, clamped_action);
    const bool next_composing_allowed =
        editable && ImeActionAllowsComposition(clamped_action);
    Changes changes{
        editable != active || next_kind != prev_kind,
        editable && (!active || next != caret),
        (!editable || !next_composing_allowed) && !marked.empty()};
    active = editable;
    ime_action = clamped_action;
    caret = editable ? next : TextureCaret{};
    // Preserve an in-flight UTF-16 high surrogate across routine SyncImeState
    // refreshes while staying in the same editable field; clear on field switch
    // or deactivation.
    if (!active || changes.type) {
      high = 0;
    }
    if (!active || !next_composing_allowed) {
      marked.clear();
    }
    return changes;
  }

  // WM_CHAR arrives one UTF-16 code unit at a time. Control characters
  // were already dispatched as keys. Never emit an unpaired surrogate.
  std::u16string Character(char16_t c) {
    char16_t prev = std::exchange(high, 0);
    if (!active || c < 32 || c == 127)
      return {};
    if (c >= 0xd800 && c <= 0xdbff) {
      high = c;
      return {};
    }
    if (c >= 0xdc00 && c <= 0xdfff)
      return prev ? std::u16string{prev, c} : std::u16string{};
    return {c};
  }

  struct Selection {
    int start;
    int length;
  };
  Selection Mark(const std::u16string& text, size_t start, size_t end) {
    if (!AllowsImeComposition())
      return {0, 0};
    high = 0;
    marked = text;
    size_t a = std::min({start, end, text.size()});
    size_t b = std::min(std::max(start, end), text.size());
    return {static_cast<int>(a), static_cast<int>(b - a)};
  }

  std::u16string TakeComposition() {
    high = 0;
    return std::exchange(marked, {});
  }
};

struct TextureVkDispatchResult {
  bool forwarded = false;
  bool set_handled = false;
  bool alive = true;
};

// Routes one Win32 key event through Invar's `mb_embed_inject_vk`:
// - Ordinary characters, AltGr keys, and keys during active IME composition
//   (`kCharacter` except `VK_PROCESSKEY`) never enter `inject_vk`, preventing
//   AltGr+A/C/X/V or composing Enter/Backspace from firing edit commands.
// - Every forwarded non-modifier key (including non-modifier `VK_PROCESSKEY`)
//   is tracked by its 9-bit hardware scancode+extended identity and released
//   on its matching key-up before shortcut/modifier routing can swallow it.
// - Zero `ime` members are accessed after `ops.InjectVk` returns so synchronous
//   view destruction inside the guest callback cannot UAF.
template <typename Ops>
inline TextureVkDispatchResult DispatchTextureVkKey(TextureImeState& ime,
                                                    uint32_t vk,
                                                    uint32_t lparam,
                                                    bool is_up,
                                                    TextureKeyRoute route,
                                                    Ops& ops) {
  TextureVkDispatchResult out;
  if (!ime.focused || vk == 0u || vk > 0xFEu)
    return out;
  constexpr uint32_t kVkProcessKey = 0xE5u;
  const bool is_process_key = (vk == kVkProcessKey);
  const bool was_composing = !ime.marked.empty();
  const uint32_t phys = TextureEmbedPhysKey(vk, lparam);

  bool handle_up = false;
  if (is_up) {
    const bool was_held = ime.held_phys.Take(phys, &handle_up);
    if (!was_held && route != TextureKeyRoute::kModifier)
      return out;
  } else if (is_process_key) {
    if (!TextureEmbedScancodeIsModifier(lparam))
      ime.held_phys.Record(phys, /*handle_up=*/false);
  } else if (route == TextureKeyRoute::kCharacter) {
    out.set_handled = was_composing;
    return out;
  } else if (route == TextureKeyRoute::kBrowser ||
             route == TextureKeyRoute::kIgnore) {
    return out;
  } else if (route != TextureKeyRoute::kModifier) {
    ime.held_phys.Record(phys, /*handle_up=*/true);
  }

  const int32_t consumed = ops.InjectVk(vk, lparam, is_up ? 1 : 0);
  out.forwarded = true;
  if (is_process_key) {
    out.set_handled = !is_up && was_composing;
  } else if (is_up) {
    out.set_handled = (consumed != 0) || handle_up;
  } else {
    out.set_handled = (consumed != 0);
  }
  out.alive = ops.IsAlive();
  return out;
}

inline std::u16string NormalizeTexturePaste(std::u16string text) {
  size_t out = 0;
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] != u'\r' || i + 1 == text.size() || text[i + 1] != u'\n')
      text[out++] = text[i];
  }
  text.resize(out);
  return text;
}

inline constexpr int kTextureSlotCount = 3;
inline constexpr int kMaxRecoveryAttempts = 3;

struct TextureRecoveryState {
  uint64_t context_epoch = 1;
  uint64_t last_lost_epoch = 0;
  uint64_t presentation_gen = 1;
  int consecutive_failures = 0;
  bool ever_presented = false;
  bool has_active_layer_resource = false;
  bool needs_rebind = false;
  bool halted = false;
};

inline int RecoveryBackoffMs(int attempt) {
  const int shift = (attempt > 1) ? (attempt - 1) : 0;
  return 100 << (shift < 3 ? shift : 3);
}

inline void InvalidatePendingPresentations(TextureRecoveryState& r) {
  r.has_active_layer_resource = false;
  ++r.presentation_gen;
}
inline void MarkPresentedForEpoch(TextureRecoveryState& r, uint64_t epoch, uint64_t pres_gen) {
  if (r.halted || r.needs_rebind || !r.has_active_layer_resource ||
      epoch != r.context_epoch || epoch == r.last_lost_epoch || pres_gen != r.presentation_gen) {
    return;
  }
  r.ever_presented = true;
  r.consecutive_failures = 0;
}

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

// Resolves a valid non-zero hardware adapter LUID for
// `mb_render_set_preferred_adapter_luid`. Returns false (and writes 0, 0) when
// hardware acceleration is disabled, SwiftShader is active, or the LUID is not
// yet populated so we never pin an invalid/zero adapter.
inline bool ResolvePreferredAdapterLuid(const LuidSnapshot& snap,
                                        uint32_t* out_low,
                                        int32_t* out_high) {
  if (IsValidHardwareLuid(snap)) {
    if (out_low) *out_low = snap.low;
    if (out_high) *out_high = snap.high;
    return true;
  }
  if (out_low) *out_low = 0u;
  if (out_high) *out_high = 0;
  return false;
}

// Deduplicates process-wide `mb_render_set_preferred_adapter_luid` writes so
// repeated loads or multiple views on the same adapter never re-invoke the
// setter and never clear Invar's 5-minute degraded-adapter cooldown.
struct PreferredAdapterLuidGate {
  bool applied = false;
  uint32_t last_low = 0u;
  int32_t last_high = 0;

  bool ShouldApply(const LuidSnapshot& snap,
                   uint32_t* out_low,
                   int32_t* out_high) {
    uint32_t low = 0u;
    int32_t high = 0;
    if (!ResolvePreferredAdapterLuid(snap, &low, &high)) {
      if (out_low) *out_low = 0u;
      if (out_high) *out_high = 0;
      return false;
    }
    if (applied && last_low == low && last_high == high) {
      if (out_low) *out_low = low;
      if (out_high) *out_high = high;
      return false;
    }
    applied = true;
    last_low = low;
    last_high = high;
    if (out_low) *out_low = low;
    if (out_high) *out_high = high;
    return true;
  }
};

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

// Move-only RAII lease for one in-flight DXGI shared-texture frame.
// Non-copyable, move-constructible only, and intentionally exposes NO early
// `release()` / `reset()` method: the Invar slot is returned and the
// SharedImage handle drops strictly in `~SlotLease()`.
template <typename SharedImageHandle, typename ReleaseFn>
class SlotLease {
 public:
  SlotLease(SharedImageHandle si, TextureFrameQuad quad, ReleaseFn release_fn)
      : si_(std::move(si)),
        quad_(quad),
        release_fn_(std::move(release_fn)),
        armed_(true) {}
  SlotLease(const SlotLease&) = delete;
  SlotLease& operator=(const SlotLease&) = delete;
  SlotLease& operator=(SlotLease&&) = delete;
  SlotLease(SlotLease&& other) noexcept
      : si_(std::move(other.si_)),
        quad_(other.quad_),
        release_fn_(std::move(other.release_fn_)),
        armed_(other.armed_) {
    other.armed_ = false;
  }
  ~SlotLease() {
    if (armed_) {
      armed_ = false;
      release_fn_(quad_);
    }
  }

  const TextureFrameQuad& quad() const { return quad_; }

 private:
  SharedImageHandle si_;
  TextureFrameQuad quad_;
  ReleaseFn release_fn_;
  bool armed_ = false;
};

// Permanently halts the surface, retiring all cached slots, stopping any timer,
// and immediately releasing the provider ref so halted views hold no provider.
template <typename SharedImageHandle, typename LossOps>
void HaltTextureSurface(TextureSlotCache<SharedImageHandle>& cache,
                        TextureRecoveryState& r, LossOps& ops) {
  r.halted = true;
  r.needs_rebind = false;
  InvalidatePendingPresentations(r);
  cache.Retire();
  ops.StopRecoveryTimer();
  ops.UnbindLostProvider();
}

// Deduplicated context-loss handler for `lost_epoch`:
// - Ignores stale epochs (`lost_epoch != context_epoch`) and duplicate loss
//   signals within the same epoch (`last_lost_epoch == lost_epoch`).
// - Drops cached SIs and releases the lost provider + detaches old Invar surface
//   immediately so in-flight `SlotLease`s tear down once last holder drops.
// - Halts permanently if never presented or `consecutive_failures >= 3`;
//   otherwise arms bounded backoff recovery via the single `OneShotTimer`.
template <typename SharedImageHandle, typename LossOps>
bool HandleContextLostForEpoch(TextureSlotCache<SharedImageHandle>& cache,
                               TextureRecoveryState& r, uint64_t lost_epoch,
                               LossOps& ops) {
  if (r.halted || lost_epoch != r.context_epoch ||
      r.last_lost_epoch == lost_epoch) {
    return false;
  }
  r.last_lost_epoch = lost_epoch;
  InvalidatePendingPresentations(r);
  cache.Clear();
  ++r.consecutive_failures;
  if (!r.ever_presented || r.consecutive_failures >= kMaxRecoveryAttempts) {
    HaltTextureSurface(cache, r, ops);
    return false;
  }
  r.needs_rebind = true;
  ops.UnbindLostProvider();
  ops.StartRecoveryTimer(RecoveryBackoffMs(r.consecutive_failures));
  return true;
}

// Bounded recovery attempt (driven ONLY by the single `OneShotTimer`):
// Binds new provider FIRST, verifies Chromium active GPU LUID, and attaches a
// fresh Invar texture surface with a new 3-slot ring (`AttachWithLuid`).
template <typename SharedImageHandle, typename RebindOps>
bool AttemptBoundedRecovery(TextureSlotCache<SharedImageHandle>& cache,
                            TextureRecoveryState& r, RebindOps& ops) {
  if (r.halted || !r.needs_rebind) return false;
  ops.StopRecoveryTimer();
  if (BindAndVerifyAdapterBeforeAttach(ops)) {
    ++r.context_epoch;
    r.needs_rebind = false;
    ops.RequestInvarRedraw();
    return true;
  }
  ++r.consecutive_failures;
  if (r.consecutive_failures >= kMaxRecoveryAttempts) {
    HaltTextureSurface(cache, r, ops);
    return false;
  }
  ops.StartRecoveryTimer(RecoveryBackoffMs(r.consecutive_failures));
  return false;
}

// Handles Viz release_cb for PR-b + PR-c:
// - `is_lost == true`: never return writable slot, destroy `si` at scope exit;
//   cross-epoch stale `is_lost` is ignored; current-epoch `is_lost` routes into
//   `HandleContextLostForEpoch` (or retires when `recovery == nullptr`).
// - `cache && cache->retired`: already retired, never return writable slot.
// - Otherwise constructs move-only `SlotLease` and hands to `SignalSyncToken`
//   or lets `~SlotLease()` return the slot synchronously on scope exit.
template <typename SharedImageHandle, typename ReleaseFn, typename DeferOps>
void CompleteOrDeferTextureRelease(TextureSlotCache<SharedImageHandle>* cache,
                                   SharedImageHandle si,
                                   const TextureFrameQuad& q,
                                   bool has_sync_token, bool is_lost,
                                   ReleaseFn release_fn, DeferOps& ops,
                                   TextureRecoveryState* recovery = nullptr,
                                   uint64_t submitted_epoch = 0) {
  if (is_lost) {
    if (cache && recovery) {
      HandleContextLostForEpoch(*cache, *recovery, submitted_epoch, ops);
    } else if (cache) {
      const bool first_retire = !cache->retired;
      cache->Retire();
      if (first_retire) ops.OnRetiredAfterLost();
    }
    return;
  }
  if (cache && cache->retired) return;
  SlotLease<SharedImageHandle, ReleaseFn> lease(std::move(si), q,
                                                std::move(release_fn));
  if (has_sync_token && ops.CanSignalSyncToken()) {
    ops.SignalSyncToken(std::move(lease));
  }
}

struct TexturePixelSize {
  int32_t w = 1;
  int32_t h = 1;
  bool operator==(const TexturePixelSize&) const = default;
};

// Computes physical backing pixel size for a logical DIP rect at `scale`.
// Uses ceiling (with 1e-6 epsilon for exact binary-float multiples) so
// fractional DPIs (125%, 150%, 175%) never under-allocate by 1 physical pixel
// and leave a sub-pixel edge gap between the texture quad and shadow frame.
inline TexturePixelSize ComputeTextureBackingSizePx(int dip_w,
                                                    int dip_h,
                                                    double scale) {
  const double s = (scale > 0.0) ? scale : 1.0;
  auto to_px = [s](int dip) -> int32_t {
    if (dip <= 0) return 1;
    return std::max<int32_t>(
        1, static_cast<int32_t>(std::ceil(static_cast<double>(dip) * s - 1e-6)));
  };
  return {to_px(dip_w), to_px(dip_h)};
}

inline constexpr int kFirstFrameTimeoutMs = 1500;

inline void ResetRecoveryForDetach(TextureRecoveryState& r) {
  InvalidatePendingPresentations(r);
  ++r.context_epoch;
  r.needs_rebind = false;
}

template <typename SharedImageHandle, typename HaltOps>
inline bool HandleFirstFrameImportFailure(
    TextureSlotCache<SharedImageHandle>& cache,
    TextureRecoveryState& r,
    HaltOps& ops) {
  if (r.ever_presented || r.halted || r.needs_rebind) return false;
  HaltTextureSurface(cache, r, ops);
  return true;
}

template <typename SharedImageHandle, typename HaltOps>
inline bool HandleFirstFrameTimeout(TextureSlotCache<SharedImageHandle>& cache,
                                    TextureRecoveryState& r,
                                    HaltOps& ops) {
  if (r.has_active_layer_resource || r.halted || r.needs_rebind) return false;
  HaltTextureSurface(cache, r, ops);
  return true;
}

// Presentation plan for the Windows docked and floating sidebar:
// - When `switch_enabled == false`, always keeps the legacy path untouched.
// - During `texture_recovering`, recovery timer exclusively owns re-attach
//   (`should_attach_texture == false`).
// - Legacy HWND stays visible until `texture_has_frame == true` (no blank card
//   on first attach, late first frame, missing first frame, or recovery gap).
// - When flying out on the texture path, card corner radii match shadow radii
//   1:1 with `fast_rounded_corner = true` so only the card is clipped while
//   `ShadowFrameView` paints the shadow outside the clip at identical bounds.
struct FlyoutTexturePresentationPlan {
  bool use_texture_view = false;
  bool should_attach_texture = false;
  bool show_texture_view = false;
  bool show_legacy_host = true;
  int card_top_radius_dip = 0;
  int card_bottom_radius_dip = 0;
  bool fast_rounded_corner = false;
  int shadow_top_radius_dip = 0;
  int shadow_bottom_radius_dip = 0;
};

enum class EmptyNtpPresentation { kNone, kTexture, kLegacyHwnd };

inline EmptyNtpPresentation ResolveEmptyNtpPresentation(
    bool switch_enabled,
    bool has_text_input_support,
    bool texture_fallback,
    bool can_mount = true) {
  if (!can_mount) {
    return EmptyNtpPresentation::kNone;
  }
  return switch_enabled && has_text_input_support && !texture_fallback
             ? EmptyNtpPresentation::kTexture
             : EmptyNtpPresentation::kLegacyHwnd;
}

inline FlyoutTexturePresentationPlan ResolveFlyoutTexturePresentation(
    bool switch_enabled,
    bool flyout_active,
    bool has_non_empty_bounds,
    bool texture_attached,
    bool texture_fallback,
    int top_radius_dip,
    int bottom_radius_dip,
    int min_flyout_radius_dip = 8,
    bool texture_has_frame = false,
    bool texture_recovering = false,
    bool native_page_visible = false,
    bool allow_docked_texture = false,
    bool has_text_input_support = true,
    bool docking_flyout_active = false) {
  FlyoutTexturePresentationPlan plan;
  if (flyout_active) {
    const int min_r = (std::max)(0, min_flyout_radius_dip);
    plan.shadow_top_radius_dip = (std::max)(top_radius_dip, min_r);
    plan.shadow_bottom_radius_dip = (std::max)(bottom_radius_dip, min_r);
  } else if (docking_flyout_active) {
    plan.shadow_top_radius_dip = top_radius_dip > 0 ? top_radius_dip : 0;
    plan.shadow_bottom_radius_dip =
        bottom_radius_dip > 0 ? bottom_radius_dip : 0;
  }
  // A Views texture cannot sit above the empty page's native input HWND.
  // Keep the sidebar on its native sibling while that page is mounted.
  if (!switch_enabled || !has_text_input_support || texture_fallback ||
      native_page_visible ||
      (!flyout_active && !docking_flyout_active && !allow_docked_texture)) {
    return plan;
  }
  const bool has_lifecycle = texture_attached || texture_recovering;
  plan.use_texture_view = has_lifecycle || has_non_empty_bounds;
  plan.should_attach_texture =
      !texture_attached && !texture_recovering && has_non_empty_bounds;
  plan.show_texture_view = texture_attached;
  const bool handoff_ready =
      texture_attached && texture_has_frame && !texture_recovering;
  plan.show_legacy_host = !handoff_ready;
  if (plan.show_texture_view) {
    plan.card_top_radius_dip = plan.shadow_top_radius_dip;
    plan.card_bottom_radius_dip = plan.shadow_bottom_radius_dip;
    plan.fast_rounded_corner =
        plan.card_top_radius_dip > 0 || plan.card_bottom_radius_dip > 0;
  }
  return plan;
}

// Tracks effective drawn visibility (self AND ancestors) so a texture view
// whose own `GetVisible()` stays true while an ancestor (`ZanShellView`) is
// hidden never pushes snapshots or kicks VSync until actually drawn again.
struct TextureVisibilityGate {
  bool effective_visible = false;
  bool snapshot_dirty = false;

  bool OnSnapshotPushed(bool attached) {
    if (!attached || !effective_visible) {
      snapshot_dirty = true;
      return false;
    }
    snapshot_dirty = false;
    return true;
  }

  bool OnVisibilityChanged(bool is_drawn, bool attached, bool has_snapshot) {
    effective_visible = is_drawn;
    if (!effective_visible || !attached) {
      return false;
    }
    if (snapshot_dirty && has_snapshot) {
      snapshot_dirty = false;
      return true;
    }
    return false;
  }
};

// ============================================================================
// PR-e: Pointer / wheel / cursor / capture policy for headless texture views.
// Matches Invar `packages/host/native/win_app.c` (`pointer_by`, `wheel`,
// `cursor_name`, `mb_embed_inject_pointer`, `mb_embed_inject_wheel`).
// ============================================================================

inline constexpr int32_t kInvarPointerDown = 0;
inline constexpr int32_t kInvarPointerMove = 1;
inline constexpr int32_t kInvarPointerUp = 2;
inline constexpr int32_t kInvarPointerCancel = 3;
inline constexpr int32_t kInvarPointerLeave = 7;

inline constexpr int32_t kInvarButtonPrimary = 0;
inline constexpr int32_t kInvarButtonSecondary = 2;
inline constexpr int32_t kInvarButtonMiddle = 3;

inline constexpr int32_t kInvarCursorDefault = 0;
inline constexpr int32_t kInvarCursorHand = 1;
inline constexpr int32_t kInvarCursorIBeam = 2;
inline constexpr int32_t kInvarCursorSizeWE = 3;
inline constexpr int32_t kInvarCursorSizeNS = 4;
inline constexpr int32_t kInvarCursorSizeAll = 5;
inline constexpr int32_t kInvarCursorGrabbing = 6;
inline constexpr int32_t kInvarCursorCross = 7;
inline constexpr int32_t kInvarCursorNotAllowed = 8;
inline constexpr int32_t kInvarCursorSizeNWSE = 9;
inline constexpr int32_t kInvarCursorSizeNESW = 10;

inline constexpr uint32_t kWinWheelPageScroll = 0xFFFFFFFFu;

inline bool IsTextureHostEligibleForAttach(bool interactive,
                                           bool has_texture_support,
                                           bool has_input_support) {
  return interactive ? (has_texture_support && has_input_support)
                     : has_texture_support;
}

inline int32_t MapChangedButtonFlagsToInvar(int changed_button_flags,
                                            int left_flag,
                                            int right_flag,
                                            int middle_flag) {
  if (changed_button_flags & left_flag) return kInvarButtonPrimary;
  if (changed_button_flags & right_flag) return kInvarButtonSecondary;
  if (changed_button_flags & middle_flag) return kInvarButtonMiddle;
  return -1;
}

inline int32_t NormalizeInvarCursorKind(int32_t kind) {
  return (kind >= kInvarCursorDefault && kind <= kInvarCursorSizeNESW)
             ? kind
             : kInvarCursorDefault;
}

struct InvarWheelParams {
  double dx = 0.0;
  double dy = 0.0;
  int32_t mods = 4;  // phase 4 (discrete eased wheel), 0 modifiers.
};

// Converts Chromium `ui::MouseWheelEvent` offsets (±120 per notch on Windows),
// modifier flags, and Windows `SPI_GETWHEELSCROLLLINES` (`wheel_scroll_lines`,
// with `0xFFFFFFFF` = `WHEEL_PAGESCROLL` -> 20 lines) into Invar
// `mb_embed_inject_wheel` deltas and `4 | (mods << 4)` bitmask, matching
// Invar `packages/host/native/win_app.c:1581-1594`.
inline InvarWheelParams TranslateWheelEventToInvar(
    int x_offset,
    int y_offset,
    bool shift,
    bool ctrl,
    bool alt,
    uint32_t wheel_scroll_lines = 3u) {
  const uint32_t eff_lines =
      (wheel_scroll_lines == kWinWheelPageScroll) ? 20u : wheel_scroll_lines;
  const double scale =
      (static_cast<double>(eff_lines) * (100.0 / 3.0)) / 120.0;
  const int32_t mod_bits =
      (shift ? 1 : 0) | (ctrl ? 2 : 0) | (alt ? 4 : 0);
  InvarWheelParams out;
  out.mods = 4 | (mod_bits << 4);
  const double d_x = static_cast<double>(x_offset) * scale;
  const double d_y = static_cast<double>(y_offset) * scale;
  // Shift turns a vertical mouse wheel sideways with negated delta
  // (`win_app.c:1592`); native horizontal wheel keeps positive sign (`+d_x`),
  // while vertical wheel negates (`-d_y`).
  if (x_offset == 0 && y_offset != 0 && shift) {
    out.dx = -d_y;
    out.dy = 0.0;
  } else {
    out.dx = d_x;
    out.dy = -d_y;
  }
  return out;
}

struct InvarPointerEvent {
  int32_t kind = kInvarPointerMove;
  double x = 0.0;
  double y = 0.0;
  int32_t button = kInvarButtonPrimary;
};

// Tracks held pointer buttons and hover state so capture loss, hide, or detach
// deterministically cancels every held button and never leaves Invar stuck in
// a pressed/drag-resize state.
struct TexturePointerState {
  uint8_t pressed_mask = 0;
  bool hovered = false;

  static uint8_t ButtonBit(int32_t button) {
    switch (button) {
      case kInvarButtonPrimary:
        return 1u << 0;
      case kInvarButtonSecondary:
        return 1u << 1;
      case kInvarButtonMiddle:
        return 1u << 2;
      default:
        return 0;
    }
  }

  bool OnDown(int32_t button, double x, double y, InvarPointerEvent* out) {
    const uint8_t bit = ButtonBit(button);
    if (bit == 0) return false;
    pressed_mask |= bit;
    hovered = true;
    *out = {kInvarPointerDown, x, y, button};
    return true;
  }

  InvarPointerEvent OnMove(double x, double y) {
    hovered = true;
    return {kInvarPointerMove, x, y, kInvarButtonPrimary};
  }

  bool OnUp(int32_t button, double x, double y, InvarPointerEvent* out) {
    const uint8_t bit = ButtonBit(button);
    if (bit == 0 || (pressed_mask & bit) == 0) return false;
    pressed_mask &= static_cast<uint8_t>(~bit);
    *out = {kInvarPointerUp, x, y, button};
    return true;
  }

  bool OnExited(InvarPointerEvent* out) {
    // Do not emit leave while a button is held (e.g. dragging sidebar width
    // past the card edge).
    if (pressed_mask != 0 || !hovered) return false;
    hovered = false;
    *out = {kInvarPointerLeave, -1.0, -1.0, kInvarButtonPrimary};
    return true;
  }

  template <typename EmitFn>
  void CancelAllAndLeave(EmitFn&& emit) {
    constexpr int32_t kButtons[3] = {
        kInvarButtonPrimary, kInvarButtonSecondary, kInvarButtonMiddle};
    for (int32_t btn : kButtons) {
      const uint8_t bit = ButtonBit(btn);
      if (pressed_mask & bit) {
        pressed_mask &= static_cast<uint8_t>(~bit);
        emit(InvarPointerEvent{kInvarPointerCancel, -1.0, -1.0, btn});
      }
    }
    if (hovered) {
      hovered = false;
      emit(InvarPointerEvent{kInvarPointerLeave, -1.0, -1.0, kInvarButtonPrimary});
    }
  }
};

}  // namespace zan
#endif  // CHROME_BROWSER_UI_ZAN_ZAN_TEXTURE_EMBED_POLICY_H_
