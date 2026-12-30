#include "chrome/browser/ui/zan/zan_invar_sidebar.h"

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>

#include "base/no_destructor.h"
#include "base/strings/utf_string_conversions.h"
#include "base/values.h"
#include "chrome/browser/ui/browser_tabstrip.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/zan/zan_drm_tab_helper.h"
#include "chrome/browser/ui/zan/zan_drm_w2_policy.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_pinned_tab_policy.h"
#include "chrome/browser/ui/zan/zan_session_placement.h"
#include "chrome/browser/ui/zan/zan_sync_pin_transactions.h"
#include "components/sessions/content/session_tab_helper.h"
#include "components/sessions/core/session_id.h"
#include "content/public/browser/web_contents.h"
#include "url/gurl.h"

namespace zan {

namespace {

// The tab id (and row key) a pin is told by while a window has no tab for it:
// one of the ids tabs are given, so never that of a tab.
int PinRowId(const std::string& profile_id, const std::string& pin_id) {
  static base::NoDestructor<std::map<PinKey, int>> ids;
  int& id = (*ids)[{profile_id, pin_id}];
  if (!id) {
    id = SessionID::NewUnique().id();
  }
  return id;
}

std::string NormalizePinComparableUrl(std::string_view raw) {
  if (raw.empty()) {
    return std::string();
  }
  const GURL parsed(raw);
  return parsed.is_valid() ? parsed.spec() : std::string(raw);
}

}  // namespace

void ZanInvarSidebar::TellPinnedRow(const std::string& profile_id,
                                    int tab_id,
                                    content::WebContents* wc,
                                    bool active,
                                    base::DictValue& entry) const {
  const bool asleep = IsTabAsleepForSidebar(wc);
  if (!active && asleep) {
    entry.Set("discarded", true);
  }
  const auto profile = tab_placements_by_profile_.find(profile_id);
  if (profile == tab_placements_by_profile_.end()) {
    return;
  }
  const auto it = profile->second.find(tab_id);
  if (it == profile->second.end() || it->second.pinned_url.empty()) {
    return;
  }
  const TabPlacement& placement = it->second;
  const auto* drm_helper = wc ? ZanDrmTabHelper::FromWebContents(wc) : nullptr;
  const bool in_drm_container =
      drm_helper && drm_helper->snapshot().in_container;
  const std::string_view drm_url =
      in_drm_container ? std::string_view(drm_helper->snapshot().url)
                       : std::string_view();
  const std::string_view drm_title =
      in_drm_container ? std::string_view(drm_helper->snapshot().title)
                       : std::string_view();
  const std::string wc_url = wc->GetVisibleURL().spec();
  const std::string wc_title = base::UTF16ToUTF8(wc->GetTitle());
  const DrmPinnedPageSource page_src = ResolveDrmPinnedPageSource(
      in_drm_container, drm_url, drm_title, wc_url, wc_title);
  const std::string url(page_src.url);
  // (asleep and to wake at its pin, the row already is the pin's)
  const bool to_pin = placement.reset_from_url == url;
  if (to_pin) {
    entry.Set("url", placement.pinned_url);
  }
  if (const base::DictValue* pin =
          placement.pin_removed ? nullptr : FindPin(placement.pin_id)) {
    const std::string* name = pin->FindString("name");
    const std::string* title = pin->FindString("title");
    const bool has_live_page_title =
        !asleep && !to_pin &&
        (in_drm_container
             ? page_src.has_container_title
             : (!ExplicitCommittedPageTitleForSidebar(wc).empty() &&
                wc->GetLastCommittedURL().spec() == placement.pinned_url));
    entry.Set("title", std::string(PinnedRowTitle(
                           name ? *name : std::string_view(),
                           title ? *title : std::string_view(), page_src.title,
                           to_pin || url == placement.pinned_url,
                           has_live_page_title)));
    if (const int row = PinRowId(profile_id, placement.pin_id);
        held_back_rows_.contains(row)) {
      entry.Set("rowKey", row);
    }
  }
}

void ZanInvarSidebar::AppendHeldBackPins(TabStripModel* model,
                                         base::ListValue& tabs) const {
  const std::set<std::string> held = HeldPins(model);
  std::set<std::string> folders;
  for (const base::Value& item : cached_folders_) {
    const base::DictValue* folder = item.GetIfDict();
    if (const std::string* id = folder ? folder->FindString("id") : nullptr) {
      folders.insert(*id);
    }
  }
  const std::string pid = GetActiveProfileId();
  for (const base::Value& item : cached_pins_) {
    const base::DictValue* pin = item.GetIfDict();
    const std::string* id = pin ? pin->FindString("id") : nullptr;
    const std::string* url = pin ? pin->FindString("url") : nullptr;
    if (!id || !url || held.contains(*id) ||
        IsPinSuppressedByReconciler(pid, *id) ||
        GlobalPinRestoreSM().FindPendingUnpin({pid, *id}) != nullptr) {
      continue;
    }
    const int row = PinRowId(pid, *id);
    held_back_rows_.insert(row);
    const std::string* name = pin->FindString("name");
    const std::string* title = pin->FindString("title");
    const std::string* space = pin->FindString("spaceId");
    const std::string* folder = pin->FindString("folderId");
    base::DictValue entry;
    entry.Set("id", row);
    entry.Set("rowKey", row);
    entry.Set("title", std::string(PinnedRowTitle(
                           name ? *name : std::string_view(),
                           title ? *title : std::string_view(), *url, true)));
    entry.Set("url", *url);
    entry.Set("pinnedUrl", *url);
    entry.Set("pinned", true);
    entry.Set("discarded", true);
    entry.Set("spaceId", space ? *space : std::string());
    if (folder && folders.contains(*folder)) {
      entry.Set("folderId", *folder);
    }
    tabs.Append(std::move(entry));
  }
}

// The tab of the pin told as `row_id`, made now, asleep, or the one it already
// became; `row_id` itself when it is no such row. Those above it come with it,
// so the rows keep their order.
int ZanInvarSidebar::OpenHeldBackPin(BrowserWindowInterface* browser,
                                     int row_id) {
  TabStripModel* model = browser->GetTabStripModel();
  const auto field = [](const base::Value& item, const char* key) {
    const std::string* value = item.GetDict().FindString(key);
    return value ? *value : std::string();
  };
  const std::string pid = GetActiveProfileId();
  const std::set<std::string> held = HeldPins(model);
  const base::ListValue pins = cached_pins_.Clone();
  const auto target = std::ranges::find_if(pins, [&](const base::Value& pin) {
    const std::string id = field(pin, "id");
    return held_back_rows_.contains(row_id) && !held.contains(id) &&
           !IsPinSuppressedByReconciler(pid, id) &&
           GlobalPinRestoreSM().FindPendingUnpin({pid, id}) == nullptr &&
           PinRowId(pid, id) == row_id;
  });
  if (target == pins.end()) {
    const auto opened = opened_pin_rows_.find(row_id);
    return opened == opened_pin_rows_.end() ? row_id : opened->second;
  }
  auto self = weak_factory_.GetWeakPtr();
  auto live = browser->GetWeakPtr();
  const bool was_suppressed =
      std::exchange(suppress_background_tab_toast_, true);
  for (auto pin = pins.begin(); pin != target + 1; ++pin) {
    const std::string pin_id = field(*pin, "id");
    if (IsPinSuppressedByReconciler(pid, pin_id) ||
        GlobalPinRestoreSM().FindPendingUnpin({pid, pin_id}) != nullptr ||
        held.contains(pin_id) ||
        field(*pin, "spaceId") != field(*target, "spaceId") ||
        field(*pin, "folderId") != field(*target, "folderId")) {
      continue;
    }
    content::WebContents* wc = AddAsleepTabForSidebar(
        browser, field(*pin, "url"), field(*pin, "title"),
        /*pinned=*/true,
        {.space_id = field(*pin, "spaceId"),
         .folder_id = field(*pin, "folderId"),
         .pinned_url = field(*pin, "url"),
         .pin_id = field(*pin, "id")});
    if (!self) {
      return row_id;
    }
    if (!live) {
      break;
    }
    if (wc) {
      const int id = sessions::SessionTabHelper::IdForTab(wc).id();
      opened_pin_rows_[PinRowId(pid, field(*pin, "id"))] = id;
      // (what moves it from its record's place now is this window's, to write)
      if (auto* placement = FindTabPlacement(pid, id)) {
        placement->pin_synced = true;
        placement->pin_space = field(*pin, "spaceId");
        placement->pin_folder = field(*pin, "folderId");
      }
    }
  }
  suppress_background_tab_toast_ = was_suppressed;
  const auto opened = opened_pin_rows_.find(row_id);
  return opened == opened_pin_rows_.end() ? row_id : opened->second;
}

void ZanInvarSidebar::OpenHeldBackPins(BrowserWindowInterface* browser,
                                       const std::string& method,
                                       base::DictValue& params) {
  // (a row being carried keeps its id, or its drag is lost: only let go;
  // download commands carry download item IDs, not tab IDs)
  const std::string* phase = params.FindString("phase");
  if (held_back_rows_.empty() || method.starts_with("popup") ||
      method == "openDownloadItem" || method == "showDownloadInFolder" ||
      method == "startDownloadFileDrag" ||
      method == "cancelDownload" || method == "pauseDownload" ||
      method == "resumeDownload" || method == "keepDownload" ||
      method == "discardDownload" ||
      (method == "tabDragUpdate" && (!phase || *phase != "drop"))) {
    return;
  }
  auto self = weak_factory_.GetWeakPtr();
  auto live = browser->GetWeakPtr();
  const auto open = [&](base::Value& value) {
    if (self && live && value.is_int() &&
        self->held_back_rows_.contains(value.GetInt())) {
      value = base::Value(self->OpenHeldBackPin(browser, value.GetInt()));
    }
  };
  // (every name a tab goes by in what the UI asks for)
  for (const char* key : {"afterId", "beforeId", "id", "ids", "sourceId",
                          "tabId", "targetId"}) {
    base::Value* value = params.Find(key);
    if (base::ListValue* list = value ? value->GetIfList() : nullptr) {
      std::ranges::for_each(*list, open);
    } else if (value) {
      open(*value);
    }
  }
}

ZanInvarSidebar::OpenPinnedResult ZanInvarSidebar::OpenPinnedTabInPlace(
    BrowserWindowInterface* active_browser,
    TabStripModel* model,
    const std::string& target_spec,
    const base::DictValue& params) {
  auto self = weak_factory_.GetWeakPtr();
  auto live = active_browser->GetWeakPtr();

  const std::string* req_folder_ptr = params.FindString("folderId");
  const std::string req_folder =
      req_folder_ptr ? *req_folder_ptr : std::string();
  const std::string* req_space_ptr = params.FindString("spaceId");
  std::string space_id = req_space_ptr ? *req_space_ptr : std::string();
  std::string folder_id;
  if (!req_folder.empty()) {
    for (const base::Value& item : cached_folders_) {
      const base::DictValue* fl = item.GetIfDict();
      const std::string* fid = fl ? fl->FindString("id") : nullptr;
      if (fid && *fid == req_folder) {
        folder_id = *fid;
        if (const std::string* fspace = fl->FindString("spaceId");
            fspace && !fspace->empty()) {
          space_id = *fspace;
        }
        break;
      }
    }
    if (folder_id.empty()) {
      space_id = EffectiveSpaceId(nullptr);
    }
  }
  if (space_id.empty()) {
    space_id = EffectiveSpaceId(nullptr);
  }

  const std::string pid = GetActiveProfileId();
  const std::string persist_space = PersistSpaceIdForProfile(pid, space_id);
  const std::string target_norm = NormalizePinComparableUrl(target_spec);
  for (int i = 0; i < model->count(); ++i) {
    if (!model->IsTabPinned(i)) {
      continue;
    }
    content::WebContents* wc = model->GetWebContentsAt(i);
    if (!wc || IsEmptyPlaceholderTab(wc)) {
      continue;
    }
    const int tid = sessions::SessionTabHelper::IdForTab(wc).id();
    const TabPlacement* pl = FindTabPlacement(pid, tid);
    if (!pl || !pl->essential_id.empty() || pl->pin_removed ||
        (!pl->pin_id.empty() &&
         IsPinSuppressedByReconciler(pid, pl->pin_id))) {
      continue;
    }
    if (PersistSpaceIdForProfile(pid, pl->space_id) == persist_space &&
        pl->folder_id == folder_id &&
        (NormalizePinComparableUrl(pl->pinned_url) == target_norm ||
         NormalizePinComparableUrl(wc->GetVisibleURL().spec()) ==
             target_norm)) {
      model->ActivateTabAt(i);
      if (!self) {
        return OpenPinnedResult::kDetached;
      }
      self->PushSnapshot();
      if (!self) {
        return OpenPinnedResult::kDetached;
      }
      return OpenPinnedResult::kOpened;
    }
  }

  const std::set<std::string> held = HeldPins(model);
  for (const base::Value& item : cached_pins_) {
    const base::DictValue* pin = item.GetIfDict();
    const std::string* pin_id = pin ? pin->FindString("id") : nullptr;
    const std::string* pin_url = pin ? pin->FindString("url") : nullptr;
    if (!pin_id || !pin_url || held.contains(*pin_id) ||
        IsPinSuppressedByReconciler(pid, *pin_id) ||
        NormalizePinComparableUrl(*pin_url) != target_norm) {
      continue;
    }
    const std::string* pspace = pin->FindString("spaceId");
    const std::string* pfolder = pin->FindString("folderId");
    const std::string pin_space = pspace ? *pspace : std::string();
    const std::string pin_folder = pfolder ? *pfolder : std::string();
    if (pin_space == persist_space && pin_folder == folder_id) {
      const int row_id = PinRowId(pid, *pin_id);
      if (held_back_rows_.contains(row_id)) {
        const int opened_tid = OpenHeldBackPin(active_browser, row_id);
        if (!self) {
          return OpenPinnedResult::kDetached;
        }
        if (!live) {
          return OpenPinnedResult::kFailed;
        }
        auto idx = FindTabIndexById(model, opened_tid);
        if (!idx) {
          return OpenPinnedResult::kFailed;
        }
        model->ActivateTabAt(*idx);
        if (!self) {
          return OpenPinnedResult::kDetached;
        }
        self->PushSnapshot();
        if (!self) {
          return OpenPinnedResult::kDetached;
        }
        return OpenPinnedResult::kOpened;
      }
    }
  }

  content::WebContents* wc = chrome::AddAndReturnTabAt(
      active_browser, GURL(target_spec), model->IndexOfFirstNonPinnedTab(),
      /*foreground=*/true);
  if (!self) {
    return OpenPinnedResult::kDetached;
  }
  if (!live || !wc) {
    return OpenPinnedResult::kFailed;
  }
  auto wc_weak = wc->GetWeakPtr();
  const int tid = sessions::SessionTabHelper::IdForTab(wc).id();
  const int new_idx = model->GetIndexOfWebContents(wc);
  if (tid <= 0 || new_idx == TabStripModel::kNoTab) {
    return OpenPinnedResult::kFailed;
  }
  TabPlacement& pl = tab_placements_by_profile_[pid][tid];
  pl.space_id = space_id;
  pl.folder_id = folder_id;
  pl.pinned_url = target_norm;
  pl.reset_from_url.clear();
  if (pl.pin_id.empty()) {
    MarkExplicitUserPinIntent(pid, tid);
  }
  model->SetTabPinned(new_idx, true);
  if (!self) {
    return OpenPinnedResult::kDetached;
  }
  if (!live || !wc_weak) {
    return OpenPinnedResult::kFailed;
  }
  self->SaveSessionTab(wc_weak.get());
  self->PushSnapshot();
  if (!self) {
    return OpenPinnedResult::kDetached;
  }
  return OpenPinnedResult::kOpened;
}

}  // namespace zan
