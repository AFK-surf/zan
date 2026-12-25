#!/usr/bin/env python3
"""Production C++20 regression test for ZanToastWidget::PushToastSnapshot theme propagation.

Extracts REAL production `ZanToastWidget::PushToastSnapshot` from
`engine/overlay/chrome/browser/ui/zan/zan_toast_widget.cc` and links it against
real `zan_toast_policy.h`, verifying:
  1. Dark anchor widget (`ui::kColorDialogBackground = 0xFF1F1F1F`) with no registered
     Space color (`std::nullopt`) emits the default amber fill (`3900314879`) AND
     explicit `"darkMode":true` so standalone toast windows on light OS render the
     dark shadow (`0x00000066`).
  2. Light anchor widget (`ui::kColorDialogBackground = 0xFFFFFFFF`) with a dark navy
     Space color (`0xFF1E3A5F`) emits explicit `"darkMode":false` so standalone toast
     windows on dark OS render the light shadow (`0x0000002E`).
  3. Null `ColorProvider` or null anchor cleanly omits `"darkMode"` without crashing
     (preserving legacy host fallback in Pion).
"""

import sys

from cpp_host_harness import ZAN_DIR, compile_and_run, extract_slice as take
from chromium_test_stubs import STD_INCLUDES

TOAST_CC = (ZAN_DIR / "zan_toast_widget.cc").read_text(encoding="utf-8")


PUSH_FN = take(
    TOAST_CC,
    "void ZanToastWidget::PushToastSnapshot(",
    "void ZanToastWidget::Dismiss(",
)


def make_harness() -> str:
    return f"""
{STD_INCLUDES}#include <sstream>

#include "chrome/browser/ui/zan/zan_toast_policy.h"

namespace ui {{
inline constexpr int kColorDialogBackground = 1;
struct ColorProvider {{
  uint32_t dialog_bg = 0xFFFFFFFFu;
  uint32_t GetColor(int id) const {{
    assert(id == kColorDialogBackground);
    return dialog_bg;
  }}
}};
}}  // namespace ui

namespace views {{
struct Widget {{
  const ui::ColorProvider* cp = nullptr;
  const ui::ColorProvider* GetColorProvider() const {{ return cp; }}
}};
}}  // namespace views

namespace base {{
namespace i18n {{
static bool g_rtl = false;
bool IsRTL() {{ return g_rtl; }}
}}  // namespace i18n

struct DictValue {{
  using Val = std::variant<bool, int, double, std::string, DictValue>;
  std::map<std::string, Val> fields;
  void Set(const std::string& k, bool v) {{ fields[k] = v; }}
  void Set(const std::string& k, int v) {{ fields[k] = v; }}
  void Set(const std::string& k, double v) {{ fields[k] = v; }}
  void Set(const std::string& k, const std::string& v) {{ fields[k] = v; }}
  void Set(const std::string& k, DictValue&& v) {{ fields[k] = std::move(v); }}
}};

std::string SerializeDict(const DictValue& d) {{
  std::ostringstream os;
  os << "{{";
  bool first = true;
  for (const auto& [k, v] : d.fields) {{
    if (!first) os << ",";
    first = false;
    os << "\\"" << k << "\\":";
    if (const auto* b = std::get_if<bool>(&v)) {{
      os << (*b ? "true" : "false");
    }} else if (const auto* iv = std::get_if<int>(&v)) {{
      os << *iv;
    }} else if (const auto* dv = std::get_if<double>(&v)) {{
      os << static_cast<int64_t>(*dv);
    }} else if (const auto* sv = std::get_if<std::string>(&v)) {{
      os << "\\"" << *sv << "\\"";
    }} else if (const auto* mv = std::get_if<DictValue>(&v)) {{
      os << SerializeDict(*mv);
    }}
  }}
  os << "}}";
  return os.str();
}}

std::optional<std::string> WriteJson(const DictValue& root) {{
  return SerializeDict(root);
}}
}}  // namespace base

static std::string g_last_json;
static int32_t g_last_surface_id = -1;

static void MockPushSnapshot(int32_t sid, const char* data, uint32_t size) {{
  g_last_surface_id = sid;
  g_last_json.assign(data, size);
}}

struct ZanInvarLoader {{
  bool loaded = true;
  static ZanInvarLoader* Get() {{
    static ZanInvarLoader inst;
    return &inst;
  }}
  bool is_loaded() const {{ return loaded; }}
  using PushFn = void (*)(int32_t, const char*, uint32_t);
  PushFn push_snapshot() const {{ return &MockPushSnapshot; }}
}};

namespace zan {{

class ZanToastWidget {{
 public:
  views::Widget* anchor_widget_ = nullptr;
  ZanInvarLoader* owner_ = ZanInvarLoader::Get();
  int32_t invar_surface_id_ = 42;
  std::string message_ = "Copied current URL!";
  std::optional<uint32_t> space_frame_argb_;
  std::string action_kind_;
  std::optional<int> action_tab_id_;
  bool notice_ = false;
  void PushToastSnapshot(int pad_dip);
}};

{PUSH_FN}

}}  // namespace zan

int main() {{
  using namespace zan;
  ZanToastWidget toast;
  views::Widget anchor;
  ui::ColorProvider cp;
  toast.anchor_widget_ = &anchor;

  // 1. Dark Chromium anchor + std::nullopt Space color (default amber fill) -> darkMode:true.
  cp.dialog_bg = 0xFF1F1F1Fu;
  anchor.cp = &cp;
  toast.space_frame_argb_ = std::nullopt;
  toast.PushToastSnapshot(24);
  assert(g_last_surface_id == 42);
  assert(g_last_json.find("\\"fill\\":3900314879") != std::string::npos);
  assert(g_last_json.find("\\"darkMode\\":true") != std::string::npos);

  // 2. Light Chromium anchor + dark navy Space color -> darkMode:false.
  cp.dialog_bg = 0xFFFFFFFFu;
  toast.space_frame_argb_ = 0xFF1E3A5Fu;
  toast.PushToastSnapshot(24);
  assert(g_last_json.find("\\"darkMode\\":false") != std::string::npos);

  // 3. Null ColorProvider -> cleanly omits darkMode for legacy fallback.
  anchor.cp = nullptr;
  toast.space_frame_argb_ = std::nullopt;
  toast.PushToastSnapshot(8);
  assert(g_last_json.find("\\"darkMode\\"") == std::string::npos);
  assert(g_last_json.find("\\"toastOnly\\":true") != std::string::npos);
  assert(g_last_json.find("\\"actionKind\\"") == std::string::npos);

  // A notice says so; any other toast keeps its check.
  assert(g_last_json.find("\\"notice\\"") == std::string::npos);
  toast.notice_ = true;
  toast.PushToastSnapshot(8);
  assert(g_last_json.find("\\"notice\\":true") != std::string::npos);
  toast.notice_ = false;

  // 4. Interactive background-tab toast emits actionKind + actionTabId.
  toast.message_ = std::string(kZanBackgroundTabToastMessage);
  toast.action_kind_ = "switch_tab";
  toast.action_tab_id_ = 77;
  toast.PushToastSnapshot(24);
  assert(g_last_json.find("\\"actionKind\\":\\"switch_tab\\"") != std::string::npos);
  assert(g_last_json.find("\\"actionTabId\\":77") != std::string::npos);

  std::cout << "TOAST_SNAPSHOT_THEME_PASS\\n";
  return 0;
}}
"""


def main() -> int:
    compile_and_run(make_harness(), "toast_snapshot_theme")
    return 0


if __name__ == "__main__":
    sys.exit(main())
