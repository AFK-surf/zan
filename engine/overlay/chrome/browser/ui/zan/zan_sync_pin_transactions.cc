#include "chrome/browser/ui/zan/zan_sync_pin_transactions.h"

#include <array>
#include <deque>
#include <iterator>
#include <utility>

#include "base/no_destructor.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/uuid.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"

namespace zan {
namespace {

std::map<std::string, std::deque<std::string>>& TombstoneReplacementOrder() {
  static base::NoDestructor<std::map<std::string, std::deque<std::string>>> ord;
  return *ord;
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

std::map<PinKey, PinReplacement>& TombstoneReplacements() {
  static base::NoDestructor<std::map<PinKey, PinReplacement>> reps;
  return *reps;
}

std::set<PinKey>& RevocableCancelCreates() {
  static base::NoDestructor<std::set<PinKey>> cancels;
  return *cancels;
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
  auto it = TombstoneReplacements().find({profile_id, old_pin_id});
  if (it != TombstoneReplacements().end() && it->second.url == url &&
      it->second.persist_space == persist_space &&
      it->second.folder_id == folder_id &&
      is_live_or_busy(it->second.new_id)) {
    auto& ord = TombstoneReplacementOrder()[profile_id];
    std::erase(ord, old_pin_id);
    ord.push_back(old_pin_id);
    if (!is_locally_occupied(it->second.new_id)) {
      return it->second.new_id;
    }
    return base::Uuid::GenerateRandomV4().AsLowercaseString();
  }
  const std::string minted = base::Uuid::GenerateRandomV4().AsLowercaseString();
  TombstoneReplacements()[{profile_id, old_pin_id}] = PinReplacement(
      minted, url, persist_space, folder_id);
  for (const std::string& evicted : RecordBoundedPinSnapshot(
           TombstoneReplacementOrder()[profile_id], old_pin_id)) {
    TombstoneReplacements().erase({profile_id, evicted});
  }
  return minted;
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
  erase_pid(TombstoneReplacements());
  TombstoneReplacementOrder().erase(profile_id);
  for (auto it = RevocableCancelCreates().begin();
       it != RevocableCancelCreates().end();) {
    it = (it->first == profile_id) ? RevocableCancelCreates().erase(it)
                                   : std::next(it);
  }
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

}  // namespace zan
