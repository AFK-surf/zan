#include "chrome/browser/ui/zan/zan_shell_data_source.h"

#include <string>
#include <string_view>

#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/memory/ref_counted_memory.h"
#include "base/strings/string_util.h"
#include "base/task/thread_pool.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "services/network/public/mojom/content_security_policy.mojom.h"
#include "url/gurl.h"

namespace zan {

namespace {

constexpr char kHostApiJs[] = R"JS(
(() => {
  if (window.zan) return;
  let nextId = 1;
  const pending = new Map();
  const listeners = new Map();

  window.__zanResolve = (id, ok, payload) => {
    const entry = pending.get(id);
    if (!entry) return;
    pending.delete(id);
    if (ok) entry.resolve(payload);
    else entry.reject(new Error(typeof payload === 'string' ? payload : JSON.stringify(payload)));
  };

  window.__zanEmit = (type, payload) => {
    if (type === 'atcSpaceRouted' && payload && typeof payload.spaceId === 'string' && payload.spaceId) {
      try {
        if (typeof payload.tabId === 'number' && payload.tabId > 0) {
          const raw = sessionStorage.getItem('zan.shell.tabSpaces.v1');
          const map = raw ? JSON.parse(raw) : {};
          if (map && typeof map === 'object') {
            map[String(payload.tabId)] = payload.spaceId;
            sessionStorage.setItem('zan.shell.tabSpaces.v1', JSON.stringify(map));
          }
        }
        if (payload.activateSpace !== false) {
          sessionStorage.setItem('zan.shell.activeSpace.v1', payload.spaceId);
          if (typeof BroadcastChannel === 'function') {
            const ch = new BroadcastChannel('zan-shell-cmd');
            ch.postMessage({
              id: 'atc-' + Date.now() + '-' + (nextId++),
              type: 'selectSpace',
              spaceId: payload.spaceId,
              targetWindowId: payload.windowId || undefined,
            });
            ch.close();
          }
        }
      } catch (err) {
        console.error(err);
      }
    }
    const set = listeners.get(type);
    if (set) {
      for (const fn of set) {
        try { fn(payload); } catch (err) { console.error(err); }
      }
    }
    const anySet = listeners.get('*');
    if (anySet) {
      for (const fn of anySet) {
        try { fn({ type, payload }); } catch (err) { console.error(err); }
      }
    }
  };

  function invoke(method, params = {}) {
    const id = nextId++;
    return new Promise((resolve, reject) => {
      pending.set(id, { resolve, reject });
      chrome.send('zan.invoke', [id, method, params]);
    });
  }

  function on(type, fn) {
    let set = listeners.get(type);
    if (!set) {
      set = new Set();
      listeners.set(type, set);
    }
    set.add(fn);
    return () => set.delete(fn);
  }

  window.zan = Object.freeze({
    protocol: 1,
    connect: () => invoke('connect', { shellProtocol: 1 }),
    getSnapshot: () => invoke('getSnapshot'),
    invoke,
    on,
    activateTab: (id) => invoke('activateTab', { id }),
    createTab: (url = '') => invoke('createTab', { url }),
    closeTab: (id) => invoke('closeTab', { id }),
    moveTab: (id, toIndex) => invoke('moveTab', { id, toIndex }),
    setTabPinned: (id, pinned) => invoke('setTabPinned', { id, pinned }),
    toggleSplit: (id) => invoke('toggleSplit', { id }),
    navigate: (url, id) => invoke('navigate', id === undefined ? { url } : { url, id }),
    executeCommand: (command) => invoke('executeCommand', { command }),
    setSidebarCollapsed: (collapsed) => invoke('setSidebarCollapsed', { collapsed }),
    setSidebarWidth: (width) => invoke('setSidebarWidth', { width }),
    setSidebarExpandOnHover: (enabled) => invoke('setSidebarExpandOnHover', { enabled }),
    swapSplitPanes: (id) => invoke('swapSplitPanes', id === undefined ? {} : { id }),
    setSplitRatio: (ratio, id) => invoke('setSplitRatio', id === undefined ? { ratio } : { ratio, id }),
    setDisabledGlobalShortcuts: (actions) => invoke('setDisabledGlobalShortcuts', { actions }),
    reloadShell: () => invoke('reloadShell'),
    openOverlay: (req) => invoke('openOverlay', req || {}),
    closeOverlay: () => invoke('closeOverlay'),
    openPeek: (url) => invoke('openPeek', { url }),
    closePeek: () => invoke('closePeek'),
    promotePeekToTab: () => invoke('promotePeekToTab'),
    openPeekInSplit: () => invoke('openPeekInSplit'),
    listProfiles: () => invoke('listProfiles'),
    createProfile: (name) => invoke('createProfile', { name }),
    renameProfile: (id, name) => invoke('renameProfile', { id, name }),
    switchProfile: (id) => invoke('switchProfile', { id }),
    readSharedState: (profileId = '') => invoke('readSharedState', profileId ? { profileId } : {}),
    writeGlobalState: (data) => invoke('writeGlobalState', { data }),
    writeProfileState: (profileId, data) => invoke('writeProfileState', { profileId, data }),
    deleteProfileState: (profileId) => invoke('deleteProfileState', { profileId }),
    showProfileInWindow: (id, url = '') => invoke('showProfileInWindow', { id, url }),
    closeProfileMember: (id) => invoke('closeProfileMember', { id }),
    windowGroupState: () => invoke('windowGroupState'),
    listExtensions: () => invoke('listExtensions'),
    triggerExtensionAction: (id) => invoke('triggerExtensionAction', { id }),
    setExtensionPinned: (id, pinned) => invoke('setExtensionPinned', { id, pinned }),
    openExtensionsPage: () => invoke('openExtensionsPage'),
    setTabMuted: (id, muted) => invoke('setTabMuted', { id, muted }),
    setTabZoom: (id, percent) => invoke('setTabZoom', { id, percent }),
    duplicateTab: (id) => invoke('duplicateTab', id === undefined ? {} : { id }),
    discardTab: (id) => invoke('discardTab', id === undefined ? {} : { id }),
    queryHistory: (query = '', limit = 50) => invoke('queryHistory', { query, limit }),
    listBookmarks: () => invoke('listBookmarks'),
    toggleBookmark: (url, title = '', folder = '') => invoke('toggleBookmark', { url, title, folder }),
    removeBookmark: (id) => invoke('removeBookmark', { id }),
    listDownloads: () => invoke('listDownloads'),
    openDownload: (id) => invoke('openDownload', { id }),
    showDownloadInFolder: (id) => invoke('showDownloadInFolder', { id }),
    cancelDownload: (id) => invoke('cancelDownload', { id }),
    pauseDownload: (id) => invoke('pauseDownload', { id }),
    resumeDownload: (id) => invoke('resumeDownload', { id }),
    listBlockedPopups: (tabId) => invoke('listBlockedPopups', tabId === undefined ? {} : { tabId }),
    allowBlockedPopup: (popupId, tabId) => invoke('allowBlockedPopup', tabId === undefined ? { popupId } : { popupId, tabId }),
    listNavHistory: (tabId) => invoke('listNavHistory', tabId === undefined ? {} : { tabId }),
    goToNavIndex: (index, tabId) => invoke('goToNavIndex', tabId === undefined ? { index } : { index, tabId }),
    listRecentlyClosed: (limit = 25) => invoke('listRecentlyClosed', { limit }),
    restoreClosedTab: (sessionId) => invoke('restoreClosedTab', { sessionId }),
    injectStyle: (tabId, css, key) => invoke('injectStyle', { tabId, css, key }),
    removeStyle: (tabId, key) => invoke('removeStyle', { tabId, key }),
    extractReadableText: (tabId) => invoke('extractReadableText', tabId === undefined ? {} : { tabId }),
    captureVisibleTab: (tabId) => invoke('captureVisibleTab', tabId === undefined ? {} : { tabId }),
    setTopToolbarVisible: (visible) => invoke('setTopToolbarVisible', { visible }),
    setWindowThemeColor: (rgbHex) => invoke('setWindowThemeColor', { rgbHex }),
    getSiteSecurityInfo: (tabId) => invoke('getSiteSecurityInfo', tabId === undefined ? {} : { tabId }),
    openPageInfo: (tabId) => invoke('openPageInfo', tabId === undefined ? {} : { tabId }),
    openLittleArc: (url = '') => invoke('openLittleArc', { url }),
    promoteWindowToMain: (sourceWindowId = '') => invoke('promoteWindowToMain', sourceWindowId ? { sourceWindowId } : {}),
    newWindow: (profileId = '') => invoke('newWindow', { profileId }),
    listWindows: () => invoke('listWindows'),
    moveTabToWindow: (tabId, targetWindowId) => invoke('moveTabToWindow', { tabId, targetWindowId }),
    detachTabToNewWindow: (tabId) => invoke('detachTabToNewWindow', { tabId }),
    installPwa: () => invoke('installPwa'),
    toggleTabPictureInPicture: (tabId) => invoke('toggleTabPictureInPicture', tabId === undefined ? {} : { tabId }),
    setAutoPipMode: (mode) => invoke('setAutoPipMode', { mode }),
  });
})();
)JS";

constexpr char kBuiltinIndexHtml[] = R"HTML(<!doctype html>
<html lang="en">
<head>
  <meta charset="utf-8" />
  <meta name="viewport" content="width=device-width,initial-scale=1" />
  <title>Zan Shell</title>
  <link rel="stylesheet" href="/style.css" />
  <script src="/host-api.js"></script>
</head>
<body>
  <div id="app">
    <header class="topbar">
      <div class="brand">ZAN</div>
      <div class="actions">
        <button id="btn-reload" title="Reload Shell">↻</button>
        <button id="btn-new" title="New Tab">+</button>
      </div>
    </header>
    <div id="status" class="status"></div>
    <section class="section" id="pinned-section" hidden>
      <div class="section-label">Pinned</div>
      <div id="pinned-list" class="tab-list"></div>
    </section>
    <section class="section">
      <div class="section-label">Today</div>
      <div id="tab-list" class="tab-list"></div>
    </section>
  </div>
  <script src="/app.js"></script>
</body>
</html>
)HTML";

constexpr char kBuiltinStyleCss[] = R"CSS(
:root {
  color-scheme: light dark;
  --bg: rgba(246, 246, 248, 0.92);
  --fg: #18181b;
  --muted: #71717a;
  --hover: rgba(0, 0, 0, 0.06);
  --active: rgba(0, 0, 0, 0.11);
  --border: rgba(0, 0, 0, 0.08);
  --accent: #3b82f6;
}
@media (prefers-color-scheme: dark) {
  :root {
    --bg: rgba(24, 24, 27, 0.92);
    --fg: #f4f4f5;
    --muted: #a1a1aa;
    --hover: rgba(255, 255, 255, 0.08);
    --active: rgba(255, 255, 255, 0.14);
    --border: rgba(255, 255, 255, 0.1);
  }
}
* { box-sizing: border-box; user-select: none; }
html, body {
  margin: 0;
  padding: 0;
  width: 100%;
  height: 100%;
  background: var(--bg);
  color: var(--fg);
  font: 13px/1.35 -apple-system, BlinkMacSystemFont, "Segoe UI", system-ui, sans-serif;
  overflow: hidden;
}
#app {
  display: flex;
  flex-direction: column;
  height: 100%;
  padding: 8px;
  gap: 8px;
}
.topbar {
  display: flex;
  align-items: center;
  justify-content: space-between;
  padding: 4px 6px;
}
.brand {
  font-weight: 700;
  font-size: 11px;
  letter-spacing: 0.14em;
  color: var(--muted);
}
.actions { display: flex; gap: 4px; }
.actions button {
  width: 24px;
  height: 24px;
  border: 0;
  border-radius: 6px;
  background: transparent;
  color: var(--fg);
  cursor: pointer;
}
.actions button:hover { background: var(--hover); }
.status {
  font-size: 11px;
  color: var(--muted);
  padding: 0 6px;
  white-space: nowrap;
  overflow: hidden;
  text-overflow: ellipsis;
}
.section { display: flex; flex-direction: column; gap: 4px; min-height: 0; }
.section:last-child { flex: 1; overflow-y: auto; }
.section-label {
  font-size: 11px;
  font-weight: 600;
  color: var(--muted);
  padding: 2px 6px;
}
.tab-list { display: flex; flex-direction: column; gap: 2px; }
.tab {
  display: flex;
  align-items: center;
  gap: 6px;
  padding: 6px 8px;
  border-radius: 8px;
  cursor: pointer;
}
.tab:hover { background: var(--hover); }
.tab.active { background: var(--active); font-weight: 500; }
.tab-title {
  flex: 1;
  overflow: hidden;
  text-overflow: ellipsis;
  white-space: nowrap;
}
.tab-btn {
  opacity: 0;
  border: 0;
  background: transparent;
  color: var(--muted);
  cursor: pointer;
  padding: 0 4px;
  border-radius: 4px;
}
.tab:hover .tab-btn, .tab.active .tab-btn { opacity: 1; }
.tab-btn:hover { background: var(--hover); color: var(--fg); }
.split-dot {
  width: 6px;
  height: 6px;
  border-radius: 99px;
  background: var(--accent);
  flex-shrink: 0;
}
)CSS";

constexpr char kBuiltinAppJs[] = R"JS(
(() => {
  const pinnedSec = document.getElementById('pinned-section');
  const pinnedList = document.getElementById('pinned-list');
  const tabList = document.getElementById('tab-list');
  const statusEl = document.getElementById('status');

  document.getElementById('btn-new').addEventListener('click', () => window.zan.createTab());
  document.getElementById('btn-reload').addEventListener('click', () => window.zan.reloadShell());

  function renderTab(tab) {
    const row = document.createElement('div');
    row.className = 'tab' + (tab.active ? ' active' : '');
    if (tab.splitId) {
      const dot = document.createElement('span');
      dot.className = 'split-dot';
      row.appendChild(dot);
    }
    const title = document.createElement('span');
    title.className = 'tab-title';
    title.textContent = tab.title || tab.url || 'New Tab';
    row.appendChild(title);

    const splitBtn = document.createElement('button');
    splitBtn.className = 'tab-btn';
    splitBtn.textContent = '◫';
    splitBtn.title = 'Toggle Split';
    splitBtn.addEventListener('click', (e) => {
      e.stopPropagation();
      window.zan.toggleSplit(tab.id);
    });
    row.appendChild(splitBtn);

    const pinBtn = document.createElement('button');
    pinBtn.className = 'tab-btn';
    pinBtn.textContent = tab.pinned ? '★' : '☆';
    pinBtn.title = tab.pinned ? 'Unpin' : 'Pin';
    pinBtn.addEventListener('click', (e) => {
      e.stopPropagation();
      window.zan.setTabPinned(tab.id, !tab.pinned);
    });
    row.appendChild(pinBtn);

    const closeBtn = document.createElement('button');
    closeBtn.className = 'tab-btn';
    closeBtn.textContent = '×';
    closeBtn.title = 'Close';
    closeBtn.addEventListener('click', (e) => {
      e.stopPropagation();
      window.zan.closeTab(tab.id);
    });
    row.appendChild(closeBtn);

    row.addEventListener('click', () => window.zan.activateTab(tab.id));
    return row;
  }

  function render(snap) {
    if (!snap || !Array.isArray(snap.tabs)) return;
    pinnedList.textContent = '';
    tabList.textContent = '';
    let pinnedCount = 0;
    for (const t of snap.tabs) {
      if (t.pinned) {
        pinnedList.appendChild(renderTab(t));
        pinnedCount++;
      } else {
        tabList.appendChild(renderTab(t));
      }
    }
    pinnedSec.hidden = pinnedCount === 0;
  }

  window.zan.on('snapshot', render);
  window.zan.connect().then((info) => {
    statusEl.textContent = info.shellDir ? 'dev: ' + info.shellDir : 'built-in shell · v' + info.hostProtocol;
    return window.zan.getSnapshot();
  }).then(render).catch((err) => {
    statusEl.textContent = String(err);
  });
})();
)JS";

std::string CleanRequestPath(const GURL& url) {
  std::string path = content::URLDataSource::URLToRequestPath(url);
  auto q = path.find('?');
  if (q != std::string::npos) {
    path.resize(q);
  }
  auto h = path.find('#');
  if (h != std::string::npos) {
    path.resize(h);
  }
  while (!path.empty() && path.front() == '/') {
    path.erase(path.begin());
  }
  if (path.empty()) {
    return "index.html";
  }
  return path;
}

scoped_refptr<base::RefCountedMemory> BuiltinShellFile(const std::string& path) {
  if (path == "index.html") {
    return base::MakeRefCounted<base::RefCountedString>(std::string(kBuiltinIndexHtml));
  }
  if (path == "style.css") {
    return base::MakeRefCounted<base::RefCountedString>(std::string(kBuiltinStyleCss));
  }
  if (path == "app.js") {
    return base::MakeRefCounted<base::RefCountedString>(std::string(kBuiltinAppJs));
  }
  return nullptr;
}

scoped_refptr<base::RefCountedMemory> ReadShellFileOnPool(
    base::FilePath shell_dir,
    std::string rel_path,
    bool fallback_to_builtin) {
  if (rel_path.empty() || rel_path.find("..") != std::string::npos ||
      rel_path.find('\\') != std::string::npos ||
      rel_path.find(':') != std::string::npos) {
    return nullptr;
  }
  base::FilePath canonical_root = base::MakeAbsoluteFilePath(shell_dir);
  if (canonical_root.empty()) {
    return fallback_to_builtin ? BuiltinShellFile(rel_path) : nullptr;
  }
  base::FilePath candidate = canonical_root.AppendASCII(rel_path);
  base::FilePath canonical_target = base::MakeAbsoluteFilePath(candidate);
  if (canonical_target.empty() ||
      (!canonical_root.IsParent(canonical_target) &&
       canonical_root != canonical_target)) {
    return fallback_to_builtin ? BuiltinShellFile(rel_path) : nullptr;
  }
  std::string contents;
  if (!base::ReadFileToString(canonical_target, &contents)) {
    return fallback_to_builtin ? BuiltinShellFile(rel_path) : nullptr;
  }
  return base::MakeRefCounted<base::RefCountedString>(std::move(contents));
}

}  // namespace

ZanShellDataSource::ZanShellDataSource(base::FilePath shell_dir)
    : shell_dir_(std::move(shell_dir)) {}

ZanShellDataSource::~ZanShellDataSource() = default;

std::string ZanShellDataSource::GetSource() {
  return kZanShellHost;
}

void ZanShellDataSource::StartDataRequest(
    const GURL& url,
    const content::WebContents::Getter& wc_getter,
    content::URLDataSource::GotDataCallback callback) {
  const std::string path = CleanRequestPath(url);

  if (path == "host-api.js") {
    std::move(callback).Run(
        base::MakeRefCounted<base::RefCountedString>(std::string(kHostApiJs)));
    return;
  }

  if (!shell_dir_.empty()) {
    base::ThreadPool::PostTaskAndReplyWithResult(
        FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
        base::BindOnce(&ReadShellFileOnPool, shell_dir_, path,
                       /*fallback_to_builtin=*/true),
        std::move(callback));
    return;
  }

  std::move(callback).Run(BuiltinShellFile(path));
}

std::string ZanShellDataSource::GetMimeType(const GURL& url) {
  const std::string path = CleanRequestPath(url);
  if (base::EndsWith(path, ".html", base::CompareCase::INSENSITIVE_ASCII)) {
    return "text/html";
  }
  if (base::EndsWith(path, ".js", base::CompareCase::INSENSITIVE_ASCII) ||
      base::EndsWith(path, ".mjs", base::CompareCase::INSENSITIVE_ASCII)) {
    return "application/javascript";
  }
  if (base::EndsWith(path, ".css", base::CompareCase::INSENSITIVE_ASCII)) {
    return "text/css";
  }
  if (base::EndsWith(path, ".json", base::CompareCase::INSENSITIVE_ASCII)) {
    return "application/json";
  }
  if (base::EndsWith(path, ".svg", base::CompareCase::INSENSITIVE_ASCII)) {
    return "image/svg+xml";
  }
  if (base::EndsWith(path, ".png", base::CompareCase::INSENSITIVE_ASCII)) {
    return "image/png";
  }
  if (base::EndsWith(path, ".wasm", base::CompareCase::INSENSITIVE_ASCII)) {
    return "application/wasm";
  }
  if (base::EndsWith(path, ".woff2", base::CompareCase::INSENSITIVE_ASCII)) {
    return "font/woff2";
  }
  return "application/octet-stream";
}

bool ZanShellDataSource::ShouldServeMimeTypeAsContentTypeHeader() {
  return true;
}

bool ZanShellDataSource::AllowCaching() {
  return false;
}

std::string ZanShellDataSource::GetContentSecurityPolicy(
    network::mojom::CSPDirectiveName directive) {
  switch (directive) {
    case network::mojom::CSPDirectiveName::ScriptSrc:
      return "script-src 'self' 'wasm-unsafe-eval';";
    case network::mojom::CSPDirectiveName::StyleSrc:
      return "style-src 'self' 'unsafe-inline';";
    case network::mojom::CSPDirectiveName::ImgSrc:
      return "img-src 'self' data: blob: chrome://favicon2;";
    case network::mojom::CSPDirectiveName::ConnectSrc:
      return "connect-src 'self';";
    case network::mojom::CSPDirectiveName::TrustedTypes:
      return "";
    case network::mojom::CSPDirectiveName::RequireTrustedTypesFor:
      return "";
    default:
      return content::URLDataSource::GetContentSecurityPolicy(directive);
  }
}

}  // namespace zan
