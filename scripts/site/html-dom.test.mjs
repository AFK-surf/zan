import test from "node:test";
import assert from "node:assert/strict";
import { elements, srcsetUrls } from "./html-dom.mjs";

const attrs = (html, name = "a") => elements(html, name).map((m) => Object.fromEntries(m));

test("what a <template> holds is not in the document's tree", () => {
  assert.deepEqual(attrs(`<template><a data-platform="windows" href="/in-template"></a></template><a href="/in-page">`), [{ href: "/in-page" }]);
  assert.deepEqual(attrs(`<div><template><p><a href="/deep"></a></p><template><a href="/deeper"></a></template></template></div>`), []);
});

test("character references in a value are decoded, as a selector sees the value", () => {
  assert.deepEqual(attrs(`<a data-platform="win&#100;ows" href="/r/x&amp;y">`), [{ "data-platform": "windows", href: "/r/x&y" }]);
});

test("double-quoted, single-quoted and bare values, and an attribute with no value", () => {
  assert.deepEqual(attrs(`<a class="dl" data-platform='windows' href=/r/x.exe data-checksums>`), [
    { class: "dl", "data-platform": "windows", href: "/r/x.exe", "data-checksums": "" },
  ]);
});

test("tag and attribute names are case-insensitive; values keep their case", () => {
  assert.deepEqual(attrs(`<A HREF="/R/X" Data-Platform="macOS">`), [{ href: "/R/X", "data-platform": "macOS" }]);
});

test("of an attribute said twice, the first holds", () => {
  assert.deepEqual(attrs(`<a href="/first" href="/second" HREF='/third'>`), [{ href: "/first" }]);
});

test("data-href is not href, and x-data-platform is not data-platform", () => {
  assert.deepEqual(attrs(`<a data-href="/new" href="/old" x-data-platform="windows">`), [
    { "data-href": "/new", href: "/old", "x-data-platform": "windows" },
  ]);
});

test("a > inside a quoted value does not end the tag", () => {
  assert.deepEqual(attrs(`<a title="a > b" href='/x?y>z' data-checksums>text</a>`), [
    { title: "a > b", href: "/x?y>z", "data-checksums": "" },
  ]);
});

test("comments, and the text of <script>, <style>, <textarea> and <title>, hold no elements", () => {
  const html = `<title><a href="/title"></title><!-- <a href="/comment"> --><style>a::after { content: '<a href="/style">' }</style>
    <script>var s = '<a href="/script">';</script><textarea><a href="/textarea"></textarea><a href="/kept">`;
  assert.deepEqual(attrs(html), [{ href: "/kept" }]);
});

test("only the element asked for: <abbr>, <article> and <a-card> are not <a>", () => {
  assert.deepEqual(attrs(`<abbr href="/no"></abbr><article id="v1"></article><a-card href="/no"></a-card><a href="/yes"></a>`), [{ href: "/yes" }]);
  assert.deepEqual(attrs(`<article class="cl-entry" id="v0.4.5">`, "article"), [{ class: "cl-entry", id: "v0.4.5" }]);
});

test("every element is returned, in document order, nested ones too", () => {
  assert.deepEqual(
    attrs(`<main><p><a href="/1">x</a></p><footer><span><A href=/2>y</A></span></footer></main><a href='/3'>`).map((a) => a.href),
    ["/1", "/2", "/3"],
  );
});

test('with "*", every element with its own name', () => {
  const all = elements(`<!doctype html><title>t</title><p style="x"><script src="/a.js"></script><style>p{}</style>`, "*");
  assert.deepEqual(all.map((e) => e.tagName), ["html", "head", "title", "body", "p", "script", "style"]);
  assert.equal(all[4].get("style"), "x");
  assert.equal(all[5].get("src"), "/a.js");
});

test("an attribute is known by its whole name: in SVG, xlink:href beside href, neither taking the other's place", () => {
  assert.deepEqual(attrs(`<svg><a href="/old" xlink:href="/new"></a><a xlink:href="/only"></a></svg>`), [
    { href: "/old", "xlink:href": "/new" },
    { "xlink:href": "/only" },
  ]);
  assert.equal(elements(`<svg><a xlink:href="/new" href="/old"></a></svg>`, "a")[0].get("href"), "/old");
});

test("with templates asked for, what a <template> holds is walked too, however deep", () => {
  const html = `<a href="/page"></a><template><a href="/in"></a><template><a href="/deep"></a></template></template>`;
  assert.deepEqual(elements(html, "a", { templates: true }).map((a) => a.get("href")), ["/page", "/in", "/deep"]);
  assert.deepEqual(elements(html, "a").map((a) => a.get("href")), ["/page"]);
});

test("a srcset's addresses: one for each candidate, without its width or density", () => {
  assert.deepEqual(srcsetUrls("/a.png"), ["/a.png"]);
  assert.deepEqual(srcsetUrls("/a.png 1x, /b.png 2x"), ["/a.png", "/b.png"]);
  assert.deepEqual(srcsetUrls("  /a.png 480w,/b.png 800w ,\n /c.png  "), ["/a.png", "/b.png", "/c.png"]);
  assert.deepEqual(srcsetUrls("/a.png, /b.png"), ["/a.png", "/b.png"]);
  assert.deepEqual(srcsetUrls("/a,b.png 1x, /c.png"), ["/a,b.png", "/c.png"]);
  assert.deepEqual(srcsetUrls(" , "), []);
});
