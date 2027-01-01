#include "chrome/browser/ui/zan/zan_session_placement.h"

#include <array>
#include <memory>
#include <set>
#include <string_view>
#include <utility>

#include "base/callback_list.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/supports_user_data.h"
#include "base/values.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/sessions/session_service_factory.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/zan/zan_essentials_policy.h"
#include "chrome/browser/ui/zan/zan_pinned_tab_policy.h"
#include "components/sessions/content/content_serialized_navigation_builder.h"
#include "components/sessions/content/session_tab_helper.h"
#include "components/sessions/core/serialized_navigation_entry.h"
#include "content/public/browser/navigation_entry.h"
#include "content/public/browser/web_contents.h"
#include "url/gurl.h"

namespace zan {
namespace {

// Space and folder IDs are generated as 36-byte UUIDs. Allow legacy IDs
// up to 64 bytes. Pinned URLs cap at 4096 bytes. The version precedes both wire formats.
constexpr size_t kMaxIdBytes = 64;
constexpr size_t kMaxPinnedUrlBytes = 4096;
constexpr std::string_view kWireVersion = "1:";

std::set<int>& ActiveLivePageCompanionTabIds() {
  static auto* ids = new std::set<int>();
  return *ids;
}

struct TabState : base::SupportsUserData::Data {
  ~TabState() override {
    if (tracked_session_tab_id > 0) {
      ActiveLivePageCompanionTabIds().erase(tracked_session_tab_id);
    }
  }
  SessionPlacement placement;
  bool restored = false;
  std::string live_page_companion_pin_id;
  int tracked_session_tab_id = 0;
};

template <typename T>
T* UserData(base::SupportsUserData* host, bool create) {
  static const char key = 0;
  auto* data = static_cast<T*>(host->GetUserData(&key));
  if (!data && create) {
    auto owned = std::make_unique<T>();
    data = owned.get();
    host->SetUserData(&key, std::move(owned));
  }
  return data;
}

struct WindowState {
  std::string space;
  bool restored = false;
  base::CallbackListSubscription closed;
};
struct ProfileWindows : base::SupportsUserData::Data {
  std::map<int, WindowState> windows;
};

WindowState* ForWindow(BrowserWindowInterface* browser, bool create) {
  if (!browser->GetProfile()->IsRegularProfile()) {
    return nullptr;
  }
  auto* profile = UserData<ProfileWindows>(browser->GetProfile(), create);
  if (!profile) {
    return nullptr;
  }
  const int id = browser->GetSessionID().id();
  auto it = profile->windows.find(id);
  if (it != profile->windows.end()) {
    return &it->second;
  }
  if (!create || browser->IsDeleteScheduled()) {
    return nullptr;
  }
  auto& state = profile->windows[id];
  state.closed = browser->RegisterBrowserDidClose(base::BindRepeating(
      [](ProfileWindows* owner, BrowserWindowInterface* closed) {
        owner->windows.erase(closed->GetSessionID().id());
      }, base::Unretained(profile)));
  return &state;
}

}  // namespace

std::string SerializePlacement(const SessionPlacement& placement) {
  if (placement == SessionPlacement{}) {
    return {};
  }
  // Trailing empty fields are left out, as the older readers wrote them.
  const std::string* const all[] = {
      &placement.space_id,     &placement.folder_id, &placement.pinned_url,
      &placement.essential_id, &placement.pin_id,    &placement.reset_from_url};
  size_t count = 2;
  size_t at = 0;
  for (const std::string* field : all) {
    ++at;
    count = at > count && !field->empty() ? at : count;
  }
  base::ListValue fields;
  for (const std::string* field : all) {
    if (fields.size() < count) {
      fields.Append(*field);
    }
  }
  auto json = base::WriteJson(fields);
  return json ? std::string(kWireVersion) + *json : std::string();
}

std::string SerializedTabPlacement(content::WebContents* tab) {
  auto* state = UserData<TabState>(tab, false);
  return state ? SerializePlacement(state->placement) : std::string();
}

bool IsTabInWindowSpace(content::WebContents* tab, const std::string& space) {
  auto* state = UserData<TabState>(tab, false);
  return !state || !state->placement.essential_id.empty() ||
         state->placement.space_id.empty() || space.empty() ||
         state->placement.space_id == space;
}

bool IsTabEssential(content::WebContents* tab) {
  auto* state = tab ? UserData<TabState>(tab, false) : nullptr;
  return state && !state->placement.essential_id.empty();
}

std::string WindowSpace(BrowserWindowInterface* browser) {
  auto* state = ForWindow(browser, false);
  return state ? state->space : std::string();
}

std::string SerializedWindowSpace(BrowserWindowInterface* browser) {
  auto* state = ForWindow(browser, false);
  return state && !state->space.empty() ? std::string(kWireVersion) + state->space
                                       : std::string();
}

void RestoreTabPlacement(content::WebContents* tab,
                         const std::map<std::string, std::string>& extra) {
  auto it = extra.find(kTabPlacement);
  if (it == extra.end() || !it->second.starts_with(kWireVersion) ||
      it->second.size() >
          4 * kMaxIdBytes * 6 + 2 * kMaxPinnedUrlBytes * 6 + 32) {
    return;
  }
  auto fields = base::JSONReader::ReadList(it->second.substr(kWireVersion.size()),
                                           base::JSON_PARSE_RFC);
  if (!fields || fields->size() < 2 || fields->size() > 6) {
    return;
  }
  for (const base::Value& field : *fields) {
    if (!field.is_string()) {
      return;
    }
  }
  const std::string& space_id = (*fields)[0].GetString();
  const std::string& folder_id = (*fields)[1].GetString();
  const std::string raw_pinned_url =
      fields->size() >= 3 ? (*fields)[2].GetString() : std::string();
  const std::string pinned_url(NormalizePinnedTabUrl(raw_pinned_url));
  const std::string essential_id =
      fields->size() >= 4 ? (*fields)[3].GetString() : std::string();
  const std::string pin_id =
      fields->size() >= 5 ? (*fields)[4].GetString() : std::string();
  const std::string reset_from_url =
      fields->size() >= 6 ? (*fields)[5].GetString() : std::string();
  if ((!raw_pinned_url.empty() && pinned_url.empty()) ||
      (!essential_id.empty() && !IsValidEssentialId(essential_id)) ||
      (space_id.empty() && folder_id.empty() && pinned_url.empty() &&
       essential_id.empty()) ||
      space_id.size() > kMaxIdBytes || folder_id.size() > kMaxIdBytes ||
      pinned_url.size() > kMaxPinnedUrlBytes ||
      essential_id.size() > kMaxIdBytes || pin_id.size() > kMaxIdBytes ||
      reset_from_url.size() > kMaxPinnedUrlBytes) {
    return;
  }
  auto* state = UserData<TabState>(tab, true);
  state->placement = {space_id,     folder_id, pinned_url,
                      essential_id, pin_id,    reset_from_url};
  state->restored = true;
}

int RestoreAtPin(content::WebContents* tab,
                 std::vector<std::unique_ptr<content::NavigationEntry>>& entries,
                 int selected) {
  auto* state = UserData<TabState>(tab, false);
  if (!state || state->placement.pinned_url.empty() ||
      !state->placement.essential_id.empty() || selected < 0 ||
      static_cast<size_t>(selected) >= entries.size() ||
      entries[selected]->GetVirtualURL().spec() ==
          state->placement.pinned_url) {
    return selected;
  }
  std::array<sessions::SerializedNavigationEntry, 1> pin;
  pin[0].set_virtual_url(GURL(state->placement.pinned_url));
  auto made = sessions::ContentSerializedNavigationBuilder::ToNavigationEntries(
      pin, tab->GetBrowserContext());
  if (made.empty()) {
    return selected;
  }
  entries.resize(selected + 1);
  entries.push_back(std::move(made.front()));
  state->placement.reset_from_url.clear();
  return selected + 1;
}

void RestoreWindowSpace(BrowserWindowInterface* browser,
                        const std::map<std::string, std::string>& extra) {
  auto it = extra.find(kWindowSpace);
  if (it == extra.end() || !it->second.starts_with(kWireVersion) ||
      it->second.size() <= kWireVersion.size() ||
      it->second.size() > kWireVersion.size() + kMaxIdBytes) {
    return;
  }
  auto* state = ForWindow(browser, true);
  if (state) {
    state->restored = false;
    SaveWindowSpace(browser, it->second.substr(kWireVersion.size()));
    state->restored = true;
  }
}

std::optional<SessionPlacement> TakeRestoredPlacement(content::WebContents* tab) {
  auto* state = UserData<TabState>(tab, false);
  if (state && std::exchange(state->restored, false)) {
    return state->placement;
  }
  return std::nullopt;
}

std::optional<std::string> TakeRestoredWindowSpace(BrowserWindowInterface* browser) {
  auto* state = ForWindow(browser, false);
  if (state && std::exchange(state->restored, false)) {
    return state->space;
  }
  return std::nullopt;
}

void SaveTabPlacement(BrowserWindowInterface* browser, content::WebContents* tab,
                      const SessionPlacement& placement) {
  if (!tab || IsTabLivePageCompanion(tab)) {
    return;
  }
  if (placement.space_id.size() > kMaxIdBytes ||
      placement.folder_id.size() > kMaxIdBytes ||
      placement.pinned_url.size() > kMaxPinnedUrlBytes ||
      (!placement.pinned_url.empty() &&
       NormalizePinnedTabUrl(placement.pinned_url).empty()) ||
      placement.essential_id.size() > kMaxIdBytes ||
      placement.pin_id.size() > kMaxIdBytes ||
      placement.reset_from_url.size() > kMaxPinnedUrlBytes ||
      (!placement.essential_id.empty() &&
       !IsValidEssentialId(placement.essential_id))) {
    return;
  }
  auto* state = UserData<TabState>(tab, placement != SessionPlacement{});
  if (!state || state->restored || state->placement == placement) {
    return;
  }
  state->placement = placement;
  if (auto* service = SessionServiceFactory::GetForProfileIfExisting(browser->GetProfile())) {
    service->AddTabExtraData(browser->GetSessionID(),
                             sessions::SessionTabHelper::IdForTab(tab),
                             kTabPlacement, SerializedTabPlacement(tab));
  }
}

void SaveWindowSpace(BrowserWindowInterface* browser, const std::string& space) {
  if (space.size() > kMaxIdBytes) {
    return;
  }
  auto* state = ForWindow(browser, !space.empty());
  if (!state || state->restored || state->space == space) {
    return;
  }
  state->space = space;
  if (auto* service = SessionServiceFactory::GetForProfileIfExisting(browser->GetProfile())) {
    service->AddWindowExtraData(browser->GetSessionID(), kWindowSpace,
                                SerializedWindowSpace(browser));
  }
}

std::string GetTabPlacementPinId(const content::WebContents* tab) {
  if (!tab) return {};
  auto* state =
      UserData<TabState>(const_cast<content::WebContents*>(tab), false);
  return state ? state->placement.pin_id : std::string();
}

void ClearTabPinPlacementForLivePageTakeover(content::WebContents* tab) {
  if (!tab) return;
  auto* state = UserData<TabState>(tab, false);
  if (!state) return;
  state->restored = false;
  SessionPlacement cleared;
  cleared.space_id = state->placement.space_id;
  state->placement = cleared;
}

bool IsTabLivePageCompanion(const content::WebContents* tab) {
  return !GetTabLivePageCompanionPinId(tab).empty();
}

bool IsLivePageCompanionSessionTabId(int tab_id) {
  return tab_id > 0 && ActiveLivePageCompanionTabIds().contains(tab_id);
}

std::string GetTabLivePageCompanionPinId(const content::WebContents* tab) {
  if (!tab) return {};
  auto* state =
      UserData<TabState>(const_cast<content::WebContents*>(tab), false);
  return state ? state->live_page_companion_pin_id : std::string();
}

void SetTabLivePageCompanion(content::WebContents* tab,
                             const std::string& pin_id) {
  if (!tab || pin_id.empty() || pin_id.size() > kMaxIdBytes) return;
  ClearTabLivePageCompanion(tab, /*keep_session_excluded=*/true);
  UserData<TabState>(tab, true)->live_page_companion_pin_id = pin_id;
}

void ClearTabLivePageCompanion(content::WebContents* tab,
                               bool keep_session_excluded) {
  if (!tab) return;
  const int tid = sessions::SessionTabHelper::IdForTab(tab).id();
  auto* state = UserData<TabState>(tab, keep_session_excluded);
  if (state) {
    state->live_page_companion_pin_id.clear();
    const int old = state->tracked_session_tab_id;
    if (old > 0 && (!keep_session_excluded || old != tid)) {
      ActiveLivePageCompanionTabIds().erase(old);
    }
    state->tracked_session_tab_id = keep_session_excluded ? tid : 0;
  }
  if (tid > 0) {
    if (keep_session_excluded) ActiveLivePageCompanionTabIds().insert(tid);
    else ActiveLivePageCompanionTabIds().erase(tid);
  }
}

}  // namespace zan
