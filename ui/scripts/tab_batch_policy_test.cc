// Offline C++20 unit test for the sidebar's batch actions
// (`zan_tab_batch_policy.h`): the whole-target check (window, Profile, Space,
// each tab drawn, a collapsed folder's shown tab or split pair, the target
// folder listed), what each op does and in which order, and the snapshot
// batch that holds pushes for a batch's length. What a batch costs one by one
// against held in one batch is counted on the real sidebar by
// tab_batch_host_test.py.
// Evidence tier: Mock host (pure policy; no Chromium).

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "chrome/browser/ui/zan/zan_tab_batch_policy.h"

namespace {

int g_checks = 0;

void Check(bool ok, const char* what) {
  ++g_checks;
  if (!ok) {
    std::fprintf(stderr, "TAB_BATCH_POLICY_FAIL: %s\n", what);
    std::exit(1);
  }
}

using zan::TabBatchOp;
using zan::TabBatchRequest;
using zan::TabBatchTab;
using zan::TabBatchView;

TabBatchTab Tab(int id, std::string space = "w", std::string folder = "",
                std::string split = "") {
  TabBatchTab t;
  t.id = id;
  t.space_id = std::move(space);
  t.folder_id = std::move(folder);
  t.split_id = std::move(split);
  return t;
}

TabBatchView View() {
  TabBatchView v;
  v.window_id = "A";
  v.profile_id = "Default";
  v.space_id = "w";
  v.profile_spaces = {"w", "h"};
  v.active_id = 1;
  v.tabs = {Tab(7, "w", "", ""), Tab(6, "w", "f"), Tab(1), Tab(2), Tab(3),
            Tab(4), Tab(5)};
  v.tabs[0].pinned = true;
  v.tabs[3].muted = true;
  v.tabs[6].copyable = false;  // about:blank
  v.tabs[6].refused_by_folder = true;
  v.folders = {{"f", "w", false}, {"g", "h", false}};
  return v;
}

TabBatchRequest Req(TabBatchOp op, std::vector<int> ids) {
  TabBatchRequest r;
  r.op = op;
  r.window_id = "A";
  r.profile_id = "Default";
  r.space_id = "w";
  r.ids = std::move(ids);
  return r;
}

void TestVerify() {
  const TabBatchView v = View();
  std::string why;
  Check(zan::VerifyTabBatch(Req(TabBatchOp::kClose, {2, 3, 4}), v).has_value(),
        "three drawn tabs stand");
  auto stale = [&](TabBatchRequest r, const char* want, const char* what) {
    why.clear();
    Check(!zan::VerifyTabBatch(r, v, &why).has_value() && why == want, what);
  };
  TabBatchRequest r = Req(TabBatchOp::kClose, {2, 3});
  r.window_id = "B";
  stale(r, "batch_stale", "another window");
  r = Req(TabBatchOp::kClose, {2, 3});
  r.profile_id = "Other";
  stale(r, "batch_stale", "another Profile");
  r = Req(TabBatchOp::kClose, {2, 3});
  r.space_id = "h";
  stale(r, "batch_stale", "another Space");
  r = Req(TabBatchOp::kClose, {2, 3});
  r.space_id = "";
  stale(r, "batch_stale", "no Space");
  stale(Req(TabBatchOp::kClose, {2}), "batch_invalid", "one tab");
  stale(Req(TabBatchOp::kClose, {2, 2}), "batch_invalid", "a tab twice");
  stale(Req(TabBatchOp::kClose, {2, 99}), "batch_stale", "a tab gone");
  // A tab moved to another of this Profile's Spaces is not drawn here; one
  // placed in a Space that is not this Profile's still is (model.pion).
  TabBatchView moved = v;
  moved.tabs[4].space_id = "h";
  why.clear();
  Check(!zan::VerifyTabBatch(Req(TabBatchOp::kClose, {2, 3}), moved, &why) &&
            why == "batch_stale",
        "a tab moved to Home");
  moved.tabs[4].space_id = "other-profile-space";
  Check(zan::VerifyTabBatch(Req(TabBatchOp::kClose, {2, 3}), moved).has_value(),
        "a tab placed in a Space not of this Profile is drawn");
  // The target folder: listed in this Space, or nothing.
  r = Req(TabBatchOp::kFolder, {2, 3});
  r.folder_id = "g";
  stale(r, "folder_not_found", "a folder of another Space");
  r.folder_id = "zz";
  stale(r, "folder_not_found", "a folder gone");
  r.folder_id = "";
  Check(zan::VerifyTabBatch(r, v).has_value(), "taking out of folders");
}

void TestCollapsed() {
  TabBatchView v = View();
  v.folders = {{"f", "w", true}};
  v.tabs = {Tab(1), Tab(21, "w", "f", "s1"), Tab(22, "w", "f", "s1"),
            Tab(23, "w", "f")};
  for (int shown : {21, 22}) {
    v.active_id = shown;
    Check(zan::VerifyTabBatch(Req(TabBatchOp::kClose, {21, 22}), v).has_value(),
          "the drawn split pair stands with either half shown");
    Check(!zan::VerifyTabBatch(Req(TabBatchOp::kClose, {21, 22, 23}), v),
          "the folded third never does");
  }
  v.active_id = 1;
  Check(!zan::VerifyTabBatch(Req(TabBatchOp::kClose, {1, 21}), v),
        "shown tab outside: the folder draws none");
  v.active_id = 22;
  v.tabs = {Tab(1), Tab(21, "w", "f", "s1"), Tab(23, "w", "f"),
            Tab(22, "w", "f", "s1")};
  Check(!zan::VerifyTabBatch(Req(TabBatchOp::kClose, {21, 22}), v),
        "not adjacent: only the shown half is drawn");
  v.tabs = {Tab(1), Tab(21, "w", "f"), Tab(22, "w", "f"), Tab(23, "w", "f")};
  Check(!zan::VerifyTabBatch(Req(TabBatchOp::kClose, {21, 22}), v),
        "split dissolved: only the shown one is drawn");
  Check(zan::VerifyTabBatch(Req(TabBatchOp::kClose, {1, 22}), v).has_value(),
        "the shown one and a loose tab stand");

  // Collapsed ancestor hides tabs inside an expanded child subfolder (except active tab).
  TabBatchView nested = View();
  nested.folders = {{"root", "w", true, ""}, {"sub", "w", false, "root"}};
  nested.tabs = {Tab(1), Tab(31, "w", "sub"), Tab(32, "w", "sub")};
  nested.active_id = 1;
  Check(!zan::VerifyTabBatch(Req(TabBatchOp::kClose, {1, 31}), nested),
        "collapsed ancestor hides inactive subfolder tab");
  nested.active_id = 31;
  Check(zan::VerifyTabBatch(Req(TabBatchOp::kClose, {1, 31}), nested).has_value(),
        "active tab under collapsed ancestor remains drawn");
  Check(!zan::VerifyTabBatch(Req(TabBatchOp::kClose, {31, 32}), nested),
        "inactive sibling under collapsed ancestor stays hidden");
}

void TestPlan() {
  const TabBatchView v = View();
  auto plan = [&](TabBatchRequest r) {
    auto ok = zan::VerifyTabBatch(r, v);
    Check(ok.has_value(), "plan input verifies");
    return zan::PlanTabBatch(r, v, *ok);
  };
  Check(plan(Req(TabBatchOp::kClose, {7, 1, 2, 5})) ==
            std::vector<int>({7, 2, 5, 1}),
        "close: every one (blank too), the shown tab last");
  Check(plan(Req(TabBatchOp::kPin, {7, 2, 3})) == std::vector<int>({2, 3}),
        "pin: the unpinned, in order");
  TabBatchView pinned = View();
  for (TabBatchTab& t : pinned.tabs) t.pinned = true;
  auto ok = zan::VerifyTabBatch(Req(TabBatchOp::kUnpin, {2, 3, 4}), pinned);
  Check(zan::PlanTabBatch(Req(TabBatchOp::kUnpin, {2, 3, 4}), pinned, *ok) ==
            std::vector<int>({4, 3, 2}),
        "unpin: from the last up");
  Check(plan(Req(TabBatchOp::kMute, {2, 3})) == std::vector<int>({3}),
        "mute: the unmuted");
  Check(plan(Req(TabBatchOp::kUnmute, {2, 3})) == std::vector<int>({2}),
        "unmute: the muted");
  TabBatchRequest f = Req(TabBatchOp::kFolder, {6, 2, 5});
  f.folder_id = "f";
  Check(plan(f) == std::vector<int>({2}),
        "folder: pages the sidebar files, not in it yet");
  TabBatchView filed = View();
  filed.tabs[3].folder_id = "f";                                  // 2
  filed.tabs[6].folder_id = "f";                                  // 5, about:blank
  filed.tabs[5].folder_id = "f";                                  // 4: about:blank#x
  filed.tabs[5].copyable = false;
  TabBatchRequest out = Req(TabBatchOp::kFolder, {6, 2, 4, 5, 3});
  out.folder_id = "";
  auto out_ok = zan::VerifyTabBatch(out, filed);
  Check(out_ok && zan::PlanTabBatch(out, filed, *out_ok) == std::vector<int>({6, 2, 4}),
        "out of folders: every tab in one but those moveTabToFolder refuses");
  TabBatchView pending = View();
  pending.tabs[4].archive_pending = true;  // 3
  std::string why;
  Check(!zan::VerifyTabBatch(Req(TabBatchOp::kClose, {2, 3}), pending, &why) &&
            why == "tab_archive_pending",
        "a tab closing into the archive: the whole batch refused");
  Check(zan::ParseTabBatchOp("close") == TabBatchOp::kClose &&
            zan::ParseTabBatchOp("folder") == TabBatchOp::kFolder &&
            !zan::ParseTabBatchOp("archive"),
        "ops by name");
}

void TestSnapshotBatch() {
  zan::SnapshotBatch b;
  Check(!b.Hold(), "outside a batch a push goes");
  b.Begin();
  Check(!b.End(), "a batch with nothing asked pushes nothing");
  b.Begin();
  b.Begin();
  Check(b.Hold() && b.Hold(), "inside, pushes are held");
  Check(!b.End(), "the inner end pushes nothing");
  Check(b.End(), "the outer end pushes once");
  Check(!b.End() && b.depth == 0, "an end too many is harmless");
  // (a batch whose sidebar is gone is never ended: HandleTabBatch returns as
  // soon as its WeakPtr is gone, and the hold goes with the sidebar)
}

}  // namespace

int main() {
  TestVerify();
  TestCollapsed();
  TestPlan();
  TestSnapshotBatch();
  std::printf("TAB_BATCH_POLICY_TEST_OK (%d checks; Mock host)\n", g_checks);
  return 0;
}
