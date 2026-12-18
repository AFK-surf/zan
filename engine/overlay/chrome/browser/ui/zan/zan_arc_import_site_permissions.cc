#include "chrome/browser/ui/zan/zan_arc_import_site_permissions.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/files/file.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "chrome/browser/content_settings/host_content_settings_map_factory.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/zan/zan_arc_import.h"
#include "chrome/browser/ui/zan/zan_arc_import_extra.h"
#include "chrome/browser/ui/zan/zan_arc_import_site_permissions_policy.h"
#include "components/content_settings/core/browser/host_content_settings_map.h"
#include "components/content_settings/core/common/content_settings.h"
#include "components/content_settings/core/common/content_settings_pattern.h"
#include "components/content_settings/core/common/content_settings_types.h"
#include "url/gurl.h"

namespace zan {

namespace {

// Same profile selection rule as Cookies, localStorage, and IndexedDB: Arc without explicit profile reads "Default".
std::string SitePermissionsProfileDir(const arc::BrowserSource& source, const std::string& profile_dir) {
  if (!profile_dir.empty()) return profile_dir;
  if (source.has_arc_proprietary || !source.allow_root_profile) return "Default";
  return "";
}

bool HasSymlinkInChain(const base::FilePath& pref_file) {
  for (const base::FilePath& p : {pref_file, pref_file.DirName(), pref_file.DirName().DirName()}) {
    if (!p.empty() && base::IsLink(p)) return true;
  }
  return false;
}

int64_t NowWindowsUs() {
  return base::Time::Now().ToDeltaSinceWindowsEpoch().InMicroseconds();
}

ContentSettingsType ToChromiumContentSettingsType(arc::SitePermissionType type) {
  switch (type) {
    case arc::SitePermissionType::kNotifications:
      return ContentSettingsType::NOTIFICATIONS;
    case arc::SitePermissionType::kGeolocation:
      return ContentSettingsType::GEOLOCATION;
    case arc::SitePermissionType::kMediaStreamCamera:
      return ContentSettingsType::MEDIASTREAM_CAMERA;
    case arc::SitePermissionType::kMediaStreamMic:
      return ContentSettingsType::MEDIASTREAM_MIC;
    case arc::SitePermissionType::kPopups:
      return ContentSettingsType::POPUPS;
    case arc::SitePermissionType::kSound:
      return ContentSettingsType::SOUND;
    case arc::SitePermissionType::kClipboard:
      return ContentSettingsType::CLIPBOARD_READ_WRITE;
    case arc::SitePermissionType::kAutomaticDownloads:
      return ContentSettingsType::AUTOMATIC_DOWNLOADS;
    case arc::SitePermissionType::kJavascript:
      return ContentSettingsType::JAVASCRIPT;
    case arc::SitePermissionType::kImages:
      return ContentSettingsType::IMAGES;
    case arc::SitePermissionType::kCookies:
      return ContentSettingsType::COOKIES;
  }
}

ContentSetting ToChromiumContentSetting(arc::SitePermissionDecision decision) {
  return decision == arc::SitePermissionDecision::kAllow ? CONTENT_SETTING_ALLOW : CONTENT_SETTING_BLOCK;
}

arc::SitePermissionsStatus ReadPreferencesJson(const base::FilePath& pref_file, std::optional<arc::Json>& out) {
  out.reset();
  if (HasSymlinkInChain(pref_file)) return arc::SitePermissionsStatus::kReadFailed;
  base::File probe(pref_file, base::File::FLAG_OPEN | base::File::FLAG_READ);
  if (!probe.IsValid()) {
    const base::File::Error err = probe.error_details();
    if (err == base::File::FILE_ERROR_NOT_FOUND) return arc::SitePermissionsStatus::kMissing;
    if (err == base::File::FILE_ERROR_ACCESS_DENIED) return arc::SitePermissionsStatus::kPermissionDenied;
    return arc::SitePermissionsStatus::kReadFailed;
  }
  base::File::Info info;
  if (!probe.GetInfo(&info) || info.is_directory || info.size < 0 ||
      static_cast<size_t>(info.size) > arc::kMaxSourceBytes) {
    return arc::SitePermissionsStatus::kReadFailed;
  }
  probe.Close();
  out = ReadArcJson(pref_file);
  if (!out) return arc::SitePermissionsStatus::kReadFailed;
  return arc::SitePermissionsStatus::kOk;
}

}  // namespace

SitePermissionsScanSummary CountArcSitePermissions(const arc::BrowserSource& source,
                                                   const base::FilePath& user_data,
                                                   const std::string& profile_dir) {
  const base::FilePath profile_path = SourceProfilePath(user_data, SitePermissionsProfileDir(source, profile_dir));
  const base::FilePath pref_file = profile_path.Append(FILE_PATH_LITERAL("Preferences"));
  std::optional<arc::Json> parsed;
  const arc::SitePermissionsStatus status = ReadPreferencesJson(pref_file, parsed);
  int count = 0;
  if (status == arc::SitePermissionsStatus::kOk && parsed) {
    arc::SitePermissionsTally tally;
    count = static_cast<int>(arc::ParseSitePermissions(*parsed, NowWindowsUs(), tally).size());
  }
  const arc::SitePermissionsScanDecision decision = arc::SummarizeSitePermissionsScan(count, status);
  return {decision.count, decision.error};
}

std::unique_ptr<ZanArcImport::SitePermissionsReadData> ReadArcSitePermissions(const arc::BrowserSource* source,
                                                                              const base::FilePath& root,
                                                                              const std::string& profile_dir) {
  auto out = std::make_unique<ZanArcImport::SitePermissionsReadData>();
  if (!source) {
    out->status = arc::SitePermissionsStatus::kReadFailed;
    return out;
  }
  const base::FilePath user_data = SourceUserDataDir(*source, root);
  const base::FilePath profile_path = SourceProfilePath(user_data, SitePermissionsProfileDir(*source, profile_dir));
  const base::FilePath pref_file = profile_path.Append(FILE_PATH_LITERAL("Preferences"));
  std::optional<arc::Json> parsed;
  out->status = ReadPreferencesJson(pref_file, parsed);
  if (out->status == arc::SitePermissionsStatus::kOk && parsed) {
    out->entries = arc::ParseSitePermissions(*parsed, NowWindowsUs(), out->tally);
  }
  return out;
}

void ZanArcImport::SitePermissions() {
  if (!site_permissions_) return Addresses();
  if (!core_error_.empty()) return SitePermissionsDone("error", 0, core_error_);
  Profile* profile = run_profile_.get();
  if (!profile || profile->ShutdownStarted() || profile->IsOffTheRecord()) {
    return SitePermissionsDone("error", 0, "profile_not_ready");
  }
  SetProgress("sitePermissions", "running");
  if (!base::ThreadPool::PostTaskAndReplyWithResult(
          FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE, base::TaskShutdownBehavior::SKIP_ON_SHUTDOWN},
          base::BindOnce(&ReadArcSitePermissions, run_source_.get(), run_root_, run_profile_dir_),
          base::BindOnce(&ZanArcImport::SitePermissionsRead, weak_factory_.GetWeakPtr()))) {
    site_permissions_result_.Set("sitePermissionsError", "site_permissions_unavailable");
    SitePermissionsDone("error", 0, "site_permissions_unavailable");
  }
}

void ZanArcImport::SitePermissionsRead(std::unique_ptr<SitePermissionsReadData> data) {
  Profile* profile = run_profile_.get();
  if (!profile || profile->ShutdownStarted() || profile->IsOffTheRecord()) {
    return SitePermissionsDone("error", 0, "profile_not_ready");
  }
  if (!data) {
    site_permissions_result_.Set("sitePermissionsError", "site_permissions_read_failed");
    return SitePermissionsDone("error", 0, "site_permissions_read_failed");
  }
  HostContentSettingsMap* map = HostContentSettingsMapFactory::GetForProfile(profile);
  if (!map) {
    site_permissions_result_.Set("sitePermissionsError", "site_permissions_unavailable");
    return SitePermissionsDone("error", 0, "site_permissions_unavailable");
  }
  if (data->status == arc::SitePermissionsStatus::kOk) {
    const ContentSettingsPattern wildcard = ContentSettingsPattern::Wildcard();
    for (const arc::SitePermissionEntry& entry : data->entries) {
      const GURL url(entry.origin);
      if (!url.is_valid()) {
        ++data->tally.skipped_pattern;
        continue;
      }
      const ContentSettingsPattern primary = ContentSettingsPattern::FromURLNoWildcard(url);
      if (!primary.IsValid()) {
        ++data->tally.skipped_pattern;
        continue;
      }
      const ContentSettingsType type = ToChromiumContentSettingsType(entry.type);
      content_settings::SettingInfo info;
      map->GetContentSetting(url, url, type, &info);
      const bool has_existing =
          info.source != content_settings::SettingSource::kNone &&
          (info.primary_pattern != wildcard || info.secondary_pattern != wildcard);
      if (has_existing) {
        ++data->tally.existing;
        continue;
      }
      map->SetContentSettingCustomScope(primary, wildcard, type, ToChromiumContentSetting(entry.decision));
      ++data->tally.imported;
    }
  }
  site_permissions_result_.Set("sitePermissions", data->tally.imported);
  site_permissions_result_.Set("sitePermissionsExisting", data->tally.existing);
  site_permissions_result_.Set("sitePermissionsSkipped", data->tally.Skipped());
  const arc::SitePermissionsResult res = arc::SummarizeSitePermissions(data->status, data->tally);
  if (!res.error.empty()) site_permissions_result_.Set("sitePermissionsError", res.error);
  SitePermissionsDone(res.status, data->tally.imported, res.error);
}

void ZanArcImport::SitePermissionsDone(std::string status, int count, std::string error) {
  SetProgress("sitePermissions", status.c_str(), count, error);
  Addresses();
}

}  // namespace zan
