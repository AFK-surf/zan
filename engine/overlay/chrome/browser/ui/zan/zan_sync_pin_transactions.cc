#include "chrome/browser/ui/zan/zan_sync_pin_transactions.h"

#include <array>
#include <deque>
#include <iterator>
#include <utility>

#include "base/logging.h"
#include "base/no_destructor.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/uuid.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/tabs/tab_enums.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "chrome/browser/ui/zan/zan_profile_gate.h"
#include "chrome/browser/ui/zan/zan_tab_meta.h"
#include "chrome/browser/ui/zan/zan_window_group.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/web_contents.h"

namespace zan {
namespace {

std::map<std::string, std::deque<std::string>>& TombstoneReplacementOrder() {
  static base::NoDestructor<std::map<std::string, std::deque<std::string>>> ord;
  return *ord;
}

std::map<std::string, uint64_t>& ProfileReadEpochs() {
  static base::NoDestructor<std::map<std::string, uint64_t>> epochs;
  return *epochs;
}

std::map<std::string, uint64_t>& ProfileReservedEpochs() {
  static base::NoDestructor<std::map<std::string, uint64_t>> epochs;
  return *epochs;
}

void NoteReservedProfileReadEpoch(const std::string& profile_id,
                                  uint64_t epoch) {
  if (profile_id.empty() || epoch == 0) {
    return;
  }
  uint64_t& cur = ProfileReservedEpochs()[profile_id];
  if (epoch > cur) {
    cur = epoch;
  }
}

std::map<PinKey, base::DictValue>& PinSnapshots() {
  static base::NoDestructor<std::map<PinKey, base::DictValue>> snaps;
  return *snaps;
}

std::map<std::string, std::deque<std::string>>& PinSnapshotOrder() {
  static base::NoDestructor<std::map<std::string, std::deque<std::string>>> ord;
  return *ord;
}

std::map<PinKey, PinTombstoneStamp>& PinUndoReceipts() {
  static base::NoDestructor<std::map<PinKey, PinTombstoneStamp>> receipts;
  return *receipts;
}

std::map<std::string, std::deque<std::string>>& PinUndoReceiptOrder() {
  static base::NoDestructor<std::map<std::string, std::deque<std::string>>> ord;
  return *ord;
}

PinRemoveUndoTracker& GlobalPinRemoveUndoTracker() {
  static base::NoDestructor<PinRemoveUndoTracker> tracker;
  return *tracker;
}

BgReadCoalescer& GlobalBgReadCoalescer() {
  static base::NoDestructor<BgReadCoalescer> coalescer;
  return *coalescer;
}

struct ReceiptVerifyEntry {
  uint64_t min_epoch = 0;
  PinTombstoneStamp stamp;
  uint64_t target_move_seq = 0;
  std::vector<PinHolderState> holders;
  bool retried = false;
};

std::map<PinKey, ReceiptVerifyEntry>& ReceiptVerifyMinEpochs() {
  static base::NoDestructor<std::map<PinKey, ReceiptVerifyEntry>> epochs;
  return *epochs;
}

bool HasPendingReceiptVerify(const std::string& profile_id) {
  for (const auto& [k, ep] : ReceiptVerifyMinEpochs()) {
    if (k.first == profile_id) {
      return true;
    }
  }
  return false;
}

std::map<std::string, int>& ActiveProfileSpaceMigrations() {
  static base::NoDestructor<std::map<std::string, int>> active;
  return *active;
}

PinLocation PinLocationFromDict(const base::DictValue& dict) {
  const std::string* sp = dict.FindString("spaceId");
  const std::string* fld = dict.FindString("folderId");
  return {sp ? *sp : std::string(), fld ? *fld : std::string()};
}

bool IsTabAsleepForPin(content::WebContents* wc) {
  return wc && (IsTabDiscarded(wc) ||
                (wc->GetController().NeedsReload() && !wc->IsCrashed()));
}

base::DictValue MakeLocationPatch(const std::string& pin_id,
                                  const PinLocation& target) {
  constexpr PinLocationPatchSpec spec = PinLocationPatchContract();
  static_assert(spec.array_payload);
  base::DictValue item;
  item.Set("id", pin_id);
  item.Set("spaceId", target.space_id);
  item.Set("folderId", target.folder_id);
  base::ListValue items;
  items.Append(std::move(item));
  base::DictValue op;
  op.Set(spec.op_key, std::move(items));
  op.Set("requireLiveSpace", spec.require_live_space);
  base::DictValue ops;
  ops.Set("pinnedTabs", std::move(op));
  base::DictValue patch;
  patch.Set("__ops", std::move(ops));
  return patch;
}

base::DictValue MakeRemovePatch(const std::string& pin_id) {
  base::ListValue ids;
  ids.Append(pin_id);
  base::DictValue op;
  op.Set("remove", std::move(ids));
  base::DictValue ops;
  ops.Set("pinnedTabs", std::move(op));
  base::DictValue patch;
  patch.Set("__ops", std::move(ops));
  return patch;
}

}  // namespace

PinWaiterRef::PinWaiterRef() = default;
PinWaiterRef::PinWaiterRef(base::WeakPtr<ZanInvarSidebar> sidebar,
                           int tab_id,
                           uint64_t bind_gen,
                           std::string persist_space,
                           std::string folder_id,
                           uint64_t loc_edit_gen)
    : sidebar(std::move(sidebar)),
      tab_id(tab_id),
      bind_gen(bind_gen),
      persist_space(std::move(persist_space)),
      folder_id(std::move(folder_id)),
      loc_edit_gen(loc_edit_gen) {}
PinWaiterRef::PinWaiterRef(const PinWaiterRef&) = default;
PinWaiterRef& PinWaiterRef::operator=(const PinWaiterRef&) = default;
PinWaiterRef::PinWaiterRef(PinWaiterRef&&) noexcept = default;
PinWaiterRef& PinWaiterRef::operator=(PinWaiterRef&&) noexcept = default;
PinWaiterRef::~PinWaiterRef() = default;

PinReplacement::PinReplacement() = default;
PinReplacement::PinReplacement(std::string new_id,
                               std::string url,
                               std::string persist_space,
                               std::string folder_id)
    : new_id(std::move(new_id)),
      url(std::move(url)),
      persist_space(std::move(persist_space)),
      folder_id(std::move(folder_id)) {}
PinReplacement::PinReplacement(const PinReplacement&) = default;
PinReplacement& PinReplacement::operator=(const PinReplacement&) = default;
PinReplacement::PinReplacement(PinReplacement&&) noexcept = default;
PinReplacement& PinReplacement::operator=(PinReplacement&&) noexcept = default;
PinReplacement::~PinReplacement() = default;

MadePinEntry::MadePinEntry() = default;
MadePinEntry::MadePinEntry(std::string pin_id,
                           std::string url,
                           std::string title,
                           uint64_t gen,
                           int tab_id,
                           uint64_t user_pin_intent_gen,
                           uint64_t bind_gen,
                           uint64_t loc_edit_gen)
    : pin_id(std::move(pin_id)),
      url(std::move(url)),
      title(std::move(title)),
      gen(gen),
      tab_id(tab_id),
      user_pin_intent_gen(user_pin_intent_gen),
      bind_gen(bind_gen),
      loc_edit_gen(loc_edit_gen) {}
MadePinEntry::MadePinEntry(const MadePinEntry&) = default;
MadePinEntry& MadePinEntry::operator=(const MadePinEntry&) = default;
MadePinEntry::MadePinEntry(MadePinEntry&&) noexcept = default;
MadePinEntry& MadePinEntry::operator=(MadePinEntry&&) noexcept = default;
MadePinEntry::~MadePinEntry() = default;

ParsedCreateBatchApplied::ParsedCreateBatchApplied() = default;
ParsedCreateBatchApplied::ParsedCreateBatchApplied(
    const ParsedCreateBatchApplied&) = default;
ParsedCreateBatchApplied& ParsedCreateBatchApplied::operator=(
    const ParsedCreateBatchApplied&) = default;
ParsedCreateBatchApplied::ParsedCreateBatchApplied(
    ParsedCreateBatchApplied&&) noexcept = default;
ParsedCreateBatchApplied& ParsedCreateBatchApplied::operator=(
    ParsedCreateBatchApplied&&) noexcept = default;
ParsedCreateBatchApplied::~ParsedCreateBatchApplied() = default;

std::map<PinKey, PinTxnState>& ProfilePinTxns() {
  static base::NoDestructor<std::map<PinKey, PinTxnState>> txns;
  return *txns;
}

std::map<PinKey, std::map<uint64_t, PinWaiterRef>>& ProfilePinWaiters() {
  static base::NoDestructor<std::map<PinKey, std::map<uint64_t, PinWaiterRef>>>
      waiters;
  return *waiters;
}

std::map<PinKey, std::vector<PinReplacement>>& TombstoneReplacements() {
  static base::NoDestructor<std::map<PinKey, std::vector<PinReplacement>>> reps;
  return *reps;
}

std::set<PinKey>& RevocableCancelCreates() {
  static base::NoDestructor<std::set<PinKey>> cancels;
  return *cancels;
}

std::map<std::string, uint64_t>& UnboundCreateBarrierEpoch() {
  static base::NoDestructor<std::map<std::string, uint64_t>> epochs;
  return *epochs;
}

bool HasBusyPinTxnInProfile(const std::string& profile_id) {
  for (const auto& [key, txn] : ProfilePinTxns()) {
    if (key.first == profile_id && txn.IsBusy()) {
      return true;
    }
  }
  return false;
}

bool IsPinTxnBusy(const std::string& profile_id, const std::string& pin_id) {
  const auto it = ProfilePinTxns().find({profile_id, pin_id});
  return it != ProfilePinTxns().end() && it->second.IsBusy();
}

std::vector<PinWaiterRef> TakePinWaiters(const PinKey& key,
                                         uint64_t exclude_bind_gen) {
  std::vector<PinWaiterRef> out;
  auto it = ProfilePinWaiters().find(key);
  if (it == ProfilePinWaiters().end()) {
    return out;
  }
  for (auto& [bgen, ref] : it->second) {
    if (bgen != exclude_bind_gen) {
      out.push_back(std::move(ref));
    }
  }
  ProfilePinWaiters().erase(it);
  return out;
}

void RegisterPinWaiterEntry(PinTxnState& txn,
                            const std::string& profile_id,
                            const std::string& pin_id,
                            uint64_t create_gen,
                            PinWaiterRef waiter) {
  if (!txn.IsBusy() || create_gen == 0 || waiter.bind_gen == 0) {
    return;
  }
  const uint64_t bind_gen = waiter.bind_gen;
  txn.BeginCreate(create_gen, bind_gen, waiter.loc_edit_gen, true);
  if (txn.queued_waiter_bind_gens.contains(bind_gen)) {
    ProfilePinWaiters()[{profile_id, pin_id}].try_emplace(bind_gen,
                                                          std::move(waiter));
  }
}

bool FinishDeferredCreateRemoveTxnState(
    const std::string& profile_id,
    const std::string& pin_id,
    std::vector<PinWaiterRef>* out_waiters) {
  if (out_waiters) {
    out_waiters->clear();
  }
  auto tit = ProfilePinTxns().find({profile_id, pin_id});
  if (tit == ProfilePinTxns().end()) {
    return false;
  }
  const bool had_waiters = tit->second.OnDeferredRemoveFinished();
  if (!tit->second.IsBusy()) {
    std::vector<PinWaiterRef> waiters = TakePinWaiters({profile_id, pin_id}, 0);
    if (out_waiters) {
      *out_waiters = std::move(waiters);
    }
    if (tit->second.queued_waiter_bind_gens.empty()) {
      ProfilePinTxns().erase(tit);
    }
  }
  return had_waiters;
}

CancelPinTxnResult CancelPinTxnBindingState(const std::string& profile_id,
                                            const std::string& pin_id,
                                            uint64_t bind_gen,
                                            bool save_undo_snapshot) {
  if (bind_gen == 0) {
    return CancelPinTxnResult::kNone;
  }
  bool was_waiter = false;
  if (auto wit = ProfilePinWaiters().find({profile_id, pin_id});
      wit != ProfilePinWaiters().end()) {
    was_waiter = wit->second.erase(bind_gen) > 0;
    if (wit->second.empty()) {
      ProfilePinWaiters().erase(wit);
    }
  }
  auto tit = ProfilePinTxns().find({profile_id, pin_id});
  if (tit == ProfilePinTxns().end()) {
    return CancelPinTxnResult::kNone;
  }
  if (tit->second.queued_waiter_bind_gens.contains(bind_gen)) {
    was_waiter = true;
  }
  if (tit->second.CancelBinding(bind_gen)) {
    if (save_undo_snapshot && !profile_id.empty()) {
      RevocableCancelCreates().insert({profile_id, pin_id});
    }
    return CancelPinTxnResult::kCancelledCreator;
  }
  if (was_waiter && tit->second.IsBusy()) {
    return CancelPinTxnResult::kCancelledBusyWaiter;
  }
  return CancelPinTxnResult::kNone;
}

std::string DeterministicPinId(std::string_view persist_space,
                               std::string_view folder_id,
                               std::string_view url) {
  std::string key;
  key.reserve(persist_space.size() + folder_id.size() + url.size() + 2);
  key.append(persist_space);
  key.push_back(' ');
  if (!folder_id.empty()) {
    key.append(folder_id);
    key.push_back(' ');
  }
  key.append(url);
  uint64_t h = 14695981039346656037ULL;
  for (unsigned char c : key) {
    h ^= static_cast<uint64_t>(c);
    h *= 1099511628211ULL;
  }
  std::array<uint8_t, 8> bytes{};
  for (size_t i = 0; i < bytes.size(); ++i) {
    bytes[i] = static_cast<uint8_t>((h >> ((7u - i) * 8u)) & 0xFFu);
  }
  return "pin-fav-" + base::ToLowerASCII(base::HexEncode(bytes));
}

bool DoesDiskPinMatchReplacement(const base::DictValue& disk_pin,
                                 std::string_view target_url,
                                 std::string_view target_space,
                                 std::string_view target_folder) {
  const std::string* u = disk_pin.FindString("url");
  const std::string* s = disk_pin.FindString("spaceId");
  const std::string* f = disk_pin.FindString("folderId");
  const std::string_view folder =
      f ? std::string_view(*f) : std::string_view();
  return u && *u == target_url && s && *s == target_space &&
         folder == target_folder;
}

std::string ResolveOrMintReplacementPinId(
    const std::string& profile_id,
    const std::string& old_pin_id,
    const std::string& url,
    const std::string& persist_space,
    const std::string& folder_id,
    base::FunctionRef<bool(const std::string&)> is_live_or_busy,
    base::FunctionRef<bool(const std::string&)> is_locally_occupied) {
  const PinKey key{profile_id, old_pin_id};
  auto [it, inserted] = TombstoneReplacements().try_emplace(key);
  if (inserted) {
    for (const std::string& evicted : RecordBoundedPinSnapshot(
             TombstoneReplacementOrder()[profile_id], old_pin_id)) {
      TombstoneReplacements().erase({profile_id, evicted});
    }
  } else {
    auto& ord = TombstoneReplacementOrder()[profile_id];
    std::erase(ord, old_pin_id);
    ord.push_back(old_pin_id);
  }
  return ResolveOrMintReplacementInBucket(
      it->second, url, persist_space, folder_id, is_live_or_busy,
      is_locally_occupied,
      []() { return base::Uuid::GenerateRandomV4().AsLowercaseString(); });
}

ParsedCreateBatchApplied ParseCreateBatchApplied(
    bool ok,
    const base::DictValue& applied) {
  ParsedCreateBatchApplied parsed;
  if (!ok) {
    return parsed;
  }
  auto collect_ids = [&](const char* key, std::set<std::string>* out) {
    if (const base::ListValue* list = applied.FindList(key)) {
      for (const base::Value& v : *list) {
        if (const std::string* s = v.GetIfString()) {
          out->insert(*s);
        }
      }
    }
  };
  collect_ids("__inserted_pinnedTabs", &parsed.inserted_ids);
  collect_ids("__skipped_pinnedTabs", &parsed.skipped_ids);
  collect_ids("__tombstoned_pinnedTabs", &parsed.tombstoned_ids);
  return parsed;
}

const base::DictValue* FindPinDictInAppliedList(const base::DictValue& applied,
                                                const char* key,
                                                const std::string& id) {
  const base::ListValue* list = applied.FindList(key);
  if (!list) {
    return nullptr;
  }
  for (const base::Value& v : *list) {
    const base::DictValue* d = v.GetIfDict();
    const std::string* cur = d ? d->FindString("id") : nullptr;
    if (cur && *cur == id) {
      return d;
    }
  }
  return nullptr;
}

bool DoesDiskPinMatchInitialCreate(const base::DictValue* disk_pin,
                                   std::string_view expected_url,
                                   std::string_view expected_title) {
  const std::string* disk_url =
      disk_pin ? disk_pin->FindString("url") : nullptr;
  const std::string* disk_title =
      disk_pin ? disk_pin->FindString("title") : nullptr;
  return disk_url && *disk_url == expected_url &&
         ((expected_title.empty() && (!disk_title || disk_title->empty())) ||
          (!expected_title.empty() && disk_title &&
           *disk_title == expected_title));
}

AutoTitleWriteOutcome ApplyAutoTitleWriteResult(
    PinTitleTracker& tracker,
    uint64_t gen,
    bool ok,
    uint64_t ver,
    uint64_t cached_store_ver,
    const std::string& pin_id,
    std::string expected_url,
    std::string title,
    const base::DictValue& applied,
    base::DictValue* cached_pin) {
  AutoTitleWriteOutcome out;
  const base::DictValue* disk_pin =
      ok ? FindPinDictInAppliedList(applied, "pinnedTabs", pin_id) : nullptr;
  const std::string* disk_url =
      disk_pin ? disk_pin->FindString("url") : nullptr;
  const std::string* disk_title =
      disk_pin ? disk_pin->FindString("title") : nullptr;
  const bool url_changed = !disk_url || *disk_url != expected_url;
  const bool title_landed = ok && !url_changed && disk_title &&
                            *disk_title == title;
  const std::string* cached_url =
      cached_pin ? cached_pin->FindString("url") : nullptr;
  const bool same_url_now = cached_url && *cached_url == expected_url;
  const uint64_t fail_ver = ver > 0 ? ver : cached_store_ver;
  const PinTitleWriteFinish res = tracker.FinishTitleWrite(
      gen, ok, title_landed, same_url_now, title, fail_ver);
  out.adopt_title_in_cache = res.adopt_title_in_cache;
  out.reconcile_from_disk = res.reconcile_from_disk;
  if (res.adopt_title_in_cache && cached_pin) {
    cached_pin->Set("title", tracker.confirmed_title);
  } else if (res.reconcile_from_disk && cached_pin && disk_pin) {
    if (disk_url) {
      cached_pin->Set("url", *disk_url);
    }
    if (disk_title) {
      cached_pin->Set("title", *disk_title);
    } else {
      cached_pin->Remove("title");
    }
    if (url_changed) {
      out.erase_title_state_and_resync = true;
    }
    out.schedule_snapshot = true;
  }
  return out;
}

bool ShouldClearPinFolderAfterRead(
    const std::string& pin_folder,
    const std::string& pin_space,
    const std::map<std::string, std::string>& folder_spaces,
    const base::DictValue* disk_pin) {
  if (pin_folder.empty()) {
    return false;
  }
  auto f_it = folder_spaces.find(pin_folder);
  if (f_it != folder_spaces.end() &&
      (f_it->second.empty() || pin_space.empty() ||
       f_it->second == pin_space)) {
    return false;
  }
  const std::string* disk_fld =
      disk_pin ? disk_pin->FindString("folderId") : nullptr;
  return !disk_pin || !disk_fld || *disk_fld != pin_folder;
}

void ClearGlobalPinTxnStateForProfile(const std::string& profile_id) {
  auto erase_pid = [&](auto& m) {
    for (auto it = m.begin(); it != m.end();) {
      it = (it->first.first == profile_id) ? m.erase(it) : std::next(it);
    }
  };
  erase_pid(ProfilePinTxns());
  erase_pid(ProfilePinWaiters());
  UnboundCreateBarrierEpoch().erase(profile_id);
  erase_pid(TombstoneReplacements());
  TombstoneReplacementOrder().erase(profile_id);
  for (auto it = RevocableCancelCreates().begin();
       it != RevocableCancelCreates().end();) {
    it = (it->first == profile_id) ? RevocableCancelCreates().erase(it)
                                   : std::next(it);
  }
  auto ep_of = [&](const auto& m) -> uint64_t {
    auto it = m.find(profile_id);
    return it != m.end() ? it->second : 0;
  };
  const uint64_t r_ep = ep_of(ProfileReadEpochs());
  const uint64_t v_ep = ep_of(ProfileReservedEpochs());
  const uint64_t clear_ep = r_ep > v_ep ? r_ep : v_ep;
  if (clear_ep > 0) {
    ProfileReadEpochs()[profile_id] = clear_ep;
    NoteReservedProfileReadEpoch(profile_id, clear_ep);
  }
  GlobalPinReconciler().ClearProfile(
      profile_id,
      clear_ep > 0 ? std::optional<uint64_t>(clear_ep) : std::nullopt);
  std::erase_if(ReconcilerRetiredPinIds(),
                [&](const PinKey& k) { return k.first == profile_id; });
  erase_pid(PinSnapshots());
  PinSnapshotOrder().erase(profile_id);
  erase_pid(PinUndoReceipts());
  PinUndoReceiptOrder().erase(profile_id);
  GlobalPinRemoveUndoTracker().ClearProfile(profile_id);
  GlobalBgReadCoalescer().ClearRequired(profile_id);
  erase_pid(ReceiptVerifyMinEpochs());
}

void ErasePinTxnTombstoneAndCancel(const std::string& profile_id,
                                   const std::string& pin_id) {
  TombstoneReplacements().erase({profile_id, pin_id});
  if (auto oit = TombstoneReplacementOrder().find(profile_id);
      oit != TombstoneReplacementOrder().end()) {
    std::erase(oit->second, pin_id);
  }
  RevocableCancelCreates().erase({profile_id, pin_id});
}

namespace {

void EraseCachedPinById(base::ListValue& pins, const std::string& pin_id) {
  pins.EraseIf([&](const base::Value& item) {
    const base::DictValue* dict = item.GetIfDict();
    const std::string* id = dict ? dict->FindString("id") : nullptr;
    return id && *id == pin_id;
  });
}

}  // namespace

struct PinTxnHelpers {
  static void SaveWaiterSessionTab(const PinWaiterRef& w,
                                   const std::string& profile_id) {
    BrowserWindowInterface* wb =
        w.sidebar ? w.sidebar->GetActiveBrowser() : nullptr;
    if (!wb || w.sidebar->GetActiveProfileId() != profile_id) return;
    if (auto widx =
            w.sidebar->FindTabIndexById(wb->GetTabStripModel(), w.tab_id)) {
      w.sidebar->SaveSessionTab(
          wb->GetTabStripModel()->GetWebContentsAt(*widx));
    }
  }

  static bool HasPendingReplacementVer(const std::string& profile_id,
                                       const std::string& cand,
                                       uint64_t cached_store_ver) {
    for (const auto& [key, reps] : TombstoneReplacements()) {
      if (key.first != profile_id) {
        continue;
      }
      for (const PinReplacement& rep : reps) {
        if (rep.new_id == cand && rep.confirmed_ver > cached_store_ver) {
          return true;
        }
      }
    }
    return false;
  }

  static void RecordConfirmedReplacementVer(const std::string& profile_id,
                                            const std::string& pin_id,
                                            const base::DictValue& disk_pin,
                                            uint64_t ver) {
    if (ver == 0) return;
    for (auto& [key, reps] : TombstoneReplacements()) {
      if (key.first != profile_id) {
        continue;
      }
      for (PinReplacement& rep : reps) {
        if (rep.new_id == pin_id &&
            DoesDiskPinMatchReplacement(disk_pin, rep.url, rep.persist_space,
                                        rep.folder_id) &&
            ver > rep.confirmed_ver) {
          rep.confirmed_ver = ver;
        }
      }
    }
  }

  static bool IsReplacementPinActive(const ZanInvarSidebar& self,
                                     const std::string& profile_id,
                                     const std::string& cand,
                                     std::string_view target_url,
                                     std::string_view target_space,
                                     std::string_view target_folder) {
    const auto st = ZanInvarSidebar::QueryPinGlobalStatus(profile_id, cand);
    if (st.pending_removed || st.retired) {
      return false;
    }
    if (const base::DictValue* p =
            self.cached_favorites_profile_id_ == profile_id ? self.FindPin(cand)
                                                            : nullptr) {
      return DoesDiskPinMatchReplacement(*p, target_url, target_space,
                                         target_folder);
    }
    return IsPinTxnBusy(profile_id, cand) ||
           HasPendingReplacementVer(profile_id, cand,
                                    self.cached_profile_snapshot_ver_);
  }

  static std::string ResolveOrMintReplacement(
      const ZanInvarSidebar& self,
      const std::string& pid,
      const std::string& old_id,
      const std::string& url,
      const std::string& persist_space,
      const std::string& folder_id,
      base::FunctionRef<bool(const std::string&)> is_locally_occupied) {
    return ResolveOrMintReplacementPinId(
        pid, old_id, url, persist_space, folder_id,
        [&](const std::string& cand) {
          return IsReplacementPinActive(self, pid, cand, url, persist_space,
                                        folder_id);
        },
        is_locally_occupied);
  }

  static std::pair<BrowserWindowInterface*, content::WebContents*>
  FindSurvivingTabBrowserAndContents(ZanInvarSidebar* sb,
                                     const std::string& profile_id,
                                     int tab_id) {
    if (!sb || profile_id.empty() || tab_id <= 0) {
      return {nullptr, nullptr};
    }
    std::vector<BrowserWindowInterface*> browsers;
    auto add_b = [&](BrowserWindowInterface* b) {
      if (!b) {
        return;
      }
      for (BrowserWindowInterface* ex : browsers) {
        if (ex == b) {
          return;
        }
      }
      browsers.push_back(b);
    };
    add_b(sb->GetActiveBrowser());
    add_b(sb->browser_);
    if (auto* mgr =
            sb->browser_ ? ZanWindowGroupManager::GetInstance() : nullptr) {
      if (ZanWindowGroup* group = mgr->GetGroupForHost(sb->browser_)) {
        for (const auto& [prof, member] : group->GetSurvivingMembers()) {
          add_b(member);
        }
      }
    }
    for (BrowserWindowInterface* b : browsers) {
      if (ZanInvarSidebar::ProfileIdForProfile(b->GetProfile()) != profile_id) {
        continue;
      }
      TabStripModel* model = b->GetTabStripModel();
      auto idx = model ? sb->FindTabIndexById(model, tab_id) : std::nullopt;
      if (!idx) {
        continue;
      }
      return {b, model->GetWebContentsAt(*idx)};
    }
    return {nullptr, nullptr};
  }

  static base::WeakPtr<ZanInvarSidebar> FindLiveSidebarWeakById(
      const std::vector<base::WeakPtr<ZanInvarSidebar>>& live,
      uintptr_t sidebar_id) {
    for (const auto& sb : live) {
      if (sb && reinterpret_cast<uintptr_t>(sb.get()) == sidebar_id) {
        return sb;
      }
    }
    return nullptr;
  }

  static void LatchFailedCreateForHolders(
      const std::string& pid,
      const std::string& id,
      uint64_t failed_move_seq,
      const std::vector<PinHolderState>& holders) {
    auto live = ZanInvarSidebar::CollectLiveSidebars();
    for (const PinHolderState& h : holders) {
      base::WeakPtr<ZanInvarSidebar> sb =
          FindLiveSidebarWeakById(live, h.sidebar_id);
      ZanInvarSidebar::TabPlacement* pl =
          sb ? sb->FindTabPlacement(pid, h.tab_id) : nullptr;
      if (pl && pl->bind_gen == h.bind_gen && pl->pin_id == id &&
          pl->loc_edit_gen == failed_move_seq) {
        pl->pin_synced = false;
        pl->failed_create_pin_id = id;
        pl->failed_create_store_ver = sb->cached_store_ver_;
        pl->failed_create_loc_edit_gen = failed_move_seq;
      }
    }
  }

  static void SaveHolderSessionTab(ZanInvarSidebar* sb,
                                   const std::string& profile_id,
                                   int tab_id) {
    if (!sb || profile_id.empty() || tab_id <= 0) {
      return;
    }
    const ZanInvarSidebar::TabPlacement* pl =
        sb->FindTabPlacement(profile_id, tab_id);
    if (!pl) {
      return;
    }
    const auto [browser, wc] =
        FindSurvivingTabBrowserAndContents(sb, profile_id, tab_id);
    if (browser && wc &&
        browser->GetProfile() == wc->GetBrowserContext() &&
        browser->GetProfile()->IsRegularProfile()) {
      ZanInvarSidebar::SaveTabPlacementFor(browser, wc, *pl);
    }
  }

  static bool IsPinOccupiedInSidebar(const ZanInvarSidebar& sb,
                                     const std::string& pid,
                                     int exclude_tab_id,
                                     const std::string& cand) {
    auto p_it = sb.tab_placements_by_profile_.find(pid);
    if (p_it == sb.tab_placements_by_profile_.end()) {
      return false;
    }
    for (const auto& [tid, pl] : p_it->second) {
      if (tid != exclude_tab_id && pl.pin_id == cand && !pl.pin_removed) {
        return true;
      }
    }
    return false;
  }

  static void FinishReconcilerOp(const std::string& pid,
                                 const std::string& id,
                                 PinInflightOp op,
                                 uint64_t op_gen,
                                 PinOpOutcome outcome,
                                 const std::optional<PinLocation>& loc) {
    const bool w = ZanInvarSidebar::IsProfileWritableForPinReconcile(pid);
    ZanInvarSidebar::ExecutePinReconcileActions(
        GlobalPinReconciler().OnOpFinished(
            pid, id, op, op_gen, outcome, loc, w,
            w ? ZanInvarSidebar::AllocPinGen() : 0,
            NextRequiredReadbackEpoch(pid), LastStartedProfileReadEpoch(pid)));
  }

  static void SettleUpsertCallback(const std::string& pid,
                                   const std::string& id,
                                   uint64_t op_gen,
                                   uint64_t target_move_seq,
                                   PinOpOutcome outcome,
                                   const std::optional<PinLocation>& loc) {
    const bool w = ZanInvarSidebar::IsProfileWritableForPinReconcile(pid);
    auto actions = GlobalPinReconciler().OnOpFinished(
        pid, id, PinInflightOp::kUpsert, op_gen, outcome, loc, w,
        w ? ZanInvarSidebar::AllocPinGen() : 0, NextRequiredReadbackEpoch(pid),
        LastStartedProfileReadEpoch(pid));
    GlobalPinRemoveUndoTracker().OnUpsertSettled(pid, id, outcome, actions);
    if (ShouldLatchFailedCreate(w, outcome)) {
      for (const PinReconcileAction& a : actions) {
        if (a.kind == PinReconcileActionKind::kMarkVerify) {
          LatchFailedCreateForHolders(pid, id, target_move_seq,
                                      a.affected_holders);
        }
      }
    }
    ZanInvarSidebar::ExecutePinReconcileActions(actions);
  }

  static void DispatchUpsertAction(const PinReconcileAction& act) {
    auto* store = ZanSharedStore::GetInstance();
    if (!store || act.op_gen == 0 ||
        !ZanInvarSidebar::IsProfileWritableForPinReconcile(act.profile_id)) {
      FinishReconcilerOp(act.profile_id, act.pin_id, PinInflightOp::kUpsert,
                         act.op_gen, PinOpOutcome::kFailed, std::nullopt);
      return;
    }
    if (act.patch_location_only) {
      store->WriteProfile(
          act.profile_id, MakeLocationPatch(act.pin_id, act.target), 0,
          base::BindOnce(
              [](std::string pid, std::string id, uint64_t op_gen,
                 uint64_t target_move_seq, bool ok, uint64_t ver,
                 std::string err, base::DictValue applied) {
                if (!ShouldApplyOpCallbackSideEffects(
                        GlobalPinReconciler(), pid, id, PinInflightOp::kUpsert,
                        op_gen)) {
                  return;
                }
                const base::DictValue* disk_pin =
                    ok ? FindPinDictInAppliedList(applied, "pinnedTabs", id)
                       : nullptr;
                PinOpOutcome outcome = PinOpOutcome::kFailed;
                std::optional<PinLocation> loc;
                if (ok && disk_pin) {
                  outcome = PinOpOutcome::kUpdated;
                  loc = PinLocationFromDict(*disk_pin);
                  ReconcilerRetiredPinIds().erase({pid, id});
                  ErasePinUndoReceipt(pid, id);
                  ErasePinSnapshot(pid, id);
                  RecordConfirmedReplacementVer(pid, id, *disk_pin, ver);
                } else if (!ok) {
                  LOG(WARNING) << "Pin location upsert failed for " << id
                               << ": " << err;
                }
                SettleUpsertCallback(pid, id, op_gen, target_move_seq, outcome,
                                     loc);
              },
              act.profile_id, act.pin_id, act.op_gen, act.target_move_seq));
      return;
    }

    const std::string_view trimmed_act = TrimPinnedTabUrl(act.url);
    const std::string_view norm_act = NormalizePinnedTabUrl(act.url);
    auto snap_it = PinSnapshots().find({act.profile_id, act.pin_id});
    const bool has_local_snap =
        snap_it != PinSnapshots().end() && !snap_it->second.empty();
    const std::string* snap_url =
        has_local_snap ? snap_it->second.FindString("url") : nullptr;
    const std::string_view norm_snap =
        snap_url ? NormalizePinnedTabUrl(*snap_url) : std::string_view();
    const std::string_view final_url =
        !trimmed_act.empty() ? norm_act : norm_snap;
    if (final_url.empty()) {
      SettleUpsertCallback(act.profile_id, act.pin_id, act.op_gen,
                           act.target_move_seq, PinOpOutcome::kFailed,
                           std::nullopt);
      return;
    }
    const bool can_reuse_snap =
        has_local_snap && !norm_snap.empty() &&
        (trimmed_act.empty() || norm_snap == norm_act);
    const PinInsertTombstonePolicy tomb_policy =
        ResolvePinInsertTombstonePolicy(
            FindPinUndoReceipt(act.profile_id, act.pin_id));
    base::DictValue item =
        can_reuse_snap ? snap_it->second.Clone() : base::DictValue();
    item.Set("id", act.pin_id);
    item.Set("url", std::string(final_url));
    item.Set("spaceId", act.target.space_id);
    item.Set("folderId", act.target.folder_id);
    base::ListValue insert_list;
    insert_list.Append(std::move(item));
    base::DictValue op;
    op.Set("insert", std::move(insert_list));
    op.Set("requireLiveSpace", tomb_policy.require_live_space);
    op.Set("skipTombstoned", tomb_policy.skip_tombstoned);
    if (tomb_policy.if_tombstone.has_value()) {
      base::DictValue if_tomb;
      if_tomb.Set("deleted_at_ms", tomb_policy.if_tombstone->deleted_at_ms);
      if_tomb.Set("updated_at_ms", tomb_policy.if_tombstone->updated_at_ms);
      op.Set("ifTombstone", std::move(if_tomb));
    }
    base::DictValue ops;
    ops.Set("pinnedTabs", std::move(op));
    base::DictValue patch;
    patch.Set("__ops", std::move(ops));
    const std::optional<PinTombstoneStamp> sent_if_tomb =
        tomb_policy.if_tombstone;
    store->WriteProfile(
        act.profile_id, std::move(patch), 0,
        base::BindOnce(
            [](std::string pid, std::string id, uint64_t op_gen,
               uint64_t target_move_seq,
               std::optional<PinTombstoneStamp> sent_if_tomb, bool ok,
               uint64_t ver, std::string err, base::DictValue applied) {
              if (!ShouldApplyOpCallbackSideEffects(
                      GlobalPinReconciler(), pid, id, PinInflightOp::kUpsert,
                      op_gen)) {
                return;
              }
              const ParsedCreateBatchApplied parsed =
                  ParseCreateBatchApplied(ok, applied);
              const base::DictValue* disk_pin = nullptr;
              if (ok) {
                disk_pin = FindPinDictInAppliedList(
                    applied, "__existing_pinnedTabs", id);
                if (!disk_pin) {
                  disk_pin =
                      FindPinDictInAppliedList(applied, "pinnedTabs", id);
                }
              }
              PinOpOutcome outcome = PinOpOutcome::kFailed;
              std::optional<PinLocation> loc;
              bool cas_skip_verify = false;
              if (!ok) {
                LOG(WARNING) << "Pin restore upsert failed for " << id << ": "
                             << err;
              } else if (parsed.tombstoned_ids.contains(id)) {
                outcome = PinOpOutcome::kRejectedTombstone;
                ErasePinUndoReceipt(pid, id);
                ErasePinSnapshot(pid, id);
              } else if (disk_pin) {
                outcome = parsed.inserted_ids.contains(id)
                              ? PinOpOutcome::kInserted
                              : PinOpOutcome::kUpdated;
                loc = PinLocationFromDict(*disk_pin);
                ReconcilerRetiredPinIds().erase({pid, id});
                ErasePinUndoReceipt(pid, id);
                ErasePinSnapshot(pid, id);
              } else if (sent_if_tomb.has_value()) {
                cas_skip_verify = true;
              }
              if (disk_pin && ver > 0) {
                RecordConfirmedReplacementVer(pid, id, *disk_pin, ver);
              }
              if (!cas_skip_verify) {
                SettleUpsertCallback(pid, id, op_gen, target_move_seq, outcome,
                                     loc);
                return;
              }
              const bool w =
                  ZanInvarSidebar::IsProfileWritableForPinReconcile(pid);
              auto actions = GlobalPinReconciler().OnOpFinished(
                  pid, id, PinInflightOp::kUpsert, op_gen, outcome, loc, w,
                  w ? ZanInvarSidebar::AllocPinGen() : 0,
                  NextRequiredReadbackEpoch(pid),
                  LastStartedProfileReadEpoch(pid));
              GlobalPinRemoveUndoTracker().OnUpsertSettled(pid, id, outcome,
                                                           actions);
              std::vector<PinHolderState> holders;
              for (const PinReconcileAction& a : actions) {
                if (a.kind == PinReconcileActionKind::kMarkVerify) {
                  holders = a.affected_holders;
                  break;
                }
              }
              const uint64_t min_ep = NextRequiredReadbackEpoch(pid);
              bool dispatched = false;
              if (min_ep != 0) {
                auto& vmap = ReceiptVerifyMinEpochs();
                std::optional<ReceiptVerifyEntry> prev;
                bool inserted_new = false;
                if (auto it = vmap.find({pid, id}); it == vmap.end()) {
                  vmap.emplace(PinKey{pid, id},
                               ReceiptVerifyEntry{min_ep, *sent_if_tomb,
                                                  target_move_seq, holders,
                                                  false});
                  inserted_new = true;
                } else if (min_ep >= it->second.min_epoch) {
                  prev = std::move(it->second);
                  it->second = ReceiptVerifyEntry{min_ep, *sent_if_tomb,
                                                  target_move_seq, holders,
                                                  false};
                  inserted_new = true;
                }
                dispatched = DispatchBackgroundProfileRead(pid, min_ep);
                if (!dispatched && inserted_new) {
                  if (auto it = vmap.find({pid, id});
                      it != vmap.end() && it->second.min_epoch == min_ep &&
                      it->second.stamp == *sent_if_tomb &&
                      it->second.target_move_seq == target_move_seq) {
                    if (prev.has_value()) {
                      it->second = std::move(*prev);
                    } else {
                      vmap.erase(it);
                    }
                  }
                }
              }
              if (!dispatched) {
                LOG(WARNING)
                    << "Pin undo receipt verification dispatch failed for "
                    << id;
                if (MatchesUndoReceiptStamp(FindPinUndoReceipt(pid, id),
                                            *sent_if_tomb) &&
                    ZanInvarSidebar::IsProfileWritableForPinReconcile(pid)) {
                  LatchFailedCreateForHolders(pid, id, target_move_seq,
                                              holders);
                }
              }
              ZanInvarSidebar::ExecutePinReconcileActions(actions);
            },
            act.profile_id, act.pin_id, act.op_gen, act.target_move_seq,
            sent_if_tomb));
  }

  static void DispatchRemoveAction(const PinReconcileAction& act) {
    GlobalPinRemoveUndoTracker().OnDispatchRemove(act.profile_id, act.pin_id,
                                                  act.op_gen);
    auto* store = ZanSharedStore::GetInstance();
    if (!store || act.op_gen == 0 ||
        !ZanInvarSidebar::IsProfileWritableForPinReconcile(act.profile_id)) {
      GlobalPinRemoveUndoTracker().OnRemoveAborted(act.profile_id, act.pin_id,
                                                   act.op_gen);
      FinishReconcilerOp(act.profile_id, act.pin_id, PinInflightOp::kRemove,
                         act.op_gen, PinOpOutcome::kFailed, std::nullopt);
      return;
    }
    store->WriteProfile(
        act.profile_id, MakeRemovePatch(act.pin_id), 0,
        base::BindOnce(
            [](std::string pid, std::string id, uint64_t op_gen, bool ok,
               uint64_t ver, std::string err, base::DictValue applied) {
              if (!ShouldApplyOpCallbackSideEffects(
                      GlobalPinReconciler(), pid, id, PinInflightOp::kRemove,
                      op_gen)) {
                return;
              }
              const bool save_undo =
                  GlobalPinRemoveUndoTracker().ConsumeOnRemoveAccepted(
                      pid, id, op_gen);
              PinOpOutcome outcome = PinOpOutcome::kFailed;
              if (ok) {
                outcome = PinOpOutcome::kRemoved;
                if (save_undo) {
                  if (const base::DictValue* tmap =
                          applied.FindDict("__removedTombstone_pinnedTabs")) {
                    if (const base::DictValue* td = tmap->FindDict(id)) {
                      PinTombstoneStamp stamp{
                          td->FindDouble("deleted_at_ms").value_or(0.0),
                          td->FindDouble("updated_at_ms").value_or(0.0)};
                      if (stamp.IsValid()) {
                        RecordPinUndoReceipt(pid, id, stamp);
                      }
                    }
                  }
                  if (const base::DictValue* removed =
                          FindPinDictInAppliedList(
                              applied, "__removedItems_pinnedTabs", id)) {
                    RecordPinSnapshot(pid, id, removed->Clone());
                  }
                }
                for (const auto& sb : ZanInvarSidebar::CollectLiveSidebars()) {
                  if (!sb || sb->cached_favorites_profile_id_ != pid) {
                    continue;
                  }
                  sb->pin_title_state_.erase({pid, id});
                  if (sb->cached_store_ver_ < ver) {
                    EraseCachedPinById(sb->cached_pins_, id);
                    sb->cached_store_ver_ = ver;
                  }
                }
              } else {
                LOG(WARNING) << "Pin remove failed for " << id << ": " << err;
                ZanInvarSidebar::AdvanceUnboundCreateBarrierEpoch(pid);
              }
              const bool w =
                  ZanInvarSidebar::IsProfileWritableForPinReconcile(pid);
              auto actions = GlobalPinReconciler().OnOpFinished(
                  pid, id, PinInflightOp::kRemove, op_gen, outcome,
                  std::nullopt, w, w ? ZanInvarSidebar::AllocPinGen() : 0,
                  NextRequiredReadbackEpoch(pid),
                  LastStartedProfileReadEpoch(pid));
              if (ok && ShouldRetireAfterRemoveActions(actions)) {
                ReconcilerRetiredPinIds().insert({pid, id});
              }
              ZanInvarSidebar::ExecutePinReconcileActions(actions);
            },
            act.profile_id, act.pin_id, act.op_gen));
  }

  static void DispatchReadbackAction(const PinReconcileAction& act) {
    const bool exhausted =
        act.required_readback_epoch == 0 ||
        LastStartedProfileReadEpoch(act.profile_id) == UINT64_MAX;
    if (exhausted ||
        !DispatchBackgroundProfileRead(act.profile_id,
                                       act.required_readback_epoch)) {
      if (exhausted ||
          LastStartedProfileReadEpoch(act.profile_id) == UINT64_MAX) {
        ZanInvarSidebar::ExecutePinReconcileActions(
            GlobalPinReconciler().AbortKeyForExhaustedEpoch(act.profile_id,
                                                            act.pin_id));
        return;
      }
      ZanInvarSidebar::ExecutePinReconcileActions(
          GlobalPinReconciler().OnReadbackCompleted(
              act.profile_id, act.pin_id, /*read_ok=*/false,
              act.required_readback_epoch, false, std::nullopt, false, 0,
              NextRequiredReadbackEpoch(act.profile_id), false,
              LastStartedProfileReadEpoch(act.profile_id)));
    }
  }

  static void HandleFlushWaiters(const PinReconcileAction& act) {
    ClearDeferredRemoveUndo(act.profile_id, act.pin_id);
    if (act.tombstoned) {
      ReconcilerRetiredPinIds().insert({act.profile_id, act.pin_id});
      ErasePinUndoReceipt(act.profile_id, act.pin_id);
      ErasePinSnapshot(act.profile_id, act.pin_id);
    }
    auto live = ZanInvarSidebar::CollectLiveSidebars();
    std::set<uintptr_t> dirty_holder_sidebars;
    if (act.disk_known && !act.disk_present) {
      for (const auto& sb : live) {
        if (!sb) {
          continue;
        }
        sb->pins_pending_verify_.erase({act.profile_id, act.pin_id});
        sb->pin_title_state_.erase({act.profile_id, act.pin_id});
        if (auto p_it = sb->tab_placements_by_profile_.find(act.profile_id);
            p_it != sb->tab_placements_by_profile_.end()) {
          for (auto& [tid, pl] : p_it->second) {
            if (pl.pin_id == act.pin_id) {
              pl.pin_removed = true;
            }
          }
        }
        if (sb->cached_favorites_profile_id_ == act.profile_id) {
          EraseCachedPinById(sb->cached_pins_, act.pin_id);
        }
      }
    } else if (act.disk_known && act.disk_present) {
      const bool was_retired =
          ReconcilerRetiredPinIds().erase({act.profile_id, act.pin_id}) > 0;
      ErasePinUndoReceipt(act.profile_id, act.pin_id);
      ErasePinSnapshot(act.profile_id, act.pin_id);
      for (const auto& sb : live) {
        if (sb) {
          sb->pins_pending_verify_.erase({act.profile_id, act.pin_id});
        }
      }
      for (const PinHolderState& h : act.affected_holders) {
        base::WeakPtr<ZanInvarSidebar> sb =
            FindLiveSidebarWeakById(live, h.sidebar_id);
        ZanInvarSidebar::TabPlacement* pl =
            sb ? sb->FindTabPlacement(act.profile_id, h.tab_id) : nullptr;
        if (!pl || pl->bind_gen != h.bind_gen || pl->pin_id != act.pin_id ||
            pl->pin_removed) {
          continue;
        }
        if (pl->loc_edit_gen == h.move_seq) {
          pl->space_id = act.target.space_id;
          pl->folder_id = act.target.folder_id;
          pl->AgreeWithPin();
          pl->user_pin_intent_gen = 0;
          SaveHolderSessionTab(sb.get(), act.profile_id, h.tab_id);
        } else if (sb &&
                   dirty_holder_sidebars
                       .insert(reinterpret_cast<uintptr_t>(sb.get()))
                       .second) {
          sb->SchedulePinSync();
        }
      }
      if (was_retired) {
        if (const uint64_t refresh_ep = AllocProfileReadEpoch(act.profile_id, 0);
            refresh_ep != 0) {
          for (const auto& sb : live) {
            if (sb && sb->GetActiveProfileId() == act.profile_id) {
              sb->RequestCoalescedProfileRead(act.profile_id, refresh_ep);
            }
          }
        }
      }
    }
    if (act.schedule_sync) {
      for (const auto& sb : live) {
        if (sb && sb->GetActiveProfileId() == act.profile_id &&
            !dirty_holder_sidebars.contains(
                reinterpret_cast<uintptr_t>(sb.get()))) {
          sb->SchedulePinSync();
        }
      }
    }
  }

  static void HandleRotatePinId(const PinReconcileAction& act) {
    ClearDeferredRemoveUndo(act.profile_id, act.pin_id);
    ReconcilerRetiredPinIds().insert({act.profile_id, act.pin_id});
    ErasePinUndoReceipt(act.profile_id, act.pin_id);
    ErasePinSnapshot(act.profile_id, act.pin_id);
    auto live = ZanInvarSidebar::CollectLiveSidebars();
    for (const auto& sb : live) {
      if (!sb) {
        continue;
      }
      sb->pin_title_state_.erase({act.profile_id, act.pin_id});
      if (sb->cached_favorites_profile_id_ == act.profile_id) {
        EraseCachedPinById(sb->cached_pins_, act.pin_id);
      }
    }
    std::set<uintptr_t> scheduled_sidebars;
    for (const PinHolderState& h : act.affected_holders) {
      base::WeakPtr<ZanInvarSidebar> sb =
          FindLiveSidebarWeakById(live, h.sidebar_id);
      ZanInvarSidebar::TabPlacement* pl =
          sb ? sb->FindTabPlacement(act.profile_id, h.tab_id) : nullptr;
      if (!pl || pl->bind_gen != h.bind_gen || pl->pin_id != act.pin_id ||
          pl->pin_removed) {
        continue;
      }
      const auto [tab_browser, tab_wc] = FindSurvivingTabBrowserAndContents(
          sb.get(), act.profile_id, h.tab_id);
      if (tab_browser) {
        TabStripModel* init_model = tab_browser->GetTabStripModel();
        if (auto init_idx =
                init_model ? sb->FindTabIndexById(init_model, h.tab_id)
                           : std::nullopt;
            init_idx && !init_model->IsTabPinned(*init_idx)) {
          pl->ClearPinBinding(ZanInvarSidebar::AllocPinGen(),
                              /*clear_folder=*/false);
          SaveHolderSessionTab(sb.get(), act.profile_id, h.tab_id);
          if (sb) {
            sb->ScheduleCoalescedSnapshot();
          }
          continue;
        }
      }
      if (pl->user_pin_intent_gen != 0) {
        const std::string p_sp =
            sb->PersistSpaceIdForProfile(act.profile_id, pl->space_id);
        const std::string url =
            !pl->pinned_url.empty() ? pl->pinned_url : act.url;
        const std::string holder_folder = pl->folder_id;
        const std::string_view norm_url = NormalizePinnedTabUrl(url);
        const std::string replacement = ResolveOrMintReplacementPinId(
            act.profile_id, act.pin_id, url, p_sp, holder_folder,
            [&](const std::string& cand) {
              if (ReconcilerRetiredPinIds().contains({act.profile_id, cand}) ||
                  IsPinRemoveInFlight(act.profile_id, cand)) {
                return false;
              }
              if (const base::DictValue* p =
                      sb->cached_favorites_profile_id_ == act.profile_id
                          ? sb->FindPin(cand)
                          : nullptr) {
                return DoesDiskPinMatchReplacement(*p, url, p_sp,
                                                   holder_folder);
              }
              if (IsPinManaged(act.profile_id, cand) ||
                  IsPinTxnBusy(act.profile_id, cand) ||
                  HasPendingReplacementVer(act.profile_id, cand,
                                           sb->cached_profile_snapshot_ver_)) {
                return true;
              }
              for (const auto& other_sb : live) {
                if (!other_sb) {
                  continue;
                }
                auto p_it =
                    other_sb->tab_placements_by_profile_.find(act.profile_id);
                if (p_it == other_sb->tab_placements_by_profile_.end()) {
                  continue;
                }
                for (const auto& [tid, other_pl] : p_it->second) {
                  if (other_pl.pin_id == cand && !other_pl.pin_removed &&
                      NormalizePinnedTabUrl(other_pl.pinned_url) == norm_url &&
                      other_sb->PersistSpaceIdForProfile(
                          act.profile_id, other_pl.space_id) == p_sp &&
                      other_pl.folder_id == holder_folder) {
                    return true;
                  }
                }
              }
              return false;
            },
            [&](const std::string& cand) {
              return IsPinOccupiedInSidebar(*sb, act.profile_id, h.tab_id,
                                            cand);
            });
        pl->ResetPinBindingKeepIntent(ZanInvarSidebar::AllocPinGen(),
                                      replacement);
        SaveHolderSessionTab(sb.get(), act.profile_id, h.tab_id);
        if (sb &&
            scheduled_sidebars.insert(reinterpret_cast<uintptr_t>(sb.get()))
                .second) {
          sb->SchedulePinSync();
        }
      } else {
        base::WeakPtr<BrowserWindowInterface> b_weak =
            tab_browser ? tab_browser->GetWeakPtr() : nullptr;
        const bool was_asleep = IsTabAsleepForPin(tab_wc);
        const uint64_t exp_bgen =
            pl->ClearPinBinding(ZanInvarSidebar::AllocPinGen());
        if (const ZanInvarSidebar::TabPlacement* cur =
                sb->FindTabPlacement(act.profile_id, h.tab_id);
            cur && cur->bind_gen == exp_bgen && cur->pin_id.empty() &&
            cur->essential_id.empty()) {
          if (was_asleep && b_weak) {
            TabStripModel* live_model = b_weak->GetTabStripModel();
            if (auto idx = live_model
                               ? sb->FindTabIndexById(live_model, h.tab_id)
                               : std::nullopt;
                idx) {
              if (!live_model->IsTabPinned(*idx)) {
                SaveHolderSessionTab(sb.get(), act.profile_id, h.tab_id);
              } else if (IsTabAsleepForPin(
                             live_model->GetWebContentsAt(*idx))) {
                ++sb->suppress_close_tab_undo_depth_;
                live_model->CloseWebContentsAt(*idx, TabCloseTypes::CLOSE_NONE);
                if (sb && sb->suppress_close_tab_undo_depth_ > 0) {
                  --sb->suppress_close_tab_undo_depth_;
                }
              } else {
                sb->UnpinTabAndSave(act.profile_id, h.tab_id);
              }
            } else {
              sb->UnpinTabAndSave(act.profile_id, h.tab_id);
            }
          } else {
            sb->UnpinTabAndSave(act.profile_id, h.tab_id);
          }
        }
        if (sb) {
          sb->ScheduleCoalescedSnapshot();
        }
      }
    }
    if (act.schedule_sync) {
      for (const auto& sb : live) {
        if (sb && sb->GetActiveProfileId() == act.profile_id &&
            scheduled_sidebars.insert(reinterpret_cast<uintptr_t>(sb.get()))
                .second) {
          sb->SchedulePinSync();
        }
      }
    }
  }

  static void HandleMarkVerify(const PinReconcileAction& act) {
    ClearDeferredRemoveUndo(act.profile_id, act.pin_id);
    const uint64_t fail_epoch =
        ZanInvarSidebar::AdvanceUnboundCreateBarrierEpoch(act.profile_id);
    auto live = ZanInvarSidebar::CollectLiveSidebars();
    for (const auto& sb : live) {
      if (!sb) {
        continue;
      }
      bool holds_pin = false;
      if (auto p_it = sb->tab_placements_by_profile_.find(act.profile_id);
          p_it != sb->tab_placements_by_profile_.end()) {
        for (const auto& [tid, pl] : p_it->second) {
          if (pl.pin_id == act.pin_id && !pl.pin_removed) {
            holds_pin = true;
            break;
          }
        }
      }
      if (sb->GetActiveProfileId() == act.profile_id || holds_pin) {
        sb->pins_pending_verify_.insert({act.profile_id, act.pin_id});
      }
      if (sb->cached_favorites_profile_id_ == act.profile_id &&
          !IsPinManaged(act.profile_id, act.pin_id)) {
        sb->pin_title_state_.erase({act.profile_id, act.pin_id});
      }
    }
    if (act.refresh_store) {
      for (const auto& sb : live) {
        if (sb && sb->GetActiveProfileId() == act.profile_id) {
          sb->RequestCoalescedProfileRead(act.profile_id, fail_epoch);
        }
      }
    }
  }
};

void ZanInvarSidebar::MarkExplicitUserPinIntent(const std::string& profile_id,
                                                int tab_id) {
  if (profile_id.empty() || tab_id <= 0) {
    return;
  }
  TabPlacement& pl = tab_placements_by_profile_[profile_id][tab_id];
  pl.bind_gen = AllocPinGen();
  pl.user_pin_intent_gen = pl.bind_gen;
  pl.failed_create_pin_id.clear();
  pl.failed_create_store_ver = 0;
  pl.failed_create_loc_edit_gen = 0;
}

void ZanInvarSidebar::WakePinWaiters(const std::string& profile_id,
                                     const std::string& pin_id,
                                     std::vector<PinWaiterRef> waiters,
                                     bool refresh_store) {
  for (const PinWaiterRef& w : waiters) {
    TabPlacement* cur =
        w.sidebar ? w.sidebar->FindTabPlacement(profile_id, w.tab_id) : nullptr;
    if (!cur || cur->bind_gen != w.bind_gen || cur->pin_id != pin_id ||
        cur->pin_removed) {
      continue;
    }
    const PersistSpaceResult cur_sp =
        w.sidebar->ResolvePersistSpaceState(profile_id, cur->space_id);
    const bool moved =
        !cur->pin_synced &&
        (cur->loc_edit_gen != w.loc_edit_gen || cur->folder_id != w.folder_id ||
         (cur_sp.status == PersistSpaceStatus::kResolved &&
          cur_sp.space_id != w.persist_space));
    const bool profile_cache_loaded =
        w.sidebar->cached_favorites_profile_id_ == profile_id;
    const uint64_t seen_ver =
        profile_cache_loaded ? w.sidebar->cached_profile_snapshot_ver_ : 0;
    const bool has_local_pin =
        profile_cache_loaded && w.sidebar->FindPin(pin_id) != nullptr;
    const bool waiting_readback =
        !cur->pin_synced && !has_local_pin &&
        PinTxnHelpers::HasPendingReplacementVer(profile_id, pin_id, seen_ver);
    if (moved || waiting_readback) {
      cur->ResetPinBindingKeepIntent(AllocPinGen());
      PinTxnHelpers::SaveWaiterSessionTab(w, profile_id);
      if (refresh_store) {
        w.sidebar->RefreshSharedStoreState();
      }
      w.sidebar->SchedulePinSync();
    } else if (refresh_store) {
      w.sidebar->RefreshSharedStoreState();
    } else {
      w.sidebar->SchedulePinSync();
    }
  }
}

bool ZanInvarSidebar::RegisterPinWaiterIfQueued(PinTxnState& txn,
                                                const std::string& profile_id,
                                                const std::string& pin_id,
                                                int tab_id,
                                                const TabPlacement& pl) {
  if (!txn.IsBusy() || pl.bind_gen == 0 ||
      pending_revived_pins_.contains({profile_id, pin_id})) {
    return false;
  }
  if (txn.in_flight_create && txn.in_flight_create->bind_gen == pl.bind_gen &&
      !txn.in_flight_create->cancel_pending) {
    return false;
  }
  if (pl.failed_create_pin_id == pin_id &&
      pl.failed_create_store_ver == cached_store_ver_ &&
      pl.failed_create_loc_edit_gen == pl.loc_edit_gen) {
    return false;
  }
  const PersistSpaceResult sp_res =
      ResolvePersistSpaceState(profile_id, pl.space_id);
  const std::string req_space =
      sp_res.status == PersistSpaceStatus::kResolved
          ? std::string(sp_res.space_id)
          : pl.space_id;
  RegisterPinWaiterEntry(
      txn, profile_id, pin_id, AllocPinGen(),
      PinWaiterRef(weak_factory_.GetWeakPtr(), tab_id, pl.bind_gen, req_space,
                   pl.folder_id, pl.loc_edit_gen));
  return true;
}

void ZanInvarSidebar::OnPinBindingChanged(const std::string& profile_id,
                                          int tab_id) {
  if (profile_id.empty() || tab_id <= 0) return;
  if (TabPlacement* pl = FindTabPlacement(profile_id, tab_id)) {
    if (!pl->pin_id.empty()) {
      const bool confirmed = pl->pin_synced || !pl->pin_space.empty();
      pl->pin_removed = false;
      ForgetPin(profile_id, std::exchange(pl->pin_id, std::string()), confirmed,
                pl->bind_gen);
      pl->pin_space.clear();
      pl->pin_folder.clear();
      pl->pin_synced = false;
      pl->pinned_url.clear();
    }
    pl->user_pin_intent_gen = 0;
    pl->failed_create_pin_id.clear();
    pl->failed_create_store_ver = 0;
    pl->failed_create_loc_edit_gen = 0;
    pl->bind_gen = AllocPinGen();
  }
}

bool ZanInvarSidebar::UnpinTabAndSave(const std::string& profile_id,
                                      int tab_id) {
  base::WeakPtr<ZanInvarSidebar> weak = weak_factory_.GetWeakPtr();
  auto try_unpin = [&](BrowserWindowInterface* b) -> bool {
    if (!b || ProfileIdForProfile(b->GetProfile()) != profile_id) return false;
    TabStripModel* model = b->GetTabStripModel();
    auto idx = model ? FindTabIndexById(model, tab_id) : std::nullopt;
    if (!idx) return false;
    auto b_weak = b->GetWeakPtr();
    if (model->IsTabPinned(*idx)) model->SetTabPinned(*idx, false);
    if (!weak || !b_weak) return true;
    TabStripModel* refreshed_model = b_weak->GetTabStripModel();
    if (auto refreshed = refreshed_model
                             ? FindTabIndexById(refreshed_model, tab_id)
                             : std::nullopt) {
      content::WebContents* wc = refreshed_model->GetWebContentsAt(*refreshed);
      if (wc && b_weak->GetProfile() == wc->GetBrowserContext() &&
          b_weak->GetProfile()->IsRegularProfile()) {
        if (const TabPlacement* pl = FindTabPlacement(profile_id, tab_id)) {
          SaveTabPlacementFor(b_weak.get(), wc, *pl);
        }
      }
    }
    return true;
  };
  std::vector<base::WeakPtr<BrowserWindowInterface>> browsers;
  auto add_b = [&](BrowserWindowInterface* b) {
    if (!b) return;
    for (const auto& ex : browsers) {
      if (ex.get() == b) return;
    }
    browsers.push_back(b->GetWeakPtr());
  };
  add_b(GetActiveBrowser());
  add_b(browser_);
  if (auto* mgr = browser_ ? ZanWindowGroupManager::GetInstance() : nullptr) {
    if (ZanWindowGroup* group = mgr->GetGroupForHost(browser_)) {
      for (const auto& [prof, member] : group->GetSurvivingMembers()) {
        add_b(member);
      }
    }
  }
  for (const auto& b_weak : browsers) {
    if (!weak || (b_weak && try_unpin(b_weak.get()))) {
      return true;
    }
  }
  return false;
}

std::vector<base::WeakPtr<ZanInvarSidebar>>
ZanInvarSidebar::DetachExplicitWaitersBeforeRemove(
    const std::string& pid,
    const std::string& id,
    std::vector<PinWaiterRef>* waiters) {
  std::vector<base::WeakPtr<ZanInvarSidebar>> detached;
  std::vector<PinWaiterRef> remaining;
  for (PinWaiterRef& w : *waiters) {
    TabPlacement* cur =
        w.sidebar ? w.sidebar->FindTabPlacement(pid, w.tab_id) : nullptr;
    if (cur && cur->bind_gen == w.bind_gen && cur->pin_id == id &&
        cur->user_pin_intent_gen != 0 && !cur->pin_removed) {
      cur->ResetPinBindingKeepIntent(AllocPinGen());
      detached.push_back(w.sidebar);
    } else {
      remaining.push_back(std::move(w));
    }
  }
  *waiters = std::move(remaining);
  return detached;
}

bool ZanInvarSidebar::CancelPinTxnBinding(const std::string& profile_id,
                                          const std::string& pin_id,
                                          uint64_t bind_gen,
                                          bool save_undo_snapshot) {
  const CancelPinTxnResult res = CancelPinTxnBindingState(
      profile_id, pin_id, bind_gen, save_undo_snapshot);
  if (res == CancelPinTxnResult::kCancelledCreator) {
    pin_title_state_.erase({profile_id, pin_id});
    EraseCachedPinById(cached_pins_, pin_id);
    return true;
  }
  return res == CancelPinTxnResult::kCancelledBusyWaiter;
}

bool ZanInvarSidebar::TryReplaceRetiredPinInSync(
    const std::string& pid,
    TabPlacement* pl,
    const PinSyncBatchState& batch) {
  const PersistSpaceResult sp_chk = ResolvePersistSpaceState(pid, pl->space_id);
  if (sp_chk.status == PersistSpaceStatus::kPending) {
    return false;
  }
  const std::string old_id = std::exchange(pl->pin_id, std::string());
  const std::string replacement = PinTxnHelpers::ResolveOrMintReplacement(
      *this, pid, old_id, pl->pinned_url, std::string(sp_chk.space_id),
      pl->folder_id, [&](const std::string& cand) {
        return batch.seen.contains(cand) || batch.held.contains(cand);
      });
  pl->ResetPinBindingKeepIntent(AllocPinGen(), replacement);
  return true;
}

bool ZanInvarSidebar::PreparePinCreateInSync(BrowserWindowInterface* browser,
                                             content::WebContents* wc,
                                             const std::string& pid,
                                             int tab_id,
                                             TabPlacement* pl,
                                             const PersistSpaceResult& sp_res,
                                             std::string_view saved_title,
                                             PinSyncBatchState* batch) {
  auto hold_and_save = [&]() {
    batch->seen.insert(pl->pin_id);
    batch->held.insert(pl->pin_id);
    SaveTabPlacementFor(browser, wc, *pl);
  };
  auto queue_waiter = [&](PinTxnState& txn) {
    if (pl->bind_gen == 0) {
      pl->bind_gen = AllocPinGen();
    }
    RegisterPinWaiterIfQueued(txn, pid, pl->pin_id, tab_id, *pl);
    hold_and_save();
  };
  if (sp_res.status == PersistSpaceStatus::kPending) {
    SaveTabPlacementFor(browser, wc, *pl);
    return false;
  }
  const std::string persist_space(sp_res.space_id);
  const bool was_empty = pl->pin_id.empty();
  const uint64_t barrier_epoch = GetUnboundCreateBarrierEpoch(pid);
  if (ShouldBlockUnboundCreate(cached_profile_read_epoch_, barrier_epoch)) {
    if (!was_empty) {
      batch->seen.insert(pl->pin_id);
      batch->held.insert(pl->pin_id);
    }
    RequestCoalescedProfileRead(pid, barrier_epoch);
    return false;
  }
  std::string cand_id = pl->pin_id;
  if (was_empty) {
    const std::string legacy_id =
        DeterministicPinId(persist_space, pl->folder_id, pl->pinned_url);
    const PinGlobalStatus lst = QueryPinGlobalStatus(pid, legacy_id);
    if (lst.delete_in_flight) {
      return false;
    }
    if (lst.pending_removed && pl->user_pin_intent_gen == 0) {
      batch->to_unpin_stale.push_back(
          {tab_id, pl->ClearPinBinding(AllocPinGen())});
      SaveTabPlacementFor(browser, wc, *pl);
      return false;
    }
    cand_id = legacy_id;
    const auto txn_it = ProfilePinTxns().find({pid, cand_id});
    const bool other_txn_busy =
        txn_it != ProfilePinTxns().end() && txn_it->second.IsBusy();
    if (!batch->seen.contains(cand_id) && !FindPin(cand_id) &&
        !lst.pending_removed && !lst.retired && other_txn_busy) {
      pl->pin_id = std::move(cand_id);
      queue_waiter(txn_it->second);
      return false;
    }
    if (batch->seen.contains(cand_id) || FindPin(cand_id) ||
        lst.pending_removed || lst.retired || other_txn_busy) {
      cand_id =
          (lst.pending_removed || lst.retired) && !batch->seen.contains(legacy_id)
              ? PinTxnHelpers::ResolveOrMintReplacement(
                    *this, pid, legacy_id, pl->pinned_url, persist_space,
                    pl->folder_id,
                    [&](const std::string& cand) {
                      return batch->seen.contains(cand) ||
                             batch->held.contains(cand);
                    })
              : base::Uuid::GenerateRandomV4().AsLowercaseString();
    }
    if (FindPin(cand_id) != nullptr) {
      pl->pin_id = std::move(cand_id);
      hold_and_save();
      SchedulePinSync();
      return false;
    }
    if (auto post_txn = ProfilePinTxns().find({pid, cand_id});
        post_txn != ProfilePinTxns().end() && post_txn->second.IsBusy()) {
      pl->pin_id = std::move(cand_id);
      queue_waiter(post_txn->second);
      return false;
    }
  }
  if (const PinGlobalStatus cur_st = QueryPinGlobalStatus(pid, cand_id);
      !FindPin(cand_id) && !cur_st.pending_removed && !cur_st.retired &&
      PinTxnHelpers::HasPendingReplacementVer(pid, cand_id,
                                              cached_profile_snapshot_ver_)) {
    if (was_empty) {
      batch->seen.insert(cand_id);
      batch->held.insert(cand_id);
    } else {
      hold_and_save();
    }
    return false;
  }
  if (was_empty) {
    pl->pin_id = std::move(cand_id);
  }
  if (pl->failed_create_pin_id == pl->pin_id &&
      pl->failed_create_store_ver == cached_store_ver_ &&
      pl->failed_create_loc_edit_gen == pl->loc_edit_gen) {
    hold_and_save();
    return false;
  }
  if (pl->bind_gen == 0) {
    pl->bind_gen = AllocPinGen();
  }
  const uint64_t create_gen = AllocPinGen();
  auto& txn = ProfilePinTxns()[{pid, pl->pin_id}];
  if (!txn.BeginCreate(create_gen, pl->bind_gen, pl->loc_edit_gen, false)) {
    queue_waiter(txn);
    return false;
  }
  base::DictValue fresh;
  fresh.Set("id", pl->pin_id);
  fresh.Set("url", pl->pinned_url);
  fresh.Set("spaceId", persist_space);
  fresh.Set("folderId", pl->folder_id);
  const std::string title_str(saved_title);
  if (!title_str.empty()) {
    fresh.Set("title", title_str);
  }
  pin_title_state_[{pid, pl->pin_id}].BeginCreateTitle(create_gen, title_str);
  batch->made_entries.emplace_back(
      pl->pin_id, pl->pinned_url, title_str, create_gen, tab_id,
      pl->user_pin_intent_gen, pl->bind_gen, pl->loc_edit_gen);
  cached_pins_.Append(fresh.Clone());
  batch->made.Append(std::move(fresh));
  return true;
}

void ZanInvarSidebar::FinishAutoTitleWrite(const std::string& profile_id,
                                           const std::string& pin_id,
                                           const std::string& expected_url,
                                           const std::string& title,
                                           uint64_t gen,
                                           bool ok,
                                           uint64_t ver,
                                           const base::DictValue& applied) {
  auto it = pin_title_state_.find({profile_id, pin_id});
  if (it == pin_title_state_.end()) {
    return;
  }
  const AutoTitleWriteOutcome out = ApplyAutoTitleWriteResult(
      it->second, gen, ok, ver, cached_store_ver_, pin_id, expected_url, title,
      applied, FindCachedPinMutable(profile_id, pin_id));
  if (out.erase_title_state_and_resync) {
    pin_title_state_.erase(it);
    SchedulePinSync();
  }
  if (out.schedule_snapshot) {
    ScheduleCoalescedSnapshot();
  }
}

void ZanInvarSidebar::SettlePinCreateBatch(
    base::WeakPtr<ZanInvarSidebar> self,
    const std::string& profile_id,
    uintptr_t origin_id,
    const std::vector<MadePinEntry>& entries,
    bool ok,
    uint64_t ver,
    const std::string& err,
    const base::DictValue& applied) {
  const ParsedCreateBatchApplied parsed = ParseCreateBatchApplied(ok, applied);
  struct WaiterWake {
    std::string pin_id;
    std::vector<PinWaiterRef> waiters;
    bool refresh_store = false;
  };
  struct MintedSwitch {
    std::string new_id;
    std::string url;
    std::string persist_space;
    std::string folder_id;
  };
  std::vector<std::string> deferred_removes;
  std::vector<WaiterWake> waiter_wakes;
  std::map<std::string, MintedSwitch> minted_switches;
  std::vector<std::pair<int, uint64_t>> to_unpin;
  bool need_resync = false;
  bool need_snapshot = false;
  for (const MadePinEntry& entry : entries) {
    auto txn_it = ProfilePinTxns().find({profile_id, entry.pin_id});
    if (txn_it == ProfilePinTxns().end()) continue;
    const bool inserted = ok && parsed.inserted_ids.contains(entry.pin_id);
    const base::DictValue* disk_pin = nullptr;
    if (ok) {
      disk_pin = FindPinDictInAppliedList(applied, "__existing_pinnedTabs",
                                          entry.pin_id);
      if (!disk_pin) {
        disk_pin =
            FindPinDictInAppliedList(applied, "pinnedTabs", entry.pin_id);
      }
    }
    const bool existing_matches_initial =
        DoesDiskPinMatchInitialCreate(disk_pin, entry.url, entry.title);
    const bool rejected_skip =
        ok && !inserted && !disk_pin && parsed.skipped_ids.contains(entry.pin_id);
    PinCreateRejectReason reject_reason = PinCreateRejectReason::kNone;
    if (rejected_skip) {
      reject_reason = parsed.tombstoned_ids.contains(entry.pin_id)
                          ? PinCreateRejectReason::kTombstoned
                          : PinCreateRejectReason::kInvalidLocation;
    }
    uint64_t cur_bind_gen = 0;
    uint64_t cur_loc_gen = 0;
    bool cur_loc_valid = false;
    if (self && entry.tab_id > 0) {
      if (const TabPlacement* cur_pl =
              self->FindTabPlacement(profile_id, entry.tab_id)) {
        cur_bind_gen = cur_pl->bind_gen;
        cur_loc_gen = cur_pl->loc_edit_gen;
        const PersistSpaceResult cur_res =
            self->ResolvePersistSpaceState(profile_id, cur_pl->space_id);
        cur_loc_valid = cur_res.status == PersistSpaceStatus::kPending ||
                        cur_pl->space_id.empty() ||
                        cur_res.space_id == cur_pl->space_id ||
                        cur_res.space_id.empty();
      }
    }
    const PinCreateFinish res = txn_it->second.DecideCreateFinish({
        .gen = entry.gen,
        .ok = ok,
        .inserted = inserted,
        .initial_title = entry.title,
        .existing_matches_initial = existing_matches_initial,
        .reject_reason = reject_reason,
        .has_user_intent = entry.user_pin_intent_gen != 0,
        .current_bind_gen = cur_bind_gen,
        .current_loc_edit_gen = cur_loc_gen,
        .current_location_valid = cur_loc_valid,
    });
    if (!txn_it->second.IsBusy()) {
      auto extracted =
          TakePinWaiters({profile_id, entry.pin_id}, ok ? 0 : entry.bind_gen);
      if (res.wake_waiters && !extracted.empty()) {
        waiter_wakes.push_back(
            {entry.pin_id, std::move(extracted), res.reconcile_existing});
      }
      if (txn_it->second.queued_waiter_bind_gens.empty()) {
        ProfilePinTxns().erase(txn_it);
      }
    }
    if (res.send_deferred_remove) {
      if (RevocableCancelCreates().erase({profile_id, entry.pin_id}) > 0 &&
          disk_pin) {
        RecordForgottenPinGlobal(profile_id, entry.pin_id, disk_pin->Clone());
      }
      if (self && self->cached_favorites_profile_id_ == profile_id) {
        self->pin_title_state_.erase({profile_id, entry.pin_id});
        EraseCachedPinById(self->cached_pins_, entry.pin_id);
        need_snapshot = true;
      }
      deferred_removes.push_back(entry.pin_id);
      continue;
    }
    if (ok && disk_pin && !res.send_deferred_remove && ver > 0) {
      PinTxnHelpers::RecordConfirmedReplacementVer(profile_id, entry.pin_id,
                                                   *disk_pin, ver);
    }
    RevocableCancelCreates().erase({profile_id, entry.pin_id});
    if (!self) continue;
    if (!ok && entry.tab_id > 0) {
      if (TabPlacement* fail_pl =
              self->FindTabPlacement(profile_id, entry.tab_id);
          fail_pl && fail_pl->bind_gen == entry.bind_gen &&
          fail_pl->pin_id == entry.pin_id) {
        fail_pl->failed_create_pin_id = entry.pin_id;
        fail_pl->failed_create_store_ver = self->cached_store_ver_;
        fail_pl->failed_create_loc_edit_gen = entry.loc_edit_gen;
        if (fail_pl->loc_edit_gen != entry.loc_edit_gen) {
          need_resync = true;
        }
      }
    }
    if (auto tit = self->pin_title_state_.find({profile_id, entry.pin_id});
        tit != self->pin_title_state_.end()) {
      tit->second.FinishCreateTitle(entry.gen, ok, inserted, entry.title,
                                    existing_matches_initial,
                                    rejected_skip || res.remove_cached_pin);
    }
    if (ok && !res.mint_fresh_id && !res.retry_with_new_location &&
        entry.tab_id > 0 && entry.user_pin_intent_gen != 0) {
      if (TabPlacement* intent_pl =
              self->FindTabPlacement(profile_id, entry.tab_id);
          intent_pl &&
          intent_pl->user_pin_intent_gen == entry.user_pin_intent_gen) {
        intent_pl->user_pin_intent_gen = 0;
      }
    }
    const PinGlobalStatus st = QueryPinGlobalStatus(profile_id, entry.pin_id);
    if (res.remove_cached_pin) {
      if (self->cached_favorites_profile_id_ == profile_id) {
        EraseCachedPinById(self->cached_pins_, entry.pin_id);
      }
      self->pin_title_state_.erase({profile_id, entry.pin_id});
      if (rejected_skip && entry.tab_id > 0) {
        if (TabPlacement* pl = self->FindTabPlacement(profile_id, entry.tab_id);
            pl && pl->pin_id == entry.pin_id &&
            pl->bind_gen == entry.bind_gen) {
          if (res.retry_with_new_location) {
            pl->pin_synced = false;
            need_resync = true;
          } else if (res.mint_fresh_id &&
                     pl->user_pin_intent_gen == entry.user_pin_intent_gen) {
            const std::string p_sp =
                self->PersistSpaceIdForProfile(profile_id, pl->space_id);
            const std::string minted = PinTxnHelpers::ResolveOrMintReplacement(
                *self, profile_id, entry.pin_id, entry.url, p_sp, pl->folder_id,
                [&](const std::string& cand) {
                  if (auto p_it =
                          self->tab_placements_by_profile_.find(profile_id);
                      p_it != self->tab_placements_by_profile_.end()) {
                    for (const auto& [other_tid, other_pl] : p_it->second) {
                      if (other_tid != entry.tab_id &&
                          other_pl.pin_id == cand && !other_pl.pin_removed) {
                        return true;
                      }
                    }
                  }
                  return false;
                });
            pl->ResetPinBindingKeepIntent(AllocPinGen(), minted);
            minted_switches[entry.pin_id] = {minted, entry.url, p_sp,
                                             pl->folder_id};
            need_resync = true;
          } else {
            to_unpin.push_back(
                {entry.tab_id, pl->ClearPinBinding(AllocPinGen())});
          }
        }
        need_snapshot = true;
      }
    } else if (inserted && disk_pin &&
               self->cached_favorites_profile_id_ == profile_id &&
               !self->FindCachedPinMutable(profile_id, entry.pin_id) &&
               !st.delete_in_flight && !st.pending_removed) {
      self->cached_pins_.Append(disk_pin->Clone());
    } else if (res.reconcile_existing && disk_pin &&
               self->cached_favorites_profile_id_ == profile_id &&
               !st.delete_in_flight && !st.pending_removed) {
      if (base::DictValue* cached =
              self->FindCachedPinMutable(profile_id, entry.pin_id)) {
        *cached = disk_pin->Clone();
      } else {
        self->cached_pins_.Append(disk_pin->Clone());
      }
      need_snapshot = true;
    }
    if (res.schedule_resync) {
      need_resync = true;
    }
  }
  for (const std::string& rm_id : deferred_removes) {
    SendPinRemoveGlobal(profile_id, rm_id, origin_id,
                        /*is_deferred_create_remove=*/true);
  }
  for (const auto& [tid, exp_bgen] : to_unpin) {
    if (!self) break;
    if (const TabPlacement* cur_pl = self->FindTabPlacement(profile_id, tid);
        cur_pl && cur_pl->bind_gen == exp_bgen && cur_pl->pin_id.empty() &&
        cur_pl->essential_id.empty()) {
      self->UnpinTabAndSave(profile_id, tid);
    }
  }
  for (WaiterWake& wake : waiter_wakes) {
    auto mit = minted_switches.find(wake.pin_id);
    if (mit != minted_switches.end()) {
      std::vector<PinWaiterRef> remaining;
      for (PinWaiterRef& w : wake.waiters) {
        TabPlacement* cur =
            w.sidebar ? w.sidebar->FindTabPlacement(profile_id, w.tab_id)
                      : nullptr;
        const PersistSpaceResult w_sp =
            cur ? w.sidebar->ResolvePersistSpaceState(profile_id, cur->space_id)
                : PersistSpaceResult{};
        if (cur && cur->bind_gen == w.bind_gen && cur->pin_id == wake.pin_id &&
            !cur->pin_removed && cur->pinned_url == mit->second.url &&
            cur->user_pin_intent_gen != 0 &&
            w_sp.status == PersistSpaceStatus::kResolved &&
            w_sp.space_id == mit->second.persist_space &&
            cur->folder_id == mit->second.folder_id &&
            cur->loc_edit_gen == w.loc_edit_gen) {
          cur->ResetPinBindingKeepIntent(AllocPinGen(), mit->second.new_id);
          PinTxnHelpers::SaveWaiterSessionTab(w, profile_id);
          w.sidebar->SchedulePinSync();
        } else {
          remaining.push_back(std::move(w));
        }
      }
      WakePinWaiters(profile_id, wake.pin_id, std::move(remaining),
                     wake.refresh_store);
    } else {
      WakePinWaiters(profile_id, wake.pin_id, std::move(wake.waiters),
                     wake.refresh_store);
    }
  }
  if (!self) return;
  if (!ok) {
    LOG(WARNING) << "SyncPins create failed: " << err;
    self->ShowToastIfActive("Couldn't save pinned tab change");
  }
  if (need_resync) self->SchedulePinSync();
  if (need_snapshot) self->ScheduleCoalescedSnapshot();
}

uint64_t ZanInvarSidebar::GetUnboundCreateBarrierEpoch(const std::string& pid) {
  const auto it = UnboundCreateBarrierEpoch().find(pid);
  return it != UnboundCreateBarrierEpoch().end() ? it->second : 0;
}

uint64_t ZanInvarSidebar::AdvanceUnboundCreateBarrierEpoch(
    const std::string& pid) {
  if (pid.empty()) {
    return 0;
  }
  const uint64_t next = AllocPinGen();
  UnboundCreateBarrierEpoch()[pid] = next;
  return next;
}

void ZanInvarSidebar::RequestCoalescedProfileRead(const std::string& profile_id,
                                                  uint64_t min_epoch) {
  if (profile_id.empty() || GetActiveProfileId() != profile_id) {
    return;
  }
  const uint64_t target =
      (std::max)(min_epoch, GetUnboundCreateBarrierEpoch(profile_id));
  if (pending_profile_read_epoch_ > 0 &&
      pending_read_profile_id_ == profile_id) {
    if (pending_profile_read_epoch_ < target) {
      required_reread_epoch_ = (std::max)(required_reread_epoch_, target);
    }
    return;
  }
  if (cached_favorites_profile_id_ != profile_id ||
      !folders_loaded_for_profile_ || cached_profile_read_epoch_ < target) {
    RefreshSharedStoreState();
  }
}

void ZanInvarSidebar::ResetProfileReadBarrierState() {
  pending_profile_read_epoch_ = 0;
  pending_read_profile_id_.clear();
  cached_profile_read_epoch_ = 0;
  required_reread_epoch_ = 0;
}

bool ZanInvarSidebar::SettleProfileReadBarrier(const std::string& profile_id,
                                               uint64_t read_started_epoch,
                                               uint64_t queued_reread_epoch,
                                               bool folders_loaded,
                                               bool* out_schedule_sync) {
  if (!folders_loaded) {
    return DecideProfileReadFollowup(/*folders_loaded=*/false,
                                     queued_reread_epoch,
                                     cached_profile_read_epoch_, 0)
        .trigger_followup_read;
  }
  const uint64_t barrier = GetUnboundCreateBarrierEpoch(profile_id);
  const bool was_below_barrier =
      ShouldBlockUnboundCreate(cached_profile_read_epoch_, barrier);
  cached_profile_read_epoch_ =
      (std::max)(cached_profile_read_epoch_, read_started_epoch);
  bool verify_settled = false;
  if (!ShouldBlockUnboundCreate(cached_profile_read_epoch_, barrier)) {
    for (auto it = pins_pending_verify_.begin();
         it != pins_pending_verify_.end();) {
      if (it->first == profile_id) {
        it = pins_pending_verify_.erase(it);
        verify_settled = true;
      } else {
        ++it;
      }
    }
  }
  const uint64_t cur_barrier = GetUnboundCreateBarrierEpoch(profile_id);
  const ProfileReadFollowupDecision followup = DecideProfileReadFollowup(
      /*folders_loaded=*/true, queued_reread_epoch, cached_profile_read_epoch_,
      cur_barrier);
  if (out_schedule_sync &&
      (verify_settled ||
       (was_below_barrier &&
        !ShouldBlockUnboundCreate(cached_profile_read_epoch_, cur_barrier)))) {
    *out_schedule_sync = true;
  }
  return followup.trigger_followup_read;
}

void ZanInvarSidebar::OnGlobalPinRemoveFailed(const std::string& profile_id,
                                              const std::string& pin_id,
                                              uint64_t fail_epoch) {
  if (GetActiveProfileId() != profile_id) {
    return;
  }
  pins_pending_verify_.insert({profile_id, pin_id});
  const bool same_cached = cached_favorites_profile_id_ == profile_id;
  if (same_cached && !IsPinTxnBusy(profile_id, pin_id)) {
    pin_title_state_.erase({profile_id, pin_id});
  }
  base::WeakPtr<ZanInvarSidebar> weak = weak_factory_.GetWeakPtr();
  RequestCoalescedProfileRead(profile_id, fail_epoch);
  if (weak && same_cached && GetActiveProfileId() == profile_id &&
      cached_favorites_profile_id_ == profile_id) {
    ShowToastIfActive("Couldn't remove pinned tab");
  }
}

void ZanInvarSidebar::OnProfileDeletedPinCleanup(const std::string& profile_id,
                                                 bool clear_global) {
  for (auto pit = pin_title_state_.begin(); pit != pin_title_state_.end();) {
    pit = (pit->first.first == profile_id) ? pin_title_state_.erase(pit)
                                           : std::next(pit);
  }
  for (auto rit = pending_revived_pins_.begin();
       rit != pending_revived_pins_.end();) {
    rit = (rit->first.first == profile_id) ? pending_revived_pins_.erase(rit)
                                           : std::next(rit);
  }
  for (auto dit = deferred_revive_pins_.begin();
       dit != deferred_revive_pins_.end();) {
    dit = (dit->first.first == profile_id) ? deferred_revive_pins_.erase(dit)
                                           : std::next(dit);
  }
  for (auto vit = pins_pending_verify_.begin();
       vit != pins_pending_verify_.end();) {
    vit = (vit->first == profile_id) ? pins_pending_verify_.erase(vit)
                                     : std::next(vit);
  }
  if (clear_global) {
    ClearGlobalPinStateForProfile(profile_id);
  }
  if (profile_id == GetActiveProfileId() ||
      profile_id == cached_favorites_profile_id_ ||
      profile_id == pending_read_profile_id_) {
    cached_store_ver_ = 0;
    cached_profile_snapshot_ver_ = 0;
    ResetProfileReadBarrierState();
  }
}

void ZanInvarSidebar::ReconcilePinFoldersAfterRead(
    const std::string& profile_id,
    const std::map<std::string, std::string>& folder_spaces) {
  auto p_it = tab_placements_by_profile_.find(profile_id);
  if (p_it == tab_placements_by_profile_.end()) {
    return;
  }
  for (auto& [tid, pl] : p_it->second) {
    if (pl.folder_id.empty() && !pl.pin_folder.empty()) {
      const base::DictValue* disk_pin =
          !pl.pin_id.empty() ? FindPin(pl.pin_id) : nullptr;
      if (ShouldClearPinFolderAfterRead(pl.pin_folder, pl.pin_space,
                                        folder_spaces, disk_pin)) {
        pl.pin_folder.clear();
      }
    }
  }
}

PinReconciler& GlobalPinReconciler() {
  static base::NoDestructor<PinReconciler> reconciler;
  return *reconciler;
}

std::set<PinKey>& ReconcilerRetiredPinIds() {
  static base::NoDestructor<std::set<PinKey>> ids;
  return *ids;
}

uint64_t AllocProfileReadEpoch(const std::string& profile_id,
                               uint64_t min_epoch) {
  if (profile_id.empty()) {
    return 0;
  }
  uint64_t& cur = ProfileReadEpochs()[profile_id];
  if (cur == UINT64_MAX) {
    return 0;
  }
  uint64_t next = ZanInvarSidebar::AllocPinGen();
  if (next <= cur) {
    next = cur + 1;
  }
  if (next < min_epoch) {
    next = min_epoch;
  }
  cur = next;
  NoteReservedProfileReadEpoch(profile_id, next);
  return next;
}

std::optional<uint64_t> LastStartedProfileReadEpoch(
    const std::string& profile_id) {
  auto it = ProfileReadEpochs().find(profile_id);
  if (it == ProfileReadEpochs().end() || it->second == 0) {
    return std::nullopt;
  }
  return it->second;
}

uint64_t NextRequiredReadbackEpoch(const std::string& profile_id) {
  if (profile_id.empty()) {
    return 0;
  }
  auto it = ProfileReadEpochs().find(profile_id);
  const uint64_t cur = it != ProfileReadEpochs().end() ? it->second : 0;
  if (cur == UINT64_MAX) {
    return 0;
  }
  const uint64_t next = cur + 1;
  NoteReservedProfileReadEpoch(profile_id, next);
  return next;
}

void RecordPinSnapshot(const std::string& profile_id,
                       const std::string& pin_id,
                       base::DictValue snapshot) {
  if (profile_id.empty() || pin_id.empty()) {
    return;
  }
  PinSnapshots()[{profile_id, pin_id}] = std::move(snapshot);
  for (const std::string& evicted :
       RecordBoundedPinSnapshot(PinSnapshotOrder()[profile_id], pin_id)) {
    PinSnapshots().erase({profile_id, evicted});
  }
}

void ErasePinSnapshot(const std::string& profile_id,
                      const std::string& pin_id) {
  PinSnapshots().erase({profile_id, pin_id});
  if (auto it = PinSnapshotOrder().find(profile_id);
      it != PinSnapshotOrder().end()) {
    std::erase(it->second, pin_id);
  }
}

bool HasPinSnapshot(const std::string& profile_id,
                    const std::string& pin_id) {
  auto it = PinSnapshots().find({profile_id, pin_id});
  return it != PinSnapshots().end() && !it->second.empty();
}

void RecordPinUndoReceipt(const std::string& profile_id,
                          const std::string& pin_id,
                          PinTombstoneStamp stamp) {
  if (profile_id.empty() || pin_id.empty() || !stamp.IsValid()) {
    return;
  }
  PinUndoReceipts()[{profile_id, pin_id}] = stamp;
  for (const std::string& evicted :
       RecordBoundedPinSnapshot(PinUndoReceiptOrder()[profile_id], pin_id)) {
    PinUndoReceipts().erase({profile_id, evicted});
  }
}

void ErasePinUndoReceipt(const std::string& profile_id,
                         const std::string& pin_id) {
  PinUndoReceipts().erase({profile_id, pin_id});
  if (auto it = PinUndoReceiptOrder().find(profile_id);
      it != PinUndoReceiptOrder().end()) {
    std::erase(it->second, pin_id);
  }
}

std::optional<PinTombstoneStamp> FindPinUndoReceipt(
    const std::string& profile_id,
    const std::string& pin_id) {
  auto it = PinUndoReceipts().find({profile_id, pin_id});
  if (it == PinUndoReceipts().end() || !it->second.IsValid()) {
    return std::nullopt;
  }
  return it->second;
}

void MarkPendingRemoveUndo(const std::string& profile_id,
                           const std::string& pin_id,
                           uint64_t op_gen) {
  GlobalPinRemoveUndoTracker().MarkOp(profile_id, pin_id, op_gen);
}

void SetDeferredRemoveUndo(const std::string& profile_id,
                           const std::string& pin_id,
                           bool save_undo) {
  GlobalPinRemoveUndoTracker().SetDeferred(profile_id, pin_id, save_undo);
}

void ClearDeferredRemoveUndo(const std::string& profile_id,
                             const std::string& pin_id) {
  GlobalPinRemoveUndoTracker().ClearDeferred(profile_id, pin_id);
}

bool HasPendingRemoveUndo(const std::string& profile_id,
                          const std::string& pin_id) {
  return GlobalPinRemoveUndoTracker().HasPending(profile_id, pin_id);
}

void BeginProfileSpaceMigration(const std::string& profile_id) {
  if (!profile_id.empty()) {
    ++ActiveProfileSpaceMigrations()[profile_id];
  }
}

void EndProfileSpaceMigration(const std::string& profile_id) {
  auto it = ActiveProfileSpaceMigrations().find(profile_id);
  if (it == ActiveProfileSpaceMigrations().end()) {
    return;
  }
  if (--it->second <= 0) {
    ActiveProfileSpaceMigrations().erase(it);
  }
}

bool HasActiveProfileSpaceMigration(const std::string& profile_id) {
  auto it = ActiveProfileSpaceMigrations().find(profile_id);
  return it != ActiveProfileSpaceMigrations().end() && it->second > 0;
}

bool HasActivePinWorkInProfile(const std::string& profile_id) {
  return !GlobalPinReconciler().ActivePinIdsForProfile(profile_id).empty();
}

bool IsPinManaged(const std::string& profile_id, const std::string& pin_id) {
  return GlobalPinReconciler().IsKeyManaged(profile_id, pin_id);
}

bool IsPinRemoveInFlight(const std::string& profile_id,
                         const std::string& pin_id) {
  return GlobalPinReconciler().IsInflight(profile_id, pin_id,
                                          PinInflightOp::kRemove);
}

bool IsPinSuppressedByReconciler(const std::string& profile_id,
                                 const std::string& pin_id) {
  if (IsPinRemoveInFlight(profile_id, pin_id)) {
    return true;
  }
  return ReconcilerRetiredPinIds().contains({profile_id, pin_id}) &&
         GlobalPinReconciler().IsAwaitingReadback(profile_id, pin_id);
}

bool DispatchBackgroundProfileRead(const std::string& profile_id,
                                   uint64_t min_epoch) {
  auto* store = ZanSharedStore::GetInstance();
  if (!store || profile_id.empty() ||
      !ZanSharedStore::IsSafeProfileId(profile_id)) {
    return false;
  }
  NoteReservedProfileReadEpoch(profile_id, min_epoch);
  if (GlobalBgReadCoalescer().CoalesceIfInflight(profile_id, min_epoch)) {
    return true;
  }
  const uint64_t read_epoch = AllocProfileReadEpoch(profile_id, min_epoch);
  if (read_epoch == 0) {
    return false;
  }
  GlobalBgReadCoalescer().MarkInflight(profile_id, read_epoch);
  store->ReadState(
      profile_id,
      base::BindOnce(
          [](std::string pid, uint64_t started_epoch, base::DictValue state) {
            const uint64_t rerun_epoch = GlobalBgReadCoalescer().Complete(pid);
            const std::string* raw_status = state.FindString("profileStatus");
            const std::string status =
                raw_status ? *raw_status : std::string("error");
            ZanInvarSidebar::FeedPinReconcilerReadback(
                pid, started_epoch, status, state.FindDict("profile"));
            if (rerun_epoch > started_epoch &&
                (HasActivePinWorkInProfile(pid) ||
                 HasPendingReceiptVerify(pid))) {
              DispatchBackgroundProfileRead(pid, rerun_epoch);
            }
          },
          profile_id, read_epoch));
  return true;
}

bool ZanInvarSidebar::IsProfileWritableForPinReconcile(
    const std::string& profile_id) {
  return ZanSharedStore::GetInstance() &&
         ZanSharedStore::IsSafeProfileId(profile_id) &&
         !HasActiveProfileSpaceMigration(profile_id) &&
         GlobalProfileMigrationGate().IsWritable(profile_id);
}

void ZanInvarSidebar::ExecutePinReconcileActions(
    const std::vector<PinReconcileAction>& actions) {
  for (const PinReconcileAction& act : actions) {
    switch (act.kind) {
      case PinReconcileActionKind::kNone:
        break;
      case PinReconcileActionKind::kUpsert:
        PinTxnHelpers::DispatchUpsertAction(act);
        break;
      case PinReconcileActionKind::kRemove:
        PinTxnHelpers::DispatchRemoveAction(act);
        break;
      case PinReconcileActionKind::kRequestReadback:
        PinTxnHelpers::DispatchReadbackAction(act);
        break;
      case PinReconcileActionKind::kFlushWaiters:
        PinTxnHelpers::HandleFlushWaiters(act);
        break;
      case PinReconcileActionKind::kRotatePinId:
        PinTxnHelpers::HandleRotatePinId(act);
        break;
      case PinReconcileActionKind::kMarkVerify:
        PinTxnHelpers::HandleMarkVerify(act);
        break;
    }
  }
}

void ZanInvarSidebar::FeedPinReconcilerReadback(
    const std::string& profile_id,
    uint64_t read_started_epoch,
    const std::string& profile_status,
    const base::DictValue* prof_dict) {
  const std::vector<std::string> active_ids =
      GlobalPinReconciler().ActivePinIdsForProfile(profile_id);
  if (active_ids.empty() && !HasPendingReceiptVerify(profile_id)) {
    return;
  }
  const bool read_ok =
      (profile_status == "ok" || profile_status == "not_found");
  std::map<std::string, PinLocation> disk_locs;
  std::map<std::string, PinTombstoneAccum> tomb_accums;
  if (read_ok && prof_dict) {
    if (const base::ListValue* pins = prof_dict->FindList("pinnedTabs")) {
      for (const base::Value& v : *pins) {
        const base::DictValue* d = v.GetIfDict();
        const std::string* id = d ? d->FindString("id") : nullptr;
        if (id && !id->empty()) {
          disk_locs[*id] = PinLocationFromDict(*d);
        }
      }
    }
    if (const base::DictValue* st = prof_dict->FindDict("syncTombstones")) {
      if (const base::ListValue* tl = st->FindList("pinnedTabs")) {
        for (const base::Value& tv : *tl) {
          const base::DictValue* td = tv.GetIfDict();
          const std::string* tid = td ? td->FindString("id") : nullptr;
          if (!tid || tid->empty()) {
            continue;
          }
          const std::optional<double> del = td->FindDouble("deleted_at_ms");
          const std::optional<double> upd = td->FindDouble("updated_at_ms");
          AccumulatePinTombstoneRow(tomb_accums[*tid], del.has_value(),
                                    del.value_or(0.0),
                                    td->contains("updated_at_ms"),
                                    upd.has_value(), upd.value_or(0.0));
        }
      }
    }
  }
  auto eval_disk_tomb = [&](const std::string& id, bool present,
                            const std::optional<PinTombstoneStamp>& rcpt) {
    const auto tit = tomb_accums.find(id);
    const bool has_tomb =
        tit != tomb_accums.end() && tit->second.has_positive_del;
    const std::optional<PinTombstoneStamp> unique =
        tit != tomb_accums.end() ? tit->second.unique_valid : std::nullopt;
    return EvaluateReadbackTombstone(read_ok, present, has_tomb, unique, rcpt);
  };
  const bool writable = IsProfileWritableForPinReconcile(profile_id);
  for (const std::string& id : active_ids) {
    const std::optional<uint64_t> fence =
        LastStartedProfileReadEpoch(profile_id);
    const auto loc_it = disk_locs.find(id);
    const bool present = read_ok && loc_it != disk_locs.end();
    const ReadbackTombstoneEval eval =
        eval_disk_tomb(id, present, FindPinUndoReceipt(profile_id, id));
    std::optional<PinLocation> loc;
    if (present) {
      loc = loc_it->second;
    }
    auto actions = GlobalPinReconciler().OnReadbackCompleted(
        profile_id, id, read_ok, read_started_epoch, present, loc, writable,
        writable ? AllocPinGen() : 0, NextRequiredReadbackEpoch(profile_id),
        eval.disk_tombstoned, fence);
    if (!actions.empty()) {
      if (eval.clear_stale_receipt) {
        ErasePinUndoReceipt(profile_id, id);
      }
      if (eval.disk_tombstoned || present) {
        ErasePinSnapshot(profile_id, id);
      }
    }
    ExecutePinReconcileActions(actions);
  }
  if (read_ok) {
    auto& verify_map = ReceiptVerifyMinEpochs();
    bool schedule_retry_sync = false;
    auto live = CollectLiveSidebars();
    for (auto it = verify_map.begin(); it != verify_map.end();) {
      if (it->first.first != profile_id ||
          read_started_epoch < it->second.min_epoch) {
        ++it;
        continue;
      }
      const std::string id = it->first.second;
      ReceiptVerifyEntry entry = std::move(it->second);
      it = verify_map.erase(it);
      const std::optional<PinTombstoneStamp> cur_receipt =
          FindPinUndoReceipt(profile_id, id);
      if (!MatchesUndoReceiptStamp(cur_receipt, entry.stamp)) {
        continue;
      }
      const bool present = disk_locs.contains(id);
      const ReadbackTombstoneEval eval =
          eval_disk_tomb(id, present, cur_receipt);
      if (present || eval.clear_stale_receipt) {
        ErasePinUndoReceipt(profile_id, id);
      }
      if (eval.disk_tombstoned || present) {
        ErasePinSnapshot(profile_id, id);
      }
      if (!present && !eval.disk_tombstoned && eval.clear_stale_receipt) {
        for (const PinHolderState& h : entry.holders) {
          base::WeakPtr<ZanInvarSidebar> sb =
              PinTxnHelpers::FindLiveSidebarWeakById(live, h.sidebar_id);
          TabPlacement* pl =
              sb ? sb->FindTabPlacement(profile_id, h.tab_id) : nullptr;
          if (pl && pl->bind_gen == h.bind_gen && pl->pin_id == id &&
              pl->loc_edit_gen == entry.target_move_seq &&
              pl->failed_create_pin_id == id) {
            pl->failed_create_pin_id.clear();
            pl->failed_create_store_ver = 0;
            pl->failed_create_loc_edit_gen = 0;
          }
        }
        schedule_retry_sync = true;
      } else if (!present && !eval.disk_tombstoned &&
                 !eval.clear_stale_receipt &&
                 IsProfileWritableForPinReconcile(profile_id)) {
        PinTxnHelpers::LatchFailedCreateForHolders(
            profile_id, id, entry.target_move_seq, entry.holders);
      }
    }
    if (schedule_retry_sync) {
      for (const auto& sb : live) {
        if (sb && sb->GetActiveProfileId() == profile_id) {
          sb->SchedulePinSync();
        }
      }
    }
  } else {
    auto& verify_map = ReceiptVerifyMinEpochs();
    std::vector<std::pair<std::string, ReceiptVerifyEntry>> failed_entries;
    std::vector<std::string> newly_retried_ids;
    uint64_t retry_epoch = 0;
    for (auto it = verify_map.begin(); it != verify_map.end();) {
      if (it->first.first != profile_id ||
          read_started_epoch < it->second.min_epoch) {
        ++it;
        continue;
      }
      if (!MatchesUndoReceiptStamp(
              FindPinUndoReceipt(profile_id, it->first.second),
              it->second.stamp)) {
        it = verify_map.erase(it);
        continue;
      }
      if (!it->second.retried) {
        const uint64_t next_ep = NextRequiredReadbackEpoch(profile_id);
        if (next_ep != 0) {
          it->second.retried = true;
          it->second.min_epoch = next_ep;
          newly_retried_ids.push_back(it->first.second);
          if (next_ep > retry_epoch) {
            retry_epoch = next_ep;
          }
          ++it;
          continue;
        }
      }
      failed_entries.emplace_back(it->first.second, std::move(it->second));
      it = verify_map.erase(it);
    }
    if (retry_epoch != 0 &&
        !DispatchBackgroundProfileRead(profile_id, retry_epoch)) {
      for (const std::string& id : newly_retried_ids) {
        if (auto it = verify_map.find({profile_id, id});
            it != verify_map.end()) {
          failed_entries.emplace_back(id, std::move(it->second));
          verify_map.erase(it);
        }
      }
    }
    for (const auto& [id, entry] : failed_entries) {
      if (!MatchesUndoReceiptStamp(FindPinUndoReceipt(profile_id, id),
                                   entry.stamp)) {
        continue;
      }
      LOG(WARNING) << "Pin undo receipt verification read failed for " << id;
      if (IsProfileWritableForPinReconcile(profile_id)) {
        PinTxnHelpers::LatchFailedCreateForHolders(
            profile_id, id, entry.target_move_seq, entry.holders);
      }
    }
  }
}

}  // namespace zan
