import { VERSION_RE, compareVersions, fromLatestEnvelope } from "../public/release.js";

// Cache just the validated envelope, never a previous deployment's HTML or headers.
async function latest(context) {
  const bucket = context.env?.ZAN_RELEASES;
  if (!bucket) return null;
  const key = new URL("/r/latest.json", context.request.url).href;
  const cache = await globalThis.caches?.open("home-release").catch(() => null);
  const hit = await cache?.match(key).catch(() => null);
  if (hit) return fromLatestEnvelope(await hit.json());

  const object = await bucket.get("latest.json");
  if (!object || object.size > 1024 * 1024) return null;
  const envelope = await new Response(object.body).json();
  const release = fromLatestEnvelope(envelope);
  if (release && cache) {
    const response = Response.json(envelope, { headers: { "Cache-Control": "public, max-age=30" } });
    context.waitUntil(cache.put(key, response).catch(() => {}));
  }
  return release;
}

async function readRelease(context) {
  let timer;
  try {
    return await Promise.race([
      latest(context),
      new Promise((resolve) => { timer = setTimeout(resolve, 1000, null); }),
    ]);
  } catch {
    return null;
  } finally {
    clearTimeout(timer);
  }
}

// scripts/site/check.mjs pins this fragment byte for byte. If its shape changes,
// leave all four static values intact and allow app.js to retry.
function inject(html, release) {
  const start = html.indexOf("<!-- downloads:");
  const end = html.indexOf("<!-- /downloads -->", start);
  if (start < 0 || end < 0) return null;
  let fragment = html.slice(start, end);
  // A feed behind the release this deployment was written with is stale: the page keeps its own links.
  const own = /<span class="version">Version ([^<]*)<\/span>/.exec(fragment)?.[1];
  if (VERSION_RE.test(own) && compareVersions(release.version, own) < 0) return null;
  const fields = [
    [/data-platform="macos" href="[^"]*"/, `data-platform="macos" href="${release.macos.url}"`],
    [/data-platform="windows" href="[^"]*"/, `data-platform="windows" href="${release.windows.url}"`],
    [/data-checksums href="[^"]*"/, `data-checksums href="${release.checksums}"`],
    [/<span class="version">[^<]*<\/span>/, `<span class="version" data-live-release>Version ${release.version}</span>`],
  ];
  for (const [pattern, value] of fields) {
    if (!pattern.test(fragment)) return null;
    fragment = fragment.replace(pattern, value);
  }
  // Labels are text. The URL and version fields above have strict ASCII allowlists.
  const labels = [release.macos.label, release.windows.label];
  fragment = fragment.replace(/data-label>[^<]*/g, (original) => {
    const label = labels.shift();
    if (typeof label !== "string" || !label) return original;
    return "data-label>" + label.replaceAll("&", "&amp;").replaceAll("<", "&lt;").replaceAll(">", "&gt;");
  });
  return html.slice(0, start) + fragment + html.slice(end);
}

export async function onRequest(context) {
  const { method, url } = context.request;
  if (method !== "GET" && method !== "HEAD") return context.next();

  // A static asset's ETag or range must never short-circuit a fresh release.
  const page = await context.next(new Request(url, { method }));
  if (page.status !== 200 || !page.headers.get("Content-Type")?.startsWith("text/html")) return page;

  const headers = new Headers(page.headers);
  for (const name of ["ETag", "Last-Modified", "Content-Length", "Content-Encoding", "Accept-Ranges"]) {
    headers.delete(name);
  }
  headers.set("Cache-Control", "public, max-age=60, stale-while-revalidate=300");
  if (method === "HEAD") return new Response(null, { headers });

  const release = await readRelease(context);
  const html = await page.text();
  const live = release && inject(html, release);
  if (!live) headers.set("Cache-Control", "no-cache");
  return new Response(live || html, { headers });
}
