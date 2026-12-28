// InvarViewMounted (zan_invar_mount.h, what PeekRailViewMountedPlatform asks
// on Windows and macOS) against a model of each platform's window tree (Mock
// host): Windows mounts the rail's child HWND by SetParent() alone; macOS
// puts Invar's view in a container of the rail's own, which the
// NativeViewHost holds (Attach()). Beside it, the rule it replaces ("the host
// holds a view"), which is wrong on Windows when mounted (the host holds
// nothing there) and on macOS once the view is lost while the host still
// holds the container: kept to show which cases each gets right.
#include <cstdio>
#include <map>
#include <optional>

#include "chrome/browser/ui/zan/zan_invar_mount.h"

namespace {

struct Node { int parent = 0; bool alive = true; };
struct Tree {  // Windows: IsWindow/GetParent; macOS: view.window/superview
  std::map<int, Node> n;
  bool Alive(int v) const { auto it = n.find(v); return it != n.end() && it->second.alive; }
  int ParentOf(int v) const { return Alive(v) ? n.at(v).parent : 0; }
};

struct Rail {
  bool attached = true;
  int surface = 0;      // loader->native_view()(surface_id_), now
  int host_view = 0;    // host->native_view() (macOS: the rail's container)
  int widget_view = 0;  // HWNDForWidget(popup) / popup's NSView
};

bool Old(const Rail& r) { return r.attached && r.host_view; }
bool NewWin(const Rail& r, const Tree& t) {
  return r.attached && zan::InvarViewMounted(r.surface, r.widget_view, std::optional<int>(), t);
}
bool NewMac(const Rail& r, const Tree& t) {
  return r.attached && zan::InvarViewMounted(r.surface, r.host_view, std::optional<int>(), t) &&
         zan::InvarViewMounted(r.host_view, r.widget_view, std::optional<int>(r.host_view), t);
}

int cases = 0, old_red = 0, new_wrong = 0;
void Check(bool win, const char* name, const Rail& r, const Tree& t, bool expect) {
  ++cases;
  const bool o = Old(r), m = win ? NewWin(r, t) : NewMac(r, t);
  old_red += o != expect;
  new_wrong += m != expect;
  std::printf("%-3s %-44s want=%-5s old=%-5s%-4s new=%-5s%s\n", win ? "Win" : "Mac", name,
              expect ? "drawn" : "lost", o ? "drawn" : "lost", o == expect ? "" : " RED",
              m ? "drawn" : "lost", m == expect ? " GREEN" : " WRONG");
}

}  // namespace

int main() {
  // Windows: the popup's HWND 10, the Invar child 11 SetParent()ed under it.
  Tree w{{{10, {0}}, {11, {10}}, {12, {0}}, {13, {12}}}};
  const Rail rw{true, 11, 0, 10};
  Check(true, "mounted (SetParent, host holds nothing)", rw, w, true);
  { Tree t = w; t.n[11].parent = 12; Check(true, "child re-parented to another window", rw, t, false); }
  { Tree t = w; t.n[11].parent = 0; Check(true, "child made top-level", rw, t, false); }
  { Tree t = w; t.n[11].alive = false; Check(true, "child HWND destroyed", rw, t, false); }
  { Tree t = w; t.n[10].alive = false; Check(true, "popup HWND destroyed", rw, t, false); }
  { Rail r = rw; r.surface = 13; Check(true, "loader now names another child", r, w, false); }
  { Rail r = rw; r.surface = 0; Check(true, "loader surface gone", r, w, false); }
  { Rail r = rw; r.attached = false; Check(true, "detached", r, w, false); }
  { Rail r = rw; r.widget_view = 0; Check(true, "popup has no HWND", r, w, false); }
  // macOS: the popup's content NSView 20, the rail's container 25 added by host->Attach(), the Invar NSView 21
  // its only subview.
  Tree m{{{20, {0}}, {25, {20}}, {21, {25}}, {22, {20}}, {30, {0}}}};
  const Rail rm{true, 21, 25, 20};
  Check(false, "mounted (in its container, host->Attach)", rm, m, true);
  { Tree t = m; t.n[25].parent = 0; Check(false, "container out of the popup", rm, t, false); }
  { Tree t = m; t.n[21].parent = 0; Check(false, "view removed from its superview", rm, t, false); }
  { Tree t = m; t.n[21].parent = 30; Check(false, "view moved under another superview", rm, t, false); }
  { Tree t = m; t.n[21].alive = false; Check(false, "view out of any window", rm, t, false); }
  { Tree t = m; t.n[20].alive = false; Check(false, "popup content view gone", rm, t, false); }
  { Rail r = rm; r.host_view = 0; Check(false, "host detached", r, m, false); }
  { Rail r = rm; r.surface = 22; Check(false, "loader now names another view", r, m, false); }
  { Rail r = rm; r.host_view = 22; Check(false, "host holds another view", r, m, false); }
  { Rail r = rm; r.attached = false; Check(false, "detached", r, m, false); }
  std::printf("invar_mount_test: %d cases, the old rule wrong in %d, InvarViewMounted in %d\n", cases,
              old_red, new_wrong);
  if (new_wrong != 0 || old_red != 8) {
    std::printf("invar_mount_test: FAIL\n");
    return 1;
  }
  std::printf("invar_mount_test: PASS\n");
  return 0;
}
