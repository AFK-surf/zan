#!/usr/bin/env python3
"""Behavior tests for Windows candidate staging cleanup and exception preservation."""

from __future__ import annotations

import os
from pathlib import Path
import shutil
import tempfile
import unittest
from unittest import mock

import win_candidate


def _make_fake_win_host(root: Path) -> tuple[Path, Path]:
    app_dir = root / "host"
    locales = app_dir / "locales"
    locales.mkdir(parents=True)
    exe = app_dir / "chrome.exe"
    exe.write_bytes(b"MZ")
    (app_dir / "chrome.dll").write_bytes(b"header" + win_candidate.WIN_REMOTE_DEFAULT_MARKER + b"tail")
    (locales / "en-US.pak").write_bytes(b"pak")

    cand_dir = root / "candidate"
    cand_dir.mkdir(parents=True)
    remote = cand_dir / win_candidate.REMOTE
    remote.write_bytes(b"remote-dll")
    (cand_dir / win_candidate.GPU).write_bytes(b"gpu-dll")
    return exe, remote


class WinCandidateCleanupTest(unittest.TestCase):
    def test_cleanup_retries_transient_permission_error_and_removes_stage(self):
        with tempfile.TemporaryDirectory() as base:
            base_path = Path(base)
            exe, remote = _make_fake_win_host(base_path)
            stage_root = base_path / "stage"
            now = [0.0]
            real_rmtree = shutil.rmtree
            remaining_locks = [2]
            staged_dir = None

            def flaky_rmtree(path, *args, **kwargs):
                if remaining_locks[0] > 0:
                    remaining_locks[0] -= 1
                    handler = kwargs.get("onexc") or kwargs.get("onerror")
                    err = PermissionError(13, "Access is denied", str(Path(path) / "host/locales/en-US.pak"))
                    if handler is not None:
                        if "onexc" in kwargs:
                            handler(os.unlink, str(Path(path) / "host/locales/en-US.pak"), err)
                        else:
                            handler(os.unlink, str(Path(path) / "host/locales/en-US.pak"), (PermissionError, err, None))
                        return
                    raise err
                real_rmtree(path, *args, **kwargs)

            def sleep(dt):
                now[0] += dt

            with mock.patch.dict(os.environ, {"ZAN_ENGINE_STAGE_ROOT": str(stage_root)}), \
                 mock.patch.object(win_candidate.sys, "platform", "win32"), \
                 mock.patch.object(shutil, "rmtree", side_effect=flaky_rmtree):
                with win_candidate.candidate(
                    exe, remote, cleanup_timeout_s=5.0, sleep=sleep, clock=lambda: now[0]
                ) as (browser, lib):
                    self.assertIsNone(lib)
                    self.assertTrue(browser.is_file())
                    staged_dir = browser.parent.parent

            self.assertIsNotNone(staged_dir)
            self.assertFalse(staged_dir.exists())

    def test_primary_exception_is_not_masked_by_persistent_cleanup_error(self):
        with tempfile.TemporaryDirectory() as base:
            base_path = Path(base)
            exe, remote = _make_fake_win_host(base_path)
            stage_root = base_path / "stage"
            now = [0.0]
            staged_dir = None

            def locked_rmtree(path, *args, **kwargs):
                handler = kwargs.get("onexc") or kwargs.get("onerror")
                pak = str(Path(path) / "host/locales/en-US.pak")
                err = PermissionError(13, "Access is denied", pak)
                if handler is not None:
                    if "onexc" in kwargs:
                        handler(os.unlink, pak, err)
                    else:
                        handler(os.unlink, pak, (PermissionError, err, None))
                    return
                raise err

            def sleep(dt):
                now[0] += dt

            with mock.patch.dict(os.environ, {"ZAN_ENGINE_STAGE_ROOT": str(stage_root)}), \
                 mock.patch.object(win_candidate.sys, "platform", "win32"), \
                 mock.patch.object(win_candidate.userdata, "holders", return_value=[]), \
                 mock.patch.object(shutil, "rmtree", side_effect=locked_rmtree):
                with self.assertRaisesRegex(RuntimeError, "primary smoke timeout"):
                    with win_candidate.candidate(
                        exe, remote, cleanup_timeout_s=0.2, sleep=sleep, clock=lambda: now[0]
                    ) as (browser, _lib):
                        staged_dir = browser.parent.parent
                        raise RuntimeError("primary smoke timeout")

            # Clean up the intentionally locked staged directory via real rmtree.
            if staged_dir is not None and staged_dir.exists():
                shutil.rmtree(staged_dir)

    def test_persistent_cleanup_error_raises_on_clean_exit(self):
        with tempfile.TemporaryDirectory() as base:
            base_path = Path(base)
            exe, remote = _make_fake_win_host(base_path)
            stage_root = base_path / "stage"
            now = [0.0]
            staged_dir = None

            def locked_rmtree(path, *args, **kwargs):
                handler = kwargs.get("onexc") or kwargs.get("onerror")
                pak = str(Path(path) / "host/locales/en-US.pak")
                err = PermissionError(13, "Access is denied", pak)
                if handler is not None:
                    if "onexc" in kwargs:
                        handler(os.unlink, pak, err)
                    else:
                        handler(os.unlink, pak, (PermissionError, err, None))
                    return
                raise err

            def sleep(dt):
                now[0] += dt

            with mock.patch.dict(os.environ, {"ZAN_ENGINE_STAGE_ROOT": str(stage_root)}), \
                 mock.patch.object(win_candidate.sys, "platform", "win32"), \
                 mock.patch.object(win_candidate.userdata, "holders", return_value=[]), \
                 mock.patch.object(shutil, "rmtree", side_effect=locked_rmtree):
                with self.assertRaisesRegex(RuntimeError, "Could not delete"):
                    with win_candidate.candidate(
                        exe, remote, cleanup_timeout_s=0.2, sleep=sleep, clock=lambda: now[0]
                    ) as (browser, _lib):
                        staged_dir = browser.parent.parent

            if staged_dir is not None and staged_dir.exists():
                shutil.rmtree(staged_dir)


if __name__ == "__main__":
    unittest.main()
