#!/usr/bin/env python3
"""Self-tests for ui/scripts/cpp_host_harness.py."""

from __future__ import annotations

import sys
from unittest import mock

import cpp_host_harness as harness


def test_extract_slice() -> None:
    src = "alpha\nSTART\nbody\nEND\nomega\n"
    assert harness.extract_slice(src, "START\n", "END\n") == "START\nbody\n"
    assert (
        harness.extract_slice(src, "START\n", "END\n", include_end=True)
        == "START\nbody\nEND\n"
    )
    try:
        harness.extract_slice(src, "MISSING", "END")
    except ValueError:
        pass
    else:
        raise AssertionError("expected ValueError for missing start marker")


def test_extract_braced() -> None:
    src = r'''
// leading comment
int Foo::Bar(int x) {
  const char* s = "ignore { and } and \"}\"";
  const char c = '}';
  // line comment with }
  /* block comment with {{{ and }}} */
  const char* raw = R"tag(raw { } )) )tag";
  if (x > 0) {
    return x + 1;
  }
  return (s && c && raw) ? 0 : 1;
}
int After() { return 42; }
'''
    got = harness.extract_braced(src, "int Foo::Bar(int x)")
    assert got.startswith("int Foo::Bar(int x) {")
    assert got.endswith("\n}")
    assert "After()" not in got
    assert 'R"tag(raw { } )) )tag"' in got

    try:
        harness.extract_braced("void Broken() { int x = 1;", "void Broken()")
    except ValueError:
        pass
    else:
        raise AssertionError("expected ValueError for unclosed brace")


def test_platform_helpers() -> None:
    with mock.patch.object(sys, "platform", "win32"):
        assert not harness.is_unix_sanitizer_host()
        assert harness.sanitizer_flags() == []
        assert harness.exe_name("probe") == "probe.exe"
        assert harness.exe_name("probe.exe") == "probe.exe"
    with mock.patch.object(sys, "platform", "darwin"):
        assert harness.is_unix_sanitizer_host()
        assert "-fsanitize=address,undefined" in harness.sanitizer_flags()
        assert harness.exe_name("probe") == "probe"
    with mock.patch.object(sys, "platform", "linux"):
        assert harness.is_unix_sanitizer_host()
        assert "-fno-omit-frame-pointer" in harness.sanitizer_flags()
        assert harness.exe_name("probe") == "probe"


def test_compile_and_run() -> None:
    code = r'''
#include <iostream>
#include "mock_dep.h"

int main(int argc, char**) {
  std::cout << "HARNESS_SELFTEST=" << MOCK_VAL << ":" << TEST_DEF << ":" << argc << "\n";
  return 0;
}
'''
    out = harness.compile_and_run(
        code,
        "harness_selftest",
        defines=["TEST_DEF=7"],
        args=["ok"],
        unsafe_buffer_usage=True,
        mock_headers={"mock_dep.h": "#pragma once\nconstexpr int MOCK_VAL = 42;\n"},
        capture_output=True,
    )
    assert out.strip() == "HARNESS_SELFTEST=42:7:2", out


def main() -> int:
    test_extract_slice()
    test_extract_braced()
    test_platform_helpers()
    test_compile_and_run()
    print("CPP_HOST_HARNESS_TEST_OK (4 suites passed)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
