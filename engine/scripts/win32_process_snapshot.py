"""Print a Windows process snapshot as the JSON rows parseWinProcessSnapshot() reads.

e2e-real-engine.mjs samples the browser's process tree several times per run. Going through PowerShell 5.1 and WMI
(Get-CimInstance Win32_Process) costs a CLR cold start plus a WinMgmt round trip per sample and can stall past the
collector's 15 s timeout while Chromium is spawning its GPU and renderer processes. This reads the same facts straight
from the kernel instead:

  pid, ppid, name  CreateToolhelp32Snapshot + Process32FirstW/Process32NextW
  startKey         GetProcessTimes creation time, ISO-8601 UTC with 7 fractional digits (PowerShell's 'o' format)
  rssBytes         K32GetProcessMemoryInfo WorkingSetSize (Win32_Process.WorkingSetSize)
  args             NtQueryInformationProcess(ProcessCommandLineInformation) (Win8.1+, needs only
                   PROCESS_QUERY_LIMITED_INFORMATION, no PEB reads)

A process that cannot be opened (protected, other session, already gone) keeps its row with rssBytes=null,
startKey="" and args="", as WMI reports it, so parent/child links stay whole.

Standard library only. The structure layouts and filetime_to_iso() are importable on any OS for tests; main() runs on
Windows only.
"""

import ctypes
import datetime
import json
import sys

TH32CS_SNAPPROCESS = 0x00000002
PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
PROCESS_COMMAND_LINE_INFORMATION = 60
MAX_PATH = 260

STATUS_BUFFER_OVERFLOW = 0x80000005
STATUS_INFO_LENGTH_MISMATCH = 0xC0000004
STATUS_BUFFER_TOO_SMALL = 0xC0000023
_RETRY_STATUSES = (STATUS_INFO_LENGTH_MISMATCH, STATUS_BUFFER_TOO_SMALL, STATUS_BUFFER_OVERFLOW)
ERROR_NO_MORE_FILES = 18
_INITIAL_CMDLINE_BUFFER = 8192

DWORD = ctypes.c_uint32
LONG = ctypes.c_int32
USHORT = ctypes.c_uint16
ULONG_PTR = ctypes.c_size_t
SIZE_T = ctypes.c_size_t
WCHAR = ctypes.c_uint16  # UTF-16 code unit; fixed 2 bytes on every OS, unlike ctypes.c_wchar


class PROCESSENTRY32W(ctypes.Structure):
    _fields_ = [
        ("dwSize", DWORD),
        ("cntUsage", DWORD),
        ("th32ProcessID", DWORD),
        ("th32DefaultHeapID", ULONG_PTR),
        ("th32ModuleID", DWORD),
        ("cntThreads", DWORD),
        ("th32ParentProcessID", DWORD),
        ("pcPriClassBase", LONG),
        ("dwFlags", DWORD),
        ("szExeFile", WCHAR * MAX_PATH),
    ]


class PROCESS_MEMORY_COUNTERS(ctypes.Structure):
    _fields_ = [
        ("cb", DWORD),
        ("PageFaultCount", DWORD),
        ("PeakWorkingSetSize", SIZE_T),
        ("WorkingSetSize", SIZE_T),
        ("QuotaPeakPagedPoolUsage", SIZE_T),
        ("QuotaPagedPoolUsage", SIZE_T),
        ("QuotaPeakNonPagedPoolUsage", SIZE_T),
        ("QuotaNonPagedPoolUsage", SIZE_T),
        ("PagefileUsage", SIZE_T),
        ("PeakPagefileUsage", SIZE_T),
    ]


class UNICODE_STRING(ctypes.Structure):
    _fields_ = [
        ("Length", USHORT),  # bytes, without the terminator
        ("MaximumLength", USHORT),
        ("Buffer", ctypes.c_void_p),
    ]


# UNICODE_STRING.Length is a USHORT: at most 65535 bytes of text after the header (plus slack), never more.
_MAX_CMDLINE_BUFFER = 65536 + ctypes.sizeof(UNICODE_STRING) + 64


class FILETIME(ctypes.Structure):
    _fields_ = [("dwLowDateTime", DWORD), ("dwHighDateTime", DWORD)]


_FILETIME_EPOCH = datetime.datetime(1601, 1, 1)
_TICKS_PER_SECOND = 10_000_000


def filetime_to_iso(low, high):
    """FILETIME (100 ns ticks since 1601-01-01 UTC) -> 'YYYY-MM-DDTHH:MM:SS.fffffffZ'; '' for 0 or out of range."""
    ticks = ((int(high) & 0xFFFFFFFF) << 32) | (int(low) & 0xFFFFFFFF)
    if ticks == 0:
        return ""
    seconds, frac = divmod(ticks, _TICKS_PER_SECOND)
    try:
        moment = _FILETIME_EPOCH + datetime.timedelta(seconds=seconds)
    except OverflowError:
        return ""
    return f"{moment:%Y-%m-%dT%H:%M:%S}.{frac:07d}Z"


def utf16_units_to_str(units):
    """A NUL-terminated WCHAR array -> str."""
    raw = ctypes.string_at(ctypes.addressof(units), ctypes.sizeof(units))
    text = raw.decode("utf-16-le", errors="replace")
    end = text.find("\x00")
    return text if end < 0 else text[:end]


def snapshot_json(rows):
    """The compact JSON array printed on stdout (ASCII-only so any console code page carries it intact)."""
    return json.dumps(rows, separators=(",", ":"), ensure_ascii=True)


def _load_apis():
    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    ntdll = ctypes.WinDLL("ntdll")
    handle = ctypes.c_void_p
    kernel32.CreateToolhelp32Snapshot.argtypes = [DWORD, DWORD]
    kernel32.CreateToolhelp32Snapshot.restype = handle
    kernel32.Process32FirstW.argtypes = [handle, ctypes.POINTER(PROCESSENTRY32W)]
    kernel32.Process32FirstW.restype = ctypes.c_int
    kernel32.Process32NextW.argtypes = [handle, ctypes.POINTER(PROCESSENTRY32W)]
    kernel32.Process32NextW.restype = ctypes.c_int
    kernel32.OpenProcess.argtypes = [DWORD, ctypes.c_int, DWORD]
    kernel32.OpenProcess.restype = handle
    kernel32.CloseHandle.argtypes = [handle]
    kernel32.CloseHandle.restype = ctypes.c_int
    kernel32.GetProcessTimes.argtypes = [handle] + [ctypes.POINTER(FILETIME)] * 4
    kernel32.GetProcessTimes.restype = ctypes.c_int
    kernel32.K32GetProcessMemoryInfo.argtypes = [handle, ctypes.POINTER(PROCESS_MEMORY_COUNTERS), DWORD]
    kernel32.K32GetProcessMemoryInfo.restype = ctypes.c_int
    ntdll.NtQueryInformationProcess.argtypes = [handle, ctypes.c_int, ctypes.c_void_p, ctypes.c_ulong,
                                                ctypes.POINTER(ctypes.c_ulong)]
    ntdll.NtQueryInformationProcess.restype = LONG
    return kernel32, ntdll


def _start_key(kernel32, h):
    ct, et, kt, ut = FILETIME(), FILETIME(), FILETIME(), FILETIME()
    if not kernel32.GetProcessTimes(h, ctypes.byref(ct), ctypes.byref(et), ctypes.byref(kt), ctypes.byref(ut)):
        return ""
    return filetime_to_iso(ct.dwLowDateTime, ct.dwHighDateTime)


def _rss_bytes(kernel32, h):
    pmc = PROCESS_MEMORY_COUNTERS()
    pmc.cb = ctypes.sizeof(pmc)
    if not kernel32.K32GetProcessMemoryInfo(h, ctypes.byref(pmc), pmc.cb):
        return None
    return int(pmc.WorkingSetSize)


def _command_line_text(buf, size, ret_len):
    """The command line NtQueryInformationProcess wrote into buf, or '' unless its UNICODE_STRING lies inside it."""
    head = ctypes.sizeof(UNICODE_STRING)
    us = UNICODE_STRING.from_buffer(buf)
    if us.Length == 0 or us.Length % 2 or us.Length > us.MaximumLength or not us.Buffer:
        return ""
    base = ctypes.addressof(buf)
    valid_end = base + (ret_len if 0 < ret_len <= size else size)
    if us.Buffer < base + head or us.Buffer + us.Length > valid_end:
        return ""
    return ctypes.string_at(us.Buffer, us.Length).decode("utf-16-le", errors="replace")


def _command_line(ntdll, h):
    size = _INITIAL_CMDLINE_BUFFER
    for _ in range(2):
        buf = ctypes.create_string_buffer(size)
        ret_len = ctypes.c_ulong(0)
        status = ntdll.NtQueryInformationProcess(h, PROCESS_COMMAND_LINE_INFORMATION, buf, size,
                                                 ctypes.byref(ret_len)) & 0xFFFFFFFF
        if status == 0:
            return _command_line_text(buf, size, ret_len.value)
        if status in _RETRY_STATUSES and size < ret_len.value <= _MAX_CMDLINE_BUFFER:
            size = min(ret_len.value + 64, _MAX_CMDLINE_BUFFER)
            continue
        return ""
    return ""


def _enumerate(kernel32, get_last_error=None):
    if get_last_error is None:
        get_last_error = ctypes.get_last_error  # Windows-only attribute
    snap = kernel32.CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0)
    if not snap or snap == ctypes.c_void_p(-1).value:
        raise OSError(get_last_error(), "CreateToolhelp32Snapshot failed")
    entries = []
    try:
        entry = PROCESSENTRY32W()
        entry.dwSize = ctypes.sizeof(entry)
        if not kernel32.Process32FirstW(snap, ctypes.byref(entry)):
            raise OSError(get_last_error(), "Process32FirstW failed")
        while True:
            entries.append((int(entry.th32ProcessID), int(entry.th32ParentProcessID),
                            utf16_units_to_str(entry.szExeFile)))
            if not kernel32.Process32NextW(snap, ctypes.byref(entry)):
                err = get_last_error()
                if err == ERROR_NO_MORE_FILES:
                    break
                # A walk that stops early would drop processes from the tree: fail instead of returning part of it.
                raise OSError(err, "Process32NextW failed")
    finally:
        kernel32.CloseHandle(snap)
    return entries


def capture():
    kernel32, ntdll = _load_apis()
    rows = []
    for pid, ppid, name in _enumerate(kernel32):
        rss, start, args = None, "", ""
        if pid != 0:
            h = kernel32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, pid)
            if h:
                try:
                    start = _start_key(kernel32, h)
                    rss = _rss_bytes(kernel32, h)
                    args = _command_line(ntdll, h)
                finally:
                    kernel32.CloseHandle(h)
        rows.append({"pid": pid, "ppid": ppid, "rssBytes": rss, "startKey": start, "name": name, "args": args})
    return rows


def main():
    if sys.platform != "win32":
        sys.stderr.write("win32_process_snapshot.py: Windows only\n")
        return 2
    sys.stdout.write(snapshot_json(capture()))
    return 0


if __name__ == "__main__":
    sys.exit(main())
