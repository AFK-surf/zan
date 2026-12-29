// Copyright 2026 The Zan Authors. All rights reserved.
// Pure C++20 attach/clear_bg policy for Windows Remote GPU surfaces.
#ifndef ZAN_UI_NATIVE_ZAN_REMOTE_WIN_ATTACH_POLICY_H_
#define ZAN_UI_NATIVE_ZAN_REMOTE_WIN_ATTACH_POLICY_H_

#include <string_view>

namespace zan {

// Windows Remote sidebar always composites onto a transparent premultiplied
// ui::Layer (zan_remote_gpu_win.cc). Legacy hosts (including v0.6.6) still
// pass clear=0 from the retired HWND era, which cleared shadowRoom and
// unpin-collapse regions to opaque white instead of transparent.
constexpr int ResolveWinRemoteEffectiveClearBg(std::string_view kind,
                                               int requested_clear) {
  return kind == "sidebar" ? 1 : requested_clear;
}

constexpr int NormalizeWinRemoteClearBgFlag(int effective_clear) {
  return effective_clear == 1 ? 1 : 0;
}

constexpr bool WinRemoteAllowsBackdropRect(int clear_bg_flag,
                                           double width,
                                           double height) {
  if (!(width > 0.0 && height > 0.0)) return true;
  return clear_bg_flag != 0;
}

}  // namespace zan

#endif  // ZAN_UI_NATIVE_ZAN_REMOTE_WIN_ATTACH_POLICY_H_
