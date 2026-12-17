#include "chrome/browser/ui/zan/zan_boost_manager.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/location.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/time/time.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/zan/zan_shared_store.h"
#include "chrome/common/chrome_isolated_world_ids.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "url/gurl.h"

namespace zan {

namespace {

constexpr base::TimeDelta kZapPollInterval = base::Milliseconds(100);

std::string HostForWebContents(content::WebContents* wc) {
  if (!wc) return {};
  content::RenderFrameHost* rfh = wc->GetPrimaryMainFrame();
  if (!rfh || rfh->IsErrorDocument()) return {};
  const GURL& u = wc->GetLastCommittedURL();
  if (!u.is_valid() || u.is_empty() || !u.SchemeIsHTTPOrHTTPS()) return {};
  return NormalizeBoostHost(u.host());
}

std::optional<int> ReadInt(const base::DictValue& d, const char* k) {
  if (auto iv = d.FindInt(k)) return iv;
  if (auto dv = d.FindDouble(k); dv && std::isfinite(*dv))
    return static_cast<int>(std::lround(*dv));
  return std::nullopt;
}

base::DictValue BoostConfigToDict(const BoostConfig& c, bool include_css) {
  base::DictValue d;
  d.Set("host", c.host);
  d.Set("enabled", c.enabled);
  d.Set("colorHex", c.color_hex);
  d.Set("colorContrast", c.color_contrast);
  d.Set("colorLightness", c.color_lightness);
  d.Set("invert", c.invert);
  d.Set("fontFamily", c.font_family);
  d.Set("fontSizePct", c.font_size_pct);
  d.Set("textCase", c.text_case);
  base::ListValue sels;
  for (const std::string& s : c.zapped_selectors) sels.Append(s);
  d.Set("zappedSelectors", std::move(sels));
  if (include_css)
    d.Set("customCss", c.custom_css);
  return d;
}

BoostConfig BoostConfigFromDict(const base::DictValue& d,
                                const BoostConfig* base = nullptr) {
  BoostConfig c = base ? *base : BoostConfig{};
  if (auto* v = d.FindString("host")) c.host = *v;
  if (auto v = d.FindBool("enabled")) c.enabled = *v;
  if (auto* v = d.FindString("colorHex")) c.color_hex = *v;
  if (auto v = ReadInt(d, "colorContrast")) c.color_contrast = *v;
  if (auto v = ReadInt(d, "colorLightness")) c.color_lightness = *v;
  if (auto v = d.FindBool("invert")) c.invert = *v;
  if (auto* v = d.FindString("fontFamily")) c.font_family = *v;
  if (auto v = ReadInt(d, "fontSizePct")) c.font_size_pct = *v;
  if (auto* v = d.FindString("textCase")) c.text_case = *v;
  if (auto* sels = d.FindList("zappedSelectors")) {
    c.zapped_selectors.clear();
    for (const base::Value& item : *sels)
      if (auto* s = item.GetIfString()) c.zapped_selectors.push_back(*s);
  }
  const auto* css = d.FindString("customCss");
  UpdateBoostCustomCss(c, css ? std::optional<std::string_view>(*css)
                             : std::nullopt);
  return SanitizeBoost(c);
}

base::DictValue MakeBoostPatch(const char* op_name, base::ListValue items) {
  base::DictValue field_op, ops, patch;
  field_op.Set(op_name, std::move(items));
  ops.Set("boosts", std::move(field_op));
  patch.Set("__ops", std::move(ops));
  return patch;
}

}  // namespace

class ZanBoostManager::TabObserver : public content::WebContentsObserver {
 public:
  TabObserver(ZanBoostManager* mgr, content::WebContents* wc)
      : content::WebContentsObserver(wc), mgr_(mgr) {}
  ~TabObserver() override = default;

  void DOMContentLoaded(content::RenderFrameHost* rfh) override {
    if (rfh && rfh->IsInPrimaryMainFrame())
      mgr_->ApplyBoostToWebContents(web_contents(), false);
  }
  void DidFinishNavigation(content::NavigationHandle* h) override {
    if (!h || !h->IsInPrimaryMainFrame() || !h->HasCommitted()) return;
    if (mgr_->zap_active_ && mgr_->zap_target_wc_ == web_contents() &&
        (!h->IsSameDocument() ||
         HostForWebContents(web_contents()) != mgr_->zap_target_host_))
      mgr_->StopZap();
    mgr_->ApplyBoostToWebContents(web_contents(), false);
  }
  void PrimaryMainFrameRenderProcessGone(base::TerminationStatus) override {
    if (mgr_->zap_active_ && mgr_->zap_target_wc_ == web_contents())
      mgr_->StopZap();
  }
  void WebContentsDestroyed() override { mgr_->OnTabDestroyed(web_contents()); }

 private:
  raw_ptr<ZanBoostManager> mgr_;
};

ZanBoostManager::ZanBoostManager(base::RepeatingClosure on_state_changed)
    : on_state_changed_(std::move(on_state_changed)) {}

ZanBoostManager::~ZanBoostManager() { Reset(); }

void ZanBoostManager::SetContext(Profile* profile, TabStripModel* model) {
  std::string next_pid;
  if (profile && !profile->IsOffTheRecord() && !profile->IsGuestSession()) {
    std::string raw = profile->GetBaseName().AsUTF8Unsafe();
    if (ZanSharedStore::IsSafeProfileId(raw)) next_pid = std::move(raw);
  }
  const bool profile_changed = (profile_ != profile) || (profile_id_ != next_pid);
  const bool model_changed = (tab_strip_model_ != model);
  if (profile_changed || model_changed) StopZap(/*notify=*/false);

  if (model_changed) {
    tab_observers_.clear();
    if (tab_strip_model_) tab_strip_model_->RemoveObserver(this);
    tab_strip_model_ = model;
    if (tab_strip_model_) {
      tab_strip_model_->AddObserver(this);
      for (int i = 0; i < tab_strip_model_->count(); ++i)
        AttachTabObserver(tab_strip_model_->GetWebContentsAt(i));
    }
  }
  if (profile_changed) {
    profile_observation_.Reset();
    profile_ = profile;
    if (profile_) profile_observation_.Observe(profile_);
    boosts_by_host_.clear();
    boost_order_.clear();
    ++store_read_seq_;
    if (!next_pid.empty()) {
      profile_id_ = next_pid;
      EnsureStoreSubscription();
      ReloadFromStore();
    } else {
      profile_id_.clear();
      store_subscription_ = {};
    }
    NotifyStateChanged();
  } else if (model_changed && !boosts_by_host_.empty()) {
    ApplyAllTabs(false);
  }
}

void ZanBoostManager::Reset() {
  StopZap(/*notify=*/false);
  tab_observers_.clear();
  if (tab_strip_model_) {
    tab_strip_model_->RemoveObserver(this);
    tab_strip_model_ = nullptr;
  }
  store_subscription_ = {};
  profile_observation_.Reset();
  profile_ = nullptr;
  profile_id_.clear();
  boosts_by_host_.clear();
  boost_order_.clear();
  ++store_read_seq_;
}

base::ListValue ZanBoostManager::BuildBoostsSnapshotList(
    bool omit_custom_css) const {
  base::ListValue out;
  for (const std::string& host : boost_order_) {
    auto it = boosts_by_host_.find(host);
    if (it == boosts_by_host_.end())
      continue;
    const BoostEntry& entry = it->second;
    auto item = BoostConfigToDict(entry.config, !omit_custom_css);
    if (omit_custom_css) {
      item.Set("customCssOmitted", true);
      item.Set("customCssLines", entry.css_lines);
      item.Set("customCssRevision", entry.config.custom_css.empty()
                                        ? std::string()
                                        : base::NumberToString(entry.css_revision));
    }
    out.Append(std::move(item));
  }
  return out;
}

base::DictValue ZanBoostManager::GetBoostCss(const std::string& host) const {
  base::DictValue payload;
  payload.Set("host", host);
  auto it = boosts_by_host_.find(host);
  if (it != boosts_by_host_.end()) {
    payload.Set("customCss", it->second.config.custom_css);
    payload.Set("customCssRevision", it->second.config.custom_css.empty()
                                        ? std::string()
                                        : base::NumberToString(it->second.css_revision));
  } else {
    payload.Set("customCss", "");
    payload.Set("customCssRevision", "");
  }
  return payload;
}

base::ListValue ZanBoostManager::SearchBoostCss(std::string_view query) const {
  base::ListValue matches;
  const std::string needle = base::ToLowerASCII(
      base::TrimWhitespaceASCII(query, base::TRIM_ALL));
  if (needle.empty() || needle.size() > kMaxBoostCustomCssBytes)
    return matches;
  for (const auto& [host, entry] : boosts_by_host_) {
    if (base::ToLowerASCII(entry.config.custom_css).find(needle) !=
        std::string::npos) {
      matches.Append(host);
    }
  }
  return matches;
}

std::string ZanBoostManager::GetActiveBoostHost() const {
  return tab_strip_model_
             ? HostForWebContents(tab_strip_model_->GetActiveWebContents())
             : std::string();
}

void ZanBoostManager::SaveBoost(const base::DictValue& params, WriteDoneCallback cb) {
  const std::string host = ResolveTargetHost(params);
  if (host.empty()) { std::move(cb).Run(false, "invalid_host"); return; }
  auto it = boosts_by_host_.find(host);
  BoostConfig cfg = BoostConfigFromDict(
      params, it != boosts_by_host_.end() ? &it->second.config : nullptr);
  cfg.host = host;
  cfg = SanitizeBoost(cfg);
  if (cfg.host.empty()) { std::move(cb).Run(false, "invalid_host"); return; }
  CommitBoostUpdate(cfg, params.FindString("customCss") != nullptr, std::move(cb));
}

void ZanBoostManager::ToggleBoost(const base::DictValue& params, WriteDoneCallback cb) {
  const std::string host = ResolveTargetHost(params);
  if (host.empty()) { std::move(cb).Run(false, "invalid_host"); return; }
  auto it = boosts_by_host_.find(host);
  if (it == boosts_by_host_.end()) { std::move(cb).Run(false, "boost_not_found"); return; }
  BoostConfig updated = it->second.config;
  updated.enabled = params.FindBool("enabled").value_or(!updated.enabled);
  CommitBoostUpdate(updated, /*update_css=*/false, std::move(cb));
}

void ZanBoostManager::DeleteBoost(const base::DictValue& params, WriteDoneCallback cb) {
  const std::string host = ResolveTargetHost(params);
  if (host.empty()) { std::move(cb).Run(false, "invalid_host"); return; }
  if (zap_active_ && zap_target_host_ == host) StopZap();
  boosts_by_host_.erase(host);
  boost_order_.erase(std::remove(boost_order_.begin(), boost_order_.end(), host), boost_order_.end());
  ApplyBoostToMatchingTabs(host, true);
  NotifyStateChanged();
  base::ListValue removes;
  removes.Append(host);
  PersistPatch(MakeBoostPatch("remove", std::move(removes)), std::move(cb));
}

bool ZanBoostManager::StartZap(std::string* error_out) {
  content::WebContents* wc =
      tab_strip_model_ ? tab_strip_model_->GetActiveWebContents() : nullptr;
  content::RenderFrameHost* rfh = wc ? wc->GetPrimaryMainFrame() : nullptr;
  const std::string host = HostForWebContents(wc);
  if (!wc || !rfh || !rfh->IsRenderFrameLive() || host.empty()) {
    if (error_out) *error_out = "unsupported_page";
    return false;
  }
  if (zap_active_) StopZap();
  zap_active_ = true;
  zap_drain_in_flight_ = false;
  ++zap_generation_;
  zap_target_wc_ = wc;
  zap_target_host_ = host;
  rfh->ExecuteJavaScriptInIsolatedWorld(
      base::UTF8ToUTF16(BuildZapStartScript()), base::NullCallback(),
      ISOLATED_WORLD_ID_CHROME_INTERNAL);
  zap_poll_timer_.Start(FROM_HERE, kZapPollInterval,
                        base::BindRepeating(&ZanBoostManager::PollZapQueue,
                                            weak_factory_.GetWeakPtr()));
  NotifyStateChanged();
  return true;
}

void ZanBoostManager::StopZap(bool notify) {
  if (!zap_active_) return;
  zap_active_ = false;
  zap_drain_in_flight_ = false;
  ++zap_generation_;
  zap_poll_timer_.Stop();
  if (zap_target_wc_) {
    if (content::RenderFrameHost* rfh = zap_target_wc_->GetPrimaryMainFrame();
        rfh && rfh->IsRenderFrameLive()) {
      rfh->ExecuteJavaScriptInIsolatedWorld(
          base::UTF8ToUTF16(BuildZapStopScript()), base::NullCallback(),
          ISOLATED_WORLD_ID_CHROME_INTERNAL);
    }
  }
  zap_target_wc_ = nullptr;
  zap_target_host_.clear();
  if (notify) NotifyStateChanged();
}

void ZanBoostManager::UndoZap(const base::DictValue& params, WriteDoneCallback cb) {
  const std::string host = ResolveTargetHost(params);
  if (host.empty()) { std::move(cb).Run(false, "invalid_host"); return; }
  auto it = boosts_by_host_.find(host);
  if (it == boosts_by_host_.end() || it->second.config.zapped_selectors.empty()) {
    std::move(cb).Run(false, "nothing_to_undo");
    return;
  }
  BoostConfig updated = it->second.config;
  updated.zapped_selectors.pop_back();
  CommitBoostUpdate(updated, /*update_css=*/false, std::move(cb));
}

void ZanBoostManager::ResetZaps(const base::DictValue& params, WriteDoneCallback cb) {
  const std::string host = ResolveTargetHost(params);
  if (host.empty()) { std::move(cb).Run(false, "invalid_host"); return; }
  auto it = boosts_by_host_.find(host);
  if (it == boosts_by_host_.end()) { std::move(cb).Run(false, "boost_not_found"); return; }
  BoostConfig updated = it->second.config;
  updated.zapped_selectors.clear();
  CommitBoostUpdate(updated, /*update_css=*/false, std::move(cb));
}

void ZanBoostManager::OnTabStripModelChanged(
    TabStripModel* tab_strip_model,
    const TabStripModelChange& change,
    const TabStripSelectionChange& selection) {
  if (tab_strip_model != tab_strip_model_) return;
  if (change.type() == TabStripModelChange::kInserted) {
    for (const auto& c : change.GetInsert()->contents) {
      AttachTabObserver(c.contents);
      ApplyBoostToWebContents(c.contents, false);
    }
  } else if (change.type() == TabStripModelChange::kRemoved) {
    for (const auto& c : change.GetRemove()->contents) {
      if (zap_active_ && c.contents == zap_target_wc_) StopZap();
      tab_observers_.erase(c.contents);
    }
  } else if (change.type() == TabStripModelChange::kReplaced) {
    const auto* r = change.GetReplace();
    if (r->old_contents) {
      if (zap_active_ && r->old_contents == zap_target_wc_) StopZap();
      tab_observers_.erase(r->old_contents);
    }
    if (r->new_contents) {
      AttachTabObserver(r->new_contents);
      ApplyBoostToWebContents(r->new_contents, false);
    }
  }
  if (selection.active_tab_changed() && zap_active_ &&
      selection.new_contents != zap_target_wc_) {
    StopZap();
  }
}

void ZanBoostManager::OnTabStripModelDestroyed(TabStripModel* tab_strip_model) {
  if (tab_strip_model == tab_strip_model_) Reset();
}

void ZanBoostManager::OnProfileWillBeDestroyed(Profile* profile) {
  if (profile == profile_) Reset();
}

void ZanBoostManager::EnsureStoreSubscription() {
  if (store_subscription_) return;
  if (auto* store = ZanSharedStore::GetInstance()) {
    store_subscription_ = store->RegisterChangeCallback(base::BindRepeating(
        &ZanBoostManager::OnSharedStoreChanged, weak_factory_.GetWeakPtr()));
  }
}

void ZanBoostManager::OnSharedStoreChanged(uintptr_t origin_id,
                                           const base::DictValue& payload) {
  if (origin_id == reinterpret_cast<uintptr_t>(this)) return;
  const std::string* scope = payload.FindString("scope");
  const std::string* pid = payload.FindString("profileId");
  if (!scope || !pid || *pid != profile_id_) return;
  if (*scope == "deleteProfile") {
    StopZap();
    boosts_by_host_.clear();
    boost_order_.clear();
    ApplyAllTabs(true);
    NotifyStateChanged();
  } else if (*scope == "profile") {
    ReloadFromStore();
  }
}

void ZanBoostManager::ReloadFromStore() {
  auto* store = ZanSharedStore::GetInstance();
  if (!store || !ZanSharedStore::IsSafeProfileId(profile_id_)) return;
  const uint64_t seq = ++store_read_seq_;
  store->ReadState(profile_id_,
                   base::BindOnce(&ZanBoostManager::OnStoreRead,
                                  weak_factory_.GetWeakPtr(), seq, profile_id_));
}

void ZanBoostManager::OnStoreRead(uint64_t seq, std::string profile_id, base::DictValue state) {
  if (seq != store_read_seq_ || profile_id != profile_id_) return;
  const base::DictValue* prof = state.FindDict("profile");
  ApplyBoostListFromStore(prof ? prof->FindList("boosts") : nullptr);
  ApplyAllTabs(true);
  NotifyStateChanged();
}

void ZanBoostManager::ApplyBoostListFromStore(const base::ListValue* list) {
  auto previous = std::exchange(boosts_by_host_, {});
  boost_order_.clear();
  if (!list) return;
  for (const base::Value& item : *list) {
    if (const base::DictValue* d = item.GetIfDict()) {
      if (BoostConfig cfg = BoostConfigFromDict(*d); !cfg.host.empty()) {
        auto it = previous.find(cfg.host);
        UpsertLocal(std::move(cfg), it != previous.end() ? &it->second : nullptr);
      }
    }
  }
}

void ZanBoostManager::OnWriteComplete(uint64_t write_seq,
                                      std::string expected_pid,
                                      WriteDoneCallback cb,
                                      bool ok, uint64_t, std::string err,
                                      base::DictValue applied_patch) {
  if (profile_id_ == expected_pid && write_seq == store_read_seq_) {
    if (ok) {
      if (const base::ListValue* list = applied_patch.FindList("boosts")) {
        ApplyBoostListFromStore(list);
        ApplyAllTabs(true);
        NotifyStateChanged();
      }
    } else {
      ReloadFromStore();
    }
  }
  if (cb) std::move(cb).Run(ok, std::move(err));
}

void ZanBoostManager::AttachTabObserver(content::WebContents* wc) {
  if (wc && !tab_observers_.contains(wc))
    tab_observers_[wc] = std::make_unique<TabObserver>(this, wc);
}

void ZanBoostManager::OnTabDestroyed(content::WebContents* wc) {
  if (zap_active_ && zap_target_wc_ == wc) {
    zap_target_wc_ = nullptr;
    StopZap();
  }
  tab_observers_.erase(wc);
}

void ZanBoostManager::ApplyBoostToWebContents(content::WebContents* wc, bool force_clear) {
  if (!wc) return;
  content::RenderFrameHost* rfh = wc->GetPrimaryMainFrame();
  if (!rfh || !rfh->IsRenderFrameLive()) return;
  const std::string host = HostForWebContents(wc);
  if (host.empty()) return;
  std::string css;
  if (auto it = boosts_by_host_.find(host); it != boosts_by_host_.end())
    css = BuildBoostCss(it->second.config);
  if (css.empty() && !force_clear) return;
  rfh->ExecuteJavaScriptInIsolatedWorld(
      base::UTF8ToUTF16(BuildBoostInjectScript(css)), base::NullCallback(),
      ISOLATED_WORLD_ID_CHROME_INTERNAL);
}

void ZanBoostManager::ApplyBoostToMatchingTabs(const std::string& host, bool force_clear) {
  if (!tab_strip_model_ || host.empty()) return;
  for (int i = 0; i < tab_strip_model_->count(); ++i) {
    content::WebContents* wc = tab_strip_model_->GetWebContentsAt(i);
    if (wc && HostForWebContents(wc) == host) ApplyBoostToWebContents(wc, force_clear);
  }
}

void ZanBoostManager::ApplyAllTabs(bool force_clear) {
  if (!tab_strip_model_) return;
  for (int i = 0; i < tab_strip_model_->count(); ++i)
    ApplyBoostToWebContents(tab_strip_model_->GetWebContentsAt(i), force_clear);
}

void ZanBoostManager::UpsertLocal(BoostConfig config,
                                  const BoostEntry* previous) {
  if (config.host.empty())
    return;
  const std::string host = config.host;
  auto it = boosts_by_host_.find(host);
  if (it == boosts_by_host_.end())
    boost_order_.push_back(host);
  else
    previous = &it->second;
  const bool css_changed =
      !previous || previous->config.custom_css != config.custom_css;
  const int lines = css_changed ? CountBoostCssLines(config.custom_css)
                                : previous->css_lines;
  const uint64_t revision =
      css_changed ? ++next_css_revision_ : previous->css_revision;
  boosts_by_host_[host] = {std::move(config), lines, revision};
}

std::string ZanBoostManager::ResolveTargetHost(
    const base::DictValue& params) const {
  if (const base::Value* v = params.Find("host")) {
    if (!v->is_string()) return {};
    if (!v->GetString().empty()) return NormalizeBoostHost(v->GetString());
  }
  return GetActiveBoostHost();
}

void ZanBoostManager::CommitBoostUpdate(const BoostConfig& cfg,
                                        bool update_css,
                                        WriteDoneCallback cb) {
  UpsertLocal(cfg);
  ApplyBoostToMatchingTabs(cfg.host, true);
  NotifyStateChanged();
  base::ListValue upserts;
  upserts.Append(BoostConfigToDict(cfg, update_css));
  PersistPatch(MakeBoostPatch("upsert", std::move(upserts)), std::move(cb));
}

void ZanBoostManager::PersistPatch(base::DictValue patch,
                                   WriteDoneCallback cb) {
  auto* store = ZanSharedStore::GetInstance();
  if (!store || !ZanSharedStore::IsSafeProfileId(profile_id_)) {
    if (cb) std::move(cb).Run(false, "profile_store_unavailable");
    return;
  }
  const uint64_t write_seq = ++store_read_seq_;
  store->WriteProfile(
      profile_id_, std::move(patch), reinterpret_cast<uintptr_t>(this),
      base::BindOnce(&ZanBoostManager::OnWriteComplete,
                     weak_factory_.GetWeakPtr(), write_seq, profile_id_,
                     std::move(cb)));
}

void ZanBoostManager::PollZapQueue() {
  if (!zap_active_ || zap_drain_in_flight_) return;
  if (!tab_strip_model_ || !zap_target_wc_ ||
      tab_strip_model_->GetActiveWebContents() != zap_target_wc_) {
    StopZap();
    return;
  }
  content::RenderFrameHost* rfh = zap_target_wc_->GetPrimaryMainFrame();
  if (!rfh || !rfh->IsRenderFrameLive() ||
      HostForWebContents(zap_target_wc_) != zap_target_host_) {
    StopZap();
    return;
  }
  zap_drain_in_flight_ = true;
  rfh->ExecuteJavaScriptInIsolatedWorld(
      base::UTF8ToUTF16(BuildZapDrainScript()),
      base::BindOnce(&ZanBoostManager::OnZapDrainResult,
                     weak_factory_.GetWeakPtr(), zap_generation_),
      ISOLATED_WORLD_ID_CHROME_INTERNAL);
}

void ZanBoostManager::OnZapDrainResult(uint64_t generation,
                                       base::Value result) {
  zap_drain_in_flight_ = false;
  if (!zap_active_ || generation != zap_generation_) return;
  const base::DictValue* dict = result.GetIfDict();
  if (!dict) return;
  if (const base::ListValue* sels = dict->FindList("selectors");
      sels && !sels->empty()) {
    auto it = boosts_by_host_.find(zap_target_host_);
    const bool was_enabled = (it != boosts_by_host_.end() && it->second.config.enabled);
    BoostConfig cfg = (it != boosts_by_host_.end()) ? it->second.config : BoostConfig{};
    cfg.host = zap_target_host_;
    const size_t before = cfg.zapped_selectors.size();
    bool any_valid = false;
    for (const base::Value& item : *sels) {
      if (const std::string* s = item.GetIfString()) {
        if (!SanitizeBoostSelector(*s).empty()) any_valid = true;
        cfg.zapped_selectors.push_back(*s);
      }
    }
    cfg.enabled = true;
    cfg = SanitizeBoost(cfg);
    if (cfg.zapped_selectors.size() != before || (!was_enabled && any_valid))
      CommitBoostUpdate(cfg, /*update_css=*/false, base::NullCallback());
  }
  if (dict->FindBool("cancelled").value_or(false)) StopZap();
}

}  // namespace zan
