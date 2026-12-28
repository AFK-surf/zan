// Cloudflare Pages Function streaming public release artifacts from the zan-releases R2 bucket.
// Keeps the homepage and updater on a first-party origin (no r2.dev rate limits, strict CSP intact).

const SEGMENT_RE = /^[A-Za-z0-9._-]+$/;
const DOWNLOAD_EXT_RE = /\.(dmg|exe|zip|tar\.gz|zdelta)$/i;

function resolveKey(rawPath) {
  const segments = Array.isArray(rawPath)
    ? rawPath
    : typeof rawPath === "string" && rawPath.length > 0
      ? rawPath.split("/")
      : [];
  if (segments.length === 0) return null;
  for (const seg of segments) {
    if (!seg || seg === "." || seg === ".." || !SEGMENT_RE.test(seg)) {
      return null;
    }
  }
  const key = segments.join("/");
  if (key === "latest.json" || key.startsWith("releases/")) {
    return key;
  }
  return null;
}

function parseSingleRange(rangeHeader, totalSize) {
  if (!rangeHeader) return null;
  const m = /^bytes=(\d*)-(\d*)$/i.exec(rangeHeader.trim());
  if (!m) return { invalid: true };
  const [, startStr, endStr] = m;
  if (startStr === "" && endStr === "") return { invalid: true };

  let start;
  let end;
  if (startStr === "") {
    const suffix = Number(endStr);
    if (!Number.isSafeInteger(suffix) || suffix <= 0) return { invalid: true };
    start = Math.max(0, totalSize - suffix);
    end = totalSize - 1;
  } else {
    start = Number(startStr);
    end = endStr === "" ? totalSize - 1 : Number(endStr);
    if (!Number.isSafeInteger(start) || !Number.isSafeInteger(end)) return { invalid: true };
  }

  if (totalSize === 0 || start < 0 || start >= totalSize || end < start) {
    return { unsatisfiable: true };
  }
  if (end >= totalSize) end = totalSize - 1;
  return { offset: start, length: end - start + 1, start, end };
}

function applyHeaders(headers, object, key, contentLength) {
  object.writeHttpMetadata(headers);
  if (!headers.has("Content-Type")) {
    if (key.endsWith(".json")) headers.set("Content-Type", "application/json; charset=utf-8");
    else if (key.endsWith(".txt")) headers.set("Content-Type", "text/plain; charset=utf-8");
    else headers.set("Content-Type", "application/octet-stream");
  }
  headers.set("ETag", object.httpEtag);
  headers.set("Accept-Ranges", "bytes");
  headers.set("X-Content-Type-Options", "nosniff");
  headers.set(
    "Cache-Control",
    key === "latest.json" ? "no-cache" : "public, max-age=31536000, immutable",
  );
  if (DOWNLOAD_EXT_RE.test(key)) {
    const filename = key.slice(key.lastIndexOf("/") + 1);
    headers.set("Content-Disposition", `attachment; filename="${filename}"`);
  }
  if (typeof contentLength === "number") {
    headers.set("Content-Length", String(contentLength));
  }
}

function etagMatches(ifNoneMatch, etag) {
  if (!ifNoneMatch || !etag) return false;
  const stripWeak = (v) => v.trim().replace(/^W\//i, "");
  const target = stripWeak(etag);
  return ifNoneMatch.split(",").some((part) => {
    const trimmed = part.trim();
    return trimmed === "*" || stripWeak(trimmed) === target;
  });
}

export async function onRequest(context) {
  const { request, env, params } = context;
  if (request.method !== "GET" && request.method !== "HEAD") {
    return new Response("Method Not Allowed", {
      status: 405,
      headers: { Allow: "GET, HEAD" },
    });
  }

  if (!env || !env.ZAN_RELEASES) {
    return new Response("Release storage not configured", { status: 503 });
  }

  const key = resolveKey(params.path);
  if (!key) {
    return new Response("Not Found", { status: 404 });
  }

  const head = await env.ZAN_RELEASES.head(key);
  if (!head) {
    return new Response("Not Found", { status: 404 });
  }

  const ifNoneMatch = request.headers.get("If-None-Match");
  if (etagMatches(ifNoneMatch, head.httpEtag)) {
    const headers = new Headers();
    applyHeaders(headers, head, key);
    return new Response(null, { status: 304, headers });
  }

  const rangeHeader = request.headers.get("Range");
  const parsedRange = parseSingleRange(rangeHeader, head.size);
  if (parsedRange && (parsedRange.invalid || parsedRange.unsatisfiable)) {
    return new Response("Range Not Satisfiable", {
      status: 416,
      headers: { "Content-Range": `bytes */${head.size}` },
    });
  }

  if (request.method === "HEAD") {
    const headers = new Headers();
    if (parsedRange) {
      applyHeaders(headers, head, key, parsedRange.length);
      headers.set("Content-Range", `bytes ${parsedRange.start}-${parsedRange.end}/${head.size}`);
      return new Response(null, { status: 206, headers });
    }
    applyHeaders(headers, head, key, head.size);
    return new Response(null, { status: 200, headers });
  }

  const object = parsedRange
    ? await env.ZAN_RELEASES.get(key, {
        range: { offset: parsedRange.offset, length: parsedRange.length },
      })
    : await env.ZAN_RELEASES.get(key);

  if (!object || !object.body) {
    return new Response("Not Found", { status: 404 });
  }

  const headers = new Headers();
  if (parsedRange) {
    applyHeaders(headers, object, key, parsedRange.length);
    headers.set("Content-Range", `bytes ${parsedRange.start}-${parsedRange.end}/${head.size}`);
    return new Response(object.body, { status: 206, headers });
  }

  applyHeaders(headers, object, key, object.size);
  return new Response(object.body, { status: 200, headers });
}
