// Copyright 2026 Zan Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_UI_ZAN_ZAN_TRANSLATE_BUBBLE_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_TRANSLATE_BUBBLE_POLICY_H_

namespace zan {

// Suppresses Chromium's automatic unanchored TranslateBubbleView while the Zan
// shell is active, while keeping explicit user-initiated translations (such as
// right-click "Translate to ...") and updates to an already-open bubble
// (including error / retry transitions from TranslateManager::PageTranslated)
// working.
constexpr bool ShouldSuppressTranslateBubble(bool zan_shell_active,
                                             bool is_user_gesture,
                                             bool bubble_showing) {
  return zan_shell_active && !is_user_gesture && !bubble_showing;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_TRANSLATE_BUBBLE_POLICY_H_
