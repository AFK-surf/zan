// Try Peek on the page.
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

  section.querySelectorAll(".js-how").forEach(function (el) { el.hidden = false; });
})();
