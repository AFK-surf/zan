"""Small C++ fixtures for Python host tests. Insert BASE_* inside namespace base."""

# The standard headers a host harness starts from (one copy, so harnesses list only what they add to it).
STD_INCLUDES = "".join(
    f"#include <{h}>\n"
    for h in (
        "algorithm", "cassert", "cstdint", "cstdio", "cstdlib", "functional", "iostream", "map", "memory",
        "optional", "set", "string", "utility", "variant", "vector",
    )
)

EXPECT = r"""
namespace {
int g_assertions = 0;
void Expect(bool cond, const char* msg) {
  ++g_assertions;
  if (!cond) {
    std::cerr << "FAIL: " << msg << "\n";
    std::exit(1);
  }
}
}  // namespace
"""



def checker(fail: str) -> str:
    """`Check(ok, msg)`: counts into `g_checks` and exits 1 printing (std::cerr) `<fail>: <msg>` (place inside a namespace)."""
    return (
        "int g_checks = 0;\n"
        "void Check(bool ok, const char* msg) {\n"
        "  ++g_checks;\n"
        f'  if (!ok) {{ std::cerr << "{fail}: " << msg << "\\n"; std::exit(1); }}\n'
        "}\n"
    )


BASE_NO_DESTRUCTOR = r"""
template <class T>
class NoDestructor {
 public:
  T& operator*() { return val_; }
  T* operator->() { return &val_; }
 private:
  T val_{};
};
"""

BASE_WEAK_PTR = r"""
template <typename T>
class WeakPtr {
 public:
  WeakPtr() = default;
  WeakPtr(std::shared_ptr<bool> alive, T* ptr) : alive_(std::move(alive)), ptr_(ptr) {}
  explicit operator bool() const { return alive_ && *alive_ && ptr_ != nullptr; }
  T* operator->() const { return ptr_; }
 private:
  std::shared_ptr<bool> alive_;
  T* ptr_ = nullptr;
};
template <typename T>
class WeakPtrFactory {
 public:
  explicit WeakPtrFactory(T* ptr) : alive_(std::make_shared<bool>(true)), ptr_(ptr) {}
  ~WeakPtrFactory() { *alive_ = false; }
  void InvalidateWeakPtrs() { *alive_ = false; alive_ = std::make_shared<bool>(true); }
  WeakPtr<T> GetWeakPtr() { return WeakPtr<T>(alive_, ptr_); }
 private:
  std::shared_ptr<bool> alive_;
  T* ptr_ = nullptr;
};
"""

RAW_PTR = r"""
template <typename T>
class raw_ptr {
 public:
  raw_ptr() = default;
  raw_ptr(T* p) : ptr_(p) {}
  raw_ptr& operator=(T* p) { ptr_ = p; return *this; }
  T* get() const { return ptr_; }
  T* operator->() const { return ptr_; }
  operator T*() const { return ptr_; }
  explicit operator bool() const { return ptr_ != nullptr; }
 private:
  T* ptr_ = nullptr;
};
"""

BASE_SCOPED_OBSERVATION = r"""
template <class Source, class Observer>
class ScopedObservation {
 public:
  explicit ScopedObservation(Observer* obs) : obs_(obs) {}
  ~ScopedObservation() { Reset(); }
  void Observe(Source* src) {
    Reset();
    src_ = src;
    if (src_) src_->AddObserver(obs_);
  }
  void Reset() {
    if (src_) {
      src_->RemoveObserver(obs_);
      src_ = nullptr;
    }
  }
  bool IsObserving() const { return src_ != nullptr; }
  bool IsObservingSource(Source* src) const { return src_ == src; }
  Source* GetSource() const { return src_; }

 private:
  Observer* obs_;
  Source* src_ = nullptr;
};
"""

BASE_REPEATING_CLOSURE = r"""
struct RepeatingClosure {
  std::function<void()> fn;
  RepeatingClosure() = default;
  template <typename F>
  RepeatingClosure(F f) : fn(std::move(f)) {}
  explicit operator bool() const { return static_cast<bool>(fn); }
  void Run() const { if (fn) fn(); }
};
"""

BASE_FILE_PATH = r"""
struct FilePath {
  string p;
  FilePath() = default;
  explicit FilePath(string s) : p(std::move(s)) {}
  bool empty() const { return p.empty(); }
  FilePath BaseName() const {
    auto pos = p.find_last_of('/');
    return FilePath(pos == string::npos ? p : p.substr(pos + 1));
  }
  string AsUTF8Unsafe() const { return p; }
  bool operator==(const FilePath& o) const { return p == o.p; }
  bool operator!=(const FilePath& o) const { return p != o.p; }
  bool operator<(const FilePath& o) const { return p < o.p; }
};
"""

# The drag, tab and theme RPCs use implicit conversions and share values
# through the dictionary. Store tests have their own cloning and JSON rules.
BASE_VALUES = r"""
struct Value;
struct ListValue : std::vector<Value> {
  using std::vector<Value>::vector;
  void Append(Value v);
  ListValue Clone() const;
  template <class F>
  void EraseIf(F f) { std::erase_if(*this, f); }
  const std::vector<Value>& vec() const { return *this; }
};

struct DictValue {
  std::map<std::string, std::shared_ptr<Value>> m;
  const Value* Find(const std::string& k) const {
    auto it = m.find(k);
    return it == m.end() ? nullptr : it->second.get();
  }
  Value* Find(const std::string& k) {
    auto it = m.find(k);
    return it == m.end() ? nullptr : it->second.get();
  }
  const std::string* FindString(const std::string& k) const;
  const DictValue* FindDict(const std::string& k) const;
  const ListValue* FindList(const std::string& k) const;
  DictValue* FindDict(const std::string& k);
  ListValue* FindList(const std::string& k);
  std::optional<bool> FindBool(const std::string& k) const;
  std::optional<int> FindInt(const std::string& k) const;
  std::optional<double> FindDouble(const std::string& k) const;
  bool empty() const { return m.empty(); }
  DictValue Clone() const { return *this; }
  void Set(const std::string& k, Value v);
  void Merge(DictValue o) { for (auto& [k, v] : o.m) m[k] = v; }
};

struct Value {
  std::variant<std::monostate, int, double, bool, std::string, DictValue, ListValue> v;
  Value() = default;
  Value(int i) : v(i) {}
  Value(double d) : v(d) {}
  Value(bool b) : v(b) {}
  Value(std::string s) : v(std::move(s)) {}
  Value(const char* s) : v(std::string(s)) {}
  Value(std::string_view s) : v(std::string(s)) {}
  Value(DictValue d) : v(std::move(d)) {}
  Value(ListValue l) : v(std::move(l)) {}
  bool is_none() const { return std::holds_alternative<std::monostate>(v); }
  bool is_int() const { return std::holds_alternative<int>(v); }
  bool is_bool() const { return std::holds_alternative<bool>(v); }
  bool is_string() const { return std::holds_alternative<std::string>(v); }
  int GetInt() const { return std::get<int>(v); }
  bool GetBool() const { return std::get<bool>(v); }
  const std::string& GetString() const { return std::get<std::string>(v); }
  const std::string* GetIfString() const { return std::get_if<std::string>(&v); }
  const DictValue* GetIfDict() const { return std::get_if<DictValue>(&v); }
  DictValue* GetIfDict() { return std::get_if<DictValue>(&v); }
  const ListValue* GetIfList() const { return std::get_if<ListValue>(&v); }
  ListValue* GetIfList() { return std::get_if<ListValue>(&v); }
  const DictValue& GetDict() const { return std::get<DictValue>(v); }
  DictValue& GetDict() { return std::get<DictValue>(v); }
  Value Clone() const { return *this; }
};

void ListValue::Append(Value v) { push_back(std::move(v)); }
ListValue ListValue::Clone() const { return *this; }

const std::string* DictValue::FindString(const std::string& k) const {
  auto* x = Find(k);
  return x ? x->GetIfString() : nullptr;
}
const DictValue* DictValue::FindDict(const std::string& k) const {
  auto* x = Find(k);
  return x ? x->GetIfDict() : nullptr;
}
const ListValue* DictValue::FindList(const std::string& k) const {
  auto* x = Find(k);
  return x ? x->GetIfList() : nullptr;
}
DictValue* DictValue::FindDict(const std::string& k) {
  auto* x = Find(k);
  return x ? x->GetIfDict() : nullptr;
}
ListValue* DictValue::FindList(const std::string& k) {
  auto* x = Find(k);
  return x ? x->GetIfList() : nullptr;
}
std::optional<bool> DictValue::FindBool(const std::string& k) const {
  auto* x = Find(k);
  return x && x->is_bool() ? std::optional<bool>(x->GetBool()) : std::nullopt;
}
std::optional<int> DictValue::FindInt(const std::string& k) const {
  auto* x = Find(k);
  return x && x->is_int() ? std::optional<int>(x->GetInt()) : std::nullopt;
}
// As Chromium's: an int is a number too.
std::optional<double> DictValue::FindDouble(const std::string& k) const {
  const Value* x = Find(k);
  if (!x) return std::nullopt;
  if (auto* d = std::get_if<double>(&x->v)) return *d;
  if (auto* i = std::get_if<int>(&x->v)) return static_cast<double>(*i);
  return std::nullopt;
}
void DictValue::Set(const std::string& k, Value v) { m[k] = std::make_shared<Value>(std::move(v)); }
"""

TAB_STRIP_TYPES = r"""
namespace sessions {
struct SessionID {
  int v = -1;
  int id() const { return v; }
};
struct SessionTabHelper {
  static SessionID IdForTab(content::WebContents* wc) {
    return SessionID{wc ? wc->id : -1};
  }
};
}  // namespace sessions

namespace split_tabs {
struct SplitTabId {
  std::string s;
  std::string ToString() const { return s; }
  bool operator==(const SplitTabId& o) const { return s == o.s; }
};
}  // namespace split_tabs

class TabStripModel;
class TabStripModelObserver {
 public:
  virtual ~TabStripModelObserver();
  virtual void OnTabStripModelDestroyed(TabStripModel*) {}
  TabStripModel* watched_ = nullptr;
};
"""

# Insert in the public section of TabStripModel. Split and tear-off keep
# their own mutation callbacks, including the reentrant removal behavior.
TAB_STRIP_MEMBERS = r"""
  struct Entry {
    std::unique_ptr<content::WebContents> wc;
    bool pinned = false;
    std::string split;
  };
  std::vector<Entry> tabs;
  int active = 0;
  std::vector<TabStripModelObserver*> observers;
  std::function<void()> on_change;

  ~TabStripModel() {
    auto copy = observers;
    for (auto* o : copy) {
      o->OnTabStripModelDestroyed(this);
      o->watched_ = nullptr;
    }
  }
  void AddObserver(TabStripModelObserver* o) {
    observers.push_back(o);
    o->watched_ = this;
  }
  void RemoveObserver(TabStripModelObserver* o) {
    observers.erase(std::remove(observers.begin(), observers.end(), o),
                    observers.end());
  }

  int count() const { return static_cast<int>(tabs.size()); }
  bool empty() const { return tabs.empty(); }
  int active_index() const { return active; }
  content::WebContents* GetWebContentsAt(int i) const {
    return tabs[static_cast<size_t>(i)].wc.get();
  }
  content::WebContents* GetActiveWebContents() const {
    return (active >= 0 && active < count()) ? GetWebContentsAt(active) : nullptr;
  }
  bool IsTabPinned(int i) const { return tabs[static_cast<size_t>(i)].pinned; }
  std::optional<split_tabs::SplitTabId> GetSplitForTab(int i) const {
    const std::string& s = tabs[static_cast<size_t>(i)].split;
    if (s.empty()) return std::nullopt;
    return split_tabs::SplitTabId{s};
  }
"""

BASE_TAB_LIFETIME = r"""
struct OneShotTimer {
  bool running = false;
  bool IsRunning() const { return running; }
  void Stop() { running = false; }
};

template <class T>
struct WeakPtr {
  std::shared_ptr<T*> slot;
  explicit operator bool() const { return slot && *slot != nullptr; }
  T* get() const { return slot ? *slot : nullptr; }
  T* operator->() const { return get(); }
};

template <class T>
struct WeakPtrFactory {
  std::shared_ptr<T*> slot;
  explicit WeakPtrFactory(T* p) : slot(std::make_shared<T*>(p)) {}
  ~WeakPtrFactory() { *slot = nullptr; }
  WeakPtr<T> GetWeakPtr() { return WeakPtr<T>{slot}; }
};
"""

COPY_URL_CONTENTS = r"""
namespace content {
struct WebContents {
  GURL visible;
  GURL committed;
  const GURL& GetVisibleURL() const { return visible; }
  const GURL& GetLastCommittedURL() const { return committed; }
};
}
"""

COPY_URL_CALLBACKS = r"""
namespace base {
inline std::u16string UTF8ToUTF16(const std::string& s) {
  return std::u16string(s.begin(), s.end());
}
template <typename Sig>
class OnceCallback;
template <typename R, typename... Args>
class OnceCallback<R(Args...)> {
 public:
  OnceCallback() = default;
  OnceCallback(std::function<R(Args...)> fn) : fn_(std::move(fn)) {}
  explicit operator bool() const { return static_cast<bool>(fn_); }
  R Run(Args... args) && {
    auto f = std::move(fn_);
    return f(std::forward<Args>(args)...);
  }
 private:
  std::function<R(Args...)> fn_;
};
template <typename T>
struct WeakPtr { T* p_; };
template <typename T>
class WeakPtrFactory {
 public:
  explicit WeakPtrFactory(T* p) : p_(p) {}
  WeakPtr<T> GetWeakPtr() { return WeakPtr<T>{p_}; }
 private:
  T* p_;
};
template <typename C>
auto BindOnce(void (C::*m)(std::u16string, OnceCallback<void(bool)>, std::u16string),
              WeakPtr<C> self,
              std::u16string expected,
              OnceCallback<void(bool)> done) {
  auto shared_done = std::make_shared<OnceCallback<void(bool)>>(std::move(done));
  return OnceCallback<void(std::u16string)>(
      [self, m, expected = std::move(expected), shared_done](std::u16string actual) mutable {
        (self.p_->*m)(std::move(expected), std::move(*shared_done), std::move(actual));
      });
}
}
"""

# Each test supplies ReadClipboardText() and its own failure modes for writes.
CLIPBOARD = r"""
static int g_clipboard_writes = 0;
static int g_clipboard_seq = 1;
namespace ui {
enum class ClipboardBuffer { kCopyPaste };
struct ClipboardSequenceNumberToken {
  int v = 0;
  bool operator==(const ClipboardSequenceNumberToken&) const = default;
};
struct DataTransferEndpoint {};
struct Clipboard {
  ClipboardSequenceNumberToken tok{1};
  static Clipboard* GetForCurrentThread() {
    static Clipboard inst;
    return &inst;
  }
  const ClipboardSequenceNumberToken& GetSequenceNumber(ClipboardBuffer) {
    tok.v = g_clipboard_seq;
    return tok;
  }
  void ReadText(ClipboardBuffer,
                const std::optional<DataTransferEndpoint>&,
                base::OnceCallback<void(std::u16string)> cb) const {
    std::move(cb).Run(ReadClipboardText());
  }
};
}  // namespace ui
"""
