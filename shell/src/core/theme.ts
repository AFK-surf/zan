import type { SpaceTheme, SpaceThemeMode, SpaceThemePoint, SpaceThemePreset } from "./types";

// Exact Farview Shell 3 spacing & color tokens ported from
// pion/packages/proto/space_theme.pion and pion/packages/shell_ui/{shell_style,space_theme}.pion.

export const SPACE_THEME_MAX_POINTS = 3;
export const SPACE_THEME_DEFAULT_INTENSITY = 0.25;

const ST_SAT = 0.72;
const ST_L_TOP = 0.90;
const ST_L_SPAN = 0.56;

export const SHELL_TILE_PALETTE = [
  "#007AFF", // blue
  "#5856D6", // indigo
  "#AF52DE", // purple
  "#FF2D55", // pink
  "#FF3B30", // red
  "#FF9500", // orange
  "#34C759", // green
  "#30B0C7", // teal
  "#8E8E93", // gray
] as const;

export const FOLDER_COLOR_PALETTE = [
  "#007AFF",
  "#5856D6",
  "#AF52DE",
  "#FF2D55",
  "#FF3B30",
  "#FF9500",
  "#34C759",
  "#30B0C7",
  "#8E8E93",
] as const;

export function clamp01(v: number): number {
  return v < 0 ? 0 : v > 1 ? 1 : v;
}

export function hexToRgb(hex: string): [number, number, number] {
  const clean = hex.replace(/^#/, "").trim();
  if (clean.length === 3) {
    const r = parseInt(clean[0] + clean[0], 16);
    const g = parseInt(clean[1] + clean[1], 16);
    const b = parseInt(clean[2] + clean[2], 16);
    return [r, g, b];
  }
  const full = clean.length >= 6 ? clean.slice(0, 6) : "007AFF";
  const r = parseInt(full.slice(0, 2), 16) || 0;
  const g = parseInt(full.slice(2, 4), 16) || 0;
  const b = parseInt(full.slice(4, 6), 16) || 0;
  return [r, g, b];
}

export function rgbToHex(r: number, g: number, b: number): string {
  const toByte = (v: number) => Math.max(0, Math.min(255, Math.round(v))).toString(16).padStart(2, "0");
  return `#${toByte(r)}${toByte(g)}${toByte(b)}`.toUpperCase();
}

export function mixHex(hexA: string, hexB: string, t: number): string {
  const k = clamp01(t);
  const [ar, ag, ab] = hexToRgb(hexA);
  const [br, bg, bb] = hexToRgb(hexB);
  return rgbToHex(ar + (br - ar) * k, ag + (bg - ag) * k, ab + (bb - ab) * k);
}

export function hexAlpha(hex: string, alpha: number): string {
  const [r, g, b] = hexToRgb(hex);
  const a = clamp01(alpha);
  return `rgba(${r}, ${g}, ${b}, ${Number(a.toFixed(3))})`;
}

function relativeLuminance(hex: string): number {
  const [r, g, b] = hexToRgb(hex).map((c) => {
    const s = c / 255;
    return s <= 0.03928 ? s / 12.92 : Math.pow((s + 0.055) / 1.055, 2.4);
  });
  return 0.2126 * r + 0.7152 * g + 0.0722 * b;
}

export function contrastRatio(hexA: string, hexB: string): number {
  const la = relativeLuminance(hexA);
  const lb = relativeLuminance(hexB);
  const lighter = Math.max(la, lb);
  const darker = Math.min(la, lb);
  return (lighter + 0.05) / (darker + 0.05);
}

function hueToRgb(p: number, q: number, t0: number): number {
  let t = t0;
  if (t < 0) t += 1;
  if (t > 1) t -= 1;
  if (t < 1 / 6) return p + (q - p) * 6 * t;
  if (t < 0.5) return q;
  if (t < 2 / 3) return p + (q - p) * (2 / 3 - t) * 6;
  return p;
}

export function hslToHex(h: number, s: number, l: number): string {
  if (s <= 0) {
    const g = Math.round(clamp01(l) * 255);
    return rgbToHex(g, g, g);
  }
  const q = l < 0.5 ? l * (1 + s) : l + s - l * s;
  const p = 2 * l - q;
  return rgbToHex(
    hueToRgb(p, q, h + 1 / 3) * 255,
    hueToRgb(p, q, h) * 255,
    hueToRgb(p, q, h - 1 / 3) * 255,
  );
}

export function hexToHsl(hex: string): [number, number, number] {
  const [r0, g0, b0] = hexToRgb(hex);
  const r = r0 / 255;
  const g = g0 / 255;
  const b = b0 / 255;
  const mx = Math.max(r, g, b);
  const mn = Math.min(r, g, b);
  const l = (mx + mn) / 2;
  const d = mx - mn;
  if (d <= 0) return [0, 0, l];
  const s = l > 0.5 ? d / (2 - mx - mn) : d / (mx + mn);
  let h6 = 0;
  if (mx === r) h6 = (g - b) / d + (g < b ? 6 : 0);
  else if (mx === g) h6 = (b - r) / d + 2;
  else h6 = (r - g) / d + 4;
  return [h6 / 6, s, l];
}

export function spaceThemeColorAt(x: number, y: number): string {
  return hslToHex(clamp01(x), ST_SAT, ST_L_TOP - ST_L_SPAN * clamp01(y));
}

export function spaceThemePositionOf(hex: string): [number, number] {
  const [h, , l] = hexToHsl(hex);
  return [clamp01(h), clamp01((ST_L_TOP - l) / ST_L_SPAN)];
}

export function spaceThemePointAt(x: number, y: number): SpaceThemePoint {
  const cx = clamp01(x);
  const cy = clamp01(y);
  return { x: cx, y: cy, hex: spaceThemeColorAt(cx, cy) };
}

export function spaceThemeFromAccent(hex: string, mode: SpaceThemeMode = "auto"): SpaceTheme {
  const [x, y] = spaceThemePositionOf(hex);
  return {
    points: [{ x, y, hex: hex.toUpperCase() }],
    mode,
    grain: 0,
    intensity: SPACE_THEME_DEFAULT_INTENSITY,
  };
}

export function spaceThemeAddPoint(theme: SpaceTheme): SpaceTheme {
  const n = theme.points.length;
  if (n >= SPACE_THEME_MAX_POINTS) return theme;
  const next =
    n === 0
      ? spaceThemePointAt(0.6, 0.35)
      : (() => {
          const last = theme.points[n - 1];
          let nx = last.x + 0.33;
          if (nx > 1) nx -= 1;
          const ny = last.y > 0.6 ? last.y - 0.2 : last.y + 0.12;
          return spaceThemePointAt(nx, ny);
        })();
  return { ...theme, points: [...theme.points, next] };
}

export function spaceThemeRemovePoint(theme: SpaceTheme, idx: number): SpaceTheme {
  if (theme.points.length <= 1 || idx < 0 || idx >= theme.points.length) return theme;
  return { ...theme, points: theme.points.filter((_, i) => i !== idx) };
}

export function spaceThemeMovePoint(theme: SpaceTheme, idx: number, x: number, y: number): SpaceTheme {
  if (idx < 0 || idx >= theme.points.length) return theme;
  const pts = theme.points.slice();
  pts[idx] = spaceThemePointAt(x, y);
  return { ...theme, points: pts };
}

function makePreset(key: string, label: string, spots: Array<[number, number]>): SpaceThemePreset {
  return {
    key,
    label,
    theme: {
      points: spots.map(([x, y]) => spaceThemePointAt(x, y)),
      mode: "auto",
      grain: 0,
      intensity: 0.4,
    },
  };
}

export const SPACE_THEME_PRESETS: SpaceThemePreset[] = [
  makePreset("paper", "Paper", [[0.10, 0.04]]),
  makePreset("blossom", "Blossom", [[0.93, 0.34]]),
  makePreset("plum", "Plum", [[0.83, 0.56]]),
  makePreset("coral", "Coral", [[0.99, 0.44]]),
  makePreset("tangerine", "Tangerine", [[0.06, 0.42]]),
  makePreset("sunlight", "Sunlight", [[0.13, 0.34]]),
  makePreset("mint", "Mint", [[0.42, 0.40]]),
  makePreset("sky", "Sky", [[0.55, 0.38]]),
  makePreset("dusk", "Dusk", [[0.66, 0.72]]),
  makePreset("sunset", "Sunset", [[0.06, 0.40], [0.94, 0.34], [0.78, 0.56]]),
  makePreset("aurora", "Aurora", [[0.40, 0.46], [0.50, 0.40], [0.75, 0.52]]),
  makePreset("lagoon", "Lagoon", [[0.50, 0.34], [0.60, 0.50]]),
  makePreset("peach", "Peach", [[0.05, 0.20], [0.95, 0.20]]),
  makePreset("midnight", "Midnight", [[0.62, 0.80], [0.72, 0.74]]),
];

export function createSpaceDefaultTheme(spaceCount: number): SpaceTheme {
  const singles = SPACE_THEME_PRESETS.filter(
    (p) => p.theme.points.length === 1 && p.theme.points[0].x >= 0.06 && p.theme.points[0].x <= 0.94 && p.theme.points[0].y >= 0.06 && p.theme.points[0].y <= 0.94,
  ).map((p) => p.theme);
  if (singles.length === 0) return spaceThemeFromAccent("#2563EB");
  const idx = Math.max(0, spaceCount) % singles.length;
  return singles[idx];
}

// Frame tinting strictly enforcing >= 4.5:1 contrast for primary & secondary frame inks
export function shellThemeTint(hex: string, dark: boolean, intensity: number): string {
  const paper = dark ? "#1A1B1E" : "#EDEDEF";
  const inkPrimary = dark ? "#F5F5F7" : "#1C1C1E";
  const inkSecondary = dark ? "#C7C7CC" : "#55565B";
  const mixFull = dark ? 0.40 : 0.44;
  let t = clamp01(intensity) * mixFull;
  let c = mixHex(paper, hex, t);
  while (t > 0 && (contrastRatio(inkSecondary, c) < 4.5 || contrastRatio(inkPrimary, c) < 4.5)) {
    t = Math.max(0, t - 0.01);
    c = mixHex(paper, hex, t);
  }
  return c;
}

export function shellSpaceFrameStops(theme: SpaceTheme, dark: boolean): string[] {
  const pts = theme.points.length > 0 ? theme.points : [spaceThemePointAt(0.58, 0.45)];
  return pts.map((p) => shellThemeTint(p.hex, dark, theme.intensity));
}

export function buildSpaceFrameBackground(theme: SpaceTheme, dark: boolean): string {
  const stops = shellSpaceFrameStops(theme, dark);
  if (stops.length === 1) {
    return stops[0];
  }
  if (stops.length === 2) {
    return `linear-gradient(155deg, ${stops[0]} 0%, ${stops[1]} 100%)`;
  }
  return `radial-gradient(120% 90% at 15% 10%, ${stops[0]} 0%, transparent 65%), radial-gradient(110% 90% at 95% 20%, ${stops[1]} 0%, transparent 70%), linear-gradient(180deg, ${stops[0]} 0%, ${stops[2]} 100%)`;
}

// Selected command palette row fill: Space accent tempered toward calm slate & deepened to >= 4.5:1 under white.
export function shellPaletteSelectedFill(accentHex: string): string {
  const base = mixHex(accentHex, "#3A3A3E", 0.16);
  let c = base;
  for (let i = 1; i <= 12 && contrastRatio(c, "#FFFFFF") < 4.5; i++) {
    c = mixHex(base, "#000000", 0.06 * i);
  }
  return c;
}

export function shellFavoriteActiveRing(accentHex: string, dark: boolean): string {
  const tinted = dark ? mixHex(accentHex, "#8CC8FF", 0.30) : mixHex(accentHex, "#6EB6FF", 0.28);
  return hexAlpha(tinted, dark ? 0.72 : 0.82);
}

export function shellSiteColor(host: string): string {
  if (!host) return SHELL_TILE_PALETTE[SHELL_TILE_PALETTE.length - 1];
  let h = 5381;
  for (let i = 0; i < host.length; i++) {
    h = (h * 33 + host.charCodeAt(i)) & 0x7fffffff;
  }
  return SHELL_TILE_PALETTE[h % (SHELL_TILE_PALETTE.length - 1)];
}

export function shellSiteLetterGround(host: string): string {
  const base = shellSiteColor(host);
  let c = base;
  for (let i = 1; i <= 12 && contrastRatio(c, "#FFFFFF") < 4.5; i++) {
    c = mixHex(base, "#000000", 0.06 * i);
  }
  return c;
}

export function shellTileHost(urlOrHost: string): string {
  const host = urlOrHost.includes("/") ? shellUrlParts(urlOrHost).host : urlOrHost;
  const parts = host.split(".");
  if (parts.length >= 3 && parts[0].length <= 2) {
    return parts.slice(1).join(".");
  }
  return host;
}

export function shellSiteMonogram(host: string): string {
  const h = host.startsWith("www.") ? host.slice(4) : host;
  if (!h) return "·";
  return h.charAt(0).toUpperCase();
}

export function shellUrlParts(rawUrl: string): { host: string; rest: string; security: "https" | "http" | "internal" } {
  const trimmed = (rawUrl || "").trim();
  if (!trimmed || trimmed.startsWith("chrome://") || trimmed.startsWith("about:") || trimmed.startsWith("zan://")) {
    return { host: trimmed.replace(/^chrome:\/\//, "").replace(/\/$/, "") || "Start Page", rest: "", security: "internal" };
  }
  const security = trimmed.startsWith("http://") ? "http" : trimmed.startsWith("https://") ? "https" : "internal";
  let s = trimmed.replace(/^https?:\/\//i, "");
  const cut = s.search(/[/?#]/);
  let host = cut >= 0 ? s.slice(0, cut) : s;
  const rest = cut >= 0 ? s.slice(cut) : "";
  if (host.startsWith("www.")) host = host.slice(4);
  return { host, rest: rest === "/" ? "" : rest, security };
}

const TRACKING_PARAMS = new Set([
  "utm_source",
  "utm_medium",
  "utm_campaign",
  "utm_term",
  "utm_content",
  "utm_id",
  "fbclid",
  "gclid",
  "dclid",
  "mc_cid",
  "mc_eid",
  "igshid",
  "si",
  "spm",
]);

export function cleanTrackingUrl(rawUrl: string): string {
  try {
    const u = new URL(rawUrl);
    for (const key of Array.from(u.searchParams.keys())) {
      if (TRACKING_PARAMS.has(key.toLowerCase())) {
        u.searchParams.delete(key);
      }
    }
    return u.toString();
  } catch {
    return rawUrl;
  }
}

export function isNavigableUrlLike(raw: string): boolean {
  const trimmed = raw.trim();
  if (!trimmed || /\s/.test(trimmed)) return false;
  if (
    /^[a-zA-Z][a-zA-Z0-9+.-]*:\/\//.test(trimmed) ||
    /^(?:about|mailto|tel|data|view-source):/i.test(trimmed)
  ) {
    return true;
  }
  if (/^localhost(?::\d+)?(?:[/?#]|$)/i.test(trimmed)) return true;
  if (/^\[[0-9a-fA-F:]+\](?::\d+)?(?:[/?#]|$)/.test(trimmed)) return true;
  if (/^(?:\d{1,3}\.){3}\d{1,3}(?::\d+)?(?:[/?#]|$)/.test(trimmed)) return true;
  // Hostname with a valid alphabetic TLD (>= 2 letters), e.g. github.com, linear.app/inbox
  // Rejects version numbers like v0.2.2 or decimals like 3.14
  const hostPart = trimmed.split(/[/?#]/)[0].replace(/:\d+$/, "");
  if (!hostPart.includes(".") || hostPart.startsWith(".") || hostPart.endsWith(".")) return false;
  const labels = hostPart.split(".");
  const tld = labels[labels.length - 1];
  return /^[a-zA-Z]{2,24}$/.test(tld) && labels.every((l) => /^[a-zA-Z0-9-]+$/.test(l) && !l.startsWith("-") && !l.endsWith("-"));
}

export function isBlankOrNewTabUrl(url?: string | null): boolean {
  const u = (url || "").trim().toLowerCase();
  return !u || u === "about:blank" || u === "chrome://newtab" || u === "chrome://newtab/";
}

export function resolveNavigationInput(raw: string): string {
  const trimmed = raw.trim();
  if (!trimmed) return "chrome://newtab/";
  if (
    /^[a-zA-Z][a-zA-Z0-9+.-]*:\/\//.test(trimmed) ||
    /^(?:about|mailto|tel|data|view-source):/i.test(trimmed)
  ) {
    return trimmed;
  }
  if (isNavigableUrlLike(trimmed)) {
    return /^localhost(?::\d+)?(?:[/?#]|$)/i.test(trimmed) ||
      /^\[[0-9a-fA-F:]+\]/.test(trimmed) ||
      /^(?:\d{1,3}\.){3}\d{1,3}/.test(trimmed)
      ? `http://${trimmed}`
      : `https://${trimmed}`;
  }
  return `https://www.google.com/search?q=${encodeURIComponent(trimmed)}`;
}

let cachedGrainUrl: string | null = null;

// Deterministic xorshift speckle tile matching Farview space_theme.pion `st_grain_bytes`
export function getGrainTileDataUrl(): string {
  if (cachedGrainUrl) return cachedGrainUrl;
  if (typeof document === "undefined") return "";
  const n = 128;
  const canvas = document.createElement("canvas");
  canvas.width = n;
  canvas.height = n;
  const ctx = canvas.getContext("2d");
  if (!ctx) return "";
  const img = ctx.createImageData(n, n);
  let x = 0x2f6b3a1d;
  for (let i = 0; i < n * n; i++) {
    x ^= (x << 13) >>> 0;
    x ^= x >>> 17;
    x ^= (x << 5) >>> 0;
    const r = x & 0xff;
    const a = (x >>> 8) & 0xff;
    if (r < 110) {
      const v = r < 40 ? 255 : 0;
      img.data[i * 4] = v;
      img.data[i * 4 + 1] = v;
      img.data[i * 4 + 2] = v;
      img.data[i * 4 + 3] = 16 + Math.floor((a * 28) / 255);
    }
  }
  ctx.putImageData(img, 0, 0);
  cachedGrainUrl = canvas.toDataURL("image/png");
  return cachedGrainUrl;
}
