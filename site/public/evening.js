// The evening: try Peek, a Boost and a Space theme in place, on real pages from comma.surf and bridge.surf;
// then the Library and the Arc import.
// Without this file the section still reads: the posts still open their Peek (popover), a Boost's dark mode,
// faces, size and case and the Space's appearance still switch in CSS, and the Library's sections too.
// It adds placement, the color pad and its sliders, Zap, dragging, the theme's buttons, the Library's search
// and the import demo.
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

  // ── A Space's colors (space_theme.pion) ────────────────────────────
  // A point's place on the wheel is its color: round it is the hue, out from the middle the depth. The points move
  // linked, keeping their angles to one another. What is drawn is written as custom properties on the scene; nothing
  // is read back from the computed style.
  var theme = section.querySelector(".try-theme");
  var win = theme.querySelector(".zn-theme");
  var canvas = theme.querySelector(".canvas");
  var handles = Array.prototype.slice.call(canvas.querySelectorAll(".handle"));
  var TURN = 2 * Math.PI;
  // each point as [hue, how far out], as the app lists them
  var PRESETS = [
    ["Paper", [[0.1, 0.09]]],
    ["Blossom", [[0.93, 0.44]]],
    ["Plum", [[0.83, 0.68]]],
    ["Coral", [[0.99, 0.56]]],
    ["Tangerine", [[0.06, 0.54]]],
    ["Sunlight", [[0.13, 0.44]]],
    ["Mint", [[0.42, 0.5]]],
    ["Sky", [[0.55, 0.48]]],
    ["Dusk", [[0.66, 0.86]]],
    ["Sunset", [[0.06, 0.52], [0.94, 0.46], [0.78, 0.68]]],
    ["Aurora", [[0.4, 0.58], [0.5, 0.5], [0.75, 0.64]]],
    ["Lagoon", [[0.5, 0.44], [0.6, 0.62]]],
    ["Peach", [[0.05, 0.32], [0.95, 0.32]]],
    ["Midnight", [[0.62, 0.92], [0.72, 0.86]]]
  ].map(function (p) { return { name: p[0], points: p[1].map(function (q) { return fromPolar(q[0] * TURN, q[1]); }) }; });
  var PER_PAGE = 9;
  // it starts with a sky blue and the two colors + brings to it, as poster.css has them
  var points = [[0.55, 0.6], [0.55 + 150 / 360, 0.6], [0.55 + 210 / 360, 0.6]].map(function (q) { return fromPolar(q[0] * TURN, q[1]); });
  var harmony = []; // each point's angle from the first
  var intensity = 0.7;
  var paint = 0;
  var drag = null; // { box, id, i, dx, dy, link } while a pointer holds a handle
  var pressed = false;
  var shelf = 0; // which nine themes show
  var count = theme.querySelector(".st-count");
  var less = theme.querySelector(".st-less");
  var more = theme.querySelector(".st-more");
  var row = theme.querySelector(".st-row");
  var prev = theme.querySelector(".st-prev");
  var next = theme.querySelector(".st-next");
  var swatches = theme.querySelector(".st-swatches");
  var dials = theme.querySelector(".st-dials");

  function wrap(a) { return a - TURN * Math.round(a / TURN); }
  function polar(p) { var x = (p[0] - 0.5) * 2, y = (p[1] - 0.5) * 2; return [Math.atan2(y, x), Math.sqrt(x * x + y * y)]; }
  function fromPolar(a, r) { return [0.5 + 0.5 * r * Math.cos(a), 0.5 + 0.5 * r * Math.sin(a)]; }
  function pct(v) { return Math.round(v * 100) + "%"; }

  // Colors are [red, green, blue], each 0 to 1.
  function rgb(h, s, l) {
    function f(n) { var k = (n + h * 12) % 12; return l - s * Math.min(l, 1 - l) * Math.max(-1, Math.min(k - 3, 9 - k, 1)); }
    return [f(0), f(8), f(4)];
  }
  function mix(a, b, t) { return a.map(function (v, i) { return v + (b[i] - v) * t; }); }
  function css(c) { return "rgb(" + c.map(function (v) { return Math.round(v * 255); }).join(" ") + ")"; }
  function lum(c) {
    var k = c.map(function (v) { return v <= 0.04045 ? v / 12.92 : Math.pow((v + 0.055) / 1.055, 2.4); });
    return 0.2126 * k[0] + 0.7152 * k[1] + 0.0722 * k[2];
  }
  function ratio(a, b) { var x = lum(a), y = lum(b); return (Math.max(x, y) + 0.05) / (Math.min(x, y) + 0.05); }
  function hsl(p) {
    var q = polar(p), h = q[0] / TURN, r = Math.min(1, q[1]);
    return [h < 0 ? h + 1 : h, r < 0.22 ? 0.74 * r / 0.22 : 0.74, 0.92 - 0.48 * r];
  }
  function colorOf(p) { var c = hsl(p); return rgb(c[0], c[1], c[2]); }
  // The frame takes some of a color, held back until the words on it (and on a selected row's wash) read at 4.5:1.
  var LIGHT = { paper: 235 / 255, full: 0.64, ink: [85 / 255, 86 / 255, 91 / 255], wash: [14 / 255, 22 / 255, 30 / 255], by: 0.08, step: 0.02 };
  var DARK = { paper: 27 / 255, full: 0.78, ink: [199 / 255, 199 / 255, 204 / 255], wash: [198 / 255, 207 / 255, 216 / 255], by: 0.22, step: -0.02 };
  function frameOf(p, m) {
    var c = hsl(p), paper = [m.paper, m.paper, m.paper], t = intensity * m.full, l = c[2], s = c[1], out;
    if (m === DARK) { l = Math.min(l, 0.36); s *= 0.8; }
    function reads() { return ratio(m.ink, out) >= 4.5 && ratio(m.ink, mix(out, m.wash, m.by)) >= 4.5; }
    out = mix(paper, rgb(c[0], s, l), t);
    while (!reads() && l > 0.14 && l < 0.94) { l += m.step; out = mix(paper, rgb(c[0], s, l), t); }
    while (!reads() && t > 0) { t -= 0.01; out = mix(paper, rgb(c[0], s, l), Math.max(0, t)); }
    return css(out);
  }

  function flush() {
    paint = 0;
    points.forEach(function (p, i) {
      var n = i + 1, q = polar(p), c = hsl(p);
      theme.style.setProperty("--x" + n, p[0].toFixed(4));
      theme.style.setProperty("--y" + n, p[1].toFixed(4));
      theme.style.setProperty("--c" + n, css(colorOf(p)));
      theme.style.setProperty("--l" + n, frameOf(p, LIGHT));
      theme.style.setProperty("--d" + n, frameOf(p, DARK));
      handles[i].setAttribute("aria-valuenow", Math.round(c[0] * 100));
      handles[i].setAttribute("aria-valuetext", "Hue " + pct(c[0]) + ", depth " + pct(Math.min(1, q[1])));
    });
  }
  function repaint() { if (!paint) paint = requestAnimationFrame(flush); }

  // The words over the scene's ground (the Space's colors) stay legible: cream where the ground behind them is deep,
  // ink where it is light. The ground at the left is the first color, with the second rising from the lower left
  // when there are three.
  var runEl = section.querySelector(".ev-run");
  function ink() {
    var c = colorOf(points[0]);
    if (points.length === 3) c = mix(c, colorOf(points[1]), 0.35);
    var word = lum(c) < 0.24 ? "light" : "dark";
    if (theme.dataset.ink !== word) theme.dataset.ink = word;
    if (runEl && runEl.dataset.ink !== word) runEl.dataset.ink = word;
  }
  // A button that has just gone out of use hands the focus to its other half.
  function able(b, on, other) {
    var had = !on && document.activeElement === b;
    b.disabled = !on;
    if (had) other.focus({ preventScroll: true });
  }
  // the points as they now stand; `kept` when only their places changed, and their angles are still the same
  function put(list, kept) {
    points = list;
    if (!kept) harmony = points.map(function (p) { return wrap(polar(p)[0] - polar(points[0])[0]); });
    win.dataset.n = points.length;
    handles.forEach(function (h, j) { h.hidden = j >= points.length; });
    less.disabled = more.disabled = false;
    able(less, points.length > 1, more);
    able(more, points.length < 3, less);
    swatches.querySelectorAll(".st-sw").forEach(function (b, k) {
      var p = PRESETS[k].points;
      b.setAttribute("aria-pressed", p.length === points.length && p.every(function (q, j) { return Math.abs(q[0] - points[j][0]) < 0.0005 && Math.abs(q[1] - points[j][1]) < 0.0005; }));
    });
    ink();
    repaint();
  }

  // Moving one point moves the others with it: each keeps its angle to it, and goes out or in as it does.
  function link(i) {
    var ps = points.map(polar), rel = harmony.map(function (a) { return wrap(a - harmony[i]); });
    var ref = ps[i][0];
    if (ps[i][1] < 1e-4) {
      ref = 0;
      ps.reduce(function (best, p, j) { if (p[1] < best) return best; ref = wrap(p[0] - rel[j]); return p[1]; }, 1e-4);
    }
    return { i: i, rel: rel, from: ps.map(function (p) { return p[1]; }), at: ps.map(function (p, j) { return p[1] < 1e-4 ? wrap(ref + rel[j]) : p[0]; }), last: points[i], ref: ref };
  }
  function move(k, x, y) {
    var q = polar([num(x, k.last[0]), num(y, k.last[1])]), r = Math.min(1, q[1]);
    if (r >= 1e-4) k.ref = q[0];
    var to = fromPolar(k.ref, r);
    var ds = 2 * Math.sqrt(Math.pow(to[0] - k.last[0], 2) + Math.pow(to[1] - k.last[1], 2));
    if (ds < 1e-6) return;
    // near the middle a small move is a big turn: the others follow round no faster than this
    var reach = (2 + 8 * clamp01(r / 0.1)) * ds;
    k.last = to;
    put(points.map(function (p, j) {
      if (j === k.i) { k.at[j] = k.ref; return to; }
      var by = k.from[k.i] < 1e-4 ? 1 : Math.min(2, k.from[j] / k.from[k.i]);
      var rj = clamp01(k.from[j] + by * (r - k.from[k.i]));
      var turn = wrap(k.ref + k.rel[j] - k.at[j]), most = reach / Math.max(rj, 1e-4);
      k.at[j] = wrap(k.at[j] + (rj < 1e-4 ? turn : Math.max(-most, Math.min(most, turn))));
      return fromPolar(k.at[j], rj);
    }), true);
  }
  function add() {
    var p = polar(points[0]), r = p[1] < 0.12 ? 0.45 : p[1];
    put([points[0]].concat((points.length === 1 ? [180] : [150, 210]).map(function (d) { return fromPolar(p[0] + d * TURN / 360, r); })));
  }
  function remove(i) {
    var left = points.filter(function (_, j) { return j !== i; });
    if (left.length === 2) {
      var p = polar(left[0]), r = polar(left[1])[1];
      left[1] = fromPolar(p[0] + Math.PI, p[1] >= 0.12 ? p[1] : r >= 0.12 ? r : 0.45);
    }
    put(left);
  }

  canvas.classList.add("is-js");
  handles.forEach(function (h, i) {
    h.tabIndex = 0;
    h.setAttribute("role", "slider");
    h.setAttribute("aria-label", "Color " + (i + 1));
    h.setAttribute("aria-valuemin", 0);
    h.setAttribute("aria-valuemax", 100);
    h.addEventListener("keydown", function (e) {
      if (e.altKey || e.ctrlKey || e.metaKey || e.shiftKey) return;
      var d = { ArrowLeft: [-1, 0], ArrowRight: [1, 0], ArrowUp: [0, -1], ArrowDown: [0, 1] }[e.key];
      if (d) move(link(i), points[i][0] + d[0] * 0.02, points[i][1] + d[1] * 0.02);
      else if ((e.key === "Backspace" || e.key === "Delete") && i > 0) { remove(i); handles[i - 1].focus({ preventScroll: true }); }
      else return;
      e.preventDefault();
    });
  });
  PRESETS.forEach(function (p) {
    var b = document.createElement("button");
    b.type = "button";
    b.className = "st-sw";
    b.title = p.name;
    b.setAttribute("aria-label", "Theme " + p.name);
    var dot = document.createElement("i"), c = p.points.map(function (q) { return css(colorOf(q)); }), last = c[c.length - 1];
    dot.style.setProperty("--sw", (c.length > 2 ? "linear-gradient(transparent, " + c[1] + "), " : "") + (c.length > 1 ? "linear-gradient(90deg, transparent, " + last + "), " : "") + c[0]);
    b.appendChild(dot);
    b.addEventListener("click", function () { put(p.points.slice()); });
    swatches.appendChild(b);
  });
  function turnTo(n) {
    shelf = n;
    swatches.querySelectorAll(".st-sw").forEach(function (b, k) { b.hidden = Math.floor(k / PER_PAGE) !== shelf; });
    prev.disabled = next.disabled = false;
    able(prev, shelf > 0, next);
    able(next, (shelf + 1) * PER_PAGE < PRESETS.length, prev);
  }
  prev.addEventListener("click", function () { turnTo(shelf - 1); });
  next.addEventListener("click", function () { turnTo(shelf + 1); });
  less.addEventListener("click", function () { if (points.length > 1) remove(points.length - 1); });
  more.addEventListener("click", function () { if (points.length < 3) add(); });

  // Intensity: the wave stands taller as it goes up.
  var wave = dials.querySelector(".st-wave"), strength = wave.querySelector("input");
  function sayIntensity() {
    intensity = clamp01(num(+strength.value / 100, 0));
    var d = "";
    for (var i = 0; i <= 140; i++) d += (i ? "L" : "M") + (8 + 208 * i / 140).toFixed(2) + " " + (32 - (2.2 + 3.2 * intensity) * Math.sin(i / 140 * 6.5 * TURN)).toFixed(2);
    wave.querySelectorAll("path").forEach(function (p) { p.setAttribute("d", d); });
    theme.style.setProperty("--int", intensity.toFixed(2));
    repaint();
  }
  strength.addEventListener("input", sayIntensity);

  // Grain: turned round the dial. The range under it has the keys and what is read out.
  var dial = dials.querySelector(".st-dial"), grain = dial.querySelector("input"), SWEEP = 342 / 360 * TURN;
  for (var g = 0; g < 20; g++) {
    var tick = document.createElementNS("http://www.w3.org/2000/svg", "circle");
    tick.setAttribute("cx", (36 + 31 * Math.sin(g * TURN / 20)).toFixed(2));
    tick.setAttribute("cy", (36 - 31 * Math.cos(g * TURN / 20)).toFixed(2));
    tick.setAttribute("r", 2.25);
    dial.querySelector("svg").appendChild(tick);
  }
  function sayGrain() {
    var v = clamp01(num(+grain.value / 100, 0));
    theme.style.setProperty("--grain", v.toFixed(2));
    dial.querySelectorAll("circle").forEach(function (t, i) { t.classList.toggle("is-lit", v > 0 && i / 19 <= v + 1e-4); });
  }
  function setGrain(v) { grain.value = Math.round(clamp01(v) * 100); sayGrain(); }
  grain.addEventListener("input", sayGrain);
  var turning = null; // { id, a, v, box } while a pointer turns it
  function angle(e) {
    var x = e.clientX - turning.box.left - turning.box.width / 2, y = e.clientY - turning.box.top - turning.box.height / 2;
    return x * x + y * y > 4 ? Math.atan2(x, -y) : null;
  }
  dial.addEventListener("pointerdown", function (e) {
    if (e.button || turning) return;
    e.preventDefault();
    grain.focus({ preventScroll: true, focusVisible: false });
    dial.setPointerCapture(e.pointerId);
    turning = { id: e.pointerId, a: null, v: +grain.value / 100, box: dial.getBoundingClientRect() };
    turned(e);
  });
  function turned(e) {
    if (!turning || e.pointerId !== turning.id) return;
    var a = angle(e);
    if (a === null) return;
    // across twelve o'clock it stays at the end it came to
    if (turning.a !== null) turning.v += wrap(a - turning.a) / SWEEP;
    else { var cw = a < 0 ? a + TURN : a; turning.v = cw > SWEEP ? (turning.v >= 0.5 ? 1 : 0) : cw / SWEEP; }
    turning.a = a;
    setGrain(turning.v);
  }
  function let_go(e) { if (turning && e.pointerId === turning.id) turning = null; }
  dial.addEventListener("pointermove", turned);
  ["pointerup", "pointercancel", "lostpointercapture"].forEach(function (t) { dial.addEventListener(t, let_go); });

  sayIntensity();
  sayGrain();
  turnTo(0);
  put(points);
  cancelAnimationFrame(paint);
  flush();
  count.hidden = row.hidden = dials.hidden = false;

  // A press on a handle takes it where it is held; one on the open canvas (a mouse's) takes the handle beside it, or
  // brings the first one there. A finger on the open canvas still scrolls the page, and a tap brings the first one.
  function place(box, e, dx, dy) {
    var w = 2 * parseFloat(getComputedStyle(canvas).getPropertyValue("--wheel"));
    return [0.5 + (e.clientX + dx - box.left - box.width / 2) / w, 0.5 + (e.clientY + dy - box.top - box.height / 2) / w];
  }
  canvas.addEventListener("pointerdown", function (e) {
    pressed = false;
    if (e.button || drag || e.target.closest(".st-modes, .st-count")) return;
    var i = handles.indexOf(e.target), near = 26;
    if (i < 0 && e.pointerType !== "mouse") return;
    e.preventDefault();
    var mids = handles.map(function (h) { var b = h.getBoundingClientRect(); return [b.left + b.width / 2 - e.clientX, b.top + b.height / 2 - e.clientY]; });
    if (i < 0) points.forEach(function (_, j) { var d = Math.hypot(mids[j][0], mids[j][1]); if (d <= near) { near = d; i = j; } });
    var open = i < 0;
    if (open) i = 0;
    handles[i].focus({ preventScroll: true, focusVisible: false });
    drag = { box: canvas.getBoundingClientRect(), id: e.pointerId, dx: open ? 0 : mids[i][0], dy: open ? 0 : mids[i][1], link: link(i) };
    pressed = true;
    canvas.setPointerCapture(e.pointerId);
    canvas.classList.add("is-dragging");
    if (open) held(e);
  });
  function held(e) {
    if (!drag || e.pointerId !== drag.id) return;
    var p = place(drag.box, e, drag.dx, drag.dy);
    move(drag.link, p[0], p[1]);
  }
  function end(e) {
    if (!drag || e.pointerId !== drag.id) return;
    drag = null;
    canvas.classList.remove("is-dragging");
  }
  canvas.addEventListener("pointermove", held);
  canvas.addEventListener("pointerup", end);
  canvas.addEventListener("pointercancel", end);
  canvas.addEventListener("lostpointercapture", end);
  canvas.addEventListener("click", function (e) {
    if (pressed) { pressed = false; return; }
    if (e.target !== canvas || !e.detail) return;
    var p = place(canvas.getBoundingClientRect(), e, 0, 0);
    move(link(0), p[0], p[1]);
  });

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
  var cardBelow = window.matchMedia("(max-width: 599px)");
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
    var sr = brSite.getBoundingClientRect();
    room = sr.bottom - top; foot = 0.3 * (hr.bottom - top - heroEnd(top));
    // on a phone the card floats over the page's foot (poster.css): the page's room ends 8 above the card. The
    // card is outside the page's zoom, so what it covers is taken as a share of the page's height, in either scale.
    if (cardBelow.matches) {
      var pr = brPage.getBoundingClientRect(), fr = form.getBoundingClientRect();
      if (pr.height > 0 && fr.top < pr.bottom) room -= (pr.bottom - fr.top + 8) / pr.height * sr.height;
    }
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

  // ── Import from Arc, as a demo on this page (arc_import.pion's steps; nothing is read) ──
  // (its own scope: the evening's other demos keep their names)
  (function () {
    var arc = section.querySelector(".arc");
    var pages = {};
    arc.querySelectorAll(".arc-page").forEach(function (p) { pages[p.dataset.step] = p; });
    var picks = Array.prototype.slice.call(pages.pick.querySelectorAll("input"));
    var pickGo = pages.pick.querySelector(".arc-next");
    var runGo = pages.import.querySelector(".arc-next");
    var runBack = pages.import.querySelector(".arc-back");
    var restart = arc.querySelector(".arc-x");
    var stage = arc.closest(".arc-stage");
    var again = stage && stage.querySelector(".arc-again");
    var homeBar = stage && stage.querySelector(".arc-home");
    var came = stage && stage.querySelector(".arc-came");
    var status = pages.import.querySelector(".arc-status");
    var timer;
    // The picture: a token for each kind, round the Arc mark while it is in Arc (in line if it is not picked), and
    // flown down to the Zan cat as it comes over, to a place kept for it (in line until it is there).
    var toks = {};
    arc.querySelectorAll(".arc-tok").forEach(function (t) { toks[t.dataset.key] = { el: t, x: 0, y: 0, s: 1 }; });
    var slotLayer = arc.querySelector(".arc-slots");
    var order = picks.map(function (b) { return b.value; });
    var landed = {}, skipped = {};
    function ringAt(key) {
      var a = (-90 + order.indexOf(key) * 360 / order.length) * Math.PI / 180;
      return [232 + 54 * Math.cos(a), 100 + 54 * Math.sin(a)];
    }
    // places on a ring above the cat, the first nearest the way in, going round to its left
    function slotAt(n) {
      var a = (342 - n * 25) * Math.PI / 180;
      return [150 + 86 * Math.cos(a), 352 + 86 * Math.sin(a)];
    }
    function wanted() { return order.filter(function (k) { return picked(k); }); }
    function put(key, x, y, s) {
      var t = toks[key];
      t.x = x; t.y = y; t.s = s || 1;
      t.el.style.transform = "translate(" + x + "px," + y + "px) scale(" + t.s + ")";
    }
    function draw() {
      var want = wanted();
      slotLayer.textContent = "";
      want.forEach(function (k, n) {
        var p = slotAt(n);
        var c = document.createElementNS("http://www.w3.org/2000/svg", "circle");
        c.setAttribute("cx", p[0].toFixed(1)); c.setAttribute("cy", p[1].toFixed(1)); c.setAttribute("r", "15");
        slotLayer.append(c);
      });
      order.forEach(function (k) {
        var t = toks[k];
        t.el.getAnimations().forEach(function (an) { an.cancel(); });
        t.el.classList.toggle("is-ask", arc.dataset.step === "keychain" && k === "passwords");
        if (landed[k]) { var p = slotAt(want.indexOf(k)); put(k, p[0], p[1]); t.el.classList.add("is-on"); return; }
        if (arc.dataset.step === "keychain" && k === "passwords") { put(k, 240, 216, 1.5); t.el.classList.add("is-on"); return; }
        var r = ringAt(k);
        put(k, r[0], r[1]);
        // picked and still to come: solid at Arc's side; not picked: only its outline
        t.el.classList.toggle("is-on", picked(k) && !skipped[k]);
      });
    }
    // down the way from where it is to its place, in the time the import gives the kind
    function fly(key, ms) {
      var t = toks[key];
      var want = wanted();
      var to = slotAt(want.indexOf(key));
      var x0 = t.x, y0 = t.y, s0 = t.s;
      var c1 = [244, 206], c2 = [to[0] + 70, to[1] - 60];
      put(key, to[0], to[1]);
      if (!ms) return;
      var frames = [];
      for (var i = 0; i <= 16; i++) {
        var u = i / 16, v = 1 - u;
        var x = v * v * v * x0 + 3 * v * v * u * c1[0] + 3 * v * u * u * c2[0] + u * u * u * to[0];
        var y = v * v * v * y0 + 3 * v * v * u * c1[1] + 3 * v * u * u * c2[1] + u * u * u * to[1];
        frames.push({ transform: "translate(" + x.toFixed(2) + "px," + y.toFixed(2) + "px) scale(" + (s0 + (1 - s0) * u).toFixed(3) + ")" });
      }
      t.el.animate(frames, { duration: ms, easing: "cubic-bezier(.65, 0, .35, 1)" });
    }
    // What the demo's Arc holds, in arc_summary's order ("most" 5 named, then "and more").
    var held = [["spaces", 4, "Space"], ["spaces", 37, "tab"], ["favorites", 8, "Favorite"], ["bookmarks", 212, "bookmark"],
      ["history", 18406, "history item"], ["passwords", 96, "password"], ["archive", 38, "archived tab"], ["archive", 6, "setting"],
      ["extras", 3, "Boost"], ["extras", 2, "Air Traffic Control rule"]];
    function plural(n, one) { return n.toLocaleString("en-US") + " " + one + (n === 1 ? "" : "s"); }
    function picked(key) { return picks.some(function (b) { return b.value === key && b.checked; }); }
    function go(step, keys) {
      clearTimeout(timer);
      arc.dataset.step = step;
      for (var k in pages) pages[k].hidden = k !== step;
      if (step !== "import") delete arc.dataset.busy;
      // back at the start the window behind is empty again
      if (step === "pick") status.textContent = "";
      // (× only once past the first step, and not while it writes: it starts over)
      restart.hidden = step === "pick" || arc.dataset.busy !== undefined;
      if (step === "pick") { landed = {}; skipped = {}; }
      draw();
      if (step === "pick") {
        pickGo.disabled = !picks.some(function (b) { return b.checked; });
        pickGo.firstChild.textContent = picked("passwords") ? "Continue" : "Import";
      }
      // Return presses the step's way on, as in Zan: it takes the focus once the person is in the window.
      var main = pages[step].querySelector(".arc-next:not([hidden])");
      if (keys && main) main.focus({ preventScroll: true });
    }
    function run(skipPasswords, keys) {
      status.textContent = "";
      var rows = [];
      picks.forEach(function (b) {
        if (!b.checked) return;
        var pill = b.closest(".arc-pill").cloneNode(true);
        var box = pill.querySelector("input");
        var line = pill.querySelector("small");
        var mark = pill.querySelector(".arc-box");
        var span = document.createElement("span");
        span.className = "arc-pill";
        span.dataset.word = "";
        span.append(pill.querySelector(".ag"), pill.querySelector(".arc-two"));
        span.dataset.value = line.textContent;
        span.dataset.key = box.value;
        line.textContent = "";
        mark.remove();
        status.append(span);
        rows.push(span);
      });
      pages["import"].querySelector(".arc-run-title").textContent = "Importing from Arc";
      pages["import"].querySelector(".arc-run-line").textContent = "Hold on while your data comes over.";
      runGo.hidden = true;
      runBack.hidden = true;
      arc.dataset.busy = "";
      go("import", keys);
      // (while it writes there is no button: the focus waits on the step's title, inside the window)
      if (keys) pages["import"].querySelector(".arc-run-title").focus({ preventScroll: true });
      var i = 0;
      var step = reduced.matches ? 0 : 420;
      function say(row, word) {
        row.dataset.word = word;
        var line = row.querySelector("small");
        var end = row.querySelector(".arc-spin, .arc-ok");
        if (end) end.remove();
        var key = row.dataset.key;
        toks[key].el.classList.remove("is-ask");
        if (word === "running") {
          if (!(skipPasswords && key === "passwords")) fly(key, Math.max(0, step - 40));
          line.textContent = "";
          var spin = document.createElement("i");
          spin.className = "arc-spin";
          row.append(spin);
        } else if (word === "skipped") {
          // (it goes back to Arc: its place in Zan stays empty)
          var r = ringAt(key);
          put(key, r[0], r[1]);
          skipped[key] = true;
          toks[key].el.classList.remove("is-on");
          line.textContent = "Skipped";
        } else {
          landed[key] = true;
          toks[key].el.classList.add("is-on");
          line.textContent = row.dataset.value;
          var ok = document.createElementNS("http://www.w3.org/2000/svg", "svg");
          ok.setAttribute("class", "ag arc-ok");
          var use = document.createElementNS("http://www.w3.org/2000/svg", "use");
          use.setAttribute("href", "#ar-check");
          ok.append(use);
          row.append(ok);
        }
      }
      function next() {
        if (i > 0) say(rows[i - 1], skipPasswords && rows[i - 1].dataset.key === "passwords" ? "skipped" : "done");
        if (i < rows.length) {
          say(rows[i], "running");
          i++;
          timer = setTimeout(next, step);
          return;
        }
        delete arc.dataset.busy;
        restart.hidden = false;
        // how it ended (arc_outcome): all of it, some of it, none of it
        var came = rows.filter(function (r) { return r.dataset.word === "done"; }).length;
        var ended = came === rows.length ? 0 : came ? 1 : 2;
        pages["import"].querySelector(".arc-run-title").textContent =
          ["Import complete", "Some of it didn’t come over", "Nothing came over"][ended];
        pages["import"].querySelector(".arc-run-line").textContent = [
          "Everything you picked is in Zan now.",
          "What came over is in Zan; the kinds marked were not brought over. Importing again adds no copies.",
          "Passwords were skipped, so nothing was brought over. Go back to pick what to bring over."][ended];
        runGo.hidden = ended === 2;
        runBack.hidden = ended !== 2;
        var parts = held.filter(function (h) { return picked(h[0]) && !(skipPasswords && h[0] === "passwords"); });
        var named = parts.slice(0, 5).map(function (h) { return plural(h[1], h[2]); }).join(" · ");
        pages.done.querySelector(".arc-done-line").textContent =
          "Imported " + named + (parts.length > 5 ? " and more" : "") + "." + (skipPasswords && picked("passwords") ? " Passwords skipped." : "");
        // (the focus moves on only if it is still in the window: never pulled back from elsewhere)
        if (keys && arc.contains(document.activeElement)) (ended === 2 ? runBack : runGo).focus({ preventScroll: true });
      }
      timer = setTimeout(next, step ? 300 : 0);
    }
    arc.addEventListener("change", function () { go("pick"); });
    arc.addEventListener("click", function (e) {
      var b = e.target.closest("button");
      if (!b || b.disabled) return;
      var keys = !e.detail;
      var step = arc.dataset.step;
      if (b.classList.contains("arc-x") || b.classList.contains("arc-back")) return go("pick", keys);
      if (b.classList.contains("arc-skip")) return run(true, keys);
      if (step === "pick") return picked("passwords") ? go("keychain", keys) : run(false, keys);
      if (step === "keychain") return run(false, keys);
      if (step === "import") return go("done", keys);
      if (step === "done") return home(keys);
    });
    // Get started: the dialog goes, and the window it filled is Zan as it now is
    function home(keys) {
      if (!stage || !homeBar) return go("pick", keys);
      stage.classList.add("is-home");
      arc.inert = true;
      came.textContent = pages.done.querySelector(".arc-done-line").textContent;
      homeBar.hidden = false;
      if (keys) again.focus({ preventScroll: true });
    }
    if (again) again.addEventListener("click", function (e) {
      stage.classList.remove("is-home");
      arc.inert = false;
      homeBar.hidden = true;
      came.textContent = "";
      go("pick", !e.detail);
      if (!e.detail) { var first = pages.pick.querySelector("input"); if (first) first.focus({ preventScroll: true }); }
    });
    arc.addEventListener("keydown", function (e) {
      if (e.key === "Escape" && arc.dataset.busy === undefined && arc.dataset.step !== "pick") { e.preventDefault(); go("pick", true); }
    });
    go("pick");
  })();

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
      var li = row.parentNode;
      var words = row.firstChild.textContent + (sec === "downloads" ? "." + li.querySelector(".lt-file b").textContent : "\n" + row.lastChild.textContent);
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
