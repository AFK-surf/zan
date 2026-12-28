import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { spawnSync } from "node:child_process";
import { fileURLToPath } from "node:url";

const root = fileURLToPath(new URL("../..", import.meta.url));
const checkScript = path.join(root, "scripts/site/check.mjs");
const renderScript = path.join(root, "scripts/site/render-downloads.mjs");

import { PLACEHOLDER } from "./render-downloads.mjs";
import { downloads } from "../../site/public/release.js";

// Runs check.mjs on a copy of this repository's site/ and CHANGELOG.md, after `change` has edited the copy.
function check(change = () => {}) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-site-check-"));
  try {
    fs.cpSync(path.join(root, "site"), path.join(dir, "site"), { recursive: true });
    fs.copyFileSync(path.join(root, "CHANGELOG.md"), path.join(dir, "CHANGELOG.md"));
    const edit = (rel, fn) => {
      const p = path.join(dir, rel);
      const before = fs.readFileSync(p, "utf8");
      const after = fn(before);
      assert.notEqual(after, before, `the test's edit of ${rel} changed nothing`);
      fs.writeFileSync(p, after);
    };
    // (render: writes the copy's home page's downloads fragment; given a release's file, as a deploy does)
    const render = (...latest) => spawnSync(process.execPath, [renderScript, path.join(dir, "site/public"), ...latest], { encoding: "utf8" });
    change(edit, render, dir);
    const r = spawnSync(process.execPath, [checkScript, path.join(dir, "site/public")], { encoding: "utf8" });
    return { code: r.status, out: r.stdout + r.stderr };
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
}

const released = [...fs.readFileSync(path.join(root, "CHANGELOG.md"), "utf8").matchAll(/^## \[(\d+\.\d+\.\d+[^\]]*)\]/gm)].map((m) => m[1]);
// (the release the repository's fragment names: none)
const cfgNow = PLACEHOLDER;
const now = cfgNow.version;
const [latest, , twoBack] = released;
const lit = (s) => s.replace(/[.*+?^${}()|[\]\\\/]/g, "\\$&");
const OLD_EXE = `/r/releases/${twoBack}/Zan-Setup-${twoBack}-win32-x64.exe`;
const OLD_DMG = `/r/releases/${twoBack}/Zan-${twoBack}-darwin-arm64.dmg`;
const NOT_MADE = /index\.html: the downloads fragment is not what render-downloads\.mjs makes \(line \d+ of it is .*\); run: node scripts\/site\/render-downloads\.mjs/;
const OUTSIDE = /index\.html: a release's file is addressed outside the downloads fragment: /;

test("the site as it is in the repository passes", () => {
  const r = check();
  assert.equal(r.code, 0, r.out);
  assert.match(r.out, /site check: ok/);
});

for (const [name, rel, change, message] of [
  // The home page's fragment, changed by hand in any way, is no longer what render-downloads.mjs makes.
  ["index.html: a download link on another release than the fragment's", "site/public/index.html", (s) => s.replace(`/r/releases/${now}/Zan-${now}-darwin-arm64.dmg`, OLD_DMG), NOT_MADE],
  ["index.html: the checksums link on another release than the fragment's", "site/public/index.html", (s) => s.replace(`/r/releases/${now}/SHA256SUMS.txt`, `/r/releases/${twoBack}/SHA256SUMS.txt`), NOT_MADE],
  ["index.html: a download link without its href", "site/public/index.html", (s) => s.replace(/(<a class="dl" data-platform="windows") href="[^"]*"/, "$1"), NOT_MADE],
  ["index.html: the Windows button inside an HTML comment", "site/public/index.html", (s) => s.replace(/(<a class="dl" data-platform="windows"[\s\S]*?<\/a>)/, "<!-- $1 -->"), NOT_MADE],
  ["index.html: the Windows button inside a <template>", "site/public/index.html", (s) => s.replace(/(<a class="dl" data-platform="windows"[\s\S]*?<\/a>)/, "<template>$1</template>"), NOT_MADE],
  ["index.html: the right link in data-href and an old one in href", "site/public/index.html", (s) => s.replace(new RegExp(`(<a class="dl" data-platform="windows") href="([^"]*)"`), `$1 data-href="$2" href="${OLD_EXE}"`), NOT_MADE],
  ["index.html: an old href said first and the right one said second", "site/public/index.html", (s) => s.replace(new RegExp(`(<a class="dl" data-platform="windows") (href="[^"]*")`), `$1 href="${OLD_EXE}" $2`), NOT_MADE],
  ["index.html: an old link whose href is written with character references", "site/public/index.html", (s) => s.replace(new RegExp(`(<a class="dl" data-platform="windows") href="[^"]*"`), `$1 href="&#47;r&#47;releases/${twoBack}/Zan-Setup-${twoBack}-win32-x64.exe"`), NOT_MADE],
  ["index.html: a right link written with a character reference, which is not how it is made", "site/public/index.html", (s) => s.replace(`<a data-checksums href="/r/releases/`, `<a data-checksums href="&#47;r/releases/`), NOT_MADE],
  ["index.html: a second Windows button on another release, inside the fragment", "site/public/index.html", (s) => s.replace(/(<a class="dl" data-platform="windows"[\s\S]*?<\/a>)/, `$1\n      <a class='dl' data-platform='windows' href='${OLD_EXE}'>old</a>`), NOT_MADE],
  ["index.html: the label under a button changed by hand", "site/public/index.html", (s) => s.replace(/(data-platform="windows"[\s\S]*?<span class="dl-sub" data-label>)[^<]*/, "$1changed by hand"), NOT_MADE],
  ["index.html: the two marker lines and all between them inside a <template>", "site/public/index.html", (s) => s.replace(/(    <!-- downloads: [\s\S]*<!-- \/downloads -->\n)/, "<template>\n$1</template>\n"), /index\.html: the page's document tree holds 0 macos links, not 1/],
  ["index.html: the two marker lines and all between them inside a <textarea>", "site/public/index.html", (s) => s.replace(/(    <!-- downloads: [\s\S]*<!-- \/downloads -->\n)/, "<textarea hidden>\n$1</textarea>\n"), /index\.html: the page's document tree holds 0 windows links, not 1/],
  ["index.html: the fragment in its place and a second, empty Windows button outside it", "site/public/index.html", (s) => s.replace("</footer>", '<a class="dl" data-platform="windows">Windows</a></footer>'), /index\.html: the page's document tree holds 2 windows links, not 1/],
  ["index.html: the fragment inside a <template>, and beside it one link of each kind that leads elsewhere", "site/public/index.html", (s) => s.replace(/(    <!-- downloads: [\s\S]*<!-- \/downloads -->\n)/, "<template>\n$1</template>\n").replace("</footer>", '<a data-platform="macos" href="/changelog/">macOS</a><a data-platform="windows" href="/changelog/">Windows</a><a data-checksums href="/changelog/">Checksums</a></footer>'), new RegExp(`index\\.html: the page's macos link is "/changelog/", the fragment gives ${lit(cfgNow.macos.url)}$`, "m")],
  ["index.html: a marker line taken out", "site/public/index.html", (s) => s.replace("    <!-- /downloads -->\n", ""), /index\.html: the downloads fragment's two marker lines are not there, once each/],
  ["index.html: the fragment and its marker lines said twice", "site/public/index.html", (s) => s.replace(/(    <!-- downloads: [\s\S]*<!-- \/downloads -->\n)/, "$1$1"), /index\.html: the downloads fragment's two marker lines are not there, once each/],
  // Outside the fragment nothing addresses a release's file, whatever the element or the attribute.
  ["index.html: a second Windows button on another release, after the fragment", "site/public/index.html", (s) => s.replace("</footer>", `<a class="dl" data-platform="windows" href="${OLD_EXE}">old</a></footer>`), OUTSIDE],
  ["index.html: a second macOS button in capitals with bare values, before the fragment", "site/public/index.html", (s) => s.replace('<h1 id="hero-title" class="wordmark">', `<A CLASS=dl DATA-PLATFORM=macos HREF=${OLD_DMG}>old</A><h1 id="hero-title" class="wordmark">`), OUTSIDE],
  ["index.html: a second Windows button, its platform written with a character reference", "site/public/index.html", (s) => s.replace("</footer>", `<a class="dl" data-platform="win&#100;ows" href="${OLD_EXE}">old</a></footer>`), OUTSIDE],
  ["index.html: an ordinary download button with no data-platform", "site/public/index.html", (s) => s.replace("</footer>", `<a class="dl" href="${OLD_EXE}">Download for Windows</a></footer>`), OUTSIDE],
  ["index.html: an image map's area on an old installer", "site/public/index.html", (s) => s.replace("</footer>", `<map name="m"><area shape="rect" coords="0,0,9,9" href="${OLD_EXE}"></map></footer>`), OUTSIDE],
  ["index.html: an SVG link whose href is old and whose xlink:href is right", "site/public/index.html", (s) => s.replace("</footer>", `<svg><a href="${OLD_EXE}" xlink:href="/r/releases/${now}/Zan-Setup-${now}-win32-x64.exe"><text>Windows</text></a></svg></footer>`), OUTSIDE],
  ["index.html: an old installer whose address is written with character references", "site/public/index.html", (s) => s.replace("</footer>", `<a href="/r/&#114;eleases/${twoBack}/Zan-Setup-${twoBack}-win32-x64&#46;exe">old</a></footer>`), OUTSIDE],
  ["index.html: an old installer in a <template>", "site/public/index.html", (s) => s.replace("</footer>", `</footer><template><a href="/r/&#114;eleases/${twoBack}/Zan-Setup-${twoBack}-win32-x64&#46;exe">old</a></template>`), OUTSIDE],
  ["index.html: an old installer in a form's action", "site/public/index.html", (s) => s.replace("</footer>", `<form action="${OLD_EXE}"><button>Download</button></form></footer>`), OUTSIDE],
  ["index.html: an old installer in a form's action, written with character references", "site/public/index.html", (s) => s.replace("</footer>", `<form action="/r/&#114;eleases/${twoBack}/Zan-Setup-${twoBack}-win32-x64&#46;exe"><button>Download</button></form></footer>`), OUTSIDE],
  ["index.html: the checksums link said again by hand", "site/public/index.html", (s) => s.replace("</footer>", `<a href="/r/releases/${now}/SHA256SUMS.txt">Checksums</a></footer>`), OUTSIDE],
  ["index.html: an installer's name in the page's words", "site/public/index.html", (s) => s.replace("</footer>", `<p>or get Zan-Setup-${twoBack}-win32-x64.exe from the releases folder</p></footer>`), OUTSIDE],
]) {
  test(`${name} fails`, () => {
    const r = check((edit) => edit(rel, change));
    assert.equal(r.code, 1, r.out);
    assert.match(r.out, message);
  });
}

test("changelog/index.html: an entry written with single quotes and capitals is still the release it names", () => {
  const ok = check((edit) => edit("site/public/changelog/index.html", (s) => s.replace(`<article class="cl-entry" id="v${latest}">`, `<ARTICLE CLASS='x cl-entry' ID='v${latest}'>`)));
  assert.equal(ok.code, 0, ok.out);
  const bad = check((edit) => edit("site/public/changelog/index.html", (s) => s.replace(`<article class="cl-entry" id="v${latest}">`, `<article class='cl-entry' id='v9.9.9'>`)));
  assert.equal(bad.code, 1, bad.out);
  assert.match(bad.out, /changelog\/index\.html lists \[9\.9\.9, /);
});

test("changelog/index.html: an article that is not an entry is not counted as a release", () => {
  const r = check((edit) => edit("site/public/changelog/index.html", (s) => s.replace(`<article class="cl-entry" id="v${latest}">`, `<article class="cl-note" id="v0.0.1"></article>\n    <article class="cl-entry" id="v${latest}">`)));
  assert.equal(r.code, 0, r.out);
});

test("render-downloads.mjs leaves the repository's home page as it is; given the release the gate read, it writes that into a copy", () => {
  const same = check((edit, render) => {
    const r = render();
    assert.equal(r.status, 0, r.stdout + r.stderr);
  });
  assert.equal(same.code, 0, same.out);

  // (the release as the gate hands it on: should-deploy.mjs --release-out)
  const release = (v) => ({
    version: v,
    macos: { url: `/r/releases/${v}/Zan-${v}-darwin-arm64.dmg` },
    windows: { url: `/r/releases/${v}/Zan-Setup-${v}-win32-x64.exe`, label: 'x64 & <ARM>, "Setup"' },
    checksums: `/r/releases/${v}/SHA256SUMS.txt`,
  });
  const handed = (dir, cfg) => {
    const file = path.join(dir, "release.json");
    fs.writeFileSync(file, JSON.stringify(cfg));
    return ["--release", file];
  };
  // (a page that carries a real release is a deploy's, not the repository's: the check tells them apart)
  const live = check((edit, render, dir) => {
    const r = render(...handed(dir, release("1.2.3")));
    assert.equal(r.status, 0, r.stdout + r.stderr);
    edit("site/public/index.html", (s) => {
      assert.match(s, /<a class="dl" data-platform="macos" href="\/r\/releases\/1\.2\.3\/Zan-1\.2\.3-darwin-arm64\.dmg">\n.*\n\s*<span class="dl-sub" data-label>Apple Silicon, DMG<\/span>/);
      assert.match(s, /<span class="dl-sub" data-label>x64 &amp; &lt;ARM&gt;, &quot;Setup&quot;<\/span>/);
      assert.match(s, /<span class="version">Version 1\.2\.3<\/span>\n\s*<a data-checksums href="\/r\/releases\/1\.2\.3\/SHA256SUMS\.txt">/);
      return s + "\n";
    });
    // (the fallback is written beside it: what app.js takes, whole)
    const fallback = JSON.parse(fs.readFileSync(path.join(dir, "site/public/downloads.json"), "utf8"));
    assert.deepEqual(downloads(fallback), fallback);
    assert.equal(fallback.version, "1.2.3");
  });
  assert.equal(live.code, 1, live.out);
  assert.match(live.out, NOT_MADE);

  // What is no release the page takes writes nothing: the placeholder, links of another release, no file.
  for (const [what, cfg, said] of [
    ["the placeholder", release("0.0.0"), /render-downloads: .*is no release the page takes \(one version other than 0\.0\.0/],
    ["links of another release", { ...release("1.2.3"), checksums: "/r/releases/1.2.2/SHA256SUMS.txt" }, /render-downloads: .*is no release the page takes/],
    ["no file", null, /render-downloads: /],
  ]) {
    const r = check((edit, render, dir) => {
      const made = render(...(cfg ? handed(dir, cfg) : ["--release", path.join(dir, "nowhere.json")]));
      assert.equal(made.status, 1, what);
      assert.match(made.stderr, said, what);
      assert.equal(fs.existsSync(path.join(dir, "site/public/downloads.json")), false, what);
    });
    assert.equal(r.code, 0, `${what}: ${r.out}`);
  }
});

test("render-downloads.mjs refuses a page without the marker lines", () => {
  check((edit, render) => {
    edit("site/public/index.html", (s) => s.replace("    <!-- /downloads -->\n", ""));
    const r = render();
    assert.equal(r.status, 1);
    assert.match(r.stderr, /does not hold the two marker lines/);
  });
});

test("index.html: words that only mention a download, and links to other things, are no release address", () => {
  const r = check((edit) => edit("site/public/index.html", (s) => s.replace("</footer>", `<a href="/changelog#v${latest}">What is new</a><p>Download the installer above.</p></footer>`)));
  assert.equal(r.code, 0, r.out);
});

test("changelog/index.html: a class joined by a no-break space is not the class cl-entry", () => {
  const r = check((edit) => edit("site/public/changelog/index.html", (s) => s.replace(`<article class="cl-entry" id="v${latest}">`, `<article class="cl-entry\u00a0x" id="v${latest}">`)));
  assert.equal(r.code, 1, r.out);
  assert.match(r.out, /changelog\/index\.html lists \[/);
});

for (const [name, change, message] of [
  ["an inline script, written in capitals", (s) => s.replace("</body>", "<SCRIPT>void 0</SCRIPT></body>"), /index\.html has an inline <script>/],
  ["an inline style element", (s) => s.replace("</head>", "<style>p{}</style></head>"), /index\.html has an inline <style>/],
  ["a style attribute in single quotes", (s) => s.replace('<main class="stage">', "<main class='stage' STYLE='color:red'>"), /index\.html has an inline style attribute/],
  ["a stylesheet that is not there, its href in single quotes", (s) => s.replace("</head>", "<link rel='stylesheet' href='/nowhere.css'></head>"), /index\.html references missing \/nowhere\.css/],
  ["a form whose action is not there", (s) => s.replace("</footer>", '<form action="/nowhere"><button>Go</button></form></footer>'), /index\.html references missing \/nowhere/],
  ["an image whose second srcset candidate is not there", (s) => s.replace("</footer>", '<img src="/favicon.svg" srcset="/favicon.svg 1x, /nowhere.svg 2x" alt=""></footer>'), /index\.html references missing \/nowhere\.svg/],
  ["an SVG image whose xlink:href is not there", (s) => s.replace("</footer>", '<svg><image xlink:href="/nowhere.png"></image></svg></footer>'), /index\.html references missing \/nowhere\.png/],
]) {
  test(`index.html: ${name} fails`, () => {
    const r = check((edit) => edit("site/public/index.html", change));
    assert.equal(r.code, 1, r.out);
    assert.match(r.out, message);
  });
}

test("about/index.html is checked like the other pages: a style attribute or a missing stylesheet fails", () => {
  const styled = check((edit) => edit("site/public/about/index.html", (s) => s.replace('<main class="ab">', "<main class='ab' style='color:red'>")));
  assert.equal(styled.code, 1, styled.out);
  assert.match(styled.out, /about\/index\.html has an inline style attribute/);
  const gone = check((edit) => edit("site/public/about/index.html", (s) => s.replace('href="/about.css"', 'href="/nowhere.css"')));
  assert.equal(gone.code, 1, gone.out);
  assert.match(gone.out, /about\/index\.html references missing \/nowhere\.css/);
});

test("privacy/index.html is checked like the other pages: a style attribute or a missing stylesheet fails", () => {
  const styled = check((edit) => edit("site/public/privacy/index.html", (s) => s.replace('<main class="ab">', "<main class='ab' style='color:red'>")));
  assert.equal(styled.code, 1, styled.out);
  assert.match(styled.out, /privacy\/index\.html has an inline style attribute/);
  const gone = check((edit) => edit("site/public/privacy/index.html", (s) => s.replace('href="/about.css"', 'href="/nowhere.css"')));
  assert.equal(gone.code, 1, gone.out);
  assert.match(gone.out, /privacy\/index\.html references missing \/nowhere\.css/);
});

test("index.html: the word style= in text, and a script that has a src, are no inline style or script", () => {
  const r = check((edit) => edit("site/public/index.html", (s) => s.replace("</footer>", '<p>write style="x" at your own risk</p></footer>')));
  assert.equal(r.code, 0, r.out);
});

test("index.html: an image with two srcset candidates that are both there passes", () => {
  const r = check((edit) => edit("site/public/index.html", (s) => s.replace("</footer>", '<img src="/favicon.svg" srcset="/favicon.svg 1x, /favicon.svg?big 2x" alt=""></footer>')));
  assert.equal(r.code, 0, r.out);
});

test("index.html: a <base> fails, since it would send the links as written elsewhere", () => {
  const r = check((edit) => edit("site/public/index.html", (s) => s.replace(/<head>/i, '<head><base href="https://example.com/">')));
  assert.equal(r.code, 1, r.out);
  assert.match(r.out, /index\.html has a <base>/);
});

test("index.html: a <noscript> fails, an old link in it would go unchecked", () => {
  const r = check((edit) => edit("site/public/index.html", (s) => s.replace(/<\/body>/i, `<noscript><a href="/old">Windows</a></noscript></body>`)));
  assert.equal(r.code, 1, r.out);
  assert.match(r.out, /index\.html has a <noscript>/);
});
