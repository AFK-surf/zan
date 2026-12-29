#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SYNC_PROCESS_IO_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SYNC_PROCESS_IO_H_

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <thread>

#include "chrome/browser/ui/zan/zan_sync_policy.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace zan {

inline constexpr int kSyncTerminateGraceMs = 500;
inline constexpr int kSyncWaitPollSliceMs = 10;
inline constexpr size_t kMaxStopDrainBytes = 64 * 1024;

#if defined(_WIN32)

// Reads up to `buf_size` bytes from pipe `h` without blocking past `stop_flag`
// or `deadline`. When `stop_flag` is set, still drains already-buffered bytes
// via `PeekNamedPipe` before returning 0.
inline size_t ReadPipeChunkBoundedWin(
    HANDLE h,
    uint8_t* buf,
    size_t buf_size,
    const std::atomic<bool>& stop_flag,
    std::chrono::steady_clock::time_point deadline) {
  using Clock = std::chrono::steady_clock;
  if (!buf || buf_size == 0) return 0;
  while (true) {
    const auto now = Clock::now();
    if (now >= deadline) return 0;
    DWORD avail = 0;
    if (!::PeekNamedPipe(h, nullptr, 0, nullptr, &avail, nullptr)) {
      return 0;
    }
    if (avail > 0) {
      const DWORD to_read =
          avail < static_cast<DWORD>(buf_size)
              ? avail
              : static_cast<DWORD>(buf_size);
      DWORD got = 0;
      if (!::ReadFile(h, buf, to_read, &got, nullptr) || got == 0) {
        return 0;
      }
      return static_cast<size_t>(got);
    }
    if (stop_flag.load(std::memory_order_acquire)) return 0;
    const auto rem_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now)
            .count();
    const int wait_ms =
        rem_ms < kSyncPipePollSliceMs
            ? (rem_ms > 0 ? static_cast<int>(rem_ms) : 1)
            : kSyncPipePollSliceMs;
    std::this_thread::sleep_for(std::chrono::milliseconds(wait_ms));
  }
}

// Terminates Win32 process `h` within `cleanup_deadline`. Returns true iff
// exit is confirmed before `cleanup_deadline`.
inline bool TerminateProcessBoundedWin(
    HANDLE h,
    std::chrono::steady_clock::time_point cleanup_deadline,
    int* exit_code) {
  using Clock = std::chrono::steady_clock;
  if (!h || h == INVALID_HANDLE_VALUE) return false;
  auto read_exit_code = [&]() {
    if (!exit_code) return;
    DWORD code = 1;
    if (::GetExitCodeProcess(h, &code)) {
      *exit_code = static_cast<int>(code);
    }
  };
  if (::WaitForSingleObject(h, 0) == WAIT_OBJECT_0) {
    read_exit_code();
    return true;
  }
  ::TerminateProcess(h, 1);
  const auto now = Clock::now();
  const auto rem_ms =
      now < cleanup_deadline
          ? std::chrono::duration_cast<std::chrono::milliseconds>(
                cleanup_deadline - now)
                .count()
          : 0;
  const DWORD wait_ms = rem_ms > 0 ? static_cast<DWORD>(rem_ms) : 0;
  if (::WaitForSingleObject(h, wait_ms) == WAIT_OBJECT_0) {
    read_exit_code();
    return true;
  }
  return false;
}

#else  // !defined(_WIN32)

// Reads up to `buf_size` bytes from non-blocking pipe `fd` without blocking
// past `stop_flag` or `deadline`. When `stop_flag` is set, performs a 0ms
// poll to drain already-ready buffered bytes before returning 0. Retries on
// `EINTR` (even when `POLLHUP` is set) so tail bytes are never dropped.
inline size_t ReadPipeChunkBoundedPosix(
    int fd,
    uint8_t* buf,
    size_t buf_size,
    const std::atomic<bool>& stop_flag,
    std::chrono::steady_clock::time_point deadline) {
  using Clock = std::chrono::steady_clock;
  if (fd < 0 || !buf || buf_size == 0) return 0;
  while (true) {
    const auto now = Clock::now();
    if (now >= deadline) return 0;
    const bool stopping = stop_flag.load(std::memory_order_acquire);
    int wait_ms = 0;
    if (!stopping) {
      const auto rem_ms =
          std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now)
              .count();
      wait_ms = rem_ms < kSyncPipePollSliceMs
                    ? (rem_ms > 0 ? static_cast<int>(rem_ms) : 1)
                    : kSyncPipePollSliceMs;
    }
    struct pollfd pfd{};
    pfd.fd = fd;
    pfd.events = POLLIN;
    const int prc = ::poll(&pfd, 1, wait_ms);
    if (prc < 0) {
      if (errno == EINTR) {
        if (Clock::now() >= deadline) return 0;
        continue;
      }
      return 0;
    }
    if (prc == 0) {
      if (stopping) return 0;
      continue;
    }
    if ((pfd.revents & (POLLIN | POLLHUP)) != 0) {
      const ssize_t n = ::read(fd, buf, buf_size);
      if (n > 0) return static_cast<size_t>(n);
      if (n < 0 && errno == EINTR) {
        if (Clock::now() >= deadline) return 0;
        continue;
      }
      if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
        if ((pfd.revents & POLLHUP) != 0 || stopping) return 0;
        continue;
      }
      return 0;
    }
    if ((pfd.revents & (POLLERR | POLLNVAL)) != 0) return 0;
    if (stopping) return 0;
  }
}

namespace sync_io_detail {

inline bool TryReapPosix(pid_t pid, int* exit_code) {
  int status = 0;
  while (true) {
    const pid_t r = ::waitpid(pid, &status, WNOHANG);
    if (r == pid) {
      if (exit_code) {
        *exit_code = WIFEXITED(status) ? WEXITSTATUS(status)
                                       : (WIFSIGNALED(status)
                                              ? (128 + WTERMSIG(status))
                                              : 1);
      }
      return true;
    }
    if (r == 0) return false;
    if (errno == EINTR) continue;
    // ECHILD: already reaped elsewhere.
    return errno == ECHILD;
  }
}

inline bool WaitReapUntilPosix(
    pid_t pid,
    std::chrono::steady_clock::time_point until,
    int* exit_code) {
  using Clock = std::chrono::steady_clock;
  while (true) {
    if (TryReapPosix(pid, exit_code)) return true;
    const auto now = Clock::now();
    if (now >= until) return TryReapPosix(pid, exit_code);
    const auto rem_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(until - now)
            .count();
    const int slice_ms =
        rem_ms < kSyncWaitPollSliceMs
            ? (rem_ms > 0 ? static_cast<int>(rem_ms) : 1)
            : kSyncWaitPollSliceMs;
    std::this_thread::sleep_for(std::chrono::milliseconds(slice_ms));
  }
}

}  // namespace sync_io_detail

// Terminates POSIX child `pid` (> 0) within `cleanup_deadline`:
// 1. Non-blocking check if already exited/reaped.
// 2. Sends SIGTERM and waits up to `min(rem / 2, 500ms)`.
// 3. Escalates to SIGKILL and waits for the remaining budget.
// Returns true iff exit & reap are confirmed before `cleanup_deadline`.
inline bool TerminateProcessBoundedPosix(
    pid_t pid,
    std::chrono::steady_clock::time_point cleanup_deadline,
    int* exit_code) {
  using Clock = std::chrono::steady_clock;
  if (pid <= 0) return false;
  if (sync_io_detail::TryReapPosix(pid, exit_code)) return true;

  if (::kill(pid, SIGTERM) != 0 && errno == ESRCH) {
    return sync_io_detail::TryReapPosix(pid, exit_code);
  }
  const auto now = Clock::now();
  const auto rem_ms =
      now < cleanup_deadline
          ? std::chrono::duration_cast<std::chrono::milliseconds>(
                cleanup_deadline - now)
                .count()
          : 0;
  const int64_t half_ms = rem_ms / 2;
  const int64_t grace_ms =
      half_ms < kSyncTerminateGraceMs ? half_ms : kSyncTerminateGraceMs;
  const auto grace_deadline = now + std::chrono::milliseconds(grace_ms);
  if (sync_io_detail::WaitReapUntilPosix(pid, grace_deadline, exit_code)) {
    return true;
  }

  if (::kill(pid, SIGKILL) != 0 && errno == ESRCH) {
    return sync_io_detail::TryReapPosix(pid, exit_code);
  }
  return sync_io_detail::WaitReapUntilPosix(pid, cleanup_deadline, exit_code);
}

#endif  // defined(_WIN32)

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SYNC_PROCESS_IO_H_
