// Download targets live in /downloads.json so a release can point the buttons
// at exact asset URLs without editing this page. The HTML hrefs are the fallback.
(function () {
  "use strict";

  var ua = navigator.userAgent || "";
  var platform = /Windows/i.test(ua) ? "windows" : /Mac/i.test(ua) ? "macos" : "";
  document.querySelectorAll(".dl").forEach(function (el) {
    if (el.getAttribute("data-platform") === (platform || "macos")) el.classList.add("is-primary");
  });

  fetch("/downloads.json", { cache: "no-cache" })
    .then(function (r) { return r.ok ? r.json() : null; })
    .then(function (cfg) {
      if (!cfg) return;
      ["macos", "windows"].forEach(function (key) {
        var item = cfg[key];
        var el = document.querySelector('.dl[data-platform="' + key + '"]');
        if (!item || !el) return;
        if (typeof item.url === "string" && /^https:\/\//.test(item.url)) el.href = item.url;
        if (typeof item.label === "string" && item.label) el.querySelector("[data-label]").textContent = item.label;
      });
      if (typeof cfg.version === "string" && cfg.version) {
        var v = document.querySelector(".notes .version");
        v.textContent = "Current version " + cfg.version + ".";
        v.hidden = false;
      }
    })
    .catch(function () {});
})();
