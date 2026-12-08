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

    AXUIElementRef app = AXUIElementCreateApplication(pid);
    AXUIElementSetAttributeValue(app, CFSTR("AXEnhancedUserInterface"), kCFBooleanTrue);

    NSMutableArray *out = [NSMutableArray array];
    int count = 0;
    BOOL acted = NO;

    CFTypeRef wins = NULL;
    if (AXUIElementCopyAttributeValue(app, kAXWindowsAttribute, &wins) == kAXErrorSuccess && wins) {
      if (CFGetTypeID(wins) == CFArrayGetTypeID()) {
        for (id w in (__bridge NSArray *)wins) {
          walkTree((__bridge AXUIElementRef)w, 0, out, &count, wantLabel, mode, &acted);
          if (acted) break;
        }
      }
      CFRelease(wins);
    }
    CFRelease(app);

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

function ensureMacAxHelper() {
  if (cachedMacHelper && fs.existsSync(cachedMacHelper)) return cachedMacHelper;
  cachedMacTmpDir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-ax-helper-"));
  const srcPath = path.join(cachedMacTmpDir, "ax_helper.m");
  const binPath = path.join(cachedMacTmpDir, "ax_helper");
  fs.writeFileSync(srcPath, MAC_AX_SRC);
  execFileSync(
    "clang",
    ["-O2", "-fobjc-arc", "-framework", "ApplicationServices", "-framework", "Foundation", srcPath, "-o", binPath],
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

function runWinUia(mode, pid, label = "") {
  const ps = `
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes
$root = [System.Windows.Automation.AutomationElement]::RootElement
$pidCond = New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ProcessIdProperty, [int]${Number(pid)})
$wins = $root.FindAll([System.Windows.Automation.TreeScope]::Children, $pidCond)
$mode = $env:ZAN_UIA_MODE
$want = $env:ZAN_UIA_LABEL
if ($mode -eq "list") {
  $items = @()
  foreach ($w in $wins) {
    $all = $w.FindAll([System.Windows.Automation.TreeScope]::Descendants, [System.Windows.Automation.Condition]::TrueCondition)
    foreach ($el in $all) {
      $n = $el.Current.Name
      if ($n) { $items += @{ role = $el.Current.ControlType.ProgrammaticName; title = $n; description = $n; value = "" } }
    }
  }
  ConvertTo-Json -Compress -Depth 3 @($items)
  exit 0
}
foreach ($w in $wins) {
  $nameCond = New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::NameProperty, $want)
  $el = $w.FindFirst([System.Windows.Automation.TreeScope]::Descendants, $nameCond)
  if ($null -ne $el -and $mode -eq "press") {
    $pat = $null
    if ($el.TryGetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern, [ref]$pat)) {
      $pat.Invoke()
      exit 0
    }
  }
}
exit 3
`;
  return execFileSync("powershell", ["-NoProfile", "-Command", ps], {
    encoding: "utf8",
    timeout: 15000,
    env: { ...process.env, ZAN_UIA_MODE: mode, ZAN_UIA_LABEL: label },
  });
}

export function listNativeAxNodes(pid) {
  if (process.platform === "darwin") {
    const bin = ensureMacAxHelper();
    const out = execFileSync(bin, ["list", String(pid)], { encoding: "utf8", timeout: 15000 }).trim();
    return out ? JSON.parse(out) : [];
  }
  if (process.platform === "win32") {
    const out = runWinUia("list", pid).trim();
    if (!out) return [];
    const parsed = JSON.parse(out);
    return Array.isArray(parsed) ? parsed : [parsed];
  }
  throw new Error(`Unsupported OS for native GPU AX verification: ${process.platform}`);
}

export function hasNativeAxLabel(nodes, exactLabel) {
  return nodes.some((n) => n.description === exactLabel || n.title === exactLabel);
}

export function pressNativeAxLabel(pid, exactLabel) {
  if (process.platform === "darwin") {
    const bin = ensureMacAxHelper();
    execFileSync(bin, ["press", String(pid), exactLabel], { stdio: "pipe", timeout: 15000 });
    return;
  }
  if (process.platform === "win32") {
    runWinUia("press", pid, exactLabel);
    return;
  }
  throw new Error(`Unsupported OS for native GPU AX press: ${process.platform}`);
}

export async function waitForNativeAxLabel(pid, exactLabel, timeoutMs = 15000) {
  const deadline = Date.now() + timeoutMs;
  let lastLabels = [];
  while (Date.now() < deadline) {
    const nodes = listNativeAxNodes(pid);
    if (hasNativeAxLabel(nodes, exactLabel)) return nodes;
    lastLabels = [...new Set(nodes.map((n) => n.description || n.title).filter(Boolean))].slice(0, 25);
    await new Promise((r) => setTimeout(r, 200));
  }
  throw new Error(
    `Timed out waiting for native GPU AX label "${exactLabel}" on pid ${pid} (saw: ${JSON.stringify(lastLabels)})`,
  );
}
