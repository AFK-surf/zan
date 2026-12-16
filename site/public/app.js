// Pages supplies live downloads when available. Retry on static pages only.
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

  var reduced = window.matchMedia("(prefers-reduced-motion: reduce)");
  var hero = document.querySelector(".hero");
  if (hero) {
    var invert = hero.querySelector(".invert");
    var freeze = hero.querySelector(".freeze");
    invert.hidden = false;
    invert.onclick = function () {
      invert.setAttribute("aria-pressed", hero.classList.toggle("inverted"));
    };
    if ("IntersectionObserver" in window) {
      hero.classList.add("running");
      new IntersectionObserver(function (entries) {
        hero.classList.toggle("visible", entries[0].isIntersecting);
      }).observe(hero);
      freeze.onclick = function () { freeze.setAttribute("aria-pressed", hero.classList.toggle("paused")); };
      freeze.hidden = reduced.matches;
      reduced.addEventListener("change", function () { freeze.hidden = reduced.matches; });
    }
  }

  // Motion is optional. The scene buttons work independently of GSAP.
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
    if (!window.Promise || !window.IntersectionObserver) return;
    if (reduced.matches) {
      reduced.addEventListener("change", startMotion, { once: true });
      return;
    }
    // Fetch in parallel. async=false preserves execution order.
    Promise.all([
      load("/assets/vendor/gsap-3.15.1.min.js"),
      load("/assets/vendor/ScrollTrigger-3.15.1.min.js")
    ]).then(motion).catch(function () {});
  }

  var tour = document.querySelector(".tour");
  if (!tour) return;
  var stage = tour.querySelector(".tour-body");
  var zw = tour.querySelector("[data-zw]");
  var pointer = zw.querySelector(".zw-pointer");
  var origin = zw.querySelector(".pin");
  var cargo = origin.cloneNode(true);
  cargo.className = "row cargo";
  zw.append(cargo);
  var nav = tour.querySelector("nav");
  var captions = Array.from(tour.querySelectorAll(".captions p"));
  var query = zw.querySelector(".pal-q").firstChild;
  var labels = ["sidebar", "compact", "spaces", "split", "palette"];
  var spaces = zw.querySelector(".zw-spaces");
  var icons = zw.querySelector(".zw-ess");
  var side = zw.querySelector(".zw-side");
  var pages = zw.querySelector(".zw-page");
  var guide = zw.querySelector(".guide");
  var sheet = guide.querySelector(".guide-sheet");
  var river = guide.querySelector(".river");
  var title = guide.querySelector(".guide-name");
  var map = zw.querySelector(".map");
  var routes = map.querySelectorAll(".route");
  var layout, progress = .1;
  var buttons = captions.map(function (text, i) {
    var button = document.createElement("button");
    button.setAttribute("aria-label", text.querySelector("b").textContent);
    button.setAttribute("aria-pressed", i === 0);
    text.hidden = i !== 0;
    button.onclick = function () { select(i); };
    nav.querySelector(".stops").append(button);
    return button;
  });
  nav.firstElementChild.onclick = function () { select((scene(progress) + 4) % 5); };
  nav.lastElementChild.onclick = function () { select((scene(progress) + 1) % 5); };
  nav.hidden = false;
  root.classList.add("js-tour");

  function range(t, start, end) {
    return Math.max(0, Math.min(1, (t - start) / (end - start)));
  }

  // Stops are centred at 10%, 30%, ... of the sticky travel.
  function time(p) {
    var t = Math.max(0, Math.min(4, p * 5 - .5));
    if (Math.abs(t - Math.round(t)) < .003) return Math.round(t);
    var u = t - Math.floor(t);
    return Math.floor(t) + u * u * (3 - 2 * u);
  }
  function scene(p) {
    var t = time(p);
    return t < 2.66 ? Math.min(2, Math.round(t)) : Math.round(t);
  }
  function select(i) {
    var p = (i + .5) / labels.length;
    if (layout.travel) {
      window.scrollTo({ top: layout.start + p * layout.travel, behavior: "smooth" });
    } else {
      window.scrollTo(0, layout.start);
      layout.y = window.scrollY;
      show(p);
    }
  }

  function scroll() {
    layout.y = window.scrollY;
    if (layout.travel) show(range(layout.y, layout.start, layout.start + layout.travel));
  }

  // Classify the reading point against the PREVIOUS layout, before the
  // sticky spacer changes. The tail is relative to the next section.
  function measure() {
    var prev = layout;
    // A fragment jump can precede its scroll event. Use the previous
    // reading only if a shorter document has clamped it at the bottom.
    var y = window.scrollY;
    if (prev && y < prev.y && y + innerHeight >= root.scrollHeight - 1) y = prev.y;
    var tall = innerHeight >= 620;
    root.classList.toggle("scrolling", tall && !reduced.matches);
    var height = zw.clientHeight;
    var top = icons.offsetTop;
    var start = tour.offsetTop;
    var end = start + tour.offsetHeight;
    layout = {
      hero: hero.offsetHeight, start: start, end: end, travel: end - start - stage.offsetHeight,
      width: zw.clientWidth, height: height, rail: side.offsetWidth,
      page: pages.clientWidth, divider: map.offsetWidth + pages.offsetLeft,
      row: spaces.offsetTop + origin.offsetTop, left: side.clientLeft + spaces.offsetLeft,
      phone: innerWidth <= 760,
      zoom: tall && innerWidth > 760 ? (top - 8) / (height - top) : 0
    };
    var p = progress;
    if (prev && (start !== prev.start || end !== prev.end || layout.travel !== prev.travel)) {
      // Without a sticky spacer the whole stage represents the selected
      // scene. Only the next section marks the end of that reading point.
      var past = prev.travel ? y > prev.start + prev.travel + 1 : y >= prev.end - .5;
      if (past) y += end - prev.end;
      else if (y >= prev.start - 1) {
        if (prev.travel) p = range(y, prev.start, prev.start + prev.travel);
        if (!layout.travel) p = (scene(p) + .5) / labels.length;
        y = start + layout.travel * p;
      } else if (y > 0) y = Math.max(0, y + start - prev.start);
      if (Math.abs(y - window.scrollY) > .5) window.scrollTo(0, y);
    }
    layout.y = window.scrollY;
    show(layout.travel ? range(layout.y, start, start + layout.travel) : p, true);
  }

  function move(el, x, y) {
    el.style.transform = "translate(" + x + "px," + y + "px)";
  }

  // Geometry is fixed between resizes. Move the viewport edges and
  // pan the artwork inside the guide without resizing either SVG.
  var last = {};
  function show(p, resized) {
    if (progress === p && !resized) return;
    if (resized) last = {};
    var index = scene(p);
    var prev = scene(progress);
    if (index !== prev) {
      zw.dataset.step = labels[index];
      var space = index >= 2 ? "1" : "0";
      if (zw.dataset.space !== space) zw.dataset.space = space;
      buttons[prev].setAttribute("aria-pressed", "false");
      buttons[index].setAttribute("aria-pressed", "true");
      captions[prev].hidden = true;
      captions[index].hidden = false;
    }
    progress = p;
    var t = time(p);
    var read = range(t, .12, .82);
    var group = range(t, 1.12, 1.85);
    var split = range(t, 2.6, 2.9);
    var rail = layout.rail * (1 - read + group - (layout.phone ? range(t, 2.14, 2.6) : 0));
    var zoom = layout.zoom ? (1 - read) * .52 + (group - range(t, 2.1, 2.56)) * layout.zoom : 0;
    var pan = -layout.height * group * zoom;
    // Zoom the sidebar and the lifted tab together. The two pages keep
    // their full height and share the same unscaled outer gutter.
    function focus(el, x, y) {
      el.style.transform = "translateY(" + pan + "px) scale(" + (1 + zoom) + ") translate(" + x + "px," + y + "px)";
    }
    if (rail !== last.rail || zoom !== last.zoom || pan !== last.pan) {
      focus(side, rail - layout.rail, 0);
      move(guide, rail * (1 + zoom), 0);
    }
    var crop = rail * (1 + zoom) + layout.divider * split;
    var center = layout.phone ? .5 + split * (index === 4 ? .30 : .125) : .5;
    if (crop !== last.crop) {
      move(sheet, -crop, 0);
      move(title, crop + (layout.page - crop) * (layout.phone ? .05 + .04 * split : .06), 0);
    }
    if (crop !== last.crop || center !== last.center) move(river, crop + center * (layout.page - crop) - layout.page / 2, 0);
    if (split !== last.split) map.style.transform = split ? "translateX(" + (1 - split) * 110 + "%)" : "";
    var dash = 1 - range(t, 2.78, 3);
    if (dash !== last.dash) routes.forEach(function (path) {
      path.style.strokeDashoffset = dash;
      if (!dash || !last.dash) path.style.strokeDasharray = dash ? "" : "none";
    });
    var text = "sun".slice(0, Math.round(3 * range(t, 3.55, 3.94)));
    if (query.nodeValue !== text) query.nodeValue = text;
    var lift = range(t, 2, 2.12) - range(t, 2.64, 2.81);
    if (lift !== last.lift) {
      origin.style.opacity = 1 - lift;
      pointer.style.opacity = cargo.style.opacity = lift;
    }
    last = { zoom, pan, rail, crop, center, split, dash, lift };
    if (lift) {
      var drag = range(t, 2.13, 2.63);
      var x = layout.left + (layout.width - (layout.phone ? 44 : 90) - 122 - layout.left) * drag;
      var y = layout.row + (layout.height * .48 - layout.row) * drag - Math.sin(drag * Math.PI) * 74;
      focus(cargo, x, y);
      focus(pointer, x + 122, y + 16);
    }
  }

  function motion() {
    var gsap = window.gsap;
    gsap.registerPlugin(window.ScrollTrigger);
    var effects;
    function sync() {
      if (effects) effects.revert();
      effects = reduced.matches ? null : gsap.context(animate);
    }
    reduced.addEventListener("change", sync);
    sync();

    function animate() {
      var entrance = gsap.timeline({ scrollTrigger: { trigger: tour, start: "top bottom", end: "top top", scrub: true } });
      entrance.to(".wordmark", { yPercent: -24, scale: .82, ease: "power1.in", immediateRender: false }, 0)
        .to(".orb", { scale: .55, yPercent: 15, ease: "power1.in" }, 0)
        .from(".viewport", { scale: .88, ease: "power2.out" }, 0);
      var observer = new IntersectionObserver(function (entries) {
        stage.classList.toggle("in-view", entries[0].isIntersecting);
      });
      observer.observe(stage);
      var crossing = gsap.timeline({ scrollTrigger: { trigger: ".vows", start: "top bottom", end: "center center", scrub: true } });
      crossing.from(".hero-art", { yPercent: 72, ease: "power1.out" }, 0)
        .from(".horizon", { yPercent: 56 }, 0)
        .from(".vows h2", { xPercent: -24 }, 0);
      // The headings of the evening slide in from their own side.
      gsap.utils.toArray(".evening .say").forEach(function (say, i) {
        gsap.from(say, { xPercent: i % 2 ? 18 : -18, ease: "power1.out",
          scrollTrigger: { trigger: say, start: "top 112%", end: "top 80%", scrub: true } });
      });
      gsap.from(".tramway .tram", { xPercent: -60, ease: "none",
        scrollTrigger: { trigger: ".tramway", start: "top bottom", end: "bottom 40%", scrub: true } });
      gsap.from(".night .bill", { scale: .4, transformOrigin: "50% 100%", ease: "back.out",
        scrollTrigger: { trigger: ".night", start: "top bottom", end: "center 65%", scrub: true } });
      gsap.from(".night .rays", { rotation: -32, ease: "none",
        scrollTrigger: { trigger: ".night", start: "top bottom", end: "bottom bottom", scrub: true } });
      return function () {
        observer.disconnect();
        stage.classList.remove("in-view");
      };
    }
  }

  measure();
  window.addEventListener("scroll", scroll, { passive: true });
  reduced.addEventListener("change", measure);
  window.addEventListener("resize", measure);
  if (window.ResizeObserver) new ResizeObserver(function () {
    if (hero.offsetHeight === layout.hero) return;
    measure();
    if (!reduced.matches && window.ScrollTrigger) window.ScrollTrigger.refresh();
  }).observe(hero);
  startMotion();
})();
