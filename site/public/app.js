// Progressive enhancement for the Zan site. Without this file every page is complete: the links are the downloads
// fragment's, the tour shows its first step, nothing moves but the logo's CSS entrance.
//   1. Downloads: the visitor's platform first; retry the same-origin R2 proxy only on a static page
//      (/r/latest.json), falling back to /downloads.json.
//   2. The tour: the step in the middle of the viewport is the one the window piece shows.
//   3. Motion (only without prefers-reduced-motion): GSAP and ScrollTrigger, same-origin, loaded after the page,
//      for the lens' tilt, the scroll parallax and the tour's small sequences. Everything pauses off screen.
(function () {
  "use strict";

  var root = document.documentElement;

  // ── 1. Downloads ────────────────────────────────────────────────────
  var ua = navigator.userAgent || "";
  var mobile = /iPhone|iPad|iPod|Android/i.test(ua) || (/Mac/i.test(ua) && navigator.maxTouchPoints > 1);
  var platform = mobile ? "" : /Windows/i.test(ua) ? "windows" : /Mac/i.test(ua) ? "macos" : "";
  // unknown platform (phone, other OS): leave the no-script default, macOS as the solid button
  if (platform) root.classList.add("os-known");
  document.querySelectorAll(".dl").forEach(function (el) {
    if (!platform || el.getAttribute("data-platform") !== platform) return;
    el.classList.add("is-primary");
    // first in the document too, so that the keyboard meets it first, as the eye does
    if (el.parentNode.firstElementChild !== el) el.parentNode.insertBefore(el, el.parentNode.firstElementChild);
  });
  var other = document.querySelector(".dl-other");
  if (other && !platform) other.hidden = false;

  function applyConfig(cfg) {
    if (!cfg) return;
    ["macos", "windows"].forEach(function (key) {
      var item = cfg[key];
      var el = document.querySelector('.dl[data-platform="' + key + '"]');
      if (!item || !el) return;
      el.href = item.url;
      if (typeof item.label === "string" && item.label) {
        el.querySelector("[data-label]").textContent = item.label;
      }
    });
    var v = document.querySelector(".version");
    if (v && typeof cfg.version === "string" && cfg.version) {
      v.textContent = "Version " + cfg.version;
      v.hidden = false;
    }
    var sumEl = document.querySelector("[data-checksums]");
    if (sumEl) sumEl.href = cfg.checksums;
  }

  async function readConfig(url, parse) {
    try {
      var response = await fetch(url, { cache: "no-cache" });
      if (response.ok) return parse(await response.json());
    } catch (_) { /* keep the embedded download links */ }
  }

  if (document.querySelector(".downloads") && !document.querySelector("[data-live-release]")) {
    import("./release.js").then(async function (release) {
      var live = await readConfig("/r/latest.json", release.fromLatestEnvelope);
      applyConfig(live || await readConfig("/downloads.json", release.downloads));
    }).catch(function () {});
  }

  // ── 2. The tour ─────────────────────────────────────────────────────
  var zw = document.querySelector("[data-zw]");
  var steps = Array.prototype.slice.call(document.querySelectorAll(".step[data-step]"));
  var reduced = window.matchMedia("(prefers-reduced-motion: reduce)");
  var onStep = null; // set by the motion layer: told each step change

  function setStep(name) {
    if (!zw || zw.getAttribute("data-step") === name) return;
    zw.setAttribute("data-step", name);
    steps.forEach(function (s) { s.classList.toggle("is-current", s.getAttribute("data-step") === name); });
    if (onStep) onStep(name);
  }

  if (zw && steps.length && "IntersectionObserver" in window) {
    root.classList.add("js-tour");
    steps[0].classList.add("is-current");
    var stepIo = new IntersectionObserver(function (entries) {
      entries.forEach(function (e) {
        if (e.isIntersecting) setStep(e.target.getAttribute("data-step"));
      });
    }, { rootMargin: "-50% 0px -50% 0px" });
    steps.forEach(function (s) { stepIo.observe(s); });
  }

  // The night stars twinkle only while the night is on screen.
  var night = document.querySelector(".night");
  if (night && "IntersectionObserver" in window) {
    new IntersectionObserver(function (entries) {
      night.classList.toggle("is-live", entries[0].isIntersecting);
    }).observe(night);
  }

  // ── 3. Motion ───────────────────────────────────────────────────────
  function load(src) {
    return new Promise(function (resolve, reject) {
      var s = document.createElement("script");
      s.src = src;
      s.async = false;
      s.onload = resolve;
      s.onerror = reject;
      document.head.appendChild(s);
    });
  }

  function startMotion() {
    if (reduced.matches || !window.Promise) return;
    load("/assets/vendor/gsap-3.15.1.min.js")
      .then(function () { return load("/assets/vendor/ScrollTrigger-3.15.1.min.js"); })
      .then(motion)
      .catch(function () {});
  }

  function motion() {
    var gsap = window.gsap;
    var ScrollTrigger = window.ScrollTrigger;
    if (!gsap || !ScrollTrigger) return;
    gsap.registerPlugin(ScrollTrigger);
    var ease = "power3.out";

    // The lens: a glass disc that tilts a few degrees toward the pointer, its glint following.
    var hero = document.querySelector(".hero");
    var lens = document.querySelector("[data-lens]");
    if (hero && lens && window.matchMedia("(hover: hover) and (pointer: fine)").matches) {
      var rx = gsap.quickTo(lens, "--rx", { duration: 0.6, ease: ease, unit: "deg" });
      var ry = gsap.quickTo(lens, "--ry", { duration: 0.6, ease: ease, unit: "deg" });
      var gx = gsap.quickTo(lens, "--gx", { duration: 0.5, ease: ease, unit: "%" });
      var gy = gsap.quickTo(lens, "--gy", { duration: 0.5, ease: ease, unit: "%" });
      hero.addEventListener("pointermove", function (e) {
        var r = lens.getBoundingClientRect();
        var dx = Math.max(-1, Math.min(1, (e.clientX - (r.left + r.width / 2)) / (r.width * 1.2)));
        var dy = Math.max(-1, Math.min(1, (e.clientY - (r.top + r.height / 2)) / (r.height * 1.2)));
        hero.classList.add("is-pointing");
        rx(-dy * 6);
        ry(dx * 6);
        gx(50 + dx * 30);
        gy(50 + dy * 30);
      });
      hero.addEventListener("pointerleave", function () {
        hero.classList.remove("is-pointing");
        rx(0); ry(0); gx(30); gy(22);
      });
    }

    // Scrolling away, the lens sinks a little toward the horizon it rose from.
    if (lens) {
      gsap.to(lens.parentNode, {
        yPercent: 10,
        ease: "none",
        scrollTrigger: { trigger: hero, start: "top top", end: "bottom top", scrub: 0.4 }
      });
    }

    // At the end of the page the lens peeks over the ground as the night comes into view.
    var peek = document.querySelector(".night-peek img");
    if (peek) {
      gsap.fromTo(peek, { yPercent: 34 }, {
        yPercent: 0,
        ease: "none",
        scrollTrigger: { trigger: ".night", start: "top 80%", end: "bottom bottom", scrub: 0.5 }
      });
    }

    if (!zw) return;

    // The tour's small sequences, each played once as its step comes in, cut off when it goes.
    var side = zw.querySelector(".zw-side");
    var pointer = zw.querySelector(".zw-pointer");
    var q = zw.querySelector(".pal-q");
    var caret = zw.querySelector(".pal-caret");
    var rows = zw.querySelectorAll(".pal-row");
    var word = q ? q.firstChild.nodeValue : "";
    var stageVisible = true;
    var tl = null;
    var spaceTimer = null;

    function stopAll() {
      if (tl) { tl.progress(1).kill(); tl = null; }
      if (spaceTimer) { spaceTimer.kill(); spaceTimer = null; }
      gsap.set([side, pointer], { clearProps: "transform,opacity" });
      if (q) q.firstChild.nodeValue = word;
      gsap.set(rows, { clearProps: "opacity,transform" });
    }

    // Spaces take turns while their step is shown and the window piece is on screen (on GSAP's clock).
    function cycleSpaces(on) {
      if (spaceTimer) { spaceTimer.kill(); spaceTimer = null; }
      if (!on || !stageVisible) return;
      spaceTimer = gsap.delayedCall(1.9, function next() {
        var n = (parseInt(zw.getAttribute("data-space"), 10) + 1) % 3;
        zw.setAttribute("data-space", String(n));
        spaceTimer = gsap.delayedCall(1.9, next);
      });
    }

    onStep = function (name) {
      stopAll();
      if (name !== "spaces") zw.setAttribute("data-space", "0");
      if (name === "compact") {
        tl = gsap.timeline();
        tl.set(side, { xPercent: -112 })
          .fromTo(pointer, { x: 0, y: 0, opacity: 0 }, { opacity: 1, duration: 0.15 })
          .to(pointer, { x: -404, y: -40, duration: 0.7, ease: "power2.inOut" })
          .to(side, { xPercent: 0, duration: 0.42, ease: "expo.out" }, "-=0.05")
          .to(pointer, { opacity: 0, duration: 0.25 }, "+=0.5");
      } else if (name === "spaces") {
        zw.setAttribute("data-space", "1");
        cycleSpaces(true);
      } else if (name === "palette" && q) {
        var o = { n: 0 };
        tl = gsap.timeline({ delay: 0.15 });
        tl.set(rows, { opacity: 0 })
          .to(o, {
            n: word.length,
            duration: word.length * 0.07,
            ease: "none",
            onUpdate: function () { q.firstChild.nodeValue = word.slice(0, Math.round(o.n)); }
          })
          .fromTo(rows, { opacity: 0, y: 4 }, { opacity: 1, y: 0, duration: 0.25, stagger: 0.04, ease: ease });
      }
    };

    // Off screen, the window piece rests.
    new IntersectionObserver(function (entries) {
      stageVisible = entries[0].isIntersecting;
      if (zw.getAttribute("data-step") === "spaces") cycleSpaces(stageVisible);
    }).observe(zw);

    reduced.addEventListener && reduced.addEventListener("change", function () { if (reduced.matches) stopAll(); });
    if (caret) caret.hidden = false;
  }

  if (document.readyState === "complete") startMotion();
  else window.addEventListener("load", startMotion);
})();
