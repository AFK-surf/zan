"""Submit the loopback fixture URL after the native New Tab field opens."""
import sys
from urllib.parse import urlsplit

pid = int(sys.argv[1])
url = sys.argv[2]
if urlsplit(url).hostname != "127.0.0.1":
    raise ValueError("Expected local page fixture")

if sys.platform == "win32":
    from windows import DesktopInput
    desktop = DesktopInput(pid)
    desktop.text(url)
    desktop.shortcut("{ENTER}")
else:
    from mac import DesktopInput
    desktop = DesktopInput(pid)
    desktop.text(url)
    desktop.key(36)
