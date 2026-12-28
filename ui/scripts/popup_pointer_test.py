"""Link the fallback backend and exercise Cocoa responder changes on native input."""
import os
import pathlib
import subprocess
import sys
import tempfile

from cpp_host_harness import cas_check_call, cxx_command, exe_name

root = pathlib.Path(__file__).resolve().parents[2]
zan = root / "engine/overlay/chrome/browser/ui/zan"
header = (zan / "zan_invar_sidebar.h").read_text()
cxx = os.environ.get("CXX", "clang++")
with tempfile.TemporaryDirectory() as tmp:
    work = pathlib.Path(tmp)
    # Use the production declarations and separately link the GN fallback source.
    include = work / "chrome/browser/ui/zan/zan_invar_sidebar.h"
    include.parent.mkdir(parents=True)
    include.write_text("#include <cstdint>\nnamespace views { class Widget; class NativeViewHost; }\n"
                       "namespace zan {\n" + header[header.index("bool InvarNativeViewHasFocusPlatform"):
                       header.index("#if BUILDFLAG(IS_WIN)", header.index("bool InvarNativeViewHasFocusPlatform"))] + "}\n")
    main = work / "stub.cc"
    main.write_text('#include "chrome/browser/ui/zan/zan_invar_sidebar.h"\n'
                    'int main() { zan::NotePopupPointerRequestPlatform(nullptr); '
                    'zan::FinishPopupPointerPlatform(nullptr,false); zan::ResetPopupPointerPlatform(nullptr); '
                    'return zan::PointerStartedInSidebarPlatform(nullptr,false); }')
    exe = work / exe_name("probe")
    cas_check_call([*cxx_command(cxx), "-std=c++20", "-I"+tmp, str(main),
                    str(zan / "zan_invar_view_stub.cc"), "-o", str(exe)], exe, work=work)
    subprocess.run([str(exe)], check=True)
    if sys.platform == "darwin":
        mac = (zan / "zan_invar_view_mac.mm").read_text()
        (work / "sidebar_focus.inc").write_text(mac[
            mac.index("struct ResponderTarget"):mac.index("bool CanFocusPopupWindowPlatform")])
        invar = (root / "ui/deps/invar/packages/host/native/mac_app.m").read_text()
        for entry, end in [("mouseDown", "mouseDragged"), ("rightMouseDown", "rightMouseUp")]:
            pos = invar.index("- (void)"+entry+":(NSEvent *)e {")
            (work / (entry+".inc")).write_text(invar[pos:invar.index("- (void)"+end+":",pos)])
        subprocess.run([*cxx_command(cxx), "-std=c++20", "-fobjc-arc", "-Wall", "-Wextra", "-Werror",
                        "-I"+tmp, "-I"+str(root / "engine/overlay"), "-framework", "Cocoa",
                        "-x", "objective-c++", str(pathlib.Path(__file__).with_suffix(".inc")),
                        "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
