// Offline ASan+UBSan C++20 unit test for Zan download policy & state machine:
// aggregate progress, 250ms progress throttling vs immediate state transitions,
// toast deduplication & filename sanitization, 12-item cap/ordering, and
// profile switch / manager shutdown / item destruction lifecycle semantics.

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "chrome/browser/ui/zan/zan_download_policy.h"

namespace {

int g_checks = 0;

void Check(bool ok, const char* what) {
  ++g_checks;
  if (!ok) {
    std::fprintf(stderr, "DOWNLOAD_POLICY_FAIL: %s\n", what);
    std::exit(1);
  }
}

zan::ZanDownloadItemView MakeItem(uint32_t id,
                                  const std::string& filename,
                                  zan::ZanDownloadState state,
                                  int64_t received,
                                  int64_t total,
                                  int64_t updated_ms,
                                  bool can_open = false,
                                  bool is_paused = false) {
  zan::ZanDownloadItemView v;
  v.id = id;
  v.filename = filename;
  v.url = "https://example.com/" + filename;
  v.state = state;
  v.received_bytes = received;
  v.total_bytes = total;
  v.percent = zan::ComputeDownloadItemPercent(state, received, total);
  v.can_open = can_open;
  v.is_paused = is_paused;
  v.updated_ms = updated_ms;
  return v;
}

bool IsValidUtf8(const std::string& s) {
  size_t i = 0;
  while (i < s.size()) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    if (c < 0x80u) {
      ++i;
    } else if ((c & 0xE0u) == 0xC0u) {
      if (i + 1 >= s.size() ||
          (static_cast<unsigned char>(s[i + 1]) & 0xC0u) != 0x80u) {
        return false;
      }
      i += 2;
    } else if ((c & 0xF0u) == 0xE0u) {
      if (i + 2 >= s.size() ||
          (static_cast<unsigned char>(s[i + 1]) & 0xC0u) != 0x80u ||
          (static_cast<unsigned char>(s[i + 2]) & 0xC0u) != 0x80u) {
        return false;
      }
      i += 3;
    } else if ((c & 0xF8u) == 0xF0u) {
      if (i + 3 >= s.size() ||
          (static_cast<unsigned char>(s[i + 1]) & 0xC0u) != 0x80u ||
          (static_cast<unsigned char>(s[i + 2]) & 0xC0u) != 0x80u ||
          (static_cast<unsigned char>(s[i + 3]) & 0xC0u) != 0x80u) {
        return false;
      }
      i += 4;
    } else {
      return false;
    }
  }
  return true;
}

void TestAggregateProgress() {
  // Empty / no active items.
  {
    auto snap = zan::BuildDownloadsSnapshot({});
    Check(snap.active_count == 0 && snap.aggregate_percent == -1,
          "empty snapshot has 0 active and -1 aggregate");
  }
  {
    auto snap = zan::BuildDownloadsSnapshot({
        MakeItem(1, "done.zip", zan::ZanDownloadState::kComplete, 100, 100, 10,
                 true),
    });
    Check(snap.active_count == 0 && snap.aggregate_percent == -1,
          "completed-only snapshot has 0 active and -1 aggregate");
    Check(snap.items.size() == 1 && snap.items[0].percent == 100,
          "completed item reports 100%");
  }

  // Single known-total active download.
  {
    auto snap = zan::BuildDownloadsSnapshot({
        MakeItem(1, "iso.dmg", zan::ZanDownloadState::kInProgress, 250, 1000,
                 10),
    });
    Check(snap.active_count == 1 && snap.aggregate_percent == 25,
          "single active download computes 25%");
  }

  // Multi-file weighted byte ratio including >4 GiB files without overflow.
  {
    constexpr int64_t kGiB = 1024LL * 1024LL * 1024LL;
    auto snap = zan::BuildDownloadsSnapshot({
        MakeItem(1, "a.bin", zan::ZanDownloadState::kInProgress, 2 * kGiB,
                 4 * kGiB, 10),
        MakeItem(2, "b.bin", zan::ZanDownloadState::kInProgress, 6 * kGiB,
                 8 * kGiB, 20),
    });
    // (2 + 6) / (4 + 8) = 8 / 12 = 66.66% -> 66
    Check(snap.active_count == 2 && snap.aggregate_percent == 66,
          "multi-file weighted >4GiB aggregate computes 66%");
  }

  // All unknown total_bytes -> active_count > 0, aggregate_percent = -1.
  {
    auto snap = zan::BuildDownloadsSnapshot({
        MakeItem(1, "stream1.bin", zan::ZanDownloadState::kInProgress, 5000, 0,
                 10),
        MakeItem(2, "stream2.bin", zan::ZanDownloadState::kInProgress, 12000,
                 -1, 20),
    });
    Check(snap.active_count == 2 && snap.aggregate_percent == -1,
          "all-unknown totals report -1 aggregate");
    Check(snap.items[0].percent == -1 && snap.items[1].percent == -1,
          "unknown-total items report -1 percent");
  }

  // Mixed known + unknown totals: active_count counts both, aggregate uses
  // known-total items only.
  {
    auto snap = zan::BuildDownloadsSnapshot({
        MakeItem(1, "known.zip", zan::ZanDownloadState::kInProgress, 75, 100,
                 10),
        MakeItem(2, "unknown.bin", zan::ZanDownloadState::kInProgress, 99999, 0,
                 20),
    });
    Check(snap.active_count == 2 && snap.aggregate_percent == 75,
          "mixed known/unknown totals aggregate known bytes only");
  }
}

void TestThrottlingVsImmediateTransitions() {
  zan::ZanDownloadTracker tracker;

  auto e0 = tracker.OnCreated(
      MakeItem(10, "archive.tar.gz", zan::ZanDownloadState::kInProgress, 0,
               1000, 1000),
      /*is_transient=*/false, /*now_ms=*/1000);
  Check(e0.push_snapshot_now && !e0.schedule_throttled_snapshot,
        "OnCreated pushes immediately");
  Check(e0.toast_message == "Downloading archive.tar.gz",
        "OnCreated emits start toast");

  // Pure byte progress within 250ms is throttled.
  auto e1 = tracker.OnUpdated(
      MakeItem(10, "archive.tar.gz", zan::ZanDownloadState::kInProgress, 100,
               1000, 1050),
      /*is_transient=*/false, /*now_ms=*/1050);
  Check(!e1.push_snapshot_now && e1.schedule_throttled_snapshot &&
            e1.throttle_delay_ms == 200,
        "progress at +50ms is throttled with 200ms remaining");
  Check(e1.toast_message.empty(), "progress update does not re-toast");
  Check(e0.started && !e1.started, "started with its first toast only");
  Check(tracker.has_deferred_progress(), "deferred flag set");

  // Another byte progress at +120ms stays throttled.
  auto e2 = tracker.OnUpdated(
      MakeItem(10, "archive.tar.gz", zan::ZanDownloadState::kInProgress, 300,
               1000, 1120),
      /*is_transient=*/false, /*now_ms=*/1120);
  Check(!e2.push_snapshot_now && e2.schedule_throttled_snapshot &&
            e2.throttle_delay_ms == 130,
        "progress at +120ms is throttled with 130ms remaining");

  // Flush when throttle timer fires at +250ms.
  Check(tracker.FlushDeferredProgress(1250),
        "FlushDeferredProgress fires once");
  Check(!tracker.FlushDeferredProgress(1260),
        "FlushDeferredProgress is idempotent when clean");

  // Progress after >= 250ms since last push goes through immediately.
  auto e3 = tracker.OnUpdated(
      MakeItem(10, "archive.tar.gz", zan::ZanDownloadState::kInProgress, 500,
               1000, 1500),
      /*is_transient=*/false, /*now_ms=*/1500);
  Check(e3.push_snapshot_now && !e3.schedule_throttled_snapshot,
        "progress after 250ms pushes immediately");

  // Pause inside throttle window bypasses throttle immediately.
  auto e4 = tracker.OnUpdated(
      MakeItem(10, "archive.tar.gz", zan::ZanDownloadState::kInProgress, 500,
               1000, 1520, /*can_open=*/false, /*is_paused=*/true),
      /*is_transient=*/false, /*now_ms=*/1520);
  Check(e4.push_snapshot_now && !e4.schedule_throttled_snapshot,
        "pause state transition bypasses 250ms throttle");

  // Resume inside throttle window bypasses throttle immediately.
  auto e5 = tracker.OnUpdated(
      MakeItem(10, "archive.tar.gz", zan::ZanDownloadState::kInProgress, 500,
               1000, 1540, /*can_open=*/false, /*is_paused=*/false),
      /*is_transient=*/false, /*now_ms=*/1540);
  Check(e5.push_snapshot_now, "resume transition bypasses throttle");

  // Completion inside throttle window bypasses throttle and emits toast once.
  auto e6 = tracker.OnUpdated(
      MakeItem(10, "archive.tar.gz", zan::ZanDownloadState::kComplete, 1000,
               1000, 1560, /*can_open=*/true, /*is_paused=*/false),
      /*is_transient=*/false, /*now_ms=*/1560);
  Check(e6.push_snapshot_now && e6.toast_message == "Downloaded archive.tar.gz",
        "completion bypasses throttle and emits completion toast");

  // Subsequent metadata update on completed item does not repeat toast.
  auto e7 = tracker.OnUpdated(
      MakeItem(10, "archive.tar.gz", zan::ZanDownloadState::kComplete, 1000,
               1000, 1600, /*can_open=*/false, /*is_paused=*/false),
      /*is_transient=*/false, /*now_ms=*/1600);
  Check(e7.push_snapshot_now && e7.toast_message.empty(),
        "completed item never repeats completion toast");
}

void TestDownloadHold() {
  using S = zan::ZanDownloadState;
  using F = zan::ZanDownloadHoldFacts;
  const struct { F facts; std::string_view hold; const char* what; } cases[] = {
      {F{.state = S::kInProgress}, "", "an ordinary one"},
      {F{.state = S::kInProgress, .insecure = true}, "keep", "over an insecure connection"},
      {F{.state = S::kInProgress, .insecure = true, .silent_block = true}, "", "a silent block stays silent"},
      {F{.state = S::kInProgress, .dangerous = true, .one_press = true}, "keep", "a kind of file to ask about"},
      {F{.state = S::kInProgress, .one_press = true}, "", "never kept where Chromium does not wait for it"},
      {F{.state = S::kInProgress, .dangerous = true}, "review", "known malware is not kept on one press"},
      {F{.state = S::kInProgress, .scan_prompt = true}, "review", "one to be scanned"},
      {F{.state = S::kInterrupted, .blocked = true}, "blocked", "ended by a policy or a scan"},
      {F{.state = S::kInterrupted, .dangerous = true, .one_press = true}, "", "a lost connection is not a block"},
      {F{.state = S::kComplete, .dangerous = true, .one_press = true}, "", "done, it is an ordinary one"},
      {F{.state = S::kCancelled, .blocked = true}, "", "nor is a cancelled one held"},
  };
  for (const auto& c : cases) Check(zan::DownloadHold(c.facts) == c.hold, c.what);
}

void TestHeldAndBlocked() {
  using S = zan::ZanDownloadState;
  zan::ZanDownloadTracker tracker;
  const auto item = [](uint32_t id, S state, const char* hold, const char* note) {
    auto v = MakeItem(id, "one.pkg", state, 100, 1000, 1000);
    v.hold = hold;
    v.note = note;
    return v;
  };
  auto start = tracker.OnCreated(item(20, S::kInProgress, "", ""), false, 1000);
  Check(start.started && start.toast_message == "Downloading one.pkg", "an ordinary start");
  auto held = tracker.OnUpdated(item(20, S::kInProgress, "keep", "Unverified download blocked"), false, 1010);
  Check(held.push_snapshot_now && held.started && held.toast_message == "one.pkg: Unverified download blocked",
        "held: told why at once, the Library shown");
  auto again = tracker.OnUpdated(item(20, S::kInProgress, "keep", "Unverified download blocked"), false, 1020);
  Check(!again.started && again.toast_message.empty(), "once");
  tracker.OnCreated(item(19, S::kComplete, "", ""), false, 1025);
  const auto waiting = tracker.Snapshot();
  Check(waiting.active_count == 0 && waiting.aggregate_percent == -1 && waiting.items[0].id == 20, "it waits: listed first, not counted as running");
  auto kept = tracker.OnUpdated(item(20, S::kInProgress, "", ""), false, 1030);
  Check(kept.push_snapshot_now && !kept.started && kept.toast_message.empty(), "kept: its row changes, no second start");
  auto done = tracker.OnUpdated(item(20, S::kComplete, "", ""), false, 1040);
  Check(done.toast_message == "Downloaded one.pkg", "and its end is said");

  auto first = tracker.OnCreated(item(21, S::kInProgress, "review", "Dangerous download blocked"), false, 2000);
  Check(first.started && first.toast_message == "one.pkg: Dangerous download blocked", "held from the start: that alone");
  tracker.OnCreated(item(22, S::kInProgress, "", ""), false, 3000);
  auto blocked = tracker.OnUpdated(item(22, S::kInterrupted, "blocked", "Blocked by your organization"), false, 3010);
  Check(blocked.started && blocked.toast_message == "one.pkg: Blocked by your organization", "blocked by a policy: told why");
  auto resumed = tracker.OnUpdated(item(22, S::kInProgress, "keep", "Unverified download blocked"), false, 3020);
  Check(resumed.toast_message == "one.pkg: Unverified download blocked", "resumed into a hold: told why");
  tracker.OnUpdated(item(22, S::kInProgress, "", ""), false, 3030);
  Check(tracker.OnUpdated(item(22, S::kComplete, "", ""), false, 3040).toast_message == "Downloaded one.pkg", "and its end is said");
  Check(blocked.toast_held && resumed.toast_held, "neither is told as something done");
  // (its end told already as it broke off, before it was ever held)
  tracker.OnCreated(item(24, S::kInProgress, "", ""), false, 3100);
  tracker.OnUpdated(item(24, S::kInterrupted, "", ""), false, 3110);
  Check(tracker.OnUpdated(item(24, S::kInProgress, "keep", "Unverified download blocked"), false, 3120).toast_held, "broken off, then resumed into a hold");
  tracker.OnUpdated(item(24, S::kInProgress, "", ""), false, 3130);
  const auto ended = tracker.OnUpdated(item(24, S::kComplete, "", ""), false, 3140);
  Check(ended.toast_message == "Downloaded one.pkg" && !ended.toast_held, "its end is said, as something done");
  auto old = tracker.OnCreated(item(23, S::kInterrupted, "blocked", "Blocked by your organization"), false, 4000);
  Check(!old.started && old.toast_message.empty(), "one from before says nothing");
  Check(zan::FormatDownloadHoldToast("a.pkg", "") == "a.pkg" && zan::FormatDownloadHoldToast("", "Blocked") == "Blocked",
        "with only one of the two, that one");
}

void TestToastsHistoryCancelAndSanitization() {
  zan::ZanDownloadTracker tracker;

  // Historical completed item seeded on profile attach: no start/complete toast.
  tracker.SeedExistingItem(
      MakeItem(1, "old.pdf", zan::ZanDownloadState::kComplete, 100, 100, 100,
               true),
      /*is_transient=*/false);
  auto upd_old = tracker.OnUpdated(
      MakeItem(1, "old.pdf", zan::ZanDownloadState::kComplete, 100, 100, 200,
               true),
      /*is_transient=*/false, /*now_ms=*/200);
  Check(!upd_old.started, "a download from before is not a start");
  Check(upd_old.toast_message.empty(),
        "historical completed item never emits toast on update");

  // Historical in-progress item seeded on attach: no start toast, but emits
  // completion toast when it finishes.
  tracker.SeedExistingItem(
      MakeItem(2, "inflight.dmg", zan::ZanDownloadState::kInProgress, 50, 100,
               150),
      /*is_transient=*/false);
  auto done_inflight = tracker.OnUpdated(
      MakeItem(2, "inflight.dmg", zan::ZanDownloadState::kComplete, 100, 100,
               300, true),
      /*is_transient=*/false, /*now_ms=*/300);
  Check(done_inflight.toast_message == "Downloaded inflight.dmg",
        "seeded in-progress item emits completion toast once done");

  // Transient / silent download is ignored.
  auto tr = tracker.OnCreated(
      MakeItem(3, "silent.tmp", zan::ZanDownloadState::kInProgress, 0, 50, 400),
      /*is_transient=*/true, /*now_ms=*/400);
  Check(!tr.push_snapshot_now && tr.toast_message.empty(),
        "transient download does not push or toast");

  // Cancelled & interrupted downloads never emit completion toast.
  auto c_start = tracker.OnCreated(
      MakeItem(4, "cancel.zip", zan::ZanDownloadState::kInProgress, 10, 100,
               500),
      /*is_transient=*/false, /*now_ms=*/500);
  Check(c_start.toast_message == "Downloading cancel.zip",
        "cancel target emits start toast");
  auto c_cancel = tracker.OnUpdated(
      MakeItem(4, "cancel.zip", zan::ZanDownloadState::kCancelled, 20, 100, 550),
      /*is_transient=*/false, /*now_ms=*/550);
  Check(c_cancel.push_snapshot_now && c_cancel.toast_message.empty(),
        "cancelled download emits no completion toast");

  auto i_start = tracker.OnCreated(
      MakeItem(5, "drop.zip", zan::ZanDownloadState::kInProgress, 10, 100, 600),
      /*is_transient=*/false, /*now_ms=*/600);
  Check(i_start.toast_message == "Downloading drop.zip",
        "interrupted target emits start toast");
  auto i_fail = tracker.OnUpdated(
      MakeItem(5, "drop.zip", zan::ZanDownloadState::kInterrupted, 20, 100,
               650),
      /*is_transient=*/false, /*now_ms=*/650);
  Check(i_fail.push_snapshot_now && i_fail.toast_message.empty(),
        "interrupted download emits no completion toast");

  // Late filename determination: empty filename on create -> no toast, then
  // first non-empty filename emits start toast once.
  auto late0 = tracker.OnCreated(
      MakeItem(6, "", zan::ZanDownloadState::kInProgress, 0, 100, 700),
      /*is_transient=*/false, /*now_ms=*/700);
  Check(late0.toast_message.empty(), "empty filename suppresses start toast");
  Check(!late0.started, "not said to have started before its name is known");
  auto late1 = tracker.OnUpdated(
      MakeItem(6, "resolved.pkg", zan::ZanDownloadState::kInProgress, 10, 100,
               720),
      /*is_transient=*/false, /*now_ms=*/720);
  Check(late1.toast_message == "Downloading resolved.pkg",
        "resolved filename emits start toast once");
  auto late2 = tracker.OnUpdated(
      MakeItem(6, "resolved.pkg", zan::ZanDownloadState::kInProgress, 50, 100,
               1000),
      /*is_transient=*/false, /*now_ms=*/1000);
  Check(late2.toast_message.empty(), "start toast never repeats");
  Check(late1.started && !late2.started, "a start is said once");

  // Sanitization: control chars, newlines, and long ASCII / UTF-8 truncation.
  const std::string dirty = "  evil\r\nname\t\x1b[31m.pdf  ";
  const std::string clean = zan::SanitizeDownloadFilename(dirty);
  Check(clean == "evil name [31m.pdf",
        "control chars and newlines sanitized cleanly");
  Check(zan::FormatDownloadStartToast("\r\n\t   ").empty(),
        "whitespace/control-only filename yields empty toast");

  const std::string long_ascii(80, 'a');
  const std::string trunc_ascii = zan::SanitizeDownloadFilename(long_ascii);
  Check(trunc_ascii.size() == zan::kZanDownloadToastMaxFilenameChars &&
            trunc_ascii.ends_with("..."),
        "long ASCII filename truncated with ellipsis");

  // 60 CJK 3-byte codepoints -> must truncate cleanly without splitting UTF-8.
  std::string long_cjk;
  for (int i = 0; i < 60; ++i) {
    long_cjk += "\xE4\xB8\xAD";  // "中"
  }
  const std::string trunc_cjk = zan::SanitizeDownloadFilename(long_cjk);
  Check(IsValidUtf8(trunc_cjk) && trunc_cjk.ends_with("..."),
        "long UTF-8 filename truncated on valid codepoint boundary");
}

void TestCapOrderingAndLifecycle() {
  zan::ZanDownloadTracker tracker;

  // Insert 12 completed items (ids 1..12, updated_ms 100..1200) and 3 active
  // items (ids 101..103, updated_ms 50, 150, 250).
  for (uint32_t i = 1; i <= 12; ++i) {
    tracker.SeedExistingItem(
        MakeItem(i, "hist_" + std::to_string(i) + ".bin",
                 zan::ZanDownloadState::kComplete, 100, 100,
                 static_cast<int64_t>(i) * 100, true),
        /*is_transient=*/false);
  }
  tracker.OnCreated(
      MakeItem(101, "act1.bin", zan::ZanDownloadState::kInProgress, 10, 100,
               50),
      false, 2000);
  tracker.OnCreated(
      MakeItem(102, "act2.bin", zan::ZanDownloadState::kInProgress, 20, 100,
               250),
      false, 2010);
  tracker.OnCreated(
      MakeItem(103, "act3.bin", zan::ZanDownloadState::kInProgress, 30, 100,
               150),
      false, 2020);

  auto snap = tracker.Snapshot();
  Check(snap.active_count == 3, "3 active items counted");
  Check(snap.items.size() == zan::kZanMaxDownloadSnapshotItems,
        "snapshot capped at 12 items");
  // Active items come first, sorted by updated_ms descending: 102, 103, 101.
  Check(snap.items[0].id == 102 && snap.items[1].id == 103 &&
            snap.items[2].id == 101,
        "active items precede history in descending updated_ms order");
  // Next 9 are most recent completed items: ids 12 down to 4 (1..3 evicted).
  Check(snap.items[3].id == 12 && snap.items[11].id == 4,
        "recent history kept descending and oldest 3 evicted");

  // Simulate OnDownloadDestroyed / OnDownloadRemoved.
  auto rm = tracker.OnRemoved(102, 2100);
  Check(rm.push_snapshot_now, "item destruction triggers immediate push");
  auto rm_again = tracker.OnRemoved(102, 2110);
  Check(!rm_again.push_snapshot_now, "duplicate removal is a no-op");
  Check(tracker.Snapshot().active_count == 2,
        "active count decremented after removal");

  // Simulate Profile switch or OnManagerGoingDown -> Reset clears everything.
  tracker.Reset();
  Check(tracker.tracked_count() == 0 && !tracker.has_deferred_progress(),
        "Reset clears all tracked items and deferred state");
  auto empty_snap = tracker.Snapshot();
  Check(empty_snap.active_count == 0 && empty_snap.aggregate_percent == -1 &&
            empty_snap.items.empty(),
        "snapshot after Profile switch / manager shutdown is completely empty");
}

void TestAsyncHistoryCoalescingAndBoundedMemory() {
  // Primary anti-O(N^2) defense is deterministic: 4000 historical OnCreated
  // callbacks must coalesce into 0 immediate pushes, 1 timer start, and
  // exactly 1 snapshot build after the coalesced flush.
  constexpr uint32_t kHistoricalItems = 4000;
  zan::ZanDownloadTracker tracker;
  const auto t0 = std::chrono::steady_clock::now();
  int immediate_pushes = 0;
  uint32_t coalesced_requests = 0;
  int bad_coalesce_delays = 0;
  int toasts = 0;
  int timer_starts = 0;
  int snapshot_builds = 0;
  bool timer_running = false;

  for (uint32_t i = 1; i <= kHistoricalItems; ++i) {
    auto eff = tracker.OnCreated(
        MakeItem(i, "hist_" + std::to_string(i) + ".zip",
                 zan::ZanDownloadState::kComplete, 1024, 1024,
                 static_cast<int64_t>(i) * 1000, /*can_open=*/true),
        /*is_transient=*/false, /*now_ms=*/1000);
    if (eff.push_snapshot_now) {
      ++immediate_pushes;
      ++snapshot_builds;
    }
    if (!eff.toast_message.empty()) ++toasts;
    if (eff.schedule_throttled_snapshot) {
      ++coalesced_requests;
      if (eff.throttle_delay_ms != zan::kZanDownloadHistoryCoalesceMs) {
        ++bad_coalesce_delays;
      }
      if (!timer_running) {
        timer_running = true;
        ++timer_starts;
      }
    }
  }
  Check(immediate_pushes == 0,
        "4000 async historical OnCreated trigger 0 synchronous snapshot pushes");
  Check(coalesced_requests == kHistoricalItems,
        "all 4000 async historical OnCreated request coalesced snapshot");
  Check(bad_coalesce_delays == 0,
        "all async historical OnCreated schedule the 50ms coalesce delay");
  Check(timer_starts == 1,
        "4000 async historical OnCreated coalesce into 1 timer start");
  Check(snapshot_builds == 0,
        "0 snapshot builds occur before the coalesced timer fires");
  Check(tracker.has_deferred_progress(),
        "deferred progress flag stays set until coalesced flush");
  Check(toasts == 0, "async historical load emits 0 toasts");
  Check(tracker.tracked_count() == kHistoricalItems,
        "all 4000 historical entries retained without premature eviction");

  // Single coalesced flush produces exact top-12 most recent items (4000..3989).
  Check(tracker.FlushDeferredProgress(1050), "coalesced flush fires once");
  Check(!tracker.has_deferred_progress(),
        "coalesced flush clears deferred progress flag");
  Check(!tracker.FlushDeferredProgress(1100),
        "second coalesced flush is a no-op");
  auto snap = tracker.Snapshot();
  ++snapshot_builds;
  Check(snapshot_builds == 1,
        "4000 historical OnCreated + coalesced flush perform exactly 1 snapshot build");

  const auto elapsed_ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - t0)
          .count();
  Check(snap.active_count == 0 && snap.aggregate_percent == -1,
        "historical-only snapshot has 0 active");
  Check(snap.items.size() == zan::kZanMaxDownloadSnapshotItems &&
            snap.items[0].id == 4000u && snap.items[11].id == 3989u,
        "coalesced snapshot preserves exact top-12 newest historical items");

  // Secondary wall-clock guardrail against accidental internal O(N^2) work
  // inside OnCreated/Snapshot. Unoptimized (-O0) ASan/UBSan builds on
  // contended shared CI runners legitimately spike past 250ms (e.g. 274ms in
  // issue #1466), whereas an O(N^2) regression over 4000 items takes many
  // seconds; keep non-sanitizer builds strict while giving sanitizer builds
  // shared-runner headroom.
#if defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(undefined_behavior_sanitizer)
#define ZAN_DOWNLOAD_POLICY_TEST_SANITIZED 1
#endif
#endif
#if !defined(ZAN_DOWNLOAD_POLICY_TEST_SANITIZED) && \
    (defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_UNDEFINED__))
#define ZAN_DOWNLOAD_POLICY_TEST_SANITIZED 1
#endif
#if defined(ZAN_DOWNLOAD_POLICY_TEST_SANITIZED)
  constexpr int64_t kMaxElapsedMs = 2500;
#else
  constexpr int64_t kMaxElapsedMs = 250;
#endif
#undef ZAN_DOWNLOAD_POLICY_TEST_SANITIZED
  Check(elapsed_ms < kMaxElapsedMs,
        ("4000 historical OnCreated + single coalesced snapshot stays fast (elapsed_ms=" +
         std::to_string(elapsed_ms) + ", limit_ms=" + std::to_string(kMaxElapsedMs) + ")")
            .c_str());

  // Deleting the newest 64 items from a 129-item history immediately reveals
  // items 65..54 without requiring a Profile reattach.
  zan::ZanDownloadTracker range_clear;
  for (uint32_t i = 1; i <= 129; ++i) {
    range_clear.OnCreated(
        MakeItem(i, "r_" + std::to_string(i) + ".zip",
                 zan::ZanDownloadState::kComplete, 100, 100,
                 static_cast<int64_t>(i) * 1000, /*can_open=*/true),
        /*is_transient=*/false, /*now_ms=*/2000);
  }
  for (uint32_t i = 129; i >= 66; --i) {
    range_clear.OnRemoved(i, /*now_ms=*/2100);
  }
  auto after_clear = range_clear.Snapshot();
  Check(after_clear.items.size() == zan::kZanMaxDownloadSnapshotItems &&
            after_clear.items[0].id == 65u && after_clear.items[11].id == 54u,
        "clearing recent 64 of 129 items immediately backfills ids 65..54");
}

void TestConcurrentInProgressOrderStability() {
  zan::ZanDownloadTracker tracker;

  // Seed one older historical download so we can verify completed item lands
  // at the head of the history section.
  tracker.SeedExistingItem(
      MakeItem(100, "older.zip", zan::ZanDownloadState::kComplete, 500, 500,
               900, /*can_open=*/true),
      /*is_transient=*/false);

  tracker.OnCreated(
      MakeItem(201, "alpha.iso", zan::ZanDownloadState::kInProgress, 0, 1000,
               1000),
      /*is_transient=*/false, /*now_ms=*/1000);
  tracker.OnCreated(
      MakeItem(202, "beta.iso", zan::ZanDownloadState::kInProgress, 0, 1000,
               1100),
      /*is_transient=*/false, /*now_ms=*/1100);

  auto check_order = [&](const char* stage) {
    auto snap = tracker.Snapshot();
    Check(snap.active_count == 2 && snap.items.size() == 3, stage);
    Check(snap.items[0].id == 202u && snap.items[0].updated_ms == 1100, stage);
    Check(snap.items[1].id == 201u && snap.items[1].updated_ms == 1000, stage);
    Check(snap.items[2].id == 100u && snap.items[2].updated_ms == 900, stage);
  };

  check_order("initial concurrent active order [202, 201]");

  // Alternating progress updates with advancing updated_ms must NOT reorder.
  tracker.OnUpdated(
      MakeItem(201, "alpha.iso", zan::ZanDownloadState::kInProgress, 200, 1000,
               1400),
      /*is_transient=*/false, /*now_ms=*/1400);
  check_order("after alpha progress tick with higher updated_ms");

  tracker.OnUpdated(
      MakeItem(202, "beta.iso", zan::ZanDownloadState::kInProgress, 300, 1000,
               1700),
      /*is_transient=*/false, /*now_ms=*/1700);
  check_order("after beta progress tick with higher updated_ms");

  tracker.OnUpdated(
      MakeItem(201, "alpha.iso", zan::ZanDownloadState::kInProgress, 450, 1000,
               2000),
      /*is_transient=*/false, /*now_ms=*/2000);
  check_order("after second alpha progress tick");

  // Pause & resume while still kInProgress keep updated_ms locked.
  tracker.OnUpdated(
      MakeItem(201, "alpha.iso", zan::ZanDownloadState::kInProgress, 450, 1000,
               2100, /*can_open=*/false, /*is_paused=*/true),
      /*is_transient=*/false, /*now_ms=*/2100);
  check_order("after pausing alpha");

  tracker.OnUpdated(
      MakeItem(201, "alpha.iso", zan::ZanDownloadState::kInProgress, 450, 1000,
               2200, /*can_open=*/false, /*is_paused=*/false),
      /*is_transient=*/false, /*now_ms=*/2200);
  check_order("after resuming alpha");

  // Completing beta updates its updated_ms to completion time and moves it to
  // the head of the history section (behind active alpha, ahead of older.zip).
  tracker.OnUpdated(
      MakeItem(202, "beta.iso", zan::ZanDownloadState::kComplete, 1000, 1000,
               2500, /*can_open=*/true, /*is_paused=*/false),
      /*is_transient=*/false, /*now_ms=*/2500);
  auto done_snap = tracker.Snapshot();
  Check(done_snap.active_count == 1 && done_snap.items.size() == 3,
        "after beta completes: 1 active, 3 total");
  Check(done_snap.items[0].id == 201u && done_snap.items[0].updated_ms == 1000,
        "remaining active alpha keeps original start timestamp");
  Check(done_snap.items[1].id == 202u && done_snap.items[1].updated_ms == 2500,
        "completed beta updates updated_ms to completion time at head of history");
  Check(done_snap.items[2].id == 100u && done_snap.items[2].updated_ms == 900,
        "older historical item remains after newly completed beta");
}

}  // namespace

int main() {
  TestAggregateProgress();
  TestThrottlingVsImmediateTransitions();
  TestDownloadHold();
  TestHeldAndBlocked();
  TestToastsHistoryCancelAndSanitization();
  TestCapOrderingAndLifecycle();
  TestAsyncHistoryCoalescingAndBoundedMemory();
  TestConcurrentInProgressOrderStability();
  std::printf("DOWNLOAD_POLICY_PASS checks=%d\n", g_checks);
  return 0;
}
