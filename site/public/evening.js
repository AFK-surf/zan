// The evening: try Peek, a Space theme and the Arc import in place.
// Without this file the section still reads, and the links still open
// their Peek (popover). It adds placement, dragging and the import demo.
(function () {
  "use strict";

  var section = document.querySelector(".evening");
  if (!section) return;
  var reduced = window.matchMedia("(prefers-reduced-motion: reduce)");

  // ── Peek opens where it was asked for ──────────────────────────────
  if (HTMLElement.prototype.hasOwnProperty("popover")) {
    document.documentElement.classList.add("peek-js");
    // A Peek scrolled wholly out of view closes, and takes its backdrop with it.
    var away = window.IntersectionObserver && new IntersectionObserver(function (entries) {
      entries.forEach(function (e) {
        if (!e.isIntersecting && e.target.matches(":popover-open")) e.target.hidePopover();
      });
    });
    section.querySelectorAll(".peek-link").forEach(function (link) {
      var peek = document.getElementById(link.getAttribute("popovertarget"));
      var at = null; // the press in the link's own box, or null for the keyboard
      var frame = 0;
      function place() {
        frame = 0;
        if (!peek.matches(":popover-open")) return;
        // Reads first, then writes: one layout per placement.
        var box = link.getBoundingClientRect();
        var w = peek.offsetWidth;
        var h = peek.offsetHeight;
        var vw = document.documentElement.clientWidth;
        var vh = document.documentElement.clientHeight;
        var x = box.left + (at ? at[0] : box.width / 2);
        var y = at ? box.top + at[1] : box.bottom;
        var left = Math.max(16, Math.min(x - w / 2, vw - w - 16));
        var top = y + 14 + h > vh - 16 ? y - 14 - h : y + 14;
        top = Math.max(16, Math.min(top, vh - h - 16));
        peek.style.left = left + scrollX + "px";
        peek.style.top = top + scrollY + "px";
        peek.style.setProperty("--ox", Math.max(0, Math.min(w, x - left)) + "px");
        peek.style.setProperty("--oy", Math.max(0, Math.min(h, y - top)) + "px");
        // Watched only once placed, so the first look sees it in view.
        if (away) away.observe(peek);
      }
      function later() { if (!frame) frame = requestAnimationFrame(place); }
      link.addEventListener("click", function (e) {
        // detail is 0 for Enter and Space: open under the link
        var box = e.detail ? e.currentTarget.getBoundingClientRect() : null;
        at = box ? [e.clientX - box.left, e.clientY - box.top] : null;
      });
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

  // ── A Space's colors: CSS turns a handle's place into its color ────
  var theme = section.querySelector(".try-theme");
  var canvas = theme.querySelector(".canvas");
  var handles = Array.prototype.slice.call(canvas.querySelectorAll(".handle"));
  var style = getComputedStyle(theme);
  var points = handles.map(function (_, i) {
    return [parseFloat(style.getPropertyValue("--x" + (i + 1))), parseFloat(style.getPropertyValue("--y" + (i + 1)))];
  });
  var picked = 0;
  var dirty = [];
  var paint = 0;
  var drag = null; // { box, id } while a pointer holds a handle
  var pressed = false;

  function pct(v) { return Math.round(v * 100) + "%"; }
  function flush() {
    paint = 0;
    dirty.forEach(function (i) {
      theme.style.setProperty("--x" + (i + 1), points[i][0].toFixed(3));
      theme.style.setProperty("--y" + (i + 1), points[i][1].toFixed(3));
      handles[i].setAttribute("aria-valuenow", Math.round(points[i][0] * 100));
      handles[i].setAttribute("aria-valuetext", "Hue " + pct(points[i][0]) + ", depth " + pct(points[i][1]));
    });
    dirty = [];
  }
  function set(i, x, y) {
    points[i] = [Math.max(0, Math.min(1, x)), Math.max(0, Math.min(1, y))];
    if (dirty.indexOf(i) < 0) dirty.push(i);
    if (!paint) paint = requestAnimationFrame(flush);
  }
  function pick(i) {
    picked = i;
    handles.forEach(function (h, j) { h.classList.toggle("is-picked", j === i); });
  }
  // The handle's middle keeps 24pt of 340 in from the canvas's edge.
  function at(box, e) {
    var edge = box.width * 24 / 340;
    return [(e.clientX - box.left - edge) / (box.width - 2 * edge), (e.clientY - box.top - edge) / (box.height - 2 * edge)];
  }
  function end(e) {
    if (!drag || e.pointerId !== drag.id) return;
    drag = null;
    canvas.classList.remove("is-dragging");
  }

  canvas.classList.add("is-js");
  handles.forEach(function (h, i) {
    h.tabIndex = 0;
    h.setAttribute("role", "slider");
    h.setAttribute("aria-label", "Color " + (i + 1));
    h.setAttribute("aria-valuemin", 0);
    h.setAttribute("aria-valuemax", 100);
    h.addEventListener("focus", function () { pick(i); });
    h.addEventListener("keydown", function (e) {
      var d = { ArrowLeft: [-1, 0], ArrowRight: [1, 0], ArrowUp: [0, -1], ArrowDown: [0, 1] }[e.key];
      if (!d || e.altKey || e.ctrlKey || e.metaKey || e.shiftKey) return;
      e.preventDefault();
      set(i, points[i][0] + d[0] * 0.02, points[i][1] + d[1] * 0.02);
    });
    dirty.push(i);
  });
  flush();
  pick(0);

  // A press on a handle takes it; a mouse press on the open canvas brings the
  // picked handle there. A finger on the open canvas still scrolls the page.
  canvas.addEventListener("pointerdown", function (e) {
    pressed = false;
    if (e.button || drag) return;
    var i = handles.indexOf(e.target);
    if (i < 0 && e.pointerType !== "mouse") return;
    e.preventDefault();
    if (i < 0) i = picked;
    handles[i].focus({ preventScroll: true });
    pick(i);
    drag = { box: canvas.getBoundingClientRect(), id: e.pointerId };
    pressed = true;
    canvas.setPointerCapture(e.pointerId);
    canvas.classList.add("is-dragging");
    if (e.target === canvas) { var p = at(drag.box, e); set(i, p[0], p[1]); }
  });
  canvas.addEventListener("pointermove", function (e) {
    if (!drag || e.pointerId !== drag.id) return;
    var p = at(drag.box, e);
    set(picked, p[0], p[1]);
  });
  canvas.addEventListener("pointerup", end);
  canvas.addEventListener("pointercancel", end);
  canvas.addEventListener("lostpointercapture", end);
  // A tap on the open canvas moves the picked handle there.
  canvas.addEventListener("click", function (e) {
    if (pressed) { pressed = false; return; }
    if (e.target !== canvas || !e.detail) return;
    var p = at(canvas.getBoundingClientRect(), e);
    set(picked, p[0], p[1]);
  });

  // ── Import from Arc, as a demo on this page ────────────────────────
  var arc = section.querySelector(".arc");
  var go = arc.querySelector(".arc-go");
  var words = arc.querySelectorAll("[data-pick]");
  var boxes = Array.prototype.slice.call(arc.querySelectorAll("input"));
  var timer;
  function state(s) {
    arc.dataset.state = s;
    words.forEach(function (el) { el.textContent = el.dataset[s]; });
    boxes.forEach(function (b) { b.disabled = s !== "pick"; });
    go.disabled = s === "run" || (s === "pick" && !boxes.some(function (b) { return b.checked; }));
  }
  arc.addEventListener("change", function () { state("pick"); });
  go.addEventListener("click", function () {
    if (arc.dataset.state === "done") return state("pick");
    var n = 0;
    boxes.forEach(function (b) { if (b.checked) b.closest("li").style.setProperty("--i", n++); });
    state("run");
    clearTimeout(timer);
    timer = setTimeout(function () { state("done"); }, reduced.matches ? 0 : n * 420 + 700);
  });
  go.hidden = false;
  state("pick");
})();
