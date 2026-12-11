"""Build a disposable test library reporting only mute dispatch/reply and fixture flags."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path.cwd()
pkg = root / "ui/packages/zan_shell"
out = root / "ui/out/mute" / ("zan_invar_shell.dll" if os.name == "nt" else "libzan_invar_shell.dylib")
out.parent.mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=pkg.parent) as tmp:
    copy = Path(tmp)
    shutil.copytree(pkg, copy, dirs_exist_ok=True)
    bridge = copy / "src/zan_invar_bridge.c"
    src = bridge.read_text(encoding="utf8")
    src = src.replace("#include <stdint.h>", """#include <stdio.h>
#include <stdint.h>
static int mute_sid = -1;
static uint64_t mute_req;
static void mute_record(const char *msg) {
  const char *path = getenv("ZAN_MUTE_DIAG_PATH");
  if (!path) return;
  FILE *file = fopen(path, "ab");
  if (file) { fprintf(file, "%s\\n", msg); fclose(file); }
}
""".replace("#include <stdio.h>", "#include <stdlib.h>\n#include <stdio.h>"))
    before = "  g_hosts[surface_id].vtable.invoke_json("
    src = src.replace(before, """
  if (method_len == 11 && memcmp(method_utf8, "setTabMuted", 11) == 0) {
    mute_sid = surface_id;
    mute_req = req_id;
    mute_record("forward setTabMuted");
  }
""" + before)
    before = "  zan_pion_invoke_reply(surface_id,"
    src = src.replace(before, """
  if (surface_id == mute_sid && req_id == mute_req) {
    mute_record(ok && strcmp(copy,"true")==0 ? "host replied true" : "host replied failure");
    mute_sid = -1;
  }
""" + before)
    before = "  zan_pion_push_snapshot(surface_id, copy);"
    src = src.replace(before, r"""
  const char *title = strstr(copy, "\"title\":\"Tab actions fixture\"");
  if (title) {
    const char *start = title;
    while (start > copy && *start != '{') start--;
    const char *end = strchr(title, '}');
    const char *muted = strstr(start, "\"muted\":true");
    const char *audible = strstr(start, "\"audible\":true");
    if (end) {
      mute_record(muted && muted < end
        ? (audible && audible < end ? "snapshot audible=1 muted=1" : "snapshot audible=0 muted=1")
        : (audible && audible < end ? "snapshot audible=1 muted=0" : "snapshot audible=0 muted=0"));
    }
  }
""" + before)
    bridge.write_text(src, encoding="utf8")
    subprocess.run([os.environ["PIONC"], "build", "--no-main", "--emit-cdylib", str(out), str(copy)], check=True)
