#include "chrome/browser/ui/zan/zan_sync_pin_transactions.h"

#include <array>
#include <deque>
#include <iterator>
#include <utility>

#include "base/location.h"
#include "base/logging.h"
#include "base/no_destructor.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/task/sequenced_task_runner.h"
#include "base/uuid.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/tabs/tab_enums.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/zan/zan_essentials_policy.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "chrome/browser/ui/zan/zan_profile_gate.h"
#include "chrome/browser/ui/zan/zan_tab_meta.h"
#include "chrome/browser/ui/zan/zan_window_group.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/web_contents.h"

namespace zan {
namespace {

bool SidebarHasRegularProfile(const ZanInvarSidebar* sb) {
  if (!sb) {
    return false;
  }
  BrowserWindowInterface* active = sb->GetActiveBrowser();
  Profile* prof = active ? active->GetProfile() : nullptr;
  return prof && !prof->IsOffTheRecord() && !prof->IsGuestSession();
}

bool SidebarMatchesRegularProfile(const ZanInvarSidebar* sb,
                                  const std::string& profile_id) {
  return !profile_id.empty() && SidebarHasRegularProfile(sb) &&
         sb->GetActiveProfileId() == profile_id;
}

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

std::string PinUrlFromDict(const base::DictValue& dict) {
  const std::string* url = dict.FindString("url");
  return url ? *url : std::string();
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

std::map<PinKey, std::vector<PinReplacement>>& TombstoneReplacements() {
  static base::NoDestructor<std::map<PinKey, std::vector<PinReplacement>>> reps;
  return *reps;
}

std::map<std::string, uint64_t>& UnboundCreateBarrierEpoch() {
  static base::NoDestructor<std::map<std::string, uint64_t>> epochs;
  return *epochs;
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

struct DeferredMigrationDelete {
  std::string url;
  std::string origin_space_id;
  bool save_undo = false;
  std::optional<base::DictValue> undo_snapshot;
};

std::map<PinKey, DeferredMigrationDelete>& DeferredMigrationDeletes() {
  static base::NoDestructor<std::map<PinKey, DeferredMigrationDelete>> m;
  return *m;
}

bool HasDeferredMigrationDelete(const std::string& profile_id,
                                const std::string& pin_id) {
  return DeferredMigrationDeletes().contains({profile_id, pin_id});
}

bool HasAnyDeferredMigrationDelete(const std::string& profile_id) {
  if (profile_id.empty()) {
    return false;
  }
  for (const auto& [k, _] : DeferredMigrationDeletes()) {
    if (k.first == profile_id) {
      return true;
    }
  }
  return false;
}

std::map<RestoreTabKey, std::vector<HandOffTicket>>& PendingHandOffTickets() {
  static base::NoDestructor<std::map<RestoreTabKey, std::vector<HandOffTicket>>>
      m;
  return *m;
}

std::string EffectiveSpaceProfileId(const base::DictValue& sp) {
  if (const std::string* pid = sp.FindString("profileId");
      pid && !pid->empty()) {
    return *pid;
  }
  return "Default";
}

std::map<std::string, PinTombstoneAccum> ParsePinTombstonesFromDict(
    const base::DictValue* prof_dict) {
  std::map<std::string, PinTombstoneAccum> tomb_accums;
  const base::DictValue* st =
      prof_dict ? prof_dict->FindDict("syncTombstones") : nullptr;
  const base::ListValue* tl = st ? st->FindList("pinnedTabs") : nullptr;
  if (!tl) {
    return tomb_accums;
  }
  for (const base::Value& tv : *tl) {
    const base::DictValue* td = tv.GetIfDict();
    const std::string* tid = td ? td->FindString("id") : nullptr;
    if (!tid || tid->empty()) {
      continue;
    }
    const std::optional<double> del = td->FindDouble("deleted_at_ms");
    const std::optional<double> upd = td->FindDouble("updated_at_ms");
    AccumulatePinTombstoneRow(tomb_accums[*tid], del.has_value(),
                              del.value_or(0.0), td->contains("updated_at_ms"),
                              upd.has_value(), upd.value_or(0.0));
  }
  return tomb_accums;
}

PinRestoreStateMachine& GlobalPinRestoreSM() {
  static base::NoDestructor<PinRestoreStateMachine> sm;
  return *sm;
}

bool HasPendingPinRestoreSM(const std::string& profile_id) {
  if (profile_id.empty()) {
    return false;
  }
  const auto& sm = GlobalPinRestoreSM();
  for (const auto& [id, e] : sm.restores()) {
    if (e.profile_id == profile_id &&
        e.phase != PinRestorePhase::kDeferredUnpin) {
      return true;
    }
  }
  for (const auto& [id, op] : sm.unpins()) {
    if (op.profile_id == profile_id) {
      return true;
    }
  }
  return false;
}

bool IsTabProtectedByPinRestoreSM(const std::string& profile_id, int tab_id) {
  if (profile_id.empty() || tab_id <= 0) {
    return false;
  }
  return GlobalPinRestoreSM().FindPendingRestore({profile_id, tab_id}) !=
         nullptr;
}

void ClearGlobalPinTxnStateForProfile(const std::string& profile_id) {
  auto erase_pid = [&](auto& m) {
    for (auto it = m.begin(); it != m.end();) {
      it = (it->first.first == profile_id) ? m.erase(it) : std::next(it);
    }
  };
  UnboundCreateBarrierEpoch().erase(profile_id);
  erase_pid(TombstoneReplacements());
  TombstoneReplacementOrder().erase(profile_id);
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
  erase_pid(DeferredMigrationDeletes());
  GlobalPinRemoveUndoTracker().ClearProfile(profile_id);
  GlobalBgReadCoalescer().ClearRequired(profile_id);
  erase_pid(ReceiptVerifyMinEpochs());
  GlobalPinRestoreSM().OnProfileDeleted(profile_id);
  std::erase_if(PendingHandOffTickets(), [&](const auto& kv) {
    return kv.first.profile_id == profile_id;
  });
}

void ErasePinTxnTombstone(const std::string& profile_id,
                          const std::string& pin_id) {
  TombstoneReplacements().erase({profile_id, pin_id});
  if (auto oit = TombstoneReplacementOrder().find(profile_id);
      oit != TombstoneReplacementOrder().end()) {
    std::erase(oit->second, pin_id);
  }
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
  static void RequestProfileReadForLiveSidebars(const std::string& profile_id,
                                                uint64_t min_epoch) {
    for (const auto& sb : ZanInvarSidebar::CollectLiveSidebars()) {
      if (SidebarMatchesRegularProfile(sb.get(), profile_id)) {
        sb->RequestCoalescedProfileRead(profile_id, min_epoch);
      }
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
    if (IsPinRemoveInFlight(profile_id, cand) ||
        ReconcilerRetiredPinIds().contains({profile_id, cand})) {
      return false;
    }
    if (const base::DictValue* p =
            self.cached_favorites_profile_id_ == profile_id ? self.FindPin(cand)
                                                            : nullptr) {
      return DoesDiskPinMatchReplacement(*p, target_url, target_space,
                                         target_folder);
    }
    return IsPinManaged(profile_id, cand) ||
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

  static void PruneIdlePinBarriers(
      const std::string& profile_id,
      uint64_t read_started_epoch,
      const std::vector<base::WeakPtr<ZanInvarSidebar>>& live) {
    if (profile_id.empty()) {
      return;
    }
    std::vector<std::pair<uint64_t, uint64_t>> epochs;
    for (const auto& sb : live) {
      if (!SidebarMatchesRegularProfile(sb.get(), profile_id)) {
        continue;
      }
      epochs.emplace_back(sb->cached_profile_read_epoch_,
                          sb->pending_profile_read_epoch_);
    }
    const uint64_t prune_below = ComputeSafeIdleBarrierEpoch(
        read_started_epoch, HasPendingPinRestoreSM(profile_id),
        GlobalBgReadCoalescer().IsInflight(profile_id), epochs);
    if (prune_below > 0) {
      GlobalPinRestoreSM().PrunePinBarriersBelow(profile_id, prune_below);
    }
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
    const bool deferred_del =
        HasDeferredMigrationDelete(act.profile_id, act.pin_id);
    if (!deferred_del) {
      ClearDeferredRemoveUndo(act.profile_id, act.pin_id);
    }
    if (act.tombstoned) {
      ReconcilerRetiredPinIds().insert({act.profile_id, act.pin_id});
      if (!deferred_del) {
        ErasePinUndoReceipt(act.profile_id, act.pin_id);
        ErasePinSnapshot(act.profile_id, act.pin_id);
      }
    }
    auto live = ZanInvarSidebar::CollectLiveSidebars();
    std::set<uintptr_t> dirty_holder_sidebars;
    std::map<int, uint64_t> live_tab_bind_gens;
    for (const auto& sb : live) {
      if (!sb) {
        continue;
      }
      if (auto p_it = sb->tab_placements_by_profile_.find(act.profile_id);
          p_it != sb->tab_placements_by_profile_.end()) {
        for (const auto& [tid, pl] : p_it->second) {
          if (pl.pin_id == act.pin_id) {
            live_tab_bind_gens[tid] = pl.bind_gen;
          }
        }
      }
    }
    const uint64_t settled_ep = NextRequiredReadbackEpoch(act.profile_id);
    if (act.disk_known && !act.disk_present) {
      const bool self_rcpt =
          FindPinUndoReceipt(act.profile_id, act.pin_id).has_value() &&
          !act.tombstoned;
      const FlushWaitersOutcome fwo =
          GlobalPinRestoreSM().OnFlushWaitersRemoveDone(
              act.profile_id, act.pin_id, /*disk_known=*/true,
              /*disk_present=*/false, self_rcpt, act.tombstoned,
              live_tab_bind_gens, settled_ep, /*is_full_snapshot=*/true);
      std::set<int> mark_removed(fwo.mark_pin_removed_tabs.begin(),
                                 fwo.mark_pin_removed_tabs.end());
      for (const auto& sb : live) {
        if (!sb) {
          continue;
        }
        sb->pins_pending_verify_.erase({act.profile_id, act.pin_id});
        sb->pin_title_state_.erase({act.profile_id, act.pin_id});
        if (auto p_it = sb->tab_placements_by_profile_.find(act.profile_id);
            p_it != sb->tab_placements_by_profile_.end()) {
          for (auto& [tid, pl] : p_it->second) {
            if (pl.pin_id == act.pin_id &&
                (mark_removed.contains(tid) ||
                 !IsTabProtectedByPinRestoreSM(act.profile_id, tid))) {
              pl.pin_removed = true;
            }
          }
        }
        if (sb->cached_favorites_profile_id_ == act.profile_id) {
          EraseCachedPinById(sb->cached_pins_, act.pin_id);
        }
      }
      if (fwo.request_reread) {
        RequestProfileReadForLiveSidebars(act.profile_id, settled_ep);
      }
    } else if (act.disk_known && act.disk_present) {
      if (GlobalPinRestoreSM().OnPinKeySettled(act.profile_id, act.pin_id,
                                               settled_ep)) {
        RequestProfileReadForLiveSidebars(act.profile_id, settled_ep);
      }
      const bool was_retired =
          ReconcilerRetiredPinIds().erase({act.profile_id, act.pin_id}) > 0;
      if (!deferred_del) {
        ErasePinUndoReceipt(act.profile_id, act.pin_id);
        ErasePinSnapshot(act.profile_id, act.pin_id);
      }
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
            if (SidebarMatchesRegularProfile(sb.get(), act.profile_id)) {
              sb->RequestCoalescedProfileRead(act.profile_id, refresh_ep);
            }
          }
        }
      }
    }
    if (act.schedule_sync) {
      for (const auto& sb : live) {
        if (SidebarMatchesRegularProfile(sb.get(), act.profile_id) &&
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
      bool tab_is_pinned = true;
      if (tab_browser) {
        TabStripModel* init_model = tab_browser->GetTabStripModel();
        if (auto init_idx =
                init_model ? sb->FindTabIndexById(init_model, h.tab_id)
                           : std::nullopt;
            init_idx) {
          tab_is_pinned = init_model->IsTabPinned(*init_idx);
        }
      }
      const bool was_asleep = IsTabAsleepForPin(tab_wc);
      const RotatePinHolderAction rot_act = DecideRotatePinHolderAction(
          tab_is_pinned, pl->user_pin_intent_gen != 0, was_asleep);
      if (rot_act == RotatePinHolderAction::kClearUnpinned) {
        pl->ClearPinBinding(ZanInvarSidebar::AllocPinGen(),
                            /*clear_folder=*/false);
        SaveHolderSessionTab(sb.get(), act.profile_id, h.tab_id);
        if (sb) {
          sb->ScheduleCoalescedSnapshot();
        }
        continue;
      }
      if (rot_act == RotatePinHolderAction::kReplaceIntent) {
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
        const uint64_t exp_bgen =
            pl->ClearPinBinding(ZanInvarSidebar::AllocPinGen());
        if (const ZanInvarSidebar::TabPlacement* cur =
                sb->FindTabPlacement(act.profile_id, h.tab_id);
            cur && cur->bind_gen == exp_bgen && cur->pin_id.empty() &&
            cur->essential_id.empty()) {
          if (rot_act == RotatePinHolderAction::kCloseAsleep && b_weak) {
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
        if (SidebarMatchesRegularProfile(sb.get(), act.profile_id) &&
            scheduled_sidebars.insert(reinterpret_cast<uintptr_t>(sb.get()))
                .second) {
          sb->SchedulePinSync();
        }
      }
    }
  }

  static void HandleMarkVerify(const PinReconcileAction& act) {
    if (!HasDeferredMigrationDelete(act.profile_id, act.pin_id)) {
      ClearDeferredRemoveUndo(act.profile_id, act.pin_id);
    }
    const uint64_t fail_epoch =
        ZanInvarSidebar::AdvanceUnboundCreateBarrierEpoch(act.profile_id);
    auto live = ZanInvarSidebar::CollectLiveSidebars();
    for (const auto& sb : live) {
      if (!SidebarHasRegularProfile(sb.get())) {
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
      if (SidebarMatchesRegularProfile(sb.get(), act.profile_id) || holds_pin) {
        sb->pins_pending_verify_.insert({act.profile_id, act.pin_id});
      }
      if (sb->cached_favorites_profile_id_ == act.profile_id &&
          !IsPinManaged(act.profile_id, act.pin_id)) {
        sb->pin_title_state_.erase({act.profile_id, act.pin_id});
      }
    }
    if (act.refresh_store) {
      for (const auto& sb : live) {
        if (SidebarMatchesRegularProfile(sb.get(), act.profile_id)) {
          sb->RequestCoalescedProfileRead(act.profile_id, fail_epoch);
        }
      }
    }
  }
  static void DrainDeferredMigrationDeletes(const std::string& profile_id) {
    if (profile_id.empty() || HasActiveProfileSpaceMigration(profile_id) ||
        !ZanInvarSidebar::IsProfileWritableForPinReconcile(profile_id)) {
      return;
    }
    std::vector<PinReconcileAction> actions;
    auto& deferred = DeferredMigrationDeletes();
    for (auto it = deferred.begin(); it != deferred.end();) {
      if (it->first.first != profile_id) {
        ++it;
        continue;
      }
      const std::string pin_id = it->first.second;
      const uint64_t rgen = ZanInvarSidebar::AllocPinGen();
      if (!GlobalPinReconciler().BeginExternalOp(
              profile_id, pin_id, PinInflightOp::kRemove, rgen, 0,
              it->second.url, /*mark_delete_intent=*/true, std::nullopt,
              it->second.origin_space_id)) {
        ++it;
        continue;
      }
      if (it->second.save_undo) {
        if (it->second.undo_snapshot.has_value()) {
          RecordPinSnapshot(profile_id, pin_id,
                            it->second.undo_snapshot->Clone());
        }
        MarkPendingRemoveUndo(profile_id, pin_id, rgen);
      } else {
        ClearDeferredRemoveUndo(profile_id, pin_id);
      }
      PinReconcileAction act;
      act.kind = PinReconcileActionKind::kRemove;
      act.profile_id = profile_id;
      act.pin_id = pin_id;
      act.op_gen = rgen;
      actions.push_back(std::move(act));
      it = deferred.erase(it);
    }
    if (!actions.empty()) {
      ZanInvarSidebar::ExecutePinReconcileActions(actions);
    }
  }

  static void OnSpaceMigrationEnded(
      const std::string& profile_id,
      const std::string& migrated_space_id,
      const std::vector<std::string>& moved_pin_ids) {
    std::set<std::string> moved_set(moved_pin_ids.begin(), moved_pin_ids.end());
    auto& deferred = DeferredMigrationDeletes();
    for (auto dit = deferred.begin(); dit != deferred.end();) {
      if (dit->first.first == profile_id &&
          ((!migrated_space_id.empty() &&
            dit->second.origin_space_id == migrated_space_id) ||
           moved_set.contains(dit->first.second))) {
        moved_set.insert(dit->first.second);
        dit = deferred.erase(dit);
      } else {
        ++dit;
      }
    }
    const std::optional<uint64_t> read_ep =
        LastStartedProfileReadEpoch(profile_id);
    for (const std::string& mid : moved_set) {
      ReconcilerRetiredPinIds().insert({profile_id, mid});
      ErasePinTxnTombstone(profile_id, mid);
      ErasePinSnapshot(profile_id, mid);
      ErasePinUndoReceipt(profile_id, mid);
      ClearDeferredRemoveUndo(profile_id, mid);
      GlobalPinReconciler().ClearPin(profile_id, mid, read_ep);
    }
    auto it = ActiveProfileSpaceMigrations().find(profile_id);
    if (it == ActiveProfileSpaceMigrations().end()) {
      return;
    }
    if (--it->second > 0) {
      return;
    }
    ActiveProfileSpaceMigrations().erase(it);
    DrainDeferredMigrationDeletes(profile_id);
    const uint64_t mig_ep = NextRequiredReadbackEpoch(profile_id);
    if (GlobalPinRestoreSM().OnMigrationEnded(profile_id, mig_ep)) {
      RequestProfileReadForLiveSidebars(profile_id, mig_ep);
    }
    for (const auto& sb : ZanInvarSidebar::CollectLiveSidebars()) {
      if (sb && sb->GetActiveProfileId() == profile_id) {
        sb->SchedulePinSync();
      }
    }
  }
};

void ZanInvarSidebar::ClearGlobalPinStateForProfile(
    const std::string& profile_id) {
  ClearGlobalPinTxnStateForProfile(profile_id);
}

void ZanInvarSidebar::ForgetPin(const std::string& profile_id,
                                const std::string& pin_id,
                                bool confirmed_binding,
                                uint64_t bind_gen,
                                bool save_undo_snapshot,
                                int tab_id) {
  if (profile_id.empty() || pin_id.empty()) {
    return;
  }
  pin_title_state_.erase({profile_id, pin_id});
  std::string pin_url;
  std::optional<PinLocation> pin_loc;
  bool had_cached_pin = false;
  std::optional<base::DictValue> undo_snapshot_copy;
  if (const base::DictValue* cached_pin =
          cached_favorites_profile_id_ == profile_id ? FindPin(pin_id)
                                                     : nullptr) {
    had_cached_pin = true;
    pin_url = PinUrlFromDict(*cached_pin);
    pin_loc = PinLocationFromDict(*cached_pin);
    if (save_undo_snapshot) {
      undo_snapshot_copy = cached_pin->Clone();
      RecordPinSnapshot(profile_id, pin_id, undo_snapshot_copy->Clone());
    }
    GlobalPinReconciler().RecordFallbackSnapshot(profile_id, pin_id, pin_url,
                                                 *pin_loc);
    EraseCachedPinById(cached_pins_, pin_id);
  }
  if (!save_undo_snapshot) {
    ErasePinSnapshot(profile_id, pin_id);
    ErasePinUndoReceipt(profile_id, pin_id);
  }
  const bool writable = IsProfileWritableForPinReconcile(profile_id);
  const std::string origin_space =
      pin_loc.has_value() ? pin_loc->space_id : std::string();
  const uintptr_t self_id = reinterpret_cast<uintptr_t>(this);
  if (tab_id > 0 && GlobalPinReconciler().HasHolderTab(
                        profile_id, pin_id, self_id, tab_id, bind_gen)) {
    auto actions = GlobalPinReconciler().RemoveHolder(
        profile_id, pin_id, self_id, tab_id, bind_gen,
        /*mark_delete_intent=*/true, writable, writable ? AllocPinGen() : 0,
        NextRequiredReadbackEpoch(profile_id),
        LastStartedProfileReadEpoch(profile_id));
    if (!writable && HasActiveProfileSpaceMigration(profile_id)) {
      QueueDeferredMigrationDelete(profile_id, pin_id, pin_url, origin_space,
                                   save_undo_snapshot,
                                   std::move(undo_snapshot_copy));
    }
    bool dispatched_remove = false;
    for (const PinReconcileAction& act : actions) {
      if (act.kind == PinReconcileActionKind::kRemove && act.op_gen != 0) {
        dispatched_remove = true;
        if (save_undo_snapshot) {
          MarkPendingRemoveUndo(profile_id, pin_id, act.op_gen);
        }
      }
    }
    if (!dispatched_remove) {
      SetDeferredRemoveUndo(profile_id, pin_id, save_undo_snapshot);
    } else if (!save_undo_snapshot) {
      ClearDeferredRemoveUndo(profile_id, pin_id);
    }
    ExecutePinReconcileActions(actions);
    return;
  }
  const bool verify_pending =
      pins_pending_verify_.contains({profile_id, pin_id});
  const bool should_remove =
      had_cached_pin || verify_pending ||
      (confirmed_binding &&
       (cached_favorites_profile_id_ != profile_id ||
        !folders_loaded_for_profile_ ||
        ShouldBlockUnboundCreate(cached_profile_read_epoch_,
                                 GetUnboundCreateBarrierEpoch(profile_id))));
  if (!should_remove) {
    return;
  }
  if (!writable) {
    if (HasActiveProfileSpaceMigration(profile_id)) {
      QueueDeferredMigrationDelete(profile_id, pin_id, pin_url, origin_space,
                                   save_undo_snapshot,
                                   std::move(undo_snapshot_copy));
      SetDeferredRemoveUndo(profile_id, pin_id, save_undo_snapshot);
    }
    pins_pending_verify_.insert({profile_id, pin_id});
    return;
  }
  const uint64_t rgen = AllocPinGen();
  if (GlobalPinReconciler().BeginExternalOp(
          profile_id, pin_id, PinInflightOp::kRemove, rgen, 0, pin_url,
          /*mark_delete_intent=*/true, std::nullopt, origin_space)) {
    if (save_undo_snapshot) {
      MarkPendingRemoveUndo(profile_id, pin_id, rgen);
    } else {
      ClearDeferredRemoveUndo(profile_id, pin_id);
    }
    PinReconcileAction act;
    act.kind = PinReconcileActionKind::kRemove;
    act.profile_id = profile_id;
    act.pin_id = pin_id;
    act.op_gen = rgen;
    ExecutePinReconcileActions({std::move(act)});
  }
}

void ZanInvarSidebar::RevivePin(const std::string& profile_id,
                                const std::string& pin_id,
                                int tab_id) {
  if (profile_id.empty() || pin_id.empty()) {
    return;
  }
  CancelDeferredMigrationDelete(profile_id, pin_id);
  auto snap_it = PinSnapshots().find({profile_id, pin_id});
  const bool has_snap =
      snap_it != PinSnapshots().end() && !snap_it->second.empty();
  const bool has_undo_receipt =
      FindPinUndoReceipt(profile_id, pin_id).has_value();
  const bool has_revive_state =
      has_snap || has_undo_receipt || HasPendingRemoveUndo(profile_id, pin_id);
  if (tab_id == 0 &&
      ShouldTreatImportedPinAsExplicitRestore(
          IsNativeRestoreTabCommandActive(), has_revive_state,
          IsPinManaged(profile_id, pin_id))) {
    return;
  }
  if (!has_revive_state) {
    return;
  }
  int target_tid = tab_id;
  TabPlacement* pl =
      target_tid > 0 ? FindTabPlacement(profile_id, target_tid) : nullptr;
  if (!pl || pl->pin_id != pin_id || pl->pin_removed) {
    pl = nullptr;
    if (auto p_it = tab_placements_by_profile_.find(profile_id);
        p_it != tab_placements_by_profile_.end()) {
      for (auto& [tid, cand] : p_it->second) {
        if (cand.pin_id == pin_id && !cand.pin_removed) {
          target_tid = tid;
          pl = &cand;
          break;
        }
      }
    }
  }
  if (!pl || target_tid <= 0) {
    return;
  }
  if (pl->bind_gen == 0) {
    pl->bind_gen = AllocPinGen();
  }
  ReconcilerRetiredPinIds().erase({profile_id, pin_id});
  std::string url = pl->pinned_url;
  PinLocation holder_loc;
  if (has_snap) {
    const PinLocation snap_loc = PinLocationFromDict(snap_it->second);
    const std::string snap_url = PinUrlFromDict(snap_it->second);
    GlobalPinReconciler().RecordFallbackSnapshot(profile_id, pin_id, snap_url,
                                                 snap_loc);
    if (url.empty()) {
      url = snap_url;
    }
    holder_loc = snap_loc;
  }
  const PersistSpaceResult sp_res =
      ResolvePersistSpaceState(profile_id, pl->space_id);
  holder_loc = ResolveUndoSpaceLocation(
      sp_res.status == PersistSpaceStatus::kResolved, sp_res.space_id,
      pl->folder_id, holder_loc);
  GlobalPinReconciler().RegisterHolder(
      profile_id, pin_id,
      PinHolderState{reinterpret_cast<uintptr_t>(this), target_tid,
                     pl->bind_gen, url, holder_loc, pl->loc_edit_gen});
  const bool writable = IsProfileWritableForPinReconcile(profile_id);
  ExecutePinReconcileActions(GlobalPinReconciler().StepSlot(
      profile_id, pin_id, writable, writable ? AllocPinGen() : 0,
      NextRequiredReadbackEpoch(profile_id),
      LastStartedProfileReadEpoch(profile_id)));
}

void ZanInvarSidebar::ReleaseTabPinHolder(const std::string& profile_id,
                                          const std::string& pin_id,
                                          int tab_id,
                                          uint64_t bind_gen) {
  if (profile_id.empty() || pin_id.empty() || tab_id <= 0) {
    return;
  }
  const bool writable = IsProfileWritableForPinReconcile(profile_id);
  ExecutePinReconcileActions(GlobalPinReconciler().RemoveHolder(
      profile_id, pin_id, reinterpret_cast<uintptr_t>(this), tab_id, bind_gen,
      /*mark_delete_intent=*/false, writable, writable ? AllocPinGen() : 0,
      NextRequiredReadbackEpoch(profile_id),
      LastStartedProfileReadEpoch(profile_id)));
}

void ZanInvarSidebar::SyncPinLocationInReconciler(
    const std::string& profile_id,
    const std::string& pin_id,
    int tab_id,
    TabPlacement* pl,
    const std::string& persist_space) {
  if (!pl || profile_id.empty() || pin_id.empty() || tab_id <= 0) {
    return;
  }
  if (pl->bind_gen == 0) {
    pl->bind_gen = AllocPinGen();
  }
  pl->loc_edit_gen = AllocPinGen();
  GlobalPinReconciler().RegisterHolder(
      profile_id, pin_id,
      PinHolderState{reinterpret_cast<uintptr_t>(this), tab_id, pl->bind_gen,
                     pl->pinned_url, PinLocation{persist_space, pl->folder_id},
                     pl->loc_edit_gen});
  const bool writable = IsProfileWritableForPinReconcile(profile_id);
  ExecutePinReconcileActions(GlobalPinReconciler().StepSlot(
      profile_id, pin_id, writable, writable ? AllocPinGen() : 0,
      NextRequiredReadbackEpoch(profile_id),
      LastStartedProfileReadEpoch(profile_id)));
}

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
  if (auto reused = GlobalPinRestoreSM().OnUserExplicitPin(
          {profile_id, tab_id}, pl.pin_id, pl.bind_gen,
          reinterpret_cast<uintptr_t>(this), pl.pinned_url);
      reused.has_value() && pl.pin_id.empty()) {
    pl.pin_id = std::move(*reused);
    pl.pin_synced = false;
    RequestCoalescedProfileRead(profile_id,
                                NextRequiredReadbackEpoch(profile_id));
    if (BrowserWindowInterface* b = GetActiveBrowser()) {
      if (TabStripModel* m = b->GetTabStripModel()) {
        if (auto idx = FindTabIndexById(m, tab_id)) {
          SaveTabPlacementFor(b, m->GetWebContentsAt(*idx), pl);
        }
      }
    }
  }
}

void ZanInvarSidebar::OnPinBindingChanged(const std::string& profile_id,
                                          int tab_id) {
  if (profile_id.empty() || tab_id <= 0) {
    return;
  }
  if (TabPlacement* pl = FindTabPlacement(profile_id, tab_id)) {
    if (!pl->pin_id.empty()) {
      const bool confirmed = pl->pin_synced || !pl->pin_space.empty();
      pl->pin_removed = false;
      ForgetPin(profile_id, std::exchange(pl->pin_id, std::string()), confirmed,
                pl->bind_gen, /*save_undo_snapshot=*/false, tab_id);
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
    if (!b || ProfileIdForProfile(b->GetProfile()) != profile_id) {
      return false;
    }
    TabStripModel* model = b->GetTabStripModel();
    auto idx = model ? FindTabIndexById(model, tab_id) : std::nullopt;
    if (!idx) {
      return false;
    }
    auto b_weak = b->GetWeakPtr();
    if (model->IsTabPinned(*idx)) {
      ++suppress_user_pin_sm_depth_;
      model->SetTabPinned(*idx, false);
      if (weak) {
        --suppress_user_pin_sm_depth_;
      }
    }
    if (!weak || !b_weak) {
      return true;
    }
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
    if (!b) {
      return;
    }
    for (const auto& ex : browsers) {
      if (ex.get() == b) {
        return;
      }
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
  auto attach_holder = [&](const std::string& id) {
    if (pl->bind_gen == 0) {
      pl->bind_gen = AllocPinGen();
    }
    GlobalPinReconciler().RegisterHolder(
        pid, id,
        PinHolderState{reinterpret_cast<uintptr_t>(this), tab_id, pl->bind_gen,
                       pl->pinned_url, PinLocation{persist_space, pl->folder_id},
                       pl->loc_edit_gen});
  };
  std::string cand_id = pl->pin_id;
  if (was_empty) {
    if (GlobalPinReconciler().BlocksUnboundCreateForUrl(pid, pl->pinned_url)) {
      return false;
    }
    const std::string legacy_id =
        DeterministicPinId(persist_space, pl->folder_id, pl->pinned_url);
    if (IsPinRemoveInFlight(pid, legacy_id)) {
      return false;
    }
    const bool retired = ReconcilerRetiredPinIds().contains({pid, legacy_id});
    const bool suppressed = IsPinSuppressedByReconciler(pid, legacy_id);
    if (suppressed && pl->user_pin_intent_gen == 0) {
      batch->to_unpin_stale.push_back(
          {tab_id, pl->ClearPinBinding(AllocPinGen())});
      SaveTabPlacementFor(browser, wc, *pl);
      return false;
    }
    cand_id = legacy_id;
    const bool managed = IsPinManaged(pid, cand_id);
    if (!batch->seen.contains(cand_id) && !FindPin(cand_id) && !suppressed &&
        !retired && managed) {
      pl->pin_id = std::move(cand_id);
      attach_holder(pl->pin_id);
      hold_and_save();
      return false;
    }
    if (batch->seen.contains(cand_id) || FindPin(cand_id) || suppressed ||
        retired || managed) {
      cand_id = (suppressed || retired) && !batch->seen.contains(legacy_id)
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
    if (IsPinManaged(pid, cand_id)) {
      pl->pin_id = std::move(cand_id);
      attach_holder(pl->pin_id);
      hold_and_save();
      return false;
    }
  }
  if (!FindPin(cand_id) && !IsPinSuppressedByReconciler(pid, cand_id) &&
      !ReconcilerRetiredPinIds().contains({pid, cand_id}) &&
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
  attach_holder(pl->pin_id);
  const uint64_t create_gen = AllocPinGen();
  if (!GlobalPinReconciler().BeginExternalOp(
          pid, pl->pin_id, PinInflightOp::kCreate, create_gen, pl->loc_edit_gen,
          pl->pinned_url, /*mark_delete_intent=*/false,
          PinLocation{persist_space, pl->folder_id})) {
    hold_and_save();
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
    uintptr_t /*origin_id*/,
    const std::vector<MadePinEntry>& entries,
    bool ok,
    uint64_t ver,
    const std::string& err,
    const base::DictValue& applied) {
  const ParsedCreateBatchApplied parsed = ParseCreateBatchApplied(ok, applied);
  bool need_snapshot = false;
  for (const MadePinEntry& entry : entries) {
    if (!ShouldApplyOpCallbackSideEffects(GlobalPinReconciler(), profile_id,
                                          entry.pin_id, PinInflightOp::kCreate,
                                          entry.gen)) {
      continue;
    }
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
    const bool tombstoned =
        ok && !inserted && !disk_pin &&
        parsed.tombstoned_ids.contains(entry.pin_id);
    PinOpOutcome outcome = PinOpOutcome::kFailed;
    std::optional<PinLocation> committed_loc;
    if (!ok) {
      outcome = PinOpOutcome::kFailed;
    } else if (tombstoned) {
      outcome = PinOpOutcome::kRejectedTombstone;
    } else if (inserted && disk_pin) {
      outcome = PinOpOutcome::kInserted;
      committed_loc = PinLocationFromDict(*disk_pin);
    } else if (disk_pin) {
      outcome = PinOpOutcome::kAlreadyExists;
      committed_loc = PinLocationFromDict(*disk_pin);
    }
    if (ok && disk_pin && ver > 0) {
      PinTxnHelpers::RecordConfirmedReplacementVer(profile_id, entry.pin_id,
                                                   *disk_pin, ver);
    }
    const bool writable = IsProfileWritableForPinReconcile(profile_id);
    if (self) {
      const bool existing_matches =
          DoesDiskPinMatchInitialCreate(disk_pin, entry.url, entry.title);
      const bool rejected =
          (outcome == PinOpOutcome::kFailed ||
           outcome == PinOpOutcome::kRejectedTombstone);
      if (auto tit = self->pin_title_state_.find({profile_id, entry.pin_id});
          tit != self->pin_title_state_.end()) {
        tit->second.FinishCreateTitle(entry.gen, ok, inserted, entry.title,
                                      existing_matches, rejected);
      }
      if (ShouldLatchFailedCreate(writable, outcome) && entry.tab_id > 0) {
        if (TabPlacement* fail_pl =
                self->FindTabPlacement(profile_id, entry.tab_id);
            fail_pl && fail_pl->bind_gen == entry.bind_gen &&
            fail_pl->pin_id == entry.pin_id &&
            fail_pl->loc_edit_gen == entry.loc_edit_gen) {
          fail_pl->pin_synced = false;
          fail_pl->failed_create_pin_id = entry.pin_id;
          fail_pl->failed_create_store_ver = self->cached_store_ver_;
          fail_pl->failed_create_loc_edit_gen = entry.loc_edit_gen;
        }
      }
      if (rejected) {
        if (self->cached_favorites_profile_id_ == profile_id) {
          EraseCachedPinById(self->cached_pins_, entry.pin_id);
          need_snapshot = true;
        }
        self->pin_title_state_.erase({profile_id, entry.pin_id});
      } else if (disk_pin && self->cached_favorites_profile_id_ == profile_id &&
                 !IsPinSuppressedByReconciler(profile_id, entry.pin_id)) {
        if (base::DictValue* cached =
                self->FindCachedPinMutable(profile_id, entry.pin_id)) {
          *cached = disk_pin->Clone();
        } else {
          self->cached_pins_.Append(disk_pin->Clone());
        }
        need_snapshot = true;
      }
    }
    ExecutePinReconcileActions(GlobalPinReconciler().OnOpFinished(
        profile_id, entry.pin_id, PinInflightOp::kCreate, entry.gen, outcome,
        committed_loc, writable, writable ? AllocPinGen() : 0,
        NextRequiredReadbackEpoch(profile_id),
        LastStartedProfileReadEpoch(profile_id)));
  }
  if (!self) {
    return;
  }
  if (!ok) {
    LOG(WARNING) << "SyncPins create failed: " << err;
    self->ShowToastIfActive("Couldn't save pinned tab change");
  }
  if (need_snapshot) {
    self->ScheduleCoalescedSnapshot();
  }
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

bool ZanInvarSidebar::RequestCoalescedProfileRead(const std::string& profile_id,
                                                  uint64_t min_epoch) {
  if (!zan::SidebarMatchesRegularProfile(this, profile_id)) {
    return false;
  }
  const uint64_t barrier = GetUnboundCreateBarrierEpoch(profile_id);
  const uint64_t target = min_epoch > barrier ? min_epoch : barrier;
  if (pending_profile_read_epoch_ > 0 &&
      pending_read_profile_id_ == profile_id) {
    if (pending_profile_read_epoch_ < target &&
        target > required_reread_epoch_) {
      required_reread_epoch_ = target;
    }
    return true;
  }
  if (cached_favorites_profile_id_ != profile_id ||
      !folders_loaded_for_profile_ || cached_profile_read_epoch_ < target) {
    RefreshSharedStoreState();
  }
  return true;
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

void ZanInvarSidebar::OnProfileDeletedPinCleanup(const std::string& profile_id,
                                                 bool clear_global) {
  for (auto pit = pin_title_state_.begin(); pit != pin_title_state_.end();) {
    pit = (pit->first.first == profile_id) ? pin_title_state_.erase(pit)
                                           : std::next(pit);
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

void QueueDeferredMigrationDelete(
    const std::string& profile_id,
    const std::string& pin_id,
    const std::string& pin_url,
    const std::string& origin_space_id,
    bool save_undo,
    std::optional<base::DictValue> undo_snapshot) {
  if (profile_id.empty() || pin_id.empty()) {
    return;
  }
  auto& entry = DeferredMigrationDeletes()[{profile_id, pin_id}];
  if (!pin_url.empty()) {
    entry.url = pin_url;
  }
  if (!origin_space_id.empty()) {
    entry.origin_space_id = origin_space_id;
  }
  entry.save_undo = entry.save_undo || save_undo;
  if (undo_snapshot.has_value()) {
    entry.undo_snapshot = std::move(undo_snapshot);
  }
}

void CancelDeferredMigrationDelete(const std::string& profile_id,
                                   const std::string& pin_id) {
  DeferredMigrationDeletes().erase({profile_id, pin_id});
}

void BeginProfileSpaceMigration(const std::string& profile_id) {
  if (!profile_id.empty()) {
    ++ActiveProfileSpaceMigrations()[profile_id];
  }
}

void EndProfileSpaceMigration(const std::string& profile_id,
                              const std::string& migrated_space_id,
                              const std::vector<std::string>& moved_pin_ids) {
  PinTxnHelpers::OnSpaceMigrationEnded(profile_id, migrated_space_id,
                                       moved_pin_ids);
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
            const std::string* raw_gstatus = state.FindString("globalStatus");
            const std::string gstatus =
                raw_gstatus ? *raw_gstatus : std::string("error");
            const base::DictValue* gdict = state.FindDict("global");
            const base::ListValue empty_spaces;
            const base::ListValue* gspaces = nullptr;
            if (gstatus == "ok" && gdict) {
              gspaces = gdict->FindList("spaces");
              if (!gspaces) {
                gspaces = &empty_spaces;
              }
            }
            ZanInvarSidebar::FeedPinReconcilerReadback(
                pid, started_epoch, status, state.FindDict("profile"), gstatus,
                gspaces, gdict);
            if (rerun_epoch > started_epoch &&
                (HasActivePinWorkInProfile(pid) ||
                 HasPendingReceiptVerify(pid) ||
                 HasAnyDeferredMigrationDelete(pid) ||
                 HasPendingPinRestoreSM(pid))) {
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
    const base::DictValue* prof_dict,
    const std::string& global_status,
    const base::ListValue* global_spaces,
    const base::DictValue* global_dict) {
  const std::vector<std::string> active_ids =
      GlobalPinReconciler().ActivePinIdsForProfile(profile_id);
  if (active_ids.empty() && !HasPendingReceiptVerify(profile_id) &&
      !HasAnyDeferredMigrationDelete(profile_id) &&
      !HasPendingPinRestoreSM(profile_id)) {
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
    tomb_accums = ParsePinTombstonesFromDict(prof_dict);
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
    const bool key_writable =
        writable && !HasDeferredMigrationDelete(profile_id, id);
    const bool present = read_ok && loc_it != disk_locs.end();
    const ReadbackTombstoneEval eval =
        eval_disk_tomb(id, present, FindPinUndoReceipt(profile_id, id));
    std::optional<PinLocation> loc;
    if (present) {
      loc = loc_it->second;
    }
    auto actions = GlobalPinReconciler().OnReadbackCompleted(
        profile_id, id, read_ok, read_started_epoch, present, loc, key_writable,
        key_writable ? AllocPinGen() : 0,
        NextRequiredReadbackEpoch(profile_id), eval.disk_tombstoned, fence);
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
        if (zan::SidebarMatchesRegularProfile(sb.get(), profile_id)) {
          sb->SchedulePinSync();
        }
      }
    }
    if (writable) {
      PinTxnHelpers::DrainDeferredMigrationDeletes(profile_id);
      if (HasPendingPinRestoreSM(profile_id) &&
          (global_status == "ok" || global_status == "not_found")) {
        for (const auto& sb : live) {
          if (SidebarMatchesRegularProfile(sb.get(), profile_id)) {
            sb->DrainPinRestoreSMForProfile(profile_id, read_started_epoch,
                                            global_status, profile_status,
                                            prof_dict, global_spaces,
                                            global_dict);
            break;
          }
        }
      } else {
        PinTxnHelpers::PruneIdlePinBarriers(profile_id, read_started_epoch,
                                            live);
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

void ZanInvarSidebar::HandleTabPinnedStateChanged(
    TabStripModel* model,
    content::WebContents* wc,
    int index,
    int tab_id,
    const std::string& pid,
    bool from_pinned_state_change) {
  auto& placements = tab_placements_by_profile_[pid];
  const bool is_pinned = model->IsTabPinned(index);
  const bool is_explicit_user_toggle = from_pinned_state_change &&
                                       !in_explicit_undo_restore_ &&
                                       suppress_user_pin_sm_depth_ == 0 &&
                                       SidebarMatchesRegularProfile(this, pid);
  if (is_pinned) {
    const auto existing_it = placements.find(tab_id);
    const std::string_view existing_url =
        existing_it != placements.end() ? existing_it->second.pinned_url
                                        : std::string_view();
    if (existing_url.empty() && wc->GetController().GetPendingEntry()) {
      return;
    }
    const std::string resolved(ResolvePinnedUrlOnPin(
        existing_url, wc->GetLastCommittedURL().spec()));
    if (resolved.empty() || resolved == existing_url) {
      return;
    }
    if (existing_it == placements.end()) {
      placements[tab_id] =
          TabPlacement{active_space_id_, std::string(), resolved};
    } else {
      if (existing_it->second.space_id.empty() &&
          existing_it->second.essential_id.empty() &&
          !active_space_id_.empty()) {
        existing_it->second.space_id = active_space_id_;
      }
      existing_it->second.pinned_url = resolved;
      existing_it->second.failed_create_pin_id.clear();
      existing_it->second.failed_create_store_ver = 0;
      existing_it->second.failed_create_loc_edit_gen = 0;
      if (!existing_it->second.pin_id.empty()) {
        CancelDeferredMigrationDelete(pid, existing_it->second.pin_id);
      }
    }
    TabPlacement& pl = placements[tab_id];
    if (is_explicit_user_toggle && pl.essential_id.empty()) {
      if (!pl.pin_id.empty() && pl.bind_gen != 0) {
        ReleaseTabPinHolder(pid, pl.pin_id, tab_id, pl.bind_gen);
      }
      const uint64_t new_bind_gen = AllocPinGen();
      pl.bind_gen = new_bind_gen;
      if (auto reused = GlobalPinRestoreSM().OnUserExplicitPin(
              {pid, tab_id}, pl.pin_id, new_bind_gen,
              reinterpret_cast<uintptr_t>(this), resolved);
          reused.has_value() && pl.pin_id.empty()) {
        pl.pin_id = std::move(*reused);
        pl.pin_synced = false;
        RequestCoalescedProfileRead(pid, NextRequiredReadbackEpoch(pid));
      }
    }
    SaveSessionTab(wc);
  } else if (auto it = placements.find(tab_id);
             it != placements.end() && it->second.essential_id.empty() &&
             (!it->second.pinned_url.empty() ||
              !it->second.reset_from_url.empty())) {
    // Favorite-bound tabs (`!essential_id.empty()`) do not own `pinnedTabs`
    // records, so unpinning them must not enter pin-table unpin transactions.
    const std::string prev_pinned_url = it->second.pinned_url;
    it->second.pinned_url.clear();
    it->second.reset_from_url.clear();
    if (!it->second.pin_id.empty()) {
      const std::string unpin_id = it->second.pin_id;
      const uint64_t origin_bind_gen =
          it->second.bind_gen != 0 ? it->second.bind_gen : AllocPinGen();
      if (HasActiveProfileSpaceMigration(pid)) {
        const base::DictValue* cached =
            cached_favorites_profile_id_ == pid ? FindPin(unpin_id) : nullptr;
        const bool confirmed =
            it->second.pin_synced || !it->second.pin_space.empty();
        if (cached || confirmed) {
          std::string origin_space = it->second.pin_space;
          if (origin_space.empty() && cached) {
            if (const std::string* sp = cached->FindString("spaceId")) {
              origin_space = *sp;
            }
          }
          QueueDeferredMigrationDelete(pid, unpin_id, prev_pinned_url,
                                       origin_space, /*save_undo=*/false,
                                       std::nullopt);
        }
      } else if (is_explicit_user_toggle) {
        const uint64_t min_ep = NextRequiredReadbackEpoch(pid);
        if (it->second.bind_gen != 0) {
          ReleaseTabPinHolder(pid, unpin_id, tab_id, it->second.bind_gen);
        }
        GlobalPinRestoreSM().OnUserExplicitUnpin(
            {pid, tab_id}, unpin_id, reinterpret_cast<uintptr_t>(this),
            origin_bind_gen, prev_pinned_url, min_ep);
        it->second.ClearPinBinding(AllocPinGen(), /*clear_folder=*/false);
        RequestCoalescedProfileRead(pid, min_ep);
      }
      if (!IsPinManaged(pid, unpin_id)) {
        pin_title_state_.erase({pid, unpin_id});
      }
    }
    SaveSessionTab(wc);
  }
}

void ZanInvarSidebar::HandleUndoCloseTabPinRestore(
    const std::string& pid,
    int tab_id,
    const zan::ClosedTabRecord& rec,
    const std::set<std::string>& profile_spaces) {
  if (!SidebarMatchesRegularProfile(this, pid) || tab_id <= 0 || !rec.pinned) {
    return;
  }
  TabPlacement& pl = tab_placements_by_profile_[pid][tab_id];
  if (!pl.essential_id.empty()) {
    return;
  }
  if (pl.pin_id.empty() && !rec.pin_id.empty()) {
    pl.pin_id = rec.pin_id;
  }
  if (pl.bind_gen == 0) {
    pl.bind_gen = AllocPinGen();
  }
  const bool ready =
      cached_favorites_profile_id_ == pid && folders_loaded_for_profile_;
  const bool writable = IsProfileWritableForPinReconcile(pid);
  const std::string orig_space =
      !rec.space_id.empty() ? rec.space_id : pl.space_id;
  const std::string orig_folder =
      !rec.folder_id.empty() ? rec.folder_id : pl.folder_id;
  bool orig_folder_valid = orig_folder.empty();
  if (!orig_folder_valid && ready) {
    for (const base::Value& fitem : cached_folders_) {
      if (const base::DictValue* fd = fitem.GetIfDict()) {
        const std::string* fid = fd->FindString("id");
        const std::string* fsp = fd->FindString("spaceId");
        if (fid && *fid == orig_folder &&
            (!fsp || fsp->empty() || *fsp == orig_space)) {
          orig_folder_valid = true;
          break;
        }
      }
    }
  }
  const bool has_snap = !pl.pin_id.empty() && HasPinSnapshot(pid, pl.pin_id);
  const bool has_rcpt =
      !pl.pin_id.empty() && FindPinUndoReceipt(pid, pl.pin_id).has_value();
  const bool orig_valid = orig_space.empty()
                              ? profile_spaces.empty()
                              : profile_spaces.contains(orig_space);
  ExplicitUndoInput in;
  in.orig_space_id = orig_space;
  in.orig_folder_id = orig_folder;
  in.orig_pinned_url = !pl.pinned_url.empty() ? pl.pinned_url : rec.url;
  in.pin_id = pl.pin_id;
  in.bind_gen = pl.bind_gen;
  in.init_loc_edit_gen = pl.loc_edit_gen;
  in.live_loc_edit_gen = pl.loc_edit_gen;
  in.current_read_epoch = cached_profile_read_epoch_;
  in.profile_pins_ready = ready && spaces_loaded_;
  in.profile_writable = writable;
  in.migrating = HasActiveProfileSpaceMigration(pid);
  in.verify_pending =
      !pl.pin_id.empty() && pins_pending_verify_.contains({pid, pl.pin_id});
  in.remove_in_flight =
      !pl.pin_id.empty() && IsPinRemoveInFlight(pid, pl.pin_id);
  in.pin_managed = !pl.pin_id.empty() && IsPinManaged(pid, pl.pin_id);
  in.pending_removed =
      !pl.pin_id.empty() && IsPinSuppressedByReconciler(pid, pl.pin_id);
  in.pin_removed = pl.pin_removed;
  in.retired =
      !pl.pin_id.empty() && ReconcilerRetiredPinIds().contains({pid, pl.pin_id});
  in.user_moved_unsynced = rec.user_moved_unsynced;
  in.has_live_pin = ready && !pl.pin_id.empty() && FindPin(pl.pin_id) != nullptr;
  in.disk_tombstoned = ready && !pl.pin_id.empty() &&
                       cached_pin_tombstone_ids_.contains(pl.pin_id);
  in.legacy_tombstoned =
      ready && pl.pin_id.empty() && !in.orig_pinned_url.empty() &&
      !in.has_live_pin &&
      (cached_pin_tombstone_ids_.contains(
           DeterministicPinId(orig_space, {}, in.orig_pinned_url)) ||
       (!orig_folder.empty() &&
        cached_pin_tombstone_ids_.contains(
            DeterministicPinId(orig_space, orig_folder, in.orig_pinned_url))));
  in.has_revive_state =
      has_snap || has_rcpt ||
      (!pl.pin_id.empty() && HasPendingRemoveUndo(pid, pl.pin_id));
  // When the pin is absent from cached_pins_, defer to a fresh store read so
  // DrainPinRestoreSMForProfile can evaluate syncTombstones via
  // EvaluateReadbackTombstone instead of trusting an unchecked receipt.
  if (!in.has_live_pin && !pl.pin_id.empty()) {
    in.min_read_epoch = NextRequiredReadbackEpoch(pid);
  }
  in.live_pin_synced = pl.pin_synced;
  in.orig_space_valid = orig_valid;
  in.orig_space_deleted =
      !orig_space.empty() &&
      IsRestoreSpaceDeleted(cached_deleted_space_ids_, pid, orig_space);
  in.orig_folder_valid = orig_folder_valid;
  const RestoreDecision d =
      GlobalPinRestoreSM().OnExplicitUndo({pid, tab_id}, in);
  if (d.action == RestoreActionKind::kDefer) {
    RequestCoalescedProfileRead(pid, NextRequiredReadbackEpoch(pid));
    return;
  }
  ApplyPinRestoreDecision(pid, d, nullptr);
}

void ZanInvarSidebar::HandleNativeRestoreTabPinRestore(
    const std::string& pid,
    int tab_id,
    const std::string& orig_space_id,
    const std::string& orig_folder_id) {
  if (!SidebarMatchesRegularProfile(this, pid) || tab_id <= 0) {
    return;
  }
  TabPlacement* pl = FindTabPlacement(pid, tab_id);
  if (!pl || !pl->essential_id.empty() ||
      (pl->pin_id.empty() && pl->pinned_url.empty())) {
    return;
  }
  if (pl->bind_gen == 0) {
    pl->bind_gen = AllocPinGen();
  }
  const bool ready =
      cached_favorites_profile_id_ == pid && folders_loaded_for_profile_;
  const bool writable = IsProfileWritableForPinReconcile(pid);
  std::set<std::string> valid_spaces;
  for (const base::Value& sp_item : cached_spaces_) {
    const base::DictValue* sp = sp_item.GetIfDict();
    if (!sp || EffectiveSpaceProfileId(*sp) != pid) {
      continue;
    }
    if (const std::string* sid = sp->FindString("id"); sid && !sid->empty()) {
      valid_spaces.insert(*sid);
    }
  }
  const std::string eff_space =
      !orig_space_id.empty() ? orig_space_id : pl->space_id;
  const std::string eff_folder =
      !orig_folder_id.empty() ? orig_folder_id : pl->folder_id;
  bool orig_folder_valid = eff_folder.empty();
  if (!orig_folder_valid && ready) {
    for (const base::Value& fitem : cached_folders_) {
      if (const base::DictValue* fd = fitem.GetIfDict()) {
        const std::string* fid = fd->FindString("id");
        const std::string* fsp = fd->FindString("spaceId");
        if (fid && *fid == eff_folder &&
            (!fsp || fsp->empty() || *fsp == eff_space)) {
          orig_folder_valid = true;
          break;
        }
      }
    }
  }
  const bool has_live =
      ready && ((!pl->pin_id.empty() && FindPin(pl->pin_id) != nullptr) ||
                (pl->pin_id.empty() && !pl->pinned_url.empty() &&
                 HasLivePinForSpaceUrl(eff_space, pl->pinned_url)));
  const bool has_revive =
      !pl->pin_id.empty() &&
      (HasPinSnapshot(pid, pl->pin_id) ||
       FindPinUndoReceipt(pid, pl->pin_id).has_value() ||
       HasPendingRemoveUndo(pid, pl->pin_id));
  ExplicitUndoInput in;
  in.orig_space_id = eff_space;
  in.orig_folder_id = eff_folder;
  in.orig_pinned_url = pl->pinned_url;
  in.pin_id = pl->pin_id;
  in.bind_gen = pl->bind_gen;
  in.init_loc_edit_gen = pl->loc_edit_gen;
  in.live_loc_edit_gen = pl->loc_edit_gen;
  in.current_read_epoch = cached_profile_read_epoch_;
  in.profile_pins_ready = ready && spaces_loaded_;
  in.profile_writable = writable;
  in.migrating = HasActiveProfileSpaceMigration(pid);
  in.verify_pending =
      !pl->pin_id.empty() && pins_pending_verify_.contains({pid, pl->pin_id});
  in.remove_in_flight =
      !pl->pin_id.empty() && IsPinRemoveInFlight(pid, pl->pin_id);
  in.pin_managed = !pl->pin_id.empty() && IsPinManaged(pid, pl->pin_id);
  in.pending_removed =
      !pl->pin_id.empty() && IsPinSuppressedByReconciler(pid, pl->pin_id);
  in.pin_removed = pl->pin_removed;
  in.retired =
      !pl->pin_id.empty() && ReconcilerRetiredPinIds().contains({pid, pl->pin_id});
  in.has_live_pin = has_live;
  in.has_revive_state = has_revive;
  if (!in.has_live_pin && (!pl->pin_id.empty() || !pl->pinned_url.empty())) {
    in.min_read_epoch = NextRequiredReadbackEpoch(pid);
  }
  in.live_pin_synced = pl->pin_synced;
  in.orig_space_valid =
      eff_space.empty() ? valid_spaces.empty() : valid_spaces.contains(eff_space);
  in.orig_space_deleted =
      !eff_space.empty() &&
      IsRestoreSpaceDeleted(cached_deleted_space_ids_, pid, eff_space);
  in.orig_folder_valid = orig_folder_valid;
  const RestoreDecision d =
      GlobalPinRestoreSM().OnExplicitUndo({pid, tab_id}, in);
  if (d.action == RestoreActionKind::kDefer) {
    RequestCoalescedProfileRead(pid, NextRequiredReadbackEpoch(pid));
    return;
  }
  ApplyPinRestoreDecision(pid, d, nullptr);
}

void ZanInvarSidebar::ReconcileImportedTabPlacement(
    const std::string& profile_id,
    int tab_id) {
  auto p_it = tab_placements_by_profile_.find(profile_id);
  if (p_it == tab_placements_by_profile_.end()) {
    return;
  }
  auto t_it = p_it->second.find(tab_id);
  if (t_it == p_it->second.end()) {
    return;
  }
  std::set<std::string> valid_space_ids;
  std::string first_profile_space;
  for (const base::Value& sp_item : cached_spaces_) {
    const base::DictValue* sp = sp_item.GetIfDict();
    if (!sp || EffectiveSpaceProfileId(*sp) != profile_id) {
      continue;
    }
    if (const std::string* sid = sp->FindString("id"); sid && !sid->empty()) {
      if (first_profile_space.empty()) {
        first_profile_space = *sid;
      }
      valid_space_ids.insert(*sid);
    }
  }
  // Only reconcile synchronously once the profile's spaces are loaded; cold
  // startup restores reconcile when OnSharedStoreRead delivers cached_spaces_.
  if (valid_space_ids.empty()) {
    return;
  }
  TabPlacement& pl = t_it->second;
  if ((!pl.space_id.empty() || pl.folder_id.empty()) &&
      !valid_space_ids.contains(pl.space_id)) {
    pl.space_id = valid_space_ids.contains(active_space_id_)
                      ? active_space_id_
                      : first_profile_space;
  }
  if (!pl.folder_id.empty() && folders_loaded_for_profile_ &&
      cached_favorites_profile_id_ == profile_id) {
    bool folder_ok = false;
    for (const base::Value& item : cached_folders_) {
      const base::DictValue* fd = item.GetIfDict();
      if (!fd) {
        continue;
      }
      const std::string* fid = fd->FindString("id");
      if (!fid || *fid != pl.folder_id) {
        continue;
      }
      const std::string* fspace = fd->FindString("spaceId");
      if (!fspace || fspace->empty() || *fspace == pl.space_id) {
        folder_ok = true;
      }
      break;
    }
    if (!folder_ok) {
      pl.folder_id.clear();
    }
  }
}

void ZanInvarSidebar::HandleInsertedPinnedTabRestore(
    const std::string& pid,
    int tab_id,
    const std::string& orig_space_id,
    const std::string& orig_folder_id) {
  if (!SidebarMatchesRegularProfile(this, pid) || tab_id <= 0) {
    return;
  }
  const TabPlacement* pl = FindTabPlacement(pid, tab_id);
  if (!pl || !pl->essential_id.empty() ||
      (pl->pin_id.empty() && pl->pinned_url.empty())) {
    return;
  }
  const bool has_revive =
      !pl->pin_id.empty() &&
      (HasPinSnapshot(pid, pl->pin_id) ||
       FindPinUndoReceipt(pid, pl->pin_id).has_value() ||
       HasPendingRemoveUndo(pid, pl->pin_id));
  const bool pin_managed =
      !pl->pin_id.empty() && IsPinManaged(pid, pl->pin_id);
  if (ShouldTreatImportedPinAsExplicitRestore(
          IsNativeRestoreTabCommandActive(), has_revive, pin_managed)) {
    HandleNativeRestoreTabPinRestore(pid, tab_id, orig_space_id,
                                     orig_folder_id);
  } else {
    HandleImportedTabPinRestore(pid, tab_id, orig_space_id, orig_folder_id);
  }
}

void ZanInvarSidebar::HandleImportedTabPinRestore(
    const std::string& pid,
    int tab_id,
    const std::string& orig_space_id,
    const std::string& orig_folder_id) {
  if (!SidebarMatchesRegularProfile(this, pid) || tab_id <= 0) {
    return;
  }
  TabPlacement* pl = FindTabPlacement(pid, tab_id);
  if (!pl || !pl->essential_id.empty() ||
      (pl->pin_id.empty() && pl->pinned_url.empty())) {
    return;
  }
  if (pl->bind_gen == 0) {
    pl->bind_gen = AllocPinGen();
  }
  const bool ready =
      cached_favorites_profile_id_ == pid && folders_loaded_for_profile_;
  std::set<std::string> valid_spaces;
  for (const base::Value& sp_item : cached_spaces_) {
    const base::DictValue* sp = sp_item.GetIfDict();
    if (!sp || EffectiveSpaceProfileId(*sp) != pid) {
      continue;
    }
    if (const std::string* sid = sp->FindString("id"); sid && !sid->empty()) {
      valid_spaces.insert(*sid);
    }
  }
  const std::string eff_space =
      !orig_space_id.empty() ? orig_space_id : pl->space_id;
  const std::string eff_folder =
      !orig_folder_id.empty() ? orig_folder_id : pl->folder_id;
  const bool has_live =
      ready && ((!pl->pin_id.empty() && FindPin(pl->pin_id) != nullptr) ||
                (pl->pin_id.empty() && !pl->pinned_url.empty() &&
                 HasLivePinForSpaceUrl(eff_space, pl->pinned_url)));
  bool legacy_tomb = false;
  if (ready && pl->pin_id.empty() && !pl->pinned_url.empty() && !has_live) {
    legacy_tomb =
        cached_pin_tombstone_ids_.contains(
            DeterministicPinId(eff_space, {}, pl->pinned_url)) ||
        (!eff_folder.empty() &&
         cached_pin_tombstone_ids_.contains(
             DeterministicPinId(eff_space, eff_folder, pl->pinned_url)));
  }
  PassiveImportInput in;
  in.orig_space_id = eff_space;
  in.orig_folder_id = eff_folder;
  in.orig_pinned_url = pl->pinned_url;
  in.pin_id = pl->pin_id;
  in.bind_gen = pl->bind_gen;
  in.loc_edit_gen = pl->loc_edit_gen;
  in.current_read_epoch = cached_profile_read_epoch_;
  in.profile_pins_ready = ready && spaces_loaded_;
  in.is_active_undo = in_explicit_undo_restore_;
  in.has_user_pin_intent = pl->user_pin_intent_gen != 0;
  in.has_live_pin = has_live;
  in.disk_tombstoned = ready && !pl->pin_id.empty() &&
                       cached_pin_tombstone_ids_.contains(pl->pin_id);
  in.legacy_tombstoned = legacy_tomb;
  in.orig_space_valid =
      eff_space.empty() ? valid_spaces.empty() : valid_spaces.contains(eff_space);
  in.orig_space_deleted =
      !eff_space.empty() &&
      IsRestoreSpaceDeleted(cached_deleted_space_ids_, pid, eff_space);
  const RestoreDecision d =
      GlobalPinRestoreSM().OnPassiveImport({pid, tab_id}, in);
  if (d.action == RestoreActionKind::kDefer) {
    RequestCoalescedProfileRead(pid, NextRequiredReadbackEpoch(pid));
    return;
  }
  ApplyPinRestoreDecision(pid, d, nullptr);
}

void ZanInvarSidebar::UpdateCachedTombstonesFromStoreRead(
    const std::string& profile_id,
    const std::string& global_status,
    const base::DictValue* global,
    const std::string& profile_status,
    const base::DictValue* prof) {
  if (global_status == "ok" || global_status == "not_found") {
    cached_deleted_space_ids_.clear();
    if (global) {
      if (const base::DictValue* gt = global->FindDict("syncTombstones")) {
        if (const base::ListValue* stl = gt->FindList("spaces")) {
          for (const base::Value& tv : *stl) {
            const base::DictValue* td = tv.GetIfDict();
            const std::string* sid = td ? td->FindString("id") : nullptr;
            const std::optional<double> del =
                td ? td->FindDouble("deleted_at_ms") : std::nullopt;
            if (sid && !sid->empty() && del && *del > 0.0) {
              const std::string* own = td->FindString("profileId");
              const std::string owner =
                  (own && !own->empty()) ? *own : std::string("Default");
              cached_deleted_space_ids_.insert({owner, *sid});
            }
          }
        }
      }
    }
  }
  if (profile_id == GetActiveProfileId() &&
      (profile_status == "ok" || profile_status == "not_found")) {
    cached_pin_tombstone_ids_.clear();
    if (prof) {
      if (const base::DictValue* st = prof->FindDict("syncTombstones")) {
        if (const base::ListValue* tl = st->FindList("pinnedTabs")) {
          for (const base::Value& tv : *tl) {
            const base::DictValue* td = tv.GetIfDict();
            const std::string* tid = td ? td->FindString("id") : nullptr;
            const std::optional<double> del =
                td ? td->FindDouble("deleted_at_ms") : std::nullopt;
            if (tid && !tid->empty() && del && *del > 0.0) {
              cached_pin_tombstone_ids_.insert(*tid);
            }
          }
        }
      }
    }
  }
}

bool ZanInvarSidebar::HasLivePinForSpaceUrl(const std::string& space_id,
                                            const std::string& url) const {
  if (url.empty()) {
    return false;
  }
  for (const base::Value& item : cached_pins_) {
    const base::DictValue* pin = item.GetIfDict();
    const std::string* u = pin ? pin->FindString("url") : nullptr;
    if (!u || *u != url) {
      continue;
    }
    const std::string* sp = pin->FindString("spaceId");
    const std::string_view psp = sp ? std::string_view(*sp) : std::string_view();
    if (psp == space_id) {
      return true;
    }
  }
  return false;
}

void ZanInvarSidebar::PinFiledTabsForSpaceIntoFolder(
    const std::string& profile_id,
    const std::string& folder_id,
    bool shows_profile,
    BrowserWindowInterface* browser,
    const std::vector<int>& filed) {
  auto record_filed = [&](int tid) {
    auto& f = spaces_in_folders_[folder_id].filed;
    if (std::ranges::find(f, tid) == f.end()) {
      f.push_back(tid);
    }
  };
  auto record_and_enqueue_if_unpinned = [&](int tid) {
    const TabPlacement* pl = FindTabPlacement(profile_id, tid);
    if (!pl || !pl->pin_id.empty() || !pl->pinned_url.empty() ||
        !pl->essential_id.empty()) {
      return;
    }
    record_filed(tid);
    pending_filed_pins_[{profile_id, tid}] = {folder_id, pl->loc_edit_gen};
  };
  if (shows_profile && browser) {
    TabStripModel* model = browser->GetTabStripModel();
    base::WeakPtr<ZanInvarSidebar> self = weak_factory_.GetWeakPtr();
    base::WeakPtr<BrowserWindowInterface> live = browser->GetWeakPtr();
    const uint64_t start_rev = profile_revision_;
    snapshot_batch_.Begin();
    for (size_t i = 0; i < filed.size(); ++i) {
      const int tid = filed[i];
      const std::optional<int> index = FindTabIndexById(model, tid);
      if (!index || model->IsTabPinned(*index)) {
        continue;
      }
      record_filed(tid);
      MarkExplicitUserPinIntent(profile_id, tid);
      model->SetTabPinned(*index, true);
      if (!self) {
        return;
      }
      if (profile_revision_ != start_rev || !live ||
          GetActiveBrowser() != live.get() ||
          live->GetTabStripModel() != model ||
          GetActiveProfileId() != profile_id) {
        for (size_t j = i + 1; j < filed.size(); ++j) {
          record_and_enqueue_if_unpinned(filed[j]);
        }
        break;
      }
      if (const std::optional<int> now = FindTabIndexById(model, tid)) {
        SyncPinnedUrlForTab(model, *now);
      }
    }
    snapshot_batch_.End();
  } else {
    for (const int tid : filed) {
      record_and_enqueue_if_unpinned(tid);
    }
  }
}

void ZanInvarSidebar::FlushPendingFiledPinsOnProfileSwitch() {
  BrowserWindowInterface* active = GetActiveBrowser();
  if (!active) {
    return;
  }
  const std::string cur_pid = GetActiveProfileId();
  std::vector<std::pair<int, PendingFiledPin>> to_pin;
  for (auto it = pending_filed_pins_.begin();
       it != pending_filed_pins_.end();) {
    if (it->first.first == cur_pid) {
      to_pin.emplace_back(it->first.second, std::move(it->second));
      it = pending_filed_pins_.erase(it);
    } else {
      ++it;
    }
  }
  if (to_pin.empty()) {
    return;
  }
  TabStripModel* model = active->GetTabStripModel();
  if (!model) {
    return;
  }
  base::WeakPtr<ZanInvarSidebar> self = weak_factory_.GetWeakPtr();
  base::WeakPtr<BrowserWindowInterface> live = active->GetWeakPtr();
  const uint64_t start_rev = profile_revision_;
  struct ScopedBatch {
    base::WeakPtr<ZanInvarSidebar> sb;
    explicit ScopedBatch(base::WeakPtr<ZanInvarSidebar> s) : sb(std::move(s)) {
      if (sb) {
        sb->snapshot_batch_.Begin();
      }
    }
    ~ScopedBatch() {
      if (sb) {
        sb->snapshot_batch_.End();
      }
    }
  } batch(self);
  for (size_t i = 0; i < to_pin.size(); ++i) {
    const int tid = to_pin[i].first;
    const PendingFiledPin& entry = to_pin[i].second;
    const TabPlacement* pl = FindTabPlacement(cur_pid, tid);
    if (!pl || pl->folder_id != entry.folder_id ||
        pl->loc_edit_gen != entry.loc_edit_gen) {
      continue;
    }
    const std::optional<int> idx = FindTabIndexById(model, tid);
    if (!idx || model->IsTabPinned(*idx)) {
      continue;
    }
    MarkExplicitUserPinIntent(cur_pid, tid);
    model->SetTabPinned(*idx, true);
    if (!self) {
      return;
    }
    if (profile_revision_ != start_rev || !live ||
        GetActiveBrowser() != live.get() ||
        live->GetTabStripModel() != model || GetActiveProfileId() != cur_pid) {
      for (size_t j = i + 1; j < to_pin.size(); ++j) {
        pending_filed_pins_[{cur_pid, to_pin[j].first}] =
            std::move(to_pin[j].second);
      }
      return;
    }
    if (const std::optional<int> now = FindTabIndexById(model, tid)) {
      SyncPinnedUrlForTab(model, *now);
    }
  }
}

void ZanInvarSidebar::PruneOrphanEssentialBindings(
    const std::string& profile_id) {
  if (cached_favorites_profile_id_ != profile_id) {
    return;
  }
  auto p_it = tab_placements_by_profile_.find(profile_id);
  if (p_it == tab_placements_by_profile_.end()) {
    return;
  }
  std::set<std::string> live_ids;
  for (const base::Value& item : cached_favorites_) {
    if (const base::DictValue* d = item.GetIfDict()) {
      if (const std::string* id = d->FindString("id"); id && !id->empty()) {
        live_ids.insert(*id);
      }
    }
  }
  std::set<std::string> valid_spaces;
  std::string first_profile_space;
  for (const base::Value& sp_item : cached_spaces_) {
    const base::DictValue* sp = sp_item.GetIfDict();
    if (!sp || EffectiveSpaceProfileId(*sp) != profile_id) {
      continue;
    }
    if (const std::string* sid = sp->FindString("id"); sid && !sid->empty()) {
      if (first_profile_space.empty()) {
        first_profile_space = *sid;
      }
      valid_spaces.insert(*sid);
    }
  }
  const std::string fallback_space =
      (GetActiveProfileId() == profile_id &&
       valid_spaces.contains(active_space_id_))
          ? active_space_id_
          : first_profile_space;
  std::vector<std::pair<int, uint64_t>> to_unpin;
  base::WeakPtr<ZanInvarSidebar> weak = weak_factory_.GetWeakPtr();
  for (auto& [tab_id, pl] : p_it->second) {
    if (!pl.essential_id.empty() && !live_ids.contains(pl.essential_id)) {
      if (!pl.pin_id.empty()) {
        OnPinBindingChanged(profile_id, tab_id);
      }
      pl.essential_id.clear();
      const uint64_t bgen = pl.ClearPinBinding(AllocPinGen());
      if (pl.space_id.empty()) {
        pl.space_id = fallback_space;
      }
      to_unpin.push_back({tab_id, bgen});
    }
  }
  for (const auto& [tab_id, exp_bgen] : to_unpin) {
    if (const TabPlacement* cur_pl = FindTabPlacement(profile_id, tab_id);
        cur_pl && cur_pl->bind_gen == exp_bgen &&
        cur_pl->essential_id.empty() && cur_pl->pin_id.empty()) {
      UnpinTabAndSave(profile_id, tab_id);
    }
    if (!weak) {
      return;
    }
  }
}

void ZanInvarSidebar::HandleTabReplacedInPinRestoreSM(const std::string& pid,
                                                      int old_tab_id,
                                                      int new_tab_id) {
  const uint64_t ep = NextRequiredReadbackEpoch(pid);
  const TabReplaceOutcome out =
      GlobalPinRestoreSM().OnTabReplaced(pid, old_tab_id, new_tab_id, ep);
  if (out.reschedule_deferred_unpin) {
    ScheduleDeferredUnpinTask(pid, new_tab_id, out.deferred_unpin_bind_gen,
                              out.deferred_unpin_loc_edit_gen);
  }
  if (out.need_reread) {
    RequestCoalescedProfileRead(pid, ep);
  }
}

void ZanInvarSidebar::HandleTabClosedInPinRestoreSM(const std::string& pid,
                                                    int tab_id,
                                                    uint64_t bind_gen) {
  GlobalPinRestoreSM().OnTabClosed({pid, tab_id}, bind_gen);
  auto& m = PendingHandOffTickets();
  if (auto it = m.find({pid, tab_id}); it != m.end()) {
    std::vector<HandOffTicket> tickets = std::move(it->second);
    m.erase(it);
    const uint64_t ep = NextRequiredReadbackEpoch(pid);
    bool any_reread = false;
    for (const HandOffTicket& t : tickets) {
      const InstallRestoreOutcome c_out =
          GlobalPinRestoreSM().CancelTabHandOff(t, ep);
      any_reread = any_reread || c_out.need_reread;
    }
    if (any_reread) {
      RequestCoalescedProfileRead(pid, ep);
    }
  }
}

void ZanInvarSidebar::HandleTabDetachedForHandOff(const std::string& pid,
                                                  int tab_id,
                                                  uint64_t bind_gen) {
  auto ticket = GlobalPinRestoreSM().BeginTabHandOff(
      {pid, tab_id}, reinterpret_cast<uintptr_t>(this), bind_gen);
  if (!ticket.has_value()) {
    return;
  }
  PendingHandOffTickets()[{pid, tab_id}].push_back(*ticket);
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(
          [](std::string profile_id, int tid, HandOffTicket tk) {
            auto& m = PendingHandOffTickets();
            auto it = m.find({profile_id, tid});
            if (it == m.end()) {
              return;
            }
            auto& vec = it->second;
            const size_t erased = std::erase_if(vec, [&](const HandOffTicket& c) {
              return c.ticket_id == tk.ticket_id;
            });
            if (vec.empty()) {
              m.erase(it);
            }
            if (erased == 0) {
              return;
            }
            const uint64_t ep = NextRequiredReadbackEpoch(profile_id);
            const InstallRestoreOutcome out =
                GlobalPinRestoreSM().CancelTabHandOff(tk, ep);
            if (out.need_reread) {
              PinTxnHelpers::RequestProfileReadForLiveSidebars(profile_id, ep);
            }
          },
          pid, tab_id, *ticket));
}

void ZanInvarSidebar::HandleTabInsertedAfterHandOff(const std::string& pid,
                                                    int tab_id) {
  auto& m = PendingHandOffTickets();
  auto it = m.find({pid, tab_id});
  if (it == m.end()) {
    return;
  }
  std::vector<HandOffTicket> tickets = std::move(it->second);
  m.erase(it);
  const uint64_t ep = NextRequiredReadbackEpoch(pid);
  bool any_reread = false;
  bool any_resched = false;
  uint64_t resched_bind = 0;
  uint64_t resched_loc = 0;
  for (const HandOffTicket& ticket : tickets) {
    const InstallRestoreOutcome out = GlobalPinRestoreSM().CompleteTabHandOff(
        ticket, {pid, tab_id}, reinterpret_cast<uintptr_t>(this), ep);
    if (!out.installed) {
      const InstallRestoreOutcome c_out =
          GlobalPinRestoreSM().CancelTabHandOff(ticket, ep);
      any_reread = any_reread || c_out.need_reread;
      continue;
    }
    if (out.need_reschedule_deferred_unpin) {
      any_resched = true;
      resched_bind = out.expected_bind_gen;
      resched_loc = out.expected_loc_edit_gen;
    }
    any_reread = any_reread || out.need_reread;
  }
  if (any_resched) {
    ScheduleDeferredUnpinTask(pid, tab_id, resched_bind, resched_loc);
  }
  if (any_reread) {
    RequestCoalescedProfileRead(pid, ep);
  }
}

void ZanInvarSidebar::ScheduleDeferredUnpinTask(const std::string& profile_id,
                                                int tab_id,
                                                uint64_t bind_gen,
                                                uint64_t loc_edit_gen) {
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(&ZanInvarSidebar::OnDeferredUnpinTimerFired,
                     weak_factory_.GetWeakPtr(), profile_id, tab_id, bind_gen,
                     loc_edit_gen));
}

void ZanInvarSidebar::OnDeferredUnpinTimerFired(const std::string& profile_id,
                                                int tab_id,
                                                uint64_t bind_gen,
                                                uint64_t loc_edit_gen) {
  const TabPlacement* pl = FindTabPlacement(profile_id, tab_id);
  const uint64_t live_bind = pl ? pl->bind_gen : 0;
  const uint64_t live_loc = pl ? pl->loc_edit_gen : 0;
  const bool pin_empty = !pl || pl->pin_id.empty();
  const bool ess_empty = !pl || pl->essential_id.empty();
  const bool has_intent = pl && pl->user_pin_intent_gen != 0;
  if (GlobalPinRestoreSM().OnDeferredUnpinTaskFired(
          {profile_id, tab_id}, bind_gen, loc_edit_gen, live_bind, live_loc,
          pin_empty, ess_empty, has_intent)) {
    UnpinTabAndSave(profile_id, tab_id);
  }
}

void ZanInvarSidebar::ApplyPinRestoreDecision(
    const std::string& profile_id,
    const zan::RestoreDecision& decision,
    const zan::DecisionToken* token) {
  auto confirm = [&]() {
    if (token) {
      GlobalPinRestoreSM().ConfirmExecutedOp(*token);
    }
  };
  TabPlacement* pl = FindTabPlacement(profile_id, decision.tab_id);
  switch (decision.action) {
    case RestoreActionKind::kNone:
    case RestoreActionKind::kDefer:
      return;
    case RestoreActionKind::kKeepLive:
      confirm();
      return;
    case RestoreActionKind::kSeedUserMoveBaseline:
      if (pl) {
        if (!decision.restore_space_id.empty()) {
          pl->pin_space = decision.restore_space_id;
        }
        pl->pin_folder.clear();
        pl->pin_synced = true;
      }
      confirm();
      SchedulePinSync();
      return;
    case RestoreActionKind::kReviveSnapshot:
      if (pl && !decision.restore_space_id.empty()) {
        pl->space_id = decision.restore_space_id;
        pl->folder_id = decision.restore_folder_id;
      }
      if (!decision.pin_id.empty()) {
        RevivePin(profile_id, decision.pin_id, decision.tab_id);
      }
      confirm();
      return;
    case RestoreActionKind::kMintWithUserIntent:
      if (pl && !decision.restore_space_id.empty()) {
        pl->space_id = decision.restore_space_id;
        pl->folder_id = decision.restore_folder_id;
      }
      confirm();
      MarkExplicitUserPinIntent(profile_id, decision.tab_id);
      SchedulePinSync();
      return;
    case RestoreActionKind::kPostDeferredUnpin: {
      const uint64_t post_gen =
          pl ? pl->ClearPinBinding(AllocPinGen()) : AllocPinGen();
      bool armed = false;
      if (token) {
        armed = GlobalPinRestoreSM().CompleteDeferredClear(*token, post_gen,
                                                           post_gen);
      } else {
        armed = GlobalPinRestoreSM().ArmDeferredUnpin(
            {profile_id, decision.tab_id}, decision.pre_clear_bind_gen,
            post_gen, post_gen);
      }
      if (armed) {
        ScheduleDeferredUnpinTask(profile_id, decision.tab_id, post_gen,
                                  post_gen);
      }
      return;
    }
  }
}

void ZanInvarSidebar::DrainPinRestoreSMForProfile(
    const std::string& profile_id,
    uint64_t read_started_epoch,
    const std::string& global_status,
    const std::string& profile_status,
    const base::DictValue* prof_dict,
    const base::ListValue* global_spaces,
    const base::DictValue* global_dict) {
  if (!HasPendingPinRestoreSM(profile_id)) {
    return;
  }
  const bool read_ok =
      (profile_status == "ok" || profile_status == "not_found");
  const bool global_ok =
      (global_status == "ok" || global_status == "not_found");
  const bool has_profile_data =
      prof_dict != nullptr || profile_status == "not_found";
  const bool has_spaces_data =
      global_spaces != nullptr || global_status == "not_found" ||
      spaces_loaded_;
  ProfileReadContext ctx;
  ctx.active_profile_id = profile_id;
  ctx.profile_writable = IsProfileWritableForPinReconcile(profile_id);
  ctx.read_complete =
      read_ok && global_ok && has_profile_data && has_spaces_data;
  ctx.migrating = HasActiveProfileSpaceMigration(profile_id);
  ctx.awaiting_verify = HasPendingReceiptVerify(profile_id);
  ctx.read_epoch = read_started_epoch;
  ctx.missing_tab_means_closed = true;
  if (!ctx.read_complete || !ctx.profile_writable || ctx.migrating ||
      ctx.awaiting_verify) {
    return;
  }
  std::set<std::string> disk_pin_ids;
  std::map<std::string, std::string> disk_pin_spaces;
  std::set<std::pair<std::string, std::string>> disk_space_urls;
  std::map<std::string, PinTombstoneAccum> tomb_accums;
  std::map<std::string, std::string> folder_spaces;
  if (prof_dict) {
    if (const base::ListValue* pins = prof_dict->FindList("pinnedTabs")) {
      for (const base::Value& v : *pins) {
        const base::DictValue* d = v.GetIfDict();
        if (const std::string* id = d ? d->FindString("id") : nullptr;
            id && !id->empty()) {
          disk_pin_ids.insert(*id);
          const std::string* sp = d->FindString("spaceId");
          const std::string sp_val = sp ? *sp : std::string();
          if (sp) {
            disk_pin_spaces[*id] = *sp;
          }
          if (const std::string* u = d->FindString("url"); u && !u->empty()) {
            disk_space_urls.insert({sp_val, *u});
          }
        }
      }
    }
    tomb_accums = ParsePinTombstonesFromDict(prof_dict);
    if (const base::ListValue* folders = prof_dict->FindList("folders")) {
      for (const base::Value& item : *folders) {
        if (const base::DictValue* fd = item.GetIfDict()) {
          if (const std::string* fid = fd->FindString("id");
              fid && !fid->empty()) {
            const auto* sp = fd->FindString("spaceId");
            folder_spaces[*fid] = sp ? *sp : std::string();
          }
        }
      }
    }
  }
  if (global_dict) {
    if (const base::DictValue* gt = global_dict->FindDict("syncTombstones")) {
      if (const base::ListValue* stl = gt->FindList("spaces")) {
        for (const base::Value& tv : *stl) {
          const base::DictValue* td = tv.GetIfDict();
          const std::string* sid = td ? td->FindString("id") : nullptr;
          const std::optional<double> del =
              td ? td->FindDouble("deleted_at_ms") : std::nullopt;
          if (sid && !sid->empty() && del && *del > 0.0) {
            const std::string* own = td->FindString("profileId");
            const std::string owner =
                (own && !own->empty()) ? *own : std::string("Default");
            ctx.deleted_spaces.insert({owner, *sid});
          }
        }
      }
    }
  } else if (global_status != "not_found") {
    ctx.deleted_spaces = cached_deleted_space_ids_;
  }
  const base::ListValue* spaces_list =
      global_spaces ? global_spaces
                    : (global_status == "not_found" ? nullptr : &cached_spaces_);
  if (spaces_list) {
    for (const base::Value& sp_item : *spaces_list) {
      const base::DictValue* sp = sp_item.GetIfDict();
      if (!sp || EffectiveSpaceProfileId(*sp) != profile_id) {
        continue;
      }
      if (const std::string* sid = sp->FindString("id");
          sid && !sid->empty()) {
        ctx.valid_space_ids.insert(*sid);
      }
    }
  }
  ctx.has_named_spaces = !ctx.valid_space_ids.empty();
  auto find_profile_browser =
      [&](ZanInvarSidebar* sb) -> BrowserWindowInterface* {
    auto matches = [&](BrowserWindowInterface* b) -> bool {
      Profile* p = b ? b->GetProfile() : nullptr;
      return p && !p->IsOffTheRecord() && !p->IsGuestSession() &&
             ProfileIdForProfile(p) == profile_id;
    };
    if (BrowserWindowInterface* b = sb->GetActiveBrowser(); matches(b)) {
      return b;
    }
    if (BrowserWindowInterface* b = sb->browser_.get(); matches(b)) {
      return b;
    }
    if (auto* mgr =
            sb->browser_ ? ZanWindowGroupManager::GetInstance() : nullptr) {
      if (ZanWindowGroup* group = mgr->GetGroupForHost(sb->browser_)) {
        for (const auto& [prof, member] : group->GetSurvivingMembers()) {
          if (matches(member)) {
            return member;
          }
        }
      }
    }
    return nullptr;
  };
  auto live = CollectLiveSidebars();
  std::map<std::string, std::set<std::pair<uintptr_t, int>>> pin_live_holders;
  for (const auto& sb : live) {
    if (!sb || !SidebarHasRegularProfile(sb.get())) {
      continue;
    }
    BrowserWindowInterface* b = find_profile_browser(sb.get());
    TabStripModel* m = b ? b->GetTabStripModel() : nullptr;
    auto p_it = sb->tab_placements_by_profile_.find(profile_id);
    if (sb->GetActiveProfileId() == profile_id && (!b || !m)) {
      ctx.missing_tab_means_closed = false;
    }
    if (p_it == sb->tab_placements_by_profile_.end()) {
      continue;
    }
    if (!b || !m) {
      ctx.missing_tab_means_closed = false;
      continue;
    }
    const uintptr_t sb_id = reinterpret_cast<uintptr_t>(sb.get());
    for (const auto& [tid, pl] : p_it->second) {
      const auto idx = sb->FindTabIndexById(m, tid);
      const bool pinned = idx.has_value() && m->IsTabPinned(*idx);
      if (pinned && pl.essential_id.empty() && !pl.pin_id.empty()) {
        pin_live_holders[pl.pin_id].insert({sb_id, tid});
      }
      LiveTabReadState lv;
      lv.exists = idx.has_value();
      lv.pinned = pinned;
      lv.essential_empty = pl.essential_id.empty();
      lv.pin_synced = pl.pin_synced;
      lv.has_user_pin_intent = pl.user_pin_intent_gen != 0;
      lv.sidebar_id = sb_id;
      lv.bind_gen = pl.bind_gen;
      lv.loc_edit_gen = pl.loc_edit_gen;
      lv.pin_id = pl.pin_id;
      if (!pl.pin_id.empty()) {
        const bool present = disk_pin_ids.contains(pl.pin_id);
        const auto tit = tomb_accums.find(pl.pin_id);
        const bool has_tomb =
            tit != tomb_accums.end() && tit->second.has_positive_del;
        const std::optional<PinTombstoneStamp> uniq =
            tit != tomb_accums.end() ? tit->second.unique_valid : std::nullopt;
        const auto rcpt = FindPinUndoReceipt(profile_id, pl.pin_id);
        const ReadbackTombstoneEval eval =
            EvaluateReadbackTombstone(read_ok, present, has_tomb, uniq, rcpt);
        lv.has_live_pin = present;
        lv.has_revive_state = HasPinSnapshot(profile_id, pl.pin_id) ||
                              rcpt.has_value() ||
                              HasPendingRemoveUndo(profile_id, pl.pin_id);
        lv.self_remove_receipt_matches =
            rcpt.has_value() && !eval.disk_tombstoned &&
            !eval.clear_stale_receipt;
        lv.disk_tombstoned = has_tomb;
        lv.external_tombstone = eval.disk_tombstoned;
        lv.verify_pending =
            sb->pins_pending_verify_.contains({profile_id, pl.pin_id});
        lv.pending_removed = IsPinSuppressedByReconciler(profile_id, pl.pin_id);
        lv.pin_removed = pl.pin_removed;
        lv.retired = ReconcilerRetiredPinIds().contains({profile_id, pl.pin_id});
        lv.remove_in_flight = IsPinRemoveInFlight(profile_id, pl.pin_id);
        lv.pin_managed = IsPinManaged(profile_id, pl.pin_id);
      }
      const PendingPinRestore* pr =
          GlobalPinRestoreSM().FindPendingRestore({profile_id, tid});
      if (pl.pin_id.empty()) {
        const std::string eff_space = pr ? pr->orig_space_id : pl.space_id;
        const std::string eff_folder = pr ? pr->orig_folder_id : pl.folder_id;
        const std::string eff_url =
            (pr && !pr->orig_pinned_url.empty()) ? pr->orig_pinned_url
                                                 : pl.pinned_url;
        if (!eff_url.empty()) {
          lv.has_live_pin = disk_space_urls.contains({eff_space, eff_url});
          if (!lv.has_live_pin) {
            auto has_tomb_id = [&](const std::string& id) {
              const auto ltit = tomb_accums.find(id);
              return ltit != tomb_accums.end() && ltit->second.has_positive_del;
            };
            lv.legacy_tombstoned =
                has_tomb_id(DeterministicPinId(eff_space, {}, eff_url)) ||
                (!eff_folder.empty() &&
                 has_tomb_id(
                     DeterministicPinId(eff_space, eff_folder, eff_url)));
          }
        }
      }
      if (pr) {
        if (pr->orig_folder_id.empty()) {
          lv.orig_folder_valid = true;
        } else if (auto fit = folder_spaces.find(pr->orig_folder_id);
                   fit != folder_spaces.end()) {
          lv.orig_folder_valid =
              fit->second.empty() || fit->second == pr->orig_space_id;
        }
      }
      if (auto ex = ctx.live_tabs.find(tid);
          ex != ctx.live_tabs.end() && ex->second.exists && !lv.exists) {
        continue;
      }
      ctx.live_tabs[tid] = std::move(lv);
    }
  }
  for (const auto& [id, op] : GlobalPinRestoreSM().unpins()) {
    if (op.profile_id != profile_id || ctx.unpin_probes.contains(op.pin_id)) {
      continue;
    }
    UnpinDrainProbe probe;
    probe.disk_state = disk_pin_ids.contains(op.pin_id)
                           ? UnpinDiskState::kPresent
                           : UnpinDiskState::kConfirmedAbsent;
    if (auto hit = pin_live_holders.find(op.pin_id);
        hit != pin_live_holders.end()) {
      for (const auto& [hsb, htid] : hit->second) {
        if (htid != op.current_tab_id ||
            (op.current_sidebar != 0 && hsb != op.current_sidebar)) {
          probe.other_window_holds_pin = true;
          break;
        }
      }
    }
    probe.pin_managed = IsPinManaged(profile_id, op.pin_id);
    probe.busy = probe.pin_managed ||
                 GlobalPinReconciler().IsAwaitingReadback(profile_id,
                                                          op.pin_id) ||
                 HasDeferredMigrationDelete(profile_id, op.pin_id);
    probe.can_begin_remove = !probe.pin_managed && !probe.busy;
    ctx.unpin_probes[op.pin_id] = probe;
  }
  int processed = 0;
  for (; processed < 64; ++processed) {
    auto peeked = GlobalPinRestoreSM().PeekNextDecision(profile_id, ctx);
    if (!peeked.has_value() ||
        !GlobalPinRestoreSM().CanStartDecision(*peeked, ctx)) {
      break;
    }
    const DecisionToken& tok = peeked->token;
    if (tok.kind == PeekDecisionKind::kClearUnpinOnly) {
      if (!GlobalPinRestoreSM().ConfirmExecutedOp(tok)) {
        break;
      }
      continue;
    }
    if (tok.kind == PeekDecisionKind::kStartUnpinRemove) {
      const PendingUnpinOp* uop =
          GlobalPinRestoreSM().FindPendingUnpin({profile_id, tok.pin_id});
      const std::string rm_url = uop ? uop->orig_pinned_url : std::string();
      std::string origin_space;
      if (auto sit = disk_pin_spaces.find(tok.pin_id);
          sit != disk_pin_spaces.end()) {
        origin_space = sit->second;
      } else if (const base::DictValue* cp =
                     cached_favorites_profile_id_ == profile_id
                         ? FindPin(tok.pin_id)
                         : nullptr) {
        if (const std::string* sp = cp->FindString("spaceId")) {
          origin_space = *sp;
        }
      }
      const uint64_t rgen = AllocPinGen();
      if (!GlobalPinReconciler().BeginExternalOp(
              profile_id, tok.pin_id, PinInflightOp::kRemove, rgen, 0, rm_url,
              /*mark_delete_intent=*/true, std::nullopt, origin_space)) {
        break;
      }
      if (!GlobalPinRestoreSM().ConfirmExecutedOp(tok)) {
        ExecutePinReconcileActions(GlobalPinReconciler().OnOpFinished(
            profile_id, tok.pin_id, PinInflightOp::kRemove, rgen,
            PinOpOutcome::kFailed, std::nullopt, /*writable=*/false, 0,
            NextRequiredReadbackEpoch(profile_id),
            LastStartedProfileReadEpoch(profile_id)));
        break;
      }
      ErasePinSnapshot(profile_id, tok.pin_id);
      ErasePinUndoReceipt(profile_id, tok.pin_id);
      ClearDeferredRemoveUndo(profile_id, tok.pin_id);
      PinReconcileAction act;
      act.kind = PinReconcileActionKind::kRemove;
      act.profile_id = profile_id;
      act.pin_id = tok.pin_id;
      act.op_gen = rgen;
      ExecutePinReconcileActions({std::move(act)});
      ctx.unpin_probes[tok.pin_id].busy = true;
      ctx.unpin_probes[tok.pin_id].can_begin_remove = false;
      continue;
    }
    const auto lv_it = ctx.live_tabs.find(tok.tab_id);
    const uintptr_t target_sb_id =
        lv_it != ctx.live_tabs.end() ? lv_it->second.sidebar_id : 0;
    base::WeakPtr<ZanInvarSidebar> target =
        target_sb_id != 0
            ? PinTxnHelpers::FindLiveSidebarWeakById(live, target_sb_id)
            : nullptr;
    if (!target || !SidebarHasRegularProfile(target.get())) {
      break;
    }
    target->ApplyPinRestoreDecision(profile_id, peeked->restore, &tok);
    ctx.live_tabs.erase(tok.tab_id);
  }
  if (processed == 64 && HasPendingPinRestoreSM(profile_id)) {
    RequestCoalescedProfileRead(profile_id,
                                NextRequiredReadbackEpoch(profile_id));
  } else {
    PinTxnHelpers::PruneIdlePinBarriers(profile_id, read_started_epoch, live);
  }
}

bool ClaimRemovedArchivedTabBackup(const base::DictValue& applied,
                                   const std::string& archive_id,
                                   base::DictValue* backup_item,
                                   std::string* restore_url,
                                   std::string* archived_space_id) {
  bool actually_removed = false;
  if (const base::ListValue* removed =
          applied.FindList("__removed_archivedTabs")) {
    for (const base::Value& rv : *removed) {
      if (const std::string* rstr = rv.GetIfString();
          rstr && *rstr == archive_id) {
        actually_removed = true;
        break;
      }
    }
  }
  if (!actually_removed) {
    return false;
  }
  if (const base::ListValue* removed_items =
          applied.FindList("__removedItems_archivedTabs")) {
    for (const base::Value& item : *removed_items) {
      const base::DictValue* d = item.GetIfDict();
      const std::string* rid_s = d ? d->FindString("id") : nullptr;
      if (rid_s && *rid_s == archive_id) {
        if (backup_item) {
          *backup_item = d->Clone();
        }
        if (restore_url) {
          if (const std::string* u = d->FindString("url"); u && !u->empty()) {
            *restore_url = *u;
          }
        }
        break;
      }
    }
  }
  if (archived_space_id && backup_item) {
    if (const std::string* sp = backup_item->FindString("spaceId");
        sp && !sp->empty()) {
      *archived_space_id = *sp;
    }
  }
  return true;
}

std::optional<base::DictValue> BuildArchivedTabCompensationPatch(
    const base::DictValue& applied,
    const std::string& archive_id,
    base::DictValue backup_item) {
  const base::DictValue* tmap =
      applied.FindDict("__removedTombstone_archivedTabs");
  const base::DictValue* claimed_tomb =
      tmap ? tmap->FindDict(archive_id) : nullptr;
  if (!claimed_tomb) {
    return std::nullopt;
  }
  base::ListValue items;
  items.Append(std::move(backup_item));
  base::DictValue op;
  op.Set("upsert", std::move(items));
  op.Set("ifTombstone", claimed_tomb->Clone());
  op.Set("requireLiveSpace", true);
  base::DictValue ops;
  ops.Set("archivedTabs", std::move(op));
  base::DictValue patch;
  patch.Set("__ops", std::move(ops));
  return patch;
}

void ZanInvarSidebar::BindPreCreatedFavoritePin(
    const std::string& profile_id,
    int tab_id,
    const std::string& url,
    const std::string& pre_created_pin_id,
    const std::string& persist_space,
    const std::string& resolved_folder,
    const base::DictValue& applied) {
  auto& pl = tab_placements_by_profile_[profile_id][tab_id];
  pl.pin_id = pre_created_pin_id;
  pl.pinned_url = std::string(NormalizeEssentialUrl(url));
  pl.pin_space = persist_space;
  pl.pin_folder = resolved_folder;
  pl.pin_synced = true;
  pl.pin_removed = false;
  pl.user_pin_intent_gen = 0;
  pl.failed_create_pin_id.clear();
  pl.failed_create_store_ver = 0;
  pl.failed_create_loc_edit_gen = 0;
  pl.bind_gen = AllocPinGen();
  if (BrowserWindowInterface* browser = GetActiveBrowser()) {
    if (TabStripModel* model = browser->GetTabStripModel()) {
      if (const auto idx = FindTabIndexById(model, tab_id)) {
        SaveSessionTab(model->GetWebContentsAt(*idx));
      }
    }
  }
  if (cached_favorites_profile_id_ == profile_id) {
    if (const base::ListValue* pins = applied.FindList("pinnedTabs")) {
      cached_pins_ = pins->Clone();
      cached_pins_.EraseIf([&](const base::Value& item) {
        const base::DictValue* pin = item.GetIfDict();
        const std::string* pid_s = pin ? pin->FindString("id") : nullptr;
        return !pid_s || IsPinSuppressedByReconciler(profile_id, *pid_s);
      });
    }
  }
}

FavoriteReleaseReceipt::FavoriteReleaseReceipt() = default;
FavoriteReleaseReceipt::FavoriteReleaseReceipt(
    FavoriteReleaseReceipt&&) noexcept = default;
FavoriteReleaseReceipt& FavoriteReleaseReceipt::operator=(
    FavoriteReleaseReceipt&&) noexcept = default;
FavoriteReleaseReceipt::~FavoriteReleaseReceipt() = default;

base::DictValue BuildFavoriteReleasePatch(const std::string& fav_id,
                                          const std::string& pin_id,
                                          const std::string& url,
                                          const std::string& title,
                                          const std::string& persist_space,
                                          const std::string& folder_id,
                                          bool pinned) {
  base::DictValue ops;
  base::DictValue fav_op;
  base::ListValue rem;
  rem.Append(fav_id);
  base::ListValue req_rem;
  req_rem.Append(fav_id);
  fav_op.Set("remove", std::move(rem));
  fav_op.Set("requireRemoved", std::move(req_rem));
  ops.Set("favorites", std::move(fav_op));

  if (pinned && !pin_id.empty()) {
    base::DictValue pin;
    pin.Set("id", pin_id);
    pin.Set("url", url);
    pin.Set("title", title.empty() ? url : title);
    pin.Set("spaceId", persist_space);
    pin.Set("folderId", folder_id);
    base::ListValue ins;
    ins.Append(std::move(pin));
    base::DictValue pin_op;
    pin_op.Set("insert", std::move(ins));
    pin_op.Set("requireLiveSpace", true);
    pin_op.Set("skipTombstoned", true);
    pin_op.Set("failOnSkip", true);
    ops.Set("pinnedTabs", std::move(pin_op));
  }

  base::DictValue patch;
  patch.Set("__ops", std::move(ops));
  return patch;
}

FavoriteReleaseReceipt ParseFavoriteReleaseApplied(
    const std::string& fav_id,
    bool ok,
    const base::DictValue& applied,
    const base::DictValue& fallback_favorite,
    size_t fallback_slot) {
  FavoriteReleaseReceipt out;
  if (!ok || fav_id.empty()) {
    return out;
  }
  if (const base::ListValue* removed_items =
          applied.FindList("__removedItems_favorites")) {
    for (const base::Value& item : *removed_items) {
      const base::DictValue* dict = item.GetIfDict();
      const std::string* id = dict ? dict->FindString("id") : nullptr;
      if (id && *id == fav_id) {
        out.claimed = true;
        out.removed_favorite = dict->Clone();
        break;
      }
    }
  }
  if (!out.claimed) {
    if (const base::ListValue* removed =
            applied.FindList("__removed_favorites")) {
      for (const base::Value& v : *removed) {
        if (const std::string* gone = v.GetIfString(); gone && *gone == fav_id) {
          out.claimed = true;
          out.removed_favorite = fallback_favorite.Clone();
          break;
        }
      }
    }
  }
  if (!out.claimed) {
    return out;
  }
  if (const base::DictValue* tombs =
          applied.FindDict("__removedTombstone_favorites")) {
    if (const base::DictValue* td = tombs->FindDict(fav_id)) {
      out.removed_tombstone = td->Clone();
    }
  }
  std::optional<std::string> prev_id;
  if (const base::DictValue* prevs =
          applied.FindDict("__removedPrevId_favorites")) {
    if (const std::string* pid = prevs->FindString(fav_id)) {
      prev_id = *pid;
    }
  }
  std::optional<int> orig_index;
  if (const base::DictValue* idxs =
          applied.FindDict("__removedIndex_favorites")) {
    orig_index = idxs->FindInt(fav_id);
  }
  const FavoriteRestoreOrderSpec spec =
      BuildFavoriteRestoreOrderSpec(fav_id, prev_id, orig_index, fallback_slot);
  out.removed_prev_id = spec.prev_id;
  out.removed_index = spec.index;
  return out;
}

base::DictValue BuildFavoriteReleaseCompensationPatch(
    const std::string& fav_id,
    base::DictValue removed_favorite,
    std::optional<base::DictValue> removed_tombstone,
    const std::string& removed_prev_id,
    int removed_index,
    const std::string& pre_created_pin_id) {
  base::DictValue ops;
  if (removed_tombstone.has_value()) {
    base::DictValue fav_op;
    base::ListValue upserts;
    upserts.Append(std::move(removed_favorite));
    fav_op.Set("upsert", std::move(upserts));
    fav_op.Set("ifTombstone", std::move(*removed_tombstone));
    base::DictValue restore_order;
    restore_order.Set("id", fav_id);
    restore_order.Set("prevId", removed_prev_id);
    restore_order.Set("index", removed_index);
    fav_op.Set("restoreOrder", std::move(restore_order));
    ops.Set("favorites", std::move(fav_op));
  }

  if (!pre_created_pin_id.empty()) {
    base::DictValue pin_op;
    base::ListValue rem;
    rem.Append(pre_created_pin_id);
    pin_op.Set("remove", std::move(rem));
    ops.Set("pinnedTabs", std::move(pin_op));
  }

  base::DictValue patch;
  if (!ops.empty()) {
    patch.Set("__ops", std::move(ops));
  }
  return patch;
}

void ZanInvarSidebar::HandleReleaseFavorite(const base::DictValue& params,
                                            int32_t reply_surface_id,
                                            uint64_t req_id) {
  const std::string pid = GetActiveProfileId();
  const std::string* id = params.FindString("id");
  const base::DictValue* favorite =
      id && cached_favorites_profile_id_ == pid ? FindFavorite(*id) : nullptr;
  if (std::string err = favorite ? WhyFavoriteStays(pid, *id, params)
                                 : std::string("favorite_not_found");
      !err.empty()) {
    Reply(reply_surface_id, req_id, false, base::Value(std::move(err)));
    return;
  }
  const bool pinned = params.FindBool("pinned").value_or(true);
  const std::string* folder_param = params.FindString("folderId");
  const std::string* space_param = params.FindString("spaceId");
  std::optional<std::string> resolved_space =
      space_param ? *space_param : std::string();
  const std::string resolved_folder =
      folder_param ? *folder_param : std::string();
  if (std::string err = ResolveTabPlace(
          folder_param ? std::make_optional(*folder_param) : std::nullopt,
          resolved_space);
      !err.empty()) {
    Reply(reply_surface_id, req_id, false, base::Value(std::move(err)));
    return;
  }
  const std::string resolved_space_str =
      resolved_space.value_or(std::string());
  std::string persist_space;
  std::string pin_id;
  std::string norm_url;
  std::string fav_title;
  if (pinned) {
    const PersistSpaceResult ps =
        ResolvePersistSpaceState(pid, resolved_space_str);
    if (ps.status != PersistSpaceStatus::kResolved) {
      Reply(reply_surface_id, req_id, false, base::Value("spaces_not_loaded"));
      return;
    }
    persist_space = std::string(ps.space_id);
    if (!persist_space.empty() && persist_space != resolved_space_str) {
      Reply(reply_surface_id, req_id, false, base::Value("space_not_found"));
      return;
    }
    const std::string* raw_url = favorite->FindString("url");
    norm_url = std::string(
        NormalizeEssentialUrl(raw_url ? *raw_url : std::string()));
    if (norm_url.empty()) {
      Reply(reply_surface_id, req_id, false, base::Value("invalid_url"));
      return;
    }
    const std::string* raw_title = favorite->FindString("title");
    fav_title = raw_title ? *raw_title : std::string();
    pin_id = base::Uuid::GenerateRandomV4().AsLowercaseString();
  }
  size_t slot = 0;
  while (slot < cached_favorites_.size() &&
         cached_favorites_[slot].GetIfDict() != favorite) {
    ++slot;
  }
  base::DictValue frozen_params = params.Clone();
  frozen_params.Set("spaceId", resolved_space_str);
  frozen_params.Set("folderId", resolved_folder);
  base::DictValue patch = BuildFavoriteReleasePatch(
      *id, pin_id, norm_url, fav_title, persist_space, resolved_folder, pinned);
  ZanSharedStore::GetInstance()->WriteProfile(
      pid, std::move(patch), reinterpret_cast<uintptr_t>(this),
      base::BindOnce(
          [](base::WeakPtr<ZanInvarSidebar> self, int32_t sid, uint64_t gen,
             uint64_t rid, std::string profile_id, base::FilePath profile_path,
             std::string fav_id, base::DictValue fallback_fav, size_t slot,
             base::DictValue params, std::string pre_created_pin_id,
             std::string persist_space, std::string resolved_folder, bool ok,
             uint64_t /*ver*/, std::string err, base::DictValue applied) {
            FavoriteReleaseReceipt receipt = ParseFavoriteReleaseApplied(
                fav_id, ok, applied, fallback_fav, slot);
            if (!receipt.claimed) {
              if (self) {
                self->ReplyForMount(
                    sid, gen, rid, false,
                    base::Value(ok ? "favorite_not_found" : err));
              }
              return;
            }
            err = self ? self->WhyFavoriteStays(profile_id, fav_id, params)
                       : std::string("profile_window_closed");
            if (err.empty()) {
              err = self->PlaceReleasedFavorite(
                  sid, gen, rid, profile_id, receipt.removed_favorite, params,
                  applied, pre_created_pin_id, persist_space, resolved_folder);
            }
            if (err.empty()) {
              return;
            }
            if (!IsProfileDeletionCommitted(profile_id, profile_path)) {
              base::DictValue comp_patch =
                  BuildFavoriteReleaseCompensationPatch(
                      fav_id, std::move(receipt.removed_favorite),
                      std::move(receipt.removed_tombstone),
                      receipt.removed_prev_id, receipt.removed_index,
                      pre_created_pin_id);
              if (!comp_patch.empty()) {
                if (auto* store = ZanSharedStore::GetInstance()) {
                  store->WriteProfile(
                      profile_id, std::move(comp_patch), 0,
                      base::BindOnce(
                          [](bool, uint64_t, std::string, base::DictValue) {}));
                }
              }
            }
            if (self) {
              self->ReplyForMount(sid, gen, rid, false,
                                  base::Value(std::move(err)));
            }
          },
          weak_factory_.GetWeakPtr(), reply_surface_id, mount_gen_, req_id, pid,
          GetActiveBrowser()->GetProfile()->GetPath(), *id, favorite->Clone(),
          slot, std::move(frozen_params), std::move(pin_id),
          std::move(persist_space), std::move(resolved_folder)));
}

}  // namespace zan
