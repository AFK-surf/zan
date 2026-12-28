#!/usr/bin/env python3
"""Compile the real Automatic Picture-in-Picture host paths (default migration, Settings switch, Site Controls row)."""
import re

from cpp_host_harness import ZAN_DIR, compile_and_run, extract_braced, extract_slice
from chromium_test_stubs import STD_INCLUDES

BRIDGE = (ZAN_DIR / "zan_window_bridge.cc").read_text()
SIDEBAR = (ZAN_DIR / "zan_invar_sidebar.cc").read_text()

bridge = "\n".join(
    extract_braced(BRIDGE, signature)
    for signature in (
        "ContentSettingsType ToContentSettingsType(SitePermissionKey key)",
        "SitePermissionSetting FromContentSetting(ContentSetting setting)",
        "ContentSetting ToContentSetting(SitePermissionSetting setting)",
        "HostContentSettingsMap* RegularProfileSettingsMap(Profile* profile)",
        "bool IsAutoPipInUse(content::WebContents* wc)",
        "GURL EffectiveSiteControlsUrl(content::WebContents* wc)",
        "base::ListValue GetSitePermissions(content::WebContents* wc)",
        "void EnsureAutoPipDefaultApplied(Profile* profile)",
        "bool GetAutoPipDefaultEnabled(Profile* profile)",
        "bool SetAutoPipDefaultEnabled(Profile* profile, bool enabled)",
    )
)
observer = extract_slice(SIDEBAR, "    if (content_type_set.ContainsAllTypes() ||",
                         "      owner_->ScheduleCoalescedSnapshot();", include_end=True) + "\n    }"
bind = extract_slice(SIDEBAR, "  // Zan allows Automatic Picture-in-Picture by default (one-shot migration).",
                     "  PrefService* host_prefs = TopToolbarPrefsFor(")
snapshot = re.search(r'^  snap\.Set\("autoPipEnabled",[^;]+;', SIDEBAR, re.M).group()
rpc = extract_slice(SIDEBAR, '  if (method == "setAutoPipEnabled") {', '  if (method == "selectFavorite"')

HARNESS = STD_INCLUDES + r"""
#include <string_view>
#include "chrome/browser/ui/zan/zan_site_controls_policy.h"
using std::string;

enum class ContentSettingsType {
  DEFAULT, MEDIASTREAM_CAMERA, MEDIASTREAM_MIC, GEOLOCATION, NOTIFICATIONS,
  CLIPBOARD_READ_WRITE, AUTO_PICTURE_IN_PICTURE, COOKIES,
};
enum ContentSetting {
  CONTENT_SETTING_DEFAULT, CONTENT_SETTING_ALLOW, CONTENT_SETTING_BLOCK, CONTENT_SETTING_ASK,
};
struct ContentSettingsPattern {
  bool wildcard = true;
  static ContentSettingsPattern Wildcard() { return {}; }
  bool operator!=(const ContentSettingsPattern& o) const { return wildcard != o.wildcard; }
};
struct ContentSettingsTypeSet {
  std::set<ContentSettingsType> types;
  bool all = false;
  bool ContainsAllTypes() const { return all; }
  bool Contains(ContentSettingsType t) const { return all || types.count(t); }
};
struct GURL {
  string s;
  bool is_valid() const { return !s.empty(); }
  bool is_empty() const { return s.empty(); }
  const string& spec() const { return s; }
};
namespace content_settings {
struct SettingInfo {
  ContentSettingsPattern primary_pattern, secondary_pattern;
};
}
namespace content {
struct RenderFrameHost;
struct BrowserContext;
struct WebContents;
}
namespace content_settings {
struct PageSpecificContentSettings {
  std::set<ContentSettingsType> allowed, blocked;
  bool IsContentAllowed(ContentSettingsType t) const { return allowed.count(t); }
  bool IsContentBlocked(ContentSettingsType t) const { return blocked.count(t); }
  static PageSpecificContentSettings* GetForFrame(content::RenderFrameHost* rfh);
};
}
struct PrefService {
  std::map<string, bool> registered;
  const void* FindPreference(const char* key) const { return registered.count(key) ? this : nullptr; }
  bool GetBoolean(const char* key) const { return registered.at(key); }
  void SetBoolean(const char* key, bool v) { registered.at(key) = v; }
};
struct HostContentSettingsMap {
  bool off_the_record = false;
  ContentSetting auto_pip_default = CONTENT_SETTING_ASK;  // Chromium's registry default.
  std::map<string, ContentSetting> site;
  int default_writes = 0;
  ContentSetting GetDefaultContentSetting(ContentSettingsType t) const {
    return t == ContentSettingsType::AUTO_PICTURE_IN_PICTURE ? auto_pip_default : CONTENT_SETTING_ASK;
  }
  void SetDefaultContentSetting(ContentSettingsType t, ContentSetting s) {
    assert(!off_the_record);  // Chromium NOTREACHED()s here for an OTR map.
    assert(t == ContentSettingsType::AUTO_PICTURE_IN_PICTURE);
    assert(s == CONTENT_SETTING_ALLOW || s == CONTENT_SETTING_BLOCK);
    ++default_writes;
    auto_pip_default = s;
  }
  static string Key(const GURL& url, ContentSettingsType t) { return url.s + "#" + std::to_string(int(t)); }
  ContentSetting GetContentSetting(const GURL& a, const GURL&, ContentSettingsType t,
                                   content_settings::SettingInfo* info) const {
    auto it = site.find(Key(a, t));
    if (it != site.end()) {
      info->primary_pattern.wildcard = false;
      return it->second;
    }
    return GetDefaultContentSetting(t);
  }
  void SetContentSettingDefaultScope(const GURL& a, const GURL&, ContentSettingsType t, ContentSetting s) {
    if (s == CONTENT_SETTING_DEFAULT) site.erase(Key(a, t)); else site[Key(a, t)] = s;
  }
};
struct Profile {
  bool regular = true;
  PrefService prefs;
  HostContentSettingsMap map;
  bool IsRegularProfile() const { return regular; }
  PrefService* GetPrefs() { return &prefs; }
  static Profile* FromBrowserContext(content::BrowserContext* ctx);
};
struct HostContentSettingsMapFactory {
  static HostContentSettingsMap* GetForProfile(Profile* p) { return &p->map; }
};
namespace content {
struct BrowserContext { Profile* profile; };
struct RenderFrameHost { content_settings::PageSpecificContentSettings* pscs; };
struct WebContents {
  GURL url;
  BrowserContext ctx;
  content_settings::PageSpecificContentSettings pscs;
  RenderFrameHost frame{&pscs};
  bool pip_video = false, pip_document = false;
  const GURL& GetLastCommittedURL() const { return url; }
  const GURL& GetVisibleURL() const { return url; }
  BrowserContext* GetBrowserContext() { return &ctx; }
  RenderFrameHost* GetPrimaryMainFrame() { return &frame; }
  bool HasPictureInPictureVideo() const { return pip_video; }
  bool HasPictureInPictureDocument() const { return pip_document; }
};
}
Profile* Profile::FromBrowserContext(content::BrowserContext* ctx) { return ctx->profile; }
content_settings::PageSpecificContentSettings*
content_settings::PageSpecificContentSettings::GetForFrame(content::RenderFrameHost* rfh) { return rfh->pscs; }
struct AutoPictureInPictureTabHelper {
  bool registered = false, in_auto_pip = false;
  bool HasAutoPictureInPictureBeenRegistered() const { return registered; }
  bool IsInAutoPictureInPicture() const { return in_auto_pip; }
  static std::map<content::WebContents*, AutoPictureInPictureTabHelper*> helpers;
  static AutoPictureInPictureTabHelper* FromWebContents(content::WebContents* wc) {
    auto it = helpers.find(wc);
    return it == helpers.end() ? nullptr : it->second;
  }
};
std::map<content::WebContents*, AutoPictureInPictureTabHelper*> AutoPictureInPictureTabHelper::helpers;
namespace base {
struct Value { template <class T> explicit Value(T) {} };
struct DictValue {
  std::map<string, std::variant<string, bool>> m;
  void Set(const char* k, string v) { m[k] = std::move(v); }
  void Set(const char* k, bool v) { m[k] = v; }
};
struct ListValue {
  std::vector<DictValue> items;
  void Append(DictValue d) { items.push_back(std::move(d)); }
};
}

namespace zan {
@@BRIDGE@@
}  // namespace zan
using namespace zan;

struct Params {
  std::optional<bool> enabled;
  std::optional<bool> FindBool(const char* k) const { assert(string(k) == "enabled"); return enabled; }
};
struct Browser {
  Profile* profile;
  Profile* GetProfile() { return profile; }
};
struct Snapshot : std::map<string, bool> {
  void Set(const char* k, bool v) { (*this)[k] = v; }
};
struct Sidebar {
  Browser* browser_;
  Browser* active;
  int pushes = 0, scheduled = 0;
  bool last_ok = false;
  Sidebar* owner_ = this;
  void ScheduleCoalescedSnapshot() { ++scheduled; }
  void PushSnapshot() { ++pushes; }
  void Reply(int, int, bool ok, base::Value) { last_ok = ok; }
  void OnContentSettingChanged(ContentSettingsTypeSet content_type_set) {
    if (!owner_) return;
@@OBSERVER@@
  }
  void BindTopToolbarPreference(Profile* profile) {
@@BIND@@
  }
  Snapshot BuildSnapshot() const {
    Snapshot snap;
@@SNAPSHOT@@
    return snap;
  }
  void Dispatch(const string& method, Params params) {
    Browser* active_browser = active;
    int reply_surface_id = 0, req_id = 1;
@@RPC@@
  }
  bool Invoke(const string& method, Params params) {
    last_ok = false;
    Dispatch(method, params);
    return last_ok;
  }
};

string State(const base::DictValue& d, const char* k) { return std::get<string>(d.m.at(k)); }
bool Flag(const base::DictValue& d, const char* k) { return std::get<bool>(d.m.at(k)); }
const base::DictValue* AutoPipRow(const base::ListValue& list) {
  for (const auto& d : list.items) if (State(d, "key") == "auto_pip") return &d;
  return nullptr;
}

int main() {
  // 1. First run of a regular profile: Chromium's Ask default migrates to Allow, once.
  Profile fresh;
  fresh.prefs.registered[kAutoPipDefaultAppliedPref] = false;
  EnsureAutoPipDefaultApplied(&fresh);
  assert(fresh.map.auto_pip_default == CONTENT_SETTING_ALLOW && fresh.map.default_writes == 1);
  assert(fresh.prefs.GetBoolean(kAutoPipDefaultAppliedPref));
  EnsureAutoPipDefaultApplied(&fresh);
  assert(fresh.map.default_writes == 1);

  // 2. A Block the user already chose is never overwritten, and the marker still lands.
  Profile blocked;
  blocked.prefs.registered[kAutoPipDefaultAppliedPref] = false;
  blocked.map.auto_pip_default = CONTENT_SETTING_BLOCK;
  EnsureAutoPipDefaultApplied(&blocked);
  assert(blocked.map.auto_pip_default == CONTENT_SETTING_BLOCK && blocked.map.default_writes == 0);
  assert(blocked.prefs.GetBoolean(kAutoPipDefaultAppliedPref));

  // 3. After the marker, a default back at Ask (e.g. chrome://settings reset) is never rewritten.
  fresh.map.auto_pip_default = CONTENT_SETTING_ASK;
  EnsureAutoPipDefaultApplied(&fresh);
  assert(fresh.map.auto_pip_default == CONTENT_SETTING_ASK && fresh.map.default_writes == 1);

  // 4. Off-the-record / unregistered pref / null: never touch the map (the mock asserts on OTR writes).
  Profile otr;
  otr.regular = false;
  otr.map.off_the_record = true;
  otr.prefs.registered[kAutoPipDefaultAppliedPref] = false;
  EnsureAutoPipDefaultApplied(&otr);
  assert(!SetAutoPipDefaultEnabled(&otr, true) && !GetAutoPipDefaultEnabled(&otr));
  assert(otr.map.default_writes == 0 && !otr.prefs.GetBoolean(kAutoPipDefaultAppliedPref));
  Profile unregistered;
  EnsureAutoPipDefaultApplied(&unregistered);
  assert(unregistered.map.default_writes == 0);
  EnsureAutoPipDefaultApplied(nullptr);
  assert(!GetAutoPipDefaultEnabled(nullptr) && !SetAutoPipDefaultEnabled(nullptr, true));

  // 5. Settings' global switch reads and writes the default (Allow <-> Block) and marks the migration done.
  Profile user;
  user.prefs.registered[kAutoPipDefaultAppliedPref] = false;
  assert(!GetAutoPipDefaultEnabled(&user));  // Ask reads Off until migrated.
  assert(SetAutoPipDefaultEnabled(&user, false));
  assert(user.map.auto_pip_default == CONTENT_SETTING_BLOCK && !GetAutoPipDefaultEnabled(&user));
  assert(user.prefs.GetBoolean(kAutoPipDefaultAppliedPref));
  EnsureAutoPipDefaultApplied(&user);
  assert(user.map.auto_pip_default == CONTENT_SETTING_BLOCK);
  assert(SetAutoPipDefaultEnabled(&user, true) && GetAutoPipDefaultEnabled(&user));

  // 6. Site Controls row: hidden until the page uses auto-PiP; default Allow is not "non-default".
  content::WebContents wc;
  wc.url.s = "https://video.example/watch";
  wc.ctx.profile = &user;
  assert(!AutoPipRow(GetSitePermissions(&wc)));
  AutoPictureInPictureTabHelper helper;
  AutoPictureInPictureTabHelper::helpers[&wc] = &helper;
  assert(!AutoPipRow(GetSitePermissions(&wc)));
  helper.registered = true;
  auto list = GetSitePermissions(&wc);
  const auto* row = AutoPipRow(list);
  assert(row && State(*row, "state") == "allow" && Flag(*row, "inUse") && !Flag(*row, "isNonDefault"));
  for (const auto& d : list.items) {
    if (State(d, "key") != "auto_pip") assert(!Flag(d, "isNonDefault"));
  }
  helper.registered = false;
  helper.in_auto_pip = true;
  assert(AutoPipRow(GetSitePermissions(&wc)));
  helper.in_auto_pip = false;
  wc.pip_video = true;
  assert(AutoPipRow(GetSitePermissions(&wc)));
  wc.pip_video = false;
  wc.pip_document = true;
  assert(AutoPipRow(GetSitePermissions(&wc)));
  wc.pip_document = false;
  // A per-site Block is exposed (non-default) even while idle; Reset clears it back to the default.
  assert(SetSitePermissionForTest(&wc));
  list = GetSitePermissions(&wc);
  row = AutoPipRow(list);
  assert(row && State(*row, "state") == "block" && !Flag(*row, "inUse") && Flag(*row, "isNonDefault"));
  user.map.SetContentSettingDefaultScope(wc.url, wc.url, ContentSettingsType::AUTO_PICTURE_IN_PICTURE,
                                         ToContentSetting(SitePermissionSetting::kAsk));
  assert(!AutoPipRow(GetSitePermissions(&wc)));
  // pscs never decides auto-PiP use: only the PiP signals do.
  wc.pscs.allowed.insert(ContentSettingsType::AUTO_PICTURE_IN_PICTURE);
  assert(!AutoPipRow(GetSitePermissions(&wc)));
  wc.pscs.allowed.insert(ContentSettingsType::MEDIASTREAM_CAMERA);
  list = GetSitePermissions(&wc);
  assert(list.items.size() == 1 && State(list.items[0], "key") == "camera");

  // 7. Sidebar wiring: binding migrates the host and member profiles, the snapshot reports the
  //    active profile's switch, the RPC flips it, and a default change refreshes every window.
  Profile host_profile, member_profile;
  host_profile.prefs.registered[kAutoPipDefaultAppliedPref] = false;
  member_profile.prefs.registered[kAutoPipDefaultAppliedPref] = false;
  Browser host{&host_profile}, member{&member_profile}, private_window{&otr};
  Sidebar sidebar{&host, &host};
  sidebar.BindTopToolbarPreference(&member_profile);
  assert(host_profile.map.auto_pip_default == CONTENT_SETTING_ALLOW);
  assert(member_profile.map.auto_pip_default == CONTENT_SETTING_ALLOW);
  assert(sidebar.BuildSnapshot().at("autoPipEnabled"));
  assert(sidebar.Invoke("setAutoPipEnabled", {false}) && sidebar.pushes == 1);
  assert(host_profile.map.auto_pip_default == CONTENT_SETTING_BLOCK && !sidebar.BuildSnapshot().at("autoPipEnabled"));
  sidebar.active = &member;
  assert(sidebar.BuildSnapshot().at("autoPipEnabled"));
  assert(!sidebar.Invoke("setAutoPipEnabled", {std::nullopt}) && sidebar.pushes == 1);
  sidebar.active = &private_window;
  assert(!sidebar.BuildSnapshot().at("autoPipEnabled"));
  assert(!sidebar.Invoke("setAutoPipEnabled", {true}) && sidebar.pushes == 1 && otr.map.default_writes == 0);
  sidebar.OnContentSettingChanged({{ContentSettingsType::AUTO_PICTURE_IN_PICTURE}});
  assert(sidebar.scheduled == 1);
  sidebar.OnContentSettingChanged({{ContentSettingsType::COOKIES}});
  assert(sidebar.scheduled == 1);
  std::puts("AUTO_PIP_HOST_PASS migrate_once keep_block no_rewrite otr toggle site_row sidebar");
  return 0;
}
"""

# A per-site write through the same map call SetSitePermission makes.
SITE_BLOCK = r"""
bool SetSitePermissionForTest(content::WebContents* wc) {
  Profile* profile = Profile::FromBrowserContext(wc->GetBrowserContext());
  HostContentSettingsMapFactory::GetForProfile(profile)->SetContentSettingDefaultScope(
      wc->GetLastCommittedURL(), wc->GetLastCommittedURL(),
      ToContentSettingsType(SitePermissionKey::kAutoPictureInPicture),
      ToContentSetting(SitePermissionSetting::kBlock));
  return true;
}
"""

code = HARNESS
for marker, text in (("BRIDGE", bridge + SITE_BLOCK), ("OBSERVER", observer), ("BIND", bind),
                     ("SNAPSHOT", snapshot), ("RPC", rpc)):
    assert code.count(f"@@{marker}@@") == 1, marker
    code = code.replace(f"@@{marker}@@", text)
compile_and_run(code, "auto_pip_host")
