import { describe, expect, it } from "vitest";
import {
  cleanTrackingUrl,
  contrastRatio,
  isBlankOrNewTabUrl,
  isNavigableUrlLike,
  resolveNavigationInput,
  shellPaletteSelectedFill,
  shellSiteLetterGround,
  shellSiteMonogram,
  shellThemeTint,
  shellTileHost,
  shellUrlParts,
  SPACE_THEME_PRESETS,
  spaceThemeAddPoint,
  spaceThemeColorAt,
  spaceThemeMovePoint,
  spaceThemeRemovePoint,
} from "./theme";
import { spaceCarouselWidth, spaceDotMetrics } from "./spaceDots";
import { buildCommandPaletteRows, evaluateSafeCalc } from "./commandRank";
import { getZanBridge } from "./bridge";
import type { SpaceItem } from "./types";

describe("Farview Shell 3 theme & contrast invariants", () => {
  it("enforces >= 4.5:1 contrast for primary and secondary frame inks in light & dark", () => {
    const extremes = ["#000000", "#FFFFFF", "#FF2D55", "#007AFF", "#FFD60A", "#34C759", "#AF52DE"];
    for (const hex of extremes) {
      for (const dark of [false, true]) {
        const tint = shellThemeTint(hex, dark, 1.0);
        const inkPrimary = dark ? "#F5F5F7" : "#1C1C1E";
        const inkSecondary = dark ? "#C7C7CC" : "#55565B";
        expect(contrastRatio(inkPrimary, tint)).toBeGreaterThanOrEqual(4.5);
        expect(contrastRatio(inkSecondary, tint)).toBeGreaterThanOrEqual(4.5);
      }
    }
  });

  it("deepens palette selected fill and monogram ground to >= 4.5:1 under white", () => {
    for (const hex of ["#FFCC00", "#34C759", "#007AFF", "#FF9500", "#8CC8FF"]) {
      expect(contrastRatio(shellPaletteSelectedFill(hex), "#FFFFFF")).toBeGreaterThanOrEqual(4.5);
    }
    for (const host of ["github.com", "linear.app", "figma.com", "en.wikipedia.org", "notes.example.com"]) {
      expect(contrastRatio(shellSiteLetterGround(host), "#FFFFFF")).toBeGreaterThanOrEqual(4.5);
    }
  });

  it("supports 1-3 theme points and ships all 14 curated Farview presets", () => {
    expect(SPACE_THEME_PRESETS.length).toBe(14);
    let t = SPACE_THEME_PRESETS[0].theme;
    expect(t.points.length).toBe(1);
    t = spaceThemeAddPoint(t);
    t = spaceThemeAddPoint(t);
    t = spaceThemeAddPoint(t); // capped at 3
    expect(t.points.length).toBe(3);
    const moved = spaceThemeMovePoint(t, 1, 0.4, 0.5);
    expect(moved.points[1].hex).toBe(spaceThemeColorAt(0.4, 0.5));
    const removed = spaceThemeRemovePoint(moved, 2);
    expect(removed.points.length).toBe(2);
    const kept = spaceThemeRemovePoint(spaceThemeRemovePoint(removed, 1), 0);
    expect(kept.points.length).toBe(1); // never 0
  });
});

describe("URL & monogram utilities", () => {
  it("strips tracking parameters cleanly", () => {
    const cleaned = cleanTrackingUrl("https://example.com/post?id=42&utm_source=x&fbclid=abc&keep=1");
    expect(cleaned).toBe("https://example.com/post?id=42&keep=1");
  });

  it("extracts host and drops language prefix for monograms", () => {
    expect(shellUrlParts("https://www.github.com/AFK-surf/zan")).toEqual({
      host: "github.com",
      rest: "/AFK-surf/zan",
      security: "https",
    });
    expect(shellTileHost("en.wikipedia.org")).toBe("wikipedia.org");
    expect(shellSiteMonogram(shellTileHost("en.wikipedia.org"))).toBe("W");
  });

  it("resolves URLs and search queries without false positives on version numbers", () => {
    expect(isNavigableUrlLike("linear.app")).toBe(true);
    expect(isNavigableUrlLike("localhost:5173")).toBe(true);
    expect(isNavigableUrlLike("127.0.0.1:8080/api")).toBe(true);
    expect(isNavigableUrlLike("v0.2.2")).toBe(false);
    expect(isNavigableUrlLike("3.14")).toBe(false);
    expect(resolveNavigationInput("linear.app")).toBe("https://linear.app");
    expect(resolveNavigationInput("localhost:3000")).toBe("http://localhost:3000");
    expect(resolveNavigationInput("v0.2.2")).toContain("google.com/search?q=v0.2.2");
    expect(resolveNavigationInput("chromium m159")).toContain("google.com/search?q=chromium");
    expect(isBlankOrNewTabUrl("about:blank")).toBe(true);
    expect(isBlankOrNewTabUrl("chrome://newtab/")).toBe(true);
    expect(isBlankOrNewTabUrl("https://github.com")).toBe(false);
  });

  it("omits the already-active tab and still exposes unified actions, bookmarks, and history across all Cmd+K intents", () => {
    const spaces: SpaceItem[] = [{ id: "work", name: "Work", theme: SPACE_THEME_PRESETS[0].theme }];
    const activeTab = {
      id: 1,
      index: 0,
      title: "Designing for Reading",
      url: "https://notes.example.com/designing-for-reading",
      pinned: true,
      active: true,
      loading: false,
      splitId: null,
      spaceId: "work",
      folderId: "",
      favoriteId: "",
      playingAudio: false,
      muted: false,
      unloaded: false,
      readerMode: false,
    };
    const otherTab = { ...activeTab, id: 2, index: 1, title: "GitHub", url: "https://github.com", active: false };
    const ctx = {
      activeTab,
      spaces,
      activeSpaceId: "work",
      tabs: [activeTab, otherTab],
      bookmarks: [
        {
          id: "bm-1",
          title: "WebKit Blog",
          url: "https://webkit.org/blog",
          folder: "Reading",
          createdAt: 1,
        },
      ],
      history: [
        {
          url: "https://developer.mozilla.org/en-US/",
          title: "MDN Web Docs",
          host: "developer.mozilla.org",
          visitCount: 5,
          lastVisit: 1,
        },
      ],
      closedCount: 0,
      isMac: true,
      sidebarCollapsed: false,
      bookmarksBarVisible: false,
      dark: false,
      isNativeHost: false,
    };

    // ⌘L (navigate intent) with active URL: URL first, no redundant active-tab Switch to Tab
    const navRows = buildCommandPaletteRows(
      "navigate",
      "all",
      "https://notes.example.com/designing-for-reading",
      ctx,
      8,
    );
    expect(navRows.some((r) => r.kind === "switchTab" && r.tabId === 1)).toBe(false);
    expect(navRows[0]?.kind).toBe("navigateUrl");

    // ⌘L (navigate intent) typing a command name finds unified actions
    const navCmdRows = buildCommandPaletteRows("navigate", "all", "split", ctx, 8);
    expect(navCmdRows.some((r) => r.kind === "action" && r.id === "toggle_split_view")).toBe(true);

    // ⌘K (command intent) finds bookmarks and history too
    const cmdBmRows = buildCommandPaletteRows("command", "all", "webkit", ctx, 8);
    expect(cmdBmRows.some((r) => r.kind === "bookmark" && r.id === "bm-1")).toBe(true);
    const cmdHistRows = buildCommandPaletteRows("command", "all", "mdn", ctx, 8);
    expect(cmdHistRows.some((r) => r.kind === "history" && r.url === "https://developer.mozilla.org/en-US/")).toBe(true);

    // ⌘T (newTab intent) with empty query puts "New tab" at row 0 (WYSIWYG Enter), and labels URLs for new tab
    const newTabEmptyRows = buildCommandPaletteRows("newTab", "all", "", ctx, 8);
    expect(newTabEmptyRows[0]?.kind).toBe("action");
    expect(newTabEmptyRows[0]?.id).toBe("new_tab");
    const newTabRows = buildCommandPaletteRows("newTab", "all", "linear.app", ctx, 8);
    expect(newTabRows[0]?.kind).toBe("navigateUrl");
    expect(newTabRows[0]?.actionLabel).toBe("Open in New Tab");

    // ⇧⌘A (tabs scope) returns only open tabs, non-active first
    const tabScopeRows = buildCommandPaletteRows("command", "tabs", "", ctx, 8);
    expect(tabScopeRows.every((r) => r.kind === "switchTab")).toBe(true);
    expect(tabScopeRows[0]?.tabId).toBe(2);
  });
});

describe("Instagram-style Space carousel dot metrics", () => {
  const makeSpaces = (n: number): SpaceItem[] =>
    Array.from({ length: n }, (_, i) => ({
      id: `s${i}`,
      name: `Space ${i}`,
      theme: SPACE_THEME_PRESETS[i % SPACE_THEME_PRESETS.length].theme,
    }));

  it("collapses active Space dot and spaces <=4 remaining dots at 32pt pitch", () => {
    const spaces = makeSpaces(3);
    const active = spaceDotMetrics(spaces, "s0", "s0");
    expect(active.scale).toBe(0);
    expect(active.interactive).toBe(false);
    const second = spaceDotMetrics(spaces, "s0", "s1");
    expect(second.scale).toBe(1);
    expect(second.pitch).toBe(32);
    expect(spaceCarouselWidth(spaces, "s0")).toBe(64);
  });

  it("enters compact 16pt tapered 7-dot window for 6+ remaining Spaces", () => {
    const spaces = makeSpaces(9);
    const m = spaceDotMetrics(spaces, "s4", "s1");
    expect(m.pitch).toBe(16);
    expect(m.visCount).toBe(7);
  });
});

describe("Command Palette ranking & safe calculator", () => {
  it("evaluates arithmetic safely without eval", () => {
    expect(evaluateSafeCalc("2 + 3 * 4")).toBe("14");
    expect(evaluateSafeCalc("(100 - 25) / 3")).toBe("25");
    expect(evaluateSafeCalc("alert(1)")).toBeNull();
  });

  it("ranks open tabs, actions, and calculator results", () => {
    const spaces: SpaceItem[] = [{ id: "work", name: "Work", theme: SPACE_THEME_PRESETS[0].theme }];
    const rows = buildCommandPaletteRows(
      "command",
      "all",
      "split",
      {
        activeTab: null,
        spaces,
        activeSpaceId: "work",
        tabs: [],
        bookmarks: [],
        history: [],
        closedCount: 0,
        isMac: true,
        sidebarCollapsed: false,
        bookmarksBarVisible: false,
        dark: false,
        isNativeHost: true,
      },
      8,
    );
    expect(rows.some((r) => r.kind === "action" && r.id === "toggle_split_view")).toBe(true);
  });
});

describe("MockZanBridge contract parity with host-api.d.ts", () => {
  it("supports connect, snapshot, create, pin, split, and close", async () => {
    const bridge = getZanBridge();
    expect(bridge.isNativeHost).toBe(false);
    const info = await bridge.connect();
    expect(info.hostProtocol).toBe(1);
    const snap0 = await bridge.getSnapshot();
    const initialCount = snap0.tabs.length;

    await bridge.createTab("https://example.org");
    const snap1 = await bridge.getSnapshot();
    expect(snap1.tabs.length).toBe(initialCount + 1);
    const created = snap1.tabs.find((t) => t.active)!;
    expect(created.url).toBe("https://example.org");

    await bridge.setTabPinned(created.id, true);
    await bridge.toggleSplit(created.id);
    const snap2 = await bridge.getSnapshot();
    const updated = snap2.tabs.find((t) => t.id === created.id)!;
    expect(updated.pinned).toBe(true);
    expect(updated.splitId).not.toBeNull();

    await bridge.closeTab(created.id);
    const snap3 = await bridge.getSnapshot();
    expect(snap3.tabs.length).toBe(initialCount);
  });
});
