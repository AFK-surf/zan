#!/usr/bin/env python3
from __future__ import annotations
"""Cross-language Pion zan-updater <-> C++ zan_updater_policy wire parity test.

Validates:
1. The Pion updater's status vocabulary (`UpdateState::wire_name` in
   `updater/pion/src/state.pion`) matches C++ `zan::NormalizeUpdateState` + `ReconcileUpdateStatus`.
2. Packaged native GPU builds keep `bundle_version` authoritative (ignoring
   retired WebUI Layer A `staged_shell` / stale shell `currentVersion`), while
   preserving verified Layer B `pending.json` / Windows `current.json` even when
   a subsequent check fails with `manifest_expired`.
3. Windows installed mode (delta & full `staged_app`, no `pending.json`),
   macOS staged mode (`pending.json` present vs cleared), long numeric SemVer
   prereleases (`99999999999999` -> `100000000000000`), and non-blocking
   `restartToUpdate` ThreadPool dispatch all hold.
"""

import concurrent.futures
import json
import os
import re
import subprocess
import tempfile
from pathlib import Path

from cpp_host_harness import cas_check_call, cxx_command

ROOT = Path(__file__).resolve().parents[2]
CXX = os.environ.get("CXX", "clang++")
EXE_EXT = ".exe" if os.name == "nt" else ""


CPP_HARNESS = r"""
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "chrome/browser/ui/zan/zan_updater_policy.h"

static int EvalCase(const std::string& bundle_ver,
                    bool is_mac,
                    const std::string& state_arg,
                    const std::string& st_cur,
                    const std::string& avail,
                    const std::string& layer_arg,
                    long long dl,
                    long long full,
                    const std::string& msg,
                    const std::string& source,
                    bool pend_valid,
                    const std::string& pend_ver,
                    const std::string& pend_method,
                    long long pend_dl,
                    long long pend_full,
                    bool pend_resume) {
  zan::UpdateStatusInfo info;
  info.state = zan::NormalizeUpdateState(state_arg);
  info.current_version = !bundle_ver.empty() ? bundle_ver : st_cur;
  info.available_version = avail;
  info.layer = zan::NormalizeUpdateLayer(layer_arg);
  info.downloaded_bytes = dl;
  info.full_archive_bytes = full;
  info.message = msg;
  info.source = source;

  zan::StagedAppTarget staged;
  staged.valid = pend_valid;
  staged.version = pend_ver;
  staged.method = pend_method;
  staged.downloaded_bytes = pend_dl;
  staged.full_archive_bytes = pend_full;
  staged.resume = pend_resume;

  const zan::UpdateStatusInfo out = zan::ReconcileUpdateStatus(
      bundle_ver, std::move(info), staged, is_mac);
  const int pct = zan::ComputeUpdateSavingsPercent(out.downloaded_bytes,
                                                   out.full_archive_bytes);
  std::printf("%s|%s|%s|%s|%d|%s|%s\n",
              out.state.c_str(),
              out.current_version.c_str(),
              out.available_version.c_str(),
              out.layer.c_str(),
              pct,
              out.message.c_str(),
              out.source.c_str());
  return 0;
}

int main(int argc, char** argv) {
  if (argc == 2 && std::string(argv[1]) == "--check-markers") {
    assert(zan::HasMachineLayoutMarker("zan=0.4.7\r\nlayout=machine-application-v1\r\n"));
    assert(zan::HasMachineLayoutMarker("\xef\xbb\xbfzan=0.4.8\r\nlayout=machine-application-v1\r\nsha256=aaaa\r\n"));
    assert(!zan::HasMachineLayoutMarker("zan=0.4.7\r\n"));
    assert(!zan::HasMachineLayoutMarker("layout=machine-application-v1-fake\r\n"));
    assert(zan::HasMachineLayoutMarker("zan=0.5.12\r\nlayout=machine-versioned-v2\r\n"));
    assert(!zan::HasMachineLayoutMarker("layout=machine-versioned-v2-fake"));
    auto v2 = zan::ResolveUpdaterPaths("C:\\Program Files\\Zan\\app-0.5.12", false, "C:\\Program Files\\Zan");
    assert(v2.is_machine_install);
    assert(v2.updater_exe == "C:\\Program Files\\Zan\\zan-updater.exe");
    assert(v2.relaunch_target == "C:\\Program Files\\Zan\\ZanLauncher.exe");
    assert(zan::IsNewerMachineApp("0.5.11", "0.5.12", "app-0.5.12"));
    assert(zan::IsNewerMachineApp("0.5.14", "0.5.15", "Application"));
    assert(zan::IsNewerMachineApp("0.5.14", "0.5.15", "application"));
    assert(!zan::IsNewerMachineApp("0.5.15", "0.5.15", "Application"));
    assert(!zan::IsNewerMachineApp("0.5.15", "0.5.14", "Application"));
    assert(!zan::IsNewerMachineApp("0.5.12", "0.5.12", "app-0.5.12"));
    assert(!zan::IsNewerMachineApp("0.5.11", "0.5.12", "app-0.5.13"));
    assert(!zan::IsNewerMachineApp("0.5.11", "0.5.12", "app-../bad"));
    assert(zan::HasCommittedMachineApplicationMarker("zan=0.5.15\r\nlayout=machine-application-v1\r\n", "0.5.15"));
    assert(zan::HasCommittedMachineApplicationMarker("\xef\xbb\xbfzan=0.5.15\nlayout=machine-application-v1\n", "0.5.15"));
    assert(!zan::HasCommittedMachineApplicationMarker("zan=0.5.15\r\nlayout=machine-application-v1\r\n", "0.5.14"));
    assert(!zan::HasCommittedMachineApplicationMarker("zan=0.5.15\r\nlayout=machine-versioned-v2\r\n", "0.5.15"));
    assert(!zan::HasCommittedMachineApplicationMarker("zan=0.5.15\r\nlayout=machine-application-v1\r\n", ""));
    // Last recognized layout= wins: v1 followed by v2 is v2 (not v1).
    auto v1_then_v2 = zan::ParseMachineInstalledMarker(
        "layout=machine-application-v1\r\nlayout=machine-versioned-v2\r\nzan=0.5.15\r\n");
    assert(v1_then_v2.layout == zan::MachineInstallLayout::kVersionedV2 &&
           v1_then_v2.version == "0.5.15");
    assert(!zan::HasCommittedMachineApplicationMarker(
        "layout=machine-application-v1\r\nlayout=machine-versioned-v2\r\nzan=0.5.15\r\n", "0.5.15"));
    // (1) Application=0.5.15 + valid pending=0.5.16 -> ready with available=0.5.16 and 0.5.16 metadata.
    auto m_v1_15 = zan::ParseMachineInstalledMarker("zan=0.5.15\r\nlayout=machine-application-v1\r\n");
    zan::StagedAppTarget pend_16{true, "0.5.16", "installer", 123, 456, false};
    auto sel_pend = zan::SelectMachineStagedTarget("0.5.14", pend_16, false, m_v1_15, "0.5.15", true, "", "", false);
    assert(sel_pend.valid && sel_pend.version == "0.5.16" && sel_pend.downloaded_bytes == 123);
    zan::UpdateStatusInfo st_16;
    st_16.state = "ready";
    st_16.available_version = "0.5.16";
    st_16.layer = "delta";
    st_16.downloaded_bytes = 123;
    st_16.full_archive_bytes = 456;
    auto rec_pend = zan::ReconcileUpdateStatus("0.5.14", st_16, sel_pend, false);
    assert(rec_pend.state == "ready" && rec_pend.available_version == "0.5.16" &&
           rec_pend.layer == "full" && rec_pend.downloaded_bytes == 123 && rec_pend.full_archive_bytes == 456);
    // (2) Missing zan-updater.exe or Uninstall.exe (application_complete=false) -> stays error, not ready.
    zan::StagedAppTarget no_pend{};
    auto sel_incomp = zan::SelectMachineStagedTarget("0.5.14", no_pend, false, m_v1_15, "0.5.15", false, "", "", false);
    assert(!sel_incomp.valid);
    zan::UpdateStatusInfo st_err;
    st_err.state = "error";
    st_err.message = "Incomplete machine installation.";
    auto rec_err = zan::ReconcileUpdateStatus("0.5.14", st_err, sel_incomp, false);
    assert(rec_err.state == "error");
    // (3) .zan-installed v1 followed by v2 -> treated as v2, does not match Application\.
    auto sel_v2 = zan::SelectMachineStagedTarget("0.5.14", no_pend, false, v1_then_v2, "0.5.15", true, "", "", false);
    assert(!sel_v2.valid);
    // (4) Leftover current.json (app-0.5.15) + committed v1 (Application=0.5.16) -> matches Application 0.5.16.
    auto m_v1_16 = zan::ParseMachineInstalledMarker("zan=0.5.16\r\nlayout=machine-application-v1\r\n");
    auto sel_v1_16 = zan::SelectMachineStagedTarget("0.5.14", no_pend, false, m_v1_16, "0.5.16", true, "0.5.15", "app-0.5.15", true);
    assert(sel_v1_16.valid && sel_v1_16.version == "0.5.16");
    // (5) status.json has 0.5.16 layer=delta bytes=123 total=34567 + no valid pending + disk Application=0.5.15 -> ready 0.5.15 with cleared layer/bytes/total.
    auto sel_15 = zan::SelectMachineStagedTarget("0.5.14", no_pend, false, m_v1_15, "0.5.15", true, "", "", false);
    assert(sel_15.valid && sel_15.version == "0.5.15");
    st_16.total_bytes = 34567;
    auto rec_15 = zan::ReconcileUpdateStatus("0.5.14", st_16, sel_15, false);
    assert(rec_15.state == "ready" && rec_15.available_version == "0.5.15" &&
           rec_15.layer.empty() && rec_15.downloaded_bytes == 0 &&
           rec_15.full_archive_bytes == 0 && rec_15.total_bytes == 0);
    // (6) check_running=true with downloading 0.5.16 preserves progress over committed 0.5.15;
    // check_running=false or error falls back to ready 0.5.15 with layer/bytes/total cleared.
    zan::UpdateStatusInfo dl_16;
    dl_16.state = "downloading";
    dl_16.available_version = "0.5.16";
    dl_16.layer = "delta";
    dl_16.downloaded_bytes = 456;
    dl_16.total_bytes = 34567;
    auto rec_dl_live = zan::ReconcileUpdateStatus("0.5.14", dl_16, sel_15, false, true);
    assert(rec_dl_live.state == "downloading" && rec_dl_live.available_version == "0.5.16" &&
           rec_dl_live.layer == "delta" && rec_dl_live.downloaded_bytes == 456 &&
           rec_dl_live.total_bytes == 34567);
    auto rec_dl_done = zan::ReconcileUpdateStatus("0.5.14", dl_16, sel_15, false, false);
    assert(rec_dl_done.state == "ready" && rec_dl_done.available_version == "0.5.15" &&
           rec_dl_done.layer.empty() && rec_dl_done.downloaded_bytes == 0 &&
           rec_dl_done.full_archive_bytes == 0 && rec_dl_done.total_bytes == 0);
    zan::UpdateStatusInfo err_16 = dl_16;
    err_16.state = "error";
    err_16.message = "network error";
    auto rec_err_16 = zan::ReconcileUpdateStatus("0.5.14", err_16, sel_15, false, true);
    assert(rec_err_16.state == "ready" && rec_err_16.available_version == "0.5.15" &&
           rec_err_16.layer.empty() && rec_err_16.downloaded_bytes == 0 &&
           rec_err_16.full_archive_bytes == 0 && rec_err_16.total_bytes == 0 &&
           rec_err_16.message.empty() && rec_err_16.source.empty());
    err_16.source = "relaunch";
    auto rec_relaunch_err_16 = zan::ReconcileUpdateStatus("0.5.14", err_16, sel_15, false, true);
    assert(rec_relaunch_err_16.state == "ready" && rec_relaunch_err_16.message == "network error" &&
           rec_relaunch_err_16.source == "relaunch");
    auto m = zan::ResolveUpdaterPaths("C:\\Program Files\\Zan\\Application", false, "C:\\Program Files\\Zan");
    assert(m.is_machine_install);
    assert(m.updater_exe == "C:\\Program Files\\Zan\\zan-updater.exe");
    auto u = zan::ResolveUpdaterPaths("C:\\Program Files\\Zan\\Application", false, "");
    assert(!u.is_machine_install);
    assert(zan::MacPendingMatchesInstallRoot("/Applications/Zan.app", "/Applications/Zan.app"));
    assert(zan::MacPendingMatchesInstallRoot("/Applications/Zan.app/", "/Applications/Zan.app"));
    assert(zan::MacPendingMatchesInstallRoot("/Applications/Zan.app", "/Applications/Zan.app/"));
    assert(!zan::MacPendingMatchesInstallRoot("/Users/lin/Downloads/Zan.app", "/Applications/Zan.app"));
    assert(!zan::MacPendingMatchesInstallRoot("", "/Applications/Zan.app"));
    assert(!zan::MacPendingMatchesInstallRoot("/Applications/Zan.app", ""));
    assert(!zan::MacPendingMatchesInstallRoot("", ""));

    // RFC 3339 parser: epoch, fractional seconds, offsets, leap years, invalid inputs.
    assert(zan::ParseRfc3339UtcEpochSeconds("1970-01-01T00:00:00Z") == 0);
    assert(zan::ParseRfc3339UtcEpochSeconds("2026-12-23T02:05:29Z") == 1797991529);
    assert(zan::ParseRfc3339UtcEpochSeconds("2026-12-23t02:05:29.987654z") == 1797991529);
    assert(zan::ParseRfc3339UtcEpochSeconds("2026-12-23T10:05:29+08:00") == 1797991529);
    assert(zan::ParseRfc3339UtcEpochSeconds("2026-12-22T18:05:29-08:00") == 1797991529);
    assert(zan::ParseRfc3339UtcEpochSeconds("2026-12-23T07:35:29+05:30") == 1797991529);
    assert(zan::ParseRfc3339UtcEpochSeconds("2024-02-29T00:00:00Z") == 1709164800);
    assert(zan::ParseRfc3339UtcEpochSeconds("2024-03-01T00:00:00Z") == 1709251200);
    assert(zan::ParseRfc3339UtcEpochSeconds("2000-02-29T00:00:00Z") == 951782400);
    assert(!zan::ParseRfc3339UtcEpochSeconds("2023-02-29T00:00:00Z").has_value());
    assert(!zan::ParseRfc3339UtcEpochSeconds("2100-02-29T00:00:00Z").has_value());
    assert(!zan::ParseRfc3339UtcEpochSeconds("2026-04-31T00:00:00Z").has_value());
    assert(!zan::ParseRfc3339UtcEpochSeconds("").has_value());
    assert(!zan::ParseRfc3339UtcEpochSeconds("not-a-timestamp").has_value());
    assert(!zan::ParseRfc3339UtcEpochSeconds("2026-12-23T02:05:29").has_value());
    assert(!zan::ParseRfc3339UtcEpochSeconds("2026-12-23T02:05:29.Z").has_value());
    assert(!zan::ParseRfc3339UtcEpochSeconds("2026-12-23T24:00:00Z").has_value());
    assert(!zan::ParseRfc3339UtcEpochSeconds("2026-12-23T02:05:29+24:00").has_value());
    assert(!zan::ParseRfc3339UtcEpochSeconds("2026-12-23T02:05:29Zextra").has_value());

    // Periodic background update check policy.
    constexpr int64_t kBaseEpoch = 1797991529;  // 2026-12-23T02:05:29Z
    {
      // Never checked -> trigger.
      zan::UpdateStatusInfo st;
      st.state = "idle";
      assert(zan::ShouldTriggerBackgroundUpdateCheck(st, false, kBaseEpoch, -1, -1, 100));
    }
    {
      // up-to-date: <4h skips, ==4h and >4h trigger.
      zan::UpdateStatusInfo st;
      st.state = "up-to-date";
      st.checked_at = "2026-12-23T02:05:29Z";
      assert(!zan::ShouldTriggerBackgroundUpdateCheck(
          st, false, kBaseEpoch + zan::kBackgroundCheckIntervalSec - 1, 100, -1, 5000));
      assert(zan::ShouldTriggerBackgroundUpdateCheck(
          st, false, kBaseEpoch + zan::kBackgroundCheckIntervalSec, 100, -1, 5000));
      assert(zan::ShouldTriggerBackgroundUpdateCheck(
          st, false, kBaseEpoch + zan::kBackgroundCheckIntervalSec + 3600, 100, -1, 5000));
      // Clock rollback (checked_at in the future) -> falls through to true (updater gates).
      assert(zan::ShouldTriggerBackgroundUpdateCheck(
          st, false, kBaseEpoch - 3600, 100, -1, 5000));
      // Extreme epoch bounds (INT64_MAX vs pre-1970 negative epoch) must not overflow under UBSan.
      zan::UpdateStatusInfo old_st;
      old_st.state = "up-to-date";
      old_st.checked_at = "1969-12-31T23:59:59Z";
      assert(zan::ParseRfc3339UtcEpochSeconds(old_st.checked_at) == -1);
      assert(zan::ShouldTriggerBackgroundUpdateCheck(
          old_st, false, (std::numeric_limits<int64_t>::max)(), 100, -1, 5000));
    }
    {
      // Terminal / in-progress / locked states never trigger.
      for (const char* blocked : {"ready", "checking", "downloading", "installing", "unsupported"}) {
        zan::UpdateStatusInfo st;
        st.state = blocked;
        st.checked_at = "2026-12-20T00:00:00Z";
        assert(!zan::ShouldTriggerBackgroundUpdateCheck(
            st, false, kBaseEpoch + 86400, 86400, -1, 5000));
      }
      zan::UpdateStatusInfo st;
      st.state = "up-to-date";
      st.checked_at = "2026-12-20T00:00:00Z";
      assert(!zan::ShouldTriggerBackgroundUpdateCheck(
          st, true, kBaseEpoch + 86400, 86400, -1, 5000));
    }
    {
      // 15-minute in-process cooldown suppresses repeated forks across ticks/windows.
      zan::UpdateStatusInfo st;
      st.state = "idle";
      assert(!zan::ShouldTriggerBackgroundUpdateCheck(
          st, false, kBaseEpoch, -1, 1000, 1000 + zan::kBackgroundSpawnCooldownSec - 1));
      assert(zan::ShouldTriggerBackgroundUpdateCheck(
          st, false, kBaseEpoch, -1, 1000, 1000 + zan::kBackgroundSpawnCooldownSec));
    }
    {
      // Error state retries with exponential backoff (15m -> 30m -> 60m -> 120m -> 240m cap).
      assert(zan::BackgroundErrorRetryCooldownSeconds(-1) == 15 * 60);
      assert(zan::BackgroundErrorRetryCooldownSeconds(0) == 15 * 60);
      assert(zan::BackgroundErrorRetryCooldownSeconds(1) == 15 * 60);
      assert(zan::BackgroundErrorRetryCooldownSeconds(2) == 30 * 60);
      assert(zan::BackgroundErrorRetryCooldownSeconds(3) == 60 * 60);
      assert(zan::BackgroundErrorRetryCooldownSeconds(4) == 120 * 60);
      assert(zan::BackgroundErrorRetryCooldownSeconds(5) == 240 * 60);
      assert(zan::BackgroundErrorRetryCooldownSeconds(6) == 240 * 60);
      assert(zan::BackgroundErrorRetryCooldownSeconds(100) == 240 * 60);

      zan::UpdateStatusInfo st;
      st.state = "error";
      st.checked_at = "2026-12-23T02:05:29Z";
      assert(!zan::ShouldTriggerBackgroundUpdateCheck(
          st, false, kBaseEpoch + 1200, 1200, 1000, 1000 + zan::kBackgroundSpawnCooldownSec - 1, 1));
      assert(zan::ShouldTriggerBackgroundUpdateCheck(
          st, false, kBaseEpoch + 1200, 1200, 1000, 1000 + zan::kBackgroundSpawnCooldownSec, 1));
      assert(!zan::ShouldTriggerBackgroundUpdateCheck(
          st, false, kBaseEpoch + 3600, 3600, 1000, 1000 + 30 * 60 - 1, 2));
      assert(zan::ShouldTriggerBackgroundUpdateCheck(
          st, false, kBaseEpoch + 3600, 3600, 1000, 1000 + 30 * 60, 2));
      assert(!zan::ShouldTriggerBackgroundUpdateCheck(
          st, false, kBaseEpoch + 86400, 86400, 1000, 1000 + 240 * 60 - 1, 5));
      assert(zan::ShouldTriggerBackgroundUpdateCheck(
          st, false, kBaseEpoch + 86400, 86400, 1000, 1000 + 240 * 60, 5));
      assert(zan::ShouldTriggerBackgroundUpdateCheck(
          st, false, kBaseEpoch + 1200, 1200, -1, 2000, 0));
      // UBSan extreme monotonic upper-bound check under max backoff.
      assert(!zan::ShouldTriggerBackgroundUpdateCheck(
          st, false, kBaseEpoch + 1200, 1200,
          (std::numeric_limits<int64_t>::max)() - 100,
          (std::numeric_limits<int64_t>::max)(), 5));
      // Non-error state keeps base 15m cooldown even if a stale error count is passed.
      zan::UpdateStatusInfo idle_st;
      idle_st.state = "idle";
      assert(zan::ShouldTriggerBackgroundUpdateCheck(
          idle_st, false, kBaseEpoch, -1, 1000, 1000 + 15 * 60, 5));
      // NextBackgroundErrorSpawns: in-progress states preserve counter; only
      // explicit success ("up-to-date" / "ready") resets it to 0.
      for (const char* mid : {"checking", "downloading", "installing", "idle", "unsupported"}) {
        assert(zan::NextBackgroundErrorSpawns(mid, 3, false) == 3);
        assert(zan::NextBackgroundErrorSpawns(mid, 3, true) == 3);
      }
      assert(zan::NextBackgroundErrorSpawns("error", 3, false) == 3);
      assert(zan::NextBackgroundErrorSpawns("error", 3, true) == 4);
      assert(zan::NextBackgroundErrorSpawns("error", 8, true) == 8);
      assert(zan::NextBackgroundErrorSpawns("up-to-date", 5, false) == 0);
      assert(zan::NextBackgroundErrorSpawns("ready", 5, false) == 0);

      // 24h simulation with 5-minute ticks under persistent error, with
      // interleaved multi-window ticks observing checking/downloading/installing
      // during each retry before it fails back to error: still exactly 10 spawns.
      int64_t last_mono = -1;
      int err_spawns = 0;
      int total_spawns = 0;
      for (int64_t t = 5 * 60; t <= 24 * 3600; t += 5 * 60) {
        // Simulate another window ticking mid-download (must not wipe backoff).
        if (last_mono >= 0 && (t - last_mono) <= 10 * 60) {
          const char* in_prog = ((t - last_mono) <= 5 * 60) ? "downloading" : "installing";
          zan::UpdateStatusInfo mid_st;
          mid_st.state = in_prog;
          err_spawns = zan::NextBackgroundErrorSpawns(mid_st.state, err_spawns, false);
          assert(!zan::ShouldTriggerBackgroundUpdateCheck(
              mid_st, true, kBaseEpoch + t, 0, last_mono, t, err_spawns));
          continue;
        }
        err_spawns = zan::NextBackgroundErrorSpawns(st.state, err_spawns, false);
        if (zan::ShouldTriggerBackgroundUpdateCheck(
                st, false, kBaseEpoch + t, 0, last_mono, t, err_spawns)) {
          last_mono = t;
          err_spawns = zan::NextBackgroundErrorSpawns(st.state, err_spawns, true);
          ++total_spawns;
        }
      }
      assert(total_spawns == 10);
      assert(err_spawns == 8);
      // Once a retry succeeds ("up-to-date" or "ready"), backoff resets to 15m.
      err_spawns = zan::NextBackgroundErrorSpawns("up-to-date", err_spawns, false);
      assert(err_spawns == 0);
      assert(zan::BackgroundErrorRetryCooldownSeconds(err_spawns) == 15 * 60);
    }
    {
      // Missing or unparseable checkedAt falls back to status.json mtime for up-to-date.
      zan::UpdateStatusInfo st;
      st.state = "up-to-date";
      st.checked_at = "not-rfc3339";
      assert(!zan::ShouldTriggerBackgroundUpdateCheck(
          st, false, kBaseEpoch, zan::kBackgroundCheckIntervalSec - 1, -1, 5000));
      assert(zan::ShouldTriggerBackgroundUpdateCheck(
          st, false, kBaseEpoch, zan::kBackgroundCheckIntervalSec, -1, 5000));
      assert(zan::ShouldTriggerBackgroundUpdateCheck(
          st, false, kBaseEpoch, -1, -1, 5000));
      st.state = "idle";
      st.checked_at = "";
      assert(zan::ShouldTriggerBackgroundUpdateCheck(
          st, false, kBaseEpoch, 60, -1, 5000));
    }
    return 0;
  }
  if (argc == 2 && std::string(argv[1]) == "--batch") {
    char buf[8192];
    while (std::fgets(buf, sizeof(buf), stdin) != nullptr) {
      std::string line(buf);
      while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) {
        line.pop_back();
      }
      std::string f[16];
      size_t pos = 0;
      int n = 0;
      while (n < 16) {
        size_t tab = line.find('\t', pos);
        if (tab == std::string::npos) {
          f[n++] = line.substr(pos);
          break;
        }
        f[n++] = line.substr(pos, tab - pos);
        pos = tab + 1;
      }
      if (n != 16) {
        std::fprintf(stderr, "batch line expected 16 fields, got %d\n", n);
        return 2;
      }
      EvalCase(f[0], f[1] == "1", f[2], f[3], f[4], f[5],
               std::atoll(f[6].c_str()), std::atoll(f[7].c_str()), f[8], f[9],
               f[10] == "1", f[11], f[12],
               std::atoll(f[13].c_str()), std::atoll(f[14].c_str()), f[15] == "1");
      std::fflush(stdout);
    }
    return 0;
  }
  if (argc != 17) {
    std::fprintf(stderr, "usage: harness bundle_ver is_mac state st_cur avail layer dl full msg source pend_valid pend_ver pend_method pend_dl pend_full pend_resume\n");
    return 2;
  }
  return EvalCase(argv[1], std::string(argv[2]) == "1", argv[3], argv[4], argv[5], argv[6],
                  std::atoll(argv[7]), std::atoll(argv[8]), argv[9], argv[10],
                  std::string(argv[11]) == "1", argv[12], argv[13],
                  std::atoll(argv[14]), std::atoll(argv[15]), std::string(argv[16]) == "1");
}
"""


def run_cpp(bin_path: Path | subprocess.Popen, *, bundle_ver: str, is_mac: bool,
            status_obj: dict, staged: dict | None = None) -> tuple[str, str, str, str, int, str, str]:
    st_t = staged or {}
    fields = [
        bundle_ver,
        "1" if is_mac else "0",
        str(status_obj.get("state", "")),
        str(status_obj.get("currentVersion", "")),
        str(status_obj.get("availableVersion", "")),
        str(status_obj.get("layer", "")),
        str(int(status_obj.get("downloadedBytes", 0) or 0)),
        str(int(status_obj.get("fullArchiveBytes", 0) or 0)),
        str(status_obj.get("message", "")),
        str(status_obj.get("source", "")),
        "1" if st_t.get("valid") else "0",
        str(st_t.get("version", "")),
        str(st_t.get("method", "")),
        str(int(st_t.get("downloadedBytes", 0) or 0)),
        str(int(st_t.get("fullArchiveBytes", 0) or 0)),
        "1" if st_t.get("resume") else "0",
    ]
    if isinstance(bin_path, subprocess.Popen):
        assert bin_path.stdin is not None and bin_path.stdout is not None
        bin_path.stdin.write("\t".join(fields) + "\n")
        bin_path.stdin.flush()
        out = bin_path.stdout.readline().rstrip("\r\n")
        if not out:
            raise RuntimeError(f"harness --batch exited early (rc={bin_path.poll()})")
    else:
        out = subprocess.check_output([str(bin_path), *fields], text=True).rstrip("\r\n")
    st, cur, avail, layer, pct, msg, src = out.split("|", 6)
    return st, cur, avail, layer, int(pct), msg, src


def prebuilt_updater_bin(env: dict[str, str] | None = None) -> Path | None:
    """`ZAN_PREBUILT_UPDATER_BIN` names a zan-updater built before this test (run_win_ci.py builds it once,
    ahead of its lanes, so only one pionc writes PION_CACHE_DIR at a time). Unset or empty: build it here."""
    raw = (os.environ if env is None else env).get("ZAN_PREBUILT_UPDATER_BIN", "")
    if not raw:
        return None
    path = Path(raw)
    if not path.is_file():
        raise FileNotFoundError(f"ZAN_PREBUILT_UPDATER_BIN={raw!r} is not a file")
    return path


def updater_build_command(pionc: str | None, prebuilt: Path | None, updater_bin: Path) -> list[str] | None:
    """The pionc command that builds zan-updater here, or None when it is prebuilt or $PIONC is unset."""
    if not pionc or prebuilt is not None:
        return None
    return [pionc, "build", "--locked", str(ROOT / "updater/pion/updater"), "-o", str(updater_bin)]


def main() -> None:
    state_src = (ROOT / "updater/pion/src/state.pion").read_text(encoding="utf-8")
    wire_names = state_src[state_src.index("pub fn UpdateState::wire_name"):]
    states = set(re.findall(r'=> "([a-z0-9_-]+)"', wire_names[:wire_names.index("\n}\n")]))
    assert "staged_app" in states and "up_to_date" in states, f"Unexpected updater states: {states}"

    # Verify non-blocking ThreadPool relaunch + check.lock probe + pending.json parsing in C++ host.
    sidebar_src = (ROOT / "engine/overlay/chrome/browser/ui/zan/zan_invar_sidebar.cc").read_text(encoding="utf-8")
    assert "base::BindOnce(&LaunchUpdaterRelaunch, user_data_dir, exe_dir)" in sidebar_src, (
        "restartToUpdate must run LaunchUpdaterRelaunch on ThreadPool (MayBlock), never on UI thread"
    )
    assert "startup_update_refresh_timer_.Start(" in sidebar_src and "base::Seconds(25)" in sidebar_src, (
        "Attach must schedule a 25s startup refresh to pick up launcher's 15s cold-start check"
    )
    assert "base::BindRepeating(&ZanInvarSidebar::OnUpdateStatusPollTick" in sidebar_src, (
        "5m update_status_poll_timer_ must dispatch OnUpdateStatusPollTick"
    )
    assert "base::BindOnce(&LaunchBackgroundUpdateCheckIfDue, user_data_dir," in sidebar_src, (
        "OnUpdateStatusPollTick must dispatch LaunchBackgroundUpdateCheckIfDue on ThreadPool"
    )
    assert "base::BindOnce(&ZanInvarSidebar::OnBackgroundUpdateCheckSpawned" in sidebar_src, (
        "OnUpdateStatusPollTick must wire OnBackgroundUpdateCheckSpawned reply"
    )
    assert "startup_update_refresh_timer_.Stop();" in sidebar_src, (
        "Detach must stop startup_update_refresh_timer_"
    )
    bridge_src = (ROOT / "engine/overlay/chrome/browser/ui/zan/zan_updater_bridge.cc").read_text(encoding="utf-8")
    bg_start = bridge_src.index("bool LaunchBackgroundUpdateCheckIfDue(")
    bg_end = bridge_src.index("bool LaunchUpdaterRelaunch(", bg_start)
    bg_body = bridge_src[bg_start:bg_end]
    assert "ShouldTriggerBackgroundUpdateCheck(" in bg_body, (
        "LaunchBackgroundUpdateCheckIfDue must gate spawns with ShouldTriggerBackgroundUpdateCheck"
    )
    assert 'cmd.AppendArg("--min-interval");' in bg_body and 'cmd.AppendArg("4h");' in bg_body, (
        "LaunchBackgroundUpdateCheckIfDue must pass --min-interval 4h"
    )
    assert "--force" not in bg_body and "--startup-delay" not in bg_body, (
        "LaunchBackgroundUpdateCheckIfDue must not pass --force or --startup-delay"
    )
    assert 'cmd.AppendArg("--watch-pid");' in bg_body, (
        "LaunchBackgroundUpdateCheckIfDue must pass --watch-pid on macOS"
    )
    assert "ReapChildProcessAsync(std::move(proc));" in bg_body, (
        "LaunchBackgroundUpdateCheckIfDue must reap child process asynchronously on POSIX/macOS"
    )
    reap_start = bridge_src.index("void OnMacChildProcessExited(")
    reap_end = bridge_src.index("}  // namespace", reap_start)
    reap_body = bridge_src[reap_start:reap_end]
    assert "DISPATCH_SOURCE_TYPE_PROC" in reap_body and "base::EnsureProcessGetsReaped(std::move(proc));" in reap_body, (
        "ReapChildProcessAsync must reap via kqueue/libdispatch on macOS and EnsureProcessGetsReaped on Linux"
    )
    assert "::waitpid(pid, &status, 0)" in reap_body and "WNOHANG" not in reap_body, (
        "macOS reaper must use blocking waitpid(0) on utility queue so NOTE_EXIT before SZOMB cannot leak zombies"
    )
    assert "dispatch_async_f(" in reap_body and "ReapMacChildProcessBlocking" in reap_body, (
        "macOS reaper must fall back to async blocking waitpid if dispatch_source_create returns null"
    )
    lock_idx = bg_body.index("base::AutoLock lock(*g_bg_check_lock);")
    mono_idx = bg_body.index("const int64_t now_mono_sec =")
    assert lock_idx < mono_idx, (
        "now_mono_sec must be sampled inside g_bg_check_lock so concurrent windows cannot bypass cooldown"
    )
    assert 'meta.info.state != "error"' not in bg_body, (
        "must not reset g_consecutive_error_spawns on non-error (in-progress checking/downloading would wipe backoff)"
    )
    pre_idx = bg_body.index("NextBackgroundErrorSpawns(", lock_idx)
    post_idx = bg_body.index("NextBackgroundErrorSpawns(", pre_idx + 1)
    assert lock_idx < pre_idx < mono_idx < post_idx, (
        "g_consecutive_error_spawns must transition via NextBackgroundErrorSpawns before and after ShouldTriggerBackgroundUpdateCheck inside g_bg_check_lock"
    )
    assert "WaitForExit" not in bg_body, (
        "LaunchBackgroundUpdateCheckIfDue must never block waiting for child exit"
    )
    assert "IsCheckLockHeld(" in bridge_src, "bridge must probe check.lock contention cleanly"
    assert 'updates_dir.AppendASCII("pending.json")' in bridge_src, "bridge must parse pending.json"
    assert "paths.is_machine_install" in bridge_src and 'pending_target.method == "installer"' in bridge_src, (
        "bridge must reconcile PF64 pending.json installer targets"
    )
    machine_branch = bridge_src.index("else if (paths.is_machine_install)")
    pending_idx = bridge_src.index('updates_dir.AppendASCII("pending.json")', machine_branch)
    committed_idx = bridge_src.index("ParseMachineInstalledMarker(", machine_branch)
    select_idx = bridge_src.index("SelectMachineStagedTarget(", machine_branch)
    assert machine_branch < pending_idx < committed_idx < select_idx, (
        "machine branch must evaluate pending.json before committed Application/current.json"
    )
    assert 'install_root_path.AppendASCII("Application")' in bridge_src[committed_idx:select_idx]
    assert 'install_root_path.AppendASCII("current.json")' in bridge_src[committed_idx:select_idx]
    assert "HasRequiredMachineFiles(" in bridge_src[committed_idx:select_idx]
    assert bridge_src[machine_branch:select_idx].count("base::PathExists(staging_marker)") == 2, (
        "machine committed probe must check .zan-staging both before and after reading marker/version"
    )
    assert "IsMacPlatform(), check_running);" in bridge_src, (
        "bridge must pass check_running to ReconcileUpdateStatus so in-flight higher-version progress is preserved"
    )
    assert "ConfirmedWindowsMachineRoot()" in bridge_src, (
        "bridge must confirm PF64 machine install root before selecting root zan-updater.exe"
    )
    assert '".zan-installed"' in bridge_src and '".zan-staging"' in bridge_src and "HasMachineLayoutMarker(" in bridge_src, (
        "bridge ConfirmedWindowsMachineRoot must recognize both .zan-installed and .zan-staging markers"
    )
    assert "opts.current_directory = base::FilePath::FromUTF8Unsafe(paths.install_root);" in bridge_src, (
        "bridge must set LaunchOptions.current_directory to install_root in machine mode so helper never locks Application"
    )
    assert "MacPendingMatchesInstallRoot(" in bridge_src, (
        "bridge must verify macOS pending.json installPath matches running install_root"
    )
    assert "opts.new_process_group = true;" in bridge_src, (
        "bridge must detach macOS zan-updater relaunch into a new process group"
    )
    assert 'd.Set("source", info.source);' in bridge_src, (
        "bridge must forward UpdateStatusInfo.source in UpdateStatusToDict"
    )
    assert bridge_src.count("fallback.source.clear();") >= 2, (
        "RunCheckForUpdatesBlocking must clear fallback.source when overriding fallback.message"
    )
    overlay_src = (ROOT / "engine/overlay/chrome/browser/ui/zan/zan_overlay_widget.cc").read_text(encoding="utf-8")
    assert 'scope == "about"' in overlay_src, "ZanOverlayWidget::ShowFromHost must preserve scope=about"

    with tempfile.TemporaryDirectory(prefix="zan_updater_wire_") as td:
        tmp = Path(td)
        cpp_src = tmp / "harness.cc"
        cpp_bin = tmp / f"harness{EXE_EXT}"
        cpp_src.write_text(CPP_HARNESS, encoding="utf-8")
        pionc = os.environ.get("PIONC")
        prebuilt = prebuilt_updater_bin()
        updater_bin = prebuilt or tmp / f"zan-updater{EXE_EXT}"

        # Compile the C++20 harness (via ZAN_CPP_CAS_DIR when set) and (when $PIONC is set and nothing is prebuilt)
        # build zan-updater concurrently.
        with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
            cpp_fut = pool.submit(
                cas_check_call,
                [
                    *cxx_command(CXX), "-std=c++20", "-Wall", "-Wextra", "-Werror",
                    f"-I{ROOT / 'engine/overlay'}",
                    str(cpp_src), "-o", str(cpp_bin),
                ],
                cpp_bin,
                work=tmp,
            )
            build_cmd = updater_build_command(pionc, prebuilt, updater_bin)
            pion_fut = pool.submit(subprocess.check_call, build_cmd) if build_cmd else None
            cpp_fut.result()
            if pion_fut is not None:
                pion_fut.result()

        # Run all 30+ policy evaluations through one persistent `--batch` harness process (avoiding 30+ CreateProcess
        # spawns on Windows while exercising the exact same C++ functions and assertions).
        batch = subprocess.Popen(
            [str(cpp_bin), "--batch"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            text=True,
        )
        try:
            for state in sorted(states):
                st, _, _, _, _, _, _ = run_cpp(
                    batch, bundle_ver="0.3.0", is_mac=False,
                    status_obj={"state": state, "currentVersion": "0.3.0", "availableVersion": "0.3.1", "layer": "delta"},
                )
                if state != "idle":
                    assert st != "idle", f"Updater wire state {state!r} collapsed to 'idle'!"

            # 1. Windows installed mode (delta & full): requires verified current.json + app-<ver>/chrome.exe.
            win_delta = {
                "state": "staged_app",
                "currentVersion": "0.3.0",
                "availableVersion": "0.3.1",
                "layer": "delta",
                "downloadedBytes": 12_000_000,
                "fullArchiveBytes": 180_000_000,
            }
            win_staged = {"valid": True, "version": "0.3.1", "method": "", "downloadedBytes": 0, "fullArchiveBytes": 0}
            assert run_cpp(batch, bundle_ver="0.3.0", is_mac=False, status_obj=win_delta, staged=win_staged)[:5] == (
                "ready", "0.3.0", "0.3.1", "delta", 93
            )
            assert run_cpp(batch, bundle_ver="0.3.0", is_mac=False, status_obj=win_delta, staged=None)[:5] == (
                "up-to-date", "0.3.0", "", "", 0
            )

            # 1b. Windows PF64 machine install mode: staged Setup pending.json (method="installer") -> ready/full.
            pf64_status = {
                "state": "staged_app",
                "currentVersion": "0.4.6",
                "availableVersion": "0.4.7",
                "layer": "full",
                "downloadedBytes": 95_000_000,
                "fullArchiveBytes": 95_000_000,
            }
            pf64_staged = {
                "valid": True,
                "version": "0.4.7",
                "method": "installer",
                "downloadedBytes": 95_000_000,
                "fullArchiveBytes": 95_000_000,
            }
            assert run_cpp(batch, bundle_ver="0.4.6", is_mac=False, status_obj=pf64_status, staged=pf64_staged)[:5] == (
                "ready", "0.4.6", "0.4.7", "full", 0
            )
            assert run_cpp(batch, bundle_ver="0.3.1", is_mac=False, status_obj=win_delta, staged=win_staged)[:5] == (
                "up-to-date", "0.3.1", "", "", 0
            )
            # 1c. A PF64 Setup that swapped in 0.4.7 and stopped: the tree already says 0.4.7, and the
            # updater stages 0.4.7 again with "resume". Only that flag offers the same version.
            pf64_resume_status = dict(pf64_status, currentVersion="0.4.7")
            assert run_cpp(batch, bundle_ver="0.4.7", is_mac=False, status_obj=pf64_resume_status,
                           staged=dict(pf64_staged, resume=True))[:3] == ("ready", "0.4.7", "0.4.7")
            assert run_cpp(batch, bundle_ver="v0.4.7", is_mac=False, status_obj=pf64_resume_status,
                           staged=dict(pf64_staged, resume=True))[:3] == ("ready", "v0.4.7", "0.4.7")
            assert run_cpp(batch, bundle_ver="0.4.7", is_mac=False, status_obj=pf64_resume_status,
                           staged=dict(pf64_staged, version="0.4.6", resume=True))[:3] == ("up-to-date", "0.4.7", "")
            assert run_cpp(batch, bundle_ver="0.4.7", is_mac=False, status_obj=pf64_resume_status,
                           staged=pf64_staged)[:3] == ("up-to-date", "0.4.7", "")
            assert run_cpp(batch, bundle_ver="0.4.8", is_mac=False, status_obj=pf64_resume_status,
                           staged=dict(pf64_staged, resume=True))[:3] == ("up-to-date", "0.4.8", "")
            # A "v" on either side is the same version: the resume is still offered, nothing older or newer.
            assert run_cpp(batch, bundle_ver="v0.4.7", is_mac=False, status_obj=pf64_resume_status,
                           staged=dict(pf64_staged, resume=True))[0] == "ready"
            assert run_cpp(batch, bundle_ver="v0.4.7", is_mac=False, status_obj=pf64_resume_status,
                           staged=pf64_staged)[0] == "up-to-date"
            # The two states the updater's check writes around a resume (machine_client.pion and its tests):
            # swapped but uncommitted -> staged_app with resume=true -> ready; finished, recorded or not ->
            # status up_to_date with the kept pending's resume cleared -> up-to-date.
            assert run_cpp(batch, bundle_ver="0.4.7", is_mac=False, status_obj=dict(pf64_resume_status, state="staged_app"),
                           staged=dict(pf64_staged, resume=True))[0] == "ready"
            assert run_cpp(batch, bundle_ver="0.4.7", is_mac=False,
                           status_obj={"state": "up_to_date", "currentVersion": "0.4.7"},
                           staged=dict(pf64_staged, resume=False))[:3] == ("up-to-date", "0.4.7", "")
            win_full = dict(win_delta, layer="full", downloadedBytes=180_000_000)
            assert run_cpp(batch, bundle_ver="0.3.0", is_mac=False, status_obj=win_full, staged=win_staged)[:5] == (
                "ready", "0.3.0", "0.3.1", "full", 0
            )
            assert run_cpp(batch, bundle_ver="0.3.1", is_mac=False, status_obj=win_full, staged=win_staged)[:5] == (
                "up-to-date", "0.3.1", "", "", 0
            )

            # 2. Long numeric SemVer prerelease ordering (matches the updater's int64 without C++ overflow).
            for before, after in [
                ("0.3.4-preview.9", "0.3.4-preview.10"),
                ("0.3.4-preview.99999999999999", "0.3.4-preview.100000000000000"),
            ]:
                pre_st = dict(win_delta, currentVersion=before, availableVersion=after)
                pre_staged = {"valid": True, "version": after, "method": "", "downloadedBytes": 0, "fullArchiveBytes": 0}
                assert run_cpp(batch, bundle_ver=before, is_mac=False, status_obj=pre_st, staged=pre_staged)[0] == "ready"
                assert run_cpp(batch, bundle_ver=after, is_mac=False, status_obj=pre_st, staged=pre_staged)[0] == "up-to-date"

            # 1d. Machine layout marker helper and ResolveUpdaterPaths (P1-1b):
            subprocess.check_call([str(cpp_bin), "--check-markers"])

            # 3. macOS Layer B pending.json survives subsequent manifest_expired check error.
            mac_pend = {"valid": True, "version": "0.3.2", "method": "delta", "downloadedBytes": 12_000_000, "fullArchiveBytes": 180_000_000}
            assert run_cpp(batch, bundle_ver="0.3.0", is_mac=True, status_obj=win_delta, staged=mac_pend)[:5] == (
                "ready", "0.3.0", "0.3.2", "delta", 93
            )
            assert run_cpp(batch, bundle_ver="0.3.0", is_mac=True, status_obj=win_delta, staged=None)[:5] == (
                "up-to-date", "0.3.0", "", "", 0
            )
            expired_st = {"state": "manifest_expired", "currentVersion": "0.3.0", "message": "manifest expired"}
            assert run_cpp(batch, bundle_ver="0.3.0", is_mac=True, status_obj=expired_st, staged=mac_pend) == (
                "ready", "0.3.0", "0.3.2", "delta", 93, "", ""
            )
            # 3b. macOS relaunch failure: unrecoverable/readonly/permission failures drop pending.json -> error (no ready loop);
            # retryable Busy keeps pending.json -> ready while preserving the failure message and source="relaunch".
            for raw_state, msg in [
                ("error", "The downloaded update couldn't be verified. Check for updates to download it again."),
                ("readonly_install", "Zan is running from a disk image or read-only location. Move Zan.app to Applications and reopen to update."),
                ("permission_required", "No permission to update Zan's folder. Move Zan.app to a writable Applications folder and reopen."),
            ]:
                st_fail = {"state": raw_state, "currentVersion": "0.3.0", "availableVersion": "0.3.2", "layer": "delta", "message": msg, "source": "relaunch"}
                assert run_cpp(batch, bundle_ver="0.3.0", is_mac=True, status_obj=st_fail, staged=None) == (
                    "error", "0.3.0", "0.3.2", "delta", 0, msg, "relaunch"
                )
            busy_st = {"state": "error", "currentVersion": "0.3.0", "availableVersion": "0.3.2", "layer": "delta",
                       "message": "Another Zan window is still open. Close it and click Restart to Update to try again.",
                       "source": "relaunch"}
            assert run_cpp(batch, bundle_ver="0.3.0", is_mac=True, status_obj=busy_st, staged=mac_pend) == (
                "ready", "0.3.0", "0.3.2", "delta", 93,
                "Another Zan window is still open. Close it and click Restart to Update to try again.",
                "relaunch",
            )
            # 3c. Stale relaunch error clears to up-to-date once bundle_version >= availableVersion,
            # while a relaunch error for a still-newer availableVersion is preserved.
            relaunch_err_17 = {"state": "error", "currentVersion": "0.5.16", "availableVersion": "0.5.17",
                               "layer": "full", "message": "Permission denied updating Zan.app.", "source": "relaunch"}
            assert run_cpp(batch, bundle_ver="0.5.17", is_mac=True, status_obj=relaunch_err_17, staged=None) == (
                "up-to-date", "0.5.17", "", "", 0, "", ""
            )
            assert run_cpp(batch, bundle_ver="0.5.17", is_mac=True,
                           status_obj=dict(relaunch_err_17, availableVersion="0.5.16"), staged=None) == (
                "up-to-date", "0.5.17", "", "", 0, "", ""
            )
            assert run_cpp(batch, bundle_ver="0.5.17", is_mac=True,
                           status_obj=dict(relaunch_err_17, availableVersion="0.5.18"), staged=None) == (
                "error", "0.5.17", "0.5.18", "full", 0, "Permission denied updating Zan.app.", "relaunch"
            )

            # 4. Retired WebUI Layer A shell status never promotes unbooted version above bundle_version.
            shell_st = {"state": "up_to_date", "currentVersion": "0.3.3", "layer": "shell"}
            assert run_cpp(batch, bundle_ver="0.3.2", is_mac=True, status_obj=shell_st)[:5] == (
                "up-to-date", "0.3.2", "", "", 0
            )

            # 5. Real updater CLI check (when $PIONC is set or a prebuilt one is given) confirms the Pion binary runs.
            cli_cases = 0
            if pionc or prebuilt is not None:
                ud = tmp / "ud_verify"
                (ud / "updates").mkdir(parents=True)
                # A status a retired WebUI Layer A build left behind, read back through the real updater CLI.
                (ud / "updates/status.json").write_text(json.dumps({
                    "state": "staged_app", "currentVersion": "0.3.1", "bundleVersion": "0.3.0",
                    "availableVersion": "0.3.2", "layer": "shell",
                }), encoding="utf-8")
                st = json.loads(subprocess.check_output([str(updater_bin), "status", "--user-data-dir", str(ud)]))
                # Native GPU build keeps authoritative bundle_version 0.3.0 while preserving staged Layer B 0.3.2:
                assert run_cpp(batch, bundle_ver="0.3.0", is_mac=True, status_obj=st, staged=mac_pend)[:5] == (
                    "ready", "0.3.0", "0.3.2", "delta", 93
                )
                cli_cases += 1
        finally:
            if batch.stdin is not None:
                batch.stdin.close()
            if batch.stdout is not None:
                batch.stdout.close()
            rc = batch.wait()
        assert rc == 0, f"harness --batch exited with {rc}"

        print(f"UPDATER_WIRE_PARITY_PASS states={len(states)} cli_cases={cli_cases}")


if __name__ == "__main__":
    main()
