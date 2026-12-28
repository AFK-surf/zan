// The elements of one name (or, with "*", all of them) in an HTML document's tree, each as its attributes: what
// `document.querySelectorAll(name)` finds in a browser. The text is parsed by a whole HTML5 parser (parse5), not
// matched: comments, the raw text of <script> and <style>, character references in values, quotes of either kind or
// none, repeated attributes and the like are the parser's to settle. An attribute is known by its whole name: in SVG
// `xlink:href` is not `href`, and an element may carry both. What a <template> holds is not in the document's tree
// (it is the template's own content fragment) and is left out, as it is there, unless `templates` asks for it too.
//
// parse5 6.0.1 is pinned in scripts/site/package.json with its integrity in package-lock.json; it has no dependencies
// of its own. Install it with `npm ci --prefix scripts/site`.
import parse5 from "parse5";

export function elements(html, name, { templates = false } = {}) {
  const want = name.toLowerCase();
  const found = [];
  const walk = (node) => {
    for (const child of node.childNodes || []) {
      if (child.tagName && (want === "*" || child.tagName === want)) {
        const attrs = new Map(child.attrs.map((a) => [a.prefix ? `${a.prefix}:${a.name}` : a.name, a.value]));
        // (with "*", each one's own name too)
        if (want === "*") attrs.tagName = child.tagName;
        found.push(attrs);
      }
      walk(child);
      if (templates && child.content) walk(child.content);
    }
  };
  walk(parse5.parse(html));
  return found;
}

// The addresses of a `srcset`: each candidate's, without its width or density.
export function srcsetUrls(value) {
  const urls = [];
  let rest = value;
  for (;;) {
    rest = rest.replace(/^[\s,]+/, "");
    if (!rest) return urls;
    const url = /^\S+/.exec(rest)[0];
    rest = rest.slice(url.length);
    const bare = url.replace(/,+$/, "");
    urls.push(bare);
    // (a candidate ends at the comma its address ends with, or else at the next comma, past its descriptor)
    if (bare === url) rest = rest.replace(/^[^,]*/, "");
  }
}
