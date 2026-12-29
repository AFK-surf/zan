#include "chrome/browser/ui/zan/zan_sync_pin_transactions.h"

#include <array>
#include <deque>
#include <iterator>
#include <utility>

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

struct PendingExplicitUnpinEntry {
  uintptr_t sidebar_id = 0;
  int tab_id = 0;
  uint64_t bind_gen = 0;
};
using PendingExplicitUnpinMap =
    std::map<std::string, std::map<std::string, PendingExplicitUnpinEntry>>;
PendingExplicitUnpinMap& PendingExplicitUnpins() {
  static base::NoDestructor<PendingExplicitUnpinMap> m;
  return *m;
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
  GlobalPinRemoveUndoTracker().ClearProfile(profile_id);
  GlobalBgReadCoalescer().ClearRequired(profile_id);
  erase_pid(ReceiptVerifyMinEpochs());
  PendingExplicitUnpins().erase(profile_id);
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
  struct PendingPinHandoff {
    std::string pin_id, pinned_url, pin_space, pin_folder;
    bool pin_synced = false;
    uint64_t bind_gen = 0, loc_edit_gen = 0, user_pin_intent_gen = 0;
    std::optional<ZanInvarSidebar::DeferredUndoPinEntry> deferred_undo;
  };
  static std::map<std::pair<std::string, int>, PendingPinHandoff>&
  PendingPinHandoffs() {
    static base::NoDestructor<
        std::map<std::pair<std::string, int>, PendingPinHandoff>> m;
    return *m;
  }
  static ExplicitUndoIntentInput BuildUndoIntentInput(
      const ZanInvarSidebar& self,
      const std::string& pid,
      const std::string& pin_id,
      bool rec_pinned,
      bool space_owned,
      bool cache_ready,
      bool has_revive_state,
      bool pin_removed) {
    const bool has_id = !pin_id.empty();
    return {
        .rec_pinned = rec_pinned,
        .has_pin_id = has_id,
        .space_strictly_owned = space_owned,
        .txn_busy = has_id && IsPinManaged(pid, pin_id),
        .cache_ready = cache_ready,
        .has_forgotten_snap = has_revive_state,
        .pending_removed = has_id && IsPinSuppressedByReconciler(pid, pin_id),
        .verify_pending =
            has_id && self.pins_pending_verify_.contains({pid, pin_id}),
        .has_live_pin = has_id && self.FindPin(pin_id) != nullptr,
        .pin_removed = pin_removed,
        .retired =
            has_id && ReconcilerRetiredPinIds().contains({pid, pin_id}),
    };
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
    ZanInvarSidebar::RefreshDeferredUndoIntentWaiters(pid, id);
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
    ZanInvarSidebar::RefreshDeferredUndoIntentWaiters(pid, id);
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
              ZanInvarSidebar::RefreshDeferredUndoIntentWaiters(pid, id);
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
        sb->EraseDeferredUndoPinsForPin(act.profile_id, act.pin_id);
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
    ZanInvarSidebar::RefreshDeferredUndoIntentWaiters(act.profile_id,
                                                      act.pin_id);
  }

  static void HandleRotatePinId(const PinReconcileAction& act) {
    ClearDeferredRemoveUndo(act.profile_id, act.pin_id);
    ReconcilerRetiredPinIds().insert({act.profile_id, act.pin_id});
    ErasePinUndoReceipt(act.profile_id, act.pin_id);
    ErasePinSnapshot(act.profile_id, act.pin_id);
    ZanInvarSidebar::RefreshDeferredUndoIntentWaiters(act.profile_id,
                                                      act.pin_id);
    auto live = ZanInvarSidebar::CollectLiveSidebars();
    for (const auto& sb : live) {
      if (!sb) {
        continue;
      }
      sb->EraseDeferredUndoPinsForPin(act.profile_id, act.pin_id);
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
  EraseDeferredUndoPinsForPin(profile_id, pin_id);
  pin_title_state_.erase({profile_id, pin_id});
  std::string pin_url;
  std::optional<PinLocation> pin_loc;
  const base::DictValue* cached_pin =
      cached_favorites_profile_id_ == profile_id ? FindPin(pin_id) : nullptr;
  if (cached_pin) {
    pin_url = PinUrlFromDict(*cached_pin);
    pin_loc = PinLocationFromDict(*cached_pin);
    if (save_undo_snapshot) {
      RecordPinSnapshot(profile_id, pin_id, cached_pin->Clone());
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
  const uintptr_t self_id = reinterpret_cast<uintptr_t>(this);
  if (tab_id > 0 && GlobalPinReconciler().HasHolderTab(
                        profile_id, pin_id, self_id, tab_id, bind_gen)) {
    auto actions = GlobalPinReconciler().RemoveHolder(
        profile_id, pin_id, self_id, tab_id, bind_gen,
        /*mark_delete_intent=*/true, writable, writable ? AllocPinGen() : 0,
        NextRequiredReadbackEpoch(profile_id),
        LastStartedProfileReadEpoch(profile_id));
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
      cached_pin != nullptr || verify_pending ||
      (confirmed_binding &&
       (cached_favorites_profile_id_ != profile_id ||
        !folders_loaded_for_profile_ ||
        ShouldBlockUnboundCreate(cached_profile_read_epoch_,
                                 GetUnboundCreateBarrierEpoch(profile_id))));
  if (!should_remove) {
    return;
  }
  if (!writable) {
    pins_pending_verify_.insert({profile_id, pin_id});
    return;
  }
  const uint64_t rgen = AllocPinGen();
  const std::string origin_space =
      pin_loc.has_value() ? pin_loc->space_id : std::string();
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
  auto snap_it = PinSnapshots().find({profile_id, pin_id});
  const bool has_snap =
      snap_it != PinSnapshots().end() && !snap_it->second.empty();
  const bool has_undo_receipt =
      FindPinUndoReceipt(profile_id, pin_id).has_value();
  if (!has_snap && !has_undo_receipt &&
      !HasPendingRemoveUndo(profile_id, pin_id)) {
    return;
  }
  int target_tid = tab_id;
  TabPlacement* pl =
      target_tid > 0 ? FindTabPlacement(profile_id, target_tid) : nullptr;
  if (!pl || pl->pin_id != pin_id || pl->pin_removed ||
      !pl->essential_id.empty()) {
    pl = nullptr;
    if (auto p_it = tab_placements_by_profile_.find(profile_id);
        p_it != tab_placements_by_profile_.end()) {
      for (auto& [tid, cand] : p_it->second) {
        if (cand.pin_id == pin_id && !cand.pin_removed &&
            cand.essential_id.empty()) {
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
  const auto [tab_browser, tab_wc] =
      PinTxnHelpers::FindSurvivingTabBrowserAndContents(this, profile_id,
                                                        target_tid);
  TabStripModel* revive_model =
      tab_browser ? tab_browser->GetTabStripModel() : nullptr;
  const auto revive_idx =
      revive_model ? FindTabIndexById(revive_model, target_tid) : std::nullopt;
  if (!revive_idx || !revive_model->IsTabPinned(*revive_idx)) {
    return;
  }
  ClearPendingExplicitUnpin(profile_id, pin_id);
  if (pl->bind_gen == 0) {
    pl->bind_gen = AllocPinGen();
  }
  ReconcilerRetiredPinIds().erase({profile_id, pin_id});
  std::string url = pl->pinned_url;
  PinLocation holder_loc;
  PinLocation snap_loc;
  if (has_snap) {
    snap_loc = PinLocationFromDict(snap_it->second);
    const std::string snap_url = PinUrlFromDict(snap_it->second);
    GlobalPinReconciler().RecordFallbackSnapshot(profile_id, pin_id, snap_url,
                                                 snap_loc);
    if (url.empty()) {
      url = snap_url;
    }
    holder_loc = snap_loc;
  }
  if (!spaces_loaded_) {
    if (!deferred_undo_pins_.contains({profile_id, target_tid})) {
      const std::string orig_sp =
          !pl->space_id.empty() ? pl->space_id : snap_loc.space_id;
      const std::string orig_fld =
          !pl->folder_id.empty() ? pl->folder_id : snap_loc.folder_id;
      deferred_undo_pins_[{profile_id, target_tid}] = {
          target_tid, pin_id, pl->bind_gen, orig_sp, orig_fld, pl->space_id,
          pl->loc_edit_gen, /*sync_protected=*/true, /*last_unsynced=*/false,
          /*await_readback_eval=*/true};
    }
    return;
  }
  const std::string orig_space =
      !pl->space_id.empty() ? pl->space_id : snap_loc.space_id;
  const PersistSpaceResult sp_res =
      ResolvePersistSpaceState(profile_id, orig_space);
  const bool space_resolved = sp_res.status == PersistSpaceStatus::kResolved;
  const bool space_owned = space_resolved && sp_res.space_id == orig_space;
  if (!orig_space.empty() && !space_owned) {
    if (!FindPin(pin_id) && pl->loc_edit_gen == 0) {
      pl->ClearPinBinding(AllocPinGen());
      UnpinTabAndSave(profile_id, target_tid);
    }
    return;
  }
  holder_loc = ResolveUndoSpaceLocation(space_owned, sp_res.space_id,
                                        pl->folder_id, holder_loc);
  if (space_owned && has_snap && holder_loc != snap_loc &&
      pl->loc_edit_gen == 0) {
    pl->loc_edit_gen = AllocPinGen();
  }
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
  if (auto pit = PendingExplicitUnpins().find(profile_id);
      pit != PendingExplicitUnpins().end()) {
    const uintptr_t sid = reinterpret_cast<uintptr_t>(this);
    for (auto it = pit->second.begin(); it != pit->second.end();) {
      if (it->second.sidebar_id == sid && it->second.tab_id == tab_id) {
        if (pl.pin_id.empty()) {
          pl.pin_id = it->first;
        }
        it = pit->second.erase(it);
      } else {
        ++it;
      }
    }
    if (pit->second.empty()) {
      PendingExplicitUnpins().erase(pit);
    }
  }
  pl.bind_gen = AllocPinGen();
  pl.user_pin_intent_gen = pl.bind_gen;
  pl.failed_create_pin_id.clear();
  pl.failed_create_store_ver = 0;
  pl.failed_create_loc_edit_gen = 0;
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
      model->SetTabPinned(*idx, false);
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
    RefreshDeferredUndoIntentWaiters(profile_id, entry.pin_id);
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
  if (profile_id.empty() || GetActiveProfileId() != profile_id) {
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
  ClearDeferredUndoPinsForProfile(profile_id);
  for (auto vit = pins_pending_verify_.begin();
       vit != pins_pending_verify_.end();) {
    vit = (vit->first == profile_id) ? pins_pending_verify_.erase(vit)
                                     : std::next(vit);
  }
  for (auto uit = pending_deferred_unpins_.begin();
       uit != pending_deferred_unpins_.end();) {
    uit = (uit->first.first == profile_id) ? pending_deferred_unpins_.erase(uit)
                                           : std::next(uit);
  }
  for (auto fit = pending_filed_pins_.begin();
       fit != pending_filed_pins_.end();) {
    fit = (fit->first.first == profile_id) ? pending_filed_pins_.erase(fit)
                                           : std::next(fit);
  }
  for (auto iit = pending_imported_pins_.begin();
       iit != pending_imported_pins_.end();) {
    iit = (iit->first.first == profile_id) ? pending_imported_pins_.erase(iit)
                                           : std::next(iit);
  }
  if (clear_global) {
    ClearGlobalPinStateForProfile(profile_id);
  }
  if (profile_id == GetActiveProfileId() ||
      profile_id == cached_favorites_profile_id_ ||
      profile_id == pending_read_profile_id_) {
    cached_pin_tombstone_ids_.clear();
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

void ZanInvarSidebar::RefreshDeferredUndoIntentWaiters(
    const std::string& profile_id,
    const std::string& pin_id) {
  if (pin_id.empty()) {
    return;
  }
  if (IsPinManaged(profile_id, pin_id) ||
      IsPinRemoveInFlight(profile_id, pin_id)) {
    return;
  }
  const uint64_t min_epoch = AllocProfileReadEpoch(profile_id, 0);
  for (const auto& sb : CollectLiveSidebars()) {
    if (!sb || (sb->GetActiveProfileId() != profile_id &&
                sb->cached_favorites_profile_id_ != profile_id)) {
      continue;
    }
    for (const auto& [key, entry] : sb->deferred_undo_pins_) {
      if (key.first == profile_id && entry.expected_pin_id == pin_id) {
        sb->RequestCoalescedProfileRead(profile_id, min_epoch);
        break;
      }
    }
  }
}

void ZanInvarSidebar::EraseDeferredUndoPinsForPin(const std::string& profile_id,
                                                  const std::string& pin_id) {
  if (pin_id.empty()) {
    return;
  }
  for (auto it = deferred_undo_pins_.begin();
       it != deferred_undo_pins_.end();) {
    if (it->first.first == profile_id && it->second.expected_pin_id == pin_id) {
      it = deferred_undo_pins_.erase(it);
    } else {
      ++it;
    }
  }
}

void ZanInvarSidebar::ClearPendingExplicitUnpin(const std::string& profile_id,
                                                const std::string& pin_id) {
  if (profile_id.empty() || pin_id.empty()) {
    return;
  }
  auto pit = PendingExplicitUnpins().find(profile_id);
  if (pit == PendingExplicitUnpins().end()) {
    return;
  }
  pit->second.erase(pin_id);
  if (pit->second.empty()) {
    PendingExplicitUnpins().erase(pit);
  }
}

void ZanInvarSidebar::OnTabUnpinnedPlacementCleanup(
    const std::string& profile_id,
    int tab_id,
    content::WebContents* wc) {
  deferred_undo_pins_.erase({profile_id, tab_id});
  auto p_it = tab_placements_by_profile_.find(profile_id);
  if (p_it == tab_placements_by_profile_.end()) {
    return;
  }
  auto it = p_it->second.find(tab_id);
  if (it == p_it->second.end()) {
    return;
  }
  const bool cache_ready = spaces_loaded_ &&
                           cached_favorites_profile_id_ == profile_id &&
                           folders_loaded_for_profile_;
  if (ShouldDeferExplicitUnpinBeforeReadback(cache_ready,
                                             !it->second.pin_id.empty()) &&
      !it->second.pin_removed && it->second.essential_id.empty()) {
    const std::string old_pin = it->second.pin_id;
    PendingExplicitUnpins()[profile_id][old_pin] = {
        reinterpret_cast<uintptr_t>(this), tab_id, it->second.bind_gen};
    it->second.ClearPinBinding(AllocPinGen(), /*clear_folder=*/false);
    pin_title_state_.erase({profile_id, old_pin});
    if (!it->second.folder_id.empty()) {
      it->second.folder_id.clear();
    }
    if (wc) {
      SaveSessionTab(wc);
    }
    return;
  }
  if (it->second.pinned_url.empty() && it->second.reset_from_url.empty() &&
      it->second.folder_id.empty()) {
    return;
  }
  it->second.pinned_url.clear();
  it->second.reset_from_url.clear();
  if (!it->second.folder_id.empty()) {
    it->second.folder_id.clear();
    it->second.loc_edit_gen = AllocPinGen();
  }
  if (!it->second.pin_id.empty() &&
      !IsPinManaged(profile_id, it->second.pin_id)) {
    pin_title_state_.erase({profile_id, it->second.pin_id});
  }
  if (wc) {
    SaveSessionTab(wc);
  }
}

void ZanInvarSidebar::DisableDeferredUndoSyncProtectionForPin(
    const std::string& profile_id,
    const std::string& pin_id) {
  if (pin_id.empty()) {
    return;
  }
  for (auto& [key, entry] : deferred_undo_pins_) {
    if (key.first == profile_id && entry.expected_pin_id == pin_id) {
      entry.sync_protected = false;
    }
  }
}

void ZanInvarSidebar::ClearDeferredUndoPinsForProfile(
    const std::string& profile_id) {
  for (auto it = deferred_undo_pins_.begin();
       it != deferred_undo_pins_.end();) {
    it = (it->first.first == profile_id) ? deferred_undo_pins_.erase(it)
                                         : std::next(it);
  }
}

void ZanInvarSidebar::OnTabIdReplacedDeferredUndo(const std::string& profile_id,
                                                  int old_tab_id,
                                                  int new_tab_id) {
  if (auto dit = deferred_undo_pins_.find({profile_id, old_tab_id});
      dit != deferred_undo_pins_.end()) {
    DeferredUndoPinEntry entry = std::move(dit->second);
    deferred_undo_pins_.erase(dit);
    entry.tab_id = new_tab_id;
    deferred_undo_pins_[{profile_id, new_tab_id}] = std::move(entry);
  }
}

bool ZanInvarSidebar::IsTabProtectedByDeferredUndo(
    const std::string& profile_id,
    int tab_id,
    const std::string& pin_id,
    uint64_t bind_gen) const {
  auto it = deferred_undo_pins_.find({profile_id, tab_id});
  if (it == deferred_undo_pins_.end()) {
    return false;
  }
  return ShouldProtectDeferredUndoTab(it->second.expected_pin_id, pin_id,
                                      it->second.expected_bind_gen, bind_gen,
                                      it->second.sync_protected);
}

void ZanInvarSidebar::OnAutoSpaceFallbackDeferredUndo(
    const std::string& profile_id,
    int tab_id,
    const std::string& moved_space_id,
    const std::string& fallback_space_id,
    uint64_t bind_gen,
    uint64_t prev_loc_edit_gen,
    uint64_t new_loc_edit_gen) {
  auto it = deferred_undo_pins_.find({profile_id, tab_id});
  if (it == deferred_undo_pins_.end()) {
    return;
  }
  if (ShouldAdvanceDeferredUndoLocGenOnAutoFallback(
          it->second.expected_bind_gen, bind_gen,
          it->second.current_auto_space_id, moved_space_id,
          it->second.expected_loc_edit_gen, prev_loc_edit_gen)) {
    it->second.current_auto_space_id = fallback_space_id;
    it->second.expected_loc_edit_gen = new_loc_edit_gen;
  }
}

void ZanInvarSidebar::ResolveDeferredUndoCloseLocation(
    const std::string& profile_id,
    int tab_id,
    bool rec_pinned,
    std::string* out_space_id,
    std::string* out_folder_id,
    bool* out_user_moved_unsynced) {
  auto it = deferred_undo_pins_.find({profile_id, tab_id});
  if (it == deferred_undo_pins_.end()) {
    return;
  }
  const DeferredUndoPinEntry& entry = it->second;
  const TabPlacement* pl = FindTabPlacement(profile_id, tab_id);
  if (!pl) {
    return;
  }
  if (ShouldPreserveDeferredUndoCloseLocation(
          entry.expected_bind_gen, pl->bind_gen, entry.expected_loc_edit_gen,
          pl->loc_edit_gen)) {
    if (out_space_id) {
      *out_space_id = entry.original_space_id;
    }
    if (out_folder_id && rec_pinned) {
      *out_folder_id = entry.original_folder_id;
    }
  }
  if (out_user_moved_unsynced &&
      ShouldCarryUnsyncedUserMoveOnClose(
          entry.expected_bind_gen, pl->bind_gen, entry.expected_loc_edit_gen,
          pl->loc_edit_gen, entry.last_unsynced_move, pl->pin_synced,
          rec_pinned)) {
    *out_user_moved_unsynced = true;
  }
}

bool ZanInvarSidebar::HandOffPinBindingAndDeferredUndo(
    const std::string& profile_id, int tab_id) {
  if (profile_id.empty() || tab_id <= 0) return false;
  PinTxnHelpers::PendingPinHandoff out;
  bool any = false;
  if (const TabPlacement* pl = FindTabPlacement(profile_id, tab_id);
      pl && !pl->pin_id.empty()) {
    out.pin_id = pl->pin_id;
    out.pinned_url = pl->pinned_url;
    out.pin_space = pl->pin_space;
    out.pin_folder = pl->pin_folder;
    out.pin_synced = pl->pin_synced;
    out.bind_gen = pl->bind_gen;
    out.loc_edit_gen = pl->loc_edit_gen;
    out.user_pin_intent_gen = pl->user_pin_intent_gen;
    any = true;
  }
  if (auto dit = deferred_undo_pins_.find({profile_id, tab_id});
      dit != deferred_undo_pins_.end()) {
    out.deferred_undo = std::move(dit->second);
    out.deferred_undo->original_folder_id.clear();
    deferred_undo_pins_.erase(dit);
    any = true;
  }
  if (any) {
    PinTxnHelpers::PendingPinHandoffs()[{profile_id, tab_id}] = std::move(out);
  }
  return any;
}

void ZanInvarSidebar::TakeHandedPinBindingAndDeferredUndo(
    const std::string& profile_id, int tab_id, TabPlacement* handed) {
  if (profile_id.empty() || tab_id <= 0 || !handed) return;
  auto& handoffs = PinTxnHelpers::PendingPinHandoffs();
  auto it = handoffs.find({profile_id, tab_id});
  if (it == handoffs.end()) return;
  PinTxnHelpers::PendingPinHandoff in = std::move(it->second);
  handoffs.erase(it);
  if (!in.pin_id.empty()) {
    handed->pin_id = std::move(in.pin_id);
    if (handed->pinned_url.empty()) handed->pinned_url = std::move(in.pinned_url);
    handed->pin_space = std::move(in.pin_space);
    handed->pin_folder = std::move(in.pin_folder);
    handed->pin_synced = in.pin_synced;
    handed->bind_gen = in.bind_gen;
    handed->loc_edit_gen = in.loc_edit_gen;
    handed->user_pin_intent_gen = in.user_pin_intent_gen;
  }
  if (in.deferred_undo.has_value()) {
    deferred_undo_pins_[{profile_id, tab_id}] = std::move(*in.deferred_undo);
    RequestCoalescedProfileRead(profile_id, 0);
  }
}

bool ZanInvarSidebar::IsFolderValidInSpace(
    const std::string& profile_id,
    const std::string& folder_id,
    const std::string& expected_space_id) const {
  if (folder_id.empty() || cached_favorites_profile_id_ != profile_id ||
      !folders_loaded_for_profile_) {
    return false;
  }
  for (const base::Value& item : cached_folders_) {
    const base::DictValue* dict = item.GetIfDict();
    const std::string* fid = dict ? dict->FindString("id") : nullptr;
    if (!fid || *fid != folder_id) {
      continue;
    }
    std::string_view folder_space;
    if (dict->contains("spaceId")) {
      const std::string* fsp = dict->FindString("spaceId");
      if (!fsp) {
        return false;
      }
      folder_space = *fsp;
    }
    return IsFolderSpaceCompatible(folder_space, expected_space_id);
  }
  return false;
}

void ZanInvarSidebar::ApplyUndoTargetPlacementAndRevive(
    const std::string& pid,
    TabStripModel* model,
    int new_tid,
    bool target_pinned,
    const std::string& target_space,
    const std::string& rec_folder_id) {
  const bool folders_ready =
      cached_favorites_profile_id_ == pid && folders_loaded_for_profile_;
  const std::string target_folder =
      ShouldRestoreUndoTargetFolder(
          target_pinned, !rec_folder_id.empty(),
          !folders_ready ||
              IsFolderValidInSpace(pid, rec_folder_id, target_space))
          ? rec_folder_id
          : std::string();
  if (const auto idx = FindTabIndexById(model, new_tid)) {
    if (content::WebContents* live_wc = model->GetWebContentsAt(*idx)) {
      auto& placement = tab_placements_by_profile_[pid][new_tid];
      placement.space_id = target_space;
      placement.folder_id = target_folder;
      SaveSessionTab(live_wc);
    }
  }
  if (const TabPlacement* pl =
          target_pinned ? FindTabPlacement(pid, new_tid) : nullptr;
      pl && !pl->pin_id.empty() && spaces_loaded_ &&
      !deferred_undo_pins_.contains({pid, new_tid})) {
    RevivePin(pid, pl->pin_id, new_tid);
  }
}

bool ZanInvarSidebar::HandleExplicitUndoPinRestore(
    const std::string& pid,
    int tab_id,
    bool rec_pinned,
    bool space_in_profile,
    const std::string& rec_space_id,
    const std::string& rec_folder_id,
    const std::string& initial_auto_space_id,
    bool rec_user_moved_unsynced,
    const std::string& rec_pin_id) {
  if (pid.empty() || tab_id <= 0) {
    return false;
  }
  TabPlacement* pl = FindTabPlacement(pid, tab_id);
  if (!pl) {
    if (!rec_pinned) {
      return false;
    }
    pl = &tab_placements_by_profile_[pid][tab_id];
  }
  const bool not_ready = !spaces_loaded_ ||
                         cached_favorites_profile_id_ != pid ||
                         !folders_loaded_for_profile_;
  if (pl->pin_id.empty() && rec_pinned && !rec_pin_id.empty()) {
    bool occupied = false;
    for (const auto& sb : CollectLiveSidebars()) {
      if (!sb) {
        continue;
      }
      auto p_it = sb->tab_placements_by_profile_.find(pid);
      if (p_it == sb->tab_placements_by_profile_.end()) {
        continue;
      }
      for (const auto& [tid, other] : p_it->second) {
        if ((sb.get() != this || tid != tab_id) &&
            other.pin_id == rec_pin_id && !other.pin_removed &&
            other.essential_id.empty()) {
          occupied = true;
          break;
        }
      }
      if (occupied) {
        break;
      }
    }
    const bool cand_lifecycle =
        IsPinRemoveInFlight(pid, rec_pin_id) ||
        HasPinSnapshot(pid, rec_pin_id) ||
        FindPinUndoReceipt(pid, rec_pin_id).has_value() ||
        HasPendingRemoveUndo(pid, rec_pin_id) ||
        IsPinManaged(pid, rec_pin_id);
    const bool cand_live = !not_ready && FindPin(rec_pin_id) != nullptr;
    if (ShouldRestoreUrlFallbackPinId(
            rec_pinned, true, occupied, !not_ready, cand_live, cand_lifecycle,
            IsPinSuppressedByReconciler(pid, rec_pin_id))) {
      pl->pin_id = rec_pin_id;
      pl->bind_gen = AllocPinGen();
    }
  }
  if (!rec_pinned && pl->pin_id.empty()) {
    return false;
  }
  const bool has_id = !pl->pin_id.empty();
  const bool has_revive_state =
      has_id && (HasPinSnapshot(pid, pl->pin_id) ||
                 FindPinUndoReceipt(pid, pl->pin_id).has_value() ||
                 HasPendingRemoveUndo(pid, pl->pin_id));
  const bool remove_in_flight = has_id && IsPinRemoveInFlight(pid, pl->pin_id);
  const bool cancel_create_pending =
      has_id &&
      GlobalPinReconciler().IsInflight(pid, pl->pin_id,
                                       PinInflightOp::kCreate) &&
      HasPendingRemoveUndo(pid, pl->pin_id);
  auto record_deferred_guard = [&](bool await_eval) {
    if (pl->bind_gen == 0) {
      pl->bind_gen = AllocPinGen();
    }
    deferred_undo_pins_[{pid, tab_id}] = {
        tab_id,
        pl->pin_id,
        pl->bind_gen,
        rec_space_id,
        rec_folder_id,
        initial_auto_space_id,
        pl->loc_edit_gen,
        /*sync_protected=*/await_eval,
        rec_user_moved_unsynced,
        await_eval,
    };
  };
  switch (DecideExplicitUndoPinAction(cancel_create_pending, remove_in_flight,
                                      not_ready, has_revive_state,
                                      rec_pinned)) {
    case ExplicitUndoPinAction::kAwaitDeferredRemove:
    case ExplicitUndoPinAction::kDeferRevive:
      // Preserve close-location protection (including legal empty "" space)
      // while spaces are not yet loaded; re-evaluate space ownership on
      // readback before registering a holder.
      if (not_ready || !spaces_loaded_) {
        record_deferred_guard(/*await_eval=*/true);
      }
      break;
    case ExplicitUndoPinAction::kDeferPromoteIntent:
      record_deferred_guard(/*await_eval=*/true);
      break;
    case ExplicitUndoPinAction::kEvaluatePromoteNow: {
      const PersistSpaceResult orig_sp =
          ResolvePersistSpaceState(pid, rec_space_id);
      const bool space_owned =
          orig_sp.status == PersistSpaceStatus::kResolved &&
          orig_sp.space_id == rec_space_id && space_in_profile;
      const ExplicitUndoIntentInput intent_in =
          PinTxnHelpers::BuildUndoIntentInput(
              *this, pid, pl->pin_id, rec_pinned, space_owned, !not_ready,
              has_revive_state, pl->pin_removed);
      if (ShouldPromoteExplicitUndoIntent(intent_in)) {
        MarkExplicitUserPinIntent(pid, tab_id);
      } else if (ShouldUnpinDeletedSpaceColdUndoPolicy(
                     intent_in, !rec_space_id.empty(), remove_in_flight,
                     has_id && IsPinManaged(pid, pl->pin_id),
                     /*edited_after_undo=*/false)) {
        pl->ClearPinBinding(AllocPinGen());
        return true;
      } else if (rec_user_moved_unsynced && rec_pinned && !pl->pin_synced &&
                 has_id && (rec_space_id.empty() || space_owned)) {
        if (const base::DictValue* disk_pin = FindPin(pl->pin_id)) {
          const std::string* rec_sp = disk_pin->FindString("spaceId");
          const std::string* rec_fld = disk_pin->FindString("folderId");
          pl->pin_synced = true;
          pl->pin_space = rec_sp ? *rec_sp : std::string();
          pl->pin_folder = rec_fld ? *rec_fld : std::string();
        }
      }
      break;
    }
  }
  return false;
}

void ZanInvarSidebar::OnSharedStoreReadDeferredUndo(
    const std::string& profile_id,
    uint64_t seq,
    bool global_ok) {
  base::WeakPtr<ZanInvarSidebar> self = weak_factory_.GetWeakPtr();
  auto still_current = [&]() -> bool {
    return self && seq == self->shared_read_seq_ &&
           self->cached_favorites_profile_id_ == profile_id &&
           self->GetActiveProfileId() == profile_id;
  };
  if (!still_current() || !global_ok || !spaces_loaded_) {
    return;
  }
  BrowserWindowInterface* unpin_browser = GetActiveBrowser();
  std::string unpin_err;
  if (unpin_browser &&
      ProfileStoreWritable(unpin_browser->GetProfile(), profile_id,
                           &unpin_err) &&
      IsProfileWritableForPinReconcile(profile_id)) {
    auto has_live_holder = [&](const std::string& pin_id) -> bool {
      for (const auto& sb : CollectLiveSidebars()) {
        if (!sb) continue;
        auto p_it = sb->tab_placements_by_profile_.find(profile_id);
        if (p_it == sb->tab_placements_by_profile_.end()) continue;
        BrowserWindowInterface* sb_b = sb->GetActiveBrowser();
        TabStripModel* sb_m =
            (sb_b && sb->GetActiveProfileId() == profile_id)
                ? sb_b->GetTabStripModel() : nullptr;
        for (const auto& [tid, pl] : p_it->second) {
          if (pl.pin_id != pin_id || pl.pin_removed || !pl.essential_id.empty())
            continue;
          if (!pl.pinned_url.empty()) return true;
          if (sb_m) {
            if (auto idx = FindTabIndexById(sb_m, tid);
                idx && sb_m->IsTabPinned(*idx)) return true;
          }
        }
      }
      return false;
    };
    DrainDeferredExplicitUnpins(
        profile_id, PendingExplicitUnpins(),
        [&]() {
          return still_current() && IsProfileWritableForPinReconcile(profile_id);
        },
        [&](const std::string& pid) { return FindPin(pid) != nullptr; },
        has_live_holder,
        [&](const std::string& pid) { return IsPinManaged(profile_id, pid); },
        [&](const std::string& pid) -> bool {
          const base::DictValue* cp = FindPin(pid);
          if (!cp) return false;
          const uint64_t rgen = AllocPinGen();
          if (!GlobalPinReconciler().BeginExternalOp(
                  profile_id, pid, PinInflightOp::kRemove, rgen, 0,
                  PinUrlFromDict(*cp), /*mark_delete_intent=*/true,
                  std::nullopt, PinLocationFromDict(*cp).space_id)) {
            return false;
          }
          EraseCachedPinById(cached_pins_, pid);
          ErasePinSnapshot(profile_id, pid);
          ErasePinUndoReceipt(profile_id, pid);
          ClearDeferredRemoveUndo(profile_id, pid);
          PinReconcileAction act;
          act.kind = PinReconcileActionKind::kRemove;
          act.profile_id = profile_id;
          act.pin_id = pid;
          act.op_gen = rgen;
          ExecutePinReconcileActions({std::move(act)});
          return true;
        });
  }
  if (!still_current()) {
    return;
  }
  std::vector<int> candidate_tab_ids;
  for (const auto& [key, entry] : deferred_undo_pins_) {
    if (key.first != profile_id) {
      continue;
    }
    if (entry.await_readback_eval && !entry.expected_pin_id.empty()) {
      if (IsPinRemoveInFlight(profile_id, entry.expected_pin_id) ||
          IsPinManaged(profile_id, entry.expected_pin_id)) {
        continue;
      }
    }
    candidate_tab_ids.push_back(key.second);
  }
  for (int tid : candidate_tab_ids) {
    if (!still_current()) {
      break;
    }
    auto dit = deferred_undo_pins_.find({profile_id, tid});
    if (dit == deferred_undo_pins_.end()) {
      continue;
    }
    const DeferredUndoPinEntry entry = std::move(dit->second);
    deferred_undo_pins_.erase(dit);
    if (!entry.await_readback_eval) {
      continue;
    }
    BrowserWindowInterface* b = GetActiveBrowser();
    TabStripModel* m = b ? b->GetTabStripModel() : nullptr;
    const auto idx = m ? FindTabIndexById(m, entry.tab_id) : std::nullopt;
    TabPlacement* pl = FindTabPlacement(profile_id, entry.tab_id);
    if (!idx || !m->IsTabPinned(*idx) || !pl ||
        pl->pin_id != entry.expected_pin_id || pl->pin_removed ||
        !pl->essential_id.empty() ||
        (entry.expected_bind_gen != 0 &&
         pl->bind_gen != entry.expected_bind_gen)) {
      continue;
    }
    const PersistSpaceResult orig_sp =
        ResolvePersistSpaceState(profile_id, entry.original_space_id);
    const bool space_owned =
        orig_sp.status == PersistSpaceStatus::kResolved &&
        orig_sp.space_id == entry.original_space_id;
    const bool has_id = !entry.expected_pin_id.empty();
    const bool has_revive_state =
        has_id && (HasPinSnapshot(profile_id, entry.expected_pin_id) ||
                   FindPinUndoReceipt(profile_id, entry.expected_pin_id)
                       .has_value() ||
                   HasPendingRemoveUndo(profile_id, entry.expected_pin_id));
    const bool edited_after_undo =
        pl->loc_edit_gen != entry.expected_loc_edit_gen;
    const ExplicitUndoIntentInput intent_in =
        PinTxnHelpers::BuildUndoIntentInput(
            *this, profile_id, entry.expected_pin_id, /*rec_pinned=*/true,
            space_owned, /*cache_ready=*/true, has_revive_state,
            pl->pin_removed);
    if (entry.is_native_restore) {
      const bool orig_deleted =
          !entry.original_space_id.empty() &&
          cached_deleted_space_ids_.contains(
              {profile_id, entry.original_space_id});
      const ExplicitRestoreAction ract = DecideExplicitRestore({
          .source = RestoreSource::kNativeRestoreTab,
          .profile_pins_ready = true,
          .has_live_pin = has_id && FindPin(entry.expected_pin_id) != nullptr,
          .has_forgotten_snapshot = has_revive_state,
          .original_space_valid = space_owned,
          .original_space_deleted = orig_deleted,
          .fallback_space_valid =
              orig_sp.status == PersistSpaceStatus::kResolved,
          .explicit_target_space_valid = false,
      });
      if (ract == ExplicitRestoreAction::kUnpinDeletedSpace) {
        pl->ClearPinBinding(AllocPinGen());
        UnpinTabAndSave(profile_id, entry.tab_id);
      } else if (ract == ExplicitRestoreAction::kReviveSnapshot && has_id) {
        if (!edited_after_undo && pl->space_id != entry.original_space_id &&
            space_owned) {
          pl->space_id = entry.original_space_id;
          SaveTabPlacementFor(b, m->GetWebContentsAt(*idx), *pl);
        }
        RevivePin(profile_id, entry.expected_pin_id, entry.tab_id);
      } else if (ract == ExplicitRestoreAction::kMintWithUserIntent) {
        MarkExplicitUserPinIntent(profile_id, entry.tab_id);
        SchedulePinSync();
      }
      continue;
    }
    const DeferredUndoRestoreResult res = DecideDeferredUndoRestore(
        intent_in, edited_after_undo, entry.last_unsynced_move,
        !entry.original_space_id.empty(), !entry.original_folder_id.empty(),
        pl->folder_id.empty(),
        IsFolderValidInSpace(profile_id, entry.original_folder_id,
                             entry.original_space_id),
        has_id && IsPinRemoveInFlight(profile_id, entry.expected_pin_id),
        has_id && IsPinManaged(profile_id, entry.expected_pin_id),
        pl->pin_synced);
    if (res.seed_user_move_baseline) {
      if (const base::DictValue* disk_pin = FindPin(entry.expected_pin_id)) {
        const std::string* rec_sp = disk_pin->FindString("spaceId");
        const std::string* rec_fld = disk_pin->FindString("folderId");
        pl->pin_synced = true;
        pl->pin_space = rec_sp ? *rec_sp : std::string();
        pl->pin_folder = rec_fld ? *rec_fld : std::string();
        if (res.restore_space && pl->space_id != entry.original_space_id) {
          pl->space_id = entry.original_space_id;
        }
        SaveTabPlacementFor(b, m->GetWebContentsAt(*idx), *pl);
        SchedulePinSync();
      }
      continue;
    }
    if (res.unpin_deleted_space) {
      pl->ClearPinBinding(AllocPinGen());
      UnpinTabAndSave(profile_id, entry.tab_id);
      continue;
    }
    const bool revive_now = has_revive_state && space_owned && !edited_after_undo;
    if (!res.promote_intent && !res.restore_space && !res.restore_folder &&
        !revive_now) {
      continue;
    }
    if (res.promote_intent) {
      MarkExplicitUserPinIntent(profile_id, entry.tab_id);
    }
    bool dirty = false;
    if ((res.restore_space || revive_now) &&
        pl->space_id != entry.original_space_id) {
      pl->space_id = entry.original_space_id;
      dirty = true;
    }
    if (res.restore_folder) {
      pl->folder_id = entry.original_folder_id;
      dirty = true;
    }
    if (dirty) {
      SaveTabPlacementFor(b, m->GetWebContentsAt(*idx), *pl);
    }
    if (revive_now) {
      RevivePin(profile_id, entry.expected_pin_id, entry.tab_id);
    }
    SchedulePinSync();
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
    RefreshDeferredUndoIntentWaiters(profile_id, id);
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

bool ZanInvarSidebar::HasLivePinForSpaceUrl(const std::string& space_id,
                                            const std::string& url) const {
  if (url.empty()) {
    return false;
  }
  for (const base::Value& item : cached_pins_) {
    const base::DictValue* pin = item.GetIfDict();
    if (!pin) {
      continue;
    }
    const std::string* pu = pin->FindString("url");
    if (!pu || *pu != url) {
      continue;
    }
    const std::string* ps = pin->FindString("spaceId");
    const std::string pin_space = ps ? *ps : std::string();
    if (pin_space == space_id) {
      return true;
    }
  }
  return false;
}

bool ZanInvarSidebar::IsPendingDeferredUnpin(const std::string& profile_id,
                                             int tab_id) const {
  return pending_deferred_unpins_.contains({profile_id, tab_id});
}

void ZanInvarSidebar::ScheduleDeferredUnpin(const std::string& profile_id,
                                            int tab_id,
                                            uint64_t expected_bind_gen) {
  if (profile_id.empty() || tab_id <= 0 || expected_bind_gen == 0) {
    return;
  }
  pending_deferred_unpins_[{profile_id, tab_id}] = expected_bind_gen;
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(
          [](base::WeakPtr<ZanInvarSidebar> self, std::string pid, int tid,
             uint64_t exp_bgen) {
            if (!self) {
              return;
            }
            auto it = self->pending_deferred_unpins_.find({pid, tid});
            if (it == self->pending_deferred_unpins_.end() ||
                it->second != exp_bgen) {
              return;
            }
            self->pending_deferred_unpins_.erase(it);
            if (const TabPlacement* pl = self->FindTabPlacement(pid, tid);
                pl && pl->bind_gen == exp_bgen && pl->pin_id.empty() &&
                pl->essential_id.empty() && pl->user_pin_intent_gen == 0) {
              self->UnpinTabAndSave(pid, tid);
            }
          },
          weak_factory_.GetWeakPtr(), profile_id, tab_id, expected_bind_gen));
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

bool ZanInvarSidebar::ShouldDeferOrUnpinImportedPin(
    const std::string& profile_id,
    int tab_id,
    TabPlacement& pl,
    const std::set<std::string>& valid_space_ids) {
  const bool profile_pins_ready =
      spaces_loaded_ && folders_loaded_for_profile_ &&
      cached_favorites_profile_id_ == profile_id;
  if (!profile_pins_ready && pl.essential_id.empty() &&
      (!pl.pin_id.empty() || !pl.pinned_url.empty())) {
    if (pl.bind_gen == 0) {
      pl.bind_gen = AllocPinGen();
    }
    pending_imported_pins_.try_emplace(
        {profile_id, tab_id},
        PendingImportedPin{pl.space_id, pl.folder_id, pl.pinned_url,
                           pl.bind_gen});
    return true;
  }
  if (!profile_pins_ready || !pl.essential_id.empty() ||
      deferred_undo_pins_.contains({profile_id, tab_id})) {
    return false;
  }
  const bool has_live =
      (!pl.pin_id.empty() && FindPin(pl.pin_id) != nullptr) ||
      (pl.pin_id.empty() && !pl.pinned_url.empty() &&
       HasLivePinForSpaceUrl(pl.space_id, pl.pinned_url));
  bool legacy_tomb = false;
  if (pl.pin_id.empty() && !pl.pinned_url.empty() && !has_live) {
    const std::string orig_legacy_id =
        zan::DeterministicPinId(pl.space_id, {}, pl.pinned_url);
    legacy_tomb = cached_pin_tombstone_ids_.contains(orig_legacy_id);
  }
  const bool sp_deleted =
      cached_deleted_space_ids_.contains({profile_id, pl.space_id}) ||
      cached_deleted_space_ids_.contains({profile_id, pl.pin_space});
  const bool cur_sp_invalid =
      !pl.space_id.empty() && !valid_space_ids.contains(pl.space_id);
  if (zan::DecideImportedPin(
          has_live, !pl.pin_id.empty(), !pl.pinned_url.empty(),
          !pl.pin_id.empty() && cached_pin_tombstone_ids_.contains(pl.pin_id),
          legacy_tomb, sp_deleted, cur_sp_invalid,
          in_native_restore_tab_depth_ > 0, pl.user_pin_intent_gen != 0) ==
      zan::PinImportAction::kUnpinAndClear) {
    if (!pl.pin_id.empty()) {
      pin_title_state_.erase({profile_id, pl.pin_id});
      OnPinBindingChanged(profile_id, tab_id);
    }
    // Never call SetTabPinned synchronously inside TabStripModel::kInserted
    // (reentrancy CHECK); defer unpin+save until after notification unwinds.
    ScheduleDeferredUnpin(profile_id, tab_id,
                          pl.ClearPinBinding(AllocPinGen()));
  }
  return false;
}

void ZanInvarSidebar::ReconcilePendingImportedPinsOnRead(
    const std::string& profile_id,
    const std::set<std::string>& valid_space_ids) {
  if (profile_id.empty() || !spaces_loaded_ || !folders_loaded_for_profile_ ||
      cached_favorites_profile_id_ != profile_id) {
    return;
  }
  std::vector<std::pair<int, PendingImportedPin>> items;
  for (auto it = pending_imported_pins_.begin();
       it != pending_imported_pins_.end();) {
    if (it->first.first == profile_id) {
      items.emplace_back(it->first.second, std::move(it->second));
      it = pending_imported_pins_.erase(it);
    } else {
      ++it;
    }
  }
  for (const auto& [tid, imp] : items) {
    TabPlacement* pl = FindTabPlacement(profile_id, tid);
    if (!pl || pl->bind_gen != imp.bind_gen || !pl->essential_id.empty()) {
      continue;
    }
    const std::string saved_sp = pl->space_id;
    const std::string saved_fld = pl->folder_id;
    const std::string saved_url = pl->pinned_url;
    pl->space_id = imp.orig_space_id;
    pl->folder_id = imp.orig_folder_id;
    if (pl->pinned_url.empty()) {
      pl->pinned_url = imp.orig_pinned_url;
    }
    ShouldDeferOrUnpinImportedPin(profile_id, tid, *pl, valid_space_ids);
    if (!IsPendingDeferredUnpin(profile_id, tid)) {
      pl->space_id = saved_sp;
      pl->folder_id = saved_fld;
      if (saved_url.empty()) {
        pl->pinned_url = saved_url;
      }
    }
  }
}

void ZanInvarSidebar::OnTabReplacedPinTracking(const std::string& profile_id,
                                               int old_tab_id,
                                               int new_tab_id) {
  if (auto fit = pending_filed_pins_.find({profile_id, old_tab_id});
      fit != pending_filed_pins_.end()) {
    PendingFiledPin entry = std::move(fit->second);
    pending_filed_pins_.erase(fit);
    pending_filed_pins_[{profile_id, new_tab_id}] = std::move(entry);
  }
  if (auto iit = pending_imported_pins_.find({profile_id, old_tab_id});
      iit != pending_imported_pins_.end()) {
    PendingImportedPin entry = std::move(iit->second);
    pending_imported_pins_.erase(iit);
    pending_imported_pins_[{profile_id, new_tab_id}] = std::move(entry);
  }
  if (auto uit = pending_deferred_unpins_.find({profile_id, old_tab_id});
      uit != pending_deferred_unpins_.end()) {
    const uint64_t exp_bgen = uit->second;
    pending_deferred_unpins_.erase(uit);
    if (const TabPlacement* pl = FindTabPlacement(profile_id, new_tab_id);
        pl && pl->bind_gen == exp_bgen && pl->pin_id.empty() &&
        pl->essential_id.empty() && pl->user_pin_intent_gen == 0) {
      ScheduleDeferredUnpin(profile_id, new_tab_id, exp_bgen);
    }
  }
}

void ZanInvarSidebar::OnTabInsertedNativeRestore(
    const std::string& profile_id,
    int tab_id,
    TabStripModel* model,
    content::WebContents* wc,
    const std::string& orig_space_id,
    const std::string& orig_folder_id) {
  if (!model || !wc || tab_id <= 0 ||
      IsPendingDeferredUnpin(profile_id, tab_id)) {
    return;
  }
  const int ins_idx = model->GetIndexOfWebContents(wc);
  TabPlacement* pl = FindTabPlacement(profile_id, tab_id);
  if (ins_idx == TabStripModel::kNoTab || !model->IsTabPinned(ins_idx) || !pl ||
      !pl->essential_id.empty()) {
    return;
  }
  const bool ready = spaces_loaded_ && folders_loaded_for_profile_ &&
                     cached_favorites_profile_id_ == profile_id;
  const bool has_live = !pl->pin_id.empty() && FindPin(pl->pin_id) != nullptr;
  const bool has_revive =
      !pl->pin_id.empty() &&
      (zan::HasPinSnapshot(profile_id, pl->pin_id) ||
       zan::FindPinUndoReceipt(profile_id, pl->pin_id).has_value() ||
       zan::HasPendingRemoveUndo(profile_id, pl->pin_id));
  const bool orig_deleted =
      !orig_space_id.empty() &&
      cached_deleted_space_ids_.contains({profile_id, orig_space_id});
  const zan::PersistSpaceResult persist =
      ResolvePersistSpaceState(profile_id, orig_space_id);
  const bool orig_valid =
      persist.status == zan::PersistSpaceStatus::kResolved &&
      persist.space_id == orig_space_id;
  const zan::ExplicitRestoreAction ract = zan::DecideExplicitRestore({
      .source = zan::RestoreSource::kNativeRestoreTab,
      .profile_pins_ready = ready,
      .has_live_pin = has_live,
      .has_forgotten_snapshot = has_revive,
      .original_space_valid = orig_valid,
      .original_space_deleted = orig_deleted,
      .fallback_space_valid =
          persist.status == zan::PersistSpaceStatus::kResolved,
      .explicit_target_space_valid = false,
  });
  switch (ract) {
    case zan::ExplicitRestoreAction::kDeferUntilProfileReady: {
      if (pl->bind_gen == 0) {
        pl->bind_gen = AllocPinGen();
      }
      deferred_undo_pins_[{profile_id, tab_id}] = {
          tab_id,
          pl->pin_id,
          pl->bind_gen,
          orig_space_id,
          orig_folder_id,
          pl->space_id,
          pl->loc_edit_gen,
          /*sync_protected=*/true,
          /*last_unsynced_move=*/false,
          /*await_readback_eval=*/true,
          /*is_native_restore=*/true,
      };
      break;
    }
    case zan::ExplicitRestoreAction::kReviveSnapshot:
      if (!pl->pin_id.empty()) {
        RevivePin(profile_id, pl->pin_id, tab_id);
      }
      break;
    case zan::ExplicitRestoreAction::kUnpinDeletedSpace:
      if (!pl->pin_id.empty()) {
        pin_title_state_.erase({profile_id, pl->pin_id});
        OnPinBindingChanged(profile_id, tab_id);
      }
      ScheduleDeferredUnpin(profile_id, tab_id,
                            pl->ClearPinBinding(AllocPinGen(),
                                                /*clear_folder=*/true));
      break;
    case zan::ExplicitRestoreAction::kMintWithUserIntent:
      MarkExplicitUserPinIntent(profile_id, tab_id);
      break;
    case zan::ExplicitRestoreAction::kIgnorePassive:
    case zan::ExplicitRestoreAction::kKeepLive:
      break;
  }
}

void ZanInvarSidebar::PinFiledTabsForSpaceIntoFolder(
    const std::string& profile_id,
    const std::string& folder_id,
    bool shows_profile,
    BrowserWindowInterface* browser,
    const std::vector<int>& filed) {
  auto enqueue_pending = [&](int tid) {
    if (const TabPlacement* pl = FindTabPlacement(profile_id, tid)) {
      pending_filed_pins_[{profile_id, tid}] = {folder_id, pl->loc_edit_gen};
    }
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
      spaces_in_folders_[folder_id].filed.push_back(tid);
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
          spaces_in_folders_[folder_id].filed.push_back(filed[j]);
          enqueue_pending(filed[j]);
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
      enqueue_pending(tid);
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
  std::vector<std::pair<int, uint64_t>> to_unpin;
  base::WeakPtr<ZanInvarSidebar> weak = weak_factory_.GetWeakPtr();
  for (auto& [tab_id, pl] : p_it->second) {
    if (!pl.essential_id.empty() && !live_ids.contains(pl.essential_id)) {
      if (!pl.pin_id.empty()) {
        OnPinBindingChanged(profile_id, tab_id);
      }
      pl.essential_id.clear();
      const uint64_t bgen = pl.ClearPinBinding(AllocPinGen());
      if (pl.space_id.empty() && GetActiveProfileId() == profile_id) {
        pl.space_id = active_space_id_;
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

}  // namespace zan
