// Check the M160 target edges used by the sidebar seam patch. gn check scans
// every include in a target's sources, including C++ platform guards.
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";

const frame = "chrome/browser/ui/views/frame";
const zan = "chrome/browser/ui/zan";

function targetBody(gn, name) {
  const start = gn.indexOf(`source_set("${name}") {`);
  assert.notEqual(start, -1, name);
  return gn.slice(start, gn.indexOf("\n}", start));
}

function labels(body, field, windows) {
  // These M160 targets use unconditional lists and a single is_win arm.
  const sections = [body];
  if (windows) {
    for (const [, arm] of body.matchAll(/\bif \(is_win\) \{\n([\s\S]*?)^  \}/gm))
      sections.push(arm.replace(/^  /gm, ""));
  }
  const values = new Set();
  for (const section of sections) {
    const lists = new RegExp(`^  ${field} (?:\\+)?= \\[([^\\]]*)\\]`, "gm");
    for (const [, list] of section.matchAll(lists))
      for (const [, value] of list.matchAll(/"([^"]+)"/g)) values.add(value);
  }
  return values;
}

export function verifyFlyoutIncludes(source, overlay, tabbedOverride) {
  const read = (root, file) => fs.readFileSync(path.join(root, file), "utf8");
  const frameGn = read(source, `${frame}/BUILD.gn`);
  const zanGn = read(overlay, `${zan}/BUILD.gn`);
  const targets = new Map();
  for (const name of ["browser_view_tabbed_layout_impl", "multi_contents_view_impl"])
    targets.set(`//${frame}:${name}`, targetBody(frameGn, name));
  for (const name of ["zan", "zan_hooks", "zan_switches"])
    targets.set(`//${zan}:${name}`, targetBody(zanGn, name));

  const cpp = tabbedOverride ?? read(source, `${frame}/layout/browser_view_tabbed_layout_impl.cc`);
  const tabbedHeaders = [...cpp.matchAll(/^#include "(chrome\/browser\/ui\/zan\/[^"]+)"/gm)]
      .map(match => match[1]);
  const uses = [
    ["browser_view_tabbed_layout_impl", tabbedHeaders],
    ["multi_contents_view_impl", [`${zan}/zan_flyout_frame.h`]],
    ["zan", [`${zan}/zan_flyout_frame.h`, "ui/views/view_class_properties.h"]],
  ];
  const upstreamOwners = new Map([
    ["ui/views/view_class_properties.h", "//ui/views"], ["ui/views/view_utils.h", "//ui/views"],
    ["ui/display/win/screen_win.h", "//ui/display"], ["ui/base/class_property.h", "//ui/base"],
    ["ui/gfx/geometry/insets.h", "//ui/gfx/geometry"],
  ]);
  for (const windows of [false, true]) {
    const checks = [...uses];
    if (windows) {
      checks.push(["zan", [`${zan}/zan_shell_view.h`, "ui/views/view_utils.h", "ui/display/win/screen_win.h"]]);
      checks.push(["zan_switches", ["ui/base/class_property.h", "ui/gfx/geometry/insets.h"]]);
    }
    for (const [name, headers] of checks) {
      const dir = name.startsWith("zan") ? zan : frame;
      const consumer = `//${dir}:${name}`;
      const visible = new Set([consumer]);
      function visit(from, field) {
        const body = targets.get(from);
        if (!body) return;
        for (const label of labels(body, field, windows)) {
          const absolute = label.startsWith(":") ? from.split(":")[0] + label : label;
          if (visible.has(absolute)) continue;
          visible.add(absolute);
          visit(absolute, "public_deps");
        }
      }
      visit(consumer, "deps");
      visit(consumer, "public_deps");
      for (const header of headers) {
        let owner = upstreamOwners.get(header);
        if (header.startsWith(zan + "/")) {
          owner = [...targets].find(([target, body]) =>
            target.startsWith(`//${zan}:`) && labels(body, "public", windows).has(path.basename(header)))?.[0];
        }
        assert(owner && visible.has(owner),
               `${windows ? "Windows" : "macOS"}: ${consumer} cannot include ${header} (owner ${owner})`);
      }
    }
  }
}
