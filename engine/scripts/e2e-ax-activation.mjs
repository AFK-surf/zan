#!/usr/bin/env node
// Judges how far an assistive client can push Zan's accessibility on macOS, level by level.
//
// Chromium's own word on its state (the data chrome://accessibility draws, read over CDP: the browser's modes and,
// where the page is shown, the judge's page's own) is taken after each request and must be exactly the state named:
//   1. the client sets AXEnhancedUserInterface and AXManualAccessibility on the application, as input source
//      switchers, input methods and launchers do to whichever application is frontmost
//        -> native APIs on, nothing else; off before the set, and the attribute reads back true after it
//   2. Input Source Pro's whole sequence for an application it does not list as a browser (focused application,
//      the two attributes, the application's role, an observer with its notifications, then every second the focused
//      element, the caret of a focused text field and the focused window's geometry), for 10 s
//        -> as level 1, in every sample
//   3. the client goes for the web contents, each way in a browser of its own after level 1's set:
//      a. it asks the application for its focused element -> as level 1
//      b. it walks the window as Input Source Pro does for the browsers it lists (role and URL of each element,
//         down to the first AXWebArea) -> the basic tree (native and web), and a later walk finds the page's button
//      c. it hit-tests the page and asks the element it gets for its role -> the basic tree
//      d. it hit-tests the same point again -> the page's button, some hundred milliseconds later
//      e. (inside the browser only) the page's container is asked for its children, which is what a walk asks of
//         it, before anything touched the application element -> nothing turns on; after level 1's set -> basic
//   4. the system says Switch Control (4a) or Voice Control (4b) is on, and the client does level 1
//        -> everything but the screen reader mode
//   5. VoiceOver, reported and not part of the verdict (Zan with VoiceOver on is not a supported combination in
//      this version; the patch leaves VoiceOver's own path as upstream has it): on after level 1 -> everything, off
//      again -> exactly level 1's state; on and off after level 4 -> level 4's state stays; 5b: on first, Switch
//      Control and the set meanwhile, off -> level 4's state
// A level whose request did not happen (the browser raised, a walk saw no element, the signal was not there) has no
// verdict; a level whose starting point was not reached is not run further.
//
// Three ways to make the requests, named in the report's "mode":
//   node e2e-ax-activation.mjs --app /Applications/Zan.app
//       "accessibility API from outside": a helper of its own drives the macOS accessibility API, so the terminal it
//       runs in needs the Accessibility permission (exit 2 without it), and the screen must be unlocked for level 3.
//       Quit other tools that set the attribute first, or they are judged with it. Levels 1 to 3, so exit 3 at best;
//       --voiceover then waits for Command-F5 twice (level 5, by hand); --system-signal instead judges level 4 alone
//       on a machine where Switch Control or Voice Control was turned on by hand (the judge asks macOS whether one
//       is). Level 3d also reports the notifications the client was sent after its first hit-test.
//   node e2e-ax-activation.mjs --app <ad-hoc signed host>/Chromium.app --self-query
//       "accessibility API on itself": a library loaded into the browser (DYLD_INSERT_LIBRARIES, so only a host
//       without the hardened runtime) makes the same accessibility API calls on the browser's own pid. They go
//       through the accessibility server of AppKit, without the trip between processes, and need no permission.
//   node e2e-ax-activation.mjs --app <ad-hoc signed host>/Chromium.app --in-process
//       "in-process entry points": that library calls the methods AppKit calls for those requests. A simulation of
//       the requests, not the accessibility API; the only one that sees windows under a locked screen (it starts
//       the browser with --disable-backgrounding-occluded-windows, so that pages are shown there too).
//       A request for the focused element counts only if it reached the page's container (the library counts the
//       calls that arrive there; without a key window it asks the page's window, the container first responder):
//       where it did not, levels 2 and 3a say so and are not judged on it.
//   In the last two, level 4 is a faked NSWorkspace.switchControlEnabled (4a) and a faked answer to the browser's
//   read of Voice Control's preference (4b), and VoiceOver the call Chromium's own NSWorkspace observer makes.
//   A line that starts "same" or "diff" is such a reported state: as expected, or not.
//   --expect-unpatched   pass only on the behaviour before the fix (level 1 ends in the screen reader mode)
//   --observe SECONDS    touch nothing: launch, wait, and report what the tools on this machine did to it (exit 3)
//   --json FILE          write the report there; anything after -- goes to the browser's command line
//
// One file, no dependency on the repository: Node 22+ and clang (it compiles its helper at run time).
// Exit 0: as expected. 1: the browser did otherwise. 2: no verdict (no permission, launch failed, the browser exited
// or stopped answering): the report then says NOT JUDGED, and a run that ends any other way without a verdict is 2 too.
// 3: what ran was as expected, and a level could not be judged (the report's "partial" says which and why).
import { execFile, execFileSync, spawn } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { promisify } from "node:util";

const BUTTON = "Zan AX judge button";
const PAGE_URL = "data:text/html,<title>Zan AX judge";
const PAGE = `data:text/html,<title>Zan AX judge</title><body style="margin:0"><input autofocus style="display:block;box-sizing:border-box;width:100vw;height:30px"><button style="width:100vw;height:calc(100vh - 30px)">${BUTTON}</button>`;

// The macOS accessibility API as a client uses it, on the application of a pid. Shared by the helper that runs outside
// the browser and by the library inside it (--self-query). The call order of "write", "isp" and "ispwalk" is Input
// Source Pro's (github.com/runjuu/InputSourcePro at 6346e5cc: NSRunningApplication.swift, AXSwift.swift,
// NSRunningApplication+WindowInfo.swift, QueryWebAreaService.swift).
const AX_SRC = String.raw`
#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
static NSString *str(AXUIElementRef el, CFStringRef attr) {
  CFTypeRef v = NULL;
  if (AXUIElementCopyAttributeValue(el, attr, &v) != kAXErrorSuccess || !v) return @"";
  NSString *s = CFGetTypeID(v) == CFStringGetTypeID() ? [NSString stringWithString:(__bridge NSString *)v] : @"";
  CFRelease(v);
  return s;
}
static NSDictionary *describe(AXUIElementRef el) {
  return el ? @{ @"role": str(el, kAXRoleAttribute), @"title": str(el, kAXTitleAttribute),
                 @"description": str(el, kAXDescriptionAttribute) } : @{};
}
static AXUIElementRef copyElement(AXUIElementRef el, CFStringRef attr, AXError *err) {
  CFTypeRef v = NULL;
  AXError e = AXUIElementCopyAttributeValue(el, attr, &v);
  if (err) *err = e;
  if (e != kAXErrorSuccess || !v) return NULL;
  if (CFGetTypeID(v) != AXUIElementGetTypeID()) { CFRelease(v); return NULL; }
  return (AXUIElementRef)v;
}
static NSNumber *readError(AXUIElementRef el, CFStringRef attr) {
  CFTypeRef v = NULL;
  AXError e = AXUIElementCopyAttributeValue(el, attr, &v);
  if (v) CFRelease(v);
  return @((int)e);
}
static NSNumber *paramError(AXUIElementRef el, CFStringRef attr, CFTypeRef param) {
  CFTypeRef v = NULL;
  AXError e = AXUIElementCopyParameterizedAttributeValue(el, attr, param, &v);
  if (v) CFRelease(v);
  return @((int)e);
}
// is it settable, is it already true, set it (set = NO stops before the set)
static NSDictionary *activation(AXUIElementRef app, BOOL set) {
  NSMutableDictionary *o = [NSMutableDictionary dictionary];
  for (NSString *name in @[@"AXEnhancedUserInterface", @"AXManualAccessibility"]) {
    CFStringRef attr = (__bridge CFStringRef)name;
    NSMutableDictionary *d = [NSMutableDictionary dictionary];
    Boolean settable = false;
    d[@"settableError"] = @((int)AXUIElementIsAttributeSettable(app, attr, &settable));
    d[@"settable"] = @((BOOL)settable);
    if (settable) {
      CFTypeRef v = NULL;
      d[@"readError"] = @((int)AXUIElementCopyAttributeValue(app, attr, &v));
      BOOL was = v == kCFBooleanTrue;
      if (v) CFRelease(v);
      d[@"was"] = @(was);
      if (set && !was) d[@"setError"] = @((int)AXUIElementSetAttributeValue(app, attr, kCFBooleanTrue));
    }
    o[name] = d;
  }
  return o;
}
// the caret of a focused text field: its area, then text markers (web content), then character ranges
static NSDictionary *caret(AXUIElementRef el) {
  NSMutableDictionary *o = [NSMutableDictionary dictionary];
  AXError e;
  AXUIElementRef parent = copyElement(el, kAXParentAttribute, &e);
  o[@"parentError"] = @((int)e);
  if (parent) {
    o[@"parentRole"] = str(parent, kAXRoleAttribute);
    o[@"parentPosition"] = readError(parent, kAXPositionAttribute);
    o[@"parentSize"] = readError(parent, kAXSizeAttribute);
    CFRelease(parent);
  }
  o[@"position"] = readError(el, kAXPositionAttribute);
  o[@"size"] = readError(el, kAXSizeAttribute);
  CFTypeRef markers = NULL;
  AXError me = AXUIElementCopyAttributeValue(el, CFSTR("AXSelectedTextMarkerRange"), &markers);
  o[@"selectedTextMarkerRange"] = @((int)me);
  if (markers) {
    NSNumber *bounds = paramError(el, CFSTR("AXBoundsForTextMarkerRange"), markers);
    o[@"boundsForTextMarkerRange"] = bounds;
    o[@"lengthForTextMarkerRange"] = paramError(el, CFSTR("AXLengthForTextMarkerRange"), markers);
    CFRelease(markers);
    if (bounds.intValue == kAXErrorSuccess) return o;
  }
  CFTypeRef range = NULL;
  AXError re = AXUIElementCopyAttributeValue(el, kAXSelectedTextRangeAttribute, &range);
  o[@"selectedTextRange"] = @((int)re);
  if (range) {
    NSNumber *bounds = paramError(el, kAXBoundsForRangeParameterizedAttribute, range);
    o[@"boundsForRange"] = bounds;
    CFRelease(range);
    if (bounds.intValue == kAXErrorSuccess) return o;
    o[@"visibleCharacterRange"] = readError(el, kAXVisibleCharacterRangeAttribute);
    o[@"value"] = readError(el, kAXValueAttribute);
  }
  return o;
}
// what every notification and every second ask for: the focused element, the caret, the focused window's geometry
static NSDictionary *ispRound(AXUIElementRef app, AXUIElementRef sys) {
  NSMutableDictionary *o = [NSMutableDictionary dictionary];
  AXError e;
  AXUIElementRef f = copyElement(app, kAXFocusedUIElementAttribute, &e);
  o[@"applicationFocusError"] = @((int)e);
  if (f) {
    o[@"applicationFocusRole"] = str(f, kAXRoleAttribute);
    o[@"applicationFocusSubrole"] = str(f, kAXSubroleAttribute);
    CFRelease(f);
  }
  AXUIElementRef sf = copyElement(sys, kAXFocusedUIElementAttribute, &e);
  o[@"systemFocusError"] = @((int)e);
  if (sf) {
    NSString *role = str(sf, kAXRoleAttribute);
    o[@"systemFocusRole"] = role;
    if ([@[@"AXTextArea", @"AXTextField", @"AXComboBox"] containsObject:role]) o[@"caret"] = caret(sf);
    CFRelease(sf);
  }
  for (NSString *name in @[@"AXFocusedWindow", @"AXMainWindow"]) {
    AXUIElementRef w = copyElement(app, (__bridge CFStringRef)name, &e);
    NSMutableDictionary *d = [NSMutableDictionary dictionaryWithObject:@((int)e) forKey:@"error"];
    BOOL usable = NO;
    if (w) {
      NSString *subrole = str(w, kAXSubroleAttribute);
      d[@"subrole"] = subrole;
      if ([@[@"AXStandardWindow", @"AXDialog", @"AXSystemDialog"] containsObject:subrole]) {
        d[@"positionError"] = readError(w, kAXPositionAttribute);
        d[@"sizeError"] = readError(w, kAXSizeAttribute);
        usable = YES;
      }
      CFRelease(w);
    }
    o[name] = d;
    if (usable) break;
  }
  return o;
}
static int notified;
static void onNotification(AXObserverRef observer, AXUIElementRef element, CFStringRef name, void *context) { notified++; }
static NSMutableArray *heard;
static CFAbsoluteTime heardFrom;
static void onNamed(AXObserverRef observer, AXUIElementRef element, CFStringRef name, void *context) {
  [heard addObject:@{ @"name": (__bridge NSString *)name, @"ms": @((int)((CFAbsoluteTimeGetCurrent() - heardFrom) * 1000)) }];
}
static BOOL isButton(NSDictionary *d, NSString *want) {
  return [d[@"role"] isEqual:@"AXButton"] && ([d[@"title"] isEqual:want] || [d[@"description"] isEqual:want]);
}
static NSDictionary *axAnswer(NSArray<NSString *> *a, pid_t pid) {
  NSString *cmd = a[0];
  NSMutableDictionary *out = [NSMutableDictionary dictionary];
  AXUIElementRef app = AXUIElementCreateApplication(pid);
  AXUIElementSetMessagingTimeout(app, 5.0);
  if ([cmd isEqualToString:@"front"]) {
    CFTypeRef v = NULL;
    AXUIElementCopyAttributeValue(app, kAXFrontmostAttribute, &v);
    out[@"frontmost"] = @(v == kCFBooleanTrue);
    if (v) CFRelease(v);
    v = NULL;
    AXError e = AXUIElementCopyAttributeValue(app, CFSTR("AXEnhancedUserInterface"), &v);
    out[@"enhancedUserInterface"] = e == kAXErrorSuccess ? @(v == kCFBooleanTrue) : @(NO);
    if (v) CFRelease(v);
    NSDictionary *session = CFBridgingRelease(CGSessionCopyCurrentDictionary());
    out[@"locked"] = @([session[@"CGSSessionScreenIsLocked"] boolValue]);
    out[@"trusted"] = @((BOOL)AXIsProcessTrusted());
  } else if ([cmd isEqualToString:@"read"]) {
    [out addEntriesFromDictionary:activation(app, NO)];
  } else if ([cmd isEqualToString:@"write"]) {
    [out addEntriesFromDictionary:activation(app, YES)];
  } else if ([cmd isEqualToString:@"isp"]) {
    double seconds = a.count > 1 ? a[1].doubleValue : 10;
    AXUIElementRef sys = AXUIElementCreateSystemWide();
    AXUIElementSetMessagingTimeout(sys, 5.0);
    // the frontmost application changed
    AXError e;
    AXUIElementRef front = copyElement(sys, kAXFocusedApplicationAttribute, &e);
    pid_t frontPid = 0;
    if (front) { AXUIElementGetPid(front, &frontPid); CFRelease(front); }
    out[@"focusedApplication"] = @{ @"error": @((int)e), @"isTheBrowser": @(frontPid == pid) };
    out[@"activation"] = activation(app, YES);
    // its observer, half a second later
    [NSThread sleepForTimeInterval:0.5];
    out[@"applicationRole"] = str(app, kAXRoleAttribute);
    AXObserverRef observer = NULL;
    NSMutableDictionary *observed = [NSMutableDictionary dictionary];
    observed[@"createError"] = @((int)AXObserverCreate(pid, onNotification, &observer));
    if (observer) {
      CFRunLoopAddSource(CFRunLoopGetCurrent(), AXObserverGetRunLoopSource(observer), kCFRunLoopDefaultMode);
      str(app, kAXRoleAttribute);
      for (NSString *name in @[@"AXFocusedUIElementChanged", @"AXSelectedTextChanged", @"AXFocusedWindowChanged", @"AXWindowCreated"]) {
        observed[name] = @((int)AXObserverAddNotification(observer, app, (__bridge CFStringRef)name, NULL));
      }
    }
    out[@"observer"] = observed;
    out[@"activationAgain"] = activation(app, YES);
    // then on every notification, and every second
    NSMutableArray *rounds = [NSMutableArray array];
    int count = 0, seen = notified;
    CFAbsoluteTime end = CFAbsoluteTimeGetCurrent() + seconds, due = 0;
    while (CFAbsoluteTimeGetCurrent() < end) {
      if (notified != seen || CFAbsoluteTimeGetCurrent() >= due) {
        seen = notified;
        due = CFAbsoluteTimeGetCurrent() + 1;
        NSDictionary *round = ispRound(app, sys);
        if (count++ < 30) [rounds addObject:round];
      }
      CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, true);
    }
    out[@"rounds"] = rounds; out[@"roundCount"] = @(count); out[@"notifications"] = @(notified);
    if (observer) {
      CFRunLoopRemoveSource(CFRunLoopGetCurrent(), AXObserverGetRunLoopSource(observer), kCFRunLoopDefaultMode);
      CFRelease(observer);
    }
    CFRelease(sys);
  } else if ([cmd isEqualToString:@"ispwalk"]) {
    // the focused window's document, then role and URL of each element down to the first web areas, 2,048 at most
    AXError e;
    AXUIElementRef window = copyElement(app, kAXFocusedWindowAttribute, &e);
    out[@"focusedWindowError"] = @((int)e);
    if (!window) {
      window = copyElement(app, kAXMainWindowAttribute, &e);
      out[@"mainWindowError"] = @((int)e);
    }
    int visited = 0, dropped = 0, webAreas = 0;
    NSMutableDictionary *roles = [NSMutableDictionary dictionary];
    NSMutableArray *urls = [NSMutableArray array];
    if (window) {
      out[@"document"] = str(window, kAXDocumentAttribute);
      NSMutableArray *stack = [NSMutableArray arrayWithObject:(__bridge id)window];
      CFRelease(window);
      while (visited < 2048 && stack.count) {
        id node = stack.lastObject;
        [stack removeLastObject];
        visited++;
        AXUIElementRef el = (__bridge AXUIElementRef)node;
        CFArrayRef values = NULL;
        NSArray *both = nil;
        if (AXUIElementCopyMultipleAttributeValues(el, (__bridge CFArrayRef)@[@"AXRole", @"AXURL"], 0, &values) == kAXErrorSuccess && values) both = CFBridgingRelease(values);
        NSString *role = both.count > 0 && [both[0] isKindOfClass:[NSString class]] ? both[0] : nil;
        if (!role) { dropped++; continue; }
        roles[role] = @([roles[role] intValue] + 1);
        if ([role isEqualToString:@"AXWebArea"]) {
          webAreas++;
          if (both.count > 1 && [both[1] isKindOfClass:[NSURL class]]) [urls addObject:[both[1] absoluteString]];
          continue;
        }
        BOOL rows = [role isEqualToString:@"AXTable"] || [role isEqualToString:@"AXOutline"];
        CFTypeRef kids = NULL;
        if (AXUIElementCopyAttributeValue(el, rows ? kAXVisibleRowsAttribute : kAXChildrenAttribute, &kids) == kAXErrorSuccess && kids) {
          if (CFGetTypeID(kids) == CFArrayGetTypeID()) [stack addObjectsFromArray:(__bridge NSArray *)kids];
          CFRelease(kids);
        }
      }
    }
    out[@"visited"] = @(visited); out[@"dropped"] = @(dropped); out[@"webAreas"] = @(webAreas);
    out[@"roles"] = roles; out[@"urls"] = urls;
  } else if ([cmd isEqualToString:@"walk"]) {
    // every element the children of the application lead to, each asked for its role
    NSString *want = a.count > 1 ? [[a subarrayWithRange:NSMakeRange(1, a.count - 1)] componentsJoinedByString:@" "] : @"";
    out[@"application"] = describe(app);
    NSMutableArray *stack = [NSMutableArray arrayWithObject:(__bridge id)app];
    NSMutableSet *seen = [NSMutableSet set];
    int nodes = 0, webAreas = 0, buttons = 0;
    while (stack.count && nodes < 20000) {
      id node = stack.lastObject;
      [stack removeLastObject];
      if ([seen containsObject:node]) continue;
      [seen addObject:node];
      nodes++;
      AXUIElementRef el = (__bridge AXUIElementRef)node;
      NSString *role = str(el, kAXRoleAttribute);
      if ([role isEqualToString:@"AXWebArea"]) webAreas++;
      if ([role isEqualToString:@"AXButton"] && want.length &&
          ([str(el, kAXTitleAttribute) isEqualToString:want] || [str(el, kAXDescriptionAttribute) isEqualToString:want])) buttons++;
      if ([role isEqualToString:@"AXMenuBar"]) continue;
      CFTypeRef kids = NULL;
      if (AXUIElementCopyAttributeValue(el, kAXChildrenAttribute, &kids) == kAXErrorSuccess && kids) {
        if (CFGetTypeID(kids) == CFArrayGetTypeID()) [stack addObjectsFromArray:(__bridge NSArray *)kids];
        CFRelease(kids);
      }
    }
    out[@"nodes"] = @(nodes); out[@"webAreas"] = @(webAreas); out[@"buttons"] = @(buttons);
  } else if ([cmd isEqualToString:@"focus"]) {
    AXError e;
    AXUIElementRef el = copyElement(app, kAXFocusedUIElementAttribute, &e);
    out[@"error"] = @((int)e);
    out[@"element"] = describe(el);
    if (el) CFRelease(el);
  } else if ([cmd isEqualToString:@"hit"] && a.count > 2) {
    // "bare": the element at the point is taken and asked nothing
    AXUIElementRef el = NULL;
    out[@"error"] = @((int)AXUIElementCopyElementAtPosition(app, a[1].floatValue, a[2].floatValue, &el));
    out[@"returned"] = @((BOOL)(el != NULL));
    if (!(a.count > 3 && [a[3] isEqualToString:@"bare"])) out[@"element"] = describe(el);
    if (el) CFRelease(el);
  } else if ([cmd isEqualToString:@"hitwait"] && a.count > 4) {
    // after the first hit-test: what the client is told, and how long until the same point gives the page's button
    // (from outside only: inside the browser the judge repeats "hit" instead, and hears no notification)
    NSString *want = [[a subarrayWithRange:NSMakeRange(4, a.count - 4)] componentsJoinedByString:@" "];
    heard = [NSMutableArray array];
    heardFrom = CFAbsoluteTimeGetCurrent();
    AXObserverRef observer = NULL;
    NSMutableDictionary *observed = [NSMutableDictionary dictionary];
    observed[@"createError"] = @((int)AXObserverCreate(pid, onNamed, &observer));
    if (observer) {
      CFRunLoopAddSource(CFRunLoopGetCurrent(), AXObserverGetRunLoopSource(observer), kCFRunLoopDefaultMode);
      for (NSString *name in @[@"AXLoadComplete", @"AXLayoutComplete", @"AXFocusedUIElementChanged", @"AXValueChanged"]) {
        observed[name] = @((int)AXObserverAddNotification(observer, app, (__bridge CFStringRef)name, NULL));
      }
    }
    int hits = 0;
    NSDictionary *last = @{};
    CFAbsoluteTime end = heardFrom + a[3].doubleValue, due = 0;
    while (CFAbsoluteTimeGetCurrent() < end) {
      if (CFAbsoluteTimeGetCurrent() >= due) {
        due = CFAbsoluteTimeGetCurrent() + 0.25;
        AXUIElementRef el = NULL;
        AXUIElementCopyElementAtPosition(app, a[1].floatValue, a[2].floatValue, &el);
        hits++;
        last = describe(el);
        if (el) CFRelease(el);
        if (isButton(last, want)) { out[@"buttonAfterMs"] = @((int)((CFAbsoluteTimeGetCurrent() - heardFrom) * 1000)); break; }
      }
      CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, true);
    }
    out[@"hits"] = @(hits); out[@"element"] = last; out[@"observer"] = observed; out[@"notifications"] = heard;
    if (observer) {
      CFRunLoopRemoveSource(CFRunLoopGetCurrent(), AXObserverGetRunLoopSource(observer), kCFRunLoopDefaultMode);
      CFRelease(observer);
    }
  } else if ([cmd isEqualToString:@"signals"]) {
    // what macOS says of the two assistive technologies the browser asks it about
    out[@"switchControl"] = @([NSWorkspace sharedWorkspace].switchControlEnabled);
    CFStringRef domain = CFSTR("com.apple.Accessibility");
    CFPreferencesAppSynchronize(domain);
    Boolean valid = false;
    Boolean on = CFPreferencesGetAppBooleanValue(CFSTR("CommandAndControlEnabled"), domain, &valid);
    out[@"voiceControl"] = @((BOOL)(on && valid));
  }
  CFRelease(app);
  return out;
}`;

// The helper outside the browser: ax <command> <pid> [...]; one JSON object on stdout.
const CLIENT_SRC = String.raw`
int main(int argc, const char **argv) {
  @autoreleasepool {
    NSMutableArray<NSString *> *a = [NSMutableArray array];
    for (int i = 1; i < argc; i++) if (i != 2) [a addObject:@(argv[i])];
    NSDictionary *out = @{};
    if (a.count && [a[0] isEqualToString:@"trusted"]) {
      out = @{ @"trusted": @((BOOL)AXIsProcessTrusted()) };
    } else if (argc > 2) {
      pid_t pid = (pid_t)atoi(argv[2]);
      if ([a[0] isEqualToString:@"activate"]) {
        [[NSRunningApplication runningApplicationWithProcessIdentifier:pid] activateWithOptions:NSApplicationActivateAllWindows];
        AXUIElementRef app = AXUIElementCreateApplication(pid);
        AXUIElementSetAttributeValue(app, kAXFrontmostAttribute, kCFBooleanTrue);
        CFRelease(app);
      } else {
        out = axAnswer(a, pid);
      }
    }
    NSData *json = [NSJSONSerialization dataWithJSONObject:out options:0 error:nil];
    fwrite(json.bytes, 1, json.length, stdout);
  }
  return 0;
}`;

// The library inside the browser process. Commands arrive as $ZAN_AX_JUDGE_DIR/cmd and are answered in
// $ZAN_AX_JUDGE_DIR/res. With $ZAN_AX_JUDGE_SELF the requests of a client go through the accessibility API on the
// browser's own pid; otherwise they are the methods AppKit calls for them.
const INJECT_SRC = String.raw`
#import <objc/runtime.h>
static NSString *dir;
static BOOL selfQuery;
static NSString *text(id o, SEL s) {
  if (![o respondsToSelector:s]) return @"";
  id v = ((id (*)(id, SEL))[o methodForSelector:s])(o, s);
  return [v isKindOfClass:[NSString class]] ? v : @"";
}
static NSDictionary *describeObject(id o) {
  return o ? @{ @"role": text(o, @selector(accessibilityRole)), @"title": text(o, @selector(accessibilityTitle)),
                @"description": text(o, @selector(accessibilityLabel)), @"class": NSStringFromClass([o class]) } : @{};
}
static void containers(NSView *v, NSMutableArray *out) {
  if ([NSStringFromClass([v class]) isEqualToString:@"RenderWidgetHostViewCocoa"] && !v.hiddenOrHasHiddenAncestor) [out addObject:v];
  for (NSView *s in v.subviews) containers(s, out);
}
static BOOL yes(id self, SEL _cmd) { return YES; }
// Voice Control has no API: the browser reads its switch from a preference, which is answered here once faked on.
// (dyld puts this in place of the function for every image but this one.)
static BOOL fakeVoiceControl;
static Boolean judgeGetAppBooleanValue(CFStringRef key, CFStringRef application, Boolean *valid) {
  if (fakeVoiceControl && CFEqual(key, CFSTR("CommandAndControlEnabled"))) {
    if (valid) *valid = true;
    return true;
  }
  return CFPreferencesGetAppBooleanValue(key, application, valid);
}
__attribute__((used, section("__DATA,__interpose"))) static const struct { const void *replacement, *original; } interposed[] = {
  { (const void *)judgeGetAppBooleanValue, (const void *)CFPreferencesGetAppBooleanValue },
};
// A request for the focused element says something about web content only if it arrives at the page: at its
// container, which is where Chromium could answer it by turning web content on. Counted here, on the way in.
static int containerFocusRequests;
static void countContainerFocusRequests(void) {
  static BOOL counting;
  Class container = NSClassFromString(@"RenderWidgetHostViewCocoa");
  Method m = container ? class_getInstanceMethod(container, @selector(accessibilityFocusedUIElement)) : NULL;
  if (counting || !m) return;
  counting = YES;
  IMP original = method_getImplementation(m);
  class_replaceMethod(container, @selector(accessibilityFocusedUIElement), imp_implementationWithBlock(^id(id view) {
    containerFocusRequests++;
    return ((id (*)(id, SEL))original)(view, @selector(accessibilityFocusedUIElement));
  }), method_getTypeEncoding(m));
}
// The application asked for its focused element, as AppKit asks it for a client. It passes the request to its key
// window, which a browser behind a locked screen or another application does not have: the page's window is then
// asked itself, with the page's container its first responder as it is when the page has the focus.
static NSDictionary *focusRequest(void) {
  countContainerFocusRequests();
  const int before = containerFocusRequests;
  NSMutableDictionary *o = [NSMutableDictionary dictionary];
  id focus = [NSApp accessibilityFocusedUIElement];
  o[@"asked"] = @"the application";
  if (containerFocusRequests == before && !NSApp.keyWindow) {
    NSMutableArray<NSView *> *found = [NSMutableArray array];
    for (NSWindow *w in NSApp.windows) if (w.visible && w.contentView) containers(w.contentView, found);
    NSWindow *window = found.firstObject.window;
    if (window) {
      if (window.firstResponder != found.firstObject) [window makeFirstResponder:found.firstObject];
      o[@"containerIsFirstResponder"] = @((BOOL)(window.firstResponder == found.firstObject));
      focus = [window accessibilityFocusedUIElement];
      o[@"asked"] = @"the page's window (the application has no key window)";
    }
  }
  BOOL element = [focus respondsToSelector:@selector(isAccessibilityElement)] && [focus isAccessibilityElement];
  o[@"returned"] = @((BOOL)(focus != nil));
  o[@"class"] = focus ? NSStringFromClass([focus class]) : @"";
  o[@"element"] = element ? describeObject(focus) : @{};
  o[@"reachedContainer"] = @(containerFocusRequests - before);
  return o;
}
static id hitTest(NSArray<NSString *> *a) {
  // AppKit hit-tests in screen coordinates from the bottom left of the primary screen
  NSPoint p = NSMakePoint(a[1].doubleValue, NSMaxY(NSScreen.screens.firstObject.frame) - a[2].doubleValue);
  for (NSWindow *w in NSApp.orderedWindows) {
    id el = w.visible && NSPointInRect(p, w.frame) ? [w accessibilityHitTest:p] : nil;
    if (el) return el;
  }
  return nil;
}
static NSDictionary *answer(NSArray<NSString *> *a) {
  NSString *cmd = a[0];
  NSMutableDictionary *out = [NSMutableDictionary dictionary];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
  if ([cmd isEqualToString:@"activate"]) {
    [NSApp activateIgnoringOtherApps:YES];
    for (NSWindow *w in NSApp.windows) if (w.visible && w.canBecomeKeyWindow) { [w makeKeyAndOrderFront:nil]; break; }
  } else if ([cmd isEqualToString:@"front"]) {
    out[@"frontmost"] = @(NSApp.active);
    out[@"keyWindow"] = @(NSApp.keyWindow != nil);
    NSDictionary *session = CFBridgingRelease(CGSessionCopyCurrentDictionary());
    out[@"locked"] = @([session[@"CGSSessionScreenIsLocked"] boolValue]);
  } else if ([cmd isEqualToString:@"read"]) {
    out[@"settable"] = @([NSApp accessibilityIsAttributeSettable:@"AXEnhancedUserInterface"]);
    out[@"was"] = @([[NSApp accessibilityAttributeValue:@"AXEnhancedUserInterface"] boolValue]);
  } else if ([cmd isEqualToString:@"write"]) {
    [NSApp accessibilitySetValue:@YES forAttribute:@"AXEnhancedUserInterface"];
    [NSApp accessibilitySetValue:@YES forAttribute:@"AXManualAccessibility"];
  } else if ([cmd isEqualToString:@"isp"]) {
    // one round of Input Source Pro's requests to the application element
    [NSApp accessibilitySetValue:@YES forAttribute:@"AXEnhancedUserInterface"];
    [NSApp accessibilitySetValue:@YES forAttribute:@"AXManualAccessibility"];
    out[@"applicationRole"] = text(NSApp, @selector(accessibilityRole));
    // (through the accessibility server an element that says it is not one, as a web contents container without a
    // tree does, comes back as "no value" without being asked for its role: seen with --self-query)
    out[@"applicationFocus"] = focusRequest();
    for (NSString *name in @[@"accessibilityFocusedWindow", @"accessibilityMainWindow"]) {
      SEL s = NSSelectorFromString(name);
      id w = [NSApp respondsToSelector:s] ? ((id (*)(id, SEL))[NSApp methodForSelector:s])(NSApp, s) : nil;
      out[name] = w ? @{ @"subrole": text(w, @selector(accessibilitySubrole)), @"frame": NSStringFromRect([w accessibilityFrame]) } : @{};
      if (w) break;
    }
  } else if ([cmd isEqualToString:@"ispwalk"] || [cmd isEqualToString:@"walk"]) {
    // every element the windows lead to, each asked for its role; "ispwalk" stops at web areas and at 2,048 elements
    BOOL isp = [cmd isEqualToString:@"ispwalk"];
    NSString *want = a.count > 1 ? [[a subarrayWithRange:NSMakeRange(1, a.count - 1)] componentsJoinedByString:@" "] : @"";
    out[@"application"] = isp ? @{} : describeObject(NSApp);
    NSMutableArray *stack = [NSMutableArray array];
    if (isp && NSApp.keyWindow) [stack addObject:NSApp.keyWindow];
    else for (NSWindow *w in NSApp.windows) if (w.visible) [stack addObject:w];
    NSHashTable *seen = [NSHashTable hashTableWithOptions:NSPointerFunctionsObjectPointerPersonality];
    int nodes = 0, webAreas = 0, buttons = 0;
    while (stack.count && nodes < (isp ? 2048 : 20000)) {
      id node = stack.lastObject;
      [stack removeLastObject];
      if ([seen containsObject:node]) continue;
      [seen addObject:node];
      nodes++;
      NSString *role = text(node, @selector(accessibilityRole));
      if ([role isEqualToString:@"AXWebArea"]) { webAreas++; if (isp) continue; }
      if ([role isEqualToString:@"AXButton"] && want.length &&
          ([text(node, @selector(accessibilityTitle)) isEqualToString:want] || [text(node, @selector(accessibilityLabel)) isEqualToString:want])) buttons++;
      if ([node respondsToSelector:@selector(accessibilityChildren)]) {
        NSArray *kids = [node accessibilityChildren];
        if ([kids isKindOfClass:[NSArray class]]) [stack addObjectsFromArray:kids];
      }
    }
    out[@"nodes"] = @(nodes); out[@"visited"] = @(nodes); out[@"webAreas"] = @(webAreas); out[@"buttons"] = @(buttons);
  } else if ([cmd isEqualToString:@"focus"]) {
    [out addEntriesFromDictionary:focusRequest()];
  } else if ([cmd isEqualToString:@"hit"] && a.count > 2) {
    id el = hitTest(a);
    out[@"returned"] = @((BOOL)(el != nil));
    out[@"class"] = el ? NSStringFromClass([el class]) : @"";
    out[@"windows"] = @(NSApp.orderedWindows.count);
    if (!(a.count > 3 && [a[3] isEqualToString:@"bare"])) out[@"element"] = describeObject(el);
  } else if ([cmd isEqualToString:@"children"]) {
    // what AppKit asks of a web contents container that is not an accessibility element when a walk comes by it
    NSMutableArray *found = [NSMutableArray array];
    for (NSWindow *w in NSApp.windows) if (w.visible && w.contentView) containers(w.contentView, found);
    int given = 0;
    for (NSView *v in found) given += (int)[v accessibilityChildren].count;
    out[@"containers"] = @((int)found.count); out[@"children"] = @(given);
  } else if ([cmd isEqualToString:@"signal"] && a.count > 1) {
    if ([a[1] isEqualToString:@"voice"]) {
      // as if the preference said Voice Control is on
      fakeVoiceControl = YES;
      out[@"faked"] = @YES;
    } else {
      // as if macOS said Switch Control is on
      Method m = class_getInstanceMethod([NSWorkspace class], @selector(isSwitchControlEnabled));
      if (m) method_setImplementation(m, (IMP)yes);
      out[@"faked"] = @([NSWorkspace sharedWorkspace].switchControlEnabled);
    }
  } else if ([cmd isEqualToString:@"voiceover"] && a.count > 2) {
    BOOL on = a[2].boolValue;
    if ([a[1] isEqualToString:@"workspace"]) {
      // as chrome_browser_application_mac_browsertest.mm fakes VoiceOver: the NSWorkspace property Chromium observes
      @try { [[NSWorkspace sharedWorkspace] setValue:@(on) forKey:@"voiceOverEnabled"]; }
      @catch (NSException *e) { out[@"refused"] = e.reason ?: @""; }  // (this macOS: the observer's call is next)
      out[@"workspaceSays"] = @([NSWorkspace sharedWorkspace].voiceOverEnabled);
    } else {
      // what Chromium's observer of that property calls with the new value
      SEL changed = NSSelectorFromString(@"voiceOverStateChanged:");
      out[@"responds"] = @([NSApp respondsToSelector:changed]);
      if ([NSApp respondsToSelector:changed]) ((void (*)(id, SEL, BOOL))[NSApp methodForSelector:changed])(NSApp, changed, on);
    }
  }
#pragma clang diagnostic pop
  return out;
}
static void reply(NSDictionary *out) {
  NSData *json = [NSJSONSerialization dataWithJSONObject:out options:0 error:nil];
  NSString *tmp = [dir stringByAppendingPathComponent:@"res.tmp"];
  [json writeToFile:tmp atomically:NO];
  [NSFileManager.defaultManager moveItemAtPath:tmp toPath:[dir stringByAppendingPathComponent:@"res"] error:nil];
}
__attribute__((constructor)) static void start(void) {
  @autoreleasepool {
    const char *d = getenv("ZAN_AX_JUDGE_DIR");
    for (NSString *arg in NSProcessInfo.processInfo.arguments) if ([arg hasPrefix:@"--type="]) return;  // browser process only
    if (!d) return;
    dir = @(d);
    selfQuery = getenv("ZAN_AX_JUDGE_SELF") != NULL;
    static dispatch_source_t timer;
    timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
    dispatch_source_set_timer(timer, dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC), NSEC_PER_SEC / 20, NSEC_PER_SEC / 100);
    dispatch_source_set_event_handler(timer, ^{
      @autoreleasepool {
        if (!NSApp) return;
        NSString *path = [dir stringByAppendingPathComponent:@"cmd"];
        NSString *line = [NSString stringWithContentsOfFile:path encoding:NSUTF8StringEncoding error:nil];
        if (!line.length) return;
        [NSFileManager.defaultManager removeItemAtPath:path error:nil];
        NSArray<NSString *> *a = [line componentsSeparatedByString:@" "];
        // (the accessibility API hands a request for the caller's own pid to AppKit's server on the calling thread)
        BOOL api = [a[0] isEqualToString:@"signals"] ||
                   (selfQuery && [@[@"read", @"write", @"isp", @"ispwalk", @"walk", @"focus", @"hit"] containsObject:a[0]]);
        NSDictionary *out;
        @try { out = api ? axAnswer(a, getpid()) : answer(a); }
        @catch (NSException *e) { out = @{ @"exception": e.reason ?: @"" }; }
        reply(out);
      }
    });
    dispatch_resume(timer);
  }
}`;

export class Unjudged extends Error {}
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const MODES = {
  outside: "accessibility API from outside",
  self: "accessibility API on itself, from inside the browser (AppKit's accessibility server without the trip between processes; no permission)",
  entry: "in-process entry points (a simulation of the requests, not the accessibility API)",
};

function parseArgs(argv) {
  const rest = argv.includes("--") ? argv.slice(argv.indexOf("--") + 1) : [];
  const own = argv.includes("--") ? argv.slice(0, argv.indexOf("--")) : argv;
  const opts = { app: "", how: "outside", expectUnpatched: false, voiceover: false, systemSignal: false, observe: 0, json: "", browserArgs: rest };
  for (let i = 0; i < own.length; i++) {
    const a = own[i];
    if (a === "--app") opts.app = own[++i] || "";
    else if (a === "--in-process") opts.how = "entry";
    else if (a === "--self-query") opts.how = "self";
    else if (a === "--expect-unpatched") opts.expectUnpatched = true;
    else if (a === "--voiceover") opts.voiceover = true;
    else if (a === "--system-signal") opts.systemSignal = true;
    else if (a === "--observe") opts.observe = Number(own[++i]);
    else if (a === "--json") opts.json = own[++i] || "";
    else throw new Unjudged(`unknown argument ${a}`);
  }
  if (!opts.app) throw new Unjudged("usage: e2e-ax-activation.mjs --app <Zan.app> [--self-query | --in-process] [--expect-unpatched] [--voiceover] [--system-signal] [--observe SECONDS] [--json FILE] [-- browser args]");
  if (!(opts.observe >= 0)) throw new Unjudged("--observe takes a number of seconds");
  return opts;
}

function executableOf(app) {
  const full = path.resolve(app);
  if (!full.endsWith(".app")) return full;
  const name = execFileSync("/usr/bin/plutil", ["-extract", "CFBundleExecutable", "raw", path.join(full, "Contents/Info.plist")], { encoding: "utf8" }).trim();
  return path.join(full, "Contents/MacOS", name);
}

// The browser's CDP endpoint. A request the browser can no longer answer is an error at once (the connection closed
// or failed, the browser took too long), never a promise left pending: nothing would keep Node alive then, and it
// would exit 0 without a verdict.
export class Cdp {
  static async open(profile, deadline, { connect = (url) => new WebSocket(url), timeout = 30000, alive = () => true } = {}) {
    const file = path.join(profile, "DevToolsActivePort");
    while (!fs.existsSync(file) || fs.readFileSync(file, "utf8").split("\n").length < 2) {
      if (!alive()) throw new Unjudged("the browser exited before it wrote DevToolsActivePort");
      if (Date.now() > deadline) throw new Unjudged("the browser never wrote DevToolsActivePort");
      await sleep(100);
    }
    const [port, wsPath] = fs.readFileSync(file, "utf8").split("\n");
    const cdp = new Cdp();
    cdp.timeout = timeout;
    cdp.ws = connect(`ws://127.0.0.1:${port}${wsPath}`);
    cdp.next = 1;
    cdp.waiting = new Map();
    cdp.gone = null; // why no request can be answered any more, once that is so
    cdp.ws.onmessage = (e) => {
      const msg = JSON.parse(e.data);
      const w = cdp.waiting.get(msg.id);
      if (!w) return;
      cdp.waiting.delete(msg.id);
      clearTimeout(w.timer);
      msg.error ? w.reject(new Unjudged(`CDP ${w.method}: ${msg.error.message}`)) : w.resolve(msg.result);
    };
    await new Promise((resolve, reject) => {
      cdp.ws.onopen = resolve;
      cdp.ws.onerror = () => reject(new Unjudged("could not connect to the browser's CDP endpoint"));
      cdp.ws.onclose = () => reject(new Unjudged("the browser closed its CDP endpoint before the connection opened"));
    });
    const lost = (why) => {
      if (cdp.gone) return;
      cdp.gone = why;
      for (const w of cdp.waiting.values()) {
        clearTimeout(w.timer);
        w.reject(new Unjudged(`${why} with ${w.method} unanswered`));
      }
      cdp.waiting.clear();
    };
    cdp.ws.onerror = () => lost("the browser's CDP connection failed");
    cdp.ws.onclose = () => lost("the browser's CDP connection closed");
    return cdp;
  }
  send(method, params = {}, sessionId) {
    if (this.gone) return Promise.reject(new Unjudged(`${this.gone} before ${method}`));
    const id = this.next++;
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        this.waiting.delete(id);
        reject(new Unjudged(`the browser did not answer ${method} in ${this.timeout / 1000} s`));
      }, this.timeout);
      this.waiting.set(id, { resolve, reject, method, timer });
      try {
        this.ws.send(JSON.stringify({ id, method, params, ...(sessionId ? { sessionId } : {}) }));
      } catch (e) {
        clearTimeout(timer);
        this.waiting.delete(id);
        reject(new Unjudged(`could not send ${method}: ${e.message}`));
      }
    });
  }
  async evaluate(sessionId, expression) {
    const r = await this.send("Runtime.evaluate", { expression, awaitPromise: true, returnByValue: true }, sessionId);
    if (r.exceptionDetails) throw new Unjudged(`page script failed: ${r.exceptionDetails.exception?.description || r.exceptionDetails.text}`);
    return r.result.value;
  }
}

// The states a level may end in, each naming all five modes: a level that ends lower than it should fails as one
// that ends higher does. (native on is also what shows that the client's requests arrived: without it "web contents
// off" would hold of a browser nothing was asked of.)
const mode = (native, web, rest, screenReader) => ({ native, web, text: rest, extendedProperties: rest, screenReader });
const quiet = mode(false, false, false, false);
const nativeOnly = mode(true, false, false, false);
const basic = mode(true, true, false, false);
const complete = mode(true, true, true, false); // Switch Control, Voice Control: VoiceOver's but for the screen reader mode
const everything = mode(true, true, true, true);
const FLAGS = { native: 1 << 0, web: 1 << 1, text: 1 << 2, extendedProperties: 1 << 3, html: 1 << 4, screenReader: 1 << 10 }; // ui::AXMode
const NO_FOCUS = "it was not made, or no window passed it on: locked screen, or the browser not in front";
const show = (s) => `native=${+s.native} web=${+s.web} text=${+s.text} extendedProperties=${+s.extendedProperties} screenReader=${+s.screenReader} html=${+s.html} assistiveTech=${s.assistiveTech}`;

// One browser on a profile of its own, in front, on a page with a text field and a button; body(b) drives it.
async function withBrowser(opts, tools, report, body) {
  const exe = executableOf(opts.app);
  const work = fs.mkdtempSync(path.join(os.tmpdir(), "zan-ax-judge-"));
  const profile = path.join(work, "profile");
  fs.mkdirSync(profile);
  let child = null;
  let cdp = null;
  try {
    const env = { ...process.env };
    let said;
    // (an answer that is an Objective-C exception is no answer)
    const ask = async (...args) => {
      const answer = await said(...args);
      if (answer.exception !== undefined) throw new Unjudged(`"${args[0]}" raised in the browser: ${answer.exception}`);
      return answer;
    };
    if (opts.how === "outside") {
      const run = async (...args) => JSON.parse((await promisify(execFile)(tools.client, args.map(String), { encoding: "utf8", timeout: 120000 })).stdout || "{}");
      said = (cmd, ...args) => run(cmd, child.pid, ...args);
    } else {
      env.DYLD_INSERT_LIBRARIES = tools.library;
      env.ZAN_AX_JUDGE_DIR = work;
      if (opts.how === "self") env.ZAN_AX_JUDGE_SELF = "1";
      said = async (...args) => {
        fs.rmSync(path.join(work, "res"), { force: true });
        fs.writeFileSync(path.join(work, "cmd.tmp"), args.join(" "));
        fs.renameSync(path.join(work, "cmd.tmp"), path.join(work, "cmd"));
        for (const until = Date.now() + 60000; Date.now() < until; await sleep(50)) {
          if (fs.existsSync(path.join(work, "res"))) return JSON.parse(fs.readFileSync(path.join(work, "res"), "utf8"));
        }
        throw new Unjudged(child.exitCode !== null || child.signalCode !== null ? `the browser died during "${args[0]}" (exit ${child.exitCode}, signal ${child.signalCode})`
          : `the library in the browser never answered "${args[0]}": it was not loaded (hardened runtime?) or the browser's main thread is stuck`);
      };
    }
    child = spawn(exe, [`--user-data-dir=${profile}`, "--remote-debugging-port=0", "--no-first-run", "--no-default-browser-check",
      "--zan-no-onboarding", "--use-mock-keychain", "--lang=en-US", "--window-size=1100,700",
      // (inside the browser the judge sees windows under a locked screen, and this keeps their pages shown there)
      ...(opts.how === "entry" ? ["--disable-backgrounding-occluded-windows"] : []), ...opts.browserArgs, PAGE], { env, stdio: "ignore" });
    child.on("error", () => {});
    const alive = () => child.exitCode === null && child.signalCode === null;
    cdp = await Cdp.open(profile, Date.now() + 60000, { alive });
    report.browser = (await cdp.send("Browser.getVersion")).product;
    let page;
    for (const until = Date.now() + 30000; !page && Date.now() < until; await sleep(200)) {
      page = (await cdp.send("Target.getTargets")).targetInfos.find((t) => t.type === "page" && t.url.startsWith(PAGE_URL));
    }
    if (!page) throw new Unjudged("the judge's page never opened");
    const attach = async (targetId) => (await cdp.send("Target.attachToTarget", { targetId, flatten: true })).sessionId;
    const pageSession = await attach(page.targetId);
    // Chromium's own word on its modes: the data chrome://accessibility draws, fetched from a background tab of it
    const { targetId } = await cdp.send("Target.createTarget", { url: "chrome://accessibility/", background: true });
    const stateSession = await attach(targetId);
    // (a mode the data does not name is not a mode that is off)
    const state = async () => {
      let unsaid = null;
      for (const until = Date.now() + 15000; ; await sleep(200)) {
        try {
          // (as the page itself asks for it: fetch() refuses the chrome: scheme)
          const d = JSON.parse(await cdp.evaluate(stateSession, `(() => { const x = new XMLHttpRequest(); x.open("GET", "targets-data.json", false); x.send(null); return x.responseText; })()`));
          const s = { assistiveTech: d.detectedATName, screenReaderActive: d.isScreenReaderActive };
          for (const k of Object.keys(FLAGS)) {
            if (typeof d[k] !== "boolean") throw (unsaid = new Unjudged(`chrome://accessibility does not say whether "${k}" is on`));
            s[k] = d[k];
          }
          // the judge's own page: the modes its web contents have, which is what its renderer was told
          const own = (d.pages || []).find((t) => typeof t.url === "string" && t.url.startsWith(PAGE_URL));
          if (!own || !Number.isInteger(own.a11yMode)) throw (unsaid = new Unjudged("chrome://accessibility does not list the judge's page with its modes"));
          s.page = Object.fromEntries(Object.entries(FLAGS).map(([k, bit]) => [k, (own.a11yMode & bit) !== 0]));
          return s;
        } catch (e) {
          if (e === unsaid || Date.now() > until) throw e;
        }
      }
    };
    // expect: what the state must be; null only records it. The page's own modes must agree with the browser's
    // where a page is shown (Chromium gives a hidden page its modes when it is next shown). counted = false: a
    // difference is reported and leaves the verdict alone.
    const stage = async (name, expect, detail = {}, counted = true) => {
      const s = await state();
      const visibility = await cdp.evaluate(pageSession, "document.visibilityState");
      const wrong = Object.entries(expect || {}).filter(([k, v]) => s[k] !== v).map(([k, v]) => `${k}=${+s[k]} (expected ${+v})`);
      if (expect && s.assistiveTech === "VoiceOver" && expect.screenReader === false) wrong.push("assistiveTech=VoiceOver");
      if (expect && visibility === "visible") {
        wrong.push(...["web", "text", "extendedProperties", "screenReader"].filter((k) => k in expect && s.page[k] !== expect[k])
          .map((k) => `the page's own ${k}=${+s.page[k]} (expected ${+expect[k]})`));
      }
      report.stages.push({ name, state: s, visibility, ...detail, ...(counted ? {} : { counted }), ...(wrong.length ? { wrong } : {}) });
      console.log(`${wrong.length ? (counted ? "FAIL" : "diff") : !expect ? "    " : counted ? "ok  " : "same"} ${name}: ${show(s)}${wrong.length ? `  <- ${wrong.join(", ")}` : ""}`);
      if (wrong.length) (counted ? report.failures : report.reported).push(`${name}: ${wrong.join(", ")}`);
      return s;
    };
    await ask("activate");
    await sleep(1500);
    for (const until = Date.now() + 15000; !(await cdp.evaluate(pageSession, "document.readyState === 'complete' && !!document.querySelector('input')")); await sleep(200)) {
      if (Date.now() > until) throw new Unjudged("the judge's page never finished loading");
    }
    await cdp.evaluate(pageSession, "document.querySelector('input').focus()");
    const front = await ask("front");
    front.page = JSON.parse(await cdp.evaluate(pageSession, "JSON.stringify({ visibility: document.visibilityState, hasFocus: document.hasFocus(), active: document.activeElement?.tagName })"));
    // the middle of the page's button, in screen coordinates
    const box = JSON.parse(await cdp.evaluate(pageSession, "JSON.stringify({x: screenX + (outerWidth - innerWidth) + innerWidth / 2, y: screenY + (outerHeight - innerHeight) + innerHeight / 2})"));
    await body({ ask, state, stage, front, cdp, pageSession, point: [Math.round(box.x), Math.round(box.y)] });
  } catch (err) {
    // (the exit of a browser that died is reported a moment after its connection closes)
    await sleep(300);
    if (err instanceof Unjudged && child && (child.exitCode !== null || child.signalCode !== null)) {
      err.message += `; the browser had exited (exit ${child.exitCode}, signal ${child.signalCode})`;
    }
    throw err;
  } finally {
    if (cdp) {
      cdp.send("Browser.close").catch(() => {});
      await sleep(1500);
      cdp.ws.close();
    }
    if (child && child.exitCode === null && child.signalCode === null) {
      child.kill("SIGTERM");
      await sleep(1500);
      if (child.exitCode === null && child.signalCode === null) child.kill("SIGKILL");
    }
    await sleep(300);
    fs.rmSync(work, { recursive: true, force: true, maxRetries: 5, retryDelay: 200 });
  }
}

async function main() {
  const opts = parseArgs(process.argv.slice(2));
  if (process.platform !== "darwin") throw new Unjudged("macOS only");
  if (typeof WebSocket !== "function") throw new Unjudged("Node 22 or newer is needed (global WebSocket)");
  if (!fs.existsSync(executableOf(opts.app))) throw new Unjudged(`no executable at ${executableOf(opts.app)}`);
  const outside = opts.how === "outside";
  const report = { app: path.resolve(opts.app), mode: opts.observe ? "observe" : MODES[opts.how], stages: [], failures: [], notJudged: [], reported: [] };
  // (a report left by an earlier run must not be read as this one's)
  if (opts.json) fs.rmSync(opts.json, { force: true });
  const toolDir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-ax-judge-tools-"));
  try {
    const clang = (src, out, extra) => {
      fs.writeFileSync(`${out}.m`, src);
      execFileSync("clang", ["-O1", "-fobjc-arc", "-framework", "AppKit", "-framework", "ApplicationServices", ...extra, `${out}.m`, "-o", out], { stdio: ["ignore", "ignore", "inherit"] });
      return out;
    };
    const tools = outside ? { client: clang(AX_SRC + CLIENT_SRC, path.join(toolDir, "ax_client"), []) }
      : { library: clang(AX_SRC + INJECT_SRC, path.join(toolDir, "ax_judge.dylib"), ["-dynamiclib"]) };
    if (outside && !opts.observe && !JSON.parse(execFileSync(tools.client, ["trusted"], { encoding: "utf8" })).trusted) {
      throw new Unjudged("this terminal has no Accessibility permission (System Settings > Privacy & Security > Accessibility); use --self-query or --in-process on an ad-hoc signed host instead");
    }

    if (!opts.observe && opts.browserArgs.some((arg) => arg.startsWith("--force-renderer-accessibility"))) {
      throw new Unjudged("--force-renderer-accessibility turns the modes on from the command line: nothing would then show what a request did");
    }
    const fail = (line) => {
      report.failures.push(line);
      console.log(`FAIL ${line}`);
    };
    // A request judged in a browser of its own starts from the same place: nothing on at launch, then the two
    // attributes set, which leaves the native APIs alone on.
    // false: it did not, and what the level would then show says nothing of the request it is about.
    const touched = async ({ ask, stage }, level) => {
      const before = report.failures.length;
      await stage(`${level}, at launch`, quiet);
      const write = await ask("write");
      await sleep(2000);
      await stage(`${level}, the two attributes set, 2 s later`, nativeOnly, { write });
      if (report.failures.length > before) console.log(`     ${level} not run further: its starting point was not reached`);
      return report.failures.length === before;
    };
    // The page's button, looked for until it is there: the tree of a page arrives some time after the mode is on.
    const button = async ({ cdp, pageSession }, level, look) => {
      const from = Date.now();
      let last = {};
      for (const until = from + 10000; Date.now() < until && !last.reached && !last.final; await sleep(250)) last = await look();
      const visibility = await cdp.evaluate(pageSession, "document.visibilityState");
      report.stages.push({ name: `${level}, the page's button`, reached: !!last.reached, afterMs: Date.now() - from, answer: last.answer, visibility });
      if (last.reached) console.log(`ok   ${level}: the page's button reached, ${Date.now() - from} ms after the first look`);
      else if (visibility !== "visible") {
        // Chromium turns a mode on for a page when the page is shown
        report.notJudged.push(`${level}, the page's button: the page is ${visibility} (locked screen or covered window), and Chromium builds a hidden page no tree`);
        console.log(`skip ${level}, the page's button: the page is ${visibility}`);
      } else fail(`${level}: the page's button "${BUTTON}" was not reached in 10 s`);
    };
    // VoiceOver as the browser hears of it: the NSWorkspace property Chromium observes, set as Chromium's own tests
    // set it; where this macOS does not let it be set, the method that observer calls. Off again, the state should be
    // exactly what the other requests had asked for. Reported, not part of the verdict: Zan with VoiceOver on is not
    // a supported combination in this version, and the patch leaves VoiceOver's own path as upstream has it.
    const voiceOver = async ({ ask, state, stage }, level, after) => {
      let how = "workspace";
      let voiceover = await ask("voiceover", how, 1);
      await sleep(1000);
      if (!(await state()).screenReader) {
        await ask("voiceover", how, 0);
        how = "observer";
        voiceover = { workspace: voiceover, ...(await ask("voiceover", how, 1)) };
        await sleep(1000);
      }
      const by = how === "workspace" ? "NSWorkspace.voiceOverEnabled set, as Chromium's tests do" : "-voiceOverStateChanged: called, as Chromium's NSWorkspace observer does";
      await stage(`${level}. VoiceOver on (${by})`, everything, { voiceover }, false);
      return async (label, extra = {}) => {
        await ask("voiceover", how, 0);
        await sleep(3000);
        await stage(`${level}. VoiceOver off, 3 s later${label}`, after, extra, false);
      };
    };

    if (opts.observe) {
      await withBrowser(opts, tools, report, async ({ ask, stage }) => {
        console.log(`${report.browser} (observe)`);
        await stage("at launch", null);
        await sleep(opts.observe * 1000);
        await stage(`left alone for ${opts.observe} s`, null, { front: await ask("front") });
      });
      report.notJudged.push("observation only: no level was judged");
    } else if (opts.systemSignal) {
      // level 4 alone, on a machine whose Switch Control or Voice Control someone turned on
      await withBrowser(opts, tools, report, async ({ ask, stage, front }) => {
        console.log(`${report.browser} (${report.mode}), frontmost=${+!!front.frontmost}`);
        const signals = await ask("signals");
        if (signals.switchControl !== true && signals.voiceControl !== true) {
          throw new Unjudged("level 4: macOS says neither Switch Control nor Voice Control is on on this machine");
        }
        // (the technology that is on may have asked before the judge does: the state at launch is only recorded)
        await stage("at launch", null, { signals });
        const write = await ask("write");
        await sleep(3000);
        await stage(`level 4. ${signals.switchControl ? "Switch Control" : "Voice Control"} on (by hand), then the two attributes set, 3 s later`, complete, { write });
      });
      report.notJudged.push("levels 1 to 3 and 5: --system-signal judges level 4 alone");
    } else {
      let locked = false;
      let ladder = true;
      await withBrowser(opts, tools, report, async (b) => {
        const { ask, state, stage, front } = b;
        report.frontmost = !!front.frontmost;
        report.locked = locked = !!front.locked;
        report.page = front.page;
        console.log(`${report.browser} (${report.mode}), frontmost=${+report.frontmost}${report.locked ? ", screen locked" : ""}`);
        if (front.enhancedUserInterface) console.log("note: AXEnhancedUserInterface was already set by something else on this machine; it is judged together with this run");
        await stage("at launch", opts.expectUnpatched ? null : quiet);

        // level 1: a client sets the attributes on the application and does nothing else. The set answers the
        // client with an error (-25208) although it reaches Chromium's setter. What says it arrived: the native APIs
        // are off after the two requests that come before it (is it settable, what is it now) and on after it, and
        // the attribute then reads back true.
        const read = await ask("read");
        await sleep(1000);
        const beforeSet = await stage("level 1, settable and value asked, nothing set yet", opts.expectUnpatched ? null : quiet, { read });
        const write = await ask("write");
        await sleep(3000);
        const readBack = await ask("read");
        const afterWrite = await stage("level 1. AXEnhancedUserInterface and AXManualAccessibility set, 3 s later", opts.expectUnpatched ? everything : nativeOnly, { write, readBack });
        report.nativeOpenedBy = beforeSet.native ? "a request before the set" : afterWrite.native ? "the set" : "nothing";
        console.log(`     native APIs turned on by: ${report.nativeOpenedBy}`);
        if (opts.expectUnpatched) {
          if (afterWrite.screenReader) console.log("     this is the behaviour before the fix: setting the attributes alone ended in the screen reader mode");
          return;
        }
        if ((opts.how === "entry" ? readBack.was : readBack.AXEnhancedUserInterface?.was) !== true) fail("level 1: AXEnhancedUserInterface does not read back true after the set");
        if (report.failures.length) {
          // (every later level starts from what level 1 leaves)
          ladder = false;
          console.log("     levels 2 to 5 not run: level 1 failed");
          return;
        }

        // level 2: Input Source Pro's sequence for 10 s, the state taken every second meanwhile
        const samples = [];
        let sequence;
        if (opts.how === "entry") {
          sequence = { rounds: [] };
          for (let i = 0; i < 10; i++) {
            sequence.rounds.push(await ask("isp"));
            samples.push(await state());
            await sleep(1000);
          }
        } else {
          let done = false;
          const pending = ask("isp", 10).finally(() => { done = true; });
          while (!done) {
            samples.push(await state());
            await sleep(1000);
          }
          sequence = await pending;
          const unset = Object.entries(sequence.observer || { observer: "none" }).filter(([, v]) => v !== 0).map(([k, v]) => `${k}: ${v}`);
          if (unset.length) throw new Unjudged(`level 2: the client's observer of the browser was not set up (${unset.join(", ")})`);
          if (!sequence.focusedApplication?.isTheBrowser) {
            report.notJudged.push("level 2, the system's focused element: the browser was not the focused application (locked screen, or another application in front), so that request went elsewhere");
          }
        }
        if (opts.how === "entry") {
          const arrived = sequence.rounds.filter((r) => r.applicationFocus?.reachedContainer >= 1).length;
          sequence.focusRequestsThatReachedThePage = arrived;
          if (arrived < 8) {
            report.notJudged.push(`level 2, the application's focused element: that request reached the page's container in ${arrived} of ${sequence.rounds.length} rounds (${NO_FOCUS})`);
          }
        }
        // (a sequence that did not run, or was not watched, would leave web contents off as well)
        const rounds = opts.how === "entry" ? sequence.rounds.filter((r) => r.applicationRole === "AXApplication").length
          : sequence.applicationRole === "AXApplication" ? sequence.roundCount : 0;
        if (!(rounds >= 8) || samples.length < 8) {
          throw new Unjudged(`level 2: Input Source Pro's sequence did not run as meant (${rounds || 0} rounds answered by the application, ${samples.length} samples of the state)`);
        }
        const opened = samples.filter((s) => s.web || s.text || s.extendedProperties || s.screenReader).length;
        await stage(`level 2. Input Source Pro's sequence for 10 s (${rounds} rounds; web contents off in ${samples.length - opened} of ${samples.length} samples)`, nativeOnly,
          { sequence, samples: samples.map(show) });
        if (opened) fail(`level 2: ${opened} of ${samples.length} samples during the sequence had web contents on`);

        // level 3a: asking the application where the focus is must leave web contents off
        if (opts.how !== "entry" && locked) {
          report.notJudged.push("level 3: the screen is locked, and macOS then shows a client no window");
          console.log("skip level 3: the screen is locked, and macOS then shows a client no window");
        } else {
          const answers = [];
          for (let i = 0; i < 3; i++) {
            answers.push(await ask("focus"));
            await sleep(1000);
          }
          // (a request that never arrives at the page leaves web contents off as well: that is not this level)
          const arrived = answers.filter((a) => a.reachedContainer >= 1).length;
          if (opts.how === "entry" && arrived < answers.length) {
            const why = `level 3a: the request for the focused element reached the page's container ${arrived} of ${answers.length} times (${NO_FOCUS})`;
            report.notJudged.push(why);
            report.stages.push({ name: "level 3a, not judged", answers, state: show(await state()) });
            console.log(`skip ${why}`);
          } else {
            const route = opts.how === "entry" ? `; ${answers[0].asked} asked, the page's container reached each time` : "";
            await stage(`level 3a. the application asked for its focused element, three times${route}`, nativeOnly, { answers });
          }
        }

        // level 5: VoiceOver, with the native APIs on before it
        if (!outside) {
          const off = await voiceOver(b, "level 5", nativeOnly);
          await off(": what was on before it");
        } else if (opts.voiceover) {
          const until = async (what, want) => {
            console.log(`     ${what} (Command-F5), waiting up to 60 s...`);
            for (const end = Date.now() + 60000; Date.now() < end; await sleep(500)) if ((await state()).screenReader === want) return;
          };
          await until("turn VoiceOver ON", true);
          await stage("level 5. VoiceOver on (by hand)", everything, {}, false);
          await until("turn VoiceOver OFF", false);
          await sleep(3000);
          // (VoiceOver walks into the page while it is on, and what that walk asked for stays: web contents may be on)
          await stage("level 5. VoiceOver off, 3 s later", { native: true, text: false, extendedProperties: false, screenReader: false }, {}, false);
        } else {
          report.stages.push({ name: "level 5. VoiceOver", skipped: "not run: pass --voiceover to do it by hand, or use --self-query / --in-process on an ad-hoc host" });
          console.log("skip level 5. VoiceOver: not run (pass --voiceover to do it by hand; reported only)");
        }
      });

      if (opts.expectUnpatched || !ladder) {
        // nothing more to expect of the behaviour before the fix, or of a browser that failed level 1
      } else {
        if (!(opts.how !== "entry" && locked)) {
          // level 3b: a client that only walks down from the window gets the basic tree, and then finds the page
          await withBrowser(opts, tools, report, async (b) => {
            if (!(await touched(b, "level 3b"))) return;
            const walk = await b.ask("ispwalk");
            if (!(walk.visited > 0)) throw new Unjudged("level 3b: the walk saw no element");
            await sleep(1000);
            await b.stage("level 3b. the window walked as Input Source Pro walks a browser it lists (role and URL, down to web areas), 1 s later", basic, { walk });
            await button(b, "level 3b", async () => {
              const answer = await b.ask("walk", BUTTON);
              return { reached: answer.buttons > 0, answer };
            });
          });
          // level 3c: a client that hit-tests the page gets the basic tree when it asks the element it was given
          // for its role, and level 3d: the same point then gives the page's button
          await withBrowser(opts, tools, report, async (b) => {
            if (!(await touched(b, "level 3c"))) return;
            const bare = await b.ask("hit", ...b.point, "bare");
            if (bare.returned !== true) throw new Unjudged(`level 3c: the hit-test at ${b.point} returned no element (${JSON.stringify(bare)})`);
            await sleep(1000);
            // (from outside AppKit's server stands between: what the hit-test alone does there is recorded)
            await b.stage("level 3c, the page hit-tested and the element asked nothing, 1 s later", opts.how === "entry" ? nativeOnly : null, { hit: bare });
            const hit = await b.ask("hit", ...b.point);
            await sleep(1000);
            await b.stage(`level 3c. the page hit-tested and the element (${hit.element?.role || "no role"}) asked for its role, 1 s later`, basic, { hit });
            const isButton = (el) => el?.role === "AXButton" && (el.title === BUTTON || el.description === BUTTON);
            await button(b, "level 3d", outside ? async () => {
              const answer = await b.ask("hitwait", ...b.point, 10, BUTTON);
              console.log(`     told meanwhile: ${answer.notifications?.map((n) => `${n.name} at ${n.ms} ms`).join(", ") || "nothing"}`);
              return { reached: answer.buttonAfterMs !== undefined, final: true, answer };
            } : async () => {
              const answer = await b.ask("hit", ...b.point);
              return { reached: isButton(answer.element), answer };
            });
          });
        }
        if (!outside) {
          // level 3e: what a walk asks of the page's container, asked before any client touched the application
          // element (nothing may turn on: the request is also one AppKit could make with no client there), and
          // again after the set
          await withBrowser(opts, tools, report, async (b) => {
            const early = await b.ask("children");
            if (!(early.containers > 0)) throw new Unjudged("level 3e: no web contents container was found in the browser's windows");
            await sleep(1000);
            await b.stage("level 3e. a web contents container asked for its children, the application element untouched, 1 s later", quiet, { asked: early });
            const write = await b.ask("write");
            const late = await b.ask("children");
            await sleep(1000);
            await b.stage("level 3e. the two attributes set and the container asked again, 1 s later", basic, { write, asked: late });
          });
          // level 4a: Switch Control; 4b: Voice Control. After each, VoiceOver comes and goes (reported only).
          for (const [level, which, name] of [["level 4a", "switch", "Switch Control on (NSWorkspace.switchControlEnabled faked)"],
            ["level 4b", "voice", "Voice Control on (the browser's read of its preference faked)"]]) {
            await withBrowser(opts, tools, report, async (b) => {
              const signal = await b.ask("signal", which);
              if (signal.faked !== true) throw new Unjudged(`${level}: the signal could not be faked on`);
              await b.stage(`${level}, at launch, ${name}`, quiet, { signal });
              const write = await b.ask("write");
              await sleep(3000);
              await b.stage(`${level}. ${name}, then the two attributes set, 3 s later`, complete, { write });
              const off = await voiceOver(b, level, complete);
              await off(": what the signal got stays");
            });
          }
          // level 5b (reported only): VoiceOver first, Switch Control and the set while it is on, then VoiceOver goes
          await withBrowser(opts, tools, report, async (b) => {
            await b.stage("level 5b, at launch", quiet, {}, false);
            const off = await voiceOver(b, "level 5b", complete);
            const signal = await b.ask("signal", "switch");
            const write = await b.ask("write");
            await sleep(2000);
            await b.stage("level 5b. Switch Control on (faked) and the two attributes set while VoiceOver is on, 2 s later", everything, { signal, write }, false);
            await off(": what Switch Control got stays");
          });
        } else {
          report.stages.push({ name: "level 4. Switch Control or Voice Control", skipped: "not run: turn one on by hand and pass --system-signal, or use --self-query / --in-process on an ad-hoc host" });
          report.notJudged.push("level 4: neither Switch Control nor Voice Control was on (--system-signal judges it on a machine where one is)");
          console.log("skip level 4. Switch Control or Voice Control: not run (turn one on by hand and pass --system-signal)");
        }
      }
    }
  } catch (err) {
    // no verdict: the report says so too, and what was seen up to there stays in it
    report.verdict = "NOT JUDGED";
    report.error = err instanceof Unjudged ? err.message : String(err?.stack || err);
    if (opts.json) fs.writeFileSync(opts.json, `${JSON.stringify(report, null, 2)}\n`);
    throw err;
  } finally {
    fs.rmSync(toolDir, { recursive: true, force: true });
  }
  if (report.notJudged.length) report.partial = report.notJudged.join("; ");
  if (report.reported.length) console.log(`reported, not part of the verdict (VoiceOver):\n  ${report.reported.join("\n  ")}`);
  report.verdict = report.failures.length ? "FAIL" : opts.observe ? "OBSERVED, NOTHING JUDGED" : report.partial ? "PASS IN PART" : "PASS";
  if (opts.json) fs.writeFileSync(opts.json, `${JSON.stringify(report, null, 2)}\n`);
  console.log(`${report.verdict}${opts.expectUnpatched ? " (expecting the behaviour before the fix)" : ""}${report.failures.length ? `:\n  ${report.failures.join("\n  ")}` : ""}${report.partial ? `\n  not judged: ${report.partial}` : ""}`);
  return report.failures.length ? 1 : report.partial ? 3 : 0;
}

if (process.argv[1] && fs.realpathSync(process.argv[1]) === fileURLToPath(import.meta.url)) {
  // A run that ends with nothing left to wait for and no verdict is not a pass: the exit code is 2 until a verdict
  // sets it.
  let ended = false;
  process.exitCode = 2;
  process.on("exit", () => {
    if (!ended) console.error("NOT JUDGED: the judge ended without a verdict");
  });
  main().then((code) => {
    ended = true;
    process.exit(code);
  }, (err) => {
    ended = true;
    console.error(err instanceof Unjudged ? `NOT JUDGED: ${err.message}` : err);
    process.exit(2);
  });
}
