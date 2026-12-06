const captionSpacer = document.getElementById("caption-spacer");
const pinnedSection = document.getElementById("pinned-section");
const pinnedList = document.getElementById("pinned-list");
const tabList = document.getElementById("tab-list");
const urlForm = document.getElementById("url-form");
const urlInput = document.getElementById("url-input");
const footer = document.getElementById("footer");

for (const btn of document.querySelectorAll("[data-cmd]")) {
  btn.addEventListener("click", () => {
    window.zan.executeCommand(btn.dataset.cmd);
  });
}

document.getElementById("btn-new-tab").addEventListener("click", () => {
  window.zan.createTab();
});

document.getElementById("btn-reload-shell").addEventListener("click", () => {
  window.zan.reloadShell();
});

urlForm.addEventListener("submit", (e) => {
  e.preventDefault();
  const value = urlInput.value.trim();
  if (!value) return;
  window.zan.navigate(value);
  urlInput.blur();
});

function renderTabRow(tab) {
  const row = document.createElement("div");
  row.className = tab.active ? "tab active" : "tab";

  if (tab.splitId) {
    const dot = document.createElement("span");
    dot.className = "split-dot";
    dot.title = "In Split View";
    row.appendChild(dot);
  }

  const title = document.createElement("span");
  title.className = "tab-title";
  title.textContent = tab.title || tab.url || "New Tab";
  row.appendChild(title);

  const splitBtn = document.createElement("button");
  splitBtn.className = "tab-btn";
  splitBtn.textContent = "◫";
  splitBtn.title = tab.splitId ? "Unsplit" : "Split with active tab";
  splitBtn.addEventListener("click", (e) => {
    e.stopPropagation();
    window.zan.toggleSplit(tab.id);
  });
  row.appendChild(splitBtn);

  const pinBtn = document.createElement("button");
  pinBtn.className = "tab-btn";
  pinBtn.textContent = tab.pinned ? "★" : "☆";
  pinBtn.title = tab.pinned ? "Unpin" : "Pin";
  pinBtn.addEventListener("click", (e) => {
    e.stopPropagation();
    window.zan.setTabPinned(tab.id, !tab.pinned);
  });
  row.appendChild(pinBtn);

  const closeBtn = document.createElement("button");
  closeBtn.className = "tab-btn";
  closeBtn.textContent = "×";
  closeBtn.title = "Close Tab";
  closeBtn.addEventListener("click", (e) => {
    e.stopPropagation();
    window.zan.closeTab(tab.id);
  });
  row.appendChild(closeBtn);

  row.addEventListener("click", () => window.zan.activateTab(tab.id));
  return row;
}

function render(snap) {
  if (!snap || !Array.isArray(snap.tabs)) return;
  captionSpacer.style.height = "0px";

  pinnedList.textContent = "";
  tabList.textContent = "";
  let pinnedCount = 0;
  let activeTab = null;

  for (const tab of snap.tabs) {
    if (tab.active) activeTab = tab;
    if (tab.pinned) {
      pinnedList.appendChild(renderTabRow(tab));
      pinnedCount++;
    } else {
      tabList.appendChild(renderTabRow(tab));
    }
  }
  pinnedSection.hidden = pinnedCount === 0;

  if (activeTab && document.activeElement !== urlInput) {
    urlInput.value = activeTab.url || "";
  }
}

window.zan.on("snapshot", render);

window.zan
  .connect()
  .then((info) => {
    footer.textContent = `Zan · M${info.chromiumVersion} · hot-reload`;
    return window.zan.getSnapshot();
  })
  .then(render)
  .catch((err) => {
    footer.textContent = `Host error: ${err.message}`;
  });
