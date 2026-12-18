"""Reopen the native recorder after an unfinished browser probe and verify its export."""
from pathlib import Path
import json
import os
import subprocess
import tempfile

from cpp_host_harness import cas_check_call, cxx_command, exe_name

source = r'''
#include "desktop.hpp"
#include <future>
#include <iostream>

namespace frame_log {
fs::path root;
std::promise<void> second_snapshot;
fs::path user_data_dir() { return root; }
std::string os_version() {
  static unsigned calls = 0;
  if (++calls == 2) second_snapshot.set_value();
  return "Test";
}
fs::path choose_destination(int) { return {}; }
bool save_atomically(const fs::path&, const std::string&) { return false; }
}

int main(int argc, char** argv) {
  if (argc != 3) return 2;
  frame_log::root = argv[1];
  if (std::string_view(argv[2]) == "before-loader") std::_Exit(7);
  auto ready = frame_log::second_snapshot.get_future();
  zan_diag_setup_v1(nullptr, std::string_view(argv[2]) == "disabled" ? 0 : 1);
  if (std::string_view(argv[2]).starts_with("pending-")) {
    ZanDiagEvent e{};
    e.utc_ms = frame_log::now_ms();
    e.kind = 1; e.phase = 1; e.sequence = 23; e.duration_us = 256000;
    zan_diag_heartbeat_v2(&e, -1, 0);
  }
  zan_diag_prepare(1, "1", 1, 100, 60);
  zan_diag_prepare(2, "1", 1, 100, 60);
  if (ready.wait_for(std::chrono::seconds(15)) != std::future_status::ready) return 3;
  if (zan_diag_state(1) != 1) return 4;
  for (int i = 0, n = zan_diag_pages(1); i < n; ++i)
    std::cout << zan_diag_page(1, i);
  std::cout << std::endl;
  if (std::string_view(argv[2]) == "pending-direct-unclean") std::_Exit(7);
  std::_Exit(0);
}
'''
repo = Path(__file__).resolve().parents[2]
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    cpp = tmp / 'recorder.cc'
    exe = tmp / exe_name('recorder')
    cpp.write_text(source)
    cas_check_call([*cxx_command(os.environ.get('CXX','c++')), '-std=c++20', '-pthread', '-Wall', '-Wextra', '-Werror', '-I', str(repo/'ui/packages/frame_log'), str(cpp), '-o', str(exe)], exe, work=tmp)
    def launch(path, operation):
        proc = subprocess.run([str(exe), str(path), operation], stdout=subprocess.PIPE, check=False)
        assert proc.returncode == (7 if operation == 'pending-direct-unclean' else 0)
        data = json.loads(proc.stdout)
        if operation == 'disabled':
            assert 'browser_hangs' in data['unavailable']
            assert 'browser_hangs' not in data
            return []
        return data['browser_hangs']

    for case in ('direct-clean', 'direct-unclean', 'early-crash-after-clean'):
        data = tmp / case
        data.mkdir()
        # The browser shutdown beacon and launch counter play no part in diagnostics.
        # Simulate the three actual process lifetimes, including a process that exits
        # before its native diagnostics loader starts. Only completed events may persist.
        assert launch(data, 'pending-' + case) == []
        if case == 'early-crash-after-clean':
            assert subprocess.run([str(exe), str(data), 'before-loader']).returncode == 7
        rows = launch(data, 'read')
        assert rows == [], rows
        print(case, '=>', rows)
    disabled = tmp / 'disabled'
    disabled.mkdir()
    assert launch(disabled, 'disabled') == []
    assert not list(disabled.rglob('engine-*.jsonl'))
