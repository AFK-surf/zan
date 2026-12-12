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

from pathlib import Path
from tempfile import TemporaryDirectory
import os
import platform
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
ZAN_DIR = ROOT / "engine/overlay/chrome/browser/ui/zan"
TOAST_CC = (ZAN_DIR / "zan_toast_widget.cc").read_text(encoding="utf-8")


def take(src: str, start: str, end: str) -> str:
    i = src.index(start)
    j = src.index(end, i)
    return src[i:j]


PUSH_FN = take(
    TOAST_CC,
    "void ZanToastWidget::PushToastSnapshot(",
    "void ZanToastWidget::Dismiss(",
)


def make_harness() -> str:
    return f"""
#include <cassert>
#include <cstdint>
#include <iostream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <variant>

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
  int32_t invar_surface_id_ = 42;
  std::string message_ = "Copied current URL!";
  std::optional<uint32_t> space_frame_argb_;
  std::string action_kind_;
  std::optional<int> action_tab_id_;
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
    cxx = os.environ.get("CXX", "clang++")
    is_unix = platform.system() in ("Darwin", "Linux")
    with TemporaryDirectory() as td:
        tmp = Path(td)
        src = tmp / "toast_snapshot_theme.cc"
        exe = tmp / ("toast_snapshot_theme.exe" if not is_unix else "toast_snapshot_theme")
        src.write_text(make_harness(), encoding="utf-8")
        cmd = [cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", f"-I{ROOT / 'engine/overlay'}"]
        if is_unix:
            cmd += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
        cmd += [str(src), "-o", str(exe)]
        subprocess.run(cmd, check=True)
        subprocess.run([str(exe)], check=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
