// Try Peek, Boost and the Library on the page.
(function () {
  "use strict";

  var section = document.querySelector(".evening");
  if (!section) return;
  var reduced = window.matchMedia("(prefers-reduced-motion: reduce)");
  function clamp01(v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
  // a number that is one, else the fallback: nothing below ever writes NaN into a style
  function num(v, or) { return typeof v === "number" && isFinite(v) ? v : or; }

  // ── The words that stay while the scenes pass (wide screens) ──────
  // One copy of each scene's name and lines, shown at the left; the scene that crosses the middle of the screen
  // is the one named. An IntersectionObserver says so: nothing listens to scrolling, and phones (where the
  // scenes simply follow one another) never build it.
  (function () {
    var run = section.querySelector(".ev-run");
    var scenes = run ? Array.prototype.slice.call(run.querySelectorAll(".try[data-scene]")) : [];
    if (!scenes.length || !window.IntersectionObserver) return;
    var wide = window.matchMedia("(min-width: 1024px) and (min-height: 640px)");
    var say, words = [], lines = [], marks = [], seen, on = -1;
    function build() {
      say = document.createElement("div");
      say.className = "ev-say";
      var w = document.createElement("div");
      w.className = "ev-words";
      w.setAttribute("aria-hidden", "true");
      var l = document.createElement("div");
      l.className = "ev-lines";
      l.setAttribute("aria-hidden", "true");
      var m = document.createElement("nav");
      m.className = "ev-marks";
      m.setAttribute("aria-label", "Scenes");
      scenes.forEach(function (sc, i) {
        var h = sc.querySelector(".say");
        var b = document.createElement("b");
        b.textContent = h.textContent;
        w.append(b);
        words.push(b);
        var d = document.createElement("div");
        sc.querySelectorAll(".try-copy, .try-how").forEach(function (p) {
          var c = p.cloneNode(true);
          c.removeAttribute("class");
          // (a hint for script is shown here, script being here: the clone and anything hidden in it)
          c.hidden = false;
          c.querySelectorAll("[hidden]").forEach(function (x) { x.hidden = false; });
          d.append(c);
        });
        l.append(d);
        lines.push(d);
        var k = document.createElement("button");
        k.type = "button";
        k.title = h.textContent;
        k.setAttribute("aria-label", h.textContent);
        k.addEventListener("click", function () {
          sc.scrollIntoView({ behavior: reduced.matches ? "auto" : "smooth", block: "start" });
          h.focus({ preventScroll: true });
        });
        m.append(k);
        marks.push(k);
      });
      say.append(w, l, m);
      run.prepend(say);
    }
    function show(i) {
      if (i === on || i < 0) return;
      // Names roll to the next scene and back; a jump over scenes (a mark, a far scroll, the first one shown) and
      // reduced motion just change, so the names between never pass through the box.
      say.classList.toggle("is-jump", on < 0 || Math.abs(i - on) > 1 || reduced.matches);
      run.dataset.on = scenes[i].dataset.scene;
      // (only what changes is touched: a name, its lines and the two marks)
      for (var j = 0; j < scenes.length; j++) {
        var name = j === i ? "is-on" : j < i ? "is-past" : "";
        if (words[j].className !== name) words[j].className = lines[j].className = name;
        if (on < 0 || j === on || j === i) marks[j].setAttribute("aria-current", j === i ? "true" : "false");
      }
      on = i;
    }
    function start() {
      if (!say) build();
      run.classList.add("is-staged");
      // a thin band across the middle of the screen: the scene in it is the one named
      seen = new IntersectionObserver(function (entries) {
        entries.forEach(function (e) { if (e.isIntersecting) show(scenes.indexOf(e.target)); });
      }, { rootMargin: "-50% 0px -50% 0px" });
      scenes.forEach(function (sc) { seen.observe(sc); });
      if (on < 0) show(0);
    }
    function stop() {
      run.classList.remove("is-staged");
      if (seen) seen.disconnect();
      seen = null;
    }
    // a change of the motion preference changes the names in place, either way; the next roll is a real one
    reduced.addEventListener("change", function () { if (say) say.classList.add("is-jump"); });
    function fit() { if (wide.matches) start(); else stop(); }
    fit();
    wide.addEventListener("change", function () { stop(); fit(); });
  })();

  // ── Peek opens over the page it was asked from ─────────────────────
  if (HTMLElement.prototype.hasOwnProperty("popover")) {
    document.documentElement.classList.add("peek-js");
    // A Peek scrolled wholly out of view closes.
    var away = window.IntersectionObserver && new IntersectionObserver(function (entries) {
      entries.forEach(function (e) {
        if (!e.isIntersecting && e.target.matches(":popover-open")) e.target.hidePopover();
      });
    });
    var pageCard = section.querySelector(".try-peek .zn-page");
    section.querySelectorAll(".peek-link").forEach(function (link) {
      var peek = document.getElementById(link.getAttribute("popovertarget"));
      var img = peek.querySelector("img");
      var at = null; // the press in the viewport, or null for the keyboard
      var frame = 0;
      function place() {
        frame = 0;
        if (!peek.matches(":popover-open")) return;
        // Reads first, then writes: one layout per placement.
        var card = pageCard.getBoundingClientRect();
        var box = link.getBoundingClientRect();
        var vw = document.documentElement.clientWidth;
        var vh = document.documentElement.clientHeight;
        var phone = vw <= 760;
        // Zen's Glance: most of the page's width, centred on it, its own height as far as the window allows
        var w = Math.round(Math.max(260, Math.min(phone ? 420 : 880, card.width - (phone ? 16 : 64), vw - 32)));
        var ratio = img && img.naturalWidth ? img.naturalHeight / img.naturalWidth : phone ? 1120 / 720 : 1300 / 1760;
        var h = Math.round(Math.min(41 + w * ratio, card.height - (phone ? 16 : 48), vh - 32));
        var left = card.left + (card.width - w) / 2;
        var top = card.top + (card.height - h) / 2;
        left = Math.max(16, Math.min(left, vw - w - 16));
        top = Math.max(16, Math.min(top, vh - h - 16));
        var x = at ? at[0] : box.left + box.width / 2;
        var y = at ? at[1] : box.bottom;
        peek.style.width = w + "px";
        peek.style.height = h + "px";
        peek.style.left = Math.round(left + scrollX) + "px";
        peek.style.top = Math.round(top + scrollY) + "px";
        peek.style.setProperty("--ox", Math.round(Math.max(0, Math.min(w, x - left))) + "px");
        peek.style.setProperty("--oy", Math.round(Math.max(0, Math.min(h, y - top))) + "px");
        // Watched only once placed, so the first look sees it in view.
        if (away) away.observe(peek);
      }
      function later() { if (!frame) frame = requestAnimationFrame(place); }
      link.addEventListener("click", function (e) {
        // detail is 0 for Enter and Space: it grows from under the link
        at = e.detail ? [e.clientX, e.clientY] : null;
      });
      if (img) img.addEventListener("load", later);
      peek.addEventListener("beforetoggle", function (e) {
        if (e.newState === "open") later();
      });
      peek.addEventListener("toggle", function (e) {
        if (e.newState === "open") window.addEventListener("resize", later);
        else {
          window.removeEventListener("resize", later);
          if (away) away.unobserve(peek);
        }
      });
    });
  }

  // ── Boost: the site's color, Zap, and Reset (boosts.pion) ──────────
  // The page takes a Boost as Zan writes it into a site (zan_boost_policy.h, BuildBoostCss): the color
  // becomes the page's ground and picks its ink, brightness and contrast work on that color alone, Smart
  // Dark turns the page over (its pictures back again), and the faces, size and case go over its words.
  var bst = section.querySelector(".bst");
  var form = bst.querySelector(".bp");
  var mainPage = form.querySelector(".bp-main");
  var zap = form.querySelector(".bp-zap");
  var back = form.querySelector(".bp-back");
  var wipe = form.querySelector(".bp-wipe");
  var bar = form.querySelector(".bp-bar");
  var pad = form.querySelector(".bp-pad");
  var dot = pad.querySelector(".bp-dot");
  var plain = form.querySelector(".bp-plain");
  var dark = form.querySelector('[name="dark"]');
  var tune = form.querySelector('[name="tune"]');
  var light = form.querySelector('[name="light"]');
  var contrast = form.querySelector('[name="contrast"]');
  var zgo = zap.querySelector(".bp-go");
  var undo = zap.querySelector(".bp-undo");
  var reset = zap.querySelector(".bp-reset");
  var zcount = zap.querySelector(".bp-n");
  var goneList = zap.querySelector(".bp-gone");
  var name = zap.querySelector(".bp-zap-card b");
  var hint = zap.querySelector(".bp-zap-card small");
  var on = form.querySelector(".bp-on input");
  var junk = Array.prototype.slice.call(bst.querySelectorAll(".junk"));
  var gone = []; // in the order they were zapped
  var zapping = false;
  var tint = null; // [along, down] on the pad, or null for the site's own colors
  var libMine = null, libSw = null; // the Library's row for this Boost, found once it is built

  // The pad as a wheel lined up with its ring: a color's hue is its direction from the middle (each corner the
  // ring's hue there, between them in step), its strength how far out it is (boosts.pion, boost_canvas_hex).
  var HUES = [230, 320, 390, 490, 590];
  var TURNS = [-135, -45, 45, 135, 225];
  function rgbOf(a, d) {
    var dx = clamp01(a) - 0.5, dy = clamp01(d) - 0.5;
    var turn = Math.atan2(dy, dx) * 180 / Math.PI;
    if (turn < -135) turn += 360;
    var i = 0;
    while (i < 3 && turn > TURNS[i + 1]) i++;
    var hue = HUES[i] + (turn - TURNS[i]) / 90 * (HUES[i + 1] - HUES[i]);
    hue = ((hue % 360) + 360) % 360;
    var s = 0.08 + 0.92 * clamp01(Math.sqrt(dx * dx + dy * dy) / 0.5), v = 0.92;
    var f = hue / 60, k = Math.floor(f), r = f - k;
    var p = v * (1 - s), q = v * (1 - s * r), t = v * (1 - s * (1 - r));
    return [[v, t, p], [q, v, p], [p, v, t], [p, q, v], [t, p, v], [v, p, q]][k % 6].map(function (c) { return Math.round(c * 255); });
  }
  function hexOf(rgb) { return "#" + rgb.map(function (c) { return ("0" + Math.max(0, Math.min(255, c)).toString(16)).slice(-2); }).join(""); }
  function n50(el) { var v = Math.round(num(+el.value, 50)); return v < 0 ? 0 : v > 100 ? 100 : v; }

  var colorFrame = 0;
  // What the color, brightness and contrast make of the page, exactly as BuildBoostCss does.
  function paintColors() {
    colorFrame = 0;
    var tinted = !!tint;
    var lt = n50(light), ct = n50(contrast);
    bst.classList.toggle("tinted", tinted);
    dot.hidden = !tinted;
    if (tinted) {
      var c = rgbOf(tint[0], tint[1]);
      var accent = hexOf(c);
      var r = c[0], g = c[1], b = c[2], t;
      if (lt > 50) {
        t = (lt - 50) / 50 * 0.85;
        r = Math.round(c[0] + (255 - c[0]) * t); g = Math.round(c[1] + (255 - c[1]) * t); b = Math.round(c[2] + (255 - c[2]) * t);
      } else if (lt < 50) {
        t = (50 - lt) / 50 * 0.85;
        r = Math.round(c[0] * (1 - t) + 14 * t); g = Math.round(c[1] * (1 - t) + 16 * t); b = Math.round(c[2] * (1 - t) + 20 * t);
      }
      var luma = (0.2126 * r + 0.7152 * g + 0.0722 * b) / 255;
      bst.style.setProperty("--tint", accent);
      bst.style.setProperty("--tint-bg", hexOf([r, g, b]));
      bst.style.setProperty("--tint-fg", luma >= 0.52 ? "#111318" : "#f4f6fa");
      // contrast only where it is not the default, and only on a tinted page
      if (ct !== 50) bst.style.setProperty("--tint-ct", "contrast(" + (60 + Math.floor(ct * 80 / 100)) + "%)");
      else bst.style.removeProperty("--tint-ct");
      dot.style.setProperty("--a", tint[0].toFixed(3));
      dot.style.setProperty("--d", tint[1].toFixed(3));
      pad.setAttribute("aria-valuetext", accent);
    } else {
      ["--tint", "--tint-bg", "--tint-fg", "--tint-ct"].forEach(function (p) { bst.style.removeProperty(p); });
      pad.setAttribute("aria-valuetext", "Original");
    }
    // brightness and contrast work on the site's color: without one they rest
    light.disabled = contrast.disabled = !tinted;
    plain.disabled = !tinted && !dark.checked && lt === 50 && ct === 50;
  }
  function colorsSoon() { if (!colorFrame) colorFrame = requestAnimationFrame(paintColors); }
  function colors() { paintColors(); sumUp(); }

  // What the Boost changes, as the Library says it (boost_tags), and whether Reset has anything to do.
  function sumUp() {
    var n = gone.length;
    var face = form.querySelector('[name="face"]:checked');
    var size = form.querySelector('[name="size"]:checked').value;
    var kase = form.querySelector('[name="case"]:checked').value;
    var said = [];
    if (tint) said.push("Tint");
    if (dark.checked) said.push("Smart Dark");
    if (face.value) said.push(face.getAttribute("aria-label"));
    if (size !== "100") said.push(size + "%");
    if (kase) said.push(kase === "upper" ? "Uppercase" : "Lowercase");
    if (n) said.push(n === 1 ? "1 Zap" : n + " Zaps");
    wipe.disabled = !said.length && n50(light) === 50 && n50(contrast) === 50 && on.checked;
    if (libMine) libMine.textContent = said.length ? said.join(" · ") : "No changes yet";
    if (libSw) libSw.checked = on.checked;
    // a discrete change only (never a drag's frames): the Library's search sees the new words
    if (typeof sift === "function") sift();
  }
  // The pad: a drag paints once a frame; the summary changes only when the page goes from its own colors to a tint.
  function padAt(e) {
    var box = pad.getBoundingClientRect();
    var edge = 20;
    var was = !!tint;
    tint = [clamp01((e.clientX - box.left - edge) / Math.max(1, box.width - 2 * edge)), clamp01((e.clientY - box.top - edge) / Math.max(1, box.height - 2 * edge))];
    colorsSoon();
    if (!was) sumUp();
  }
  var padDrag = null;
  bst.classList.add("is-js");

  // The first screen keeps all of bridge.surf's hero in the page, whatever Text Size, face or case: the words grow
  // as asked, a word too wide for the page's width brings the hero's type down to fit it (--fit), and then, for the
  // page's height, the air between them gives way first (down to 0.3 of itself, --sp), then the type again.
  // Measured, as the lines a face or size makes cannot be known ahead; the hero is linear in --sp, so one try does.
  // Only its words need the room, with the foot it keeps at its tightest: a hero that fits as set is left alone.
  // Every length is read inside the page's zoom and relative to the hero (WebKit places zoomed boxes in their own
  // scale, and the page may be far above or below the window); widths in the boxes' own units (offset/client/scroll).
  var brSite = bst.querySelector(".br"), brHero = brSite.querySelector(".br-hero"), brPage = bst.querySelector(".zn-page");
  var brJoin = brHero.querySelector(".br-join"), brMail = brJoin.querySelector(".br-mail"), brGo = brJoin.querySelector(".br-btn");
  // how far below the hero's top its last shown word ends
  function heroEnd(top) {
    var end = 0;
    for (var el = brHero.firstElementChild; el; el = el.nextElementSibling) {
      var r = el.getBoundingClientRect();
      if (r.height) end = Math.max(end, r.bottom - top);
    }
    return end;
  }
  // how many times too wide its widest word, button or address is for the hero's column (1 or less: it fits; the
  // offset widths are whole pixels, so a box up to a pixel over its column is one sized to it)
  function heroWide() {
    var cs = getComputedStyle(brHero), js = getComputedStyle(brJoin);
    var col = brHero.clientWidth - parseFloat(cs.paddingLeft) - parseFloat(cs.paddingRight), wide = 0;
    if (!(col > 0)) return 0;
    for (var el = brHero.firstElementChild; el; el = el.nextElementSibling) {
      if (el !== brJoin && el.offsetHeight && el.offsetWidth > col + 1) wide = Math.max(wide, el.offsetWidth / col);
    }
    if (brJoin.offsetHeight) {
      var inner = brJoin.clientWidth - parseFloat(js.paddingLeft) - parseFloat(js.paddingRight);
      if (brGo.offsetWidth > inner + 1) wide = Math.max(wide, (brGo.offsetWidth + brJoin.offsetWidth - inner) / col);
      if (brMail.scrollWidth > brMail.clientWidth + 0.5) wide = Math.max(wide, brMail.scrollWidth / brMail.clientWidth * brJoin.offsetWidth / col);
    }
    return wide;
  }
  // The largest --fit in [lo, hi] at which ok() holds, by halving (a step in type can change how the lines break,
  // so no one measurement tells how far to go; ok() is taken to hold for all smaller). Never below lo: the words
  // stay readable even where the page cannot hold them.
  function largestFit(lo, hi, ok) {
    var hs = brHero.style;
    hs.setProperty("--fit", hi.toFixed(4));
    if (ok()) return hi;
    for (var i = 0; i < 9; i++) {
      var mid = (lo + hi) / 2;
      hs.setProperty("--fit", mid.toFixed(4));
      if (ok()) lo = mid; else hi = mid;
    }
    hs.setProperty("--fit", lo.toFixed(4));
    return lo;
  }
  // The site's header is one line (style.css), and gives the Boost card its room where the two meet: where its
  // logo, links and button, each at its own width, are wider than what is left between its ends, the links go,
  // as on the site's own narrow layout. (Its own units throughout, inside the page's zoom.)
  var brBar = brSite.querySelector(".br-bar");
  function fitBar() {
    brBar.classList.remove("br-tight");
    if (!brBar.offsetHeight) return;
    var cs = getComputedStyle(brBar), need = 0, n = 0;
    for (var el = brBar.firstElementChild; el; el = el.nextElementSibling) {
      if (el.offsetWidth) { need += el.offsetWidth; n++; }
    }
    need += (n - 1) * (parseFloat(cs.columnGap) || 0);
    if (need > brBar.clientWidth - parseFloat(cs.paddingLeft) - parseFloat(cs.paddingRight) + 1) brBar.classList.add("br-tight");
  }
  function fitHero() {
    fitBar();
    var hs = brHero.style, f = 1, hr, top, room, foot, full, tight;
    hs.removeProperty("--sp"); hs.removeProperty("--fit");
    if (heroWide() > 1) f = largestFit(0.4, 1, function () { return heroWide() <= 1; });
    function length() { return heroEnd(top) + foot; }
    hr = brHero.getBoundingClientRect(); top = hr.top;
    room = brSite.getBoundingClientRect().bottom - top; foot = 0.3 * (hr.bottom - top - heroEnd(top));
    full = length();
    if (!(room > 0) || full <= room) return;
    hs.setProperty("--sp", "0.3");
    tight = length();
    if (tight <= room) { hs.setProperty("--sp", (0.3 + 0.7 * (room - tight) / (full - tight)).toFixed(4)); return; }
    largestFit(Math.min(0.4, f), f, function () { return length() <= room; });
  }
  // again when the room changes (the window, the site's header zapped or back: watched), when a face's font arrives,
  // when a setting that changes its words does (face, size, case, Boost on or off), and after every zap, undo and
  // reset (from zapped(), and once a zapped word's fade has let it go). The hero itself is not watched, as this changes it.
  form.addEventListener("change", function (e) {
    var t = e.target;
    if (t.name === "face" || t.name === "size" || t.name === "case" || t.closest(".bp-on")) fitHero();
  });
  brHero.addEventListener("transitionend", function (e) { if (e.target.classList.contains("junk")) fitHero(); });
  if (document.fonts) document.fonts.addEventListener("loadingdone", fitHero);
  if (window.ResizeObserver) {
    var heroSeen = new ResizeObserver(fitHero);
    [brPage, brSite.querySelector(".br-bar")].forEach(function (el) { heroSeen.observe(el); });
  }
  pad.tabIndex = 0;
  pad.addEventListener("pointerdown", function (e) {
    if (e.button) return;
    e.preventDefault();
    pad.focus({ preventScroll: true });
    padDrag = e.pointerId;
    pad.setPointerCapture(e.pointerId);
    padAt(e);
  });
  pad.addEventListener("pointermove", function (e) { if (padDrag === e.pointerId) padAt(e); });
  ["pointerup", "pointercancel", "lostpointercapture"].forEach(function (t) {
    pad.addEventListener(t, function (e) { if (padDrag === e.pointerId) padDrag = null; });
  });
  pad.addEventListener("keydown", function (e) {
    var d = { ArrowLeft: [-1, 0], ArrowRight: [1, 0], ArrowUp: [0, -1], ArrowDown: [0, 1] }[e.key];
    if (!d || e.altKey || e.ctrlKey || e.metaKey || e.shiftKey) return;
    e.preventDefault();
    var now = tint || [0.5, 0.5];
    var was = !!tint;
    tint = [clamp01(now[0] + d[0] * 0.05), clamp01(now[1] + d[1] * 0.05)];
    colorsSoon();
    if (!was) sumUp();
  });
  plain.addEventListener("click", function () {
    tint = null;
    dark.checked = false;
    light.value = contrast.value = "50";
    colors();
    pad.focus({ preventScroll: true });
  });
  form.addEventListener("input", function (e) { if (e.target === light || e.target === contrast) colorsSoon(); });
  form.addEventListener("change", function () { colors(); });
  form.addEventListener("submit", function (e) { e.preventDefault(); });

  // The card's two pages: the Boost, and Zap
  function page(z) {
    mainPage.hidden = z;
    zap.hidden = !z;
    back.hidden = !z;
    if (!z) zaps(false);
  }
  function zaps(z) {
    zapping = z && on.checked && gone.length < junk.length;
    bst.classList.toggle("zapping", zapping);
    junk.forEach(function (j) {
      if (zapping && gone.indexOf(j) < 0) {
        j.tabIndex = 0;
        j.setAttribute("role", "button");
        j.setAttribute("aria-label", "Hide the " + j.dataset.junk);
      } else {
        j.removeAttribute("tabindex");
        j.removeAttribute("role");
        j.removeAttribute("aria-label");
      }
    });
    zgo.textContent = zapping ? "Done" : "Start";
    zgo.setAttribute("aria-label", zapping ? "Done Zapping" : "Start Zapping");
    zgo.setAttribute("aria-pressed", zapping);
    name.textContent = zapping ? "Zapping" : "Zap Elements";
    hint.textContent = zapping ? "Click to hide" : "Hide clutter";
    zgo.disabled = !on.checked || gone.length >= junk.length;
  }
  // after a zap, an undo or a reset: the count, the four latest, and the summary
  function zapped() {
    var n = gone.length;
    zcount.textContent = n === 0 ? "Nothing hidden yet" : n === 1 ? "1 element hidden" : n + " elements hidden";
    undo.disabled = reset.disabled = n === 0;
    goneList.textContent = "";
    gone.slice(-4).forEach(function (j) {
      var li = document.createElement("li");
      li.textContent = j.dataset.junk;
      goneList.appendChild(li);
    });
    sumUp();
    fitHero();
  }
  // kb: zapped from the keyboard, which then goes on to the next; a press never moves focus or the page
  function hide(j, kb) {
    if (!zapping || gone.indexOf(j) >= 0) return;
    j.classList.add("gone");
    gone.push(j);
    zapped();
    var next = junk.filter(function (k) { return gone.indexOf(k) < 0; })[0];
    zaps(!!next);
    if (kb) (next || undo).focus();
  }
  junk.forEach(function (j) {
    j.addEventListener("click", function (e) { hide(j, !e.detail); });
    j.addEventListener("keydown", function (e) {
      if (zapping && (e.key === "Enter" || e.key === " ")) { e.preventDefault(); hide(j, true); }
    });
  });
  bar.addEventListener("click", function (e) {
    page(true);
    // as the product does: opening Zap starts zapping; from the keyboard, straight to the first thing to zap
    zaps(true);
    var first = junk.filter(function (k) { return gone.indexOf(k) < 0; })[0];
    if (!e.detail && zapping && first) first.focus();
    else zgo.focus({ preventScroll: true });
  });
  back.addEventListener("click", function () { page(false); bar.focus({ preventScroll: true }); });
  zgo.addEventListener("click", function (e) {
    zaps(!zapping);
    // From the keyboard, Start goes straight to the first thing to zap.
    var first = junk.filter(function (k) { return gone.indexOf(k) < 0; })[0];
    if (zapping && !e.detail && first) first.focus();
  });
  undo.addEventListener("click", function () {
    var j = gone.pop();
    if (j) j.classList.remove("gone");
    zapped();
    zaps(zapping);
    if (!gone.length) zgo.focus({ preventScroll: true });
  });
  reset.addEventListener("click", function () {
    gone.forEach(function (j) { j.classList.remove("gone"); });
    gone = [];
    zapped();
    zaps(zapping);
    zgo.focus({ preventScroll: true });
  });
  // Reset Boost: back to the site as it comes
  wipe.addEventListener("click", function () {
    gone.forEach(function (j) { j.classList.remove("gone"); });
    gone = [];
    tint = null;
    dark.checked = tune.checked = false;
    light.value = contrast.value = "50";
    form.querySelector('[name="face"][value=""]').checked = true;
    form.querySelector("#bs-100").checked = true;
    form.querySelector("#bc-0").checked = true;
    on.checked = true;
    page(false);
    zapped();
    colors();
    pad.focus({ preventScroll: true });
  });
  on.addEventListener("change", function () { zaps(false); });
  bst.addEventListener("keydown", function (e) {
    if (e.key !== "Escape") return;
    if (zapping) { zaps(false); zgo.focus({ preventScroll: true }); }
    else if (!zap.hidden) { page(false); bar.focus({ preventScroll: true }); }
  });
  bar.hidden = wipe.hidden = false;

  // ── The Library: the shown section's list, as the search leaves it ─
  // (sift is the Boost demo's too: told() calls it when the Library's Boost row changes)
  var lib = section.querySelector(".lib");
  var find = lib.querySelector(".lib-find");
  var q = find.querySelector("input");
  var none = lib.querySelector(".lib-none");
  var secs = { downloads: "Downloads", spaces: "Spaces", boosts: "Boosts", archive: "Archived Tabs" };
  var empty = { downloads: "No downloads yet", spaces: "No Spaces", boosts: "No Boosts yet", archive: "No archived tabs" };
  function sift() {
    var sec = lib.querySelector(".lib-secs input:checked").value;
    var t = q.value.trim().toLowerCase();
    var n = 0;
    lib.querySelectorAll('.lib-list[data-sec="' + sec + '"] .lib-t').forEach(function (row) {
      // a download by its name; the rest by name or second line (library_view.pion's zan_lib_keys)
      var words = sec === "downloads" ? row.firstChild.textContent : row.firstChild.textContent + "\n" + row.lastChild.textContent;
      var li = row.parentNode;
      li.hidden = t !== "" && words.toLowerCase().indexOf(t) < 0;
      if (!li.hidden) n++;
    });
    q.placeholder = "Search " + secs[sec] + "…";
    none.textContent = n ? "" : t ? "No results for “" + q.value.trim() + "”" : empty[sec];
  }
  q.addEventListener("input", sift);
  // another section starts a new search
  lib.querySelector(".lib-secs").addEventListener("change", function () { q.value = ""; sift(); });
  q.addEventListener("keydown", function (e) {
    if (e.key === "Escape" && q.value) { e.preventDefault(); q.value = ""; sift(); }
  });
  find.hidden = false;

  // The Library's row for this Boost: its words and its switch are the Boost card's, found once.
  libMine = section.querySelector('.lib-list[data-sec="boosts"] .lib-mine');
  libSw = section.querySelector('.lib-list[data-sec="boosts"] .lib-sw');
  if (libSw) libSw.addEventListener("change", function () {
    if (on.checked === libSw.checked) return;
    on.checked = libSw.checked;
    zaps(false);
    colors();
  });
  section.querySelectorAll(".js-how").forEach(function (el) { el.hidden = false; });
  zapped();
  paintColors();
  zaps(false);
})();
