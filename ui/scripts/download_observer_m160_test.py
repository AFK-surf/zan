#!/usr/bin/env python3
"""M160-exact header compile & runtime regression test for ZanDownloadObserver.

Compiles the real `zan_download_observer.h` and `zan_download_observer.cc`
against exact Chromium M160 observer & DownloadItem virtual signatures
(`ManagerGoingDown`, `OnDownloadCreated`, `CanShowInFolder`, etc.) under
`-std=c++20 -Wall -Wextra -Werror` (and ASan/UBSan on macOS/Linux).
"""

import sys

from cpp_host_harness import ZAN_DIR, compile_and_run
import chromium_test_stubs as stubs

STUBS = {
    "base/files/file_path.h": r"""
#pragma once
#include <string>
namespace base {
class FilePath {
 public:
  FilePath() = default;
  explicit FilePath(std::string p) : path_(std::move(p)) {}
  bool empty() const { return path_.empty(); }
  std::string AsUTF8Unsafe() const { return path_; }
  FilePath BaseName() const {
    auto pos = path_.find_last_of("/\\");
    return FilePath(pos == std::string::npos ? path_ : path_.substr(pos + 1));
  }
 private:
  std::string path_;
};
}  // namespace base
""",
    "base/functional/callback.h": r"""
#pragma once
#include <functional>
namespace base {
template <typename Sig>
class OnceCallback;
template <typename R, typename... Args>
class OnceCallback<R(Args...)> {
 public:
  OnceCallback() = default;
  OnceCallback(std::function<R(Args...)> fn) : fn_(std::move(fn)) {}
  explicit operator bool() const { return static_cast<bool>(fn_); }
  R Run(Args... args) && { auto f = std::move(fn_); return f(std::forward<Args>(args)...); }
 private:
  std::function<R(Args...)> fn_;
};
template <typename Sig>
class RepeatingCallback;
template <typename R, typename... Args>
class RepeatingCallback<R(Args...)> {
 public:
  RepeatingCallback() = default;
  template <typename F>
  RepeatingCallback(F&& fn) : fn_(std::forward<F>(fn)) {}
  explicit operator bool() const { return static_cast<bool>(fn_); }
  R Run(Args... args) const { return fn_(std::forward<Args>(args)...); }
 private:
  std::function<R(Args...)> fn_;
};
using OnceClosure = OnceCallback<void()>;
using RepeatingClosure = RepeatingCallback<void()>;
}  // namespace base
""",
    "base/functional/bind.h": r"""
#pragma once
#include "base/functional/callback.h"
namespace base {
template <typename T>
T* Unretained(T* p) { return p; }
template <typename C>
OnceClosure BindOnce(void (C::*m)(), C* obj) {
  return OnceClosure([m, obj]() { (obj->*m)(); });
}
}  // namespace base
""",
    "base/memory/raw_ptr.h": r"""
#pragma once
template <typename T>
using raw_ptr = T*;
""",
    "base/scoped_observation.h": "#pragma once\nnamespace base {\n" + stubs.BASE_SCOPED_OBSERVATION + "}  // namespace base\n",
    "base/scoped_multi_source_observation.h": r"""
#pragma once
#include <set>
namespace base {
template <typename Source, typename Observer>
class ScopedMultiSourceObservation {
 public:
  explicit ScopedMultiSourceObservation(Observer* obs) : obs_(obs) {}
  ~ScopedMultiSourceObservation() { RemoveAllObservations(); }
  void AddObservation(Source* s) { if (sources_.insert(s).second) s->AddObserver(obs_); }
  void RemoveObservation(Source* s) { if (sources_.erase(s)) s->RemoveObserver(obs_); }
  bool IsObservingSource(Source* s) const { return sources_.count(s) > 0; }
  void RemoveAllObservations() {
    for (Source* s : sources_) s->RemoveObserver(obs_);
    sources_.clear();
  }
 private:
  Observer* obs_;
  std::set<Source*> sources_;
};
}  // namespace base
""",
    "base/time/time.h": r"""
#pragma once
#include <cstdint>
namespace base {
class TimeDelta {
 public:
  explicit constexpr TimeDelta(int64_t ms = 0) : ms_(ms) {}
  constexpr int64_t InMilliseconds() const { return ms_; }
 private:
  int64_t ms_;
};
inline constexpr TimeDelta Milliseconds(int64_t ms) { return TimeDelta(ms); }
class Time {
 public:
  static int64_t g_now_unix_ms;
  Time() = default;
  explicit Time(int64_t ms) : ms_(ms) {}
  static Time Now() { return Time(g_now_unix_ms); }
  static Time UnixEpoch() { return Time(0); }
  bool is_null() const { return ms_ == 0; }
  TimeDelta operator-(const Time& o) const { return TimeDelta(ms_ - o.ms_); }
 private:
  int64_t ms_ = 0;
};
class TimeTicks {
 public:
  static int64_t g_now_mono_ms;
  TimeTicks() = default;
  explicit TimeTicks(int64_t ms) : ms_(ms) {}
  static TimeTicks Now() { return TimeTicks(g_now_mono_ms); }
  TimeDelta operator-(const TimeTicks& o) const { return TimeDelta(ms_ - o.ms_); }
 private:
  int64_t ms_ = 0;
};
}  // namespace base
""",
    "base/timer/timer.h": r"""
#pragma once
#include "base/functional/callback.h"
#include "base/time/time.h"
#define FROM_HERE 0
namespace base {
class OneShotTimer {
 public:
  static int g_starts;
  static OneShotTimer* g_last;
  void Start(int, TimeDelta delay, OnceClosure cb) {
    running_ = true;
    last_delay_ms_ = delay.InMilliseconds();
    cb_ = std::move(cb);
    ++g_starts;
    g_last = this;
  }
  void Stop() { running_ = false; cb_ = OnceClosure(); }
  bool IsRunning() const { return running_; }
  int64_t last_delay_ms() const { return last_delay_ms_; }
  void FireNow() {
    if (!running_) return;
    running_ = false;
    auto cb = std::move(cb_);
    if (cb) std::move(cb).Run();
  }
 private:
  bool running_ = false;
  int64_t last_delay_ms_ = 0;
  OnceClosure cb_;
};
}  // namespace base
""",
    "base/values.h": r"""
#pragma once
#include <map>
#include <memory>
#include <string>
#include <vector>
namespace base {
struct DictValue;
struct ListValue;
struct Value {
  int i = 0;
  double d = 0.0;
  bool b = false;
  std::string s;
  std::shared_ptr<ListValue> list;
  Value() = default;
  Value(int v) : i(v) {}
  Value(double v) : d(v) {}
  Value(bool v) : b(v) {}
  Value(std::string v) : s(std::move(v)) {}
  Value(ListValue l);
};
struct DictValue {
  std::map<std::string, Value> m;
  void Set(const std::string& k, Value v) { m[k] = std::move(v); }
  int FindInt(const std::string& k) const { return m.at(k).i; }
  const ListValue& FindList(const std::string& k) const { return *m.at(k).list; }
};
struct ListValue {
  std::vector<DictValue> items;
  void Append(DictValue d) { items.push_back(std::move(d)); }
};
inline Value::Value(ListValue l) : list(std::make_shared<ListValue>(std::move(l))) {}
}  // namespace base
""",
    "base/strings/utf_string_conversions.h": r"""
#pragma once
#include <string>
namespace base { inline std::string UTF16ToUTF8(const std::u16string& s) { return std::string(s.begin(), s.end()); } }
""",
    "components/download/public/common/download_danger_type.h": r"""
#pragma once
namespace download {
enum DownloadDangerType {
  DOWNLOAD_DANGER_TYPE_NOT_DANGEROUS,
  DOWNLOAD_DANGER_TYPE_DANGEROUS_FILE,
  DOWNLOAD_DANGER_TYPE_DANGEROUS_CONTENT,
  DOWNLOAD_DANGER_TYPE_UNCOMMON_CONTENT,
  DOWNLOAD_DANGER_TYPE_DEEP_SCANNED_FAILED,
  DOWNLOAD_DANGER_TYPE_PROMPT_FOR_SCANNING,
  DOWNLOAD_DANGER_TYPE_PROMPT_FOR_LOCAL_PASSWORD_SCANNING,
};
}
""",
    "components/offline_items_collection/core/fail_state.h": r"""
#pragma once
namespace offline_items_collection {
enum class FailState { NO_FAILURE, FILE_BLOCKED, LOCAL_DOWNLOAD_BLOCKED, FILE_VIRUS_INFECTED, FILE_SECURITY_CHECK_FAILED, NETWORK_FAILED };
}
""",
    "chrome/browser/download/download_item_model.h": r"""
#pragma once
#include <memory>
#include <string>
#include "components/download/public/common/download_item.h"
#include "components/offline_items_collection/core/fail_state.h"
struct DownloadUIModel {
  struct StatusTextBuilderBase { virtual ~StatusTextBuilderBase() = default; };
  struct BubbleStatusTextBuilder : StatusTextBuilderBase {};
  download::DownloadItem* item = nullptr;
};
struct DownloadItemModel : DownloadUIModel {
  static inline offline_items_collection::FailState why = offline_items_collection::FailState::NO_FAILURE;
  bool bubble = false;
  explicit DownloadItemModel(download::DownloadItem* i) { item = i; }
  DownloadItemModel(download::DownloadItem* i, std::unique_ptr<StatusTextBuilderBase> b) : bubble(b != nullptr) { item = i; }
  offline_items_collection::FailState GetLastFailState() const { return why; }
  std::u16string GetStatusText() const { return bubble ? u"Unverified download blocked" : u""; }
  DownloadUIModel* GetWeakPtr() { return this; }
};
""",
    "chrome/browser/download/download_commands.h": r"""
#pragma once
#include "chrome/browser/download/download_item_model.h"
struct DownloadCommands {
  enum Command { KEEP, DISCARD };
  static inline int kept = 0, discarded = 0;
  explicit DownloadCommands(DownloadUIModel*) {}
  void ExecuteCommand(Command c) { ++(c == KEEP ? kept : discarded); }
};
""",
    "url/gurl.h": r"""
#pragma once
#include <string>
class GURL {
 public:
  explicit GURL(std::string s = "") : s_(std::move(s)) {}
  const std::string& spec() const { return s_; }
 private:
  std::string s_;
};
""",
    "net/base/filename_util.h": r"""
#pragma once
#include <string>
#include "base/files/file_path.h"
#include "url/gurl.h"
namespace net {
inline base::FilePath GenerateFileName(const GURL& url, const std::string&, const std::string&,
                                       const std::string& suggested, const std::string&, const std::string&) {
  return suggested.empty() ? base::FilePath(url.spec()).BaseName() : base::FilePath(suggested);
}
}  // namespace net
""",
    "components/download/public/common/download_item.h": r"""
#pragma once
#include <cstdint>
#include <set>
#include "base/files/file_path.h"
#include "base/time/time.h"
#include "components/download/public/common/download_danger_type.h"
#include "url/gurl.h"
namespace download {
class DownloadItem {
 public:
  enum class InsecureDownloadStatus { SAFE, WARN, BLOCK, SILENT_BLOCK };
  enum DownloadState {
    IN_PROGRESS = 0,
    COMPLETE,
    CANCELLED,
    INTERRUPTED,
    MAX_DOWNLOAD_STATE
  };
  class Observer {
   public:
    virtual void OnDownloadUpdated(DownloadItem*) {}
    virtual void OnDownloadOpened(DownloadItem*) {}
    virtual void OnDownloadRemoved(DownloadItem*) {}
    virtual void OnDownloadDestroyed(DownloadItem*) {}
   protected:
    virtual ~Observer() = default;
  };
  virtual ~DownloadItem() = default;
  virtual void AddObserver(Observer* observer) = 0;
  virtual void RemoveObserver(Observer* observer) = 0;
  virtual uint32_t GetId() const = 0;
  virtual base::FilePath GetFileNameToReportUser() const = 0;
  virtual const base::FilePath& GetTargetFilePath() const = 0;
  virtual const base::FilePath& GetFullPath() const = 0;
  virtual const GURL& GetURL() const = 0;
  virtual std::string GetContentDisposition() const = 0;
  virtual std::string GetSuggestedFilename() const = 0;
  virtual std::string GetMimeType() const = 0;
  virtual DownloadState GetState() const = 0;
  virtual int64_t GetReceivedBytes() const = 0;
  virtual int64_t GetTotalBytes() const = 0;
  virtual bool GetFileExternallyRemoved() const = 0;
  virtual bool CanOpenDownload() = 0;
  virtual bool CanShowInFolder() = 0;
  virtual bool IsPaused() const = 0;
  virtual bool IsDangerous() const = 0;
  virtual bool IsInsecure() const = 0;
  virtual DownloadDangerType GetDangerType() const = 0;
  virtual InsecureDownloadStatus GetInsecureDownloadStatus() const = 0;
  virtual bool CanResume() const = 0;
  virtual bool IsTransient() const = 0;
  virtual base::Time GetStartTime() const = 0;
  virtual base::Time GetEndTime() const = 0;
  virtual void OpenDownload() = 0;
  virtual void ShowDownloadInShell() = 0;
  virtual void Cancel(bool user_cancel) = 0;
  virtual void Pause() = 0;
  virtual void Resume(bool user_resume) = 0;
};
}  // namespace download
""",
    "content/public/browser/download_manager.h": r"""
#pragma once
#include <cstdint>
#include <vector>
#include "components/download/public/common/download_item.h"
namespace content {
class DownloadManager {
 public:
  using DownloadVector = std::vector<download::DownloadItem*>;
  // Exact M160 content/public/browser/download_manager.h Observer interface.
  class Observer {
   public:
    virtual void OnDownloadCreated(DownloadManager*, download::DownloadItem*) {}
    virtual void OnDownloadDropped(DownloadManager*) {}
    virtual void OnManagerInitialized() {}
    virtual void ManagerGoingDown(DownloadManager*) {}
   protected:
    virtual ~Observer() = default;
  };
  virtual ~DownloadManager() = default;
  virtual void AddObserver(Observer* observer) = 0;
  virtual void RemoveObserver(Observer* observer) = 0;
  virtual void GetAllDownloads(DownloadVector* result) = 0;
  virtual download::DownloadItem* GetDownload(uint32_t id) = 0;
};
}  // namespace content
""",
    "chrome/browser/profiles/profile_observer.h": r"""
#pragma once
class Profile;
class ProfileObserver {
 public:
  virtual void OnProfileWillBeDestroyed(Profile*) {}
 protected:
  virtual ~ProfileObserver() = default;
};
""",
    "chrome/browser/profiles/profile.h": r"""
#pragma once
#include <set>
#include "chrome/browser/profiles/profile_observer.h"
#include "content/public/browser/download_manager.h"
class Profile {
 public:
  explicit Profile(content::DownloadManager* mgr) : mgr_(mgr) {}
  void AddObserver(ProfileObserver* o) { observers_.insert(o); }
  void RemoveObserver(ProfileObserver* o) { observers_.erase(o); }
  content::DownloadManager* GetDownloadManager() { return mgr_; }
  std::set<ProfileObserver*> observers_;
  content::DownloadManager* mgr_;
};
""",
}

HARNESS = stubs.STD_INCLUDES + r"""
#include "chrome/browser/download/download_commands.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/zan/zan_download_observer.h"

int64_t base::Time::g_now_unix_ms = 9000000;
int64_t base::TimeTicks::g_now_mono_ms = 1000;
int base::OneShotTimer::g_starts = 0;
base::OneShotTimer* base::OneShotTimer::g_last = nullptr;

namespace {

""" + stubs.checker("DOWNLOAD_OBSERVER_M160_FAIL") + r"""
class FakeDownloadItem : public download::DownloadItem {
 public:
  uint32_t id = 1;
  std::string filename = "file.bin", suggested;
  base::FilePath target_path{"/tmp/file.bin"};
  base::FilePath full_path{"/tmp/file.bin"};
  GURL url{"https://example.com/file.bin"};
  DownloadState state = COMPLETE;
  int64_t rx = 100, total = 100;
  bool ext_removed = false, can_open = true, can_show = true;
  bool paused = false, can_resume = false, transient = false;
  int64_t start_ms = 1000, end_ms = 2000;
  int show_in_shell_calls = 0;
  download::DownloadDangerType danger = download::DOWNLOAD_DANGER_TYPE_NOT_DANGEROUS;
  InsecureDownloadStatus insecure = InsecureDownloadStatus::SAFE;
  std::set<Observer*> observers;
  ~FakeDownloadItem() override {
    auto copy = observers;
    for (Observer* o : copy) o->OnDownloadDestroyed(this);
  }

  void AddObserver(Observer* o) override { observers.insert(o); }
  void RemoveObserver(Observer* o) override { observers.erase(o); }
  uint32_t GetId() const override { return id; }
  base::FilePath GetFileNameToReportUser() const override { return base::FilePath(filename); }
  const base::FilePath& GetTargetFilePath() const override { return target_path; }
  const base::FilePath& GetFullPath() const override { return full_path; }
  const GURL& GetURL() const override { return url; }
  std::string GetContentDisposition() const override { return ""; }
  std::string GetSuggestedFilename() const override { return suggested; }
  std::string GetMimeType() const override { return ""; }
  DownloadState GetState() const override { return state; }
  int64_t GetReceivedBytes() const override { return rx; }
  int64_t GetTotalBytes() const override { return total; }
  bool GetFileExternallyRemoved() const override { return ext_removed; }
  bool CanOpenDownload() override { return can_open; }
  bool CanShowInFolder() override { return can_show; }
  bool IsPaused() const override { return paused; }
  bool IsDangerous() const override {  // (as DownloadItemImpl: a scan that failed is not one)
    return danger != download::DOWNLOAD_DANGER_TYPE_NOT_DANGEROUS && danger != download::DOWNLOAD_DANGER_TYPE_DEEP_SCANNED_FAILED;
  }
  bool IsInsecure() const override { return insecure != InsecureDownloadStatus::SAFE; }
  download::DownloadDangerType GetDangerType() const override { return danger; }
  InsecureDownloadStatus GetInsecureDownloadStatus() const override { return insecure; }
  bool CanResume() const override { return can_resume; }
  bool IsTransient() const override { return transient; }
  base::Time GetStartTime() const override { return base::Time(start_ms); }
  base::Time GetEndTime() const override { return base::Time(end_ms); }
  void OpenDownload() override {}
  void ShowDownloadInShell() override { ++show_in_shell_calls; }
  void Cancel(bool) override { state = CANCELLED; }
  void Pause() override { paused = true; }
  void Resume(bool) override { paused = false; state = IN_PROGRESS; }
};

class FakeDownloadManager : public content::DownloadManager {
 public:
  std::set<Observer*> observers;
  std::map<uint32_t, FakeDownloadItem*> items;
  void AddObserver(Observer* o) override { observers.insert(o); }
  void RemoveObserver(Observer* o) override { observers.erase(o); }
  void GetAllDownloads(DownloadVector* out) override {
    for (auto& [id, it] : items) out->push_back(it);
  }
  download::DownloadItem* GetDownload(uint32_t id) override {
    auto it = items.find(id);
    return it == items.end() ? nullptr : it->second;
  }
  void DispatchShutdown() {
    auto copy = observers;
    for (Observer* o : copy) o->ManagerGoingDown(this);
  }
};

}  // namespace

int main() {
  // 1. P1-1: ManagerGoingDown virtual dispatch triggers Reset() and unbinds all items.
  {
    FakeDownloadManager mgr;
    Profile prof(&mgr);
    FakeDownloadItem item;
    item.id = 42;
    mgr.items[42] = &item;
    int snap_calls = 0;
    zan::ZanDownloadObserver obs(
        [&]() { ++snap_calls; }, [](const std::string&, bool) {});
    obs.SetProfile(&prof);
    Check(mgr.observers.size() == 1 && item.observers.size() == 1,
          "SetProfile observes manager and item");
    mgr.DispatchShutdown();
    Check(mgr.observers.empty() && item.observers.empty() && snap_calls == 1,
          "M160 ManagerGoingDown unbinds manager+items and refreshes snapshot");
  }

  // 2. P2-1: History ordering is identical whether loaded before or after attach.
  {
    FakeDownloadItem newer, older;
    newer.id = 20; newer.filename = "new.pdf"; newer.end_ms = 5000;
    older.id = 10; older.filename = "old.pdf"; older.end_ms = 3000;

    // Case A: loaded before SetProfile.
    FakeDownloadManager mgr_a;
    mgr_a.items[10] = &older;
    mgr_a.items[20] = &newer;
    Profile prof_a(&mgr_a);
    zan::ZanDownloadObserver obs_a([]() {}, [](const std::string&, bool) {});
    obs_a.SetProfile(&prof_a);
    auto snap_a = obs_a.BuildSnapshotDict();
    const auto& list_a = snap_a.FindList("items").items;
    Check(list_a.size() == 2 && list_a[0].FindInt("id") == 20 &&
              list_a[1].FindInt("id") == 10,
          "seeded history orders newer id 20 before older id 10");
    Check(list_a[0].m.at("updatedMs").d == 5000.0 && list_a[1].m.at("updatedMs").d == 3000.0,
          "snapshot exposes each item's end time as updatedMs (Unix ms)");

    // Case B: attached first, then delivered as newer (20) then older (10) via OnDownloadCreated.
    FakeDownloadManager mgr_b;
    Profile prof_b(&mgr_b);
    zan::ZanDownloadObserver obs_b([]() {}, [](const std::string&, bool) {});
    obs_b.SetProfile(&prof_b);
    base::Time::g_now_unix_ms = 9000001;
    obs_b.OnDownloadCreated(&mgr_b, &newer);
    base::Time::g_now_unix_ms = 9000002;
    obs_b.OnDownloadCreated(&mgr_b, &older);
    auto snap_b = obs_b.BuildSnapshotDict();
    const auto& list_b = snap_b.FindList("items").items;
    Check(list_b.size() == 2 && list_b[0].FindInt("id") == 20 &&
              list_b[1].FindInt("id") == 10,
          "async OnDownloadCreated preserves real timestamp order (20 before 10)");
  }

  // 3. P2-2: showDownloadInFolder delegates capability check to CanShowInFolder().
  {
    FakeDownloadManager mgr;
    Profile prof(&mgr);
    FakeDownloadItem cancelled;
    cancelled.id = 7;
    cancelled.state = download::DownloadItem::CANCELLED;
    cancelled.target_path = base::FilePath("/tmp/cancelled.bin");
    cancelled.full_path = base::FilePath("");
    cancelled.can_show = false;
    FakeDownloadItem ready;
    ready.id = 8;
    ready.state = download::DownloadItem::COMPLETE;
    ready.can_show = true;
    mgr.items[7] = &cancelled;
    mgr.items[8] = &ready;

    zan::ZanDownloadObserver obs([]() {}, [](const std::string&, bool) {});
    obs.SetProfile(&prof);
    Check(!obs.PerformAction("showDownloadInFolder", 7) &&
              cancelled.show_in_shell_calls == 0,
          "cancelled/empty-full-path item with CanShowInFolder()==false returns false");
    Check(obs.PerformAction("showDownloadInFolder", 8) &&
              ready.show_in_shell_calls == 1,
          "item with CanShowInFolder()==true invokes ShowDownloadInShell()");
  }

  // 4. P1-2: 4,000 async historical OnDownloadCreated coalesce into 1 timer & 1 push.
  {
    FakeDownloadManager mgr;
    Profile prof(&mgr);
    int snap_calls = 0;
    int toast_calls = 0;
    base::OneShotTimer::g_starts = 0;
    int starts = 0;
    int snaps_at_start = -1;
    zan::ZanDownloadObserver obs(
        [&]() { ++snap_calls; }, [&](const std::string&, bool) { ++toast_calls; },
        [&]() { ++starts; snaps_at_start = snap_calls; });
    obs.SetProfile(&prof);

    std::vector<std::unique_ptr<FakeDownloadItem>> hist;
    hist.reserve(4000);
    for (uint32_t i = 1; i <= 4000; ++i) {
      auto it = std::make_unique<FakeDownloadItem>();
      it->id = i;
      it->filename = "h" + std::to_string(i) + ".zip";
      it->state = download::DownloadItem::COMPLETE;
      it->end_ms = static_cast<int64_t>(i) * 1000;
      mgr.items[i] = it.get();
      obs.OnDownloadCreated(&mgr, it.get());
      hist.push_back(std::move(it));
    }
    Check(snap_calls == 0 && toast_calls == 0 && base::OneShotTimer::g_starts == 1,
          "4000 async history items trigger 0 sync pushes, 0 toasts, 1 timer");
    base::TimeTicks::g_now_mono_ms += 60;
    base::OneShotTimer::g_last->FireNow();
    Check(snap_calls == 1, "timer fires exactly 1 coalesced snapshot push");
    auto snap = obs.BuildSnapshotDict();
    const auto& items = snap.FindList("items").items;
    Check(items.size() == 12 && items[0].FindInt("id") == 4000 &&
              items[11].FindInt("id") == 3989,
          "coalesced snapshot keeps exact top-12 newest downloads");

    // Live IN_PROGRESS download still pushes & toasts immediately.
    FakeDownloadItem live;
    live.id = 9001;
    live.filename = "live.dmg";
    live.state = download::DownloadItem::IN_PROGRESS;
    live.rx = 0; live.total = 1000;
    live.end_ms = 0; live.start_ms = 9999999;
    mgr.items[9001] = &live;
    obs.OnDownloadCreated(&mgr, &live);
    Check(snap_calls == 2 && toast_calls == 1,
          "live IN_PROGRESS download still pushes & toasts immediately");
    Check(starts == 1 && snaps_at_start == 1,
          "only the live download starts, told before the push that carries it");
    base::TimeTicks::g_now_mono_ms += 500;
    live.rx = 500;
    obs.OnDownloadUpdated(&live);
    live.state = download::DownloadItem::COMPLETE;
    live.rx = 1000;
    obs.OnDownloadUpdated(&live);
    Check(starts == 1, "its progress and its end are not another start");
  }

  // 5. P2-R2: Clearing recent 64 of 129 completed downloads immediately
  //    surfaces remaining ids 65..54 in the next snapshot without reattach.
  {
    FakeDownloadManager mgr;
    Profile prof(&mgr);
    base::DictValue latest_snap;
    zan::ZanDownloadObserver obs(
        [&]() { latest_snap = obs.BuildSnapshotDict(); },
        [](const std::string&, bool) {});
    obs.SetProfile(&prof);

    std::vector<std::unique_ptr<FakeDownloadItem>> items;
    items.reserve(129);
    for (uint32_t i = 1; i <= 129; ++i) {
      auto it = std::make_unique<FakeDownloadItem>();
      it->id = i;
      it->filename = "c" + std::to_string(i) + ".pdf";
      it->state = download::DownloadItem::COMPLETE;
      it->end_ms = static_cast<int64_t>(i) * 1000;
      mgr.items[i] = it.get();
      obs.OnDownloadCreated(&mgr, it.get());
      items.push_back(std::move(it));
    }
    for (uint32_t i = 129; i >= 66; --i) {
      mgr.items.erase(i);
      obs.OnDownloadRemoved(items[i - 1].get());
    }
    const auto& after = latest_snap.FindList("items").items;
    Check(after.size() == 12 && after[0].FindInt("id") == 65 &&
              after[11].FindInt("id") == 54,
          "removing recent 64 of 129 items immediately yields ids 65..54");
  }

  // 6. Concurrent IN_PROGRESS downloads keep stable order across progress ticks
  //    (both with non-zero start_ms and with start_ms == 0 fallback to NowUnixMs).
  {
    auto run_concurrent_case = [](bool with_start_ms) {
      FakeDownloadManager mgr;
      Profile prof(&mgr);
      zan::ZanDownloadObserver obs([]() {}, [](const std::string&, bool) {});
      obs.SetProfile(&prof);

      FakeDownloadItem first, second;
      first.id = with_start_ms ? 301 : 401;
      first.filename = "first.iso";
      first.state = download::DownloadItem::IN_PROGRESS;
      first.rx = 0; first.total = 1000;
      first.start_ms = with_start_ms ? 5000 : 0;
      first.end_ms = 0;

      second.id = with_start_ms ? 302 : 402;
      second.filename = "second.iso";
      second.state = download::DownloadItem::IN_PROGRESS;
      second.rx = 0; second.total = 1000;
      second.start_ms = with_start_ms ? 6000 : 0;
      second.end_ms = 0;

      const double expected_first_ms = with_start_ms ? 5000.0 : 10000.0;
      const double expected_second_ms = with_start_ms ? 6000.0 : 10100.0;

      mgr.items[first.id] = &first;
      base::Time::g_now_unix_ms = 10000;
      base::TimeTicks::g_now_mono_ms = 2000;
      obs.OnDownloadCreated(&mgr, &first);

      mgr.items[second.id] = &second;
      base::Time::g_now_unix_ms = 10100;
      base::TimeTicks::g_now_mono_ms = 2100;
      obs.OnDownloadCreated(&mgr, &second);

      auto assert_stable = [&](const char* label) {
        auto snap = obs.BuildSnapshotDict();
        const auto& items = snap.FindList("items").items;
        Check(items.size() == 2 &&
                  items[0].FindInt("id") == static_cast<int>(second.id) &&
                  items[1].FindInt("id") == static_cast<int>(first.id),
              label);
        Check(items[0].m.at("updatedMs").d == expected_second_ms &&
                  items[1].m.at("updatedMs").d == expected_first_ms,
              label);
      };

      assert_stable("initial concurrent IN_PROGRESS order");

      // Alternating progress updates as wall-clock advances must not swap rows.
      base::Time::g_now_unix_ms = 10500;
      base::TimeTicks::g_now_mono_ms = 2500;
      first.rx = 250;
      obs.OnDownloadUpdated(&first);
      assert_stable("after first progress update");

      base::Time::g_now_unix_ms = 10800;
      base::TimeTicks::g_now_mono_ms = 2800;
      second.rx = 300;
      obs.OnDownloadUpdated(&second);
      assert_stable("after second progress update");

      base::Time::g_now_unix_ms = 11100;
      base::TimeTicks::g_now_mono_ms = 3100;
      first.rx = 500;
      obs.OnDownloadUpdated(&first);
      assert_stable("after alternating first progress update");

      // Completion updates updatedMs to end_ms and moves item after active row.
      base::Time::g_now_unix_ms = 12500;
      base::TimeTicks::g_now_mono_ms = 3500;
      second.state = download::DownloadItem::COMPLETE;
      second.rx = 1000;
      second.end_ms = 12000;
      obs.OnDownloadUpdated(&second);
      auto done_snap = obs.BuildSnapshotDict();
      const auto& done_items = done_snap.FindList("items").items;
      Check(done_items.size() == 2 &&
                done_items[0].FindInt("id") == static_cast<int>(first.id) &&
                done_items[1].FindInt("id") == static_cast<int>(second.id),
            "completed second moves behind active first");
      Check(done_items[0].m.at("updatedMs").d == expected_first_ms &&
                done_items[1].m.at("updatedMs").d == 12000.0,
            "completed item updatedMs switches to end_ms");
    };

    run_concurrent_case(/*with_start_ms=*/true);
    run_concurrent_case(/*with_start_ms=*/false);
  }

  // 7. What holds a download back, and what may settle it.
  {
    using Item = download::DownloadItem;
    using offline_items_collection::FailState;
    FakeDownloadManager mgr;
    Profile prof(&mgr);
    FakeDownloadItem item;
    item.id = 7;
    mgr.items[7] = &item;
    std::string toast;
    bool toast_held = false;
    zan::ZanDownloadObserver obs([]() {}, [&](const std::string& m, bool held) { toast = m; toast_held = held; });
    obs.SetProfile(&prof);
    const auto check = [&](Item::DownloadState state, download::DownloadDangerType danger, Item::InsecureDownloadStatus insecure,
                           FailState why, const std::string& hold, const char* what) {
      item.state = state;
      item.danger = danger;
      item.insecure = insecure;
      DownloadItemModel::why = why;
      obs.OnDownloadUpdated(&item);
      auto snap = obs.BuildSnapshotDict();
      auto& m = snap.FindList("items").items[0].m;
      Check((m.contains("hold") ? m.at("hold").s : "") == hold && m.contains("note") == !hold.empty(), what);
      if (!hold.empty()) Check(m.at("note").s == "Unverified download blocked", "why, as the bubble says it");
      const int kept = DownloadCommands::kept, gone = DownloadCommands::discarded;
      const bool keep = obs.PerformAction("keepDownload", 7), discard = obs.PerformAction("discardDownload", 7);
      Check(keep == (hold == "keep") && DownloadCommands::kept == kept + keep, "kept where one press may, and only there");
      Check(discard == (hold == "keep" || hold == "review") && DownloadCommands::discarded == gone + discard, "discarded while held");
    };
    const auto safe = Item::InsecureDownloadStatus::SAFE;
    const auto none = download::DOWNLOAD_DANGER_TYPE_NOT_DANGEROUS;
    check(Item::IN_PROGRESS, none, safe, FailState::NO_FAILURE, "", "an ordinary one");
    check(Item::IN_PROGRESS, download::DOWNLOAD_DANGER_TYPE_DANGEROUS_FILE, safe, FailState::NO_FAILURE, "keep", "a kind of file to ask about");
    Check(toast_held && toast == "file.bin: Unverified download blocked", "said as it is held");
    check(Item::IN_PROGRESS, download::DOWNLOAD_DANGER_TYPE_UNCOMMON_CONTENT, safe, FailState::NO_FAILURE, "keep", "an uncommon one");
    check(Item::IN_PROGRESS, none, Item::InsecureDownloadStatus::BLOCK, FailState::NO_FAILURE, "keep", "over an insecure connection");
    check(Item::IN_PROGRESS, none, Item::InsecureDownloadStatus::SILENT_BLOCK, FailState::NO_FAILURE, "", "a silent block stays silent");
    check(Item::IN_PROGRESS, download::DOWNLOAD_DANGER_TYPE_DANGEROUS_CONTENT, safe, FailState::NO_FAILURE, "review", "known malware is not kept on one press");
    check(Item::IN_PROGRESS, download::DOWNLOAD_DANGER_TYPE_PROMPT_FOR_SCANNING, safe, FailState::NO_FAILURE, "review", "one to be scanned");
    check(Item::IN_PROGRESS, download::DOWNLOAD_DANGER_TYPE_DEEP_SCANNED_FAILED, safe, FailState::NO_FAILURE, "", "one Chromium does not wait for: Keep would be a CHECK");
    check(Item::INTERRUPTED, none, safe, FailState::FILE_BLOCKED, "blocked", "a policy's block");
    check(Item::INTERRUPTED, none, safe, FailState::FILE_VIRUS_INFECTED, "blocked", "a scan's block");
    check(Item::INTERRUPTED, none, safe, FailState::NETWORK_FAILED, "", "a lost connection is not one");
    check(Item::COMPLETE, download::DOWNLOAD_DANGER_TYPE_DANGEROUS_FILE, safe, FailState::NO_FAILURE, "", "kept, it is an ordinary one");

    // A policy ends it before it has a path: still named, and only once it has ended.
    const auto name = [&] { return obs.BuildSnapshotDict().FindList("items").items[0].m.at("filename").s; };
    item.filename.clear();
    item.target_path = item.full_path = base::FilePath();
    check(Item::IN_PROGRESS, none, safe, FailState::NO_FAILURE, "", "its name not known yet");
    Check(name().empty(), "no name guessed while Chromium settles it");
    check(Item::INTERRUPTED, none, safe, FailState::FILE_BLOCKED, "blocked", "blocked before it had a path");
    Check(name() == "file.bin", "named by its address");
    Check(toast_held && toast == "file.bin: Unverified download blocked", "and said by that name");
    item.suggested = "report.zip";
    obs.OnDownloadUpdated(&item);
    Check(name() == "report.zip", "or as the page named it");
  }

  std::printf("DOWNLOAD_OBSERVER_M160_PASS checks=%d\n", g_checks);
  return 0;
}
"""


def main() -> int:
    compile_and_run(
        HARNESS,
        "download_observer_m160",
        extra_sources=[ZAN_DIR / "zan_download_observer.cc"],
        mock_headers=STUBS,
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
