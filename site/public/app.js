// Reads live release metadata from same-origin R2 proxy (/r/latest.json),
// falling back to static /downloads.json if unavailable.
(function () {
  "use strict";

  var REL_PATH_RE = /^releases\/[A-Za-z0-9._/-]+$/;
  var SAME_ORIGIN_RE = /^\/r\/releases\/[A-Za-z0-9._/-]+$/;

  var ua = navigator.userAgent || "";
  var platform = /Windows/i.test(ua) ? "windows" : /Mac/i.test(ua) ? "macos" : "";
  document.querySelectorAll(".dl").forEach(function (el) {
    if (el.getAttribute("data-platform") === (platform || "macos")) el.classList.add("is-primary");
  });

  function safeReleaseUrl(raw) {
    if (typeof raw !== "string" || raw.indexOf("..") !== -1) return "";
    if (REL_PATH_RE.test(raw)) return "/r/" + raw;
    if (SAME_ORIGIN_RE.test(raw)) return raw;
    return "";
  }

  function decodeBase64Json(b64) {
    if (typeof b64 !== "string" || !b64) return null;
    var bin = atob(b64);
    var bytes = new Uint8Array(bin.length);
    for (var i = 0; i < bin.length; i++) bytes[i] = bin.charCodeAt(i);
    return JSON.parse(new TextDecoder().decode(bytes));
  }

  function fromLatestEnvelope(env) {
    if (!env || typeof env !== "object") return null;
    var manifest = typeof env.signed === "string" ? decodeBase64Json(env.signed) : env;
    if (!manifest || typeof manifest !== "object" || !manifest.platforms) return null;
    var mac = manifest.platforms["darwin-arm64"] && manifest.platforms["darwin-arm64"].installer;
    var win = manifest.platforms["win32-x64"] && manifest.platforms["win32-x64"].installer;
    var ver = typeof manifest.version === "string" ? manifest.version : "";
    return {
      version: ver,
      macos: mac ? { url: mac.url, label: mac.label || "Apple Silicon, DMG" } : null,
      windows: win ? { url: win.url, label: win.label || "x64, Installer" } : null,
      checksums: ver ? "releases/" + ver + "/SHA256SUMS.txt" : ""
    };
  }

  function applyConfig(cfg) {
    if (!cfg) return;
    ["macos", "windows"].forEach(function (key) {
      var item = cfg[key];
      var el = document.querySelector('.dl[data-platform="' + key + '"]');
      if (!item || !el) return;
      var url = safeReleaseUrl(item.url);
      if (url) el.href = url;
      if (typeof item.label === "string" && item.label) {
        el.querySelector("[data-label]").textContent = item.label;
      }
    });
    if (typeof cfg.version === "string" && cfg.version) {
      var v = document.querySelector(".version");
      v.textContent = "Version " + cfg.version;
      v.hidden = false;
    }
    var sumEl = document.querySelector("[data-checksums]");
    var sumUrl = safeReleaseUrl(cfg.checksums);
    if (sumEl && sumUrl) sumEl.href = sumUrl;
  }

  fetch("/r/latest.json", { cache: "no-cache" })
    .then(function (r) { return r.ok ? r.json() : null; })
    .then(function (env) {
      var parsed = fromLatestEnvelope(env);
      if (parsed && parsed.version) {
        applyConfig(parsed);
        return;
      }
      return fetch("/downloads.json", { cache: "no-cache" })
        .then(function (r) { return r.ok ? r.json() : null; })
        .then(applyConfig);
    })
    .catch(function () {
      fetch("/downloads.json", { cache: "no-cache" })
        .then(function (r) { return r.ok ? r.json() : null; })
        .then(applyConfig)
        .catch(function () {});
    });
})();
