#include "chrome/browser/ui/zan/zan_sync_bookmarks.h"

#include <cmath>
#include <set>
#include <string_view>
#include <unordered_map>
#include <utility>
#include "base/auto_reset.h"
#include "base/files/file.h"
#include "base/files/file_util.h"
#include "base/files/important_file_writer.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/location.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/task_traits.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "base/uuid.h"
#include "chrome/browser/bookmarks/bookmark_model_factory.h"
#include "chrome/browser/profiles/profile.h"
#include "components/bookmarks/browser/bookmark_node.h"
#include "components/bookmarks/browser/bookmark_uuids.h"
#include "components/bookmarks/common/bookmark_metrics.h"
#include "url/gurl.h"

namespace zan {
namespace {

using bookmarks::BookmarkModel;
using bookmarks::BookmarkNode;
constexpr char kSyncIdMetaInfoKey[] = "zan_sync_id";
constexpr char kStateFileName[] = "zan_sync_bookmarks_state.json";
constexpr double kMaxExactJsonInt = 9007199254740991.0;
constexpr size_t kMaxStateFileBytes = 8 * 1024 * 1024;
constexpr auto kEditSource = bookmarks::metrics::BookmarkEditSource::kOther;

std::optional<int64_t> ReadExactInt64(const base::Value* val) {
  if (!val || (!val->is_double() && !val->is_int())) return std::nullopt;
  const double v = val->GetDouble();
  return (std::isfinite(v) && v >= -kMaxExactJsonInt && v <= kMaxExactJsonInt && std::trunc(v) == v)
             ? std::optional(static_cast<int64_t>(v)) : std::nullopt;
}
bool ReadOptUtf8(const base::DictValue& d, std::string_view k, bool allow_null, std::string* o) {
  const base::Value* v = d.Find(k);
  if (!v || (allow_null && v->is_none())) return true;
  if (!v->is_string() || !base::IsStringUTF8(v->GetString())) return false;
  *o = v->GetString();
  return true;
}
bool ReadOptInt(const base::DictValue& d, std::string_view k, bool allow_null, int64_t mn,
                std::optional<int64_t>* o) {
  const base::Value* v = d.Find(k);
  if (!v || (allow_null && v->is_none())) return true;
  if (const auto n = ReadExactInt64(v); n && *n >= mn) { *o = *n; return true; }
  return false;
}
bool IsChromiumReservedUuid(const base::Uuid& uuid) {
  if (!uuid.is_valid()) return false;
  const std::string low = uuid.AsLowercaseString();
  static constexpr std::array<const char*, 7> kIds = {
      bookmarks::kRootNodeUuid, bookmarks::kBookmarkBarNodeUuid, bookmarks::kOtherBookmarksNodeUuid,
      bookmarks::kMobileBookmarksNodeUuid, bookmarks::kManagedNodeUuid,
      bookmarks::kShoppingCollectionUuid, bookmarks::kBannedUuidDueToPastSyncBug};
  for (const char* r : kIds) if (low == r) return true;
  return IsReservedChromiumBookmarkUuid(low);
}
bool IsSafeGurl(const GURL& g) { return g.is_valid() && g.SchemeIsHTTPOrHTTPS() && IsSafeBookmarkUrl(g.spec()); }
bool IsSyncableNode(const BookmarkNode* n) { return n && (n->is_folder() || (n->is_url() && IsSafeGurl(n->url()))); }
int64_t NodeTimestampMs(const BookmarkNode* n) {
  if (!n) return 0;
  int64_t ts = n->date_added().InMillisecondsSinceUnixEpoch();
  if (n->is_folder())
    if (const int64_t m = n->date_folder_modified().InMillisecondsSinceUnixEpoch(); m > ts) ts = m;
  return ts > 0 ? ts : 0;
}
std::string NodeSyncId(const BookmarkNode* n) {
  if (!n) return {};
  std::string cid;
  return (n->GetMetaInfo(kSyncIdMetaInfoKey, &cid) && IsValidBookmarkEntryId(cid))
             ? NormalizeBookmarkId(cid) : n->uuid().AsLowercaseString();
}
const BookmarkNode* FindNodeByMetaSyncIdRecursive(const BookmarkNode* n, std::string_view sid, int d) {
  if (!n || d > kMaxBookmarkTreeDepth) return nullptr;
  for (const auto& c : n->children()) {
    std::string cid;
    if (c->GetMetaInfo(kSyncIdMetaInfoKey, &cid) && NormalizeBookmarkId(cid) == sid) return c.get();
    if (c->is_folder()) if (const auto* h = FindNodeByMetaSyncIdRecursive(c.get(), sid, d + 1)) return h;
  }
  return nullptr;
}
bool HasOtherNodeWithSyncIdRecursive(const BookmarkNode* root,
                                     const BookmarkNode* exclude,
                                     std::string_view target_sid,
                                     int d) {
  if (!root || d > kMaxBookmarkTreeDepth) return false;
  for (const auto& cp : root->children()) {
    const BookmarkNode* c = cp.get();
    if (c != exclude && IsSyncableNode(c) && NodeSyncId(c) == target_sid) return true;
    if (c->is_folder() && HasOtherNodeWithSyncIdRecursive(c, exclude, target_sid, d + 1)) return true;
  }
  return false;
}
void IndexSubtreeBySyncId(const BookmarkNode* p,
                          int d,
                          std::unordered_map<std::string, const BookmarkNode*>* out) {
  if (!p || d > kMaxBookmarkTreeDepth) return;
  for (const auto& cp : p->children()) {
    const BookmarkNode* c = cp.get();
    if (IsSyncableNode(c)) {
      const std::string sid = NodeSyncId(c);
      if (IsValidBookmarkEntryId(sid)) (*out)[sid] = c;
    }
    if (c->is_folder()) IndexSubtreeBySyncId(c, d + 1, out);
  }
}
void EraseSubtreeFromIndex(const BookmarkNode* n,
                           int d,
                           std::unordered_map<std::string, const BookmarkNode*>* out) {
  if (!n || d > kMaxBookmarkTreeDepth) return;
  if (n->is_folder()) {
    for (const auto& cp : n->children()) EraseSubtreeFromIndex(cp.get(), d + 1, out);
  }
  if (IsSyncableNode(n)) {
    const std::string sid = NodeSyncId(n);
    if (auto it = out->find(sid); it != out->end() && it->second == n) out->erase(it);
  }
}
void CollectSyncIdClaims(const BookmarkNode* p, int d,
                         std::vector<BookmarkSyncIdClaim>* claims,
                         std::vector<const BookmarkNode*>* nodes) {
  if (!p || d > kMaxBookmarkTreeDepth) return;
  for (const auto& cp : p->children()) {
    const BookmarkNode* c = cp.get();
    if (IsSyncableNode(c)) {
      std::string cid;
      c->GetMetaInfo(kSyncIdMetaInfoKey, &cid);
      claims->push_back({c->uuid().AsLowercaseString(), std::move(cid)});
      nodes->push_back(c);
    }
    if (c->is_folder()) CollectSyncIdClaims(c, d + 1, claims, nodes);
  }
}
bool FreezeSubtreeBaselines(const BookmarkNode* p, BookmarkTombstoneTracker* t, int d) {
  if (!p || d > kMaxBookmarkTreeDepth) return false;
  bool seeded = false;
  for (const auto& cp : p->children()) {
    const BookmarkNode* c = cp.get();
    if (!IsSyncableNode(c)) continue;
    seeded |= t->SeedUntrackedLive(NodeSyncId(c), NodeTimestampMs(c));
    if (c->is_folder()) seeded |= FreezeSubtreeBaselines(c, t, d + 1);
  }
  return seeded;
}
void CollectSubtreeSnapshots(const BookmarkNode* p, const std::string& pid,
                             const BookmarkTombstoneTracker& t, int d,
                             std::vector<LocalBookmarkNodeSnapshot>* out) {
  if (!p || d > kMaxBookmarkTreeDepth) return;
  int64_t ord = 0;
  for (const auto& cp : p->children()) {
    const BookmarkNode* c = cp.get();
    if (!IsSyncableNode(c)) continue;
    const std::string id = NodeSyncId(c);
    if (!IsValidBookmarkEntryId(id)) continue;
    out->push_back({id, base::UTF16ToUTF8(c->GetTitle()),
                    c->is_url() ? std::optional(c->url().spec()) : std::nullopt,
                    pid, ord++, t.EffectiveUpdatedAtMs(id, NodeTimestampMs(c)), {}});
    if (c->is_folder()) CollectSubtreeSnapshots(c, id, t, d + 1, out);
  }
}
size_t MapSyncOrderToRealIndex(const BookmarkNode* p, int64_t sidx, const BookmarkNode* mv) {
  if (!p) return 0u;
  const size_t target = sidx <= 0 ? 0u : static_cast<size_t>(sidx);
  for (size_t i = 0, seen = 0; i < p->children().size(); ++i) {
    const BookmarkNode* c = p->children()[i].get();
    if (c != mv && IsSyncableNode(c) && seen++ == target) return i;
  }
  return p->children().size();
}
struct CreateIdBinding {
  std::optional<base::Uuid> uuid;
  BookmarkNode::MetaInfoMap meta;
  bool has_meta = false;
  const BookmarkNode::MetaInfoMap* meta_ptr() const { return has_meta ? &meta : nullptr; }
};
CreateIdBinding BindCreateId(const BookmarkModel* model, const std::string& sid) {
  CreateIdBinding b;
  if (const base::Uuid u = base::Uuid::ParseCaseInsensitive(sid);
      u.is_valid() && !IsChromiumReservedUuid(u) &&
      (!model || !model->GetNodeByUuid(u, BookmarkModel::NodeTypeForUuidLookup::kLocalOrSyncableNodes))) {
    b.uuid = u;
  } else {
    b.meta[kSyncIdMetaInfoKey] = sid;
    b.has_meta = true;
  }
  return b;
}
bool IsKnownEntryKey(std::string_view k) {
  return k == "id" || k == "title" || k == "url" || k == "parent_id" ||
         k == "order" || k == "updated_at_ms" || k == "deleted_at_ms";
}
struct ParsedBookmarksPayload {
  SyncBookmarksDoc doc;
  base::DictValue unknown_doc_fields;
  std::map<std::string, base::DictValue> unknown_entry_fields;
};
std::optional<ParsedBookmarksPayload> ParseBookmarksDocDict(const base::DictValue& dict) {
  const auto top_upd = ReadExactInt64(dict.Find("updated_at_ms"));
  const base::ListValue* list = dict.FindList("bookmarks");
  if (!top_upd || *top_upd < 0 || !list) return std::nullopt;
  ParsedBookmarksPayload out;
  out.doc.updated_at_ms = *top_upd;
  out.doc.bookmarks.reserve(list->size());
  for (const auto [k, v] : dict)
    if (k != "updated_at_ms" && k != "bookmarks" && k != "awaiting_initial_pull")
      out.unknown_doc_fields.Set(k, v.Clone());
  for (const base::Value& item : *list) {
    const base::DictValue* d = item.GetIfDict();
    if (!d) return std::nullopt;
    const std::string* id = d->FindString("id");
    if (!id || !base::IsStringUTF8(*id) || base::TrimWhitespaceASCII(*id, base::TRIM_ALL).empty())
      return std::nullopt;
    std::optional<int64_t> upd, del, ord; std::string title, pid;
    if (!ReadOptInt(*d, "updated_at_ms", false, 0, &upd) ||
        !ReadOptInt(*d, "deleted_at_ms", true, 1, &del) ||
        !ReadOptInt(*d, "order", true, -kSyncMaxSafeJsonInt, &ord) ||
        !ReadOptUtf8(*d, "title", false, &title) || !ReadOptUtf8(*d, "parent_id", true, &pid))
      return std::nullopt;
    std::optional<std::string> url;
    if (const base::Value* uv = d->Find("url"); uv && !uv->is_none()) {
      if (!uv->is_string()) return std::nullopt;
      url = uv->GetString();
    }
    if (!IsValidBookmarkEntryId(*id)) continue;
    const int64_t del_ms = del.value_or(0);
    if (del_ms == 0 && url) {
      const GURL g(*url);
      if (url->size() > kMaxBookmarkUrlBytes || !IsSafeBookmarkUrl(*url) || !IsSafeGurl(g)) continue;
      url = g.spec();
    }
    const std::string nid = NormalizeBookmarkId(*id);
    if (del_ms == 0) {
      base::DictValue extra;
      for (const auto [k, v] : *d) if (!IsKnownEntryKey(k)) extra.Set(k, v.Clone());
      if (!extra.empty()) out.unknown_entry_fields[nid] = std::move(extra);
    }
    out.doc.bookmarks.push_back({nid, std::move(title), std::move(url), NormalizeBookmarkId(pid),
                                 ord, upd.value_or(0), del_ms, {}});
  }
  return out;
}
base::DictValue BookmarksDocToDict(const SyncBookmarksDoc& doc, const base::DictValue& unk_doc,
                                   const std::map<std::string, base::DictValue>& unk_entries) {
  base::DictValue root;
  for (const auto [k, v] : unk_doc)
    if (k != "updated_at_ms" && k != "bookmarks") root.Set(k, v.Clone());
  root.Set("updated_at_ms", static_cast<double>(doc.updated_at_ms));
  base::ListValue list;
  for (const SyncBookmarkEntry& e : doc.bookmarks) {
    if (!IsValidBookmarkEntryId(e.id)) continue;
    base::DictValue item;
    if (!e.IsTombstone())
      if (auto it = unk_entries.find(e.id); it != unk_entries.end())
        for (const auto [k, v] : it->second) if (!IsKnownEntryKey(k)) item.Set(k, v.Clone());
    item.Set("id", e.id);
    if (e.IsTombstone()) {
      item.Set("updated_at_ms", static_cast<double>(e.updated_at_ms > e.deleted_at_ms ? e.updated_at_ms : e.deleted_at_ms));
      item.Set("deleted_at_ms", static_cast<double>(e.deleted_at_ms));
    } else {
      item.Set("title", e.title);
      item.Set("url", e.url ? base::Value(*e.url) : base::Value());
      item.Set("parent_id", !e.parent_id.empty() ? base::Value(e.parent_id) : base::Value());
      item.Set("order", static_cast<double>(e.order.value_or(0)));
      item.Set("updated_at_ms", static_cast<double>(e.updated_at_ms));
    }
    list.Append(std::move(item));
  }
  root.Set("bookmarks", std::move(list));
  return root;
}
BookmarkStateReadResult ReadStateFileOnBackground(const base::FilePath& path) {
  if (path.empty()) return {BookmarkStateReadStatus::kNotFound, {}};
  base::File f(path, base::File::FLAG_OPEN | base::File::FLAG_READ);
  if (!f.IsValid())
    return {f.error_details() == base::File::FILE_ERROR_NOT_FOUND
                ? BookmarkStateReadStatus::kNotFound : BookmarkStateReadStatus::kError, {}};
  f.Close();
  std::string raw;
  if (!base::ReadFileToStringWithMaxSize(path, &raw, kMaxStateFileBytes) || raw.empty())
    return {BookmarkStateReadStatus::kError, {}};
  const auto root = base::JSONReader::ReadDict(raw, base::JSON_PARSE_RFC);
  if (!root) return {BookmarkStateReadStatus::kError, {}};
  BookmarkSyncPersistedState st;
  if (const base::Value* lv = root->Find("live_updated_at_ms")) {
    if (!lv->is_dict()) return {BookmarkStateReadStatus::kError, {}};
    for (const auto [k, v] : lv->GetDict())
      if (const auto ts = ReadExactInt64(&v); ts && *ts >= 0 && IsValidBookmarkEntryId(k))
        st.live_updated_at_ms[NormalizeBookmarkId(k)] = *ts;
  }
  if (const base::Value* tv = root->Find("tombstones")) {
    if (!tv->is_list()) return {BookmarkStateReadStatus::kError, {}};
    for (const base::Value& item : tv->GetList())
      if (const auto* td = item.GetIfDict()) {
        const auto* id = td->FindString("id");
        const auto del = ReadExactInt64(td->Find("deleted_at_ms")), upd = ReadExactInt64(td->Find("updated_at_ms"));
        if (id && del && *del > 0 && IsValidBookmarkEntryId(*id))
          st.tombstones.push_back({NormalizeBookmarkId(*id), (upd && *upd > *del) ? *upd : *del, *del});
      }
  }
  if (const base::Value* av = root->Find("has_applied_remote")) {
    if (!av->is_bool()) return {BookmarkStateReadStatus::kError, {}};
    st.has_applied_remote = av->GetBool();
  } else {
    // Legacy v0.6.7 state file without this field: already synced before.
    st.has_applied_remote = true;
  }
  return {BookmarkStateReadStatus::kOk, std::move(st)};
}
std::optional<std::string> SerializePersistedStateJson(const BookmarkSyncPersistedState& st) {
  base::DictValue root, live; base::ListValue tombs;
  for (const auto& [id, ts] : st.live_updated_at_ms) live.Set(id, static_cast<double>(ts));
  for (const auto& t : st.tombstones) {
    base::DictValue td;
    td.Set("id", t.id); td.Set("updated_at_ms", static_cast<double>(t.updated_at_ms));
    td.Set("deleted_at_ms", static_cast<double>(t.deleted_at_ms));
    tombs.Append(std::move(td));
  }
  root.Set("live_updated_at_ms", std::move(live));
  root.Set("tombstones", std::move(tombs));
  root.Set("has_applied_remote", st.has_applied_remote);
  auto json = base::WriteJsonWithOptions(root, base::OPTIONS_OMIT_DOUBLE_TYPE_PRESERVATION);
  return (json && json->size() <= kMaxStateFileBytes) ? std::move(json) : std::nullopt;
}
bool WriteStateFileOnBackground(const base::FilePath& path, std::string json, bool retry) {
  return !path.empty() && json.size() <= kMaxStateFileBytes &&
         (base::ImportantFileWriter::WriteFileAtomically(path, json) ||
          (retry && base::ImportantFileWriter::WriteFileAtomically(path, json)));
}
void FlushPreLoadStateOnBackground(const base::FilePath& path, BookmarkSyncPersistedState mem, int64_t now_ms) {
  BookmarkStateReadResult disk = ReadStateFileOnBackground(path);
  if (disk.status == BookmarkStateReadStatus::kError) return;
  BookmarkTombstoneTracker merged; merged.LoadState(std::move(mem), now_ms);
  if (disk.status == BookmarkStateReadStatus::kOk) merged.MergeLoadedState(std::move(disk.state), now_ms);
  if (const auto json = SerializePersistedStateJson(merged.ExportState()))
    WriteStateFileOnBackground(path, *json, true);
}

}  // namespace

ZanSyncBookmarksAdapter::ZanSyncBookmarksAdapter(
    Profile* profile, base::RepeatingClosure on_structural_changed,
    base::FilePath state_path_override,
    scoped_refptr<base::SequencedTaskRunner> io_task_runner)
    : on_structural_changed_(std::move(on_structural_changed)) {
  if (!profile || profile->ShutdownStarted() ||
      !ShouldSyncBrowserContext(profile->IsOffTheRecord(), profile->IsGuestSession(),
                                profile->IsSystemProfile())) return;
  Profile* orig = profile->GetOriginalProfile();
  if (!orig || orig->ShutdownStarted()) return;
  state_path_ = !state_path_override.empty() ? std::move(state_path_override)
                                             : orig->GetPath().AppendASCII(kStateFileName);
  if (auto* model = BookmarkModelFactory::GetForBrowserContext(orig)) {
    model_ = model;
    observation_.Observe(model_);
    if (state_path_.empty()) { state_loaded_ = true; return; }
    io_task_runner_ =
        io_task_runner
            ? std::move(io_task_runner)
            : base::ThreadPool::CreateSequencedTaskRunner(
                  {base::MayBlock(), base::TaskPriority::USER_VISIBLE,
                   base::TaskShutdownBehavior::BLOCK_SHUTDOWN});
    io_task_runner_->PostTaskAndReplyWithResult(
        FROM_HERE, base::BindOnce(&ReadStateFileOnBackground, state_path_),
        base::BindOnce(&ZanSyncBookmarksAdapter::OnStateLoaded, weak_factory_.GetWeakPtr()));
  }
}
ZanSyncBookmarksAdapter::~ZanSyncBookmarksAdapter() { Shutdown(); }

void ZanSyncBookmarksAdapter::Shutdown() {
  persist_retry_timer_.Stop();
  if (!state_load_failed_ && io_task_runner_ && !state_path_.empty()) {
    if (!state_loaded_ && dirty_before_load_)
      io_task_runner_->PostTask(
          FROM_HERE, base::BindOnce(&FlushPreLoadStateOnBackground, state_path_,
                                    tracker_.ExportState(), CurrentEpochMs()));
    else if (state_loaded_ &&
             (persist_dirty_ || persist_in_flight_ || persist_gen_ > persisted_gen_))
      if (const auto json = SerializePersistedStateJson(tracker_.ExportState()))
        io_task_runner_->PostTask(
            FROM_HERE, base::BindOnce(base::IgnoreResult(&WriteStateFileOnBackground), state_path_,
                                      *json, true));
  }
  dirty_before_load_ = persist_dirty_ = persist_in_flight_ = false;
  weak_factory_.InvalidateWeakPtrs(); observation_.Reset(); model_ = nullptr;
  pending_inbox_doc_.reset();
}
int64_t ZanSyncBookmarksAdapter::CurrentEpochMs() { return base::Time::Now().InMillisecondsSinceUnixEpoch(); }
std::array<const BookmarkNode*, 3> ZanSyncBookmarksAdapter::SyncableRoots() const {
  return model_ ? std::array<const BookmarkNode*, 3>{model_->bookmark_bar_node(), model_->other_node(), model_->mobile_node()}
                : std::array<const BookmarkNode*, 3>{nullptr, nullptr, nullptr};
}
void ZanSyncBookmarksAdapter::OnStateLoaded(BookmarkStateReadResult disk) {
  if (!model_) return;
  if (disk.status == BookmarkStateReadStatus::kError) { state_load_failed_ = true; return; }
  const int64_t now_ms = CurrentEpochMs();
  if (disk.status == BookmarkStateReadStatus::kOk)
    tracker_.MergeLoadedState(std::move(disk.state), now_ms);
  state_loaded_ = true;
  if (dirty_before_load_) { dirty_before_load_ = false; PersistState(); }
  MaybeReplayPendingDoc(now_ms);
}
bool ZanSyncBookmarksAdapter::DeduplicateSyncIdMetaAcrossSyncableRoots(int64_t now_ms) {
  if (!model_ || !model_->loaded()) return false;
  std::vector<BookmarkSyncIdClaim> claims;
  std::vector<const BookmarkNode*> nodes;
  for (const BookmarkNode* r : SyncableRoots()) CollectSyncIdClaims(r, 0, &claims, &nodes);
  const std::vector<BookmarkSyncIdFix> fixes = PlanBookmarkSyncIdDedup(claims);
  bool deduped = false;
  base::AutoReset<bool> guard(&applying_remote_, true);
  for (size_t i = 0; i < fixes.size(); ++i) {
    if (fixes[i] == BookmarkSyncIdFix::kKeep) continue;
    if (fixes[i] == BookmarkSyncIdFix::kClearMeta)
      model_->DeleteNodeMetaInfo(nodes[i], kSyncIdMetaInfoKey);
    else
      model_->SetNodeMetaInfo(nodes[i], kSyncIdMetaInfoKey,
                              base::Uuid::GenerateRandomV4().AsLowercaseString());
    tracker_.RecordLiveMutation(NodeSyncId(nodes[i]), now_ms);
    deduped = true;
  }
  return deduped;
}
void ZanSyncBookmarksAdapter::OnStatePersisted(uint64_t gen, bool ok) {
  persist_in_flight_ = false;
  if (!model_ || state_load_failed_) return;
  if (ok) {
    if (gen > persisted_gen_) persisted_gen_ = gen;
    persist_retry_count_ = 0;
    if (persist_dirty_ || persist_gen_ > persisted_gen_) PersistState();
  } else {
    persist_dirty_ = true;
    if (persist_retry_count_ < 3) {
      ++persist_retry_count_;
      persist_retry_timer_.Start(
          FROM_HERE, base::Milliseconds(200 << persist_retry_count_),
          base::BindOnce(&ZanSyncBookmarksAdapter::PersistState, weak_factory_.GetWeakPtr()));
    }
  }
}
void ZanSyncBookmarksAdapter::MaybeReplayPendingDoc(int64_t now_ms) {
  if (!model_ || !model_->loaded() || !state_loaded_) return;
  if (!pending_inbox_doc_) {
    // Adapter just became ready: repair IDs duplicated while it was not observing.
    if (DeduplicateSyncIdMetaAcrossSyncableRoots(now_ms)) FinishLocalMutation();
    return;
  }
  base::DictValue pending = std::move(*pending_inbox_doc_); pending_inbox_doc_.reset();
  ApplyBookmarksDoc(pending, now_ms);
}
bool ZanSyncBookmarksAdapter::FreezeUntrackedLocalBaselines(int64_t now_ms) {
  if (!model_ || !model_->loaded()) return false;
  // Runs first so snapshots, the live index and baselines only ever see unique IDs.
  const bool deduped = DeduplicateSyncIdMetaAcrossSyncableRoots(now_ms);
  bool seeded = false;
  for (const BookmarkNode* r : SyncableRoots()) seeded |= FreezeSubtreeBaselines(r, &tracker_, 0);
  if (deduped || seeded) PersistState();
  return deduped;
}
void ZanSyncBookmarksAdapter::PersistState() {
  if (state_load_failed_ || state_path_.empty() || !io_task_runner_) return;
  if (!state_loaded_) { dirty_before_load_ = true; return; }
  ++persist_gen_;
  if (persist_in_flight_) { persist_dirty_ = true; return; }
  persist_retry_timer_.Stop();
  if (const auto json = SerializePersistedStateJson(tracker_.ExportState())) {
    persist_dirty_ = false; persist_in_flight_ = true;
    io_task_runner_->PostTaskAndReplyWithResult(
        FROM_HERE, base::BindOnce(&WriteStateFileOnBackground, state_path_, *json, false),
        base::BindOnce(&ZanSyncBookmarksAdapter::OnStatePersisted, weak_factory_.GetWeakPtr(),
                       persist_gen_));
  }
}
void ZanSyncBookmarksAdapter::FinishLocalMutation() {
  PersistState(); if (on_structural_changed_) on_structural_changed_.Run();
}
bool ZanSyncBookmarksAdapter::IsSyncableParentOrDescendant(const BookmarkNode* n) const {
  if (!model_ || !n) return false;
  const auto roots = SyncableRoots();
  for (int s = 0; n && s <= kMaxBookmarkTreeDepth + 4; ++s, n = n->parent())
    if (n == roots[0] || n == roots[1] || n == roots[2]) return true;
  return false;
}
bool ZanSyncBookmarksAdapter::IsUnderSyncableRoot(const BookmarkNode* n) const {
  return model_ && n && !model_->is_permanent_node(n) && IsSyncableParentOrDescendant(n->parent());
}
std::optional<base::DictValue> ZanSyncBookmarksAdapter::ExportBookmarksDoc(int64_t now_ms) {
  if (!model_ || !model_->loaded() || !state_loaded_) return std::nullopt;
  FreezeUntrackedLocalBaselines(now_ms);
  const auto doc = BuildBookmarksExportDoc(true, CollectLocalSnapshots(), tracker_.Tombstones(), now_ms);
  if (!doc) return std::nullopt;
  base::DictValue out = BookmarksDocToDict(*doc, unknown_doc_fields_, unknown_entry_fields_);
  if (!tracker_.HasAppliedRemote()) out.Set("awaiting_initial_pull", true);
  return out;
}
bool ZanSyncBookmarksAdapter::ApplyBookmarksDoc(const base::DictValue& doc) {
  return ApplyBookmarksDoc(doc, CurrentEpochMs());
}
bool ZanSyncBookmarksAdapter::ApplyBookmarksDoc(const base::DictValue& doc, int64_t now_ms) {
  if (!model_ || state_load_failed_) return false;
  auto parsed = ParseBookmarksDocDict(doc);
  if (!parsed) return false;
  if (!model_->loaded() || !state_loaded_) { pending_inbox_doc_ = doc.Clone(); return true; }
  const bool deduped = FreezeUntrackedLocalBaselines(now_ms);
  const bool was_awaiting_initial_pull = !tracker_.HasAppliedRemote();
  const auto local_snapshots = CollectLocalSnapshots();
  const BookmarkSyncApplyPlan plan = PlanBookmarkSyncApply(
      local_snapshots, tracker_.Tombstones(), parsed->doc, now_ms);
  std::unordered_map<std::string, const BookmarkNode*> live_by_sync_id = IndexLiveBySyncId();
  auto find_live = [&](const std::string& sid) -> const BookmarkNode* {
    if (!IsValidBookmarkEntryId(sid)) return nullptr;
    auto it = live_by_sync_id.find(NormalizeBookmarkId(sid));
    return it != live_by_sync_id.end() ? it->second : nullptr;
  };
  auto resolve_parent = [&](const std::string& pid) -> const BookmarkNode* {
    if (const auto k = BookmarkRootKindFromId(pid)) {
      return SyncableRoots()[*k == BookmarkRootKind::kBookmarkBar ? 0
                             : (*k == BookmarkRootKind::kOther ? 1 : 2)];
    }
    if (const auto* f = find_live(pid); f && f->is_folder() && IsUnderSyncableRoot(f)) return f;
    return model_->other_node();
  };
  std::set<std::string> failed_ids;
  {
    base::AutoReset<bool> guard(&applying_remote_, true);
    for (const BookmarkApplyOp& op : plan.ops) {
      const BookmarkNode* n = find_live(op.id);
      if (op.kind == BookmarkApplyOpKind::kCreateFolder ||
          op.kind == BookmarkApplyOpKind::kCreateUrl) {
        const BookmarkNode* p = n ? nullptr : resolve_parent(op.parent_id);
        if (!p || !p->is_folder() || !IsSyncableParentOrDescendant(p)) {
          failed_ids.insert(op.id); continue;
        }
        const size_t idx = MapSyncOrderToRealIndex(p, op.index, nullptr);
        CreateIdBinding idb = BindCreateId(model_, op.id);
        const std::optional<base::Time> ct =
            op.updated_at_ms > 0
                ? std::optional(base::Time::FromMillisecondsSinceUnixEpoch(op.updated_at_ms))
                : std::nullopt;
        const BookmarkNode* c = nullptr;
        if (op.kind == BookmarkApplyOpKind::kCreateFolder)
          c = model_->AddFolder(p, idx, base::UTF8ToUTF16(op.title), idb.meta_ptr(), ct, idb.uuid);
        else if (const GURL g(op.url); IsSafeGurl(g))
          c = model_->AddURL(p, idx, base::UTF8ToUTF16(op.title), g, idb.meta_ptr(), ct, idb.uuid, false);
        if (!c) failed_ids.insert(op.id);
        else live_by_sync_id[NormalizeBookmarkId(op.id)] = c;
      } else if (op.kind == BookmarkApplyOpKind::kUpdateTitle) {
        if (!IsUnderSyncableRoot(n)) { failed_ids.insert(op.id); continue; }
        if (const std::u16string t = base::UTF8ToUTF16(op.title); n->GetTitle() != t)
          model_->SetTitle(n, t, kEditSource);
      } else if (op.kind == BookmarkApplyOpKind::kUpdateUrl) {
        const GURL g(op.url);
        if (!IsUnderSyncableRoot(n) || !n->is_url() || !IsSafeGurl(g)) { failed_ids.insert(op.id); continue; }
        if (n->url() != g) model_->SetURL(n, g, kEditSource);
      } else if (op.kind == BookmarkApplyOpKind::kMove) {
        const BookmarkNode* np = resolve_parent(op.parent_id);
        if (!IsUnderSyncableRoot(n) || !np || !np->is_folder() ||
            !IsSyncableParentOrDescendant(np) || np->HasAncestor(n)) { failed_ids.insert(op.id); continue; }
        size_t mi = MapSyncOrderToRealIndex(np, op.index, n);
        model_->Move(n, np, mi > np->children().size() ? np->children().size() : mi);
      } else if (op.kind == BookmarkApplyOpKind::kRebindSyncId) {
        if (!IsUnderSyncableRoot(n) || !IsValidBookmarkEntryId(op.target_id) ||
            find_live(op.target_id) != nullptr) {
          failed_ids.insert(op.target_id);
          continue;
        }
        model_->SetNodeMetaInfo(n, kSyncIdMetaInfoKey, op.target_id);
        live_by_sync_id.erase(NormalizeBookmarkId(op.id));
        live_by_sync_id[NormalizeBookmarkId(op.target_id)] = n;
      } else if (op.kind == BookmarkApplyOpKind::kDelete && IsUnderSyncableRoot(n)) {
        if (n->is_folder()) EvacuateUnsyncedChildrenBeforeRemove(n);
        EraseSubtreeFromIndex(n, 0, &live_by_sync_id);
        model_->Remove(n, kEditSource, FROM_HERE);
      }
    }
  }
  for (const auto& [old_id, new_id] : plan.converged_sync_ids) {
    if (failed_ids.count(new_id)) continue;
    tracker_.ForgetLiveId(old_id);
    if (auto it = unknown_entry_fields_.find(old_id); it != unknown_entry_fields_.end()) {
      auto& dst = unknown_entry_fields_[new_id];
      for (const auto [k, v] : it->second) if (!dst.Find(k)) dst.Set(k, v.Clone());
      unknown_entry_fields_.erase(it);
    }
  }
  for (const auto [k, v] : parsed->unknown_doc_fields) unknown_doc_fields_.Set(k, v.Clone());
  std::set<std::string> tombstoned_ids, accepted_ids;
  for (const auto& t : plan.merged_tombstones) {
    tombstoned_ids.insert(t.id); unknown_entry_fields_.erase(t.id);
  }
  tracker_.ReplaceTombstones(plan.merged_tombstones, now_ms);
  for (const auto& [id, ts] : plan.accepted_remote_timestamps) {
    if (failed_ids.count(id)) continue;
    accepted_ids.insert(id); tracker_.RecordAcceptedRemoteLive(id, ts);
    if (auto it = parsed->unknown_entry_fields.find(id); it != parsed->unknown_entry_fields.end()) {
      auto& dst = unknown_entry_fields_[id];
      for (const auto [k, v] : it->second) dst.Set(k, v.Clone());
    }
  }
  for (const auto& [id, extra] : parsed->unknown_entry_fields)
    if (!tombstoned_ids.count(id) && !accepted_ids.count(id) && !failed_ids.count(id) &&
        IsUnderSyncableRoot(find_live(id))) {
      auto& dst = unknown_entry_fields_[id];
      for (const auto [k, v] : extra) if (!dst.Find(k)) dst.Set(k, v.Clone());
    }
  tracker_.MarkAppliedRemote();
  PersistState();
  const bool need_followup_push =
      deduped || plan.resync_needed || (was_awaiting_initial_pull && !local_snapshots.empty());
  if (need_followup_push && on_structural_changed_) on_structural_changed_.Run();
  return true;
}

void ZanSyncBookmarksAdapter::RestoreTombstones(std::vector<BookmarkTombstone> tombs, int64_t now_ms) {
  tracker_.ReplaceTombstones(std::move(tombs), now_ms); PersistState();
}
void ZanSyncBookmarksAdapter::BookmarkModelLoaded(bool) { MaybeReplayPendingDoc(CurrentEpochMs()); }
void ZanSyncBookmarksAdapter::BookmarkModelBeingDeleted() { Shutdown(); }
void ZanSyncBookmarksAdapter::BookmarkNodeMoved(const BookmarkNode* old_p, size_t,
                                                const BookmarkNode* new_p, size_t new_i) {
  if (applying_remote_) return;
  const bool was_s = IsSyncableParentOrDescendant(old_p), now_s = IsSyncableParentOrDescendant(new_p);
  if (!was_s && !now_s) return;
  const int64_t now_ms = CurrentEpochMs();
  if (new_p && new_i < new_p->children().size()) {
    const auto* m = new_p->children()[new_i].get();
    if (now_s && !was_s) {
      // Entering the syncable roots is an add: the subtree may carry copied IDs.
      ClearCollidingSyncIdMetaInSubtree(m, now_ms, 0);
    } else if (now_s) {
      if (IsSyncableNode(m)) tracker_.RecordLiveMutation(NodeSyncId(m), now_ms);
    } else {
      const auto live = IndexLiveBySyncId();
      RecordSubtreeRemoval(m, now_ms, 0, &live);
    }
  }
  FinishLocalMutation();
}
void ZanSyncBookmarksAdapter::BookmarkNodeAdded(const BookmarkNode* p, size_t i, bool) {
  if (applying_remote_ || !IsSyncableParentOrDescendant(p)) return;
  if (i < p->children().size()) {
    ClearCollidingSyncIdMetaInSubtree(p->children()[i].get(), CurrentEpochMs(), 0);
  }
  FinishLocalMutation();
}
void ZanSyncBookmarksAdapter::BookmarkNodeRemoved(const BookmarkNode* p, size_t, const BookmarkNode* n,
                                                  const std::set<GURL>&, const base::Location&) {
  if (applying_remote_ || !n || !IsSyncableParentOrDescendant(p)) return;
  const auto live = IndexLiveBySyncId();
  RecordSubtreeRemoval(n, CurrentEpochMs(), 0, &live); FinishLocalMutation();
}
void ZanSyncBookmarksAdapter::BookmarkNodeChanged(const BookmarkNode* n) {
  if (applying_remote_ || !IsUnderSyncableRoot(n) || !IsSyncableNode(n)) return;
  tracker_.RecordLiveMutation(NodeSyncId(n), CurrentEpochMs()); FinishLocalMutation();
}
void ZanSyncBookmarksAdapter::BookmarkNodeFaviconChanged(const BookmarkNode*) {}
void ZanSyncBookmarksAdapter::BookmarkNodeChildrenReordered(const BookmarkNode* n) {
  if (applying_remote_ || !IsSyncableParentOrDescendant(n)) return;
  const int64_t now_ms = CurrentEpochMs();
  for (const auto& c : n->children())
    if (IsSyncableNode(c.get())) tracker_.RecordLiveMutation(NodeSyncId(c.get()), now_ms);
  FinishLocalMutation();
}
void ZanSyncBookmarksAdapter::OnWillRemoveAllUserBookmarks(const base::Location&) {
  if (applying_remote_ || !model_ || !model_->loaded()) return;
  const int64_t now_ms = CurrentEpochMs();
  // Every user node is still attached here, so nothing may be spared as "still live".
  for (const BookmarkNode* r : SyncableRoots())
    if (r) for (const auto& c : r->children()) RecordSubtreeRemoval(c.get(), now_ms, 0, nullptr);
  PersistState();
}
void ZanSyncBookmarksAdapter::BookmarkAllUserNodesRemoved(const std::set<GURL>&, const base::Location&) {
  if (!applying_remote_ && on_structural_changed_) on_structural_changed_.Run();
}
std::vector<LocalBookmarkNodeSnapshot> ZanSyncBookmarksAdapter::CollectLocalSnapshots() const {
  std::vector<LocalBookmarkNodeSnapshot> out;
  if (!model_ || !model_->loaded()) return out;
  static constexpr std::array<std::string_view, 3> kIds = {
      kBookmarkRootBarId, kBookmarkRootOtherId, kBookmarkRootMobileId};
  const auto roots = SyncableRoots();
  for (size_t i = 0; i < 3; ++i) CollectSubtreeSnapshots(roots[i], std::string(kIds[i]), tracker_, 0, &out);
  return out;
}
const BookmarkNode* ZanSyncBookmarksAdapter::ResolveParentNode(const std::string& pid) const {
  if (!model_) return nullptr;
  if (const auto k = BookmarkRootKindFromId(pid))
    return SyncableRoots()[*k == BookmarkRootKind::kBookmarkBar ? 0 : (*k == BookmarkRootKind::kOther ? 1 : 2)];
  if (const auto* f = FindNodeBySyncId(pid); f && f->is_folder() && IsUnderSyncableRoot(f)) return f;
  return model_->other_node();
}
const BookmarkNode* ZanSyncBookmarksAdapter::FindNodeBySyncId(const std::string& sid) const {
  if (!model_ || !IsValidBookmarkEntryId(sid)) return nullptr;
  const std::string norm = NormalizeBookmarkId(sid);
  if (const base::Uuid u = base::Uuid::ParseCaseInsensitive(norm); u.is_valid() && !IsChromiumReservedUuid(u))
    if (const auto* n = model_->GetNodeByUuid(u, BookmarkModel::NodeTypeForUuidLookup::kLocalOrSyncableNodes);
        IsUnderSyncableRoot(n) && NodeSyncId(n) == norm) return n;
  for (const BookmarkNode* r : SyncableRoots())
    if (const auto* hit = FindNodeByMetaSyncIdRecursive(r, norm, 0); IsUnderSyncableRoot(hit)) return hit;
  return nullptr;
}
void ZanSyncBookmarksAdapter::EvacuateUnsyncedChildrenBeforeRemove(const BookmarkNode* f) {
  if (!model_ || !f || !f->is_folder() || f->children().empty()) return;
  const BookmarkNode* fb = (f->parent() && IsSyncableParentOrDescendant(f->parent()))
                               ? f->parent() : model_->other_node();
  if (!fb || fb == f || fb->HasAncestor(f)) fb = model_->other_node();
  if (!fb || fb == f || fb->HasAncestor(f)) return;
  while (!f->children().empty() && f->children().front())
    model_->Move(f->children().front().get(), fb, fb->children().size());
}
void ZanSyncBookmarksAdapter::ClearCollidingSyncIdMetaInSubtree(const BookmarkNode* cur,
                                                                int64_t now_ms,
                                                                int d) {
  if (!model_ || !cur || d > kMaxBookmarkTreeDepth) return;
  if (IsSyncableNode(cur)) {
    std::string cid;
    if (cur->GetMetaInfo(kSyncIdMetaInfoKey, &cid) && IsValidBookmarkEntryId(cid)) {
      const std::string norm = NormalizeBookmarkId(cid);
      bool collides = false;
      for (const BookmarkNode* r : SyncableRoots()) {
        if (HasOtherNodeWithSyncIdRecursive(r, cur, norm, 0)) {
          collides = true;
          break;
        }
      }
      if (collides) {
        base::AutoReset<bool> guard(&applying_remote_, true);
        model_->DeleteNodeMetaInfo(cur, kSyncIdMetaInfoKey);
      }
    }
    tracker_.RecordLiveMutation(NodeSyncId(cur), now_ms);
  }
  if (cur->is_folder()) {
    for (const auto& cp : cur->children()) {
      ClearCollidingSyncIdMetaInSubtree(cp.get(), now_ms, d + 1);
    }
  }
}
void ZanSyncBookmarksAdapter::RecordSubtreeRemoval(
    const BookmarkNode* n, int64_t now_ms, int d,
    const std::unordered_map<std::string, const BookmarkNode*>* live_by_sync_id) {
  if (!n || d > kMaxBookmarkTreeDepth) return;
  if (n->is_folder())
    for (const auto& c : n->children()) RecordSubtreeRemoval(c.get(), now_ms, d + 1, live_by_sync_id);
  if (IsSyncableNode(n)) {
    const std::string id = NodeSyncId(n);
    // A surviving node that still owns this ID must not be deleted on other devices.
    if (live_by_sync_id && live_by_sync_id->contains(id)) return;
    unknown_entry_fields_.erase(id); tracker_.RecordRemoval(id, now_ms);
  }
}
std::unordered_map<std::string, const BookmarkNode*> ZanSyncBookmarksAdapter::IndexLiveBySyncId() const {
  std::unordered_map<std::string, const BookmarkNode*> out;
  for (const BookmarkNode* r : SyncableRoots()) IndexSubtreeBySyncId(r, 0, &out);
  return out;
}

}  // namespace zan
