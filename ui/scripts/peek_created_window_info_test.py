#!/usr/bin/env python3
"""Compile-checks zan_created_window_info.h and the exact web_contents_impl.cc
call-site extracted from 0007-peek-entry-points.patch against a faithful M159
non-aggregate base::SupportsUserData::Data declaration (virtual ~Data + Clone).

Catches C++20 non-aggregate designated-initializer regressions offline under
`clang++ -std=c++20 -Wall -Wextra -Werror -fsyntax-only`.
"""

import pathlib
import re
import shutil
import sys
import tempfile

_SCRIPT_DIR = str(pathlib.Path(__file__).resolve().parent)
if _SCRIPT_DIR not in sys.path:
    sys.path.insert(0, _SCRIPT_DIR)
from win_subprocess import run_capture

ROOT = pathlib.Path(__file__).resolve().parents[2]
PATCH = ROOT / "engine/patches/0007-peek-entry-points.patch"
OVERLAY = ROOT / "engine/overlay"


def extract_wci_snippet() -> str:
    text = PATCH.read_text(encoding="utf-8")
    blocks = re.split(r"(?=^diff --git )", text, flags=re.M)
    wci_block = next(
        (b for b in blocks if b.startswith("diff --git a/content/browser/web_contents/web_contents_impl.cc ")),
        None,
    )
    assert wci_block is not None, "web_contents_impl.cc block missing from 0007-peek-entry-points.patch"

    added_lines = []
    in_hunk = False
    for line in wci_block.splitlines():
        if line.startswith("@@ "):
            in_hunk = True
            continue
        if not in_hunk:
            continue
        if line.startswith("+") and not line.startswith("+++"):
            added_lines.append(line[1:])

    body = "\n".join(added_lines)
    start = body.find("if (!is_guest && !params.pip_options)")
    assert start >= 0, "CreatedWindowInfo call site missing from web_contents_impl.cc patch"
    end = body.find("RemoveUserData(zan::CreatedWindowInfo::kUserDataKey);", start)
    assert end >= 0, "RemoveUserData cleanup missing from web_contents_impl.cc patch"
    end = body.find("\n", end)
    snippet = body[start : (len(body) if end < 0 else end + 1)]
    assert "zan::SetCreatedWindowInfo(" in snippet, "SetCreatedWindowInfo missing from extracted snippet"
    return snippet


def main() -> int:
    snippet = extract_wci_snippet()
    compiler = shutil.which("clang++") or shutil.which("g++") or shutil.which("c++")
    if not compiler:
        print("peek_created_window_info_test: SKIP (no C++ compiler)")
        return 0

    with tempfile.TemporaryDirectory(prefix="zan_created_window_info_") as td:
        tmp = pathlib.Path(td)
        (tmp / "base").mkdir(parents=True)
        (tmp / "content/public/common").mkdir(parents=True)
        (tmp / "url").mkdir(parents=True)

        # Faithful M159 base::SupportsUserData::Data (non-aggregate: virtual
        # destructor and virtual Clone()).
        (tmp / "base/supports_user_data.h").write_text(
            """#ifndef BASE_SUPPORTS_USER_DATA_H_
#define BASE_SUPPORTS_USER_DATA_H_
#include <memory>
namespace base {
class SupportsUserData {
 public:
  class Data {
   public:
    virtual ~Data() = default;
    virtual std::unique_ptr<Data> Clone() { return nullptr; }
  };
  Data* GetUserData(const void* key) const { (void)key; return nullptr; }
  void SetUserData(const void* key, std::unique_ptr<Data> data) { (void)key; (void)data; }
  void RemoveUserData(const void* key) { (void)key; }
};
}  // namespace base
#endif
""",
            encoding="utf-8",
        )
        (tmp / "content/public/common/referrer.h").write_text(
            """#ifndef CONTENT_PUBLIC_COMMON_REFERRER_H_
#define CONTENT_PUBLIC_COMMON_REFERRER_H_
namespace content {
struct Referrer {
  int policy = 0;
};
}  // namespace content
#endif
""",
            encoding="utf-8",
        )
        (tmp / "url/origin.h").write_text(
            """#ifndef URL_ORIGIN_H_
#define URL_ORIGIN_H_
namespace url {
class Origin {
 public:
  Origin() = default;
};
}  // namespace url
#endif
""",
            encoding="utf-8",
        )

        harness = tmp / "probe.cc"
        harness.write_text(
            f"""#include "content/public/browser/zan_created_window_info.h"

#include <memory>
#include <optional>

namespace content {{
struct MockFeatures {{
  bool is_popup = false;
  bool has_x = false;
  bool has_y = false;
  bool has_width = false;
  bool has_height = false;
  bool is_split = false;
}};
struct MockReferrerPtr {{
  template <typename T>
  T To() const {{ return T{{}}; }}
}};
struct MockCreateParams {{
  bool opener_suppressed = true;
  bool is_form_submission = false;
  void* form_submission_post_data = nullptr;
  MockFeatures* features = nullptr;
  void* pip_options = nullptr;
  MockReferrerPtr referrer;
}};
struct MockFrame {{
  url::Origin GetLastCommittedOrigin() const {{ return url::Origin{{}}; }}
}};
struct MockWebContents : public base::SupportsUserData {{
  MockWebContents* operator->() {{ return this; }}
  explicit operator bool() const {{ return true; }}
}};

MockFrame* GetPrimaryMainFrame() {{ return nullptr; }}

void Probe(MockWebContents* new_contents_impl,
           MockWebContents weak_new_contents,
           MockFrame* opener,
           const MockCreateParams& params,
           bool is_guest) {{
  // Compile the exact patched lines from web_contents_impl.cc.
{snippet}
  }}
  (void)zan::GetCreatedWindowInfo(new_contents_impl);
}}
}}  // namespace content
""",
            encoding="utf-8",
        )

        cmd = [
            compiler,
            "-std=c++20",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-fsyntax-only",
            f"-I{OVERLAY}",
            f"-I{tmp}",
            str(harness),
        ]
        res = run_capture(cmd, prefix="zan_wci_syntax_")
        if res.returncode != 0:
            sys.stderr.write(res.stdout)
            return res.returncode

    print("peek_created_window_info_test: PASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
