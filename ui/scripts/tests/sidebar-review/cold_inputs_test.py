#!/usr/bin/env python3
"""Offline checks of review.py's cold patch inputs: a fake Zan tree and Chromium snapshot, no network."""
import http.client
import http.server
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import threading
import unittest
import urllib.error

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path.insert(0, str(HERE))
import review  # noqa: E402

PROBE = '''import fs from "node:fs";
import path from "node:path";
export const childProbeSources = ["content/read_only.cc"];
export function verifyChildProbeBinding(src) {
  fs.readFileSync(path.join(src, "content/read_only.cc"), "utf8");
}
'''

APPLIER = '''#!/usr/bin/env node
import { verifyChildProbeBinding } from "./verify-child-probe-binding.mjs";
import fs from "node:fs";
import path from "node:path";
const src = process.argv[2];
const pending = [];
function patchFile(rel) { pending.push(rel); }
patchFile("base/patched.cc");
verifyChildProbeBinding(src);
EXTRA_READ
for (const rel of pending) {
  const full = path.join(src, rel);
  fs.writeFileSync(full, fs.readFileSync(full, "utf8") + "// ZAN_PATCHED\\n");
}
'''

SOURCES = {
    'chrome/VERSION': 'MAJOR=1\nMINOR=2\nBUILD=3\nPATCH=4\n',
    str(review.AREA): '// resize area\n',
    'base/patched.cc': '// patched\n',
    'content/read_only.cc': '// read only\n',
    'content/undeclared.cc': '// undeclared\n',
}


class ColdInputs(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix='sidebar-cold-'))
        self.addCleanup(shutil.rmtree, self.tmp, ignore_errors=True)
        self.snapshot = self.tmp / 'chromium-snapshot'
        for rel, text in SOURCES.items():
            (self.snapshot / rel).parent.mkdir(parents=True, exist_ok=True)
            (self.snapshot / rel).write_text(text)

    def tree(self, extra_read=''):
        root = self.tmp / 'zan'
        scripts = root / 'engine/scripts'
        scripts.mkdir(parents=True)
        (root / 'engine-manifest.json').write_text(json.dumps(
            {'chromiumCommit': '0' * 40, 'chromiumVersion': '1.2.3.4'}))
        (scripts / 'verify-child-probe-binding.mjs').write_text(PROBE)
        (scripts / 'apply-patches.mjs').write_text(APPLIER.replace('EXTRA_READ', extra_read))
        return root

    def cold(self, root):
        out = self.tmp / 'out'
        out.mkdir()
        return review.cold(root, out, self.snapshot, self.tmp / 'cache', fixture=False)

    def test_list_holds_patched_and_read_only_sources(self):
        self.assertEqual(review.cold_inputs(self.tree()), ['base/patched.cc', 'content/read_only.cc'])

    def test_cold_apply_reads_only_listed_files(self):
        patched = self.cold(self.tree())
        self.assertTrue((patched / 'base/patched.cc').read_text().endswith('// ZAN_PATCHED\n'))
        self.assertFalse((patched / 'content/undeclared.cc').exists())

    def test_read_outside_list_is_named(self):
        root = self.tree('fs.readFileSync(path.join(src, "content/undeclared.cc"));')
        with self.assertRaisesRegex(ValueError, 'missing from the input list: content/undeclared.cc'):
            self.cold(root)

    def test_patch_targets_alone_miss_read_only_sources(self):
        # the list before this change (patchFile targets only) against a 2d4a07c-style applier
        original = review.cold_inputs
        review.cold_inputs = lambda root: ['base/patched.cc']
        self.addCleanup(setattr, review, 'cold_inputs', original)
        with self.assertRaisesRegex(ValueError, 'content/read_only.cc'):
            self.cold(self.tree())

    def test_manifest_is_the_list_when_present(self):
        root = self.tree()
        (root / 'engine/patches').mkdir(parents=True)
        (root / 'engine/patches/manifest.json').write_text(json.dumps(
            {'upstreamPatches': ['base/patched.cc'], 'upstreamReadOnly': ['content/read_only.cc', 'content/undeclared.cc']}))
        self.assertEqual(review.cold_inputs(root), ['base/patched.cc', 'content/read_only.cc', 'content/undeclared.cc'])

    def test_cli_mode_exit_codes(self):
        for extra, want in (('', 0), ('fs.readFileSync(path.join(src, "content/undeclared.cc"));', 2)):
            with self.subTest(extra=extra):
                repo = self.tmp / f'repo-{want}'
                shutil.copytree(self.tree(extra), repo)
                shutil.rmtree(self.tmp / 'zan')
                for args in (['init', '-q'], ['add', '-A'],
                             ['-c', 'user.name=t', '-c', 'user.email=t@example.com', 'commit', '-q', '-m', 'fake']):
                    subprocess.run(['git', '-C', str(repo), *args], check=True)
                result = subprocess.run(
                    [sys.executable, '-I', '-B', str(HERE / 'review.py'), '--mode', 'cold-inputs', '--repo', str(repo),
                     '--head', 'HEAD', '--chromium-src', str(self.snapshot), '--out', str(self.tmp / f'cli-{want}')],
                    capture_output=True, text=True)
                self.assertEqual(result.returncode, want, result.stdout + result.stderr)

    def test_repository_list_covers_the_applier(self):
        files = review.cold_inputs(ROOT)
        probe = subprocess.check_output(
            ['node', '--input-type=module', '-e',
             'const m = await import(process.argv[1]); console.log(JSON.stringify(m.childProbeSources));',
             (ROOT / 'engine/scripts/verify-child-probe-binding.mjs').as_uri()])
        self.assertTrue(set(json.loads(probe)) <= set(files))
        declared = json.loads((ROOT / 'engine/patches/manifest.json').read_text())
        self.assertEqual(files, sorted(set(declared['upstreamPatches'] + declared['upstreamReadOnly'])))
        self.assertNotIn('patchFile', (HERE / 'review.py').read_text())

    def test_fetch_upstream_fallback_404_incomplete_read_and_sha_validation(self):
        commit = 'a' * 40
        hits = []

        class Handler(http.server.BaseHTTPRequestHandler):
            def do_GET(self):
                hits.append(self.path)
                if self.path == f'/gitiles/{commit}/missing/file.cc?format=TEXT':
                    self.send_response(404)
                    self.end_headers()
                    self.wfile.write(b'Not Found')
                    return
                if self.path == f'/gitiles/{commit}/truncated/file.cc?format=TEXT':
                    self.send_response(200)
                    self.send_header('Content-Length', '100')
                    self.end_headers()
                    self.wfile.write(b'partial')
                    return
                if self.path.startswith('/gitiles/'):
                    self.send_response(429)
                    self.end_headers()
                    self.wfile.write(b'Too Many Requests')
                    return
                if self.path in (f'/github/{commit}/chrome/VERSION', f'/github/{commit}/truncated/file.cc'):
                    self.send_response(200)
                    self.end_headers()
                    self.wfile.write(b'MAJOR=160\nMINOR=0\nBUILD=8195\nPATCH=19\n')
                    return
                self.send_response(404)
                self.end_headers()

            def log_message(self, *args):
                pass

        server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
        port = server.server_address[1]
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        self.addCleanup(server.shutdown)
        self.addCleanup(server.server_close)

        old = {k: os.environ.get(k) for k in ('ZAN_GITILES_BASE', 'ZAN_GITHUB_RAW_BASE', 'ZAN_UPSTREAM_BACKOFF_MS')}
        os.environ['ZAN_GITILES_BASE'] = f'http://127.0.0.1:{port}/gitiles'
        os.environ['ZAN_GITHUB_RAW_BASE'] = f'http://127.0.0.1:{port}/github'
        os.environ['ZAN_UPSTREAM_BACKOFF_MS'] = '0'

        def restore():
            for k, v in old.items():
                if v is None:
                    os.environ.pop(k, None)
                else:
                    os.environ[k] = v

        self.addCleanup(restore)

        # 1. HTTP 429 falls back to GitHub mirror.
        data = review.fetch_upstream(commit, 'chrome/VERSION')
        self.assertEqual(data, b'MAJOR=160\nMINOR=0\nBUILD=8195\nPATCH=19\n')
        self.assertTrue(any(h.startswith('/gitiles/') for h in hits))
        self.assertIn(f'/github/{commit}/chrome/VERSION', hits)

        # 2. Authoritative Gitiles HTTP 404 raises immediately with no retry and no GitHub fallback.
        before_404 = len(hits)
        with self.assertRaises(urllib.error.HTTPError) as ctx:
            review.fetch_upstream(commit, 'missing/file.cc')
        self.assertEqual(ctx.exception.code, 404)
        self.assertEqual(hits[before_404:], [f'/gitiles/{commit}/missing/file.cc?format=TEXT'])

        # 3. IncompleteRead from Gitiles triggers fallback to GitHub mirror.
        before_trunc = len(hits)
        data2 = review.fetch_upstream(commit, 'truncated/file.cc')
        self.assertEqual(data2, b'MAJOR=160\nMINOR=0\nBUILD=8195\nPATCH=19\n')
        self.assertIn(f'/github/{commit}/truncated/file.cc', hits[before_trunc:])

        # 4. Non-40-char hex commit SHA is rejected before any network call.
        with self.assertRaisesRegex(ValueError, '40-char'):
            review.fetch_upstream('not-a-sha', 'chrome/VERSION')


if __name__ == '__main__':
    unittest.main()
