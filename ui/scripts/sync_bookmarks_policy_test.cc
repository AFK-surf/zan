// Offline pure C++20 unit test for Zan Bookmarks sync adapter policy
// (`zan_sync_bookmarks_policy.h`): P1-1..P1-6 and P2-1..P2-3 regressions,
// schema.pion wire export compatibility, safe URL & port/length filtering,
// M159 reserved UUID rejection, tombstone persistence/anti-resurrection/cap,
// out-of-order parent folders, cycle & max-depth breaking, surviving &
// unsynced child evacuation, uppercase UUID normalization, and idempotency.

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "chrome/browser/ui/zan/zan_sync_bookmarks_policy.h"

namespace {

int g_checks = 0;

void Check(bool ok, const char* what) {
  ++g_checks;
  if (!ok) {
    std::cerr << "SYNC_BOOKMARKS_POLICY_FAIL: " << what << "\n";
    std::exit(1);
  }
}

// Test-only JSON serializer matching `BookmarksDocToDict` in
// `zan_sync_bookmarks.cc` for cross-language `pionc` wire verification.
void AppendTestJsonStr(std::string_view s, std::string* out) {
  out->push_back('"');
  for (char ch : s) {
    if (ch == '"') *out += "\\\"";
    else if (ch == '\\') *out += "\\\\";
    else if (ch == '\n') *out += "\\n";
    else out->push_back(ch);
  }
  out->push_back('"');
}

std::string DumpBookmarksDocWireJsonForPionTest(const zan::SyncBookmarksDoc& doc) {
  std::string out = "{\"updated_at_ms\":";
  out += std::to_string(doc.updated_at_ms);
  out += ",\"bookmarks\":[";
  bool first = true;
  for (const auto& e : doc.bookmarks) {
    if (!first) out.push_back(',');
    first = false;
    out += "{\"id\":";
    AppendTestJsonStr(e.id, &out);
    if (e.IsTombstone()) {
      const int64_t upd =
          e.updated_at_ms > e.deleted_at_ms ? e.updated_at_ms : e.deleted_at_ms;
      out += ",\"updated_at_ms\":" + std::to_string(upd);
      out += ",\"deleted_at_ms\":" + std::to_string(e.deleted_at_ms) + "}";
    } else {
      out += ",\"title\":";
      AppendTestJsonStr(e.title, &out);
      out += ",\"url\":";
      if (e.url.has_value()) AppendTestJsonStr(*e.url, &out);
      else out += "null";
      out += ",\"parent_id\":";
      if (!e.parent_id.empty()) AppendTestJsonStr(e.parent_id, &out);
      else out += "null";
      out += ",\"order\":" + std::to_string(e.order.value_or(0));
      out += ",\"updated_at_ms\":" + std::to_string(e.updated_at_ms) + "}";
    }
  }
  out += "]}";
  return out;
}

struct MockTree {
  struct Node {
    std::string id;
    std::string title;
    std::optional<std::string> url;
    std::string parent_id;
    int64_t updated_at_ms = 0;
  };

  std::map<std::string, Node> nodes;
  std::map<std::string, std::vector<std::string>> children;

  void AddLocal(const std::string& id,
                const std::string& title,
                std::optional<std::string> url,
                const std::string& parent_id,
                int64_t updated_at_ms) {
    nodes[id] = Node{id, title, std::move(url), parent_id, updated_at_ms};
    children[parent_id].push_back(id);
  }

  // Mirrors `CollectSubtreeSnapshots`: skips unsynced local URLs (e.g. file:/js:).
  std::vector<zan::LocalBookmarkNodeSnapshot> Snapshot() const {
    std::vector<zan::LocalBookmarkNodeSnapshot> out;
    for (const auto& [pid, kids] : children) {
      int64_t sync_order = 0;
      for (const std::string& kid : kids) {
        auto it = nodes.find(kid);
        if (it == nodes.end()) continue;
        if (it->second.url.has_value() && !zan::IsSafeBookmarkUrl(*it->second.url)) {
          continue;
        }
        zan::LocalBookmarkNodeSnapshot s;
        s.id = it->second.id;
        s.title = it->second.title;
        s.url = it->second.url;
        s.parent_id = pid;
        s.order = sync_order++;
        s.updated_at_ms = it->second.updated_at_ms;
        out.push_back(std::move(s));
      }
    }
    return out;
  }

  void ApplyPlan(const zan::BookmarkSyncApplyPlan& plan) {
    for (const zan::BookmarkApplyOp& op : plan.ops) {
      switch (op.kind) {
        case zan::BookmarkApplyOpKind::kCreateFolder: {
          Check(nodes.find(op.id) == nodes.end(),
                "kCreateFolder must not duplicate existing UUID");
          Check(zan::IsReservedBookmarkRootId(op.parent_id) ||
                    (nodes.find(op.parent_id) != nodes.end() &&
                     !nodes[op.parent_id].url.has_value()),
                "kCreateFolder parent must already exist and be a folder");
          auto& kids = children[op.parent_id];
          Check(op.index >= 0 &&
                    static_cast<size_t>(op.index) <= kids.size(),
                "kCreateFolder index must be in bounds");
          kids.insert(kids.begin() + static_cast<std::ptrdiff_t>(op.index),
                      op.id);
          nodes[op.id] =
              Node{op.id, op.title, std::nullopt, op.parent_id, op.updated_at_ms};
          break;
        }
        case zan::BookmarkApplyOpKind::kCreateUrl: {
          Check(nodes.find(op.id) == nodes.end(),
                "kCreateUrl must not duplicate existing UUID");
          Check(zan::IsReservedBookmarkRootId(op.parent_id) ||
                    (nodes.find(op.parent_id) != nodes.end() &&
                     !nodes[op.parent_id].url.has_value()),
                "kCreateUrl parent must already exist and be a folder");
          auto& kids = children[op.parent_id];
          Check(op.index >= 0 &&
                    static_cast<size_t>(op.index) <= kids.size(),
                "kCreateUrl index must be in bounds");
          kids.insert(kids.begin() + static_cast<std::ptrdiff_t>(op.index),
                      op.id);
          nodes[op.id] =
              Node{op.id, op.title, op.url, op.parent_id, op.updated_at_ms};
          break;
        }
        case zan::BookmarkApplyOpKind::kUpdateTitle: {
          auto it = nodes.find(op.id);
          Check(it != nodes.end(), "kUpdateTitle target must exist");
          it->second.title = op.title;
          break;
        }
        case zan::BookmarkApplyOpKind::kUpdateUrl: {
          auto it = nodes.find(op.id);
          Check(it != nodes.end() && it->second.url.has_value(),
                "kUpdateUrl target must be existing URL bookmark");
          it->second.url = op.url;
          break;
        }
        case zan::BookmarkApplyOpKind::kMove: {
          auto it = nodes.find(op.id);
          Check(it != nodes.end(), "kMove target must exist");
          Check(zan::IsReservedBookmarkRootId(op.parent_id) ||
                    (nodes.find(op.parent_id) != nodes.end() &&
                     !nodes[op.parent_id].url.has_value()),
                "kMove target parent must exist and be a folder");
          auto& old_kids = children[it->second.parent_id];
          auto pos = std::find(old_kids.begin(), old_kids.end(), op.id);
          Check(pos != old_kids.end(), "kMove target must be in old parent");
          old_kids.erase(pos);
          auto& new_kids = children[op.parent_id];
          const size_t clamped =
              op.index <= 0
                  ? 0u
                  : (static_cast<size_t>(op.index) > new_kids.size()
                         ? new_kids.size()
                         : static_cast<size_t>(op.index));
          new_kids.insert(
              new_kids.begin() + static_cast<std::ptrdiff_t>(clamped), op.id);
          it->second.parent_id = op.parent_id;
          break;
        }
        case zan::BookmarkApplyOpKind::kDelete: {
          auto it = nodes.find(op.id);
          Check(it != nodes.end(), "kDelete target must exist");
          // Mirrors `EvacuateUnsyncedChildrenBeforeRemove`: move any remaining
          // unsynced local children to parent/other before deleting folder.
          if (!it->second.url.has_value()) {
            const std::string fallback =
                !it->second.parent_id.empty() ? it->second.parent_id : "other";
            auto rem = children[op.id];
            children[op.id].clear();
            for (const std::string& cid : rem) {
              if (auto cit = nodes.find(cid); cit != nodes.end()) {
                cit->second.parent_id = fallback;
                children[fallback].push_back(cid);
              }
            }
          }
          auto& old_kids = children[it->second.parent_id];
          auto pos = std::find(old_kids.begin(), old_kids.end(), op.id);
          if (pos != old_kids.end()) old_kids.erase(pos);
          children.erase(op.id);
          nodes.erase(it);
          break;
        }
      }
    }
    for (const auto& [id, ts] : plan.accepted_remote_timestamps) {
      if (auto it = nodes.find(id); it != nodes.end()) {
        it->second.updated_at_ms = ts;
      }
    }
  }
};

void TestUnloadedModelRefusesExport() {
  std::vector<zan::LocalBookmarkNodeSnapshot> nodes;
  zan::LocalBookmarkNodeSnapshot n;
  n.id = "11111111-1111-4111-8111-111111111111";
  n.title = "Example";
  n.url = "https://example.com/";
  n.parent_id = "bookmark_bar";
  n.order = 0;
  n.updated_at_ms = 1000;
  nodes.push_back(n);

  const auto unloaded =
      zan::BuildBookmarksExportDoc(/*model_loaded=*/false, nodes, {}, 2000);
  Check(!unloaded.has_value(),
        "unloaded BookmarkModel must return nullopt and never export empty");

  const auto loaded_empty =
      zan::BuildBookmarksExportDoc(/*model_loaded=*/true, {}, {}, 2000);
  Check(loaded_empty.has_value() && loaded_empty->bookmarks.empty() &&
            loaded_empty->updated_at_ms == 2000,
        "loaded empty BookmarkModel exports valid empty BookmarksDoc");
}

void TestSafeUrlFilteringAndReservedRoots() {
  std::vector<zan::LocalBookmarkNodeSnapshot> nodes;
  auto add = [&](const char* id, const char* title,
                 std::optional<std::string> url, const char* parent_id,
                 int64_t order) {
    zan::LocalBookmarkNodeSnapshot s;
    s.id = id;
    s.title = title;
    s.url = std::move(url);
    s.parent_id = parent_id;
    s.order = order;
    s.updated_at_ms = 5000;
    nodes.push_back(std::move(s));
  };

  const std::string oversized =
      "https://example.com/" + std::string(zan::kMaxBookmarkUrlBytes, 'a');

  add("f1", "Safe Folder", std::nullopt, "bookmark_bar", 0);
  add("b-https", "HTTPS", "https://zan.bz/docs?a=1", "f1", 0);
  add("b-http", "HTTP", "http://example.org:8080/", "f1", 1);
  add("b-js", "JS", "javascript:alert(1)", "f1", 2);
  add("b-file", "File", "file:///etc/passwd", "f1", 3);
  add("b-chrome", "Chrome", "chrome://settings", "f1", 4);
  add("b-data", "Data", "data:text/html,<h1>x</h1>", "f1", 5);
  add("b-about", "About", "about:blank", "f1", 6);
  add("b-badport", "BadPort", "https://example.org:bad/", "f1", 7);
  add("b-bigport", "BigPort", "https://example.org:99999/", "f1", 8);
  add("b-zeroport", "ZeroPort", "https://example.org:0/", "f1", 9);
  add("b-huge", "HugeUrl", oversized, "f1", 10);
  add("bookmark_bar", "Spoofed Root", std::nullopt, "other", 11);

  const auto doc = zan::BuildBookmarksExportDoc(true, nodes, {}, 6000);
  Check(doc.has_value(), "export succeeds when model is loaded");
  Check(doc->bookmarks.size() == 3,
        "only safe folder + valid http/https bookmarks exported");
  Check(doc->bookmarks[0].IsFolder() && doc->bookmarks[0].id == "f1",
        "folder preserved");
  Check(doc->bookmarks[1].IsUrlBookmark() &&
            doc->bookmarks[1].url == "https://zan.bz/docs?a=1",
        "https bookmark preserved");
  Check(doc->bookmarks[2].IsUrlBookmark() &&
            doc->bookmarks[2].url == "http://example.org:8080/",
        "http bookmark with valid port preserved");
}

// P1-1: Imported remote node @200 must keep authoritative sync timestamp 200
// even if local BookmarkModel reports a newer fallback date_added @400, so a
// later remote deletion @300 deletes it without resurrection.
void TestRemoteTimestampAuthoritativeNoResurrection() {
  zan::BookmarkTombstoneTracker tracker;
  const std::string id = "aaaa0000-0000-4000-8000-000000000099";

  // Untracked legacy local node uses fallback timestamp.
  Check(tracker.EffectiveUpdatedAtMs(id, 400) == 400,
        "untracked legacy node uses local fallback timestamp");

  // Remote import @200 records authoritative timestamp 200.
  zan::SyncBookmarksDoc import_doc;
  import_doc.updated_at_ms = 200;
  zan::SyncBookmarkEntry entry;
  entry.id = id;
  entry.title = "Remote";
  entry.url = "https://remote.example/";
  entry.parent_id = "bookmark_bar";
  entry.order = 0;
  entry.updated_at_ms = 200;
  import_doc.bookmarks.push_back(entry);

  const auto plan1 = zan::PlanBookmarkSyncApply({}, {}, import_doc, 400);
  Check(plan1.ops.size() == 1 &&
            plan1.ops[0].kind == zan::BookmarkApplyOpKind::kCreateUrl &&
            plan1.ops[0].updated_at_ms == 200,
        "create op carries remote updated_at_ms=200 for creation_time");
  Check(plan1.accepted_remote_timestamps.size() == 1 &&
            plan1.accepted_remote_timestamps[0].second == 200,
        "plan records accepted remote timestamp 200");
  tracker.RecordAcceptedRemoteLive(id, 200);
  Check(tracker.EffectiveUpdatedAtMs(id, 400) == 200,
        "tracked remote timestamp 200 must NOT be inflated by local fallback 400");

  // Export uses authoritative 200, then remote tombstone @300 deletes cleanly.
  zan::LocalBookmarkNodeSnapshot local;
  local.id = id;
  local.title = "Remote";
  local.url = "https://remote.example/";
  local.parent_id = "bookmark_bar";
  local.order = 0;
  local.updated_at_ms = tracker.EffectiveUpdatedAtMs(id, 400);

  zan::SyncBookmarksDoc del_doc;
  del_doc.updated_at_ms = 300;
  zan::SyncBookmarkEntry tomb;
  tomb.id = id;
  tomb.updated_at_ms = 300;
  tomb.deleted_at_ms = 300;
  del_doc.bookmarks.push_back(tomb);

  const auto plan2 = zan::PlanBookmarkSyncApply({local}, {}, del_doc, 450);
  Check(plan2.ops.size() == 1 &&
            plan2.ops[0].kind == zan::BookmarkApplyOpKind::kDelete &&
            plan2.ops[0].id == id && !plan2.resync_needed,
        "remote deletion @300 cleanly deletes @200 imported node without resurrection");
}

// P1-2: Persisted live timestamps and tombstones survive restart cleanly.
void TestPersistedStateSurvivesRestart() {
  zan::BookmarkTombstoneTracker before{10, 10000, {}, {}};
  const std::string live_id = "bbbb0000-0000-4000-8000-000000000001";
  const std::string dead_id = "bbbb0000-0000-4000-8000-000000000002";
  const std::string expired_id = "bbbb0000-0000-4000-8000-000000000003";

  before.RecordLiveMutation(live_id, 5000);
  before.RecordRemoval(dead_id, 5100);
  before.RecordRemoval(expired_id, 100);

  auto state = before.ExportState();
  // Simulate uppercase UUID in persisted state.
  state.live_updated_at_ms["CCCC0000-0000-4000-8000-000000000004"] = 5200;

  zan::BookmarkTombstoneTracker after{10, 10000, {}, {}};
  after.LoadState(std::move(state), 12000);

  Check(after.EffectiveUpdatedAtMs(live_id, 100) == 5000,
        "live rename/move timestamp preserved across restart");
  Check(after.EffectiveUpdatedAtMs("cccc0000-0000-4000-8000-000000000004", 100) == 5200,
        "persisted uppercase UUID normalized on load");
  Check(after.Tombstones().size() == 1 && after.Tombstones()[0].id == dead_id,
        "active tombstone preserved and expired tombstone dropped on restart");

  // Async load merge preserves newer in-memory local edits/deletes made before
  // disk load completed.
  zan::BookmarkTombstoneTracker async_tracker{10, 10000, {}, {}};
  async_tracker.RecordLiveMutation(live_id, 6000);
  async_tracker.MergeLoadedState(before.ExportState(), 12000);
  Check(async_tracker.EffectiveUpdatedAtMs(live_id, 100) == 6000,
        "async merge preserves newer pre-load in-memory edit over disk state");
  Check(async_tracker.Tombstones().size() == 1 &&
            async_tracker.Tombstones()[0].id == dead_id,
        "async merge imports disk tombstone without clobbering in-memory state");
}

// P1-3: All 7 real Chromium M159 reserved/managed/shopping/banned UUIDs
// (`components/bookmarks/browser/bookmark_uuids.cc`) hard-rejected.
void TestReservedChromiumUuidsRejected() {
  for (const char* reserved : {
           "2509a7dc-215d-52f7-a429-8d80431c6c75",  // root
           "0BC5D13F-2CBA-5D74-951F-3F233FE6C908",  // bookmark_bar (upper)
           "82b081ec-3dd3-529c-8475-ab6c344590dd",  // other
           "4cf2e351-0e85-532b-bb37-df045d8f8d0f",  // mobile
           "323123F4-9381-5AEE-80E6-EA5FCA2F7672",  // managed (upper)
           "89fc5b66-beb6-56c1-a99b-70635d7df201",  // shopping_collection
           "DA39A3EE-5E6B-FB0D-B255-BFEF95601890",  // banned past sync bug
       }) {
    Check(!zan::IsValidBookmarkEntryId(reserved),
          "Chromium M159 reserved/managed/banned UUID must be hard-rejected");
    zan::SyncBookmarksDoc remote;
    remote.updated_at_ms = 1000;
    zan::SyncBookmarkEntry e;
    e.id = reserved;
    e.title = "Spoof";
    e.url = "https://spoof.example/";
    e.parent_id = "bookmark_bar";
    e.updated_at_ms = 1000;
    remote.bookmarks.push_back(e);
    const auto plan = zan::PlanBookmarkSyncApply({}, {}, remote, 1000);
    Check(plan.ops.empty() && plan.accepted_remote_timestamps.empty(),
          "PlanBookmarkSyncApply must hard-reject reserved M159 UUID");
  }
  zan::BookmarkTombstoneTracker tracker;
  tracker.RecordRemoval("323123f4-9381-5aee-80e6-ea5fca2f7672", 1000);
  Check(tracker.Tombstones().empty(),
        "managed node UUID must never produce a tombstone");
}

// R3-1: 500 old disk tombstones + pre-load new deletion X must keep X; and
// pre-load local deletion @1000 meeting disk @1100 bumps monotonically to 1101.
void TestPreLoadMergeOrderingAndMonotonicClock() {
  zan::BookmarkSyncPersistedState disk;
  for (int i = 0; i < 500; ++i) {
    disk.tombstones.push_back(
        {"disk-tomb-" + std::to_string(i), 100 + i, 100 + i});
  }
  disk.live_updated_at_ms["conflict-id"] = 1100;

  zan::BookmarkTombstoneTracker tracker{500, 1000000, {}, {}};
  tracker.RecordRemoval("fresh-mem-delete", 2000);
  tracker.RecordRemoval("conflict-id", 1000);
  tracker.MergeLoadedState(std::move(disk), 2500);

  Check(tracker.Tombstones().size() == 500, "tombstones capped at 500");
  bool found_fresh = false, found_conflict = false;
  int64_t conflict_del_ms = 0;
  for (const auto& t : tracker.Tombstones()) {
    if (t.id == "fresh-mem-delete") found_fresh = true;
    if (t.id == "conflict-id") {
      found_conflict = true;
      conflict_del_ms = t.deleted_at_ms;
    }
  }
  Check(found_fresh,
        "pre-load in-memory deletion must not be evicted by 500 older disk tombstones");
  Check(found_conflict && conflict_del_ms == 1101,
        "pre-load deletion @1000 meeting disk @1100 bumps monotonically to 1101");

  // Stale remote live @1100 must NOT resurrect conflict-id.
  zan::SyncBookmarksDoc remote;
  remote.updated_at_ms = 1100;
  zan::SyncBookmarkEntry stale;
  stale.id = "conflict-id";
  stale.title = "Old";
  stale.url = "https://old.example/";
  stale.parent_id = "bookmark_bar";
  stale.updated_at_ms = 1100;
  remote.bookmarks.push_back(stale);
  const auto plan =
      zan::PlanBookmarkSyncApply({}, tracker.Tombstones(), remote, 2500);
  Check(plan.ops.empty() && plan.resync_needed,
        "stale remote @1100 cannot resurrect pre-load local deletion bumped to 1101");
}

// R3-2: Freezing untracked folder F baseline prevents Move bumping date_folder_modified
// from resurrecting F against a remote tombstone.
void TestFrozenUntrackedFolderBaselinePreventsResurrection() {
  zan::BookmarkTombstoneTracker tracker;
  const std::string fid = "ffff0000-0000-4000-8000-000000000001";
  Check(tracker.SeedUntrackedLive(fid, 200),
        "SeedUntrackedLive freezes untracked local folder baseline @200");
  Check(!tracker.SeedUntrackedLive(fid, 999),
        "SeedUntrackedLive does not overwrite already-tracked baseline");
  // Simulate M159 Move bumping folder date_folder_modified to 500.
  Check(tracker.EffectiveUpdatedAtMs(fid, 500) == 200,
        "frozen baseline @200 is not inflated by native date_folder_modified @500");

  zan::LocalBookmarkNodeSnapshot folder;
  folder.id = fid;
  folder.title = "FolderF";
  folder.parent_id = "bookmark_bar";
  folder.updated_at_ms = tracker.EffectiveUpdatedAtMs(fid, 500);

  zan::SyncBookmarksDoc remote;
  remote.updated_at_ms = 300;
  zan::SyncBookmarkEntry del;
  del.id = fid;
  del.updated_at_ms = 300;
  del.deleted_at_ms = 300;
  remote.bookmarks.push_back(del);
  const auto plan = zan::PlanBookmarkSyncApply({folder}, {}, remote, 600);
  Check(plan.ops.size() == 1 &&
            plan.ops[0].kind == zan::BookmarkApplyOpKind::kDelete &&
            plan.ops[0].id == fid,
        "remote deletion @300 cleanly deletes frozen folder F without resurrection");
}

// R3-4: Unknown extension fields (`future_field`) preserved through plan & export.
void TestUnknownExtensionFieldsPreserved() {
  zan::SyncBookmarksDoc remote;
  remote.updated_at_ms = 500;
  remote.extra_fields["doc_future_ext"] = "\"v2\"";
  zan::SyncBookmarkEntry e;
  e.id = "aaaa1111-1111-4111-8111-111111111111";
  e.title = "Ext";
  e.url = "https://ext.example/";
  e.parent_id = "bookmark_bar";
  e.order = 0;
  e.updated_at_ms = 500;
  e.extra_fields["future_field"] = "true";
  remote.bookmarks.push_back(e);

  const auto plan = zan::PlanBookmarkSyncApply({}, {}, remote, 500);
  Check(plan.accepted_extra_fields.count(e.id) == 1 &&
            plan.accepted_extra_fields.at(e.id).at("future_field") == "true",
        "PlanBookmarkSyncApply preserves accepted entry unknown extension fields");

  zan::LocalBookmarkNodeSnapshot snap;
  snap.id = e.id;
  snap.title = e.title;
  snap.url = e.url;
  snap.parent_id = e.parent_id;
  snap.order = 0;
  snap.updated_at_ms = 500;
  snap.extra_fields = plan.accepted_extra_fields.at(e.id);
  const auto exported = zan::BuildBookmarksExportDoc(
      true, {snap}, {}, 600, zan::kSyncTombstoneRetentionMs, remote.extra_fields);
  Check(exported.has_value() &&
            exported->extra_fields.at("doc_future_ext") == "\"v2\"" &&
            exported->bookmarks.size() == 1 &&
            exported->bookmarks[0].extra_fields.at("future_field") == "true",
        "BuildBookmarksExportDoc preserves both doc-level and entry-level unknown fields");
}

// R4 P1-6: Local live @2000 vs remote live @1000 merges remote unknown fields while
// triggering resync (accepted=0); effective tombstone @1500 clears entry extras while
// keeping top-level doc extras.
void TestLocalWinMergesRemoteUnknownFieldsAndTombstoneClears() {
  const std::string id = "aaaa2222-2222-4222-8222-222222222222";
  zan::LocalBookmarkNodeSnapshot local;
  local.id = id;
  local.title = "LocalNew";
  local.url = "https://local.example/";
  local.parent_id = "bookmark_bar";
  local.order = 0;
  local.updated_at_ms = 2000;
  local.extra_fields["local_ext"] = "\"keep\"";

  zan::SyncBookmarksDoc remote;
  remote.updated_at_ms = 1000;
  remote.extra_fields["doc_future"] = "1";
  zan::SyncBookmarkEntry re;
  re.id = id;
  re.title = "RemoteOld";
  re.url = "https://remote.example/";
  re.parent_id = "bookmark_bar";
  re.order = 0;
  re.updated_at_ms = 1000;
  re.extra_fields["future_field"] = "1";
  re.extra_fields["local_ext"] = "\"stale\"";
  remote.bookmarks.push_back(re);

  const auto plan = zan::PlanBookmarkSyncApply({local}, {}, remote, 2500);
  Check(plan.resync_needed, "local @2000 > remote @1000 triggers resync");
  Check(plan.accepted_remote_timestamps.empty(),
        "local @2000 > remote @1000 accepts 0 remote timestamps");
  Check(plan.accepted_extra_fields.count(id) == 1 &&
            plan.accepted_extra_fields.at(id).at("future_field") == "1" &&
            plan.accepted_extra_fields.at(id).at("local_ext") == "\"keep\"",
        "local win merges missing remote future_field without overwriting local_ext");

  local.extra_fields = plan.accepted_extra_fields.at(id);
  const auto resync_doc = zan::BuildBookmarksExportDoc(
      true, {local}, {}, 2600, zan::kSyncTombstoneRetentionMs, remote.extra_fields);
  Check(resync_doc.has_value() &&
            resync_doc->extra_fields.at("doc_future") == "1" &&
            resync_doc->bookmarks.size() == 1 &&
            resync_doc->bookmarks[0].extra_fields.at("future_field") == "1",
        "resync export preserves both doc_future and merged entry future_field");

  // Effective tombstone @1500 > remote @1000 clears entry extra_fields; doc_future kept.
  zan::BookmarkTombstone tomb{id, 1500, 1500};
  const auto plan_tomb = zan::PlanBookmarkSyncApply({}, {tomb}, remote, 2500);
  Check(plan_tomb.resync_needed && plan_tomb.accepted_remote_timestamps.empty(),
        "local tombstone @1500 beats remote live @1000");
  Check(plan_tomb.accepted_extra_fields.count(id) == 0,
        "effective tombstone @1500 does not carry forward entry extra_fields");
  const auto tomb_doc = zan::BuildBookmarksExportDoc(
      true, {}, plan_tomb.merged_tombstones, 2600, zan::kSyncTombstoneRetentionMs,
      remote.extra_fields);
  Check(tomb_doc.has_value() && tomb_doc->extra_fields.at("doc_future") == "1" &&
            tomb_doc->bookmarks.size() == 1 && tomb_doc->bookmarks[0].IsTombstone() &&
            tomb_doc->bookmarks[0].extra_fields.empty(),
        "tombstone export clears entry extension while retaining top-level doc_future");

  // URL <-> Folder type replacement emits kDelete + kCreateFolder for the same live ID
  // and must preserve local_ext alongside remote_ext (no tombstones created).
  zan::SyncBookmarksDoc remote_folder;
  remote_folder.updated_at_ms = 3000;
  zan::SyncBookmarkEntry rf;
  rf.id = id;
  rf.title = "NowFolder";
  rf.url = std::nullopt;
  rf.parent_id = "bookmark_bar";
  rf.order = 0;
  rf.updated_at_ms = 3000;
  rf.extra_fields["remote_ext"] = "\"v3\"";
  remote_folder.bookmarks.push_back(rf);
  const auto plan_swap = zan::PlanBookmarkSyncApply({local}, {}, remote_folder, 3100);
  bool saw_del = false, saw_create_folder = false;
  for (const auto& op : plan_swap.ops) {
    if (op.id == id && op.kind == zan::BookmarkApplyOpKind::kDelete) saw_del = true;
    if (op.id == id && op.kind == zan::BookmarkApplyOpKind::kCreateFolder) saw_create_folder = true;
  }
  Check(saw_del && saw_create_folder && plan_swap.merged_tombstones.empty(),
        "URL-to-folder replacement emits kDelete + kCreateFolder with no tombstone");
  Check(plan_swap.accepted_extra_fields.count(id) == 1 &&
            plan_swap.accepted_extra_fields.at(id).at("local_ext") == "\"keep\"" &&
            plan_swap.accepted_extra_fields.at(id).at("remote_ext") == "\"v3\"",
        "URL-to-folder replacement preserves local_ext and merges remote_ext");
}

// P1-5: Invalid URL in remote doc does not delete/overwrite existing node or ack.
void TestInvalidUrlDoesNotDestroyExistingNodeOrAck() {
  MockTree tree;
  const std::string id = "dddd0000-0000-4000-8000-000000000001";
  tree.AddLocal(id, "KeepMe", "https://valid.example/", "bookmark_bar", 100);

  zan::SyncBookmarksDoc remote;
  remote.updated_at_ms = 500;
  zan::SyncBookmarkEntry bad;
  bad.id = id;
  bad.title = "Broken";
  bad.url = "https://example.org:bad/";
  bad.parent_id = "bookmark_bar";
  bad.order = 0;
  bad.updated_at_ms = 500;
  remote.bookmarks.push_back(bad);

  const auto plan = zan::PlanBookmarkSyncApply(tree.Snapshot(), {}, remote, 500);
  Check(plan.ops.empty() && plan.accepted_remote_timestamps.empty(),
        "invalid port URL must be skipped without destructive ops or ack");
  Check(tree.nodes[id].url == "https://valid.example/",
        "existing valid bookmark remains intact");
}

// P2-1: Uppercase remote UUID matches lowercase local node and renames in place.
void TestUppercaseRemoteUuidRenamesLowercaseLocalNode() {
  MockTree tree;
  const std::string lower_id = "eeee0000-0000-4000-8000-000000000001";
  const std::string upper_id = "EEEE0000-0000-4000-8000-000000000001";
  tree.AddLocal(lower_id, "OldTitle", "https://zan.bz/", "bookmark_bar", 100);

  zan::SyncBookmarksDoc remote;
  remote.updated_at_ms = 200;
  zan::SyncBookmarkEntry upd;
  upd.id = upper_id;
  upd.title = "NewTitle";
  upd.url = "https://zan.bz/";
  upd.parent_id = "bookmark_bar";
  upd.order = 0;
  upd.updated_at_ms = 200;
  remote.bookmarks.push_back(upd);

  const auto plan = zan::PlanBookmarkSyncApply(tree.Snapshot(), {}, remote, 200);
  Check(plan.ops.size() == 1 &&
            plan.ops[0].kind == zan::BookmarkApplyOpKind::kUpdateTitle &&
            plan.ops[0].id == lower_id && plan.ops[0].title == "NewTitle",
        "uppercase remote UUID renames existing lowercase node without duplicate");
  tree.ApplyPlan(plan);
  Check(tree.nodes.size() == 1 && tree.nodes[lower_id].title == "NewTitle",
        "single node renamed in place");

  const auto plan2 = zan::PlanBookmarkSyncApply(
      tree.Snapshot(), plan.merged_tombstones, remote, 200);
  Check(plan2.ops.empty(), "re-apply with uppercase remote UUID is idempotent");
}

// P2-3: Tree depth beyond kMaxBookmarkTreeDepth detaches safely without overflow.
void TestDeepFolderChainBounded() {
  MockTree tree;
  zan::SyncBookmarksDoc remote;
  remote.updated_at_ms = 1000;
  std::string parent = "bookmark_bar";
  for (int i = 0; i < zan::kMaxBookmarkTreeDepth + 16; ++i) {
    zan::SyncBookmarkEntry f;
    f.id = "deep-folder-" + std::to_string(i);
    f.title = "F" + std::to_string(i);
    f.url = std::nullopt;
    f.parent_id = parent;
    f.order = 0;
    f.updated_at_ms = 1000;
    parent = f.id;
    remote.bookmarks.push_back(std::move(f));
  }
  const auto plan = zan::PlanBookmarkSyncApply(tree.Snapshot(), {}, remote, 1000);
  Check(plan.has_changes && !plan.ops.empty(), "deep chain produces valid plan");
  tree.ApplyPlan(plan);
  Check(tree.nodes.size() == static_cast<size_t>(zan::kMaxBookmarkTreeDepth + 16),
        "all deep folders created safely without stack overflow");
}

void TestTombstoneTrackerAntiResurrectionAndCap() {
  zan::BookmarkTombstoneTracker tracker{/*max_tombstones=*/3,
                                        /*retention_ms=*/10000, {}, {}};
  tracker.RecordLiveMutation("b1", 100);
  Check(tracker.EffectiveUpdatedAtMs("b1", 50) == 100,
        "tracked mutation timestamp overrides older fallback");

  tracker.RecordRemoval("b1", 100);
  Check(tracker.Tombstones().size() == 1 &&
            tracker.Tombstones()[0].id == "b1" &&
            tracker.Tombstones()[0].deleted_at_ms == 101,
        "removal advances monotonically past prior live timestamp");

  tracker.RecordRemoval("b2", 200);
  tracker.RecordRemoval("b3", 300);
  tracker.RecordRemoval("b4", 400);
  Check(tracker.Tombstones().size() == 3, "tombstones capped at max_tombstones");
  Check(tracker.Tombstones()[0].id == "b2" &&
            tracker.Tombstones()[1].id == "b3" &&
            tracker.Tombstones()[2].id == "b4",
        "oldest tombstone evicted FIFO");

  zan::SyncBookmarksDoc remote;
  remote.updated_at_ms = 500;
  zan::SyncBookmarkEntry stale;
  stale.id = "b2";
  stale.title = "Old";
  stale.url = "https://stale.example/";
  stale.parent_id = "bookmark_bar";
  stale.order = 0;
  stale.updated_at_ms = 150;
  remote.bookmarks.push_back(stale);

  const auto plan =
      zan::PlanBookmarkSyncApply({}, tracker.Tombstones(), remote, 500, 10000, 3);
  Check(plan.ops.empty() && !plan.has_changes,
        "stale remote bookmark must not resurrect locally deleted item");
  Check(plan.resync_needed,
        "local tombstone winning over stale remote flags resync_needed");

  remote.bookmarks[0].updated_at_ms = 250;
  const auto plan2 =
      zan::PlanBookmarkSyncApply({}, tracker.Tombstones(), remote, 500, 10000, 3);
  Check(plan2.ops.size() == 1 &&
            plan2.ops[0].kind == zan::BookmarkApplyOpKind::kCreateUrl &&
            plan2.ops[0].id == "b2",
        "newer remote edit beats older local tombstone");
}

void TestOutOfOrderFoldersCycleBreakingAndIdempotency() {
  MockTree tree;
  zan::SyncBookmarksDoc remote;
  remote.updated_at_ms = 1000;

  auto add_entry = [&](const char* id, const char* title,
                       std::optional<std::string> url, const char* parent_id,
                       int64_t order, int64_t upd) {
    zan::SyncBookmarkEntry e;
    e.id = id;
    e.title = title;
    e.url = std::move(url);
    e.parent_id = parent_id;
    e.order = order;
    e.updated_at_ms = upd;
    remote.bookmarks.push_back(std::move(e));
  };

  add_entry("u-leaf", "Leaf", "https://leaf.example/", "f-child", 0, 1000);
  add_entry("f-child", "Child", std::nullopt, "f-parent", 0, 1000);
  add_entry("f-parent", "Parent", std::nullopt, "bookmark_bar", 0, 1000);
  add_entry("f-self", "Self", std::nullopt, "f-self", 1, 1000);
  add_entry("f-cyc-a", "CycleA", std::nullopt, "f-cyc-b", 2, 1000);
  add_entry("f-cyc-b", "CycleB", std::nullopt, "f-cyc-a", 3, 1000);
  add_entry("u-dangling", "Orphan", "https://orphan.example/", "missing-folder",
            4, 1000);

  const auto plan1 =
      zan::PlanBookmarkSyncApply(tree.Snapshot(), {}, remote, 1000);
  Check(plan1.has_changes && !plan1.ops.empty(), "initial apply emits ops");
  tree.ApplyPlan(plan1);

  Check(tree.nodes["f-parent"].parent_id == "bookmark_bar",
        "parent folder created under bookmark_bar");
  Check(tree.nodes["f-child"].parent_id == "f-parent",
        "child folder created under parent folder");
  Check(tree.nodes["u-leaf"].parent_id == "f-child",
        "leaf URL created under child folder");
  Check(tree.nodes["f-self"].parent_id == "other",
        "self-referencing folder detached safely to other");
  Check(tree.nodes["u-dangling"].parent_id == "other",
        "dangling parent_id falls back safely to other");
  Check(tree.nodes["f-cyc-a"].parent_id == "other" ||
            tree.nodes["f-cyc-b"].parent_id == "other",
        "2-node folder cycle broken to other");

  const auto plan2 =
      zan::PlanBookmarkSyncApply(tree.Snapshot(), plan1.merged_tombstones,
                                 remote, 1000);
  Check(!plan2.has_changes && plan2.ops.empty(),
        "re-applying identical remote doc produces 0 ops (idempotent)");
}

// P1-4: Folder deletion & type conflict evacuate both surviving synced
// children AND unsynced local children (`file:` / `javascript:` bookmarklets).
void TestFolderDeletionEvacuatesSurvivingAndUnsyncedChildren() {
  MockTree tree;
  tree.AddLocal("f-del", "OldFolder", std::nullopt, "bookmark_bar", 100);
  tree.AddLocal("u-keep", "NewLocalChild", "https://keep.example/", "f-del", 500);
  tree.AddLocal("u-bookmarklet", "LocalJS", "javascript:alert(1)", "f-del", 500);
  tree.AddLocal("u-localfile", "LocalPDF", "file:///tmp/notes.pdf", "f-del", 500);
  tree.AddLocal("x-conflict", "WasUrl", "https://was-url.example/", "other", 100);

  zan::SyncBookmarksDoc remote;
  remote.updated_at_ms = 600;

  zan::SyncBookmarkEntry del_f;
  del_f.id = "f-del";
  del_f.updated_at_ms = 300;
  del_f.deleted_at_ms = 300;
  remote.bookmarks.push_back(del_f);

  zan::SyncBookmarkEntry now_folder;
  now_folder.id = "x-conflict";
  now_folder.title = "NowFolder";
  now_folder.url = std::nullopt;
  now_folder.parent_id = "bookmark_bar";
  now_folder.order = 0;
  now_folder.updated_at_ms = 400;
  remote.bookmarks.push_back(now_folder);

  const auto plan =
      zan::PlanBookmarkSyncApply(tree.Snapshot(), {}, remote, 600);
  tree.ApplyPlan(plan);

  Check(tree.nodes.find("f-del") == tree.nodes.end(), "deleted folder removed");
  Check(tree.nodes.find("u-keep") != tree.nodes.end() &&
            tree.nodes["u-keep"].parent_id == "other",
        "surviving synced child evacuated to other");
  Check(tree.nodes.find("u-bookmarklet") != tree.nodes.end() &&
            tree.nodes["u-bookmarklet"].parent_id == "bookmark_bar",
        "unsynced javascript: bookmarklet preserved on folder deletion");
  Check(tree.nodes.find("u-localfile") != tree.nodes.end() &&
            tree.nodes["u-localfile"].parent_id == "bookmark_bar",
        "unsynced file: bookmark preserved on folder deletion");
  Check(tree.nodes.find("x-conflict") != tree.nodes.end() &&
            !tree.nodes["x-conflict"].url.has_value() &&
            tree.nodes["x-conflict"].title == "NowFolder" &&
            tree.nodes["x-conflict"].parent_id == "bookmark_bar",
        "URL-to-folder type conflict resolved by delete + recreate");

  const auto plan_again = zan::PlanBookmarkSyncApply(
      tree.Snapshot(), plan.merged_tombstones, remote, 600);
  Check(plan_again.ops.empty(),
        "re-apply after deletion and type conflict is idempotent");
}

}  // namespace

int main() {
  if (const char* dump = std::getenv("ZAN_DUMP_BOOKMARKS_WIRE_JSON");
      dump && std::string_view(dump) == "1") {
    zan::SyncBookmarksDoc doc;
    doc.updated_at_ms = 1700000005000LL;
    zan::SyncBookmarkEntry f;
    f.id = "11111111-1111-4111-8111-111111111111";
    f.title = "Dev";
    f.url = std::nullopt;
    f.parent_id = "bookmark_bar";
    f.order = 0;
    f.updated_at_ms = 1700000001000LL;
    doc.bookmarks.push_back(f);

    zan::SyncBookmarkEntry b;
    b.id = "22222222-2222-4222-8222-222222222222";
    b.title = "Zan Browser";
    b.url = "https://zan.bz/";
    b.parent_id = f.id;
    b.order = 0;
    b.updated_at_ms = 1700000002000LL;
    doc.bookmarks.push_back(b);

    zan::SyncBookmarkEntry t;
    t.id = "33333333-3333-4333-8333-333333333333";
    t.updated_at_ms = 1700000003000LL;
    t.deleted_at_ms = 1700000003000LL;
    doc.bookmarks.push_back(t);

    std::cout << DumpBookmarksDocWireJsonForPionTest(doc) << "\n";
    return 0;
  }

  TestUnloadedModelRefusesExport();
  TestSafeUrlFilteringAndReservedRoots();
  TestRemoteTimestampAuthoritativeNoResurrection();
  TestPersistedStateSurvivesRestart();
  TestReservedChromiumUuidsRejected();
  TestPreLoadMergeOrderingAndMonotonicClock();
  TestFrozenUntrackedFolderBaselinePreventsResurrection();
  TestUnknownExtensionFieldsPreserved();
  TestLocalWinMergesRemoteUnknownFieldsAndTombstoneClears();
  TestInvalidUrlDoesNotDestroyExistingNodeOrAck();
  TestUppercaseRemoteUuidRenamesLowercaseLocalNode();
  TestDeepFolderChainBounded();
  TestTombstoneTrackerAntiResurrectionAndCap();
  TestOutOfOrderFoldersCycleBreakingAndIdempotency();
  TestFolderDeletionEvacuatesSurvivingAndUnsyncedChildren();

  std::cout << "SYNC_BOOKMARKS_POLICY_OK (" << g_checks << " checks)\n";
  return 0;
}
