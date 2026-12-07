import { describe, expect, it } from "vitest";
import { computeTopRowCaptionPadding, describeUpdateStatus, formatUpdateNotice } from "../core/updateStatus";
import {
  ARCHIVED_RETENTION_MS,
  compactTabActivityMap,
  isTabProtectedFromArchive,
  mergeArchivedTabLists,
  normalizeAutoArchiveHours,
  pruneArchivedTabs,
  reconcileTabActivity,
  selectAutoArchiveCandidates,
} from "./autoArchive";
import { mergeArcImportIntoShellData, parseArcSidebarJson } from "./arcImport";
import type { ShellTab } from "./types";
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
  spaceThemeFromAccent,
  spaceThemeMovePoint,
  spaceThemeRemovePoint,
} from "./theme";
import { spaceCarouselWidth, spaceDotMetrics } from "./spaceDots";
import { buildActionCatalog, buildCommandPaletteRows, evaluateSafeCalc } from "./commandRank";
import { createMockZanBridge, getZanBridge, wrapNativeZanBridge } from "./bridge";
import { describePeekError, isPeekableUrl } from "./peek";
import {
  applyPinned,
  extensionBadgeLabel,
  DEFAULT_EXTENSION_STRIP_WIDTH,
  EXTENSION_STRIP_SLOT,
  hostSupportsExtensions,
  loadExtensions,
  maxInlinePinnedExtensions,
  normalizeExtensionList,
  openExtensionsManager,
  pinnedExtensions,
} from "./extensions";
import {
  buildBoostCss,
  exactWebHostname,
  formatByteSize,
  hostSupportsBrowserData,
  hostSupportsDownloadControls,
  hostSupportsNativePages,
  hostSupportsNavHistory,
  hostSupportsPagePrimitives,
  hostSupportsPopupBlocker,
  hostSupportsTabMeta,
  hostSupportsWindowControls,
  isDirectOpenableBookmarkUrl,
  mapDownloadEntryToLibraryFile,
  mapNativeBookmark,
  mapNativeClosedTab,
  mapNativeHistory,
  openDirectSavedUrl,
} from "./primitives";
import type { ZanAPI, ZanExtensionAction } from "../../host-api";
import {
  buildLiveWindowTabSlots,
  claimColdStartSlotPool,
  computeMoveTabIndex,
  computeMoveTabIndexAfter,
  defaultPersistedData,
  markWindowTabSlotsClosed,
  migrateLegacyNativeData,
  reconcileTabSpaceMap,
  reconcileTabsWithRestorePool,
  resolveShellWindowId,
  saveWindowTabSlots,
} from "./store";
import { clampDragGhostX, computeTabDropTarget } from "./tabDrag";
import {
  DEFAULT_SHORTCUTS,
  findShortcutConflict,
  formatShortcutBinding,
  getReservedShortcutReason,
  GLOBAL_BROWSER_SHORTCUTS,
  matchesShortcutEvent,
  normalizeShortcutMap,
  shortcutBindingFromKeyEvent,
} from "./shortcuts";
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
      inPip: false,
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

  it("wraps a frozen native window.zan with overlay methods without throwing", async () => {
    const mock = getZanBridge();
    let overlayOpened = false;
    let overlayClosed = false;
    const frozenNative = Object.freeze({
      protocol: mock.protocol,
      connect: mock.connect,
      getSnapshot: mock.getSnapshot,
      invoke: mock.invoke,
      on: mock.on,
      activateTab: mock.activateTab,
      createTab: mock.createTab,
      closeTab: mock.closeTab,
      moveTab: mock.moveTab,
      setTabPinned: mock.setTabPinned,
      toggleSplit: mock.toggleSplit,
      navigate: mock.navigate,
      executeCommand: mock.executeCommand,
      setSidebarCollapsed: mock.setSidebarCollapsed,
      reloadShell: mock.reloadShell,
      openOverlay: async () => {
        overlayOpened = true;
        return true;
      },
      closeOverlay: async () => {
        overlayClosed = true;
        return true;
      },
    });
    const wrapped = wrapNativeZanBridge(frozenNative);
    expect(wrapped.isNativeHost).toBe(true);
    await wrapped.openOverlay!({ kind: "cmdk", intent: "navigate" });
    await wrapped.closeOverlay!();
    expect(overlayOpened).toBe(true);
    expect(overlayClosed).toBe(true);
  });

  it("isolates tabs to their birth Space across Space switches and starts native profiles clean", () => {
    const nativeDefaults = defaultPersistedData(true);
    expect(nativeDefaults.history).toEqual([]);
    expect(nativeDefaults.archivedTabs).toEqual([]);
    expect(nativeDefaults.downloads).toEqual([]);
    expect(nativeDefaults.bookmarks).toEqual([]);

    const valid = new Set(["work", "life", "lab"]);
    const map1 = reconcileTabSpaceMap(
      [
        { id: 1, url: "https://a.example" },
        { id: 2, url: "https://b.example" },
      ],
      {},
      {},
      "work",
      valid,
      "work",
    );
    expect(map1).toEqual({ 1: "work", 2: "work" });

    // Switching activeSpaceId to "life" keeps tabs 1 & 2 isolated in "work"
    const map2 = reconcileTabSpaceMap(
      [
        { id: 1, url: "https://a.example" },
        { id: 2, url: "https://b.example" },
        { id: 3, url: "https://c.example" },
      ],
      map1,
      {},
      "life",
      valid,
      "work",
    );
    expect(map2).toEqual({ 1: "work", 2: "work", 3: "life" });
  });

  it("computes exact tab reorder indices for downward and upward moves and gates preview-only actions in native host", async () => {
    // [A(0), B(1), C(2)]: move A before C -> toIndex 1 -> [B, A, C]
    expect(computeMoveTabIndex(0, 2)).toBe(1);
    // [A(0), B(1), C(2)]: move C before A -> toIndex 0 -> [C, A, B]
    expect(computeMoveTabIndex(2, 0)).toBe(0);

    const bridge = getZanBridge();
    const s0 = await bridge.getSnapshot();
    const [a, b, c] = s0.tabs;
    await bridge.moveTab(a.id, computeMoveTabIndex(a.index, c.index));
    const s1 = await bridge.getSnapshot();
    expect(s1.tabs.slice(0, 3).map((t) => t.id)).toEqual([b.id, a.id, c.id]);

    const nativeActions = buildActionCatalog({
      activeTab: null,
      spaces: defaultPersistedData(true).spaces,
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
    });
    expect(nativeActions.some((act) => act.id === "toggle_peek" || act.id === "toggle_boosts" || act.id === "toggle_reader_mode")).toBe(false);
  });

  it("migrates legacy v1 native persisted data by stripping demo seeds while keeping user data", () => {
    const legacyPreview = defaultPersistedData(false);
    // Simulate a user who upgraded from v1 (no schemaVersion) and added one bookmark & one history item
    const legacySaved = {
      ...legacyPreview,
      schemaVersion: undefined,
      bookmarks: [
        ...legacyPreview.bookmarks,
        { id: "bm-user-1", title: "My Docs", url: "https://mydocs.example", folder: "Work", createdAt: 99 },
      ],
      history: [
        ...legacyPreview.history,
        { url: "https://myvisit.example", title: "My Visit", host: "myvisit.example", visitCount: 1, lastVisit: 99 },
      ],
    };
    const migrated = migrateLegacyNativeData(legacySaved, defaultPersistedData(true));
    expect(migrated.schemaVersion).toBe(2);
    expect(migrated.bookmarks.map((b) => b.id)).toEqual(["bm-user-1"]);
    expect(migrated.history.map((h) => h.url)).toEqual(["https://myvisit.example"]);
    expect(migrated.archivedTabs).toEqual([]);
    expect(migrated.downloads).toEqual([]);
    expect(migrated.boosts).toEqual([]);

    // Real user visit to MDN CSS Grid URL (visitCount=1) must NOT be stripped as a demo seed
    const realVisitMdn = {
      ...defaultPersistedData(true),
      schemaVersion: undefined,
      history: [
        {
          url: "https://developer.mozilla.org/en-US/docs/Web/CSS/grid",
          title: "developer.mozilla.org",
          host: "developer.mozilla.org",
          visitCount: 1,
          lastVisit: 123,
        },
      ],
    };
    const migratedReal = migrateLegacyNativeData(realVisitMdn, defaultPersistedData(true));
    expect(migratedReal.history.length).toBe(1);
    expect(migratedReal.history[0]?.url).toBe("https://developer.mozilla.org/en-US/docs/Web/CSS/grid");
  });

  it("supports multi-profile listing, creation, renaming, and isolated per-profile tab switching in MockZanBridge", async () => {
    const bridge = getZanBridge();
    const info = await bridge.connect();
    expect(info.capabilities).toContain("profiles");

    const initialProfiles = await bridge.listProfiles!();
    expect(initialProfiles.length).toBeGreaterThanOrEqual(2);
    expect(initialProfiles.find((p) => p.active)?.id).toBe("Default");

    const workSnap = await bridge.getSnapshot();
    expect(workSnap.profile?.id).toBe("Default");

    const switched = await bridge.switchProfile!("Profile 1");
    expect(switched).toBe(true);
    const personalSnap = await bridge.getSnapshot();
    expect(personalSnap.profile?.id).toBe("Profile 1");
    expect(personalSnap.tabs.every((t) => !workSnap.tabs.some((w) => w.id === t.id))).toBe(true);

    const created = await bridge.createProfile!("Client A");
    expect(created.name).toBe("Client A");
    await bridge.renameProfile!(created.id, "Client Alpha");
    const after = await bridge.listProfiles!();
    expect(after.find((p) => p.id === created.id)?.name).toBe("Client Alpha");
  });

});

describe("Arc Peek (host capability \"peek\")", () => {
  const catalogCtx = {
    activeTab: null,
    spaces: defaultPersistedData(true).spaces,
    activeSpaceId: "work",
    tabs: [],
    bookmarks: [],
    history: [],
    closedCount: 0,
    isMac: true,
    sidebarCollapsed: false,
    bookmarksBarVisible: false,
    dark: false,
  };

  it("only allows http(s) URLs into Peek, mirroring ZanPeekWidget::IsAllowedUrl", () => {
    expect(isPeekableUrl("https://example.com/a?b=1")).toBe(true);
    expect(isPeekableUrl("http://localhost:8080/")).toBe(true);
    for (const bad of [
      "javascript:alert(1)",
      "JavaScript:alert(1)",
      "file:///etc/passwd",
      "chrome://settings/",
      "chrome://zan-shell.top-chrome/",
      "data:text/html,hi",
      "blob:https://example.com/uuid",
      "about:blank",
      "example.com",
      "",
      null,
      undefined,
    ]) {
      expect(isPeekableUrl(bad)).toBe(false);
    }
    expect(describePeekError(new Error("active_tab_already_split"))).toMatch(/Split View/);
    expect(describePeekError(new Error("something_else"))).toBe("something_else");
  });

  it("re-enables Peek actions in native hosts only when the host advertises \"peek\"", () => {
    const v022 = buildActionCatalog({ ...catalogCtx, isNativeHost: true, canPeek: false });
    expect(v022.some((a) => a.id === "toggle_peek")).toBe(false);
    const withPeek = buildActionCatalog({ ...catalogCtx, isNativeHost: true, canPeek: true });
    expect(withPeek.some((a) => a.id === "toggle_peek")).toBe(true);
    // Boosts / Reader stay preview-only regardless of Peek support.
    expect(withPeek.some((a) => a.id === "toggle_boosts" || a.id === "toggle_reader_mode")).toBe(false);
    const preview = buildActionCatalog({ ...catalogCtx, isNativeHost: false });
    expect(preview.some((a) => a.id === "toggle_peek")).toBe(true);
  });

  it("MockZanBridge opens, renavigates and closes Peek through the snapshot", async () => {
    const bridge = getZanBridge();
    const info = await bridge.connect();
    expect(info.capabilities).toContain("peek");
    const seen: boolean[] = [];
    const off = bridge.on("snapshot", (snap) => seen.push(Boolean(snap.peek?.open)));

    const before = await bridge.getSnapshot();
    expect(before.peek).toEqual({ open: false, url: "", title: "", loading: false });
    expect(await bridge.closePeek!()).toBe(false);

    await expect(bridge.openPeek!("javascript:alert(1)")).rejects.toThrow("peek_url_not_allowed");
    await expect(bridge.openPeek!("file:///etc/passwd")).rejects.toThrow("peek_url_not_allowed");
    await expect(bridge.openPeek!("chrome://settings/")).rejects.toThrow("peek_url_not_allowed");
    expect((await bridge.getSnapshot()).peek?.open).toBe(false);

    expect(await bridge.openPeek!("https://example.com/article")).toBe(true);
    let snap = await bridge.getSnapshot();
    expect(snap.peek).toMatchObject({ open: true, url: "https://example.com/article", title: "example.com" });
    // Peek is not a tab: the tab strip is untouched.
    expect(snap.tabs.length).toBe(before.tabs.length);
    expect(snap.activeTabId).toBe(before.activeTabId);

    expect(await bridge.openPeek!("https://example.org/next")).toBe(true);
    snap = await bridge.getSnapshot();
    expect(snap.peek?.url).toBe("https://example.org/next");

    expect(await bridge.closePeek!()).toBe(true);
    snap = await bridge.getSnapshot();
    expect(snap.peek?.open).toBe(false);
    expect(seen).toEqual([true, true, false]);
    off();
  });

  it("MockZanBridge promotes Peek to a new active tab right after the active tab", async () => {
    const bridge = getZanBridge();
    const before = await bridge.getSnapshot();
    const activeIdx = before.tabs.findIndex((t) => t.active);
    await expect(bridge.promotePeekToTab!()).rejects.toThrow("peek_not_open");

    await bridge.openPeek!("https://example.com/promote");
    expect(await bridge.promotePeekToTab!()).toBe(true);
    const after = await bridge.getSnapshot();
    expect(after.peek?.open).toBe(false);
    expect(after.tabs.length).toBe(before.tabs.length + 1);
    const promoted = after.tabs[activeIdx + 1];
    expect(promoted.url).toBe("https://example.com/promote");
    expect(promoted.active).toBe(true);
    expect(after.activeTabId).toBe(promoted.id);
    expect(after.tabs.filter((t) => t.active).length).toBe(1);
  });

  it("MockZanBridge opens Peek in Split View next to the active tab and refuses an already-split tab", async () => {
    const bridge = getZanBridge();
    const before = await bridge.getSnapshot();
    const active = before.tabs.find((t) => t.active)!;

    await bridge.openPeek!("https://example.com/split");
    expect(await bridge.openPeekInSplit!()).toBe(true);
    const after = await bridge.getSnapshot();
    expect(after.peek?.open).toBe(false);
    const activeAfter = after.tabs.find((t) => t.id === active.id)!;
    const partner = after.tabs.find((t) => t.url === "https://example.com/split")!;
    expect(activeAfter.active).toBe(true);
    expect(partner.active).toBe(false);
    expect(activeAfter.splitId).not.toBeNull();
    expect(partner.splitId).toBe(activeAfter.splitId);
    expect(partner.index).toBe(activeAfter.index + 1);

    // A tab can only belong to one split: Peek stays open and nothing changes.
    await bridge.openPeek!("https://example.com/second");
    await expect(bridge.openPeekInSplit!()).rejects.toThrow("active_tab_already_split");
    const unchanged = await bridge.getSnapshot();
    expect(unchanged.peek?.open).toBe(true);
    expect(unchanged.tabs.length).toBe(after.tabs.length);
  });

  it("MockZanBridge discards Peek when switching Profiles", async () => {
    const bridge = getZanBridge();
    await bridge.openPeek!("https://example.com/work-only");
    await bridge.switchProfile!("Profile 1");
    expect((await bridge.getSnapshot()).peek?.open).toBe(false);
  });

  it("forwards Peek calls from a frozen native window.zan, via invoke() when the methods are absent", async () => {
    const calls: Array<[string, Record<string, unknown> | undefined]> = [];
    const mock = getZanBridge();
    const frozenNative = Object.freeze({
      protocol: mock.protocol,
      connect: mock.connect,
      getSnapshot: mock.getSnapshot,
      invoke: async <T,>(method: string, params?: Record<string, unknown>) => {
        calls.push([method, params]);
        return true as T;
      },
      on: mock.on,
      activateTab: mock.activateTab,
      createTab: mock.createTab,
      closeTab: mock.closeTab,
      moveTab: mock.moveTab,
      setTabPinned: mock.setTabPinned,
      toggleSplit: mock.toggleSplit,
      navigate: mock.navigate,
      executeCommand: mock.executeCommand,
      setSidebarCollapsed: mock.setSidebarCollapsed,
      reloadShell: mock.reloadShell,
    });
    const wrapped = wrapNativeZanBridge(frozenNative);
    await wrapped.openPeek!("https://example.com/");
    await wrapped.closePeek!();
    await wrapped.promotePeekToTab!();
    await wrapped.openPeekInSplit!();
    expect(calls).toEqual([
      ["openPeek", { url: "https://example.com/" }],
      ["closePeek", undefined],
      ["promotePeekToTab", undefined],
      ["openPeekInSplit", undefined],
    ]);

    let direct = "";
    const withMethods = wrapNativeZanBridge(
      Object.freeze({
        ...frozenNative,
        openPeek: async (url: string) => {
          direct = url;
          return true;
        },
      }),
    );
    await withMethods.openPeek!("https://example.net/");
    expect(direct).toBe("https://example.net/");
    expect(calls.length).toBe(4);
  });

});

describe("host-authoritative window routing", () => {
  it("prefers connect().windowId over the locally generated window ID", async () => {
    expect(resolveShellWindowId("zan-win-1", "win-local")).toBe("zan-win-1");
    expect(resolveShellWindowId(undefined, "win-local")).toBe("win-local");
    expect(resolveShellWindowId(null, "win-local")).toBe("win-local");
    expect(resolveShellWindowId("  ", "win-local")).toBe("win-local");

    const a = await getZanBridge().connect();
    const b = await getZanBridge().connect();
    expect(a.windowId).toBeTruthy();
    expect(a.windowId).not.toBe(b.windowId);
    // Two windows of one Profile each match only their own host window ID.
    expect(resolveShellWindowId(a.windowId, "win-a-local")).toBe(a.windowId);
    expect(resolveShellWindowId(b.windowId, "win-a-local")).not.toBe(a.windowId);
  });
});

describe("Chrome extensions bridge (capability \"extensions\")", () => {
  const AD = "cjpalhdlnbpafiamejdnhcphjbkeiagm";
  const VAULT = "aeblfdkhhhdcdjpifhhbdiojplfjncoa";
  const NIGHT = "eimadpbcbfnmbkopoojfekhnkhdbieeh";

  it("advertises extensions and lists pinned-first demo actions with badge/icon", async () => {
    const bridge = createMockZanBridge();
    const info = await bridge.connect();
    expect(info.capabilities).toContain("extensions");
    expect(hostSupportsExtensions(info, bridge)).toBe(true);
    const list = await loadExtensions(bridge, info);
    expect(list.map((e) => e.id)).toEqual([AD, VAULT, NIGHT]);
    expect(pinnedExtensions(list).map((e) => e.id)).toEqual([AD, VAULT]);
    expect(list[0]).toMatchObject({ name: "Ad Shield", badgeText: "12", badgeColor: "#D93025", hasPopup: true });
    for (const e of list) expect(e.iconDataUrl?.startsWith("data:image/")).toBe(true);
  });

  it("degrades honestly on v0.2.2 hosts: no list, no fake extensions, only chrome://extensions", async () => {
    const legacy = createMockZanBridge({ legacyHost: true });
    const info = await legacy.connect();
    // Exactly the 7 capabilities real engine v0.2.2 advertises: profiles and extensions both off.
    expect(info.capabilities).toEqual(["tabs", "split", "pin", "navigate", "commands", "sidebar", "reload"]);
    expect(info.capabilities).not.toContain("profiles");
    expect(info.capabilities).not.toContain("extensions");
    expect(hostSupportsExtensions(info, legacy)).toBe(false);
    expect(legacy.listExtensions).toBeUndefined();
    expect(await loadExtensions(legacy, info)).toEqual([]);

    const before = (await legacy.getSnapshot()).tabs.length;
    expect(await openExtensionsManager(legacy, info)).toBe(true);
    const snap = await legacy.getSnapshot();
    expect(snap.tabs.length).toBe(before + 1);
    expect(snap.tabs.find((t) => t.active)?.url).toBe("chrome://extensions/");

    // A capability-less host never has listExtensions invoked even if the method exists.
    const calls: string[] = [];
    const sneaky = { ...createMockZanBridge(), listExtensions: async () => { calls.push("list"); return []; } };
    expect(await loadExtensions(sneaky, { ...info, capabilities: ["tabs"] })).toEqual([]);
    expect(calls).toEqual([]);
  });

  it("pin toggles persist through the host and emit an extensions event in native order", async () => {
    const bridge = createMockZanBridge();
    const events: ZanExtensionAction[][] = [];
    const unsub = bridge.on("extensions", (list) => events.push(list));
    expect(await bridge.setExtensionPinned!(NIGHT, true)).toBe(true);
    expect(events.at(-1)!.filter((e) => e.pinned).map((e) => e.id)).toEqual([AD, VAULT, NIGHT]);
    expect(await bridge.setExtensionPinned!(AD, false)).toBe(true);
    const latest = await bridge.listExtensions!();
    expect(latest.map((e) => [e.id, e.pinned])).toEqual([
      [VAULT, true],
      [NIGHT, true],
      [AD, false],
    ]);
    unsub();
    await bridge.setExtensionPinned!(AD, true);
    expect(events.length).toBe(2);
    await expect(bridge.setExtensionPinned!("p".repeat(32), true)).rejects.toThrow("extension_not_found");
  });

  it("trigger runs popup actions and fires onClicked (badge toggle) for popup-less actions", async () => {
    const bridge = createMockZanBridge();
    const events: ZanExtensionAction[][] = [];
    bridge.on("extensions", (list) => events.push(list));
    expect(await bridge.triggerExtensionAction!(AD)).toBe(true);
    expect(events.length).toBe(0); // popup actions do not mutate state
    expect(await bridge.triggerExtensionAction!(NIGHT)).toBe(true);
    expect(events.at(-1)!.find((e) => e.id === NIGHT)).toMatchObject({ badgeText: "ON", badgeColor: "#188038" });
    expect(await bridge.triggerExtensionAction!(NIGHT)).toBe(true);
    expect(events.at(-1)!.find((e) => e.id === NIGHT)?.badgeText).toBeUndefined();
    expect(bridge.triggeredExtensionIds).toEqual([AD, NIGHT, NIGHT]);
    await expect(bridge.triggerExtensionAction!("p".repeat(32))).rejects.toThrow("extension_not_found");
  });

  it("routes native extension calls through window.zan methods or invoke() fallbacks", async () => {
    const mock = getZanBridge();
    const invoked: Array<[string, Record<string, unknown> | undefined]> = [];
    const native = Object.freeze({
      ...mock,
      invoke: async <T,>(method: string, params?: Record<string, unknown>) => {
        invoked.push([method, params]);
        return (method === "listExtensions" ? [] : true) as T;
      },
      listExtensions: undefined,
      triggerExtensionAction: undefined,
      setExtensionPinned: undefined,
      openExtensionsPage: undefined,
    }) as unknown as ZanAPI;
    const wrapped = wrapNativeZanBridge(native);
    await wrapped.listExtensions!();
    await wrapped.triggerExtensionAction!(AD);
    await wrapped.setExtensionPinned!(AD, false);
    await wrapped.openExtensionsPage!();
    expect(invoked).toEqual([
      ["listExtensions", undefined],
      ["triggerExtensionAction", { id: AD }],
      ["setExtensionPinned", { id: AD, pinned: false }],
      ["openExtensionsPage", undefined],
    ]);
  });

  it("never lets pinned icons push the Extensions button out of a 240px sidebar", () => {
    // 240px sidebar - 8px*2 padding = 224px usable.
    expect(DEFAULT_EXTENSION_STRIP_WIDTH).toBe(224);
    const fit = maxInlinePinnedExtensions(224);
    expect(fit).toBe(5);
    const used = (n: number) => n * EXTENSION_STRIP_SLOT + 32; // n icons (+gap each) + puzzle button
    expect(used(fit)).toBeLessThanOrEqual(224);
    expect(used(6)).toBeGreaterThan(224); // the old fixed cap of 6 overflowed by 12px
    for (let w = 0; w <= 640; w += 7) {
      const n = maxInlinePinnedExtensions(w);
      if (n > 0) expect(used(n)).toBeLessThanOrEqual(w);
    }
    expect(maxInlinePinnedExtensions(360)).toBe(9);
    expect(maxInlinePinnedExtensions(20)).toBe(0);
    expect(maxInlinePinnedExtensions(Number.NaN)).toBe(0);
  });

  it("validates host payloads and keeps UI helpers bounded", () => {
    const list = normalizeExtensionList([
      { id: AD, name: "Ad Shield", pinned: true, enabled: true, hasPopup: true, badgeText: "1234567", badgeColor: "#ff0000" },
      { id: AD, name: "dup" },
      { id: "not-an-id", name: "bad" },
      { id: VAULT, name: "", iconDataUrl: "javascript:alert(1)", badgeColor: "red" },
      null,
    ]);
    expect(list.map((e) => e.id)).toEqual([AD, VAULT]);
    expect(list[1]).toEqual({ id: VAULT, name: VAULT, pinned: false, enabled: true, hasPopup: false });
    expect(normalizeExtensionList({})).toEqual([]);
    expect(extensionBadgeLabel(list[0].badgeText)).toBe("1234");
    expect(extensionBadgeLabel(undefined)).toBe("");

    const base = normalizeExtensionList([
      { id: AD, name: "A", pinned: true },
      { id: VAULT, name: "B", pinned: false },
      { id: NIGHT, name: "C", pinned: false },
    ]);
    expect(applyPinned(base, NIGHT, true).map((e) => e.id)).toEqual([AD, NIGHT, VAULT]);
    expect(applyPinned(base, AD, false).map((e) => [e.id, e.pinned])).toEqual([
      [AD, false],
      [VAULT, false],
      [NIGHT, false],
    ]);
  });
});

describe("v0.3.0 host primitives wiring (2A–2E)", () => {
  it("builds safe Boost CSS and rejects malformed color/selector payloads", () => {
    const css = buildBoostCss({
      host: "example.com",
      enabled: true,
      bgTint: "#faf6ee",
      textTint: "red; } body { display:none",
      fontFamily: "serif",
      fontScale: 1.15,
      invertDark: true,
      zappedSelectors: [".ads", ".bad { color: red }", "#banner"],
      customCss: "h1 { letter-spacing: -0.02em; }",
    });
    expect(css).toContain("background-color: #faf6ee !important;");
    expect(css).not.toContain("display:none");
    expect(css).toContain("font-size: 115% !important;");
    expect(css).toContain("invert(0.92)");
    expect(css).toContain(".ads, #banner { display: none !important; }");
    expect(css).not.toContain(".bad");
    expect(css).toContain("h1 { letter-spacing: -0.02em; }");

    // Exact hostname preserves www. and rejects non-HTTP(S); bookmark guard rejects mailto:/data:/javascript:
    expect(exactWebHostname("https://www.example.com/a")).toBe("www.example.com");
    expect(exactWebHostname("https://example.com/a")).toBe("example.com");
    expect(exactWebHostname("chrome://settings")).toBe("");
    expect(isDirectOpenableBookmarkUrl("https://example.com")).toBe(true);
    expect(isDirectOpenableBookmarkUrl("http://127.0.0.1:8080/a")).toBe(true);
    expect(isDirectOpenableBookmarkUrl("mailto:lin@example.com")).toBe(false);
    expect(isDirectOpenableBookmarkUrl("data:text/plain,secret")).toBe(false);
    expect(isDirectOpenableBookmarkUrl("javascript:alert(1)")).toBe(false);
  });

  it("opens saved archive/bookmark URLs directly and preserves entries on unsupported scheme or host failure", async () => {
    const openedUrls: string[] = [];
    const okRes = await openDirectSavedUrl("https://example.com/doc", async (u) => {
      openedUrls.push(u);
      return true;
    });
    expect(okRes).toEqual({ opened: true });
    expect(openedUrls).toEqual(["https://example.com/doc"]);

    const badScheme = await openDirectSavedUrl("data:text/plain,private-note", async (u) => {
      openedUrls.push(u);
      return true;
    });
    expect(badScheme).toEqual({ opened: false, reason: "unsupported_scheme" });
    expect(openedUrls).toEqual(["https://example.com/doc"]);

    const hostFalse = await openDirectSavedUrl("https://example.com/fail", async () => false);
    expect(hostFalse).toEqual({ opened: false, reason: "host_rejected" });

    const hostErr = await openDirectSavedUrl("https://example.com/boom", async () => {
      throw new Error("ipc_error");
    });
    expect(hostErr).toEqual({ opened: false, reason: "host_error" });
  });

  it("maps native Chromium downloads, bookmarks, history, and recently closed entries", () => {
    const complete = mapDownloadEntryToLibraryFile({
      id: 42,
      url: "https://cdn.example.com/archive.tar.gz",
      filename: "archive.tar.gz",
      path: "/Users/lin/Downloads/archive.tar.gz",
      state: "complete",
      receivedBytes: 1536 * 1024,
      totalBytes: 1536 * 1024,
      paused: false,
      canOpen: true,
      startTimeMs: 1700000000000,
    });
    expect(complete).toMatchObject({
      id: "dl-42",
      nativeDownloadId: 42,
      canOpen: true,
      ext: "GZ",
      state: "completed",
      progress: 1,
      sourceHost: "cdn.example.com",
    });
    expect(complete.sizeLabel).toBe("1.50 MB");

    const inProg = mapDownloadEntryToLibraryFile({
      id: 43,
      url: "https://cdn.example.com/file.dmg",
      filename: "file.dmg",
      path: "/Users/lin/Downloads/file.dmg",
      state: "in_progress",
      receivedBytes: 256 * 1024,
      totalBytes: 1024 * 1024,
      paused: false,
      canOpen: false,
      startTimeMs: 1700000000000,
    });
    expect(inProg.state).toBe("in_progress");
    expect(inProg.progress).toBe(0.25);
    expect(inProg.stateLabel).toContain("25%");
    expect(formatByteSize(512)).toBe("512 B");

    expect(
      mapNativeBookmark({
        id: "7",
        title: "Docs",
        url: "https://docs.example.com",
        folder: "Bookmarks Bar",
        dateAddedMs: 1234,
      }),
    ).toEqual({
      id: "7",
      title: "Docs",
      url: "https://docs.example.com",
      folder: "Bookmarks Bar",
      createdAt: 1234,
    });

    expect(
      mapNativeHistory({
        url: "https://news.example.com/a",
        title: "Article",
        visitCount: 5,
        lastVisitMs: 5678,
      }),
    ).toMatchObject({
      url: "https://news.example.com/a",
      host: "news.example.com",
      visitCount: 5,
      lastVisit: 5678,
    });

    expect(
      mapNativeClosedTab({ sessionId: 99, url: "https://a.example.com", title: "A", timestampMs: 999 }, "work"),
    ).toMatchObject({
      id: "native-closed-99",
      nativeSessionId: 99,
      spaceId: "work",
      kind: "closed",
    });
  });

  it("gates 2A–2E Command Palette actions strictly by host capabilities (v0.2.2 vs v0.3.0)", () => {
    const baseCtx = {
      activeTab: null,
      spaces: [{ id: "work", name: "Work", theme: spaceThemeFromAccent("#007AFF") }],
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
    };

    const legacyIds = new Set(
      buildActionCatalog({
        ...baseCtx,
        canPeek: false,
        canTabMeta: false,
        canPagePrimitives: false,
        canWindowControls: false,
      }).map((a) => a.id),
    );
    expect(legacyIds.has("toggle_boosts")).toBe(false);
    expect(legacyIds.has("capture_screenshot")).toBe(false);
    expect(legacyIds.has("toggle_top_toolbar")).toBe(false);
    expect(legacyIds.has("open_little_arc")).toBe(false);
    expect(legacyIds.has("duplicate_tab")).toBe(false);

    const v030Ids = new Set(
      buildActionCatalog({
        ...baseCtx,
        canPeek: true,
        canTabMeta: true,
        canPagePrimitives: true,
        canBoosts: false,
        canWindowControls: true,
        topToolbarVisible: true,
      }).map((a) => a.id),
    );
    expect(v030Ids.has("toggle_boosts")).toBe(false);
    expect(v030Ids.has("toggle_reader_mode")).toBe(true);
    expect(v030Ids.has("capture_screenshot")).toBe(true);
    expect(v030Ids.has("duplicate_tab")).toBe(true);
    expect(v030Ids.has("discard_tab")).toBe(true);
    expect(v030Ids.has("toggle_top_toolbar")).toBe(true);
    expect(v030Ids.has("open_little_arc")).toBe(true);
    expect(v030Ids.has("new_window")).toBe(true);
  });

  it("forwards 2A–2E native calls through wrapNativeZanBridge via invoke() fallback", async () => {
    const invoked: Array<[string, unknown]> = [];
    const native = Object.freeze({
      protocol: 1,
      connect: async () => ({
        protocol: 1,
        host: "chromium",
        version: "159.0.8154.59",
        capabilities: ["tabs", "tabMeta", "browserData", "pagePrimitives", "windowControls"],
      }),
      getSnapshot: async () => ({ revision: 1, activeTabId: 1, sidebar: { collapsed: false }, tabs: [] }),
      on: () => () => {},
      invoke: async <T,>(method: string, params?: Record<string, unknown>) => {
        invoked.push([method, params]);
        if (method === "openLittleArc") return "42" as T;
        if (method === "listBookmarks" || method === "listDownloads" || method === "listWindows" || method === "queryHistory") {
          return [] as T;
        }
        return true as T;
      },
    }) as unknown as ZanAPI;
    const wrapped = wrapNativeZanBridge(native);
    const info = await wrapped.connect();
    expect(hostSupportsTabMeta(info)).toBe(true);
    expect(hostSupportsBrowserData(info, wrapped)).toBe(true);
    expect(hostSupportsPagePrimitives(info, wrapped)).toBe(true);
    expect(hostSupportsWindowControls(info, wrapped)).toBe(true);

    await wrapped.setTabMuted!(1, true);
    await wrapped.setTabZoom!(1, 125);
    await wrapped.queryHistory!("docs", 20);
    await wrapped.listBookmarks!();
    await wrapped.listDownloads!();
    await wrapped.openDownload!(7);
    await wrapped.injectStyle!(1, "body{}", "zan-boost");
    await wrapped.setTopToolbarVisible!(false);
    await wrapped.setWindowThemeColor!("#007AFF");
    const winId = await wrapped.openLittleArc!("https://example.com");
    await wrapped.promoteWindowToMain!(winId);

    expect(winId).toBe("42");
    expect(invoked).toEqual([
      ["setTabMuted", { id: 1, muted: true }],
      ["setTabZoom", { id: 1, percent: 125 }],
      ["queryHistory", { query: "docs", limit: 20 }],
      ["listBookmarks", undefined],
      ["listDownloads", undefined],
      ["openDownload", { id: 7 }],
      ["injectStyle", { tabId: 1, css: "body{}", key: "zan-boost" }],
      ["setTopToolbarVisible", { visible: false }],
      ["setWindowThemeColor", { rgbHex: "#007AFF" }],
      ["openLittleArc", { url: "https://example.com" }],
      ["promoteWindowToMain", { sourceWindowId: "42" }],
    ]);
  });

  it("formats staged update and expired-feed notices safely without accepting malformed version strings", () => {
    expect(formatUpdateNotice(null)).toBeNull();
    expect(formatUpdateNotice({ state: "up_to_date" })).toBeNull();

    const shellNotice = formatUpdateNotice({
      state: "staged_shell",
      availableVersion: "0.3.1",
      layer: "shell",
      downloadedBytes: 128611,
    });
    expect(shellNotice).toEqual({
      key: "staged_shell:0.3.1",
      title: "Update 0.3.1 ready",
      detail: "Shell delta · 126 KB · Quit & reopen",
      tone: "ready",
    });

    const malformed = formatUpdateNotice({
      state: "staged_app",
      availableVersion: "<img src=x onerror=alert(1)>",
      layer: "delta",
      downloadedBytes: 920784,
    });
    expect(malformed?.title).toBe("Update ready");
    expect(malformed?.detail).toBe("Incremental · 899 KB · Quit & reopen");

    expect(formatUpdateNotice({ state: "manifest_expired" })?.tone).toBe("warn");
  });

  it("computes midpoint before/after tab drop targets and end-of-list indices accurately", () => {
    const baseInput = {
      sidebarRect: { left: 0, right: 240 },
      favoritesRect: { top: 80, bottom: 132 },
      folders: [{ folderId: "research", top: 140, bottom: 172 }],
      rows: [
        { tabId: 10, container: "pinned" as const, top: 180, bottom: 212 },
        { tabId: 11, container: "pinned" as const, top: 214, bottom: 246 },
        { tabId: 20, container: "today" as const, top: 290, bottom: 322 },
        { tabId: 21, container: "today" as const, top: 324, bottom: 356 },
        { tabId: 22, container: "today" as const, top: 358, bottom: 390 },
      ],
      dividerRect: { top: 254, bottom: 282 },
    };

    // Dragging tab 20 onto top half of tab 21 inserts before tab 21
    expect(computeTabDropTarget({ ...baseInput, clientX: 120, clientY: 332, heldTabId: 20 })).toEqual({
      kind: "today",
      beforeTabId: 21,
      indicatorTabId: 21,
      indicatorEdge: "before",
    });

    // Dragging tab 20 onto bottom half of tab 21 moves it after tab 21 (before tab 22)
    expect(computeTabDropTarget({ ...baseInput, clientX: 120, clientY: 350, heldTabId: 20 })).toEqual({
      kind: "today",
      beforeTabId: 22,
      indicatorTabId: 21,
      indicatorEdge: "after",
    });

    // Dragging tab 20 onto bottom half of last tab 22 appends after tab 22
    expect(computeTabDropTarget({ ...baseInput, clientX: 120, clientY: 382, heldTabId: 20 })).toEqual({
      kind: "today",
      afterTabId: 22,
      indicatorTabId: 22,
      indicatorEdge: "after",
    });

    // Dropping in blank space below Today tabs also appends after last Today tab
    expect(computeTabDropTarget({ ...baseInput, clientX: 120, clientY: 500, heldTabId: 20 })).toEqual({
      kind: "today",
      afterTabId: 22,
      indicatorTabId: 22,
      indicatorEdge: "after",
    });

    // Hovering held tab's own empty slot is a clean no-op
    expect(computeTabDropTarget({ ...baseInput, clientX: 120, clientY: 305, heldTabId: 20 })).toBeNull();

    // Dragging far outside sidebar cancels drop target
    expect(computeTabDropTarget({ ...baseInput, clientX: 320, clientY: 350, heldTabId: 20 })).toBeNull();

    // Verify move index math for afterTabId (both forward and backward moves)
    expect(computeMoveTabIndex(0, 2)).toBe(1);
    expect(computeMoveTabIndexAfter(0, 2)).toBe(2);
    expect(computeMoveTabIndexAfter(2, 0)).toBe(1);
    expect(computeMoveTabIndexAfter(1, 0)).toBe(1);

    // Ghost X damping stays within +/-18px
    expect(clampDragGhostX(200)).toBe(18);
    expect(clampDragGhostX(-200)).toBe(-18);
    expect(clampDragGhostX(20)).toBe(5);
  });

  it("rejects splitting a third tab when the active tab is already split (Wave 6 P0-1)", async () => {
    const bridge = createMockZanBridge();
    await bridge.connect();
    await bridge.createTab("https://one.example");
    await bridge.createTab("https://two.example");
    const snap = await bridge.getSnapshot();
    expect(snap.tabs.length).toBeGreaterThanOrEqual(3);
    const active = snap.tabs.find((t) => t.active)!;
    const otherTabs = snap.tabs.filter((t) => t.id !== active.id);
    // Split active with otherTabs[0]
    await bridge.toggleSplit(otherTabs[0].id);
    const afterSplit = await bridge.getSnapshot();
    expect(afterSplit.tabs.find((t) => t.id === active.id)?.splitId).toBeTruthy();
    // Attempting to split active with a third unsplit tab must reject cleanly instead of clobbering/crashing
    await expect(bridge.toggleSplit(otherTabs[1].id)).rejects.toThrow("active_tab_already_split");
    // Unsplitting an already-split member still works
    await expect(bridge.toggleSplit(otherTabs[0].id)).resolves.toBe(true);
  });

  it("handles IPv6 brackets and mailto/tel/view-source schemes in fallback resolveNavigationInput (Wave 6 P0-7)", () => {
    expect(resolveNavigationInput("[::1]:8080/health")).toBe("http://[::1]:8080/health");
    expect(resolveNavigationInput("[2001:db8::1]")).toBe("http://[2001:db8::1]");
    expect(resolveNavigationInput("mailto:lin@example.com")).toBe("mailto:lin@example.com");
    expect(resolveNavigationInput("tel:+15550100")).toBe("tel:+15550100");
    expect(resolveNavigationInput("view-source:https://example.com")).toBe("view-source:https://example.com");
  });

  it("preserves same-URL tabs across Spaces and folders across incremental cold-start batches without hijacking runtime tabs (Wave 6-B)", () => {
    const validSpaces = new Set(["work", "life", "lab"]);
    const validFolders = new Set(["research", "docs"]);
    const liveSlots = buildLiveWindowTabSlots([
      { url: "https://github.com/org/repo", spaceId: "work", folderId: "research" },
      { url: "https://github.com/org/repo", spaceId: "work", folderId: "docs" },
      { url: "https://github.com/org/repo", spaceId: "life", folderId: "" },
      { url: "chrome://newtab/", spaceId: "lab", folderId: "" },
    ]);
    expect(liveSlots).toEqual({
      "https://github.com/org/repo": [
        { spaceId: "work", folderId: "research" },
        { spaceId: "work", folderId: "docs" },
        { spaceId: "life" },
      ],
    });

    // Cold-start incremental restore: batch 1 delivers tab 501, batch 2 delivers 502 & 503.
    const pool = new Map(Object.entries(liveSlots).map(([k, v]) => [k, v.map((s) => ({ ...s }))]));
    const batch1 = reconcileTabsWithRestorePool(
      [{ id: 501, url: "https://github.com/org/repo" }],
      {},
      {},
      pool,
      {},
      "lab",
      validSpaces,
      validFolders,
      "work",
    );
    expect(batch1.spaces).toEqual({ 501: "work" });
    expect(batch1.folders).toEqual({ 501: "research" });
    expect(pool.get("https://github.com/org/repo")?.length).toBe(2);

    const batch2 = reconcileTabsWithRestorePool(
      [
        { id: 501, url: "https://github.com/org/repo" },
        { id: 502, url: "https://github.com/org/repo" },
        { id: 503, url: "https://github.com/org/repo" },
      ],
      batch1.spaces,
      batch1.folders,
      pool,
      {},
      "lab",
      validSpaces,
      validFolders,
      "work",
    );
    expect(batch2.spaces).toEqual({ 501: "work", 502: "work", 503: "life" });
    expect(batch2.folders).toEqual({ 501: "research", 502: "docs", 503: "" });
    expect(pool.size).toBe(0);

    // After restore finishes (pool === null), opening a brand-new tab at the same URL in "lab" stays in "lab".
    const runtime = reconcileTabsWithRestorePool(
      [
        { id: 501, url: "https://github.com/org/repo" },
        { id: 502, url: "https://github.com/org/repo" },
        { id: 503, url: "https://github.com/org/repo" },
        { id: 504, url: "https://github.com/org/repo" },
      ],
      batch2.spaces,
      batch2.folders,
      null,
      { "https://github.com/org/repo": { spaceId: "work", folderId: "research" } },
      "lab",
      validSpaces,
      validFolders,
      "work",
    );
    expect(runtime.spaces[504]).toBe("lab");
    expect(runtime.folders[504]).toBe("");
  });

  it("claims cold-start window slots by URL overlap across SIGTERM/unclosed exits without stealing live windows", () => {
    const bag = new Map<string, string>();
    const prevWindow = (globalThis as { window?: unknown }).window;
    (globalThis as { window?: unknown }).window = {
      localStorage: {
        getItem: (k: string) => bag.get(k) ?? null,
        setItem: (k: string, v: string) => {
          bag.set(k, v);
        },
        removeItem: (k: string) => {
          bag.delete(k);
        },
      },
    };
    try {
      // Simulate two windows exiting via SIGTERM (closed stays false) with distinct URLs.
      saveWindowTabSlots("win-old-1", { "https://x.example/": [{ spaceId: "life" }] }, false);
      saveWindowTabSlots("win-old-2", { "https://y.example/": [{ spaceId: "lab" }] }, false);

      // Live sibling window must NEVER be stolen even if URLs match.
      const blocked = claimColdStartSlotPool("win-new-live", ["https://x.example/"], new Set(["win-old-1"]));
      expect(blocked.size).toBe(0);

      // Unrelated blank/new window (0 URL overlap) must NOT claim or delete saved records.
      const unrelated = claimColdStartSlotPool("win-new-blank", ["https://z.example/"], new Set());
      expect(unrelated.size).toBe(0);

      // Multi-window restart with new windowIds disambiguates strictly by URL overlap (even with closed=false).
      const pool1 = claimColdStartSlotPool("win-restart-1", ["https://x.example/"], new Set(["win-restart-2"]));
      expect(pool1.get("https://x.example/")).toEqual([{ spaceId: "life" }]);

      const pool2 = claimColdStartSlotPool("win-restart-2", ["https://y.example/"], new Set(["win-restart-1"]));
      expect(pool2.get("https://y.example/")).toEqual([{ spaceId: "lab" }]);

      // markWindowTabSlotsClosed preserves existing slots instead of wiping them on empty teardown snapshots.
      saveWindowTabSlots("win-restart-1", { "https://x.example/": [{ spaceId: "life" }] }, false);
      markWindowTabSlotsClosed("win-restart-1");
      const afterClose = claimColdStartSlotPool("win-restart-3", ["https://x.example/"], new Set());
      expect(afterClose.get("https://x.example/")).toEqual([{ spaceId: "life" }]);
    } finally {
      if (prevWindow === undefined) {
        delete (globalThis as { window?: unknown }).window;
      } else {
        (globalThis as { window?: unknown }).window = prevWindow;
      }
    }
  });

  it("maps dangerous, insecure, and paused/resumable download fields and gates nativePages by capability", async () => {
    const dangerous = mapDownloadEntryToLibraryFile({
      id: 7,
      url: "https://downloads.example.com/setup.exe",
      filename: "setup.exe",
      path: "/tmp/setup.exe",
      state: "in_progress",
      receivedBytes: 1024,
      totalBytes: 2048,
      paused: false,
      canResume: false,
      isDangerous: true,
      dangerType: "DANGEROUS_FILE",
      canOpen: true,
      startTimeMs: 1,
    });
    expect(dangerous.isDangerous).toBe(true);
    expect(dangerous.canOpen).toBe(false);
    expect(dangerous.stateLabel).toContain("Blocked");
    expect(dangerous.dangerType).toBe("DANGEROUS_FILE");

    const insecure = mapDownloadEntryToLibraryFile({
      id: 9,
      url: "http://downloads.example.com/report.zip",
      filename: "report.zip",
      path: "/tmp/report.zip",
      state: "in_progress",
      receivedBytes: 200,
      totalBytes: 400,
      paused: false,
      canResume: false,
      isDangerous: false,
      isInsecure: true,
      dangerType: "INSECURE_DOWNLOAD",
      canOpen: true,
      startTimeMs: 3,
    });
    expect(insecure.isDangerous).toBe(true);
    expect(insecure.canOpen).toBe(false);
    expect(insecure.stateLabel).toContain("Blocked");

    const paused = mapDownloadEntryToLibraryFile({
      id: 8,
      url: "https://downloads.example.com/archive.zip",
      filename: "archive.zip",
      path: "/tmp/archive.zip",
      state: "in_progress",
      receivedBytes: 512,
      totalBytes: 1024,
      paused: true,
      canResume: true,
      isDangerous: false,
      canOpen: false,
      startTimeMs: 2,
    });
    expect(paused.paused).toBe(true);
    expect(paused.canResume).toBe(true);
    expect(paused.stateLabel).toBe("Paused");

    const calls: Array<{ method: string; params?: Record<string, unknown> }> = [];
    const rawHost: ZanAPI = {
      protocol: 1,
      connect: async () => ({
        hostProtocol: 1,
        chromiumVersion: "159.0.8154.59",
        shellDir: "/shell",
        capabilities: ["browserData", "downloadControls", "popupBlocker", "navHistory", "nativePages"],
      }),
      getSnapshot: async () => ({
        revision: 1,
        activeTabId: 1,
        sidebar: { collapsed: false, width: 240, captionInset: { top: 0, left: 0 } },
        tabs: [],
      }),
      invoke: async <T = unknown>(method: string, params?: Record<string, unknown>) => {
        calls.push({ method, params });
        if (method === "listBlockedPopups") return [{ id: 11, url: "https://popup.example" }] as T;
        if (method === "listNavHistory") return { currentIndex: 1, entries: [{ index: 0, title: "Home", url: "https://example.com" }] } as T;
        return true as T;
      },
      on: () => () => {},
      activateTab: async () => true,
      createTab: async () => true,
      closeTab: async () => true,
      moveTab: async () => true,
      setTabPinned: async () => true,
      toggleSplit: async () => true,
      navigate: async () => true,
      executeCommand: async () => true,
      setSidebarCollapsed: async () => true,
      reloadShell: async () => true,
    };
    const wrapped = wrapNativeZanBridge(rawHost);
    const info = await wrapped.connect();
    expect(hostSupportsDownloadControls(info, wrapped)).toBe(true);
    expect(hostSupportsPopupBlocker(info, wrapped)).toBe(true);
    expect(hostSupportsNavHistory(info, wrapped)).toBe(true);
    expect(hostSupportsNativePages(info)).toBe(true);
    expect(hostSupportsNativePages({ ...info, capabilities: ["browserData"] })).toBe(false);

    await wrapped.pauseDownload!(8);
    await wrapped.resumeDownload!(8);
    expect(await wrapped.listBlockedPopups!(1)).toEqual([{ id: 11, url: "https://popup.example" }]);
    await wrapped.allowBlockedPopup!(11, 1);
    expect(await wrapped.listNavHistory!(1)).toEqual({
      currentIndex: 1,
      entries: [{ index: 0, title: "Home", url: "https://example.com" }],
    });
    await wrapped.goToNavIndex!(0, 1);
    expect(calls.map((c) => c.method)).toEqual([
      "pauseDownload",
      "resumeDownload",
      "listBlockedPopups",
      "allowBlockedPopup",
      "listNavHistory",
      "goToNavIndex",
    ]);
  });

  it("supports configurable keyboard shortcuts and yields Cmd/Ctrl+S to Save Page when rebound or disabled", () => {
    const defaults = normalizeShortcutMap(undefined);
    expect(formatShortcutBinding(defaults.toggle_sidebar, true)).toBe("⌘S");
    expect(formatShortcutBinding(defaults.toggle_sidebar, false)).toBe("Ctrl+S");

    const cmdS = { key: "s", code: "KeyS", metaKey: true, ctrlKey: false, shiftKey: false, altKey: false };
    const cmdBackslash = { key: "\\", code: "Backslash", metaKey: true, ctrlKey: false, shiftKey: false, altKey: false };
    expect(matchesShortcutEvent(cmdS, defaults.toggle_sidebar, true)).toBe(true);

    // Rebinding toggle_sidebar to Cmd+\ yields Cmd+S cleanly to native Save Page.
    const rebound = normalizeShortcutMap({ toggle_sidebar: { key: "\\", shift: false, alt: false } });
    expect(matchesShortcutEvent(cmdS, rebound.toggle_sidebar, true)).toBe(false);
    expect(matchesShortcutEvent(cmdBackslash, rebound.toggle_sidebar, true)).toBe(true);
    expect(formatShortcutBinding(rebound.toggle_sidebar, true)).toBe("⌘\\");

    // Disabling a shortcut makes it never match and format as empty.
    const disabled = normalizeShortcutMap({ toggle_sidebar: { key: "" } });
    expect(matchesShortcutEvent(cmdS, disabled.toggle_sidebar, true)).toBe(false);
    expect(formatShortcutBinding(disabled.toggle_sidebar, true)).toBe("");

    // Recording & conflict detection (including Boosts / Bookmarks Bar / Peek / Shortcuts).
    const captured = shortcutBindingFromKeyEvent(
      { key: "|", code: "Backslash", metaKey: true, ctrlKey: false, shiftKey: true, altKey: false },
      true,
    );
    expect(captured).toEqual({ key: "\\", shift: true, alt: false });
    expect(findShortcutConflict(DEFAULT_SHORTCUTS, "toggle_sidebar", captured!)).toBe("toggle_split");
    expect(
      findShortcutConflict(DEFAULT_SHORTCUTS, "toggle_split", { key: "e", shift: true, alt: false }),
    ).toBe("toggle_boosts");
    expect(
      shortcutBindingFromKeyEvent(
        { key: "Meta", code: "MetaLeft", metaKey: true, ctrlKey: false, shiftKey: false, altKey: false },
        true,
      ),
    ).toBeNull();

    // Non-QWERTY layouts (e.g. Dvorak Cmd+T has key="t", code="KeyK") must match logical key, not physical KeyK.
    const dvorakCmdT = { key: "t", code: "KeyK", metaKey: true, ctrlKey: false, shiftKey: false, altKey: false };
    expect(matchesShortcutEvent(dvorakCmdT, GLOBAL_BROWSER_SHORTCUTS.new_tab, true)).toBe(true);
    expect(matchesShortcutEvent(dvorakCmdT, GLOBAL_BROWSER_SHORTCUTS.command_palette, true)).toBe(false);

    // macOS Option+Cmd+S produces key="ß", code="KeyS" — must fall back to physical KeyS.
    const optCmdS = { key: "ß", code: "KeyS", metaKey: true, ctrlKey: false, shiftKey: false, altKey: true };
    expect(shortcutBindingFromKeyEvent(optCmdS, true)).toEqual({ key: "s", shift: false, alt: true });

    // Reserved OS/editing & browser-managed global chords must be blocked and sanitized.
    expect(getReservedShortcutReason({ key: "c", shift: false, alt: false }, true)).toContain("Copy");
    expect(getReservedShortcutReason({ key: "k", shift: false, alt: false }, true)).toContain("Command Bar");
    expect(getReservedShortcutReason({ key: "1", shift: false, alt: false }, true)).toContain("tab 1");
    expect(getReservedShortcutReason({ key: "\\", shift: false, alt: false }, true)).toBeNull();
    const sanitized = normalizeShortcutMap({ copy_url: { key: "c", shift: false, alt: false } });
    expect(sanitized.copy_url).toEqual(DEFAULT_SHORTCUTS.copy_url);
  });

  it("supports Wave 7 sidebar controls, split swap/ratio, tab tear-off (preserving splits), global shortcut toggles & PWA install", async () => {
    const mock = createMockZanBridge();
    const info = await mock.connect();
    expect(info.capabilities).toContain("splitControls");
    expect(info.capabilities).toContain("sidebarControls");
    expect(info.capabilities).toContain("globalShortcuts");
    expect(info.capabilities).toContain("tabTearOff");
    expect(info.capabilities).toContain("pwaInstall");

    // Sidebar width clamping & expand-on-hover toggle
    expect(await mock.setSidebarWidth!(500)).toBe(420);
    expect(await mock.setSidebarWidth!(120)).toBe(180);
    expect(await mock.setSidebarExpandOnHover!(false)).toBe(false);
    let snap = await mock.getSnapshot();
    expect(snap.sidebar.width).toBe(180);
    expect(snap.sidebar.expandOnHover).toBe(false);

    // Split view swap & ratio clamping
    await mock.toggleSplit(snap.tabs[0].id);
    snap = await mock.getSnapshot();
    const splitTabsBefore = snap.tabs.filter((t) => t.splitId !== null).map((t) => t.id);
    expect(splitTabsBefore.length).toBe(2);
    expect(await mock.swapSplitPanes!()).toBe(true);
    snap = await mock.getSnapshot();
    const splitTabsAfter = snap.tabs.filter((t) => t.splitId !== null).map((t) => t.id);
    expect(splitTabsAfter).toEqual([splitTabsBefore[1], splitTabsBefore[0]]);
    expect(await mock.setSplitRatio!(0.95)).toBe(0.8);
    expect(await mock.setSplitRatio!(0.05)).toBe(0.2);

    // Detaching a split tab moves the entire split pair together cleanly
    const countBeforeDetach = snap.tabs.length;
    const newWinId = await mock.detachTabToNewWindow!(splitTabsAfter[0]);
    expect(newWinId.length).toBeGreaterThan(0);
    snap = await mock.getSnapshot();
    expect(snap.tabs.length).toBe(countBeforeDetach - 2);

    // Command catalog gates Wave 7 actions by split & pwaInstallable state
    const activeSplitTab = {
      ...snap.tabs[0],
      spaceId: "work",
      folderId: "",
      favoriteId: "",
      playingAudio: true,
      muted: false,
      inPip: false,
      unloaded: false,
      readerMode: false,
      splitId: "split-1",
    };
    const actionsWithSplitAndPwa = buildActionCatalog({
      activeTab: activeSplitTab,
      spaces: [
        {
          id: "work",
          name: "Work",
          theme: { points: [{ x: 0.5, y: 0.5, hex: "#007AFF" }], mode: "auto", grain: 0, intensity: 1 },
        },
      ],
      activeSpaceId: "work",
      tabs: [activeSplitTab],
      bookmarks: [],
      history: [],
      closedCount: 0,
      isMac: true,
      sidebarCollapsed: false,
      bookmarksBarVisible: false,
      dark: false,
      isNativeHost: true,
      canSplitControls: true,
      pwaInstallable: true,
      canPipControls: true,
    });
    expect(actionsWithSplitAndPwa.some((a) => a.id === "swap_split_panes")).toBe(true);
    expect(actionsWithSplitAndPwa.some((a) => a.id === "reset_split_ratio")).toBe(true);
    expect(actionsWithSplitAndPwa.some((a) => a.id === "install_pwa")).toBe(true);
    expect(actionsWithSplitAndPwa.some((a) => a.id === "toggle_pip")).toBe(true);
    expect(actionsWithSplitAndPwa.some((a) => a.id === "check_for_updates")).toBe(true);

    // Update status formatting & macOS captionInset clearance branches
    const upToDate = describeUpdateStatus(
      { state: "up_to_date", currentVersion: "0.3.3", checkedAt: "2026-12-07T11:00:00Z" },
      "159.0.8154.59",
    );
    expect(upToDate.title).toBe("Zan 0.3.3 is up to date");
    expect(upToDate.tone).toBe("info");
    const staged = describeUpdateStatus({ state: "staged_app", availableVersion: "0.3.4" });
    expect(staged.title).toBe("Update 0.3.4 ready");
    expect(staged.tone).toBe("ready");
    expect(describeUpdateStatus({ state: "readonly_install" }).tone).toBe("warn");
    expect(describeUpdateStatus({ state: "permission_required" }).tone).toBe("warn");
    expect(describeUpdateStatus({ state: "manifest_expired" }).tone).toBe("warn");
    expect(describeUpdateStatus({ state: "error", message: "x".repeat(120) }).detail.length).toBeLessThanOrEqual(72);
    expect(computeTopRowCaptionPadding({ showTrafficLights: false, captionInset: { top: 0, left: 74 } })).toEqual({
      hasCaptionInset: true,
      paddingLeft: 66,
    });
    expect(computeTopRowCaptionPadding({ showTrafficLights: false, captionInset: { top: 38, left: 74 } })).toEqual({
      hasCaptionInset: false,
      paddingLeft: 0,
    });
    expect(computeTopRowCaptionPadding({ showTrafficLights: true, captionInset: { top: 0, left: 80 } })).toEqual({
      hasCaptionInset: false,
      paddingLeft: 0,
    });
    expect(computeTopRowCaptionPadding({ showTrafficLights: false, captionInset: { top: 0, left: 0 } })).toEqual({
      hasCaptionInset: false,
      paddingLeft: 0,
    });

    // Mock PiP toggle & Auto PiP 3-state mode (defaults to Chromium "ask")
    expect(info.capabilities).toContain("pipControls");
    expect(snap.window?.autoPipMode).toBe("ask");
    await mock.setAutoPipMode!("allow");
    snap = await mock.getSnapshot();
    expect(snap.window?.autoPipMode).toBe("allow");
    await mock.setAutoPipMode!("block");
    snap = await mock.getSnapshot();
    expect(snap.window?.autoPipMode).toBe("block");
    const pipTargetId = snap.tabs[0].id;
    await mock.toggleTabPictureInPicture!(pipTargetId);
    snap = await mock.getSnapshot();
    expect(snap.tabs.find((t) => t.id === pipTargetId)?.inPip).toBe(true);
    await mock.toggleTabPictureInPicture!(pipTargetId);
    snap = await mock.getSnapshot();
    expect(snap.tabs.find((t) => t.id === pipTargetId)?.inPip).toBe(false);

    // wrapNativeZanBridge forwards all Wave 7 + PiP methods via invoke() fallback
    const calls: Array<{ method: string; params: Record<string, unknown> | undefined }> = [];
    const fakeNative = Object.freeze({
      protocol: 1,
      connect: async () => info,
      getSnapshot: async () => snap,
      invoke: async (method: string, params?: Record<string, unknown>) => {
        calls.push({ method, params });
        return true;
      },
      on: () => () => {},
      activateTab: async () => true,
      createTab: async () => true,
      closeTab: async () => true,
      moveTab: async () => true,
      setTabPinned: async () => true,
      toggleSplit: async () => true,
      navigate: async () => true,
      executeCommand: async () => true,
      setSidebarCollapsed: async () => true,
      reloadShell: async () => true,
    });
    const wrapped = wrapNativeZanBridge(fakeNative as unknown as Window["zan"]);
    await wrapped.setSidebarWidth!(280);
    await wrapped.setSidebarExpandOnHover!(true);
    await wrapped.swapSplitPanes!(101);
    await wrapped.setSplitRatio!(0.5, 101);
    await wrapped.setDisabledGlobalShortcuts!(["command_palette"]);
    await wrapped.detachTabToNewWindow!(101);
    await wrapped.installPwa!();
    await wrapped.toggleTabPictureInPicture!(101);
    await wrapped.setAutoPipMode!("allow");
    expect(calls.map((c) => c.method)).toEqual([
      "setSidebarWidth",
      "setSidebarExpandOnHover",
      "swapSplitPanes",
      "setSplitRatio",
      "setDisabledGlobalShortcuts",
      "detachTabToNewWindow",
      "installPwa",
      "toggleTabPictureInPicture",
      "setAutoPipMode",
    ]);
  });
});

describe("Wave 8A: Today 12h auto-archive, 30d retention & Arc migration importer", () => {
  it("selects only idle unprotected Today tabs and preserves 30-day archive retention", () => {
    const now = Date.UTC(2026, 11, 7, 12, 0, 0);
    const oldTs = now - 13 * 60 * 60 * 1000;
    const recentTs = now - 2 * 60 * 60 * 1000;
    const mkTab = (overrides: Partial<ShellTab> & { id: number; url: string }): ShellTab => ({
      index: 0,
      title: `Tab ${overrides.id}`,
      pinned: false,
      active: false,
      loading: false,
      splitId: null,
      spaceId: "work",
      folderId: "",
      favoriteId: "",
      playingAudio: false,
      muted: false,
      inPip: false,
      unloaded: false,
      readerMode: false,
      ...overrides,
    });

    const tabs: ShellTab[] = [
      mkTab({ id: 1, url: "https://active.example", active: true }),
      mkTab({ id: 2, url: "https://idle-old.example" }),
      mkTab({ id: 3, url: "https://idle-recent.example" }),
      mkTab({ id: 4, url: "https://audible.example", playingAudio: true }),
      mkTab({ id: 5, url: "https://pip.example", inPip: true }),
      mkTab({ id: 6, url: "https://pinned.example", pinned: true }),
      mkTab({ id: 7, url: "https://fav.example", favoriteId: "fav-1" }),
      mkTab({ id: 8, url: "https://folder.example", folderId: "fl-1" }),
      mkTab({ id: 9, url: "https://split.example", splitId: "split-1" }),
      mkTab({ id: 10, url: "chrome://settings/" }),
      mkTab({ id: 11, url: "https://untracked.example" }),
    ];

    const byId: Record<number, number> = {
      1: oldTs,
      2: oldTs,
      3: recentTs,
      4: oldTs,
      5: oldTs,
      6: oldTs,
      7: oldTs,
      8: oldTs,
      9: oldTs,
      10: oldTs,
    };

    expect(isTabProtectedFromArchive(tabs[0])).toBe(true);
    expect(isTabProtectedFromArchive(tabs[1])).toBe(false);
    expect(isTabProtectedFromArchive(tabs[3])).toBe(true);
    expect(isTabProtectedFromArchive(tabs[4])).toBe(true);
    expect(isTabProtectedFromArchive(tabs[8])).toBe(true);
    expect(isTabProtectedFromArchive(tabs[9])).toBe(true);

    // Off (0) selects nothing
    expect(selectAutoArchiveCandidates(tabs, byId, {}, now, 0)).toEqual([]);
    // 12h selects strictly tab #2 (idle-old)
    const selected = selectAutoArchiveCandidates(tabs, byId, {}, now, 12);
    expect(selected.map((t) => t.id)).toEqual([2]);
    // 24h selects nothing for 13h idle tab
    expect(selectAutoArchiveCandidates(tabs, byId, {}, now, 24)).toEqual([]);
    // Persisted URL fallback works across restarts when tabId is fresh
    const restarted = selectAutoArchiveCandidates(
      [tabs[0], tabs[1]],
      { 1: now },
      { "https://idle-old.example": oldTs },
      now,
      12,
    );
    expect(restarted.map((t) => t.id)).toEqual([2]);
    // Never closes the last remaining tab in a window
    expect(selectAutoArchiveCandidates([tabs[1]], { 2: oldTs }, {}, now, 12)).toEqual([]);

    // 30-day retention pruning + dedupe with native TabRestore
    const pruned = pruneArchivedTabs(
      [
        { id: "fresh", title: "Fresh", url: "https://a.example", spaceId: "work", archivedAt: now - 1000, kind: "archived" },
        {
          id: "expired",
          title: "Old",
          url: "https://b.example",
          spaceId: "work",
          archivedAt: now - ARCHIVED_RETENTION_MS - 1000,
          kind: "archived",
        },
      ],
      now,
    );
    expect(pruned.map((p) => p.id)).toEqual(["fresh"]);

    const merged = mergeArchivedTabLists(
      [
        { id: "native-dup", title: "Fresh", url: "https://a.example", spaceId: "work", archivedAt: now - 2000, kind: "closed" },
        { id: "native-uniq", title: "Other", url: "https://c.example", spaceId: "work", archivedAt: now - 500, kind: "closed" },
      ],
      pruned,
    );
    expect(merged.map((m) => m.id)).toEqual(["native-uniq", "fresh"]);

    expect(normalizeAutoArchiveHours(999)).toBe(12);
    expect(normalizeAutoArchiveHours(0)).toBe(0);
    expect(Object.keys(compactTabActivityMap({ a: 1, b: 2, c: 3 }, 2))).toEqual(["c", "b"]);

    // P1-1 regression: leaving an overnight-active tab A stamps nowMs on departure so A is NOT archived 5 min later.
    const morning = now;
    const prevNight = now - 14 * 60 * 60 * 1000;
    const afterSwitch = reconcileTabActivity(
      [
        mkTab({ id: 1, url: "https://overnight-a.example", active: false }),
        mkTab({ id: 2, url: "https://morning-b.example", active: true }),
      ],
      1, // previously active overnight tab A
      { 1: prevNight, 2: prevNight },
      { "https://overnight-a.example": prevNight },
      morning,
      false,
    );
    expect(afterSwitch.nextById[1]).toBe(morning);
    expect(afterSwitch.nextActiveTabId).toBe(2);
    expect(
      selectAutoArchiveCandidates(
        [
          mkTab({ id: 1, url: "https://overnight-a.example", active: false }),
          mkTab({ id: 2, url: "https://morning-b.example", active: true }),
        ],
        afterSwitch.nextById,
        { "https://overnight-a.example": prevNight, ...afterSwitch.urlUpdates },
        morning + 5 * 60 * 1000,
        12,
      ),
    ).toEqual([]);

    // P1-2 regression: newly opened background tab / Undo-restored tab after restore settles
    // does NOT inherit stale persisted URL timestamp; cold-start restore DOES inherit it.
    const bgOpen = reconcileTabActivity(
      [
        mkTab({ id: 2, url: "https://morning-b.example", active: true }),
        mkTab({ id: 99, url: "https://stale-url.example", active: false }),
      ],
      2,
      { 2: morning },
      { "https://stale-url.example": prevNight },
      morning,
      false, // post-restore
    );
    expect(bgOpen.nextById[99]).toBe(morning);
    const coldRestore = reconcileTabActivity(
      [
        mkTab({ id: 2, url: "https://morning-b.example", active: true }),
        mkTab({ id: 99, url: "https://stale-url.example", active: false }),
      ],
      null,
      {},
      { "https://stale-url.example": prevNight },
      morning,
      true, // cold-start restore
    );
    expect(coldRestore.nextById[99]).toBe(prevNight);
  });

  it("parses Arc StorableSidebar.json (legacy containerIDs & newContainerIDs) and merges idempotently", () => {
    const sampleArc = JSON.stringify({
      sidebar: {
        containers: [
          { global: {} },
          {
            topAppsContainerIDs: ["default", "top-apps-container"],
            spaces: [
              "sp-1",
              {
                id: "sp-1",
                title: "Engineering",
                newContainerIDs: [{ pinned: {} }, "sp1-pinned", { unpinned: {} }, "sp1-unpinned"],
                customInfo: {
                  windowTheme: {
                    background: {
                      single: {
                        _0: {
                          style: {
                            color: {
                              _0: {
                                blendedSingleColor: { red: 0.2, green: 0.4, blue: 0.8 },
                              },
                            },
                          },
                        },
                      },
                    },
                  },
                },
              },
              "sp-2",
              {
                id: "sp-2",
                title: "Reading",
                containerIDs: ["pinned", "sp2-pinned", "unpinned", "sp2-unpinned"],
              },
            ],
            items: [
              "top-apps-container",
              { id: "top-apps-container", childrenIds: ["fav-1", "fav-bad"] },
              "fav-1",
              { id: "fav-1", parentID: "top-apps-container", data: { tab: { savedURL: "https://linear.app", savedTitle: "Linear" } } },
              "fav-bad",
              { id: "fav-bad", parentID: "top-apps-container", data: { tab: { savedURL: "javascript:alert(1)", savedTitle: "XSS" } } },
              "sp1-pinned",
              { id: "sp1-pinned", childrenIds: ["fl-1", "fl-1", "pin-1"] },
              "fl-1",
              { id: "fl-1", parentID: "sp1-pinned", title: "Docs", childrenIds: ["doc-1"], data: { list: {} } },
              "doc-1",
              { id: "doc-1", parentID: "fl-1", data: { tab: { savedURL: "https://react.dev", savedTitle: "React" } } },
              "pin-1",
              { id: "pin-1", parentID: "sp1-pinned", data: { tab: { savedURL: "https://github.com/AFK-surf/zan", savedTitle: "Zan" } } },
              "sp1-unpinned",
              { id: "sp1-unpinned", childrenIds: ["unp-1"] },
              "unp-1",
              { id: "unp-1", parentID: "sp1-unpinned", data: { tab: { savedURL: "https://news.ycombinator.com", savedTitle: "HN" } } },
              "sp2-pinned",
              { id: "sp2-pinned", childrenIds: ["read-1"] },
              "read-1",
              { id: "read-1", parentID: "sp2-pinned", data: { tab: { savedURL: "https://paulgraham.com", savedTitle: "PG" } } },
            ],
          },
        ],
      },
    });

    const preview = parseArcSidebarJson(sampleArc);
    expect(preview.favorites.map((f) => f.url)).toEqual(["https://linear.app/"]);
    expect(preview.spaces.map((s) => s.name)).toEqual(["Engineering", "Reading"]);
    expect(preview.spaces[0].accentHex).toBe("#3366CC");
    expect(preview.totalFolders).toBe(1);
    expect(preview.totalPinnedTabs).toBe(3);
    expect(preview.totalUnpinnedTabs).toBe(1);
    expect(preview.skippedNonHttp).toBe(1);

    const baseData = defaultPersistedData(true);
    baseData.tabMetaByUrl["https://react.dev/"] = { spaceId: "work", folderId: "" };
    const first = mergeArcImportIntoShellData(baseData, preview, { nowMs: 1_700_000_000_000 });
    expect(first.spacesAdded).toBe(2);
    expect(first.foldersAdded).toBe(1);
    expect(first.favoritesAdded).toBe(1);
    expect(first.savedPinsAdded).toBe(3);
    expect(first.bookmarksAdded).toBe(3);
    // Existing user tabMetaByUrl is never clobbered or polluted by Arc imports
    expect(first.nextData.tabMetaByUrl["https://react.dev/"].spaceId).toBe("work");
    expect(first.nextData.tabMetaByUrl["https://github.com/AFK-surf/zan"]).toBeUndefined();
    expect(first.nextData.savedPins?.length).toBe(3);

    // Second merge is strictly idempotent even if the user renamed an imported Space
    const renamed: typeof first.nextData = {
      ...first.nextData,
      spaces: first.nextData.spaces.map((s) => (s.name === "Engineering" ? { ...s, name: "Eng Renamed" } : s)),
    };
    const second = mergeArcImportIntoShellData(renamed, preview, { nowMs: 1_700_000_000_001 });
    expect(second.spacesAdded).toBe(0);
    expect(second.foldersAdded).toBe(0);
    expect(second.favoritesAdded).toBe(0);
    expect(second.savedPinsAdded).toBe(0);
    expect(second.bookmarksAdded).toBe(0);
    expect(second.skippedDuplicates).toBeGreaterThan(0);

    // Optional includeUnpinned adds the unpinned tab cleanly into savedPins & bookmarks
    const withUnpinned = mergeArcImportIntoShellData(first.nextData, preview, {
      includeUnpinned: true,
      nowMs: 1_700_000_000_002,
    });
    expect(withUnpinned.savedPinsAdded).toBe(1);
    expect(withUnpinned.nextData.savedPins?.some((p) => p.url === "https://news.ycombinator.com/")).toBe(true);

    // Native skipBookmarks mode still persists ALL Spaces, Folders, Favorites & savedPins with zero loss
    const nativeMode = mergeArcImportIntoShellData(baseData, preview, {
      skipBookmarks: true,
      nowMs: 1_700_000_000_003,
    });
    expect(nativeMode.spacesAdded).toBe(2);
    expect(nativeMode.foldersAdded).toBe(1);
    expect(nativeMode.favoritesAdded).toBe(1);
    expect(nativeMode.savedPinsAdded).toBe(3);
    expect(nativeMode.bookmarksAdded).toBe(0);
    expect(nativeMode.nextData.bookmarks).toEqual([]);
    expect(nativeMode.nextData.savedPins?.length).toBe(3);

    // Invalid JSON rejected cleanly
    expect(() => parseArcSidebarJson("{not json")).toThrow();
  });

  it("handles adversarial Arc fixtures (Display P3, splitView, nested folders, case-sensitive URLs, empty folders, 15k depth)", () => {
    // 1. Display P3 extended-range floats, splitView, nested folders, case-sensitive URLs,
    // leading sentinel in containerIDs, short topApps id, explicit empty folder, non-string titles,
    // multi-profile same-name Spaces, and 14 Favorites (>12 overflow into savedPins).
    const favItems: unknown[] = [];
    const favChildIds: string[] = [];
    for (let i = 1; i <= 14; i++) {
      const id = `f-${i}`;
      favChildIds.push(id);
      favItems.push(id, { id, parentID: "top1", data: { tab: { savedURL: `https://fav${i}.example.com`, savedTitle: `Fav ${i}` } } });
    }
    const adversarial = JSON.stringify({
      sidebar: {
        containers: [
          {
            topAppsContainerIDs: ["default", "top1"],
            spaces: [
              "sp-p3",
              {
                id: "sp-p3",
                title: "Design",
                containerIDs: ["global", "pinned", "p3-pin", "unpinned", "p3-unpin"],
                customInfo: {
                  windowTheme: {
                    background: {
                      single: {
                        _0: {
                          style: {
                            color: {
                              _0: {
                                blendedSingleColor: { _0: { red: 1.042, green: 0.22, blue: -0.02 } },
                              },
                            },
                          },
                        },
                      },
                    },
                  },
                },
              },
              "sp-grad",
              {
                id: "sp-grad",
                title: 12345, // malformed non-string title must not throw
                newContainerIDs: [{ pinned: {} }, "grad-pin"],
                customInfo: {
                  windowTheme: {
                    background: {
                      single: {
                        _0: {
                          style: {
                            color: {
                              _0: {
                                primaryColors: [{ red: 0.1, green: 0.5, blue: 0.9 }],
                              },
                            },
                          },
                        },
                      },
                    },
                  },
                },
              },
            ],
            items: [
              "top1",
              { id: "top1", childrenIds: favChildIds },
              ...favItems,
              "p3-pin",
              { id: "p3-pin", childrenIds: ["sv-1", "fl-root", "fl-empty", "yt-a", "yt-b", "yt-a", "note-1"] },
              "sv-1",
              { id: "sv-1", parentID: "p3-pin", childrenIds: ["sv-left", "sv-right"], data: { splitView: {} } },
              "sv-left",
              { id: "sv-left", parentID: "sv-1", data: { tab: { savedURL: "https://left.example.com", savedTitle: "Left" } } },
              "sv-right",
              { id: "sv-right", parentID: "sv-1", data: { tab: { savedURL: "https://right.example.com", savedTitle: "Right" } } },
              "fl-root",
              { id: "fl-root", parentID: "p3-pin", title: "Frontend", childrenIds: ["fl-sub"], data: { list: {} } },
              "fl-sub",
              { id: "fl-sub", parentID: "fl-root", title: "React", childrenIds: ["sub-tab"], data: { list: {} } },
              "sub-tab",
              { id: "sub-tab", parentID: "fl-sub", data: { tab: { savedURL: "https://react.dev/learn", savedTitle: "Learn" } } },
              "fl-empty",
              { id: "fl-empty", parentID: "p3-pin", title: "Empty", childrenIds: [], data: { list: {} } },
              "orphan-tab",
              { id: "orphan-tab", parentID: "fl-empty", data: { tab: { savedURL: "https://orphan.example.com", savedTitle: "Orphan" } } },
              "yt-a",
              { id: "yt-a", parentID: "p3-pin", data: { tab: { savedURL: "https://youtube.com/watch?v=AbCdEf", savedTitle: "Video A" } } },
              "yt-b",
              { id: "yt-b", parentID: "p3-pin", data: { tab: { savedURL: "https://youtube.com/watch?v=abcdef", savedTitle: "Video B" } } },
              "note-1",
              { id: "note-1", parentID: "p3-pin", title: "My Note", data: { arcNote: {} } },
            ],
          },
        ],
      },
    });

    const parsed = parseArcSidebarJson(adversarial);
    expect(parsed.favorites.length).toBe(14);
    expect(parsed.spaces[0].accentHex).toBe("#FF3800"); // Display P3 red clamped cleanly, NOT #013800
    expect(parsed.spaces[1].accentHex).toBe("#1A80E6"); // primaryColors fallback
    expect(parsed.spaces[1].name).toBe("Arc Space 2"); // malformed numeric title safely defaulted
    // SplitView flattened into pinnedTabs; NO fake "Folder" created; duplicate yt-a deduped; both case-sensitive YouTube IDs kept
    expect(parsed.spaces[0].folders.map((f) => f.name)).toEqual(["Frontend", "Frontend / React", "Empty"]);
    expect(parsed.spaces[0].folders.find((f) => f.name === "Empty")?.tabs).toEqual([]); // orphan NOT resurrected
    expect(parsed.spaces[0].pinnedTabs.map((t) => t.url)).toEqual([
      "https://left.example.com/",
      "https://right.example.com/",
      "https://youtube.com/watch?v=AbCdEf",
      "https://youtube.com/watch?v=abcdef",
    ]);
    expect(parsed.skippedNonHttp).toBe(1);

    // Merging preserves all 14 favorites (12 in top grid + 2 overflow in "Arc Favorites" savedPins)
    const merged = mergeArcImportIntoShellData(defaultPersistedData(true), parsed, {
      skipBookmarks: true,
      nowMs: 1_700_000_000_100,
    });
    expect(merged.favoritesAdded).toBe(12);
    expect(merged.nextData.folders.some((f) => f.name === "Arc Favorites")).toBe(true);
    expect(merged.nextData.savedPins?.some((p) => p.url === "https://fav13.example.com/")).toBe(true);
    expect(merged.nextData.savedPins?.some((p) => p.url === "https://fav14.example.com/")).toBe(true);
    expect(merged.nextData.savedPins?.some((p) => p.url === "https://youtube.com/watch?v=AbCdEf")).toBe(true);
    expect(merged.nextData.savedPins?.some((p) => p.url === "https://youtube.com/watch?v=abcdef")).toBe(true);

    // 2. Deep 15,000-node nested folder chain must NOT throw RangeError (iterative traversal)
    const deepItems: unknown[] = ["deep-pin", { id: "deep-pin", childrenIds: ["n-0"] }];
    for (let i = 0; i < 15000; i++) {
      deepItems.push(`n-${i}`, {
        id: `n-${i}`,
        title: `L${i}`,
        childrenIds: i < 14999 ? [`n-${i + 1}`] : ["leaf"],
        data: { list: {} },
      });
    }
    deepItems.push("leaf", { id: "leaf", data: { tab: { savedURL: "https://deep.example.com", savedTitle: "Deep" } } });
    const deepParsed = parseArcSidebarJson(
      JSON.stringify({
        sidebar: {
          containers: [
            {
              spaces: ["sp-deep", { id: "sp-deep", title: "Deep", containerIDs: ["pinned", "deep-pin"] }],
              items: deepItems,
            },
          ],
        },
      }),
    );
    expect(deepParsed.totalPinnedTabs).toBe(1);
  });

  it("exposes Import from Arc in Cmd+K action catalog", () => {
    const actions = buildActionCatalog({
      activeTab: null,
      spaces: [],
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
    });
    expect(actions.some((a) => a.id === "import_from_arc")).toBe(true);
  });
});
