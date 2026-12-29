// Offline pure C++20 unit test for Zan optional Google Drive history sync
// policy (`zan_sync_history_policy.h`):
//   - safe URL rejection (never truncates overlong URLs) & UTF-8 title clamping
//   - deterministic visit_id & deduplication
//   - exact per-URL delete cutoffs + DB-callback-gated cutoff commit (retry on
//     restart if DB expiration never completed)
//   - 90-day retention hard filter (expired visited_at_ms=1 skipped)
//   - 4097-item inbox replay idempotency (4097 -> 0 -> 0) + cross-restart 0
//   - un-ACKed local visits not added to applied_visit_ids_ until CommitExported
//     (recoverable by seed rescan after restart)
//   - foreign remote visit_id also records deterministic key so seed rescan
//     never re-uploads remote visits
//   - 4100 x 2048B URL persisted state stays compact (< 256 KB, far below 16 MiB)
//   - all_history clear watermark across restarts + lossless 2001 delete drain

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "chrome/browser/ui/zan/zan_sync_history_policy.h"

namespace {

constexpr int64_t kNowMs = 1798530000000LL;  // 2026-12-29T07:40:00Z
int g_checks = 0;

void Check(bool ok, const char* what) {
  ++g_checks;
  if (!ok) {
    std::cerr << "SYNC_HISTORY_POLICY_FAIL: " << what << "\n";
    std::exit(1);
  }
}

std::string EscapeJsonString(std::string_view s) {
  std::string out;
  out.reserve(s.size() + 2);
  out.push_back('"');
  for (char ch : s) {
    const unsigned char uc = static_cast<unsigned char>(ch);
    switch (ch) {
      case '"': out.append("\\\""); break;
      case '\\': out.append("\\\\"); break;
      case '\b': out.append("\\b"); break;
      case '\f': out.append("\\f"); break;
      case '\n': out.append("\\n"); break;
      case '\r': out.append("\\r"); break;
      case '\t': out.append("\\t"); break;
      default:
        if (uc < 0x20u) {
          static constexpr std::string_view kHex = "0123456789abcdef";
          out.append("\\u00");
          out.push_back(kHex[(uc >> 4) & 0xFu]);
          out.push_back(kHex[uc & 0xFu]);
        } else {
          out.push_back(ch);
        }
        break;
    }
  }
  out.push_back('"');
  return out;
}

std::string FormatOutboxJson(const zan::SyncHistoryExportBatch& batch) {
  std::string out = "{\"history_visits\":[";
  for (size_t i = 0; i < batch.visits.size(); ++i) {
    if (i > 0) out.push_back(',');
    const zan::SyncHistoryVisit& v = batch.visits[i];
    out.append("{\"url\":").append(EscapeJsonString(v.url));
    out.append(",\"title\":").append(EscapeJsonString(v.title));
    out.append(",\"visited_at_ms\":").append(std::to_string(v.visited_at_ms));
    out.append(",\"visit_id\":").append(EscapeJsonString(v.visit_id));
    out.push_back('}');
  }
  out.append("],\"history_deletes\":[");
  for (size_t i = 0; i < batch.deletes.size(); ++i) {
    if (i > 0) out.push_back(',');
    const zan::SyncHistoryDelete& d = batch.deletes[i];
    out.append("{\"url\":").append(EscapeJsonString(d.url));
    out.append(",\"deleted_at_ms\":").append(std::to_string(d.deleted_at_ms));
    out.push_back('}');
  }
  out.append("]}");
  return out;
}

std::string FormatPersistedStateJson(const zan::SyncHistoryPersistedState& st) {
  std::string out = "{\"version\":2,\"local_clear_before_ms\":";
  out.append(std::to_string(st.local_clear_before_ms));
  out.append(",\"applied_visit_ids\":{");
  for (size_t i = 0; i < st.applied_visit_ids.size(); ++i) {
    if (i > 0) out.push_back(',');
    out.append(EscapeJsonString(st.applied_visit_ids[i].first));
    out.push_back(':');
    out.append(std::to_string(st.applied_visit_ids[i].second));
  }
  out.append("},\"applied_delete_cutoffs\":{");
  for (size_t i = 0; i < st.applied_delete_cutoffs.size(); ++i) {
    if (i > 0) out.push_back(',');
    out.append(EscapeJsonString(st.applied_delete_cutoffs[i].first));
    out.push_back(':');
    out.append(std::to_string(st.applied_delete_cutoffs[i].second));
  }
  out.append("},\"pending_visits\":[");
  for (size_t i = 0; i < st.pending_visits.size(); ++i) {
    if (i > 0) out.push_back(',');
    const zan::SyncHistoryVisit& v = st.pending_visits[i];
    out.append("{\"url\":").append(EscapeJsonString(v.url));
    out.append(",\"title\":").append(EscapeJsonString(v.title));
    out.append(",\"visited_at_ms\":").append(std::to_string(v.visited_at_ms));
    out.append(",\"visit_id\":").append(EscapeJsonString(v.visit_id));
    out.push_back('}');
  }
  out.append("],\"pending_deletes\":[");
  for (size_t i = 0; i < st.pending_deletes.size(); ++i) {
    if (i > 0) out.push_back(',');
    const zan::SyncHistoryDelete& d = st.pending_deletes[i];
    out.append("{\"url\":").append(EscapeJsonString(d.url));
    out.append(",\"deleted_at_ms\":").append(std::to_string(d.deleted_at_ms));
    out.push_back('}');
  }
  out.append("]}");
  return out;
}

void TestUrlRejectionNeverTruncatesAndTitleSanitization() {
  Check(zan::SanitizeHistoryUrl("https://example.com/a?b=1") ==
            std::optional<std::string>("https://example.com/a?b=1"),
        "https URL passes");
  Check(zan::SanitizeHistoryUrl("http://localhost:8080/x") ==
            std::optional<std::string>("http://localhost:8080/x"),
        "http URL passes");
  for (const char* blocked : {
           "",
           "chrome://settings",
           "chrome-extension://abcdefghijklmnopabcdefghijklmnop/popup.html",
           "about:blank",
           "file:///Users/lin/secret.txt",
           "data:text/html,<h1>hi</h1>",
           "blob:https://example.com/1234-5678",
           "javascript:alert(1)",
           "devtools://devtools/bundled/inspector.html",
           "https://user:pass@example.com/private",
           "https://example.com/has space",
           "https://",
       }) {
    Check(!zan::SanitizeHistoryUrl(blocked).has_value(),
          "disallowed URL scheme or shape is rejected");
  }

  const std::string exact_limit_url =
      "https://example.com/" + std::string(zan::kSyncHistoryMaxUrlBytes - 20, 'a');
  const std::string overlong_url = exact_limit_url + "b";
  Check(zan::SanitizeHistoryUrl(exact_limit_url).has_value(),
        "URL at exact max byte limit is accepted");
  Check(!zan::SanitizeHistoryUrl(overlong_url).has_value(),
        "overlong URL is rejected whole");

  zan::SyncHistoryQueue q;
  Check(q.RecordLocalVisit(exact_limit_url, "Short", kNowMs - 1000),
        "record exact-limit URL");
  Check(!q.RecordLocalDelete(overlong_url, kNowMs),
        "delete of overlong URL is rejected");
  Check(q.PendingVisitCount() == 1,
        "rejected overlong URL delete does not purge shorter prefix URL");

  std::string long_title;
  for (int i = 0; i < 200; ++i) long_title.append("\xF0\x9F\x9A\x80");
  const std::string trunc_title = zan::SanitizeHistoryTitle(long_title);
  Check(trunc_title.size() <= zan::kSyncHistoryMaxTitleBytes &&
            trunc_title.size() % 4 == 0 &&
            zan::sync_policy_detail::IsValidUtf8(trunc_title),
        "overlong multi-byte title truncates cleanly on UTF-8 boundary");
}

void TestUnackedLocalVisitRecoverableAfterRestart() {
  // R3 P1-2 + R4 P1-2: Un-ACKed local visits (including 2 consecutive visits
  // to the same URL) stay out of applied_visit_ids_, persist via pending_visits
  // across restart (2 -> 2), and are skipped if echoed in inbox.json.
  zan::SyncHistoryQueue q1;
  Check(q1.RecordLocalVisit("https://example.com/unacked", "First",
                            kNowMs - 2000),
        "record first local visit");
  Check(q1.RecordLocalVisit("https://example.com/unacked", "Second",
                            kNowMs - 1000),
        "record second local visit to same URL");
  Check(!q1.RecordLocalVisit("https://example.com/unacked", "Second",
                             kNowMs - 1000),
        "duplicate while pending is deduped");
  Check(q1.AppliedVisitKeyCount() == 0 && q1.PendingVisitCount() == 2,
        "2 un-ACKed local visits stay pending and out of applied_visit_ids_");

  // Inbox echo of un-ACKed pending visit is skipped without promoting to applied.
  const zan::SyncHistoryInboxPlan echo = q1.PlanInboxApply(
      {{"https://example.com/unacked", "Second", kNowMs - 1000, "remote-echo"}},
      {}, kNowMs);
  Check(echo.visits_to_add.empty() && q1.AppliedVisitKeyCount() == 0,
        "un-ACKed inbox replay skips duplicate AddPage without marking applied");

  // Restart without calling CommitExported -> both pending visits survive 2 -> 2.
  const zan::SyncHistoryPersistedState saved_before_ack = q1.ExportState(kNowMs);
  zan::SyncHistoryQueue q_restarted;
  q_restarted.MergeImportedState(saved_before_ack, kNowMs);
  Check(q_restarted.PendingVisitCount() == 2 &&
            q_restarted.AppliedVisitKeyCount() == 0,
        "2 consecutive un-ACKed visits to same URL survive restart (2 -> 2)");

  // Once CommitExported(seq) runs, it returns true and promotes to applied.
  const zan::SyncHistoryExportBatch batch = q1.BuildExportBatch();
  Check(batch.visits.size() == 2 && q1.CommitExported(batch.seq),
        "CommitExported returns true when visits are committed");
  Check(q1.AppliedVisitKeyCount() > 0 && q1.PendingVisitCount() == 0,
        "ACKed local visits are promoted into applied_visit_ids_");
  Check(!q1.CommitExported(batch.seq), "re-committing same seq returns false");

  const zan::SyncHistoryPersistedState saved_after_ack = q1.ExportState(kNowMs);
  zan::SyncHistoryQueue q_after_ack;
  q_after_ack.MergeImportedState(saved_after_ack, kNowMs);
  Check(!q_after_ack.RecordLocalVisit("https://example.com/unacked", "Second",
                                      kNowMs - 1000),
        "ACKed local visit is skipped on seed rescan after restart");
}

void TestShutdownMergeAndRetryBackoffAndCanonicalUrl() {
  // R4 P1-1: Shutdown during load preserves both on-disk state and new clear +
  // delete recorded before load completed via MergePersistedStateDelta.
  zan::SyncHistoryQueue disk_q;
  Check(disk_q.RecordLocalDelete("https://example.com/disk-del", kNowMs - 5000),
        "seed on-disk pending delete");
  const zan::SyncHistoryPersistedState on_disk = disk_q.ExportState(kNowMs);

  zan::SyncHistoryQueue delta_q;
  delta_q.RecordClearAllHistory(kNowMs - 1000);
  Check(delta_q.RecordLocalDelete("https://example.com/new-del", kNowMs - 500),
        "record delete during startup load");
  const zan::SyncHistoryPersistedState merged =
      zan::MergePersistedStateDelta(on_disk, delta_q.ExportState(kNowMs), kNowMs);
  Check(merged.local_clear_before_ms == kNowMs - 1000,
        "shutdown merge preserves new clear watermark");
  Check(merged.pending_deletes.size() == 2,
        "shutdown merge preserves both on-disk and new pending deletes");

  // R4 P1-1: Bounded backoff schedule 2s -> 5s -> 15s -> stop (0).
  Check(zan::SyncHistoryPersistRetryDelaySec(0) == 2 &&
            zan::SyncHistoryPersistRetryDelaySec(1) == 5 &&
            zan::SyncHistoryPersistRetryDelaySec(2) == 15 &&
            zan::SyncHistoryPersistRetryDelaySec(3) == 0,
        "persist retry backoff is 2s -> 5s -> 15s -> bounded stop");

  // R4 P1-3: Canonicalized URL (e.g. GURL("https://EXAMPLE.com").spec() ==
  // "https://example.com/") matches local seed rescan with 0 re-upload.
  zan::SyncHistoryQueue cq;
  const int64_t ts = kNowMs - 4000;
  Check(cq.PlanInboxApply(
              {{"https://example.com/", "Example", ts, "foreign-99"}}, {}, kNowMs)
            .visits_to_add.size() == 1,
        "canonicalized remote URL applied");
  Check(!cq.RecordLocalVisit("https://example.com/", "Example", ts),
        "seed rescan on canonicalized URL produces 0 re-upload");
}

void TestRemoteDeleteCutoffCommittedOnlyAfterDbCallback() {
  // R3 P1-3 + R1 P1-1: PlanInboxApply schedules delete with exact cutoff,
  // suppresses duplicate in-flight within same session, but does NOT persist
  // cutoff until CommitAppliedDeleteCutoffs confirms DB completion.
  zan::SyncHistoryQueue q1;
  const int64_t t_del = kNowMs - 5000;
  const std::vector<zan::SyncHistoryVisit> inbox_visits = {
      {"https://example.com/page", "Before", t_del - 100, "v-before"},
      {"https://example.com/page", "AtDel", t_del, "v-at"},
      {"https://example.com/page", "After", t_del + 100, "v-after"},
  };
  const std::vector<zan::SyncHistoryDelete> inbox_deletes = {
      {"https://example.com/page", t_del},
  };

  const zan::SyncHistoryInboxPlan p1 =
      q1.PlanInboxApply(inbox_visits, inbox_deletes, kNowMs);
  Check(p1.deletes_to_apply.size() == 1 &&
            p1.deletes_to_apply[0].deleted_at_ms == t_del,
        "exact delete cutoff scheduled");
  Check(p1.visits_to_add.size() == 1 &&
            p1.visits_to_add[0].visit_id == "v-after",
        "newer visit survives old tombstone");
  Check(q1.AppliedDeleteCutoffCount() == 0,
        "delete cutoff NOT committed before DB callback");

  // Same-session replay while DB delete is in flight does not duplicate work.
  const zan::SyncHistoryInboxPlan in_flight_replay =
      q1.PlanInboxApply(inbox_visits, inbox_deletes, kNowMs);
  Check(in_flight_replay.deletes_to_apply.empty() &&
            in_flight_replay.visits_to_add.empty(),
        "in-flight delete is not duplicated within same session");

  // Restart BEFORE DB callback fires -> persisted state does not contain
  // cutoff, so delete automatically retries on next inbox apply!
  const zan::SyncHistoryPersistedState saved_unconfirmed = q1.ExportState(kNowMs);
  zan::SyncHistoryQueue q_retry;
  q_retry.MergeImportedState(saved_unconfirmed, kNowMs);
  const zan::SyncHistoryInboxPlan retry_plan =
      q_retry.PlanInboxApply(inbox_visits, inbox_deletes, kNowMs);
  Check(retry_plan.deletes_to_apply.size() == 1 &&
            retry_plan.deletes_to_apply[0].url == "https://example.com/page",
        "unconfirmed DB delete retries after restart");

  // Now simulate DB callback completing -> commit cutoff -> restart -> 0 retry.
  Check(q_retry.CommitAppliedDeleteCutoffs({"https://example.com/page"}, t_del),
        "CommitAppliedDeleteCutoffs advances applied cutoff");
  const zan::SyncHistoryPersistedState saved_confirmed = q_retry.ExportState(kNowMs);
  zan::SyncHistoryQueue q_done;
  q_done.MergeImportedState(saved_confirmed, kNowMs);
  const zan::SyncHistoryInboxPlan done_plan =
      q_done.PlanInboxApply(inbox_visits, inbox_deletes, kNowMs);
  Check(done_plan.deletes_to_apply.empty() && done_plan.visits_to_add.empty(),
        "confirmed delete cutoff persists across restart with 0 retries");
}

void TestForeignRemoteVisitIdBlockedOnSeedRescan() {
  // R3 P1-4: Remote visit with foreign visit_id ("ios-uuid-42") must also
  // record the local deterministic key so SeedRecentHistoryIfNeeded rescanning
  // DB never re-uploads it.
  zan::SyncHistoryQueue q1;
  const int64_t ts = kNowMs - 3000;
  const std::vector<zan::SyncHistoryVisit> inbox = {
      {"https://example.com/from-ios", "iOS Page", ts, "ios-uuid-42"},
  };
  const zan::SyncHistoryInboxPlan p = q1.PlanInboxApply(inbox, {}, kNowMs);
  Check(p.visits_to_add.size() == 1, "remote foreign-ID visit applied");

  // Seed rescan computes deterministic v1-... ID (empty explicit_visit_id).
  Check(!q1.RecordLocalVisit("https://example.com/from-ios", "iOS Page", ts),
        "seed rescan skips remote foreign-ID visit in same session");

  // Also skipped across restart!
  zan::SyncHistoryQueue q2;
  q2.MergeImportedState(q1.ExportState(kNowMs), kNowMs);
  Check(!q2.RecordLocalVisit("https://example.com/from-ios", "iOS Page", ts),
        "seed rescan skips remote foreign-ID visit after restart");
}

void TestCompactPersistedStateFor4100LongUrls() {
  // R3 P1-5: 4100 x 2048-byte URLs in applied_delete_cutoffs &
  // applied_visit_ids must serialize far below 16 MiB (< 512 KB).
  zan::SyncHistoryQueue q;
  const std::string pad(1980, 'x');
  std::vector<std::string> urls;
  urls.reserve(4100);
  for (int i = 0; i < 4100; ++i) {
    urls.push_back("https://example.com/long/" + std::to_string(i) + "/" + pad);
  }
  Check(q.CommitAppliedDeleteCutoffs(urls, kNowMs - 1000),
        "commit 4100 long URL delete cutoffs");
  const zan::SyncHistoryPersistedState st = q.ExportState(kNowMs);
  const std::string json = FormatPersistedStateJson(st);
  Check(st.applied_delete_cutoffs.size() == 4100,
        "all 4100 compact delete cutoff hashes exported");
  Check(json.size() < 256 * 1024,
        "4100 x 2KB URL persisted cutoffs stay under 256 KB");

  // R5 P1-1: When pending_deletes_ is full, deleting a saved pending visit
  // MUST still return true (state changed) so callers persist and the deleted
  // visit never resurrects after restart.
  zan::SyncHistoryQueue full_del_q(2000, /*max_pending_deletes=*/2);
  Check(full_del_q.RecordLocalVisit("https://example.com/doomed", "Doomed",
                                    kNowMs - 2000),
        "record pending visit");
  Check(full_del_q.RecordLocalDelete("https://example.com/d1", kNowMs - 1500),
        "fill delete slot 1");
  Check(full_del_q.RecordLocalDelete("https://example.com/d2", kNowMs - 1400),
        "fill delete slot 2");
  Check(full_del_q.RecordLocalDelete("https://example.com/doomed", kNowMs - 500),
        "delete while pending_deletes full returns true when visit/cutoff changed");
  Check(full_del_q.PendingVisitCount() == 0,
        "deleted pending visit was purged");
  zan::SyncHistoryQueue after_del_restart;
  after_del_restart.MergeImportedState(full_del_q.ExportState(kNowMs), kNowMs);
  Check(after_del_restart.PendingVisitCount() == 0 &&
            !after_del_restart.RecordLocalVisit("https://example.com/doomed",
                                                "Doomed", kNowMs - 2000),
        "deleted visit never resurrects after restart even when delete queue was full");

  // R5 P1-2: Seed rescan fills only remaining capacity and never evicts
  // restored un-ACKed visits (2 same-URL visits + 1999 seed rows -> both kept).
  zan::SyncHistoryQueue seed_q;
  Check(seed_q.RecordLocalVisit("https://example.com/keep-me", "V1",
                                kNowMs - 3000),
        "restore un-ACKed visit 1");
  Check(seed_q.RecordLocalVisit("https://example.com/keep-me", "V2",
                                kNowMs - 2000),
        "restore un-ACKed visit 2");
  for (int i = 0; i < 1999; ++i) {
    seed_q.RecordLocalVisit("https://example.com/seed/" + std::to_string(i),
                            "Seed", kNowMs - 50000 + i, {}, /*is_seed=*/true);
  }
  Check(seed_q.PendingVisitCount() == zan::kSyncHistoryMaxBufferedVisits,
        "seed rescan stops at max_buffered_visits");
  const zan::SyncHistoryExportBatch sb = seed_q.BuildExportBatch(2, 0);
  Check(sb.visits.size() == 2 &&
            sb.visits[0].url == "https://example.com/keep-me" &&
            sb.visits[1].url == "https://example.com/keep-me",
        "both restored same-URL un-ACKed visits preserved without eviction");

  // R5 P1-3: Combined worst-case full tables (100,000 applied visit keys +
  // 8,000 x 2048B pending deletes + 2,000 x (2048B URL + 512B title) pending
  // visits) MUST serialize strictly below kSyncHistoryMaxPersistedStateBytes.
  zan::SyncHistoryPersistedState worst;
  worst.local_clear_before_ms = kNowMs - 1000;
  worst.applied_visit_ids.reserve(zan::kSyncHistoryMaxAppliedVisitIds);
  for (size_t i = 0; i < zan::kSyncHistoryMaxAppliedVisitIds; ++i) {
    worst.applied_visit_ids.emplace_back(
        zan::CompactHistoryHash("k" + std::to_string(i)), kNowMs - 100);
  }
  const std::string max_title(zan::kSyncHistoryMaxTitleBytes, 'T');
  worst.pending_visits.reserve(zan::kSyncHistoryMaxBufferedVisits);
  for (size_t i = 0; i < zan::kSyncHistoryMaxBufferedVisits; ++i) {
    std::string u = "https://example.com/v/" + std::to_string(i) + "/";
    u.append(zan::kSyncHistoryMaxUrlBytes - u.size(), 'a');
    worst.pending_visits.push_back(
        zan::SyncHistoryVisit{u, max_title, kNowMs - 50,
                              zan::MakeDeterministicVisitId(u, kNowMs - 50)});
  }
  worst.pending_deletes.reserve(zan::kSyncHistoryMaxPendingDeletes);
  for (size_t i = 0; i < zan::kSyncHistoryMaxPendingDeletes; ++i) {
    std::string u = "https://example.com/d/" + std::to_string(i) + "/";
    u.append(zan::kSyncHistoryMaxUrlBytes - u.size(), 'b');
    worst.pending_deletes.push_back(zan::SyncHistoryDelete{u, kNowMs - 20});
  }
  const std::string worst_json = FormatPersistedStateJson(worst);
  Check(worst_json.size() < zan::kSyncHistoryMaxPersistedStateBytes,
        "combined worst-case full tables stay strictly below 64 MiB limit");
}

void TestNinetyDayFilterAnd4097ReplayIdempotency() {
  zan::SyncHistoryQueue q1;
  const int64_t just_expired = kNowMs - zan::kSyncHistoryRetentionMs - 1;
  const std::vector<zan::SyncHistoryVisit> old_only = {
      {"https://example.com/epoch", "Epoch 1", 1, "v-epoch-1"},
      {"https://example.com/old", "Expired", just_expired, "v-expired"},
  };
  Check(q1.PlanInboxApply(old_only, {}, kNowMs).visits_to_add.empty(),
        "expired visits (visited_at_ms=1 and < now-90d) are skipped");

  std::vector<zan::SyncHistoryVisit> inbox_visits;
  inbox_visits.reserve(4097);
  for (int i = 0; i < 4097; ++i) {
    inbox_visits.push_back(zan::SyncHistoryVisit{
        "https://example.com/item/" + std::to_string(i),
        "Item " + std::to_string(i),
        kNowMs - 100000 + i,
        "vid-" + std::to_string(i),
    });
  }
  Check(q1.PlanInboxApply(inbox_visits, {}, kNowMs).visits_to_add.size() == 4097,
        "round 1 applies 4097 visits");
  Check(q1.PlanInboxApply(inbox_visits, {}, kNowMs).visits_to_add.empty(),
        "round 2 replay yields 0");
  Check(q1.PlanInboxApply(inbox_visits, {}, kNowMs).visits_to_add.empty(),
        "round 3 replay yields 0");

  zan::SyncHistoryQueue q2;
  q2.MergeImportedState(q1.ExportState(kNowMs), kNowMs);
  Check(q2.PlanInboxApply(inbox_visits, {}, kNowMs).visits_to_add.empty(),
        "cross-restart replay of 4097 visits yields 0");
}

void TestClearAllAnd2001LosslessDeleteDrain() {
  zan::SyncHistoryQueue q1;
  Check(q1.RecordLocalVisit("https://example.com/1", "One", kNowMs - 5000),
        "record visit");
  const int64_t clear_ts = kNowMs - 2000;
  q1.RecordClearAllHistory(clear_ts);
  Check(q1.PendingVisitCount() == 0 && q1.LocalClearBeforeMs() == clear_ts,
        "clear-all drops pending visits and advances watermark");

  for (int i = 0; i < 2001; ++i) {
    Check(q1.RecordLocalDelete("https://example.com/del/" + std::to_string(i),
                               kNowMs - 1000 + i),
          "record local delete");
  }
  Check(q1.PendingDeleteCount() == 2001, "all 2001 deletes retained");

  // Restart preserves both clear-all watermark and all 2001 pending deletes.
  zan::SyncHistoryQueue q2;
  q2.MergeImportedState(q1.ExportState(kNowMs), kNowMs);
  Check(q2.PendingDeleteCount() == 2001 && q2.HasPendingChanges(),
        "restart restores all 2001 pending deletes and marks pending");

  const std::vector<zan::SyncHistoryVisit> inbox = {
      {"https://example.com/old", "Old", clear_ts, "v-old"},
      {"https://example.com/new", "New", clear_ts + 500, "v-new"},
  };
  const zan::SyncHistoryInboxPlan p = q2.PlanInboxApply(inbox, {}, kNowMs);
  Check(p.visits_to_add.size() == 1 && p.visits_to_add[0].visit_id == "v-new",
        "clear-all watermark blocks <= clear_ts after restart");

  size_t drained = 0;
  int batches = 0;
  while (q2.PendingDeleteCount() > 0) {
    const zan::SyncHistoryExportBatch b = q2.BuildExportBatch();
    drained += b.deletes.size();
    Check(q2.CommitExported(b.seq), "commit drain batch");
    ++batches;
  }
  Check(drained == 2001 && batches == 5,
        "2001 deletes drained losslessly in 5 batches");
}

}  // namespace

int main() {
  if (const char* emit = std::getenv("ZAN_EMIT_HISTORY_OUTBOX_JSON");
      emit && std::string_view(emit) == "1") {
    zan::SyncHistoryQueue q;
    q.RecordLocalVisit("https://zan.bz/docs?a=1&b=2", "Zan Docs",
                       1735459200123LL);
    q.RecordLocalVisit("https://example.com/tomb", "Old Visit",
                       1735459200100LL);
    q.RecordLocalVisit("https://example.com/tomb", "New Visit",
                       1735459200500LL);
    q.RecordLocalDelete("https://example.com/tomb", 1735459200200LL);
    std::cout << FormatOutboxJson(q.BuildExportBatch()) << "\n";
    return 0;
  }

  TestUrlRejectionNeverTruncatesAndTitleSanitization();
  TestUnackedLocalVisitRecoverableAfterRestart();
  TestShutdownMergeAndRetryBackoffAndCanonicalUrl();
  TestRemoteDeleteCutoffCommittedOnlyAfterDbCallback();
  TestForeignRemoteVisitIdBlockedOnSeedRescan();
  TestCompactPersistedStateFor4100LongUrls();
  TestNinetyDayFilterAnd4097ReplayIdempotency();
  TestClearAllAnd2001LosslessDeleteDrain();

  std::cout << "SYNC_HISTORY_POLICY_OK (" << g_checks << " checks)\n";
  return 0;
}
