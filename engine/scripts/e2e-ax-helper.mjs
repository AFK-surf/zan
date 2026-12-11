/**
 * Cross-platform OS Accessibility / UI Automation helper for verifying and driving
 * Zan's native GPU (Pion + Invar) sidebar inside real Chromium M159 (`e2e-real-engine.mjs`).
 *
 * - macOS: compiles a tiny ObjC helper using `AXUIElementCreateApplication(pid)` once per process.
 * - Windows: uses built-in PowerShell + `UIAutomationClient` (`System.Windows.Automation`).
 */
import { execFileSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";

const windowsInput = fileURLToPath(new URL("../../ui/scripts/real_browser/windows.py", import.meta.url));

const MAC_AX_SRC = String.raw`
#import <ApplicationServices/ApplicationServices.h>
#import <Foundation/Foundation.h>

static NSString *copyAttrStr(AXUIElementRef el, CFStringRef attr) {
  CFTypeRef val = NULL;
  if (AXUIElementCopyAttributeValue(el, attr, &val) != kAXErrorSuccess || !val) return @"";
  NSString *out = @"";
  if (CFGetTypeID(val) == CFStringGetTypeID()) {
    out = [NSString stringWithString:(__bridge NSString *)val];
  }
  CFRelease(val);
  return out;
}

static void walkTree(AXUIElementRef el, int depth, NSMutableArray *out, int *count,
                     NSString *wantLabel, NSString *mode, BOOL *acted) {
  if (!el || depth > 22 || *count > 5000 || *acted) return;
  (*count)++;

  NSString *role = copyAttrStr(el, kAXRoleAttribute);
  // Never allow web page DOM buttons inside AXWebArea to hijack native GPU sidebar presses.
  if ([mode isEqualToString:@"press"] && [role isEqualToString:@"AXWebArea"]) {
    return;
  }
  NSString *title = copyAttrStr(el, kAXTitleAttribute);
  NSString *desc = copyAttrStr(el, kAXDescriptionAttribute);
  NSString *val = copyAttrStr(el, kAXValueAttribute);

  if ([mode isEqualToString:@"list"]) {
    if (title.length > 0 || desc.length > 0 || val.length > 0) {
      [out addObject:@{ @"role": role, @"title": title, @"description": desc, @"value": val }];
    }
  } else if (wantLabel.length > 0 && ([desc isEqualToString:wantLabel] || [title isEqualToString:wantLabel])) {
    if ([mode isEqualToString:@"press"] && AXUIElementPerformAction(el, kAXPressAction) == kAXErrorSuccess) {
      *acted = YES;
      return;
    }
  }

  CFTypeRef kids = NULL;
  if (AXUIElementCopyAttributeValue(el, kAXChildrenAttribute, &kids) == kAXErrorSuccess && kids) {
    if (CFGetTypeID(kids) == CFArrayGetTypeID()) {
      for (id item in (__bridge NSArray *)kids) {
        walkTree((__bridge AXUIElementRef)item, depth + 1, out, count, wantLabel, mode, acted);
        if (*acted) break;
      }
    }
    CFRelease(kids);
  }
}

static BOOL windowMatchesTitle(AXUIElementRef win, NSString *wantWinTitle) {
  if (wantWinTitle.length == 0) return YES;
  NSString *t = copyAttrStr(win, kAXTitleAttribute);
  if ([t isEqualToString:wantWinTitle] || [t containsString:wantWinTitle]) return YES;
  NSMutableArray *nodes = [NSMutableArray array];
  int count = 0;
  BOOL acted = NO;
  walkTree(win, 0, nodes, &count, @"", @"list", &acted);
  for (NSDictionary *n in nodes) {
    NSString *nt = n[@"title"] ?: @"";
    NSString *nd = n[@"description"] ?: @"";
    if ([nt isEqualToString:wantWinTitle] || [nd isEqualToString:wantWinTitle]) return YES;
  }
  return NO;
}

int main(int argc, const char **argv) {
  @autoreleasepool {
    if (argc < 3) return 2;
    if (!AXIsProcessTrusted()) {
      fprintf(stderr, "AX_UNTRUSTED: Accessibility permission is not granted for this runner.\n");
      return 4;
    }
    NSString *mode = [NSString stringWithUTF8String:argv[1]];
    pid_t pid = (pid_t)atoi(argv[2]);
    NSString *wantLabel = argc >= 4 ? [NSString stringWithUTF8String:argv[3]] : @"";
    NSString *wantWinTitle = argc >= 5 ? [NSString stringWithUTF8String:argv[4]] : @"";

    AXUIElementRef app = AXUIElementCreateApplication(pid);
    AXUIElementSetAttributeValue(app, CFSTR("AXEnhancedUserInterface"), kCFBooleanTrue);

    NSMutableArray *out = [NSMutableArray array];
    int count = 0;
    BOOL acted = NO;
    int status = 0;

    CFTypeRef wins = NULL;
    if (AXUIElementCopyAttributeValue(app, kAXWindowsAttribute, &wins) == kAXErrorSuccess && wins) {
      if (CFGetTypeID(wins) == CFArrayGetTypeID()) {
        NSArray *winArr = (__bridge NSArray *)wins;
        NSMutableArray *selected = [NSMutableArray array];
        if (wantWinTitle.length > 0) {
          for (id w in winArr) {
            if (windowMatchesTitle((__bridge AXUIElementRef)w, wantWinTitle)) {
              [selected addObject:w];
            }
          }
          if (selected.count == 0) {
            fprintf(stderr, "WINDOW_NOT_FOUND: no native AX window matched %s\n", wantWinTitle.UTF8String);
            status = 5;
          } else if (selected.count > 1) {
            fprintf(stderr, "AMBIGUOUS_NATIVE_WINDOW: %lu windows matched %s\n", (unsigned long)selected.count, wantWinTitle.UTF8String);
            status = 6;
          }
        } else if (winArr.count == 1) {
          [selected addObject:winArr[0]];
        } else if (winArr.count > 1) {
          CFTypeRef primary = NULL;
          if (AXUIElementCopyAttributeValue(app, kAXFocusedWindowAttribute, &primary) != kAXErrorSuccess || !primary) {
            AXUIElementCopyAttributeValue(app, kAXMainWindowAttribute, &primary);
          }
          if (primary) {
            [selected addObject:(__bridge id)primary];
            CFRelease(primary);
          } else {
            fprintf(stderr, "AMBIGUOUS_NATIVE_WINDOW: %lu windows for pid %d and no focused/main window\n", (unsigned long)winArr.count, pid);
            status = 6;
          }
        }
        if (status == 0) {
          for (id w in selected) {
            walkTree((__bridge AXUIElementRef)w, 0, out, &count, wantLabel, mode, &acted);
            if (acted) break;
          }
        }
      }
      CFRelease(wins);
    }
    CFRelease(app);

    if (status != 0) return status;
    if ([mode isEqualToString:@"list"]) {
      NSData *json = [NSJSONSerialization dataWithJSONObject:out options:0 error:nil];
      fwrite(json.bytes, 1, json.length, stdout);
      fputc('\n', stdout);
      return 0;
    }
    return acted ? 0 : 3;
  }
}
`;

let cachedMacHelper = "";
let cachedMacTmpDir = "";

export function ensureMacAxHelper() {
  if (cachedMacHelper && fs.existsSync(cachedMacHelper)) return cachedMacHelper;
  cachedMacTmpDir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-ax-helper-"));
  const srcPath = path.join(cachedMacTmpDir, "ax_helper.m");
  const binPath = path.join(cachedMacTmpDir, "ax_helper");
  fs.writeFileSync(srcPath, MAC_AX_SRC);
  execFileSync(
    "clang",
    ["-O2", "-Wall", "-Wextra", "-Werror", "-fobjc-arc", "-framework", "ApplicationServices", "-framework", "Foundation", srcPath, "-o", binPath],
    { stdio: "pipe" },
  );
  cachedMacHelper = binPath;
  process.once("exit", () => {
    try {
      fs.rmSync(cachedMacTmpDir, { recursive: true, force: true });
    } catch {}
  });
  return cachedMacHelper;
}

export function selectSingleNativeWindow(windows, { windowTitle = "", hwnd = 0, foregroundHwnd = 0 } = {}) {
  if (!Array.isArray(windows) || windows.length === 0) {
    throw new Error("WINDOW_NOT_FOUND: no native top-level windows found for target PID");
  }
  if (Number.isInteger(hwnd) && hwnd > 0) {
    const matched = windows.filter((w) => w && w.hwnd === hwnd);
    if (matched.length === 0) {
      throw new Error(`WINDOW_NOT_FOUND: no native window matched hwnd=${hwnd}`);
    }
    if (matched.length > 1) {
      throw new Error(`AMBIGUOUS_NATIVE_WINDOW: ${matched.length} windows matched hwnd=${hwnd}`);
    }
    return matched[0];
  }
  const wantTitle = typeof windowTitle === "string" ? windowTitle.trim() : "";
  if (wantTitle.length > 0) {
    const matched = windows.filter(
      (w) =>
        w &&
        ((typeof w.title === "string" && (w.title === wantTitle || w.title.includes(wantTitle))) ||
          (Array.isArray(w.labels) && w.labels.includes(wantTitle))),
    );
    if (matched.length === 0) {
      throw new Error(`WINDOW_NOT_FOUND: no native window matched title=${JSON.stringify(wantTitle)}`);
    }
    if (matched.length > 1) {
      throw new Error(`AMBIGUOUS_NATIVE_WINDOW: ${matched.length} windows matched title=${JSON.stringify(wantTitle)}`);
    }
    return matched[0];
  }
  if (windows.length === 1) return windows[0];
  if (Number.isInteger(foregroundHwnd) && foregroundHwnd > 0) {
    const fg = windows.filter((w) => w && w.hwnd === foregroundHwnd);
    if (fg.length === 1) return fg[0];
  }
  throw new Error(`AMBIGUOUS_NATIVE_WINDOW: ${windows.length} windows exist for PID; specify windowTitle or hwnd`);
}

function runWinUia(mode, pid, label = "", { windowTitle = "", hwnd = 0 } = {}) {
  const ps = `
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes
Add-Type @"
using System;
using System.Runtime.InteropServices;
public static class ZanWinFg {
  [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
}
"@
$root = [System.Windows.Automation.AutomationElement]::RootElement
$pidCond = New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ProcessIdProperty, [int]${Number(pid)})
$rawWins = @($root.FindAll([System.Windows.Automation.TreeScope]::Children, $pidCond))
$mode = $env:ZAN_UIA_MODE
$want = $env:ZAN_UIA_LABEL
$wantWin = $env:ZAN_UIA_WINDOW_TITLE
$wantHwnd = if ($env:ZAN_UIA_HWND) { [int64]$env:ZAN_UIA_HWND } else { 0 }
$selected = @()
if ($wantHwnd -gt 0) {
  $selected = @($rawWins | Where-Object { [int64]$_.Current.NativeWindowHandle -eq $wantHwnd })
  if ($selected.Count -eq 0) { [Console]::Error.WriteLine("WINDOW_NOT_FOUND"); exit 5 }
} elseif ($wantWin) {
  foreach ($w in $rawWins) {
    $wn = [string]$w.Current.Name
    if ($wn -and $wn.Contains($wantWin)) {
      $selected += $w
      continue
    }
    $nameCond = New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::NameProperty, $wantWin)
    if ($null -ne $w.FindFirst([System.Windows.Automation.TreeScope]::Descendants, $nameCond)) {
      $selected += $w
    }
  }
  if ($selected.Count -eq 0) { [Console]::Error.WriteLine("WINDOW_NOT_FOUND"); exit 5 }
  if ($selected.Count -gt 1) { [Console]::Error.WriteLine("AMBIGUOUS_NATIVE_WINDOW"); exit 6 }
} elseif ($rawWins.Count -eq 1) {
  $selected = $rawWins
} elseif ($rawWins.Count -gt 1) {
  $fg = [int64][ZanWinFg]::GetForegroundWindow()
  $selected = @($rawWins | Where-Object { [int64]$_.Current.NativeWindowHandle -eq $fg })
  if ($selected.Count -ne 1) { [Console]::Error.WriteLine("AMBIGUOUS_NATIVE_WINDOW"); exit 6 }
}
if ($mode -eq "list") {
  $items = @()
  foreach ($w in $selected) {
    $all = $w.FindAll([System.Windows.Automation.TreeScope]::Descendants, [System.Windows.Automation.Condition]::TrueCondition)
    foreach ($el in $all) {
      $n = $el.Current.Name
      if ($n) { $items += @{ role = $el.Current.ControlType.ProgrammaticName; title = $n; description = $n; value = "" } }
    }
  }
  ConvertTo-Json -Compress -Depth 3 @($items)
  exit 0
}
function Find-NativeControl($node, $targetName, $depth) {
  if ($null -eq $node -or $depth -gt 22) { return $null }
  if ($node.Current.ControlType -eq [System.Windows.Automation.ControlType]::Document) { return $null }
  if ($node.Current.Name -eq $targetName) {
    $pat = $null
    if ($node.TryGetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern, [ref]$pat)) {
      return $pat
    }
  }
  $walker = [System.Windows.Automation.TreeWalker]::ControlViewWalker
  $child = $walker.GetFirstChild($node)
  while ($null -ne $child) {
    $hit = Find-NativeControl $child $targetName ($depth + 1)
    if ($null -ne $hit) { return $hit }
    $child = $walker.GetNextSibling($child)
  }
  return $null
}
foreach ($w in $selected) {
  $pat = Find-NativeControl $w $want 0
  if ($null -ne $pat -and $mode -eq "press") {
    $pat.Invoke()
    exit 0
  }
}
exit 3
`;
  return execFileSync("powershell", ["-NoProfile", "-Command", ps], {
    encoding: "utf8",
    timeout: 15000,
    maxBuffer: 16 * 1024 * 1024,
    env: {
      ...process.env,
      ZAN_UIA_MODE: mode,
      ZAN_UIA_LABEL: label,
      ZAN_UIA_WINDOW_TITLE: windowTitle || "",
      ZAN_UIA_HWND: hwnd ? String(hwnd) : "",
    },
  });
}

export function listNativeAxNodes(pid, opts = {}) {
  const windowTitle = opts?.windowTitle || "";
  const hwnd = opts?.hwnd || 0;
  if (process.platform === "darwin") {
    const bin = ensureMacAxHelper();
    const args = ["list", String(pid), "", ...(windowTitle ? [windowTitle] : [])];
    const out = execFileSync(bin, args, { encoding: "utf8", timeout: 15000, maxBuffer: 16 * 1024 * 1024 }).trim();
    return out ? JSON.parse(out) : [];
  }
  if (process.platform === "win32") {
    if (opts.python && !hwnd) {
      const out = execFileSync(opts.python, [windowsInput, String(pid), windowTitle], {
        encoding: "utf8", timeout: 10000, windowsHide: true,
      });
      return JSON.parse(out).map(title => ({ title }));
    }
    const out = runWinUia("list", pid, "", { windowTitle, hwnd }).trim();
    if (!out) return [];
    const parsed = JSON.parse(out);
    return Array.isArray(parsed) ? parsed : [parsed];
  }
  throw new Error(`Unsupported OS for native GPU AX verification: ${process.platform}`);
}

export function hasNativeAxLabel(nodes, exactLabel) {
  return nodes.some((n) => n.description === exactLabel || n.title === exactLabel);
}

export function pressNativeAxLabel(pid, exactLabel, opts = {}) {
  const windowTitle = opts?.windowTitle || "";
  const hwnd = opts?.hwnd || 0;
  if (process.platform === "darwin") {
    const bin = ensureMacAxHelper();
    const args = ["press", String(pid), exactLabel, ...(windowTitle ? [windowTitle] : [])];
    execFileSync(bin, args, { stdio: "pipe", timeout: 15000 });
    return;
  }
  if (process.platform === "win32") {
    if (opts.python && !hwnd) {
      execFileSync(opts.python, [windowsInput, String(pid), windowTitle, exactLabel], {
        timeout: 10000, windowsHide: true,
      });
      return;
    }
    runWinUia("press", pid, exactLabel, { windowTitle, hwnd });
    return;
  }
  throw new Error(`Unsupported OS for native GPU AX press: ${process.platform}`);
}

export async function waitForNativeAxLabel(pid, exactLabel, timeoutMs = 15000, opts = {}) {
  const deadline = Date.now() + timeoutMs;
  let lastLabels = [];
  while (Date.now() < deadline) {
    try {
      const nodes = listNativeAxNodes(pid, opts);
      if (hasNativeAxLabel(nodes, exactLabel)) return nodes;
      lastLabels = [...new Set(nodes.map((n) => n.description || n.title).filter(Boolean))].slice(0, 25);
    } catch (err) {
      if (err && (err.status === 4 || err.status === 6)) {
        throw err;
      }
    }
    await new Promise((r) => setTimeout(r, 200));
  }
  throw new Error(
    `Timed out waiting for native GPU AX label "${exactLabel}" on pid ${pid} (saw: ${JSON.stringify(lastLabels)})`,
  );
}
