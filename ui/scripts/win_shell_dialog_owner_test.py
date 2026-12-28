#!/usr/bin/env python3
"""Mock host for Windows shell-dialog owners: a WS_CHILD member-profile window resolves to its root host.

Compiles Zan's patched ui/shell_dialogs/base_shell_dialog_win.cc (taken from engine/patches, not copied) against a
fake HWND tree, and checks that select_file_dialog_win.cc hands the resolved root, not the raw owner, to the dialog.
"""
import re

from cpp_host_harness import compile_and_run, upto
from patch_sources import patch_source

BASE = patch_source("ui/shell_dialogs/base_shell_dialog_win.cc")
SELECT = patch_source("ui/shell_dialogs/select_file_dialog_win.cc")

# Everything Zan's patch leaves in the ui namespace: helpers, BeginRun/EndRun/IsRunningDialogForOwner.
impl = upto(BASE, "namespace ui {", "}  // namespace ui")
assert "HWND ResolveRootOwner(HWND owner)" in impl
assert "owner = ResolveRootOwner(owner);" in upto(impl, "BaseShellDialogImpl::BeginRun(", "void BaseShellDialogImpl::EndRun")
assert "SetOwnerEnabled(ResolveRootOwner(owner), false);" in impl
# The upstream top-level CHECK stays; it now holds because BeginRun resolves first.
assert "CHECK(!owner || owner == GetAncestor(owner, GA_ROOT)," in impl

mock = r'''#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <set>

// A fake Win32 window tree: each window has a parent (WS_CHILD) or none (top level).
struct Window { Window* parent = nullptr; bool enabled = true; bool alive = true; };
using HWND = Window*;
constexpr int GA_ROOT = 2;
HWND GetAncestor(HWND w, int flag) {
  if (flag != GA_ROOT || !w || !w->alive) return nullptr;
  while (w->parent) w = w->parent;
  return w;
}
bool IsWindow(HWND w) { return w && w->alive; }
int enable_calls = 0;
bool EnableWindow(HWND w, bool enabled) { ++enable_calls; bool was = !w->enabled; w->enabled = enabled; return was; }

int check_failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { ++check_failures; std::fprintf(stderr, "CHECK failed: %s\n", #cond); } } while (0)
#define DCHECK(cond) CHECK(cond)
#define FROM_HERE 0
template <class T> using scoped_refptr = std::shared_ptr<T>;
namespace base {
enum class NotFatalUntil { M163 };
struct SingleThreadTaskRunner {};
template <class T> struct NoDestructor {
  T* value = new T();
  T& operator*() { return *value; }
};
enum class TaskPriority { USER_BLOCKING };
enum class TaskShutdownBehavior { CONTINUE_ON_SHUTDOWN };
struct MayBlock {};
struct Traits { Traits(TaskPriority, TaskShutdownBehavior, MayBlock) {} };
enum class SingleThreadTaskRunnerThreadMode { DEDICATED };
struct ThreadPool {
  static scoped_refptr<SingleThreadTaskRunner> CreateCOMSTATaskRunner(Traits, SingleThreadTaskRunnerThreadMode) {
    return std::make_shared<SingleThreadTaskRunner>();
  }
};
}  // namespace base

namespace ui {
class BaseShellDialogImpl {
 public:
  BaseShellDialogImpl();
  virtual ~BaseShellDialogImpl();
  static void DisableOwner(HWND owner);
  class RunState {
   public:
    RunState();
    ~RunState();
    HWND owner;
    scoped_refptr<base::SingleThreadTaskRunner> dialog_task_runner;
  };
  std::unique_ptr<RunState> BeginRun(HWND owner);
  void EndRun(std::unique_ptr<RunState> run_state);
  bool IsRunningDialogForOwner(HWND owner) const;
  using Owners = std::set<HWND>;
  static Owners& GetOwners();
  static int instance_count_;
};
}  // namespace ui

''' + impl + r'''}  // namespace ui

#define EXPECT(cond) do { if (!(cond)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #cond); return 1; } } while (0)

int main() {
  Window host, member{&host}, member2{&host}, inner{&member}, other;
  ui::BaseShellDialogImpl dialogs;

  // 1. A member window resolves to the group host: tracked, CHECK-clean, host disabled, member untouched.
  auto run = dialogs.BeginRun(&member);
  EXPECT(check_failures == 0);
  EXPECT(run->owner == &host);
  EXPECT(run->owner == GetAncestor(run->owner, GA_ROOT));
  EXPECT(run->dialog_task_runner);
  EXPECT(!host.enabled);
  EXPECT(member.enabled && member2.enabled);
  EXPECT(ui::BaseShellDialogImpl::GetOwners() == ui::BaseShellDialogImpl::Owners{&host});

  // 2. While it runs, the host and every window under it report the dialog; an unrelated window does not.
  EXPECT(dialogs.IsRunningDialogForOwner(&host));
  EXPECT(dialogs.IsRunningDialogForOwner(&member));
  EXPECT(dialogs.IsRunningDialogForOwner(&member2));
  EXPECT(dialogs.IsRunningDialogForOwner(&inner));
  EXPECT(!dialogs.IsRunningDialogForOwner(&other));
  EXPECT(!dialogs.IsRunningDialogForOwner(nullptr));
  // The dialog thread re-disables via a member HWND: still the host.
  host.enabled = true;
  ui::BaseShellDialogImpl::DisableOwner(&member);
  EXPECT(!host.enabled && member.enabled);
  dialogs.EndRun(std::move(run));
  EXPECT(check_failures == 0);
  EXPECT(host.enabled);
  EXPECT(ui::BaseShellDialogImpl::GetOwners().empty());
  EXPECT(!dialogs.IsRunningDialogForOwner(&host));
  EXPECT(!dialogs.IsRunningDialogForOwner(&member));
  EXPECT(!dialogs.IsRunningDialogForOwner(&member2));

  // 3. DisableOwner on a member disables the host only.
  ui::BaseShellDialogImpl::DisableOwner(&member2);
  EXPECT(!host.enabled && member2.enabled && member.enabled);
  host.enabled = true;

  // A top-level owner is unchanged by the fix; two different roots run side by side.
  auto top = dialogs.BeginRun(&host);
  auto side = dialogs.BeginRun(&other);
  EXPECT(top->owner == &host && side->owner == &other);
  EXPECT(!host.enabled && !other.enabled);
  dialogs.EndRun(std::move(side));
  dialogs.EndRun(std::move(top));
  EXPECT(host.enabled && other.enabled);
  EXPECT(check_failures == 0);

  // 4. No owner: nothing tracked, nothing enabled or disabled, no CHECK.
  int calls = enable_calls;
  auto none = dialogs.BeginRun(nullptr);
  EXPECT(none->owner == nullptr);
  EXPECT(ui::BaseShellDialogImpl::GetOwners().empty());
  dialogs.EndRun(std::move(none));
  EXPECT(enable_calls == calls);
  ui::BaseShellDialogImpl::DisableOwner(nullptr);
  EXPECT(check_failures == 0);

  std::puts("win_shell_dialog_owner: OK");
  return 0;
}
'''

compile_and_run(mock, "win_shell_dialog_owner_test", include_overlay=False)

# 5. SelectFileImpl gives the dialog thread (IFileDialog::Show, AutoCloseDialogEventHandler, DisableOwner) the
#    root BeginRun resolved, read before run_state is moved into the bound reply.
select = upto(SELECT, "  std::unique_ptr<RunState> run_state = BeginRun(owner);", "bool SelectFileDialogImpl::HasMultipleFileTypeChoicesImpl")
assert "HWND dialog_owner = run_state->owner;" in select
post = re.search(r"base::BindOnce\(&DoSelectFileOnDialogTaskRunner,(.*?)base::SingleThreadTaskRunner::GetCurrentDefault\(\)", select, re.S)
assert post, "DoSelectFileOnDialogTaskRunner post not found"
bound = [a.strip() for a in post.group(1).split(",") if a.strip()]
assert bound[-1] == "dialog_owner", bound
assert "owner" not in bound, "the raw (possibly WS_CHILD) owner must not reach the dialog thread"
assert select.index("HWND dialog_owner = run_state->owner;") < select.index("std::move(run_state)")
print("win_shell_dialog_owner: select_file_dialog passes the resolved root owner")
