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
      var fallback = await readConfig("/downloads.json", release.downloads);
      // (what the page's own HTML shows is the floor: a version it cannot read counts as none)
      var shown = ((document.querySelector(".version") || {}).textContent || "").replace(/^Version /, "");
      applyConfig(release.newerThan(release.VERSION_RE.test(shown) ? shown : release.RESERVED_VERSION, live, fallback));
    }).catch(function () {});
  }

  var reduced = window.matchMedia("(prefers-reduced-motion: reduce)");
  // Declarative CSS hides offscreen .cat img on cold load when scripting is enabled
  // and motion is allowed; mark .is-ready 400px before viewport (or immediately if no IO).
  var cats = Array.from(document.querySelectorAll(".cat"));
  if (cats.length) {
    var markReady = function (box) { box.classList.add("is-ready"); };
    if (!("IntersectionObserver" in window)) {
      cats.forEach(markReady);
    } else {
      var catIO = new IntersectionObserver(function (entries) {
        entries.forEach(function (e) {
          if (!e.isIntersecting) return;
          catIO.unobserve(e.target);
          markReady(e.target);
        });
      }, { rootMargin: "400px 0px" });
      cats.forEach(function (box) { catIO.observe(box); });
      reduced.addEventListener("change", function () {
        if (!reduced.matches) return;
        catIO.disconnect();
        cats.forEach(markReady);
      });
    }
  }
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

  // The night stars twinkle only while the night is on screen.
  var night = document.querySelector(".night");
  if (night && "IntersectionObserver" in window) {
    new IntersectionObserver(function (entries) {
      night.classList.toggle("is-live", entries[0].isIntersecting);
    }).observe(night);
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

  var loading, effects, disabled = false;
  function stopMotion() {
    if (effects) effects.revert();
    effects = null;
    if (window.ScrollTrigger && !disabled) {
      window.ScrollTrigger.disable();
      disabled = true;
    }
  }
  function startMotion() {
    if (!window.Promise || !window.IntersectionObserver) return;
    if (swipe.matches || reduced.matches) return stopMotion();
    // Fetch in parallel. async=false preserves execution order.
    if (!loading) loading = Promise.all([
      load("/assets/vendor/gsap-3.15.1.min.js"),
      load("/assets/vendor/ScrollTrigger-3.15.1.min.js")
    ]);
    loading.then(motion).catch(function () {});
  }

  var tour = document.querySelector(".tour");
  if (!tour) return;
  var swipe = window.matchMedia(tour.dataset.swipe);
  var stage = tour.querySelector(".tour-body");
  var desktop = stage.querySelector(".tour-stage");
  var track, observer, current = 0;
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
  var side = zw.querySelector(".zw-side");
  var pages = zw.querySelector(".zw-page");
  var mainPage = pages.querySelector(".page:not(.beside)");
  var besidePage = pages.querySelector(".beside");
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
  nav.firstElementChild.onclick = function () { select((current + labels.length - 1) % labels.length); };
  nav.lastElementChild.onclick = function () { select((current + 1) % labels.length); };
  nav.hidden = false;
  root.classList.add("js-tour");

  function mark(i) {
    buttons[current].setAttribute("aria-pressed", "false");
    buttons[i].setAttribute("aria-pressed", "true");
    current = i;
  }

  // Each snap point carries its own picture and caption.
  function slides() {
    track = document.createElement("div");
    track.className = "slides";
    track.tabIndex = 0;
    track.setAttribute("role", "group");
    track.setAttribute("aria-label", nav.getAttribute("aria-label"));
    var picture = desktop.cloneNode(true);
    picture.querySelectorAll("[style]").forEach(function (el) { el.removeAttribute("style"); });
    picture.querySelector(".cargo").remove();
    picture.querySelector(".zw-pointer").remove();
    picture.querySelector(".pal-q").firstChild.nodeValue = "com";
    labels.forEach(function (name, i) {
      var slide = document.createElement("div");
      var frame = picture.cloneNode(true);
      var win = frame.querySelector(".zw");
      win.dataset.step = name;
      win.dataset.space = i >= 2 ? "1" : "0";
      // A static slide shows one Space. Drop the other list so WebKit
      // cannot leave it parked over the visible one.
      win.querySelector(i >= 2 ? ".zw-list.sp0" : ".zw-list.sp1").remove();
      if (i < 3) win.querySelector(".beside").remove();
      if (i !== 4) win.querySelector(".zw-palette").remove();
      captions[i].hidden = false;
      slide.append(frame, captions[i]);
      track.append(slide);
    });
    desktop.replaceWith(track);
    align();
    if (size) size.observe(track);
  }

  // WebKit can retain a pixel offset across rotation. Restore the snap
  // point before letting the new geometry choose the active scene.
  var slideWidth;
  function align() {
    var width = track.clientWidth;
    if (slideWidth === width) return;
    slideWidth = width;
    if (observer) observer.disconnect();
    track.scrollLeft = current * width;
    if (window.IntersectionObserver) {
      var items = Array.from(track.children);
      observer = new IntersectionObserver(function (entries, source) {
        if (source !== observer || track.clientWidth !== width) return;
        entries.forEach(function (entry) {
          if (entry.intersectionRatio >= .5) mark(items.indexOf(entry.target));
        });
      }, { root: track, threshold: .5 });
      items.forEach(function (slide) { observer.observe(slide); });
    }
  }

  stage.addEventListener("keydown", function (event) {
    if (!track || event.altKey || event.ctrlKey || event.metaKey) return;
    var keys = { ArrowLeft: current - 1, ArrowRight: current + 1, Home: 0, End: labels.length - 1 };
    if (!Object.hasOwn(keys, event.key)) return;
    event.preventDefault();
    select(Math.max(0, Math.min(labels.length - 1, keys[event.key])));
  });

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
    if (track) {
      track.scrollTo({ left: i * track.clientWidth, behavior: reduced.matches ? "instant" : "smooth" });
      if (!observer) mark(i);
      return;
    }
    var p = (i + .5) / labels.length;
    if (layout.travel) {
      window.scrollTo({ top: layout.start + p * layout.travel, behavior: "smooth" });
    } else {
      show(p);
    }
  }

  function scroll() {
    if (swipe.matches) return;
    layout.y = window.scrollY;
    if (layout.travel) show(range(layout.y, layout.start, layout.start + layout.travel));
  }

  // Classify the reading point against the PREVIOUS layout, before the
  // sticky spacer changes. The tail is relative to the next section.
  function measure() {
    if (swipe.matches) return;
    var prev = layout;
    // A fragment jump can precede its scroll event. Use the previous
    // reading only if a shorter document has clamped it at the bottom.
    var y = window.scrollY;
    if (prev && y < prev.y && y + innerHeight >= root.scrollHeight - 1) y = prev.y;
    var tall = innerHeight >= 620;
    root.classList.toggle("scrolling", tall && !reduced.matches);
    var rowWidth = origin.offsetWidth;
    var start = tour.offsetTop;
    var end = start + tour.offsetHeight;
    layout = {
      hero: hero.offsetHeight, start: start, end: end, travel: end - start - stage.offsetHeight,
      height: zw.clientHeight, rail: side.offsetWidth,
      row: spaces.offsetTop + origin.offsetTop, left: side.clientLeft + spaces.offsetLeft,
      drop: zw.clientWidth - pages.offsetLeft - rowWidth,
      grip: Math.round(rowWidth * .58), mid: Math.round(origin.offsetHeight / 2)
    };
    cargo.style.width = rowWidth + "px";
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

  // Keep the animated properties on the pages. Only the rail itself moves.
  var last = {};
  function show(p, resized) {
    if (progress === p && !resized) return;
    if (resized) last = {};
    var index = scene(p);
    if (index !== current || zw.dataset.step !== labels[index]) {
      zw.dataset.step = labels[index];
      var space = index >= 2 ? "1" : "0";
      if (zw.dataset.space !== space) zw.dataset.space = space;
      captions[current].hidden = true;
      captions[index].hidden = false;
      if (index !== current) mark(index);
    }
    progress = p;
    var t = time(p);
    var read = range(t, .12, .82);
    var group = range(t, 1.12, 1.85);
    var split = range(t, 2.6, 2.9);
    // Whole pixels of sidebar, so its text rests crisp.
    var fold = 1 - Math.round(layout.rail * (1 - read + group)) / layout.rail;
    if (fold !== last.fold) {
      side.style.transform = "translateX(" + Math.round(-layout.rail * fold) + "px)";
      mainPage.style.setProperty("--fold", fold);
    }
    if (split !== last.split) {
      mainPage.style.setProperty("--split", split);
      besidePage.style.setProperty("--split", split);
    }
    var text = "com".slice(0, Math.round(3 * range(t, 3.55, 3.94)));
    if (query.nodeValue !== text) query.nodeValue = text;
    var lift = range(t, 2, 2.12) - range(t, 2.64, 2.81);
    if (lift !== last.lift) {
      origin.style.opacity = 1 - lift;
      pointer.style.opacity = cargo.style.opacity = lift;
    }
    last = { fold, split, lift };
    if (lift) {
      var drag = range(t, 2.13, 2.63);
      var x = Math.round(layout.left + (layout.drop - layout.left) * drag);
      var y = Math.round(layout.row + (layout.height * .48 - layout.row) * drag - Math.sin(drag * Math.PI) * 74 * layout.rail / 240);
      move(cargo, x, y);
      move(pointer, x + layout.grip, y + layout.mid);
    }
  }

  function motion() {
    var gsap = window.gsap;
    if (effects || !gsap || !window.ScrollTrigger) return;
    if (swipe.matches || reduced.matches) return stopMotion();
    gsap.registerPlugin(window.ScrollTrigger);
    // Registration already enables ScrollTrigger on the first load.
    if (disabled) window.ScrollTrigger.enable();
    disabled = false;
    effects = gsap.context(animate);

    function animate() {
      var entrance = gsap.timeline({ scrollTrigger: { trigger: tour, start: "top bottom", end: "top top", scrub: true } });
      entrance.to(".wordmark", { yPercent: -24, scale: .82, ease: "power1.in", immediateRender: false }, 0)
        .to(".orb", { scale: .55, yPercent: 15, ease: "power1.in" }, 0)
        .from(".viewport", { y: 64, ease: "power2.out" }, 0);
      var observer = new IntersectionObserver(function (entries) {
        stage.classList.toggle("in-view", entries[0].isIntersecting);
      });
      observer.observe(stage);
      gsap.from(".vows h2", { xPercent: -24,
        scrollTrigger: { trigger: ".vows", start: "top bottom", end: "center center", scrub: true } });
      return function () {
        observer.disconnect();
        stage.classList.remove("in-view");
      };
    }
  }

  var size = window.ResizeObserver && new ResizeObserver(function () {
    if (track) return align();
    if (hero.offsetHeight === layout.hero) return;
    measure();
    if (!reduced.matches && window.ScrollTrigger) window.ScrollTrigger.refresh();
  });
  function configure() {
    if (swipe.matches) {
      window.removeEventListener("scroll", scroll);
      window.removeEventListener("resize", measure);
      if (size) size.disconnect();
      // Only a desktop → swipe change removes a spacer. Remember the
      // reading point before that can clamp the document's scroll offset.
      var y = window.scrollY;
      root.classList.remove("scrolling");
      startMotion();
      slides();
      if (layout && y >= layout.start - 1) {
        var top = tour.offsetTop;
        if (y > layout.start + layout.travel + 1) top += tour.offsetHeight + y - layout.end;
        if (Math.abs(top - window.scrollY) > .5) window.scrollTo(0, top);
      }
      layout = null;
    } else {
      if (track) {
        if (size) size.disconnect();
        if (observer) observer.disconnect();
        observer = slideWidth = null;
        layout = { start: tour.offsetTop, end: tour.offsetTop + tour.offsetHeight, travel: 0 };
        var box = stage.querySelector(".captions");
        captions.forEach(function (p, i) { box.append(p); p.hidden = i !== current; });
        track.replaceWith(desktop);
        track = null;
        progress = (current + .5) / labels.length;
      }
      measure();
      window.addEventListener("scroll", scroll, { passive: true });
      window.addEventListener("resize", measure);
      if (size) size.observe(hero);
      startMotion();
    }
  }
  swipe.addEventListener("change", configure);
  reduced.addEventListener("change", function () {
    if (!track) measure();
    startMotion();
  });
  configure();
})();
