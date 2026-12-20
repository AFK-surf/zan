"""Exercise the T18 feed over real loopback sockets without a Windows install."""
from contextlib import closing, redirect_stdout
import ctypes
import http.client
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import MagicMock, patch
from urllib.parse import urlsplit

with patch.dict(sys.modules, winreg=MagicMock()), patch.object(ctypes, "windll", create=True) as dll:
    dll.shell32.SHGetFolderPathW.return_value = 0
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import win_machine_e2e as machine


def get(url):
    target = urlsplit(url)
    with closing(http.client.HTTPConnection(target.hostname, target.port, timeout=3)) as conn:
        conn.request("GET", target.path)
        return conn.getresponse().read()


class FeedTest(unittest.TestCase):
    def exercise(self, attempts):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            manifest = root / "manifest"
            manifest.write_bytes(b"manifest")
            payload = root / "payload"
            payload.write_bytes(b"payload")
            release = MagicMock(public="test")
            release.delta.return_value = manifest, payload
            release.full.return_value = manifest
            output = io.StringIO()

            def commands():
                url = json.loads(output.getvalue().splitlines()[0])["url"]
                for step in ("delta", "full", "proxy", "proxy-retry"):
                    yield step
                    service = json.loads((root / "test-service-config.json").read_bytes())["feedUrl"]
                    if step.startswith("proxy"):
                        for _ in range(attempts):
                            with self.assertRaises(http.client.RemoteDisconnected):
                                get(service + "latest.json")
                    else:
                        self.assertEqual(service, url)
                    self.assertEqual(get(url + "latest.json"), b"manifest")
                    self.assertEqual(get(url + "releases/0.4.7/deltas/win32-x64-from-0.4.6.zdelta"), b"payload")
                    if step == "proxy":
                        yield "0.4.7"

            (root / "updater-status.json").write_text(json.dumps(
                dict(state="staged_app", layer="delta", availableVersion="0.4.7")))
            with patch.multiple(machine, ROOT=root, UPDATER_DATA=root, active_app=lambda: root,
                                need=lambda *names: [payload] * len(names), complete=lambda _: True,
                                watermark=lambda: "0.4.7", display_version=lambda: "0.4.7",
                                no_private_stages=lambda: None), patch.object(sys, "stdin", commands()), redirect_stdout(output):
                machine.service(release)

    def test_only_service_transport_fails_in_proxy_modes(self):
        self.exercise(3)

    def test_early_proxy_delivery_fails(self):
        with self.assertRaisesRegex(SystemExit, "three failed service attempts"):
            self.exercise(2)


if __name__ == "__main__":
    unittest.main()
