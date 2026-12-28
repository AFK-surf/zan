#include "chrome/browser/ui/zan/zan_live_folders.h"

#include <algorithm>
#include <set>
#include <utility>
#include <vector>

#include "base/files/file_path.h"
#include "base/functional/bind.h"
#include "base/hash/hash.h"
#include "base/i18n/icu_string_conversions.h"
#include "base/json/json_reader.h"
#include "base/strings/escape.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "chrome/browser/ui/browser_window/public/profile_browser_collection.h"
#include "chrome/browser/ui/zan/zan_favicon_fetcher.h"
#include "chrome/browser/ui/zan/zan_member_restore.h"
#include "chrome/browser/ui/zan/zan_pinned_tab_policy.h"
#include "chrome/browser/ui/zan/zan_shared_store.h"
#include "content/public/browser/network_service_instance.h"
#include "content/public/browser/storage_partition.h"
#include "net/base/net_errors.h"
#include "net/base/url_util.h"
#include "net/cookies/site_for_cookies.h"
#include "net/http/http_request_headers.h"
#include "net/http/http_response_headers.h"
#include "net/traffic_annotation/network_traffic_annotation.h"
#include "net/url_request/redirect_info.h"
#include "services/data_decoder/public/cpp/data_decoder.h"
#include "services/data_decoder/public/cpp/safe_xml_parser.h"
#include "services/data_decoder/public/mojom/xml_parser.mojom.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"
#include "services/network/public/cpp/simple_url_loader.h"
#include "services/network/public/mojom/client_security_state.mojom.h"
#include "services/network/public/mojom/fetch_api.mojom.h"
#include "services/network/public/mojom/ip_address_space.mojom.h"
#include "services/network/public/mojom/url_response_head.mojom.h"

namespace zan {

namespace {

constexpr char kLiveFoldersKey[] = "zan_live_folders";
constexpr base::TimeDelta kTimeout = base::Seconds(30);
constexpr size_t kMaxFeedBytes = 5 * 1024 * 1024;
constexpr size_t kMaxTitleBytes = 512;

constexpr net::NetworkTrafficAnnotationTag kTrafficTag =
    net::DefineNetworkTrafficAnnotation("zan_live_folder_fetch", R"(
      semantics {
        sender: "Zan Live Folders"
        description:
          "Fetches the feed (RSS or Atom) a live folder in the sidebar shows."
        trigger:
          "The user makes a live folder from a feed's address or refreshes "
          "one; then every 30 minutes while its Profile has a window open."
        data: "None but the feed's address (credentials omitted)."
        destination: WEBSITE
        internal {
          contacts { owners: "//chrome/browser/ui/zan/BUILD.gn" }
        }
        user_data { type: NONE }
        last_reviewed: "2026-12-25"
      }
      policy {
        cookies_allowed: NO
        setting: "Deleting the live folder stops it."
        policy_exception_justification: "Runs only for a feed the user added."
      })");

constexpr net::NetworkTrafficAnnotationTag kGitHubTrafficTag =
    net::DefineNetworkTrafficAnnotation("zan_live_folder_github_fetch", R"(
      semantics {
        sender: "Zan Live Folders"
        description:
          "Fetches the list of the user's own pull requests from github.com for "
          "a live folder in the sidebar."
        trigger:
          "The user makes a live folder of GitHub pull requests or refreshes "
          "one; then every 30 minutes while its Profile has a window open."
        data: "A search for the user's pull requests, with github.com's cookies."
        destination: WEBSITE
        internal {
          contacts { owners: "//chrome/browser/ui/zan/BUILD.gn" }
        }
        user_data { type: ACCESS_TOKEN }
        last_reviewed: "2026-12-25"
      }
      policy {
        cookies_allowed: YES
        cookies_store: "user"
        setting: "Deleting the live folder stops it."
        policy_exception_justification: "Runs only for a folder the user added."
      })");

// All text under `element`, however deep (an Atom title may hold markup), in
// data_decoder's tree: GetXmlElementText gives an element's first text alone.
void AppendText(const base::Value& element, std::string* out) {
  if (const base::DictValue* node = element.GetIfDict()) {
    if (const std::string* text =
            node->FindString(data_decoder::mojom::XmlParser::kTextKey)) {
      out->append(*text);
    }
  }
  if (const base::ListValue* children =
          data_decoder::GetXmlElementChildren(element)) {
    for (const base::Value& child : *children) {
      AppendText(child, out);
    }
  }
}

std::string ChildText(const base::Value& element, const std::string& tag) {
  std::string text;
  if (const base::Value* child =
          data_decoder::GetXmlElementChildWithTag(element, tag)) {
    AppendText(*child, &text);
  }
  base::TrimWhitespaceASCII(text, base::TRIM_ALL, &text);
  return text;
}

std::string OneLine(std::u16string text) {
  std::erase_if(text, IsBidiControl);
  std::string line;
  base::TruncateUTF8ToByteSize(
      base::UTF16ToUTF8(base::CollapseWhitespace(
          text, /*trim_sequences_with_line_breaks=*/true)),
      kMaxTitleBytes, &line);
  return line;
}

// (a feed's titles often hold HTML's own escapes, and line breaks)
std::string ChildTitle(const base::Value& element) {
  return OneLine(
      base::UnescapeForHTML(base::UTF8ToUTF16(ChildText(element, "title"))));
}

// An Atom entry's page: its first `alternate` link, which one of no `rel` is.
std::string AtomLink(const base::Value& entry) {
  std::vector<const base::Value*> links;
  data_decoder::GetAllXmlElementChildrenWithTag(entry, "link", &links);
  for (const base::Value* link : links) {
    const std::string rel = data_decoder::GetXmlElementAttribute(*link, "rel");
    std::string href = data_decoder::GetXmlElementAttribute(*link, "href");
    if (IsAtomPageLink(rel, href)) {
      return href;
    }
  }
  return std::string();
}

// (of no valid address: `folder` is not a live one)
LiveSource LiveFolderSource(const base::DictValue& folder) {
  const base::DictValue* live = folder.FindDict("live");
  const std::string* type = live ? live->FindString("type") : nullptr;
  const std::string* url = live ? live->FindString("url") : nullptr;
  if (type && *type == "github") {
    return LivePullRequests();
  }
  return {GURL(type && *type == "rss" && url ? *url : std::string())};
}

std::set<std::string> DismissedIds(const base::DictValue& folder) {
  std::set<std::string> dismissed;
  if (const base::ListValue* ids = folder.FindList("liveDismissed")) {
    for (const base::Value& id : *ids) {
      if (const std::string* text = id.GetIfString()) {
        dismissed.insert(*text);
      }
    }
  }
  return dismissed;
}

base::ListValue ToItems(const LiveEntries& found) {
  base::ListValue items;
  for (const LiveEntry& entry : found.entries()) {
    base::DictValue item;
    item.Set("id", entry.id);
    item.Set("title", entry.title);
    item.Set("url", entry.url);
    items.Append(std::move(item));
  }
  return items;
}

bool IsGitHub(const GURL& url) {
  return url.is_valid() &&
         IsGitHubSite(url.scheme(), url.host(), url.EffectiveIntPort());
}

bool IsAllowedLiveTarget(const LiveSource& source, const GURL& target) {
  if (!target.is_valid() || target.host().empty()) {
    return false;
  }
  const bool extra_restricted =
      net::IsLocalhost(target) ||
      net::IsHostnameNonUnique(target.HostNoBracketsPiece());
  const bool origin_valid =
      source.url.is_valid() && source.url.SchemeIsHTTPOrHTTPS();
  if (!IsAllowedLiveSourceTarget(
          source.github, target.scheme(), target.host(),
          target.EffectiveIntPort(),
          origin_valid ? source.url.scheme() : std::string_view(),
          origin_valid ? source.url.host() : std::string_view(),
          origin_valid ? source.url.EffectiveIntPort() : -1,
          extra_restricted)) {
    return false;
  }
  if (!source.github) {
    return ZanFaviconFetcher::IsAllowedRemoteTarget(target, source.url);
  }
  return true;
}

// A feed as UTF-8, which its reader takes alone: one in another encoding (GBK,
// Shift_JIS) out of what it says it is in, else what its answer does
// (`charset`). Nothing where neither is so.
std::optional<std::string> Utf8Feed(std::string body,
                                    const std::string& charset) {
  if (base::IsStringUTF8AllowingNoncharacters(body)) {
    return body;
  }
  const XmlDeclaration said = ReadXmlDeclaration(body);
  // (without that line, which would not be so of it any more)
  const std::string_view text = std::string_view(body).substr(said.length);
  for (const std::string& name : {said.encoding, charset}) {
    std::u16string read;
    if (!name.empty() &&
        base::CodepageToUTF16(text, name.c_str(),
                              base::OnStringConversionError::SUBSTITUTE,
                              &read)) {
      return base::UTF16ToUTF8(read);
    }
  }
  return std::nullopt;
}

base::DictValue LiveState(base::Time now, bool failed) {
  base::DictValue state;
  state.Set("fetchedAt", now.InMillisecondsFSinceUnixEpoch());
  state.Set("failed", failed);
  return state;
}

}  // namespace

std::optional<LiveFeed> ReadLiveFeed(const base::Value& document,
                                     const GURL& feed_url,
                                     const GURL& origin_url) {
  std::string root;
  if (!data_decoder::GetXmlElementTagName(document, &root)) {
    return std::nullopt;
  }
  const LiveFeedKind kind = LiveFeedKindOf(root);
  const bool atom = kind == LiveFeedKind::kAtom;
  const base::Value* channel =
      atom ? &document
           : data_decoder::GetXmlElementChildWithTag(document, "channel");
  if (kind == LiveFeedKind::kNone || !channel) {
    return std::nullopt;
  }
  const GURL& allowed_origin = origin_url.is_valid() ? origin_url : feed_url;
  LiveFeed feed;
  feed.title = ChildTitle(*channel);
  std::vector<const base::Value*> entries;
  // (RSS 1.0 has its entries beside the channel)
  data_decoder::GetAllXmlElementChildrenWithTag(
      kind == LiveFeedKind::kRss1 ? document : *channel, atom ? "entry" : "item",
      &entries);
  LiveEntries found;
  for (const base::Value* entry : entries) {
    if (found.full()) {
      break;
    }
    const std::string link = atom ? AtomLink(*entry) : ChildText(*entry, "link");
    // (nothing resolved is the feed's own address, which is no entry's)
    const GURL url = link.empty() ? GURL() : feed_url.Resolve(link);
    if (!url.is_valid() || NormalizePinnedTabUrl(url.spec()).empty() ||
        !IsAllowedLiveTarget(LiveSource{allowed_origin, /*github=*/false},
                             url)) {
      continue;
    }
    const std::string guid = ChildText(*entry, atom ? "id" : "guid");
    // (short, and the same for an entry each time it is read)
    found.Add({base::NumberToString(
                   base::PersistentHash(guid.empty() ? url.spec() : guid)),
               ChildTitle(*entry), url.spec()});
  }
  feed.items = ToItems(found);
  return feed;
}

std::optional<LiveFeed> ReadLivePullRequests(const std::string& body) {
  std::optional<base::DictValue> page =
      base::JSONReader::ReadDict(body, base::JSON_PARSE_RFC);
  const base::ListValue* results =
      page ? page->FindListByDottedPath(
                 "payload.pullsDashboardSurfaceContentRoute.results")
           : nullptr;
  if (!results) {
    return std::nullopt;
  }
  LiveFeed feed;
  feed.title = "Pull Requests";
  const GURL site = LivePullRequests().url;
  LiveEntries found;
  for (const base::Value& result : *results) {
    if (found.full()) {
      break;
    }
    const base::DictValue* pull = result.GetIfDict();
    const std::string* title = pull ? pull->FindString("title") : nullptr;
    const std::string* repo =
        pull ? pull->FindString("repoNameWithOwner") : nullptr;
    const std::string* link = pull ? pull->FindString("permalink") : nullptr;
    const std::optional<int> number =
        pull ? pull->FindInt("number") : std::nullopt;
    const GURL url = link && !link->empty() ? site.Resolve(*link) : GURL();
    if (!title || !repo || !number || !IsGitHub(url)) {
      continue;
    }
    found.Add(LivePullEntry(*repo, *number, OneLine(base::UTF8ToUTF16(*title)),
                            url.spec()));
  }
  feed.items = ToItems(found);
  return feed;
}

LiveSource LivePullRequests() {
  return {GURL("https://github.com/pulls?q=is%3Apr+is%3Aopen+archived%3Afalse+"
               "sort%3Aupdated-desc+(author%3A%40me+OR+assignee%3A%40me+OR+"
               "user-review-requested%3A%40me)"),
          /*github=*/true};
}

GURL LiveFeedUrl(const std::string& typed) {
  std::string text;
  base::TrimWhitespaceASCII(typed, base::TRIM_ALL, &text);
  const GURL url(LiveFeedAddress(text));
  return url.is_valid() && !NormalizePinnedTabUrl(url.spec()).empty() ? url
                                                                      : GURL();
}

base::DictValue MakeLiveFolder(const std::string& id,
                               const std::string& space_id,
                               const LiveSource& source,
                               LiveFeed feed,
                               base::Time now) {
  base::DictValue live;
  if (source.github) {
    live.Set("type", "github");
  } else {
    live.Set("type", "rss");
    live.Set("url", source.url.spec());
  }
  base::DictValue folder;
  folder.Set("id", id);
  folder.Set("name", feed.title.empty() ? std::string(source.url.host())
                                        : std::move(feed.title));
  if (!space_id.empty()) {
    folder.Set("spaceId", space_id);
  }
  folder.Set("collapsed", false);
  folder.Set("live", std::move(live));
  folder.Set("liveState", LiveState(now, /*failed=*/false));
  folder.Set("items", std::move(feed.items));
  return folder;
}

base::ListValue DismissedLiveItems(const base::DictValue& folder,
                                   const std::string& item_id) {
  std::vector<std::string> ids;
  if (const base::ListValue* items = folder.FindList("items")) {
    for (const base::Value& item : *items) {
      const base::DictValue* entry = item.GetIfDict();
      if (const std::string* id = entry ? entry->FindString("id") : nullptr) {
        ids.push_back(*id);
      }
    }
  }
  base::ListValue kept;
  for (const std::string& id :
       KeptDismissals(ids, DismissedIds(folder), item_id)) {
    kept.Append(id);
  }
  return kept;
}

base::ListValue ShownLiveItems(const base::DictValue& folder) {
  base::ListValue shown;
  const base::ListValue* items = folder.FindList("items");
  if (!items) {
    return shown;
  }
  const std::set<std::string> dismissed = DismissedIds(folder);
  for (const base::Value& item : *items) {
    const base::DictValue* entry = item.GetIfDict();
    const std::string* id = entry ? entry->FindString("id") : nullptr;
    if (!id || !dismissed.contains(*id)) {
      shown.Append(item.Clone());
    }
  }
  return shown;
}

struct ZanLiveFolders::Request {
  LiveSource source;
  GURL final_url;
  FeedCallback callback;
  std::unique_ptr<network::SimpleURLLoader> loader;
};

// static
ZanLiveFolders* ZanLiveFolders::Get(Profile* profile) {
  if (!profile || !profile->IsRegularProfile() || profile->ShutdownStarted()) {
    return nullptr;
  }
  auto* service =
      static_cast<ZanLiveFolders*>(profile->GetUserData(kLiveFoldersKey));
  if (!service) {
    auto made = std::make_unique<ZanLiveFolders>(profile);
    service = made.get();
    profile->SetUserData(kLiveFoldersKey, std::move(made));
  }
  return service;
}

ZanLiveFolders::ZanLiveFolders(Profile* profile)
    : profile_(profile),
      profile_id_(profile->GetPath().BaseName().AsUTF8Unsafe()) {
  observation_.Observe(profile);
  network::NetworkConnectionTracker* network =
      content::GetNetworkConnectionTracker();
  network_observation_.Observe(network);
  auto type = net::NetworkChangeNotifier::CONNECTION_UNKNOWN;
  if (network->GetConnectionType(
          &type, base::BindOnce(&ZanLiveFolders::OnConnectionChanged,
                                weak_factory_.GetWeakPtr()))) {
    offline_ = type == net::NetworkChangeNotifier::CONNECTION_NONE;
  }
}

ZanLiveFolders::~ZanLiveFolders() = default;

void ZanLiveFolders::OnProfileWillBeDestroyed(Profile* /*profile*/) {
  timer_.Stop();
  weak_factory_.InvalidateWeakPtrs();
  requests_.clear();
  folders_.clear();
  observation_.Reset();
  network_observation_.Reset();
  profile_ = nullptr;
}

void ZanLiveFolders::OnConnectionChanged(
    net::NetworkChangeNotifier::ConnectionType type) {
  offline_ = type == net::NetworkChangeNotifier::CONNECTION_NONE;
  if (!offline_) {
    for (auto& [id, folder] : folders_) {
      LiveRunOnline(folder.run);
    }
  }
  FetchDue();
}

void ZanLiveFolders::Sync(const base::ListValue& folders) {
  std::map<std::string, Folder> next;
  for (const base::Value& item : folders) {
    const base::DictValue* folder = item.GetIfDict();
    const std::string* id = folder ? folder->FindString("id") : nullptr;
    const LiveSource source =
        folder ? LiveFolderSource(*folder) : LiveSource();
    if (!id || id->empty() || !source.url.is_valid()) {
      continue;
    }
    Folder& entry = next[*id];
    entry.source = source;
    const base::DictValue* state = folder->FindDict("liveState");
    const auto was = folders_.find(*id);
    entry.run = CarriedLiveRun(
        base::Time::FromMillisecondsSinceUnixEpoch(
            state ? state->FindDouble("fetchedAt").value_or(0) : 0)
            .InMillisecondsSinceUnixEpoch(),
        was != folders_.end() && was->second.source == source
            ? std::optional<LiveFolderRun>(was->second.run)
            : std::nullopt);
    entry.failed = state && state->FindBool("failed").value_or(false);
    if (const base::ListValue* items = folder->FindList("items")) {
      entry.items = items->Clone();
    }
  }
  folders_ = std::move(next);
  FetchDue();
}

void ZanLiveFolders::FetchDue() {
  // (a window opened reads the folders, and comes here again)
  if (!profile_ ||
      !HasOpenNormalBrowser(
                       ProfileBrowserCollection::GetForProfile(profile_))) {
    timer_.Stop();
    return;
  }
  const int64_t now = base::Time::Now().InMillisecondsSinceUnixEpoch();
  std::vector<std::string> due;
  size_t running = 0;
  std::optional<int64_t> next;
  for (const auto& [id, folder] : folders_) {
    const std::optional<int64_t> at = NextLiveFetch(folder.run, now);
    if (!at) {
      ++running;
      continue;
    }
    if (*at <= now) {
      due.push_back(id);
    } else {
      next = next ? (std::min)(*next, *at) : *at;
    }
  }
  if (next) {
    timer_.Start(FROM_HERE,
                 base::Time::FromMillisecondsSinceUnixEpoch(*next),
                 base::BindOnce(&ZanLiveFolders::FetchDue,
                                weak_factory_.GetWeakPtr()));
  } else {
    timer_.Stop();
  }
  due.resize(LiveFetchesToStart(due.size(), running));
  for (const std::string& id : due) {
    FetchFolder(id, offline_);
  }
}

bool ZanLiveFolders::Refresh(const std::string& folder_id) {
  auto it = folders_.find(folder_id);
  if (it == folders_.end()) {
    return false;
  }
  if (!it->second.run.fetching) {
    FetchFolder(folder_id, /*offline=*/false);
  }
  return true;
}

void ZanLiveFolders::FetchFolder(const std::string& folder_id, bool offline) {
  Folder& folder = folders_[folder_id];
  BeginLiveRun(folder.run, base::Time::Now().InMillisecondsSinceUnixEpoch(),
               offline);
  const LiveSource source = folder.source;
  Fetch(source, base::BindOnce(&ZanLiveFolders::OnFetched,
                               weak_factory_.GetWeakPtr(), folder_id, source));
}

void ZanLiveFolders::OnFetched(const std::string& folder_id,
                               const LiveSource& source,
                               std::optional<LiveFeed> feed) {
  auto it = folders_.find(folder_id);
  if (it == folders_.end() || it->second.source != source) {
    return;  // Deleted, or another feed's, meanwhile.
  }
  Folder& folder = it->second;
  if (!EndLiveRun(folder.run, !feed, offline_) ||
      !LiveFetchChanges(!feed, folder.failed,
                        feed && feed->items == folder.items)) {
    FetchDue();
    return;
  }
  // Only a folder still saved is written to, and only these of its fields. A
  // feed that cannot be read leaves what the folder has.
  base::DictValue fields;
  fields.Set("id", folder_id);
  fields.Set("liveState", LiveState(base::Time::Now(), !feed.has_value()));
  if (feed) {
    fields.Set("items", std::move(feed->items));
  }
  base::ListValue patches;
  patches.Append(std::move(fields));
  base::DictValue op;
  op.Set("patch", std::move(patches));
  base::DictValue ops;
  ops.Set("folders", std::move(op));
  base::DictValue patch;
  patch.Set("__ops", std::move(ops));
  // (no window may have told of one deleted, or gone to another Profile with its
  // Space: not there to write to, it is not fetched again)
  ZanSharedStore::GetInstance()->WriteProfile(
      profile_id_, std::move(patch), /*origin_id=*/0,
      base::BindOnce(
          [](base::WeakPtr<ZanLiveFolders> self, std::string id, bool /*ok*/,
             uint64_t /*version*/, std::string error,
             base::DictValue /*applied*/) {
            if (self && error == "folder_not_found") {
              self->folders_.erase(id);
            }
          },
          weak_factory_.GetWeakPtr(), folder_id));
  FetchDue();
}

void ZanLiveFolders::Fetch(const LiveSource& source, FeedCallback callback) {
  auto* partition =
      profile_ ? profile_->GetDefaultStoragePartition() : nullptr;
  auto factory =
      partition ? partition->GetURLLoaderFactoryForBrowserProcess() : nullptr;
  if (!factory || !IsAllowedLiveTarget(source, source.url)) {
    // (later, as an answer comes: FetchDue is among the folders that are due)
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(std::move(callback), std::nullopt));
    return;
  }
  auto request = std::make_unique<network::ResourceRequest>();
  request->url = source.url;
  request->redirect_mode = network::mojom::RedirectMode::kFollow;
  const bool source_extra_restricted =
      net::IsLocalhost(source.url) ||
      net::IsHostnameNonUnique(source.url.HostNoBracketsPiece());
  if (ShouldBlockLocalNetworkForLiveSource(source.github, source.url.host(),
                                           source_extra_restricted)) {
    auto client_security_state = network::mojom::ClientSecurityState::New();
    client_security_state->ip_address_space =
        network::mojom::IPAddressSpace::kPublic;
    client_security_state->local_network_access_request_policy =
        network::mojom::LocalNetworkAccessRequestPolicy::kBlock;
    request->trusted_params = network::ResourceRequest::TrustedParams();
    request->trusted_params->client_security_state =
        std::move(client_security_state);
  }
  if (source.github) {
    // As the one signed in there in this Profile, as if they opened the page.
    request->site_for_cookies = net::SiteForCookies::FromUrl(source.url);
    request->headers.SetHeader(net::HttpRequestHeaders::kAccept,
                               "application/json");
  } else {
    request->credentials_mode = network::mojom::CredentialsMode::kOmit;
  }
  const uint64_t fetch_id = ++last_fetch_id_;
  auto& entry = requests_[fetch_id];
  entry = std::make_unique<Request>();
  entry->source = source;
  entry->callback = std::move(callback);
  // (an answer that is an error has no body: nothing is read from it)
  entry->loader =
      source.github
          ? network::SimpleURLLoader::Create(std::move(request),
                                             kGitHubTrafficTag)
          : network::SimpleURLLoader::Create(std::move(request), kTrafficTag);
  entry->loader->SetTimeoutDuration(kTimeout);
  entry->loader->SetOnRedirectCallback(base::BindRepeating(
      &ZanLiveFolders::OnRedirect, weak_factory_.GetWeakPtr(), fetch_id));
  entry->loader->DownloadToString(
      factory.get(),
      base::BindOnce(&ZanLiveFolders::OnBody, weak_factory_.GetWeakPtr(),
                     fetch_id),
      kMaxFeedBytes);
}

void ZanLiveFolders::OnRedirect(
    uint64_t fetch_id,
    const GURL& /*url_before_redirect*/,
    const net::RedirectInfo& redirect_info,
    const network::mojom::URLResponseHead& /*response_head*/,
    std::vector<std::string>* /*removed_headers*/) {
  auto it = requests_.find(fetch_id);
  if (it == requests_.end()) {
    return;
  }
  if (IsAllowedLiveTarget(it->second->source, redirect_info.new_url)) {
    return;
  }
  std::unique_ptr<Request> request = std::move(it->second);
  requests_.erase(it);
  request->loader.reset();
  std::move(request->callback).Run(std::nullopt);
}

void ZanLiveFolders::OnBody(uint64_t fetch_id,
                            std::optional<std::string> body) {
  auto it = requests_.find(fetch_id);
  if (it == requests_.end()) {
    return;
  }
  if (it->second->source.github) {
    std::unique_ptr<Request> request = std::move(it->second);
    requests_.erase(it);
    // (led elsewhere, whatever answered is not GitHub)
    std::move(request->callback)
        .Run(body && IsGitHub(request->loader->GetFinalURL())
                 ? ReadLivePullRequests(*body)
                 : std::nullopt);
    return;
  }
  // (links in it are relative to where it was found in the end, while SSRF
  // same-origin checks stay anchored to the user-supplied `source.url`)
  if (const GURL& found = it->second->loader->GetFinalURL();
      found.is_valid()) {
    if (!IsAllowedLiveTarget(it->second->source, found)) {
      it->second->loader.reset();
      OnParsed(fetch_id, std::nullopt);
      return;
    }
    it->second->final_url = found;
  }
  std::string charset;
  if (const network::mojom::URLResponseHead* head =
          it->second->loader->ResponseInfo();
      head && head->headers) {
    head->headers->GetCharset(&charset);
  }
  it->second->loader.reset();
  if (body) {
    body = Utf8Feed(std::move(*body), charset);
  }
  if (!body) {
    OnParsed(fetch_id, std::nullopt);
    return;
  }
  // Read in a process of its own: it is whatever the site sends.
  data_decoder::DataDecoder::ParseXmlIsolated(
      *body, data_decoder::mojom::XmlParser::WhitespaceBehavior::kIgnore,
      base::BindOnce(
          [](base::WeakPtr<ZanLiveFolders> self, uint64_t fetch_id,
             data_decoder::DataDecoder::ValueOrError result) {
            if (self) {
              self->OnParsed(fetch_id,
                             result.has_value()
                                 ? std::optional<base::Value>(
                                       std::move(result.value()))
                                 : std::nullopt);
            }
          },
          weak_factory_.GetWeakPtr(), fetch_id));
}

void ZanLiveFolders::OnParsed(uint64_t fetch_id,
                              std::optional<base::Value> document) {
  auto it = requests_.find(fetch_id);
  if (it == requests_.end()) {
    return;
  }
  std::unique_ptr<Request> request = std::move(it->second);
  requests_.erase(it);
  const GURL& base_url =
      request->final_url.is_valid() ? request->final_url : request->source.url;
  std::move(request->callback)
      .Run(document ? ReadLiveFeed(*document, base_url, request->source.url)
                    : std::nullopt);
}

}  // namespace zan
