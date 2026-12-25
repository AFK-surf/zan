// Real Win32 host smoke test for Zan's Pion+Invar native GPU cdylib
// (`zan_invar_shell.dll`). Mirrors Chromium's `zan_invar_view_win.cc`
// `LoadLibraryA` + `SetParent` + `SetWindowPos` path AND tests:
// 1. Strict transparent enforcement (`--expect-clear-fail` with INVAR_NO_DCOMP=1
//    asserts `zan_invar_attach("overlay", 7, 1, ...)` fails with -1).
// 2. Loads all 8 versioned C ABI symbols, attaches BOTH `sidebar` & `overlay`
//    child HWNDs, verifies `GetParent`, pure Win32 message loop (NO manual tick!).
// 3. `scope=tabs` Enter activates tab with 0 navigate; `Cmd+L` prefilled URL
//    replaced cleanly by Chinese Unicode `"你好Win"`.
// 4. Real Windows UI Automation (`IUIAutomation::ElementFromHandle`) on BOTH
//    `child_side` (distinct `"Reload"` button) and `child_ov` (Settings
//    `"Top Address Toolbar: Hidden"` -> `IUIAutomationInvokePattern::Invoke`
//    triggers `setTopToolbarVisible`!).
// 5. Safe detach order (`SW_HIDE` + `SetParent(HWND_MESSAGE)` + `detach`).
// `--sidebar-corners`: the floating sidebar card's top-left corner on the
// screen over two parent colors, shaped as the browser shapes it
// (`zan_win_flyout_region.h`): main's opaque card with a hard region, the
// transparent card, docked, and one attached while DirectComposition is
// unavailable that returns to transparency once it is back. With a shots dir it
// also writes each stage over each parent color as a BMP of its own window.

#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <oleauto.h>
#include <uiautomation.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "zan_invar_abi.h"
#include "zan_win_flyout_region.h"

#ifndef SPI_GETCLIENTAREAANIMATION
#define SPI_GETCLIENTAREAANIMATION 0x1042
#endif
#ifndef SPI_SETCLIENTAREAANIMATION
#define SPI_SETCLIENTAREAANIMATION 0x1043
#endif

static int g_anim_forced = 0;
static void restore_client_area_animation(void) {
  if (g_anim_forced) {
    SystemParametersInfoW(SPI_SETCLIENTAREAANIMATION, 0, (PVOID)(uintptr_t)FALSE, 0);
    g_anim_forced = 0;
  }
}

static int g_nav_count = 0;
static int g_close_count = 0;
static int g_activate_count = 0;
static int g_toolbar_toggle_count = 0;
static char g_last_nav[512];
static float g_last_drag_w = 0.0f;
static int g_menu_measured;
static int g_menu_measure_count;
static int g_menu_empty_measure_count;
static double g_menu_last_h;
static int g_menu_last_epoch;
static int g_menu_activations;
static int g_menu_target;

static int parse_json_number_field(const char* json, uint32_t len, const char* key, double* out) {
  if (!json || !key || !out) return 0;
  char pat[64];
  int plen = snprintf(pat, sizeof(pat), "\"%s\":", key);
  if (plen <= 0 || (uint32_t)plen >= len) return 0;
  for (uint32_t i = 0; i + (uint32_t)plen < len; ++i) {
    if (memcmp(json + i, pat, (size_t)plen) == 0) {
      char buf[64];
      uint32_t pos = i + (uint32_t)plen;
      uint32_t n = 0;
      while (pos + n < len && n < sizeof(buf) - 1) {
        char c = json[pos + n];
        if ((c >= '0' && c <= '9') || c == '.' || c == '-') {
          buf[n++] = c;
        } else {
          break;
        }
      }
      if (n == 0) return 0;
      buf[n] = '\0';
      *out = atof(buf);
      return 1;
    }
  }
  return 0;
}

static void drm_probe_heard(const char* method, uint32_t method_len, const char* params, uint32_t params_len);
static void on_invoke_json(void* host_ctx,
                           uint64_t req_id,
                           const char* method,
                           uint32_t method_len,
                           const char* params_json,
                           uint32_t params_len) {
  (void)host_ctx;
  (void)req_id;
  if (!method) {
    return;
  }
  if (method_len > 8 && memcmp(method, "drmProbe", 8) == 0) {
    drm_probe_heard(method, method_len, params_json, params_len);
    return;
  }
  if (method_len == 16 && memcmp(method, "pageMenuMeasured", 16) == 0) {
    g_menu_measured = 1;
    g_menu_measure_count++;
    double h = 0.0;
    double ep = 0.0;
    if (parse_json_number_field(params_json, params_len, "h", &h)) {
      g_menu_last_h = h;
      if (h <= 40.0) {
        g_menu_empty_measure_count++;
      }
    }
    if (parse_json_number_field(params_json, params_len, "epoch", &ep)) {
      g_menu_last_epoch = (int)ep;
    }
  } else if (method_len == 16 && memcmp(method, "pageMenuActivate", 16) == 0) {
    const char expected[] = "{\"epoch\":7,\"path\":[1],\"flags\":0}";
    ++g_menu_activations;
    g_menu_target = params_len == sizeof(expected) - 1 &&
                    memcmp(params_json, expected, sizeof(expected) - 1) == 0;
  } else if (method_len == 8 && memcmp(method, "navigate", 8) == 0) {
    g_nav_count++;
    uint32_t n = params_len < sizeof(g_last_nav) - 1 ? params_len
                                                     : (uint32_t)(sizeof(g_last_nav) - 1);
    if (params_json && n > 0) {
      memcpy(g_last_nav, params_json, n);
    }
    g_last_nav[n] = '\0';
  } else if (method_len == 12 && memcmp(method, "overlayClose", 12) == 0) {
    g_close_count++;
  } else if (method_len == 11 && memcmp(method, "activateTab", 11) == 0) {
    g_activate_count++;
  } else if (method_len == 20 && memcmp(method, "setTopToolbarVisible", 20) == 0) {
    g_toolbar_toggle_count++;
  }
}

static void on_set_drag_rects(void* host_ctx,
                              const ZanInvarRect* rects,
                              uint32_t count) {
  (void)host_ctx;
  if (rects && count > 0) {
    g_last_drag_w = rects[0].w;
  }
}

static int32_t on_unhandled_key(void* host_ctx, uint32_t key_code, uint32_t mods) {
  (void)host_ctx;
  (void)key_code;
  (void)mods;
  return 0;
}

typedef int (*smoke_pred_fn)(void* ctx);

static int pred_drag_ready(void* ctx) {
  (void)ctx;
  return g_last_drag_w > 0.0f;
}

static int pred_drag_grew(void* ctx) {
  return g_last_drag_w > *(const float*)ctx;
}

static int pred_tabs_activated(void* ctx) {
  (void)ctx;
  return g_activate_count >= 1 && g_close_count >= 1;
}

static int pred_nav_submitted(void* ctx) {
  return g_nav_count >= 1 && g_close_count >= *(const int*)ctx + 1;
}

static int pred_toolbar_toggled(void* ctx) {
  return g_toolbar_toggle_count >= *(const int*)ctx + 1;
}

static void pump_ms_until(DWORD min_quiet_ms, DWORD hard_end) {
  // Pure Win32 message loop — NO manual host tick polling (proves WM_APP /
  // WM_TIMER drive embedded frames autonomously!). Extend the quiet window if
  // a single DispatchMessageW stalls >= 30ms (e.g. WARP software present, given
  // GetTickCount()'s 15.6ms resolution), up to the caller's deadline. Check bounds
  // before every dispatch so a steady message stream cannot overrun the deadline.
  DWORD quiet_end = GetTickCount() + min_quiet_ms;
  for (;;) {
    DWORD now = GetTickCount();
    if ((int32_t)(now - quiet_end) >= 0 || (int32_t)(now - hard_end) >= 0) {
      break;
    }
    MSG msg;
    if (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
      DWORD t0 = GetTickCount();
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
      DWORD t1 = GetTickCount();
      if ((int32_t)(t1 - t0) >= 30) {
        quiet_end = t1 + min_quiet_ms;
      }
    } else {
      Sleep(8);
    }
  }
}

static void pump_ms(DWORD min_quiet_ms) {
  pump_ms_until(min_quiet_ms, GetTickCount() + (min_quiet_ms > 2500 ? min_quiet_ms : 2500));
}

static int pump_until(smoke_pred_fn pred, void* ctx, DWORD max_ms) {
  DWORD end = GetTickCount() + max_ms;
  for (;;) {
    if (pred(ctx)) {
      return 1;
    }
    if ((int32_t)(GetTickCount() - end) >= 0) {
      return 0;
    }
    MSG msg;
    if (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    } else {
      Sleep(8);
    }
  }
}

static IUIAutomationElement* uia_find_by_name(IUIAutomation* uia,
                                              HWND hwnd,
                                              const wchar_t* name) {
  IUIAutomationElement* root = NULL;
  if (FAILED(uia->lpVtbl->ElementFromHandle(uia, hwnd, &root)) || !root) {
    return NULL;
  }
  VARIANT v;
  VariantInit(&v);
  v.vt = VT_BSTR;
  v.bstrVal = SysAllocString(name);
  IUIAutomationCondition* cond = NULL;
  IUIAutomationElement* found = NULL;
  if (SUCCEEDED(uia->lpVtbl->CreatePropertyCondition(uia, UIA_NamePropertyId, v, &cond)) && cond) {
    (void)root->lpVtbl->FindFirst(root, TreeScope_Descendants, cond, &found);
    cond->lpVtbl->Release(cond);
  }
  VariantClear(&v);
  root->lpVtbl->Release(root);
  return found;
}

static int uia_has_focused_edit(IUIAutomation* uia, HWND hwnd) {
  if (!uia) {
    return 0;
  }
  IUIAutomationElement* root = NULL;
  if (FAILED(uia->lpVtbl->ElementFromHandle(uia, hwnd, &root)) || !root) {
    return 0;
  }
  VARIANT v_type;
  VariantInit(&v_type);
  v_type.vt = VT_I4;
  v_type.lVal = UIA_EditControlTypeId;
  VARIANT v_focus;
  VariantInit(&v_focus);
  v_focus.vt = VT_BOOL;
  v_focus.boolVal = VARIANT_TRUE;
  IUIAutomationCondition* c_type = NULL;
  IUIAutomationCondition* c_focus = NULL;
  IUIAutomationCondition* c_and = NULL;
  IUIAutomationElement* found = NULL;
  if (SUCCEEDED(uia->lpVtbl->CreatePropertyCondition(uia, UIA_ControlTypePropertyId, v_type, &c_type)) && c_type &&
      SUCCEEDED(uia->lpVtbl->CreatePropertyCondition(uia, UIA_HasKeyboardFocusPropertyId, v_focus, &c_focus)) && c_focus &&
      SUCCEEDED(uia->lpVtbl->CreateAndCondition(uia, c_type, c_focus, &c_and)) && c_and) {
    (void)root->lpVtbl->FindFirst(root, TreeScope_Descendants, c_and, &found);
  }
  int ok = found != NULL;
  if (found) found->lpVtbl->Release(found);
  if (c_and) c_and->lpVtbl->Release(c_and);
  if (c_focus) c_focus->lpVtbl->Release(c_focus);
  if (c_type) c_type->lpVtbl->Release(c_type);
  root->lpVtbl->Release(root);
  return ok;
}

typedef struct {
  IUIAutomation* uia;
  HWND hwnd;
  const wchar_t* name;
  int require_focused_edit;
} UiaReadyCtx;

static int pred_uia_ready(void* ctx) {
  const UiaReadyCtx* c = (const UiaReadyCtx*)ctx;
  if (!c || !c->uia) {
    return 0;
  }
  if (c->name) {
    IUIAutomationElement* el = uia_find_by_name(c->uia, c->hwnd, c->name);
    if (!el) {
      return 0;
    }
    el->lpVtbl->Release(el);
  }
  if (c->require_focused_edit && !uia_has_focused_edit(c->uia, c->hwnd)) {
    return 0;
  }
  return 1;
}

// ---- --sidebar-corners ----

#define CARD_W 232
#define CARD_H 290
#define CARD_R_DIP 12

static const COLORREF kParentColors[2] = {RGB(200, 32, 56), RGB(32, 88, 208)};
static HWND g_card = NULL;
static int g_card_r = 0;          // the region's radius (px), 0 docked
static int g_composed_said[8];
static int g_composed_n = 0;

// The browser's region: both halves, hard (opaque card) or coverage (transparent card).
static void card_region(HWND child, int r, int coverage) {
  if (r <= 0) {
    SetWindowRgn(child, NULL, TRUE);
    return;
  }
  HRGN top = ZanFlyoutRegionHalf(CARD_W, 0, CARD_H / 2, r, 1, coverage);
  HRGN bottom = ZanFlyoutRegionHalf(CARD_W, CARD_H / 2, CARD_H, r, 0, coverage);
  if (top && bottom && CombineRgn(top, top, bottom, RGN_OR) != ERROR &&
      SetWindowRgn(child, top, TRUE)) {
    top = NULL;
  }
  if (top) DeleteObject(top);
  if (bottom) DeleteObject(bottom);
}

// As ZanInvarSidebar::OnComposed: inside the card's frame, before it is drawn.
static void on_card_composed(void* host_ctx, int32_t sid, int32_t composed) {
  (void)host_ctx;
  (void)sid;
  if (g_composed_n < 8) g_composed_said[g_composed_n] = composed;
  g_composed_n++;
  if (g_card) card_region(g_card, g_card_r, composed);
}

static int pred_composed_said(void* ctx) {
  return g_composed_n >= *(const int*)ctx;
}

typedef struct {
  int partial;         // corner pixels the parent shows through in part
  int exterior_bg;     // the outer corner pixel is the parent's color, both times
  int exterior_card;   // the outer corner pixel is the card's own over each parent color (docked: square; the
                       // card's paper texture varies by a few levels from pixel to pixel)
  int interior_same;   // the pixel at (r-1, r-1) is the card's alone, both times
  int interior_known;  // ... and the card color main's opaque card showed there (not a black or empty frame)
  int hit_parent;      // a click at the outer corner pixel reaches the parent
  int hit_outer_card;  // ... or the card's own HWND (docked)
  int hit_card;        // a click at (r/2, r/2) reaches the card's own HWND
  COLORREF interior;
} CornerLook;

// The card's color at (r-1, r-1) as main's opaque card draws it ("before"); 0xFFFFFFFF until then.
static COLORREF g_card_color = 0xFFFFFFFFu;

static int near_color(COLORREF a, COLORREF b) {
  return abs((int)GetRValue(a) - (int)GetRValue(b)) <= 8 && abs((int)GetGValue(a) - (int)GetGValue(b)) <= 8 &&
         abs((int)GetBValue(a) - (int)GetBValue(b)) <= 8;
}

// Where --sidebar-corners writes what the screen shows of its own parent's client area, one 24-bit BMP per stage
// and parent color (NULL: none written).
static const char* g_shots_dir = NULL;

static void save_client_bmp(HDC screen, HWND parent, const char* label, int phase) {
  if (!g_shots_dir) return;
  RECT rc;
  POINT at = {0, 0};
  if (!GetClientRect(parent, &rc) || !ClientToScreen(parent, &at)) return;
  const int w = rc.right, h = rc.bottom, stride = ((w * 3) + 3) & ~3;
  HDC mem = CreateCompatibleDC(screen);
  BITMAPINFO bi = {0};
  bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
  bi.bmiHeader.biWidth = w;
  bi.bmiHeader.biHeight = h;  // (bottom-up, as a BMP file keeps it)
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 24;
  bi.bmiHeader.biCompression = BI_RGB;
  void* bits = NULL;
  HBITMAP dib = mem ? CreateDIBSection(mem, &bi, DIB_RGB_COLORS, &bits, NULL, 0) : NULL;
  if (dib && bits) {
    HGDIOBJ old = SelectObject(mem, dib);
    BitBlt(mem, 0, 0, w, h, screen, at.x, at.y, SRCCOPY | CAPTUREBLT);
    SelectObject(mem, old);
    GdiFlush();
    char path[MAX_PATH];
    snprintf(path, sizeof(path), "%s\\%s-%s.bmp", g_shots_dir, label, phase ? "blue" : "red");
    FILE* f = fopen(path, "wb");
    if (f) {
      BITMAPFILEHEADER fh = {0};
      fh.bfType = 0x4D42;
      fh.bfOffBits = sizeof(fh) + sizeof(bi.bmiHeader);
      fh.bfSize = fh.bfOffBits + (DWORD)(stride * h);
      fwrite(&fh, sizeof(fh), 1, f);
      fwrite(&bi.bmiHeader, sizeof(bi.bmiHeader), 1, f);
      fwrite(bits, (size_t)stride * (size_t)h, 1, f);
      fclose(f);
      printf("[corner] wrote %s (%dx%d, Windows screen pixels of the smoke's own window)\n", path, w, h);
    }
  }
  if (dib) DeleteObject(dib);
  if (mem) DeleteDC(mem);
}

// One BitBlt of the r x r screen square at (x0, y0) into `out` as GetPixel's COLORREFs (a GetPixel each makes
// the compositor read the screen back each time). 0 when nothing could be read.
static int capture_rect_colorrefs(HDC screen, int x0, int y0, int r, COLORREF* out) {
  if (!screen || !out || r <= 0 || r > 64) return 0;
  HDC mem = CreateCompatibleDC(screen);
  BITMAPINFO bi = {0};
  bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
  bi.bmiHeader.biWidth = r;
  bi.bmiHeader.biHeight = -r;  // (top-down)
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  bi.bmiHeader.biCompression = BI_RGB;
  void* bits = NULL;
  HBITMAP dib = mem ? CreateDIBSection(mem, &bi, DIB_RGB_COLORS, &bits, NULL, 0) : NULL;
  int ok = 0;
  HGDIOBJ old = dib && bits ? SelectObject(mem, dib) : NULL;
  if (old && old != HGDI_ERROR) {
    const int blt = BitBlt(mem, 0, 0, r, r, screen, x0, y0, SRCCOPY | CAPTUREBLT) != 0;
    const int flushed = GdiFlush() != 0;
    HGDIOBJ restored = SelectObject(mem, old);
    ok = blt && flushed && restored && restored != HGDI_ERROR;
    for (int i = 0; ok && i < r * r; ++i) {
      const uint8_t* p = (const uint8_t*)bits + (size_t)i * 4;  // (BGRX)
      out[i] = RGB(p[2], p[1], p[0]);
    }
  }
  if (mem) DeleteDC(mem);  // (before the DIB, which it may still hold)
  if (dib) DeleteObject(dib);
  return ok;
}

// The first opaque surface has no composed callback. Its ground can stay at
// RGB(237, 234, 229) while WIC decodes "zan-sidebar-paper-light" asynchronously.
// Wait for the paper to appear and settle before measuring over both backgrounds.
static void wait_card_settled(HWND parent, int r, zan_invar_tick_fn tick, DWORD max_ms) {
  if (r <= 0) return;
  const DWORD start = GetTickCount();
  HBRUSH brush = CreateSolidBrush(kParentColors[0]);
  if (!brush) {
    fprintf(stderr, "[corner] before: could not create background brush\n");
    return;
  }
  LONG_PTR previous = SetClassLongPtrW(parent, GCLP_HBRBACKGROUND, (LONG_PTR)brush);
  RedrawWindow(parent, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW);
  if (r > 64) r = 64;  // Match sample_corner's capture bounds.
  COLORREF prev = CLR_INVALID;
  int matches = 0;
  while (GetTickCount() - start < max_ms) {
    tick();
    pump_ms_until(40, start + max_ms);
    if (GetTickCount() - start >= max_ms) break;
    POINT inner = {r - 1, r - 1};
    COLORREF c;
    HDC screen = GetDC(NULL);
    if (!screen || !ClientToScreen(g_card, &inner) || !capture_rect_colorrefs(screen, inner.x, inner.y, 1, &c))
      c = CLR_INVALID;
    if (screen) ReleaseDC(NULL, screen);
    const int card = c != CLR_INVALID && GetRValue(c) + GetGValue(c) + GetBValue(c) > 120 &&
                     !near_color(c, kParentColors[0]) && !near_color(c, kParentColors[1]) &&
                     !near_color(c, RGB(237, 234, 229));
    matches = card && c == prev ? matches + 1 : 0;
    prev = c;
    if (matches == 3) break;
  }
  SetClassLongPtrW(parent, GCLP_HBRBACKGROUND, previous);
  DeleteObject(brush);
  printf("[corner] before %s after %lums (%06lx)\n", matches == 3 ? "settled" : "timed out",
         (unsigned long)(GetTickCount() - start), (unsigned long)prev);
}

static void set_switch(const wchar_t* name, const wchar_t* value) {
  wchar_t key[64];
  _snwprintf(key, 64, L"INVAR_%ls", name);
  key[63] = 0;
  SetEnvironmentVariableW(key, value);
}

// The r x r top-left corner over each parent color: how much of the parent shows through each pixel (percent).
static CornerLook sample_corner(const char* label, HWND parent, int r, zan_invar_tick_fn tick) {
  static COLORREF px[2][64 * 64];
  CornerLook look = {0};
  POINT origin = {0, 0};
  ClientToScreen(g_card, &origin);
  if (r > 64) r = 64;
  for (int phase = 0; phase < 2; ++phase) {
    HBRUSH brush = CreateSolidBrush(kParentColors[phase]);
    SetClassLongPtrW(parent, GCLP_HBRBACKGROUND, (LONG_PTR)brush);
    RedrawWindow(parent, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW);
    for (int frame = 0; frame < 6; ++frame) {
      tick();
      pump_ms(40);
    }
    HDC screen = GetDC(NULL);
    if (!screen || !capture_rect_colorrefs(screen, origin.x, origin.y, r, px[phase])) {
      fprintf(stderr, "FAIL: [corner] %s: could not read the %dx%d screen corner at (%ld,%ld)\n", label, r, r,
              origin.x, origin.y);
      if (screen) ReleaseDC(NULL, screen);
      SetClassLongPtrW(parent, GCLP_HBRBACKGROUND, 0);
      DeleteObject(brush);
      exit(1);
    }
    save_client_bmp(screen, parent, label, phase);
    ReleaseDC(NULL, screen);
    SetClassLongPtrW(parent, GCLP_HBRBACKGROUND, 0);
    DeleteObject(brush);
  }
  const int span = GetRValue(kParentColors[0]) - GetRValue(kParentColors[1]);
  printf("[corner] %s r=%d: parent showing through, percent per pixel\n", label, r);
  for (int y = 0; y < r; ++y) {
    printf("[corner] %s", label);
    for (int x = 0; x < r; ++x) {
      const int shown = GetRValue(px[0][y * r + x]) - GetRValue(px[1][y * r + x]);
      const int pct = (shown * 100 + span / 2) / span;
      if (pct > 10 && pct < 90) look.partial++;
      printf(" %3d", pct);
    }
    printf("\n");
  }
  const COLORREF in0 = px[0][r * r - 1], in1 = px[1][r * r - 1];
  look.exterior_bg = px[0][0] == kParentColors[0] && px[1][0] == kParentColors[1];
  look.exterior_card = near_color(px[0][0], in0) && near_color(px[1][0], in1);
  look.interior = in0;
  look.interior_same = in0 == in1;
  if (g_card_color == 0xFFFFFFFFu) {
    // (main's card: neither parent color, not black)
    const int lit = GetRValue(in0) + GetGValue(in0) + GetBValue(in0) > 120;
    if (look.interior_same && lit && !near_color(in0, kParentColors[0]) && !near_color(in0, kParentColors[1]))
      g_card_color = in0;
  }
  look.interior_known = g_card_color != 0xFFFFFFFFu && near_color(in0, g_card_color) && near_color(in1, g_card_color);
  POINT outer = origin;
  POINT inner = {origin.x + r / 2, origin.y + r / 2};
  HWND at_outer = WindowFromPoint(outer);
  HWND at_inner = WindowFromPoint(inner);
  look.hit_parent = at_outer == parent;
  look.hit_outer_card = at_outer == g_card;
  look.hit_card = at_inner == g_card;
  printf("[corner] %s: partial %d/%d, outer %06lx/%06lx, inner %06lx/%06lx (card %06lx), hit outer %p (parent %p), "
         "hit inner %p (card %p)\n",
         label, look.partial, r * r, (unsigned long)px[0][0], (unsigned long)px[1][0], (unsigned long)in0,
         (unsigned long)in1, (unsigned long)g_card_color, (void*)at_outer, (void*)parent, (void*)at_inner,
         (void*)g_card);
  fflush(stdout);
  return look;
}

static HWND place_card(HWND parent, HWND child) {
  SetParent(child, parent);
  if (GetParent(child) != parent) return NULL;
  SetWindowPos(child, HWND_TOP, 32, 32, CARD_W, CARD_H, SWP_NOACTIVATE | SWP_SHOWWINDOW);
  return child;
}

static void park_card(HWND child, int32_t sid, zan_invar_detach_fn detach) {
  ShowWindow(child, SW_HIDE);
  SetWindowRgn(child, NULL, FALSE);
  SetParent(child, HWND_MESSAGE);
  detach(sid);
  g_card = NULL;
  pump_ms(60);
}

// Every stage shows the same one tab (sidebar_card_corners_test.pion and the Tester 2x renders use it too), whole.
static const char kCardSnapshot[] =
    "{\"activeProfileId\":\"Default\",\"activeTabId\":1,"
    "\"tabs\":[{\"id\":1,\"title\":\"Alpha\",\"url\":\"https://alpha.test/\"}]}";

static int run_sidebar_corners(HMODULE dll, const ZanInvarHostVtable* vt, zan_invar_attach_fn attach,
                               zan_invar_native_view_fn view, zan_invar_push_snapshot_fn push,
                               zan_invar_detach_fn detach, zan_invar_tick_fn tick,
                               const wchar_t* host_class) {
  zan_invar_attach_composited_fn attach_composited =
      (zan_invar_attach_composited_fn)GetProcAddress(dll, "zan_invar_attach_composited");
  zan_invar_set_sidebar_corners_fn corners =
      (zan_invar_set_sidebar_corners_fn)GetProcAddress(dll, "zan_invar_set_sidebar_corners");
  if (!attach_composited || !corners) {
    fprintf(stderr, "FAIL: zan_invar_attach_composited / zan_invar_set_sidebar_corners not exported\n");
    return 0;
  }
  HWND parent = CreateWindowExW(WS_EX_TOPMOST, host_class, L"Sidebar corners", WS_POPUP | WS_VISIBLE, 40, 40, 320,
                                400, NULL, NULL, GetModuleHandleW(NULL), NULL);
  if (!parent) return 0;
  const UINT dpi = GetDpiForWindow(parent);
  const int r = CARD_R_DIP * (int)dpi / 96;  // (rounded down, as the browser's coverage region is)
  g_card_color = 0xFFFFFFFFu;
  printf("[corner] Mock host, Windows %u DPI, card radius %d DIP = %d px\n", dpi, CARD_R_DIP, r);

  // Before (main): opaque card, hard region.
  int32_t sid = attach("sidebar", 7, 0, vt, NULL);
  g_card = sid > 0 ? place_card(parent, (HWND)view(sid)) : NULL;
  if (!g_card) return 0;
  push(sid, kCardSnapshot, (uint32_t)strlen(kCardSnapshot));
  card_region(g_card, r, 0);
  wait_card_settled(parent, r, tick, 3000);
  CornerLook before = sample_corner("before", parent, r, tick);
  park_card(g_card, sid, detach);

  // After: transparent card; its first frame says composed before it is drawn.
  g_composed_n = 0;
  sid = attach_composited("sidebar", 7, vt, NULL, on_card_composed);
  g_card = sid > 0 ? place_card(parent, (HWND)view(sid)) : NULL;
  if (!g_card) return 0;
  g_card_r = r;
  card_region(g_card, r, 0);  // (composed unknown till its first frame: as the browser starts)
  corners(sid, CARD_R_DIP, CARD_R_DIP);
  push(sid, kCardSnapshot, (uint32_t)strlen(kCardSnapshot));
  int one = 1;
  pump_until(pred_composed_said, &one, 3000);
  const int after_said = g_composed_n == 1 && g_composed_said[0] == 1;
  CornerLook after = sample_corner("after", parent, r, tick);
  // Docked: no radii, no region.
  g_card_r = 0;
  corners(sid, 0, 0);
  card_region(g_card, 0, 1);
  CornerLook docked = sample_corner("docked", parent, r, tick);
  park_card(g_card, sid, detach);

  // DirectComposition unavailable as it is attached: opaque, square inside the hard region; then back.
  set_switch(L"NO_DCOMP", L"1");
  g_composed_n = 0;
  sid = attach_composited("sidebar", 7, vt, NULL, on_card_composed);
  g_card = sid > 0 ? place_card(parent, (HWND)view(sid)) : NULL;
  if (!g_card) return 0;
  g_card_r = r;
  card_region(g_card, r, 0);
  corners(sid, CARD_R_DIP, CARD_R_DIP);
  push(sid, kCardSnapshot, (uint32_t)strlen(kCardSnapshot));
  pump_until(pred_composed_said, &one, 3000);
  const int fallback_said = g_composed_n == 1 && g_composed_said[0] == 0;
  CornerLook fallback = sample_corner("fallback", parent, r, tick);
  set_switch(L"NO_DCOMP", NULL);
  int two = 2;
  pump_until(pred_composed_said, &two, 5000);
  const int recovered_said = g_composed_n == 2 && g_composed_said[1] == 1;
  CornerLook recovered = sample_corner("recovered", parent, r, tick);
  park_card(g_card, sid, detach);
  DestroyWindow(parent);

  const int ok =
      before.partial == 0 && before.exterior_bg && before.interior_known && before.hit_parent && before.hit_card &&
      after_said && after.partial >= 3 && after.exterior_bg && after.interior_known && after.hit_parent &&
      after.hit_card && docked.partial == 0 && docked.exterior_card && docked.interior_known &&
      docked.hit_outer_card && docked.hit_card && fallback_said && fallback.partial == 0 && fallback.exterior_bg &&
      fallback.interior_known && fallback.hit_parent && fallback.hit_card && recovered_said &&
      recovered.partial >= 3 && recovered.exterior_bg && recovered.interior_known && recovered.hit_parent &&
      recovered.hit_card;
  printf("{\"ok\":%s,\"afterComposedSaid\":%s,\"fallbackOpaqueSaid\":%s,\"recoveredComposedSaid\":%s,"
         "\"partial\":{\"before\":%d,\"after\":%d,\"docked\":%d,\"fallback\":%d,\"recovered\":%d}}\n",
         ok ? "true" : "false", after_said ? "true" : "false", fallback_said ? "true" : "false",
         recovered_said ? "true" : "false", before.partial, after.partial, docked.partial, fallback.partial,
         recovered.partial);
  return ok;
}

static LRESULT CALLBACK host_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  return DefWindowProcW(hwnd, msg, wp, lp);
}

// What the page menu's child is sent as it goes away (a thread WH_CALLWNDPROC hook: nothing installed on it).
static HWND g_watched;
static int g_watch_seq, g_capture_lost_at, g_destroyed_at;
static LRESULT CALLBACK watch_child(int code, WPARAM wp, LPARAM lp) {
  const CWPSTRUCT* m = (const CWPSTRUCT*)lp;
  if (code == HC_ACTION && m && m->hwnd == g_watched) {
    if (m->message == WM_CAPTURECHANGED && !g_capture_lost_at) g_capture_lost_at = ++g_watch_seq;
    if (m->message == WM_DESTROY && !g_destroyed_at) g_destroyed_at = ++g_watch_seq;
  }
  return CallNextHookEx(NULL, code, wp, lp);
}

static int menu_measured(void* ctx) {
  (void)ctx;
  return g_menu_measured;
}

static int check_page_menu(HWND owner, const ZanInvarHostVtable* vt,
                           zan_invar_attach_fn attach, zan_invar_native_view_fn view,
                           zan_invar_push_snapshot_fn push, zan_invar_detach_fn detach) {
  HWND popup = CreateWindowExW(WS_EX_NOACTIVATE, L"ZanWinEmbedSmokeHost", L"Menu",
      WS_POPUP, 40, 40, 640, 320, owner, NULL, GetModuleHandleW(NULL), NULL);
  if (!popup) return 0;
  int32_t sid = attach("context_menu", 12, 1, vt, (void*)3);
  HWND child = sid > 0 ? (HWND)view(sid) : NULL;
  if (!child) return 0;
  SetParent(child, popup);
  SetWindowPos(child, NULL, 0, 0, 640, 320, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
  const char snapshot[] =
      "{\"pageMenuOnly\":true,\"menu\":{\"epoch\":7,\"level\":0,\"items\":["
      "{\"type\":\"command\",\"id\":1,\"label\":\"Back\",\"enabled\":false},"
      "{\"type\":\"command\",\"id\":2,\"label\":\"Reload\"}]}}";
  push(sid, snapshot, sizeof(snapshot) - 1);
  ShowWindow(popup, SW_SHOWNOACTIVATE);
  if (!pump_until(menu_measured, NULL, 2500)) return 0;
  SetFocus(owner);
  UINT dpi = GetDpiForWindow(child);
  LPARAM row = MAKELPARAM(MulDiv(90, dpi, 96), MulDiv(49, dpi, 96));
  SendMessageW(child, WM_MOUSEMOVE, 0, row);
  SendMessageW(child, WM_LBUTTONDOWN, MK_LBUTTON, row);
  pump_ms(50);
  // Chromium cancels the menu on deactivation, before the release can run.
  if (GetFocus() != owner || GetCapture() != child || g_menu_activations) return 0;
  ReleaseCapture();
  SendMessageW(child, WM_LBUTTONUP, 0, row);
  if (g_menu_activations) return 0;
  SendMessageW(child, WM_LBUTTONDOWN, MK_LBUTTON, row);
  SendMessageW(child, WM_LBUTTONUP, 0, row);
  int ok = GetFocus() == owner && GetCapture() != child &&
           g_menu_activations == 1 && g_menu_target;
  // Pressed and not released as the menu goes away (the host parks it, then detaches): capture is let go before the
  // window is destroyed, the window and its subclass are gone, and nothing is activated.
  SendMessageW(child, WM_LBUTTONDOWN, MK_LBUTTON, row);
  const int held = GetCapture() == child;
  g_watched = child;
  g_watch_seq = g_capture_lost_at = g_destroyed_at = 0;
  HHOOK hook = SetWindowsHookExW(WH_CALLWNDPROC, watch_child, NULL, GetCurrentThreadId());
  ShowWindow(child, SW_HIDE);
  SetParent(child, HWND_MESSAGE);
  const int held_parked = GetCapture() == child;
  detach(sid);
  if (hook) UnhookWindowsHookEx(hook);
  g_watched = NULL;
  const int let_go = hook && held && GetCapture() != child && !IsWindow(child) && g_capture_lost_at > 0 &&
                     g_destroyed_at > g_capture_lost_at && g_menu_activations == 1;
  printf("{\"pageMenuDetachPressed\":%s,\"held\":%s,\"heldParked\":%s,\"captureLostAt\":%d,\"destroyedAt\":%d}\n",
         let_go ? "true" : "false", held ? "true" : "false", held_parked ? "true" : "false", g_capture_lost_at,
         g_destroyed_at);
  DestroyWindow(popup);
  return ok && let_go;
}

static int menu_measured_epoch_8(void* ctx) {
  (void)ctx;
  return g_menu_last_epoch == 8 && g_menu_last_h >= 200.0;
}

static int menu_measured_epoch_9(void* ctx) {
  (void)ctx;
  return g_menu_last_epoch == 9 && g_menu_last_h >= 200.0;
}

static int check_page_menu_warm_reopen(HWND owner,
                                       const ZanInvarHostVtable* vt,
                                       zan_invar_attach_fn attach,
                                       zan_invar_native_view_fn view,
                                       zan_invar_push_snapshot_fn push,
                                       zan_invar_detach_fn detach,
                                       zan_invar_clear_visual_fn clear_visual,
                                       zan_invar_present_now_ex_fn present_now_ex) {
  g_menu_measured = 0;
  g_menu_measure_count = 0;
  g_menu_empty_measure_count = 0;
  g_menu_last_h = 0.0;
  g_menu_last_epoch = 0;

  HWND popup = CreateWindowExW(WS_EX_NOACTIVATE, L"ZanWinEmbedSmokeHost", L"MenuWarm",
      WS_POPUP, 40, 40, 320, 360, owner, NULL, GetModuleHandleW(NULL), NULL);
  if (!popup) return 0;
  int32_t sid = attach("context_menu", 12, 1, vt, (void*)4);
  HWND child = sid > 0 ? (HWND)view(sid) : NULL;
  if (!child) {
    DestroyWindow(popup);
    return 0;
  }
  SetParent(child, popup);
  SetWindowPos(child, HWND_TOP, 0, 0, 320, 360, SWP_NOACTIVATE | SWP_SHOWWINDOW);

  const char snap7[] =
      "{\"pageMenuOnly\":true,\"menu\":{\"epoch\":7,\"level\":0,\"items\":["
      "{\"type\":\"command\",\"id\":1,\"label\":\"Back\"},"
      "{\"type\":\"command\",\"id\":2,\"label\":\"Forward\"},"
      "{\"type\":\"command\",\"id\":3,\"label\":\"Reload\"},"
      "{\"type\":\"command\",\"id\":4,\"label\":\"Save as...\"},"
      "{\"type\":\"command\",\"id\":5,\"label\":\"Print...\"},"
      "{\"type\":\"command\",\"id\":6,\"label\":\"Open in reading mode\"},"
      "{\"type\":\"command\",\"id\":7,\"label\":\"View page source\"},"
      "{\"type\":\"command\",\"id\":8,\"label\":\"Inspect\"}]}}";
  push(sid, snap7, sizeof(snap7) - 1);
  ShowWindow(popup, SW_SHOWNOACTIVATE);
  SetWindowPos(child, HWND_TOP, 0, 0, 320, 360, SWP_NOACTIVATE | SWP_SHOWWINDOW);
  if (present_now_ex) {
    (void)present_now_ex(sid, ZAN_INVAR_PRESENT_NO_DWM_FLUSH);
  }
  if (!g_menu_measured) {
    (void)pump_until(menu_measured, NULL, 2500);
  }
  const int open1_ok = (g_menu_measure_count >= 1) &&
                       (g_menu_empty_measure_count == 0) &&
                       (g_menu_last_h >= 200.0) &&
                       (g_menu_last_epoch == 7);
  const double h1 = g_menu_last_h;

  // Park and explicitly shrink popup/child to stale 236x32 capsule size:
  // must emit 0 empty-capsule pageMenuMeasured reports.
  ShowWindow(popup, SW_HIDE);
  const char snap_empty[] =
      "{\"pageMenuOnly\":true,\"menu\":{\"epoch\":0,\"level\":0,\"items\":[],"
      "\"path\":[],\"subRect\":[0,0,0,0],\"iconScope\":\"\"}}";
  push(sid, snap_empty, sizeof(snap_empty) - 1);
  if (clear_visual) {
    (void)clear_visual(sid);
  }
  SetWindowPos(popup, NULL, 40, 40, 236, 32, SWP_NOZORDER | SWP_NOACTIVATE);
  SetWindowPos(child, NULL, 0, 0, 236, 32, SWP_NOZORDER | SWP_NOACTIVATE);
  pump_ms(50);
  const int park_empty_count = g_menu_empty_measure_count;

  // Escape-from-236x32 check (epoch=8): even if first present runs at 236x32,
  // page_menu.pion must immediately report full natural height >= 240pt.
  const int before_escape_count = g_menu_measure_count;
  g_menu_last_h = 0.0;
  g_menu_last_epoch = 0;
  const char snap8[] =
      "{\"pageMenuOnly\":true,\"menu\":{\"epoch\":8,\"level\":0,\"items\":["
      "{\"type\":\"command\",\"id\":1,\"label\":\"Back\"},"
      "{\"type\":\"command\",\"id\":2,\"label\":\"Forward\"},"
      "{\"type\":\"command\",\"id\":3,\"label\":\"Reload\"},"
      "{\"type\":\"command\",\"id\":4,\"label\":\"Save as...\"},"
      "{\"type\":\"command\",\"id\":5,\"label\":\"Print...\"},"
      "{\"type\":\"command\",\"id\":6,\"label\":\"Open in reading mode\"},"
      "{\"type\":\"command\",\"id\":7,\"label\":\"View page source\"},"
      "{\"type\":\"command\",\"id\":8,\"label\":\"Inspect\"}]}}";
  push(sid, snap8, sizeof(snap8) - 1);
  ShowWindow(popup, SW_SHOWNOACTIVATE);
  if (present_now_ex) {
    (void)present_now_ex(sid, ZAN_INVAR_PRESENT_NO_DWM_FLUSH);
  }
  if (g_menu_last_epoch != 8) {
    (void)pump_until(menu_measured_epoch_8, NULL, 2500);
  }
  const int escape_ok = (g_menu_measure_count > before_escape_count) &&
                        (g_menu_empty_measure_count == 0) &&
                        (g_menu_last_h >= 200.0) &&
                        (g_menu_last_epoch == 8);
  const double h_escape = g_menu_last_h;

  // Park again and force stale default attach size (240x600), then reopen
  // epoch=9 following Show()'s exact order: Push -> ShowWindow(SW_SHOWNOACTIVATE)
  // -> SetWindowPos(child to new target 340x320) -> present_now_ex. Verify
  // GetClientRect(child) reflects the synced 340x320 bounds (never stale).
  ShowWindow(popup, SW_HIDE);
  push(sid, snap_empty, sizeof(snap_empty) - 1);
  if (clear_visual) {
    (void)clear_visual(sid);
  }
  SetWindowPos(popup, NULL, 40, 40, 240, 600, SWP_NOZORDER | SWP_NOACTIVATE);
  SetWindowPos(child, NULL, 0, 0, 240, 600, SWP_NOZORDER | SWP_NOACTIVATE);
  pump_ms(50);

  const int before_reopen_count = g_menu_measure_count;
  g_menu_last_h = 0.0;
  g_menu_last_epoch = 0;
  const char snap9[] =
      "{\"pageMenuOnly\":true,\"menu\":{\"epoch\":9,\"level\":0,\"items\":["
      "{\"type\":\"command\",\"id\":1,\"label\":\"Back\"},"
      "{\"type\":\"command\",\"id\":2,\"label\":\"Forward\"},"
      "{\"type\":\"command\",\"id\":3,\"label\":\"Reload\"},"
      "{\"type\":\"command\",\"id\":4,\"label\":\"Save as...\"},"
      "{\"type\":\"command\",\"id\":5,\"label\":\"Print...\"},"
      "{\"type\":\"command\",\"id\":6,\"label\":\"Open in reading mode\"},"
      "{\"type\":\"command\",\"id\":7,\"label\":\"View page source\"},"
      "{\"type\":\"command\",\"id\":8,\"label\":\"Inspect\"}]}}";
  push(sid, snap9, sizeof(snap9) - 1);
  ShowWindow(popup, SW_SHOWNOACTIVATE);
  SetWindowPos(popup, NULL, 40, 40, 340, 320, SWP_NOZORDER | SWP_NOACTIVATE);
  SetWindowPos(child, HWND_TOP, 0, 0, 340, 320, SWP_NOACTIVATE | SWP_SHOWWINDOW);
  if (present_now_ex) {
    (void)present_now_ex(sid, ZAN_INVAR_PRESENT_NO_DWM_FLUSH);
  }
  if (g_menu_last_epoch != 9) {
    (void)pump_until(menu_measured_epoch_9, NULL, 2500);
  }
  RECT rc = {0, 0, 0, 0};
  const int client_ok = GetClientRect(child, &rc) && rc.right == 340 && rc.bottom == 320;
  const int open2_ok = client_ok &&
                       (g_menu_measure_count > before_reopen_count) &&
                       (g_menu_empty_measure_count == 0) &&
                       (g_menu_last_h >= 200.0) &&
                       (g_menu_last_epoch == 9);
  const double h2 = g_menu_last_h;
  const int ok = open1_ok && (park_empty_count == 0) && escape_ok && open2_ok;

  printf("{\"pageMenuWarmReopen\":%s,\"h1\":%.1f,\"hEscape\":%.1f,\"h2\":%.1f,\"clientW\":%ld,\"clientH\":%ld,\"emptyMeasures\":%d,\"epoch2\":%d}\n",
         ok ? "true" : "false", h1, h_escape, h2, (long)rc.right, (long)rc.bottom,
         g_menu_empty_measure_count, g_menu_last_epoch);

  ShowWindow(child, SW_HIDE);
  SetParent(child, HWND_MESSAGE);
  detach(sid);
  DestroyWindow(popup);
  return ok;
}

#ifndef DWMWA_CLOAK
#define DWMWA_CLOAK 13
#endif
typedef HRESULT (WINAPI *dwm_set_window_attr_fn)(HWND, DWORD, LPCVOID, DWORD);

// Mirrors ZanOverlayWidget::Show() on warm-hidden reopen: small popup -> hide ->
// full-window newTab resized while hidden -> DWMWA_CLOAK(TRUE) -> ShowWindow ->
// zan_invar_present_now(sid_ov) -> DWMWA_CLOAK(FALSE).
static int check_overlay_reopen_cloak(HWND host_ov, HWND child_ov, int32_t sid_ov,
                                      zan_invar_push_snapshot_fn fn_push,
                                      zan_invar_tick_fn fn_tick,
                                      zan_invar_capabilities_fn fn_caps,
                                      zan_invar_present_now_fn fn_present_now,
                                      zan_invar_clear_visual_fn fn_clear_visual,
                                      zan_invar_present_now_ex_fn fn_present_now_ex,
                                      zan_invar_set_root_cloaked_fn fn_set_root_cloaked,
                                      IUIAutomation* uia) {
  HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
  dwm_set_window_attr_fn fn_dwm_set_attr =
      dwm ? (dwm_set_window_attr_fn)GetProcAddress(dwm, "DwmSetWindowAttribute") : NULL;

  int caps_ok = fn_caps != NULL && ((fn_caps() & ZAN_INVAR_CAP_PRESENT_NOW) != 0);
  int invalid_sid_ok =
      fn_present_now != NULL && fn_present_now(0) == 0 && fn_present_now(999) == 0 &&
      fn_clear_visual != NULL && fn_clear_visual(0) == 0 && fn_clear_visual(999) == 0 &&
      fn_present_now_ex != NULL &&
      fn_present_now_ex(0, ZAN_INVAR_PRESENT_NO_DWM_FLUSH) == 0 &&
      fn_present_now_ex(999, ZAN_INVAR_PRESENT_NO_DWM_FLUSH) == 0 &&
      fn_set_root_cloaked != NULL && fn_set_root_cloaked(0, 1) == 0 &&
      fn_set_root_cloaked(999, 1) == 0;

  // 0. Close the modal Settings overlay left open by Step 3 (matching real
  //    ZanOverlayWidget, which closes any active overlay before opening a popup).
  const char ov_close_settings[] =
      "{\"overlayOnly\":true,\"overlay\":{\"open\":false,\"seq\":3}}";
  fn_push(sid_ov, ov_close_settings, (uint32_t)(sizeof(ov_close_settings) - 1));
  fn_tick();
  pump_ms(20);

  // 1. Shrink overlay to a small popup with a valid tab payload (tab 1 exists in
  //    the preceding baseline snapshot) and verify the context menu renders.
  SetWindowPos(host_ov, NULL, 0, 0, 260, 180, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
  SetWindowPos(child_ov, NULL, 0, 0, 240, 160, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
  const char ov_popup[] =
      "{\"overlayOnly\":true,\"overlay\":{\"open\":true,\"seq\":4,\"intent\":\"popup\","
      "\"popup\":{\"windowId\":\"w1\",\"originSurface\":1,\"popupId\":\"tab-ctx\","
      "\"generation\":4,\"openerToken\":\"t1\",\"inputSource\":\"pointer\","
      "\"payload\":\"{\\\"kind\\\":\\\"tab\\\",\\\"target\\\":\\\"1\\\"}\","
      "\"boundsLocalDip\":{\"x\":10,\"y\":10,\"w\":240,\"h\":160},"
      "\"anchorLocalDip\":{\"x\":10,\"y\":10,\"w\":1,\"h\":1},"
      "\"anchorInOverlayDip\":{\"x\":0,\"y\":0,\"w\":1,\"h\":1},"
      "\"workAreaLocalDip\":{\"x\":0,\"y\":0,\"w\":960,\"h\":640}}}}";
  fn_push(sid_ov, ov_popup, (uint32_t)(sizeof(ov_popup) - 1));
  fn_tick();
  int popup_uia_ok = 1;
  if (uia) {
    UiaReadyCtx popup_ready = {uia, child_ov, L"Sidebar Context Menu", 0};
    popup_uia_ok = pump_until(pred_uia_ready, &popup_ready, 2500);
  } else {
    pump_ms(40);
  }

  // 2. Hide warm overlay HWND (keeping DComp swapchain at popup size).
  ShowWindow(host_ov, SW_HIDE);
  const char ov_hide[] = "{\"overlayOnly\":true,\"overlay\":{\"open\":false,\"seq\":4}}";
  fn_push(sid_ov, ov_hide, (uint32_t)(sizeof(ov_hide) - 1));
  pump_ms(20);

  // 3. Reopen as full-window newTab: push state & resize while hidden.
  //    Negative control: before ShowWindow + fn_tick(), newTab UIA must NOT be present.
  const char ov_newtab[] =
      "{\"overlayOnly\":true,\"overlay\":{\"open\":true,\"seq\":5,"
      "\"intent\":\"newTab\",\"scope\":\"all\",\"initialQuery\":\"\"}}";
  fn_push(sid_ov, ov_newtab, (uint32_t)(sizeof(ov_newtab) - 1));
  SetWindowPos(host_ov, NULL, 0, 0, 960, 640, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
  SetWindowPos(child_ov, NULL, 0, 0, 960, 640, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
  int neg_before_tick_ok = 1;
  if (uia) {
    IUIAutomationElement* premature = uia_find_by_name(uia, child_ov, L"Omnibox Suggestions");
    neg_before_tick_ok = (premature == NULL);
    if (premature) {
      premature->lpVtbl->Release(premature);
    }
  }

  // 4. Cloak -> ShowWindow -> synchronous zan_invar_present_now(sid_ov) -> uncloak.
  int cloaked = 0;
  BOOL cloak_on = TRUE;
  if (fn_dwm_set_attr &&
      SUCCEEDED(fn_dwm_set_attr(host_ov, DWMWA_CLOAK, &cloak_on, sizeof(cloak_on)))) {
    cloaked = 1;
  }
  ShowWindow(host_ov, SW_SHOWNOACTIVATE);
  int present_now_ok = fn_present_now ? (fn_present_now(sid_ov) == 1) : 0;
  if (cloaked && IsWindow(host_ov)) {
    BOOL cloak_off = FALSE;
    (void)fn_dwm_set_attr(host_ov, DWMWA_CLOAK, &cloak_off, sizeof(cloak_off));
  }
  if (dwm) {
    FreeLibrary(dwm);
  }

  RECT rc = {0};
  int size_ok = IsWindow(host_ov) && IsWindow(child_ov) && IsWindowVisible(child_ov) &&
                GetClientRect(child_ov, &rc) && rc.right == 960 && rc.bottom == 640;
  int sync_uia_ok = 1;
  if (uia) {
    IUIAutomationElement* el = uia_find_by_name(uia, child_ov, L"Omnibox Suggestions");
    sync_uia_ok = el != NULL;
    if (el) {
      el->lpVtbl->Release(el);
    }
  }
  pump_ms(40);
  // 5. Exercise Order #2 0-VBlank atomic reopen: hide -> clear_visual ->
  //    present_now_ex(SYNC_PARENT | NO_DWM_FLUSH) BEFORE ShowWindow -> show.
  ShowWindow(host_ov, SW_HIDE);
  int clear_visual_ok = fn_clear_visual ? (fn_clear_visual(sid_ov) == 1) : 0;
  int present_now_ex_ok =
      fn_present_now_ex
          ? (fn_present_now_ex(sid_ov,
                               ZAN_INVAR_PRESENT_SYNC_PARENT |
                                   ZAN_INVAR_PRESENT_NO_DWM_FLUSH) == 1)
          : 0;
  ShowWindow(host_ov, SW_SHOWNOACTIVATE);
  pump_ms(20);
  int all_ok = caps_ok && invalid_sid_ok && present_now_ok && clear_visual_ok &&
               present_now_ex_ok && popup_uia_ok && neg_before_tick_ok &&
               size_ok && sync_uia_ok;
  printf("{\"overlayReopenCloak\":%s,\"cloaked\":%s,\"capsOk\":%s,\"invalidSidOk\":%s,\"presentNowOk\":%s,\"clearVisualOk\":%s,\"presentNowExOk\":%s,\"popupUiaOk\":%s,\"negBeforeTickOk\":%s,\"sizeOk\":%s,\"syncUiaOk\":%s}\n",
         all_ok ? "true" : "false",
         cloaked ? "true" : "false",
         caps_ok ? "true" : "false",
         invalid_sid_ok ? "true" : "false",
         present_now_ok ? "true" : "false",
         clear_visual_ok ? "true" : "false",
         present_now_ex_ok ? "true" : "false",
         popup_uia_ok ? "true" : "false",
         neg_before_tick_ok ? "true" : "false",
         size_ok ? "true" : "false",
         sync_uia_ok ? "true" : "false");
  return all_ok;
}

// Mirrors ZanInvarSidebar::OnHostBoundsChanged() on hidden -> visible hover
// flyout reveal: hide child HWND -> push updated snapshot -> size while still
// hidden (no SWP_SHOWWINDOW) -> zan_invar_present_now(sid_side) == 1 -> show.
static int check_sidebar_flyout_present_now(HWND child_side,
                                            int32_t sid_side,
                                            zan_invar_push_snapshot_fn fn_push,
                                            zan_invar_present_now_fn fn_present_now,
                                            IUIAutomation* uia) {
  ShowWindow(child_side, SW_HIDE);
  const int hidden_ok = !IsWindowVisible(child_side);
  const char flyout_snap[] =
      "{\"windowId\":\"w1\",\"activeProfileId\":\"Default\",\"activeTabId\":1,"
      "\"activeUrl\":\"https://example.com\",\"topInset\":38,\"leadingInset\":76,"
      "\"tabs\":[{\"id\":1,\"title\":\"Flyout Present Now\",\"url\":\"https://example.com\",\"loading\":true}]}";
  fn_push(sid_side, flyout_snap, (uint32_t)(sizeof(flyout_snap) - 1));
  SetWindowPos(child_side, NULL, 4, 4, 232, 712, SWP_NOZORDER | SWP_NOACTIVATE);
  const int still_hidden_ok = !IsWindowVisible(child_side);
  int neg_before_ok = 1;
  if (uia) {
    IUIAutomationElement* premature = uia_find_by_name(uia, child_side, L"Stop Loading");
    neg_before_ok = (premature == NULL);
    if (premature) premature->lpVtbl->Release(premature);
  }
  const int present_ok = fn_present_now ? (fn_present_now(sid_side) == 1) : 0;
  SetWindowPos(child_side, HWND_TOP, 4, 4, 232, 712, SWP_NOACTIVATE | SWP_SHOWWINDOW);
  RECT rc = {0};
  const int shown_ok = IsWindow(child_side) && IsWindowVisible(child_side) &&
                       GetClientRect(child_side, &rc) && rc.right == 232 && rc.bottom == 712;
  int uia_ok = 1;
  if (uia) {
    IUIAutomationElement* btn = uia_find_by_name(uia, child_side, L"Stop Loading");
    uia_ok = btn != NULL;
    if (btn) btn->lpVtbl->Release(btn);
  }
  const int all_ok = hidden_ok && still_hidden_ok && neg_before_ok && present_ok && shown_ok && uia_ok;
  printf("{\"sidebarFlyoutPresentNow\":%s,\"hiddenOk\":%s,\"stillHiddenOk\":%s,\"negBeforeOk\":%s,\"presentOk\":%s,\"shownOk\":%s,\"uiaOk\":%s}\n",
         all_ok ? "true" : "false",
         hidden_ok ? "true" : "false",
         still_hidden_ok ? "true" : "false",
         neg_before_ok ? "true" : "false",
         present_ok ? "true" : "false",
         shown_ok ? "true" : "false",
         uia_ok ? "true" : "false");
  return all_ok;
}

static int capture_client_rgb(HWND hwnd, uint8_t** out_bits, int* out_w,
                              int* out_h, int* out_stride) {
  RECT rc = {0};
  POINT at = {0, 0};
  if (!GetClientRect(hwnd, &rc) || !ClientToScreen(hwnd, &at) ||
      rc.right <= 0 || rc.bottom <= 0) {
    return 0;
  }
  const int w = rc.right;
  const int h = rc.bottom;
  const int stride = ((w * 3) + 3) & ~3;
  const size_t nbytes = (size_t)stride * (size_t)h;
  HDC screen = GetDC(NULL);
  if (!screen) {
    return 0;
  }
  HDC mem = CreateCompatibleDC(screen);
  BITMAPINFO bi = {0};
  bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
  bi.bmiHeader.biWidth = w;
  bi.bmiHeader.biHeight = -h;
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 24;
  bi.bmiHeader.biCompression = BI_RGB;
  void* bits = NULL;
  HBITMAP dib = mem ? CreateDIBSection(mem, &bi, DIB_RGB_COLORS, &bits, NULL, 0) : NULL;
  int ok = 0;
  if (dib && bits) {
    HGDIOBJ old = SelectObject(mem, dib);
    BOOL blt = BitBlt(mem, 0, 0, w, h, screen, at.x, at.y, SRCCOPY | CAPTUREBLT);
    SelectObject(mem, old);
    GdiFlush();
    if (blt) {
      uint8_t* copy = (uint8_t*)malloc(nbytes);
      if (copy) {
        memcpy(copy, bits, nbytes);
        *out_bits = copy;
        *out_w = w;
        *out_h = h;
        *out_stride = stride;
        ok = 1;
      }
    }
  }
  if (dib) DeleteObject(dib);
  if (mem) DeleteDC(mem);
  ReleaseDC(NULL, screen);
  return ok;
}

static int count_non_uniform_pixels(const uint8_t* buf, int w, int h, int stride) {
  if (!buf || w <= 0 || h <= 0) return 0;
  const uint8_t b0 = buf[0], g0 = buf[1], r0 = buf[2];
  int diff = 0;
  for (int y = 0; y < h; ++y) {
    const uint8_t* row = buf + (size_t)y * (size_t)stride;
    for (int x = 0; x < w; ++x) {
      const uint8_t* px = row + (size_t)x * 3;
      if (px[0] != b0 || px[1] != g0 || px[2] != r0) {
        diff++;
      }
    }
  }
  return diff;
}

static int count_diff_pixels(const uint8_t* a, const uint8_t* b, int w, int h, int stride) {
  if (!a || !b || w <= 0 || h <= 0) return 0;
  int diff = 0;
  for (int y = 0; y < h; ++y) {
    const uint8_t* ra = a + (size_t)y * (size_t)stride;
    const uint8_t* rb = b + (size_t)y * (size_t)stride;
    for (int x = 0; x < w; ++x) {
      const uint8_t* pa = ra + (size_t)x * 3;
      const uint8_t* pb = rb + (size_t)x * 3;
      if (pa[0] != pb[0] || pa[1] != pb[1] || pa[2] != pb[2]) {
        diff++;
      }
    }
  }
  return diff;
}

// Regression gate for invar#1180: hiding the only remaining sidebar surface while
// another embedded surface ("toast") detaches drives win_closed()->tell_state()
// to set app_visible()=false. Re-showing the sidebar child HWND must recover
// app_visible() and resume autonomous loading-skeleton repaints via WM_TIMER alone
// (zero fn_push, zero fn_tick, zero mouse/keyboard input).
static int check_spinner_recovery_after_hidden_detach(
    const wchar_t* host_class,
    const ZanInvarHostVtable* vt,
    zan_invar_attach_fn fn_attach,
    zan_invar_native_view_fn fn_view,
    zan_invar_push_snapshot_fn fn_push,
    zan_invar_detach_fn fn_detach,
    IUIAutomation* uia) {
  HWND host_sb = CreateWindowExW(
      WS_EX_TOPMOST, host_class, L"ZanSpinnerRecoveryHost", WS_POPUP | WS_VISIBLE,
      40, 40, 240, 320, NULL, NULL, GetModuleHandleW(NULL), NULL);
  if (!host_sb) {
    return 0;
  }

  int32_t sid_sb = fn_attach("sidebar", 7, 0, vt, NULL);
  HWND child_sb = sid_sb > 0 ? (HWND)fn_view(sid_sb) : NULL;
  if (sid_sb <= 0 || !child_sb || !IsWindow(child_sb)) {
    if (sid_sb > 0) {
      fn_detach(sid_sb);
    }
    DestroyWindow(host_sb);
    return 0;
  }

  SetParent(child_sb, host_sb);
  SetWindowPos(child_sb, NULL, 0, 0, 240, 320, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);

  const char loading_snap[] =
      "{\"windowId\":\"w_spin\",\"activeProfileId\":\"Default\",\"activeTabId\":1,"
      "\"activeUrl\":\"https://loading.example/\",\"topInset\":0,\"leadingInset\":0,"
      "\"tabs\":[{\"id\":1,\"title\":\"LoadingTab\",\"url\":\"https://loading.example/\",\"loading\":true}]}";
  fn_push(sid_sb, loading_snap, (uint32_t)(sizeof(loading_snap) - 1));

  int loading_uia_ok = 1;
  if (uia) {
    UiaReadyCtx spin_ready = {uia, child_sb, L"Loading", 0};
    loading_uia_ok = pump_until(pred_uia_ready, &spin_ready, 2500);
  } else {
    pump_ms(80);
  }

  // Hide sidebar while attaching & immediately detaching a temporary toast surface
  // so win_closed()->tell_state() observes zero visible surfaces (app_visible=false).
  ShowWindow(child_sb, SW_HIDE);
  pump_ms(40);
  int32_t sid_toast = fn_attach("toast", 5, 1, vt, NULL);
  if (sid_toast <= 0) {
    sid_toast = fn_attach("toast", 5, 0, vt, NULL);
  }
  int toast_ok = sid_toast > 0;
  if (toast_ok) {
    HWND child_toast = (HWND)fn_view(sid_toast);
    if (child_toast && IsWindow(child_toast)) {
      ShowWindow(child_toast, SW_HIDE);
      SetParent(child_toast, HWND_MESSAGE);
    }
    fn_detach(sid_toast);
    pump_ms(40);
  }

  // Re-show sidebar child HWND and pump ONLY Win32 messages (NO fn_push, NO fn_tick, NO input).
  ShowWindow(child_sb, SW_SHOW);
  pump_ms(120);

  uint8_t* f1 = NULL;
  uint8_t* f2 = NULL;
  int w1 = 0, h1 = 0, s1 = 0;
  int w2 = 0, h2 = 0, s2 = 0;
  int cap1_ok = capture_client_rgb(child_sb, &f1, &w1, &h1, &s1);
  pump_ms(220);
  int cap2_ok = capture_client_rgb(child_sb, &f2, &w2, &h2, &s2);

  int non_uniform1 = cap1_ok ? count_non_uniform_pixels(f1, w1, h1, s1) : 0;
  int non_uniform2 = cap2_ok ? count_non_uniform_pixels(f2, w2, h2, s2) : 0;
  int diff_px = (cap1_ok && cap2_ok && w1 == w2 && h1 == h2 && s1 == s2)
                    ? count_diff_pixels(f1, f2, w1, h1, s1)
                    : 0;
  if (cap1_ok && cap2_ok && diff_px == 0) {
    // One extra 160ms window in case WARP scheduling aliased a 1000ms spinner period.
    uint8_t* f3 = NULL;
    int w3 = 0, h3 = 0, s3 = 0;
    pump_ms(160);
    if (capture_client_rgb(child_sb, &f3, &w3, &h3, &s3) && w3 == w1 && h3 == h1 && s3 == s1) {
      diff_px = count_diff_pixels(f1, f3, w1, h1, s1);
      if (non_uniform2 < 100) {
        non_uniform2 = count_non_uniform_pixels(f3, w3, h3, s3);
      }
    }
    free(f3);
  }
  free(f1);
  free(f2);

  ShowWindow(child_sb, SW_HIDE);
  SetParent(child_sb, HWND_MESSAGE);
  fn_detach(sid_sb);
  pump_ms(40);
  DestroyWindow(host_sb);

  int ok = loading_uia_ok && toast_ok && cap1_ok && cap2_ok &&
           non_uniform1 >= 100 && non_uniform2 >= 100 && diff_px >= 4;
  printf("{\"spinnerRecoveryAfterHiddenDetach\":%s,\"loadingUiaOk\":%s,\"toastOk\":%s,"
         "\"nonUniform1\":%d,\"nonUniform2\":%d,\"diffPixels\":%d,\"animForced\":%s}\n",
         ok ? "true" : "false",
         loading_uia_ok ? "true" : "false",
         toast_ok ? "true" : "false",
         non_uniform1, non_uniform2, diff_px,
         g_anim_forced ? "true" : "false");
  return ok;
}

static int g_peek_rail_click_through = 0;

static LRESULT CALLBACK peek_rail_popup_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  if (g_peek_rail_click_through) {
    if (msg == WM_NCHITTEST) {
      return HTTRANSPARENT;
    }
    if (msg == WM_MOUSEACTIVATE) {
      return MA_NOACTIVATEANDEAT;
    }
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

// Mirrors ZanPeekRailWidget + MountPeekRailViewPlatform on Windows:
// verifies that an owned top-level popup with WS_EX_TRANSPARENT | WS_EX_NOACTIVATE
// + WM_NCHITTEST -> HTTRANSPARENT and an Invar Order #1 child HWND attached with
// ZAN_INVAR_EMBED_NON_ACTIVATING | ZAN_INVAR_EMBED_CLICK_THROUGH passes
// WindowFromPoint straight through to the underlying Peek widget while still
// presenting rendered DirectComposition pixels.
static int check_peek_rail_click_through(const wchar_t* host_class,
                                         const ZanInvarHostVtable* vt,
                                         zan_invar_attach_ex_fn fn_attach_ex,
                                         zan_invar_native_view_fn fn_view,
                                         zan_invar_push_snapshot_fn fn_push,
                                         zan_invar_detach_fn fn_detach,
                                         zan_invar_tick_fn fn_tick) {
  WNDCLASSEXW rwc = {0};
  rwc.cbSize = sizeof(rwc);
  rwc.lpfnWndProc = peek_rail_popup_wndproc;
  rwc.hInstance = GetModuleHandleW(NULL);
  rwc.lpszClassName = L"ZanPeekRailClickThroughPopup";
  RegisterClassExW(&rwc);

  HBRUSH bg_brush = CreateSolidBrush(RGB(240, 240, 240));
  HWND host_peek = CreateWindowExW(
      WS_EX_TOPMOST, host_class, L"ZanPeekUnderlyingHost", WS_POPUP | WS_VISIBLE,
      100, 100, 320, 320, NULL, NULL, GetModuleHandleW(NULL), NULL);
  if (!host_peek) {
    if (bg_brush) DeleteObject(bg_brush);
    return 0;
  }
  SetClassLongPtrW(host_peek, GCLP_HBRBACKGROUND, (LONG_PTR)bg_brush);
  RedrawWindow(host_peek, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW);

  HWND rail_popup = CreateWindowExW(
      WS_EX_NOACTIVATE | WS_EX_TOPMOST, rwc.lpszClassName, L"ZanPeekRailPopup",
      WS_POPUP, 180, 120, 120, 180, host_peek, NULL, GetModuleHandleW(NULL), NULL);
  if (!rail_popup) {
    SetClassLongPtrW(host_peek, GCLP_HBRBACKGROUND, 0);
    DestroyWindow(host_peek);
    if (bg_brush) DeleteObject(bg_brush);
    return 0;
  }

  int32_t sid_rail =
      fn_attach_ex ? fn_attach_ex("peek_rail", 9, 1,
                                  ZAN_INVAR_EMBED_NON_ACTIVATING |
                                      ZAN_INVAR_EMBED_CLICK_THROUGH,
                                  vt, (void*)11)
                   : -1;
  HWND child_rail = sid_rail > 0 ? (HWND)fn_view(sid_rail) : NULL;
  if (sid_rail <= 0 || !child_rail || !IsWindow(child_rail)) {
    if (sid_rail > 0) fn_detach(sid_rail);
    DestroyWindow(rail_popup);
    SetClassLongPtrW(host_peek, GCLP_HBRBACKGROUND, 0);
    DestroyWindow(host_peek);
    if (bg_brush) DeleteObject(bg_brush);
    return 0;
  }

  SetParent(child_rail, rail_popup);
  SetWindowPos(child_rail, NULL, 0, 0, 120, 180,
               SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);

  const char rail_snap[] =
      "{\"peekRailOnly\":true,\"peekRail\":{\"shown\":3,\"left\":12,\"top\":12,"
      "\"gap\":12,\"dark\":false,\"accent\":255,\"close\":0,\"expand\":0,\"split\":0,"
      "\"confirming\":false,\"pillGap\":0,\"pillLabel\":0,\"pillWords\":48,"
      "\"label\":\"Confirm\",\"lease\":11}}";
  fn_push(sid_rail, rail_snap, (uint32_t)(sizeof(rail_snap) - 1));
  ShowWindow(rail_popup, SW_SHOWNOACTIVATE);
  for (int i = 0; i < 4; ++i) {
    fn_tick();
    pump_ms(30);
  }

  // Negative control: without HTTRANSPARENT on rail_popup, WindowFromPoint is
  // swallowed by rail_popup (or child_rail) and never reaches host_peek.
  POINT pt = {180 + 28, 120 + 28};
  g_peek_rail_click_through = 0;
  HWND hit_before = WindowFromPoint(pt);
  const int neg_swallowed = (hit_before != host_peek);

  // Enable click-through (exact MountPeekRailViewPlatform behavior).
  g_peek_rail_click_through = 1;
  SetWindowLongPtrW(rail_popup, GWL_EXSTYLE,
                    GetWindowLongPtrW(rail_popup, GWL_EXSTYLE) |
                        WS_EX_TRANSPARENT | WS_EX_NOACTIVATE);
  SetWindowPos(rail_popup, NULL, 0, 0, 0, 0,
               SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
  fn_tick();
  pump_ms(40);

  const LRESULT child_nchittest = SendMessageW(child_rail, WM_NCHITTEST, 0, MAKELPARAM(pt.x, pt.y));
  const LRESULT nchittest = SendMessageW(rail_popup, WM_NCHITTEST, 0, MAKELPARAM(pt.x, pt.y));
  HWND hit_after = WindowFromPoint(pt);
  const int hit_through = (child_nchittest == HTTRANSPARENT) &&
                          (nchittest == HTTRANSPARENT) && (hit_after == host_peek);

  // Confirm DComp surface still renders visible non-uniform pixels (buttons).
  uint8_t* bits = NULL;
  int cw = 0, ch = 0, cstride = 0;
  int non_uniform = 0;
  if (capture_client_rgb(rail_popup, &bits, &cw, &ch, &cstride)) {
    non_uniform = count_non_uniform_pixels(bits, cw, ch, cstride);
    free(bits);
  }
  const int dcomp_rendered = non_uniform >= 20;

  ShowWindow(child_rail, SW_HIDE);
  SetParent(child_rail, HWND_MESSAGE);
  fn_detach(sid_rail);
  pump_ms(40);
  DestroyWindow(rail_popup);
  SetClassLongPtrW(host_peek, GCLP_HBRBACKGROUND, 0);
  DestroyWindow(host_peek);
  if (bg_brush) DeleteObject(bg_brush);

  const int ok = neg_swallowed && hit_through && dcomp_rendered;
  printf("{\"peekRailClickThrough\":%s,\"negSwallowed\":%s,\"hitThrough\":%s,"
         "\"nchittest\":%ld,\"dcompRendered\":%s,\"nonUniform\":%d}\n",
         ok ? "true" : "false", neg_swallowed ? "true" : "false",
         hit_through ? "true" : "false", (long)nchittest,
         dcomp_rendered ? "true" : "false", non_uniform);
  return ok;
}

// ---------------------------------------------------------------------------
// SPIKE (never merged): `--drm-probe` attaches the `drm_probe` surface (Invar's own
// system web view) and prints what it tells its host, then ends the page's
// processes by their exact ids to see what the surface says.
#include <tlhelp32.h>
#include <wchar.h>

static int g_drm_states, g_drm_title_ok, g_drm_not_here, g_drm_error, g_drm_cookie_set, g_drm_cookie_get, g_drm_closed;
static char g_drm_last[2048];

static void drm_caps_heard(const char* method, uint32_t method_len, const char* buf);
static void drm_probe_heard(const char* method, uint32_t method_len, const char* params, uint32_t params_len) {
  char buf[2048];
  uint32_t n = params_len < sizeof(buf) - 1 ? params_len : (uint32_t)(sizeof(buf) - 1);
  if (params && n) memcpy(buf, params, n);
  buf[n] = '\0';
  printf("DRM_PROBE t=%lu %.*s %s\n", (unsigned long)GetTickCount(), (int)method_len, method, buf);
  fflush(stdout);
  drm_caps_heard(method, method_len, buf);
  if (method_len == 13 && memcmp(method, "drmProbeState", 13) == 0) {
    g_drm_states++;
    memcpy(g_drm_last, buf, n + 1);
    if (strstr(buf, "\"title\":\"Example Domain\"")) g_drm_title_ok = 1;
    if (strstr(buf, "\"here\":false")) g_drm_not_here = 1;
    g_drm_error = strstr(buf, "\"error\":\"\"") ? 0 : 1;
  } else if (method_len == 15 && memcmp(method, "drmProbeCookies", 15) == 0) {
    if (strstr(buf, "\"phase\":\"set\"")) g_drm_cookie_set = 1;
    if (strstr(buf, "\"phase\":\"get\"")) g_drm_cookie_get = 1;
  } else if (method_len == 12 && memcmp(method, "drmProbeNote", 12) == 0) {
    if (strstr(buf, "\"what\":\"closed\"")) g_drm_closed = 1;
    if (strstr(buf, "unsupported")) g_drm_cookie_get = g_drm_cookie_set = -1;
  }
}

typedef struct DrmProc { DWORD pid, ppid; int kind; } DrmProc;  // kind: 1 browser, 2 renderer, 3 other
typedef LONG (WINAPI *drm_ntqip_fn)(HANDLE, int, PVOID, ULONG, PULONG);

static int drm_cmdline_has(DWORD pid, const wchar_t* needle) {
  static drm_ntqip_fn ntqip;
  if (!ntqip) ntqip = (drm_ntqip_fn)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess");
  if (!ntqip) return 0;
  HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!h) return 0;
  static BYTE buf[65536];
  ULONG got = 0;
  int has = 0;
  if (ntqip(h, 60 /* ProcessCommandLineInformation */, buf, sizeof(buf) - 2, &got) >= 0) {
    struct { USHORT len, cap; PWSTR p; }* us = (void*)buf;
    if (us->p && us->len < 60000) {
      us->p[us->len / 2] = 0;
      has = wcsstr(us->p, needle) != NULL;
    }
  }
  CloseHandle(h);
  return has;
}

// The WebView2 processes started under this one (its browser process is this process's child).
static int drm_procs(DrmProc* out, int cap) {
  static PROCESSENTRY32W all[4096];
  int total = 0;
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snap == INVALID_HANDLE_VALUE) return 0;
  PROCESSENTRY32W pe;
  pe.dwSize = sizeof(pe);
  if (Process32FirstW(snap, &pe)) {
    do { if (total < 4096) all[total++] = pe; } while (Process32NextW(snap, &pe));
  }
  CloseHandle(snap);
  int n = 0;
  DWORD me = GetCurrentProcessId();
  for (int pass = 0; pass < 4; pass++) {
    for (int i = 0; i < total; i++) {
      if (_wcsicmp(all[i].szExeFile, L"msedgewebview2.exe") != 0) continue;
      int known = 0, under = all[i].th32ParentProcessID == me;
      for (int k = 0; k < n; k++) {
        if (out[k].pid == all[i].th32ProcessID) known = 1;
        if (out[k].pid == all[i].th32ParentProcessID) under = 1;
      }
      if (known || !under || n >= cap) continue;
      out[n].pid = all[i].th32ProcessID;
      out[n].ppid = all[i].th32ParentProcessID;
      out[n].kind = all[i].th32ParentProcessID == me ? 1
                    : drm_cmdline_has(all[i].th32ProcessID, L"--type=renderer") ? 2 : 3;
      n++;
    }
  }
  return n;
}

static int drm_alive(DWORD pid) {
  HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
  if (!h) return 0;
  int alive = WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
  CloseHandle(h);
  return alive;
}

static int drm_end(DWORD pid) {
  HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
  if (!h) return 0;
  int ok = TerminateProcess(h, 99) != 0;
  CloseHandle(h);
  return ok;
}

static int pred_drm_title_or_gone(void* c) { (void)c; return g_drm_title_ok || g_drm_not_here; }
static int pred_drm_error(void* c) { (void)c; return g_drm_error; }
static int pred_drm_cookies(void* c) { (void)c; return g_drm_cookie_get != 0; }
static int pred_drm_closed(void* c) { (void)c; return g_drm_closed; }
static int pred_drm_changed(void* c) { return g_drm_states != *(int*)c; }

static void drm_print_procs(const char* when, DrmProc* p, int n) {
  printf("DRM_PROBE procs %s n=%d:", when, n);
  for (int i = 0; i < n; i++) printf(" %lu/%s", (unsigned long)p[i].pid, p[i].kind == 1 ? "browser" : p[i].kind == 2 ? "renderer" : "other");
  printf("\n");
  fflush(stdout);
}

static int run_drm_probe(const ZanInvarHostVtable* vt, zan_invar_attach_fn fn_attach, zan_invar_native_view_fn fn_view,
                         zan_invar_push_snapshot_fn fn_push, zan_invar_detach_fn fn_detach, const wchar_t* cls, int kept) {
  DrmProc before[64], procs[64];
  int n0 = drm_procs(before, 64);
  drm_print_procs("before-attach", before, n0);
  HWND host = CreateWindowExW(0, cls, L"ZanDrmProbeHost", WS_OVERLAPPEDWINDOW, 40, 40, 1040, 760, NULL, NULL,
                              GetModuleHandleW(NULL), NULL);
  ShowWindow(host, SW_SHOWNOACTIVATE);
  int leftover_total = 0, title_a = 0, error_after_renderer = 0, cookies = 0, changed_after_browser = 0, title_b = 0;
  DWORD t_attach = 0, t_title = 0;
  for (int round = 0; round < 2; round++) {
    g_drm_states = g_drm_title_ok = g_drm_not_here = g_drm_error = g_drm_closed = 0;
    g_drm_cookie_set = g_drm_cookie_get = 0;
    t_attach = GetTickCount();
    int32_t sid = kept ? fn_attach("drm_probe_kept", 14, 0, vt, (void*)(intptr_t)(20 + round)) : fn_attach("drm_probe", 9, 0, vt, (void*)(intptr_t)(20 + round));
    HWND child = sid > 0 ? (HWND)fn_view(sid) : NULL;
    printf("DRM_PROBE round=%d attach sid=%d child=%p\n", round, sid, (void*)child);
    if (!child) return 0;
    SetParent(child, host);
    SetWindowPos(child, NULL, 0, 0, 1000, 700, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    pump_until(pred_drm_title_or_gone, NULL, 60000);
    t_title = GetTickCount();
    printf("DRM_PROBE round=%d title_ok=%d not_here=%d states=%d ms_to_title=%lu last=%s\n", round, g_drm_title_ok,
           g_drm_not_here, g_drm_states, (unsigned long)(t_title - t_attach), g_drm_last);
    int n = drm_procs(procs, 64);
    drm_print_procs("after-load", procs, n);
    if (round == 0) {
      title_a = g_drm_title_ok;
      const char* ask = "{\"cmd\":\"cookies\"}";
      fn_push(sid, ask, (uint32_t)strlen(ask));
      pump_until(pred_drm_cookies, NULL, 20000);
      cookies = g_drm_cookie_get;
      // Hidden and shown again, as a tab switched away from and back.
      ShowWindow(child, SW_HIDE);
      pump_ms(1500);
      ShowWindow(child, SW_SHOWNA);
      pump_ms(800);
      int ended = 0;
      for (int i = 0; i < n; i++) if (procs[i].kind == 2) ended += drm_end(procs[i].pid);
      printf("DRM_PROBE ended renderers=%d\n", ended);
      pump_until(pred_drm_error, NULL, 20000);
      error_after_renderer = g_drm_error;
      printf("DRM_PROBE after-renderer-end error=%d last=%s\n", g_drm_error, g_drm_last);
    } else {
      title_b = g_drm_title_ok;
      int seen = g_drm_states, ended = 0;
      printf("DRM_PROBE ended browsers=%d\n", ended);
      changed_after_browser = pump_until(pred_drm_changed, &seen, 20000);
      printf("DRM_PROBE after-browser-end changed=%d last=%s\n", changed_after_browser, g_drm_last);
    }
    const char* bye = "{\"cmd\":\"close\"}";
    fn_push(sid, bye, (uint32_t)strlen(bye));
    pump_until(pred_drm_closed, NULL, 5000);
    int after_close_states = g_drm_states;
    ShowWindow(child, SW_HIDE);
    SetParent(child, HWND_MESSAGE);
    fn_detach(sid);
    pump_ms(4000);
    int left = 0;
    for (int i = 0; i < n; i++) left += drm_alive(procs[i].pid);
    int n2 = drm_procs(procs, 64);
    drm_print_procs("after-detach", procs, n2);
    printf("DRM_PROBE round=%d closed=%d states_after_close=%d left_of_loaded=%d left_now=%d\n", round, g_drm_closed,
           g_drm_states - after_close_states, left, n2);
    leftover_total += n2;
  }
  DestroyWindow(host);
  printf("{\"drmProbe\":true,\"titleFirst\":%s,\"cookiesRoundTrip\":%d,\"errorAfterRendererEnd\":%s,"
         "\"titleSecondAttach\":%s,\"changedAfterBrowserEnd\":%s,\"webviewProcessesLeft\":%d}\n",
         title_a ? "true" : "false", cookies, error_after_renderer ? "true" : "false", title_b ? "true" : "false",
         changed_after_browser ? "true" : "false", leftover_total);
  fflush(stdout);
  return title_a;
}

// SPIKE (never merged): `--drm-caps` opens the `drm_caps` surface (the container as the Mixed DRM Tab would open it on
// the Invar being pinned) on the test's own pages at 127.0.0.1:18459 and says what the view tells its host through
// each thing a person or the browser would do. Every wait has its own limit; every line is flushed as it is known.
static int g_caps_focus_true, g_caps_focus_false, g_caps_audio_true, g_caps_audio_false, g_caps_keys, g_caps_key_taken;
static int g_caps_said_keys, g_caps_open_tab, g_caps_full_true, g_caps_full_false, g_caps_cookies_url, g_caps_title_a;
static int g_caps_ckx_done;
static int g_caps_title_b, g_caps_title_slow, g_caps_kind_renderer, g_caps_kind_browser, g_caps_can_back;
static int g_caps_can_forward, g_caps_loading_on_a, g_caps_said_audio, g_caps_built, g_caps_focused;
static volatile LONG g_caps_box_false_before_close = -1;
static int g_caps_typed, g_caps_typed_euro;

static void drm_caps_heard(const char* method, uint32_t method_len, const char* buf) {
  if (method_len == 15 && memcmp(method, "drmProbeSupport", 15) == 0) g_caps_built++;
  if (method_len == 13 && memcmp(method, "drmProbeState", 13) == 0) {
    int a = strstr(buf, "\"title\":\"Zan A\"") != NULL, b = strstr(buf, "\"title\":\"Zan B\"") != NULL;
    if (a) g_caps_title_a++;
    if (b) g_caps_title_b++;
    if (strstr(buf, "\"title\":\"Zan Slow\"")) g_caps_title_slow++;
    if (strstr(buf, "\"kind\":\"renderer_exited\"")) g_caps_kind_renderer++;
    if (strstr(buf, "\"kind\":\"browser_exited\"")) g_caps_kind_browser++;
    g_caps_can_back = strstr(buf, "\"can_back\":true") != NULL;
    g_caps_can_forward = strstr(buf, "\"can_forward\":true") != NULL;
    // (the address still the old page's while the next one is asked for and not yet there)
    if (strstr(buf, "/a.html\"") && strstr(buf, "\"loading\":true") && a) g_caps_loading_on_a++;
  } else if (method_len == 12 && memcmp(method, "drmProbeNote", 12) == 0) {
    if (strstr(buf, "\"what\":\"focus\",\"detail\":\"true\"")) { g_caps_focus_true++; g_caps_focused = 1; }
    if (strstr(buf, "\"what\":\"focus\",\"detail\":\"false\"")) { g_caps_focus_false++; g_caps_focused = 0; }
    if (strstr(buf, "\"what\":\"audio\",\"detail\":\"true\"")) g_caps_audio_true++;
    if (strstr(buf, "\"what\":\"audio\",\"detail\":\"false\"")) g_caps_audio_false++;
    if (strstr(buf, "\"what\":\"fullscreen\",\"detail\":\"true\"")) g_caps_full_true++;
    if (strstr(buf, "\"what\":\"fullscreen\",\"detail\":\"false\"")) g_caps_full_false++;
    if (strstr(buf, "\"what\":\"key\"")) { g_caps_keys++; if (strstr(buf, "taken=true")) g_caps_key_taken++; }
    if (strstr(buf, "\"what\":\"said\",\"detail\":\"key ")) g_caps_said_keys++;
    if (strstr(buf, "\"what\":\"said\",\"detail\":\"audio ")) g_caps_said_audio++;
    if (strstr(buf, "\"what\":\"open_tab\"")) g_caps_open_tab++;
    if (strstr(buf, "\"what\":\"said\",\"detail\":\"typed ")) { g_caps_typed++; if (strstr(buf, "typed U+20ac")) g_caps_typed_euro++; }
    if (strstr(buf, "\"what\":\"cookies_url\"")) g_caps_cookies_url++;
    // (the cookie cases' own lines, as the surface told them: no value is in them)
    if (strstr(buf, "\"what\":\"ckx_")) { printf("DRM_CAPS_CKX %s\n", buf); fflush(stdout); }
    if (strstr(buf, "\"what\":\"ckx_done\"")) g_caps_ckx_done++;
  }
}

static int pred_caps_nonzero(void* c) { return *(int*)c != 0; }
static int pred_caps_more(void* c) { int** p = (int**)c; return *p[0] != *p[1]; }

static void caps_push(zan_invar_push_snapshot_fn fn_push, int32_t sid, const char* json) {
  fn_push(sid, json, (uint32_t)strlen(json));
}

static void caps_click_screen(int sx, int sy) {
  INPUT in[3];
  ZeroMemory(in, sizeof(in));
  int vw = GetSystemMetrics(SM_CXSCREEN), vh = GetSystemMetrics(SM_CYSCREEN);
  for (int i = 0; i < 3; i++) {
    in[i].type = INPUT_MOUSE;
    in[i].mi.dx = (LONG)((sx * 65535LL) / (vw > 1 ? vw - 1 : 1));
    in[i].mi.dy = (LONG)((sy * 65535LL) / (vh > 1 ? vh - 1 : 1));
  }
  in[0].mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE;
  in[1].mi.dwFlags = MOUSEEVENTF_LEFTDOWN | MOUSEEVENTF_ABSOLUTE;
  in[2].mi.dwFlags = MOUSEEVENTF_LEFTUP | MOUSEEVENTF_ABSOLUTE;
  SendInput(1, in, sizeof(INPUT));
  pump_ms(60);
  SendInput(2, in + 1, sizeof(INPUT));
}

// The window in front again, the way a person would: the other app's window put away, else a press on its title bar.
static HWND g_caps_other;
static int caps_front(HWND w) {
  if (IsIconic(w)) ShowWindow(w, SW_RESTORE);
  if (GetForegroundWindow() == w) return 1;
  wchar_t fc[64] = L"";
  GetClassNameW(GetForegroundWindow(), fc, 64);
  if (wcscmp(fc, L"MultitaskingViewFrame") == 0 || wcscmp(fc, L"XamlExplorerHostIslandWindow") == 0) {
    INPUT esc[2];
    ZeroMemory(esc, sizeof(esc));
    esc[0].type = esc[1].type = INPUT_KEYBOARD;
    esc[0].ki.wVk = esc[1].ki.wVk = VK_ESCAPE;
    esc[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, esc, sizeof(INPUT));
    pump_ms(400);
  }
  if (g_caps_other && !IsIconic(g_caps_other)) {
    ShowWindow(g_caps_other, SW_MINIMIZE);
    pump_ms(300);
  }
  if (GetForegroundWindow() != w) {
    SetForegroundWindow(w);
    pump_ms(150);
  }
  if (GetForegroundWindow() != w) {
    RECT r;
    GetWindowRect(w, &r);
    caps_click_screen(r.left + 300, r.top + 14);
    pump_ms(300);
  }
  return GetForegroundWindow() == w;
}

static void caps_click_in(HWND child, int x, int y) {
  POINT p = { x, y };
  ClientToScreen(child, &p);
  caps_click_screen(p.x, p.y);
}

// One key with the modifiers held (1 Ctrl, 2 Alt, 4 Shift), as a person's own.
static void caps_key(WORD vk, int mods) {
  INPUT in[8];
  ZeroMemory(in, sizeof(in));
  int n = 0;
  WORD held[3] = { VK_CONTROL, VK_MENU, VK_SHIFT };
  for (int i = 0; i < 3; i++) if (mods & (1 << i)) { in[n].type = INPUT_KEYBOARD; in[n].ki.wVk = held[i]; n++; }
  in[n].type = INPUT_KEYBOARD; in[n].ki.wVk = vk; n++;
  in[n].type = INPUT_KEYBOARD; in[n].ki.wVk = vk; in[n].ki.dwFlags = KEYEVENTF_KEYUP; n++;
  for (int i = 2; i >= 0; i--) if (mods & (1 << i)) { in[n].type = INPUT_KEYBOARD; in[n].ki.wVk = held[i]; in[n].ki.dwFlags = KEYEVENTF_KEYUP; n++; }
  SendInput(n, in, sizeof(INPUT));
}

static BOOL CALLBACK caps_find_pid_window(HWND w, LPARAM lp) {
  DWORD* want = (DWORD*)lp;
  DWORD pid = 0;
  GetWindowThreadProcessId(w, &pid);
  if (pid == want[0] && IsWindowVisible(w) && !GetWindow(w, GW_OWNER)) { want[1] = (DWORD)(uintptr_t)w; return FALSE; }
  return TRUE;
}

static DWORD WINAPI caps_close_box(LPVOID unused) {
  (void)unused;
  Sleep(2500);
  InterlockedExchange(&g_caps_box_false_before_close, (LONG)g_caps_focus_false);
  HWND box = FindWindowW(NULL, L"ZanDrmCapsBox");
  if (box) PostMessageW(box, WM_CLOSE, 0, 0);
  return 0;
}

typedef struct CapsCtx { zan_invar_push_snapshot_fn push; int32_t sid; HWND host, child, other; } CapsCtx;

// The page given the keys again (asked of the view; a press on it where asking is not enough).
static int caps_refocus(CapsCtx* c) {
  int front = caps_front(c->host);
  if (IsIconic(c->host)) ShowWindow(c->host, SW_RESTORE);
  int before = g_caps_focus_true;
  int* more[2] = { &g_caps_focus_true, &before };
  pump_until(pred_caps_more, more, 800);
  int by_itself = g_caps_focus_true != before;
  int by_ask = 0, by_press = 0;
  if (!by_itself && g_caps_focused) {
    printf("DRM_CAPS refocus front=%d already_held=1\n", front);
    fflush(stdout);
    return front;
  }
  if (!by_itself) {
    caps_push(c->push, c->sid, "{\"cmd\":\"focus\"}");
    by_ask = pump_until(pred_caps_more, more, 2500);
    if (!by_ask) {
      caps_click_in(c->child, 500, 60);
      by_press = pump_until(pred_caps_more, more, 2500);
    }
  }
  printf("DRM_CAPS refocus front=%d by_itself=%d by_ask=%d by_press=%d\n", front, by_itself, by_ask, by_press);
  fflush(stdout);
  return by_itself || by_ask || by_press;
}

static void caps_leave(CapsCtx* c, const char* how) {
  printf("DRM_CAPS leave begin how=%s\n", how);
  fflush(stdout);
  int had = caps_refocus(c);
  printf("DRM_CAPS leave acting how=%s\n", how);
  fflush(stdout);
  int before = g_caps_focus_false;
  int* more[2] = { &g_caps_focus_false, &before };
  DWORD t0 = GetTickCount();
  int done = 1, open_told = -1;
  printf("DRM_CAPS leave t=%lu how=%s host_front_before=%d focused_before=%d\n", (unsigned long)t0, how,
         GetForegroundWindow() == c->host, g_caps_focused);
  fflush(stdout);
  if (strcmp(how, "other_app") == 0) {
    done = c->other && SetForegroundWindow(c->other);
  } else if (strcmp(how, "alt_tab") == 0) {
    INPUT in[4];
    ZeroMemory(in, sizeof(in));
    for (int i = 0; i < 4; i++) in[i].type = INPUT_KEYBOARD;
    in[0].ki.wVk = VK_MENU; in[1].ki.wVk = VK_TAB;
    in[2].ki.wVk = VK_TAB; in[2].ki.dwFlags = KEYEVENTF_KEYUP;
    in[3].ki.wVk = VK_MENU; in[3].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, in, sizeof(INPUT));
    pump_ms(150);
    SendInput(2, in + 2, sizeof(INPUT));
  } else if (strcmp(how, "taskbar") == 0) {
    HWND bar = FindWindowW(L"Shell_TrayWnd", NULL);
    RECT r;
    done = bar && GetWindowRect(bar, &r);
    if (done) caps_click_screen(r.left + (r.right - r.left) * 3 / 4, (r.top + r.bottom) / 2);
  } else if (strcmp(how, "minimize") == 0) {
    ShowWindow(c->host, SW_MINIMIZE);
  } else if (strcmp(how, "host_focus") == 0) {
    SetFocus(c->host);
  } else if (strcmp(how, "system_dialog") == 0) {
    HANDLE th = CreateThread(NULL, 0, caps_close_box, NULL, 0, NULL);
    MessageBoxW(c->host, L"spike", L"ZanDrmCapsBox", MB_OK);  // (pumps messages itself: what is told meanwhile is heard)
    if (th) { WaitForSingleObject(th, 4000); CloseHandle(th); }
    open_told = (int)g_caps_box_false_before_close - before;
  }
  int told = done ? pump_until(pred_caps_more, more, 3000) : 0;
  HWND fg = GetForegroundWindow();
  wchar_t cls[64] = L"";
  if (fg) GetClassNameW(fg, cls, 64);
  printf("DRM_CAPS leave how=%s had_focus=%d done=%d focus_false_told=%d told_while_dialog_open=%d ms=%lu front_now=%ls "
         "host_front=%d\n", how, had, done, told, open_told, (unsigned long)(GetTickCount() - t0), cls, fg == c->host);
  fflush(stdout);
}

static void caps_try_key(CapsCtx* c, const char* name, WORD vk, int mods) {
  int k0 = g_caps_keys, t0 = g_caps_key_taken, s0 = g_caps_said_keys;
  caps_key(vk, mods);
  pump_ms(700);
  printf("DRM_CAPS key name=%s offered_to_app=%d taken_by_app=%d seen_by_page=%d\n", name, g_caps_keys - k0,
         g_caps_key_taken - t0, g_caps_said_keys - s0);
  fflush(stdout);
  (void)c;
}

// The page's two blocks (#ccddee over #eeddcc) read off the screen at four places of the container, a few times
// from the moment it is shown.
static void caps_sample(HWND child, int round, const char* what, DWORD t_shown, const POINT* pts) {
  // Every 10 ms or so for the first 200 ms (the host window is magenta here, so a pixel that is neither the page's
  // nor magenta is not the host's own), then twice more.
  int waits[23];
  waits[0] = 0;
  for (int i = 1; i <= 20; i++) waits[i] = 10;
  waits[21] = 300;
  waits[22] = 1000;
  for (int i = 0; i < 23; i++) {
    if (waits[i]) pump_ms_until(waits[i], GetTickCount() + waits[i] + 50);
    HDC dc = GetDC(NULL);
    printf("DRM_CAPS round=%d %s t+%lums pixels:", round, what, (unsigned long)(GetTickCount() - t_shown));
    for (int k = 0; k < 4; k++) {
      POINT q = pts[k];
      ClientToScreen(child, &q);
      COLORREF px = GetPixel(dc, q.x, q.y);
      printf(" %02x%02x%02x", GetRValue(px), GetGValue(px), GetBValue(px));
    }
    printf("\n");
    ReleaseDC(NULL, dc);
  }
  RECT cr;
  GetClientRect(child, &cr);
  printf("DRM_CAPS round=%d %s child_client=%ldx%ld (the page says its own size next)\n", round, what, cr.right, cr.bottom);
  fflush(stdout);
}

// A German layout for the window holding the keys, then right Alt+E (AltGr+E types the euro sign there) and left
// Ctrl+left Alt+E (a shortcut), by scan code as a keyboard sends them.
static void caps_altgr(void) {
  HKL de = LoadKeyboardLayoutW(L"00000407", KLF_ACTIVATE), us = LoadKeyboardLayoutW(L"00000409", 0);
  GUITHREADINFO gi;
  ZeroMemory(&gi, sizeof(gi));
  gi.cbSize = sizeof(gi);
  GetGUIThreadInfo(0, &gi);
  HWND keys = gi.hwndFocus ? gi.hwndFocus : GetForegroundWindow();
  wchar_t cls[80] = L"";
  GetClassNameW(keys, cls, 80);
  PostMessageW(keys, WM_INPUTLANGCHANGEREQUEST, 0, (LPARAM)de);
  pump_ms(700);
  HKL now = GetKeyboardLayout(GetWindowThreadProcessId(keys, NULL));
  printf("DRM_CAPS altgr layout_loaded=%p keys_window=%ls its_layout=%04x (0407 is German)\n", (void*)de, cls,
         (unsigned)((uintptr_t)now & 0xffff));
  for (int left = 0; left < 2; left++) {
    INPUT in[6];
    ZeroMemory(in, sizeof(in));
    int n = 0;
    if (left) { in[n].type = INPUT_KEYBOARD; in[n].ki.wScan = 0x1d; in[n].ki.dwFlags = KEYEVENTF_SCANCODE; n++; }
    in[n].type = INPUT_KEYBOARD; in[n].ki.wScan = 0x38; in[n].ki.dwFlags = KEYEVENTF_SCANCODE | (left ? 0 : KEYEVENTF_EXTENDEDKEY); n++;
    in[n].type = INPUT_KEYBOARD; in[n].ki.wScan = 0x12; in[n].ki.dwFlags = KEYEVENTF_SCANCODE; n++;
    int down = n;
    for (int i = down - 1; i >= 0; i--) { in[n] = in[i]; in[n].ki.dwFlags |= KEYEVENTF_KEYUP; n++; }
    int k0 = g_caps_keys, s0 = g_caps_said_keys, t0 = g_caps_typed, e0 = g_caps_typed_euro;
    SendInput(n, in, sizeof(INPUT));
    pump_ms(900);
    printf("DRM_CAPS altgr %s offered_to_app=%d seen_by_page_keys=%d typed=%d typed_euro=%d\n",
           left ? "left_ctrl_left_alt_e" : "right_alt_e", g_caps_keys - k0, g_caps_said_keys - s0, g_caps_typed - t0,
           g_caps_typed_euro - e0);
    fflush(stdout);
  }
  PostMessageW(keys, WM_INPUTLANGCHANGEREQUEST, 0, (LPARAM)us);
  ActivateKeyboardLayout(us, 0);
  pump_ms(400);
}

static int run_drm_caps(const ZanInvarHostVtable* vt, zan_invar_attach_fn fn_attach, zan_invar_native_view_fn fn_view,
                        zan_invar_push_snapshot_fn fn_push, zan_invar_detach_fn fn_detach, const wchar_t* cls) {
  DrmProc procs[64];
  HWND host = CreateWindowExW(0, cls, L"ZanDrmCapsHost", WS_OVERLAPPEDWINDOW, 40, 40, 1040, 760, NULL, NULL,
                              GetModuleHandleW(NULL), NULL);
  ShowWindow(host, SW_SHOW);
  wchar_t wv[64] = L"?";
  DWORD wvn = sizeof(wv);
  RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Microsoft\\EdgeUpdate\\Clients\\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}",
               L"pv", RRF_RT_REG_SZ, NULL, wv, &wvn);
  printf("DRM_CAPS host front=%d screen=%dx%d tray=%p webview2=%ls\n", caps_front(host), GetSystemMetrics(SM_CXSCREEN),
         GetSystemMetrics(SM_CYSCREEN), (void*)FindWindowW(L"Shell_TrayWnd", NULL), wv);
  fflush(stdout);
  // ZAN_CAPS_SHOW_ONLY: only "loaded while never shown, then shown, what is on the screen", three times over.
  int show_only = getenv("ZAN_CAPS_SHOW_ONLY") != NULL;
  for (int round = 0; round < (show_only ? 3 : 2); round++) {
    g_caps_title_a = g_caps_title_b = g_drm_closed = 0;
    DWORD t_attach = GetTickCount();
    int32_t sid = fn_attach("drm_caps", 8, 0, vt, (void*)(intptr_t)(40 + round));
    HWND child = sid > 0 ? (HWND)fn_view(sid) : NULL;
    printf("DRM_CAPS round=%d attach sid=%d child=%p\n", round, sid, (void*)child);
    fflush(stdout);
    if (!child) return 0;
    SetParent(child, host);
    // 1. Hidden from the start: does the first page come without ever being shown?
    SetWindowPos(child, NULL, 0, 0, 1000, 700, SWP_NOZORDER | SWP_NOACTIVATE | SWP_HIDEWINDOW);
    g_caps_built = 0;
    int hidden_ok = pump_until(pred_caps_nonzero, &g_caps_title_a, 12000);
    printf("DRM_CAPS round=%d hidden_from_start first_page=%d surface_built=%d ms=%lu child_visible=%d\n", round, hidden_ok,
           g_caps_built, (unsigned long)(GetTickCount() - t_attach), IsWindowVisible(child));
    fflush(stdout);
    if (!hidden_ok) {
      // Shown just long enough for the surface to be built, then hidden before the page can be there.
      DWORD t_show = GetTickCount();
      ShowWindow(child, SW_SHOWNA);
      int built = pump_until(pred_caps_nonzero, &g_caps_built, 15000);
      DWORD t_hide = GetTickCount();
      int early = g_caps_title_a;
      ShowWindow(child, SW_HIDE);
      int page = pump_until(pred_caps_nonzero, &g_caps_title_a, 25000);
      printf("DRM_CAPS round=%d hidden_after_build built=%d shown_for_ms=%lu page_before_hide=%d first_page_while_hidden=%d "
             "ms_hidden=%lu child_visible=%d\n", round, built, (unsigned long)(t_hide - t_show), early, page,
             (unsigned long)(GetTickCount() - t_hide), IsWindowVisible(child));
      fflush(stdout);
    }
    int had_page_at_show = g_caps_title_a;
    DWORD t_shown = GetTickCount();
    ShowWindow(child, SW_SHOWNA);
    if (had_page_at_show) {
      POINT pts[4] = { { 100, 300 }, { 900, 300 }, { 100, 520 }, { 900, 520 } };
      caps_sample(child, round, "first_show(want ccddee ccddee eeddcc eeddcc)", t_shown, pts);
      caps_push(fn_push, sid, "{\"cmd\":\"script\",\"js\":\"zanSize()\"}");
      pump_ms(600);
    }
    if (show_only) goto caps_close;
    if (!g_caps_title_a) {
      int shown_ok = pump_until(pred_caps_nonzero, &g_caps_title_a, 30000);
      printf("DRM_CAPS round=%d first_page_after_show=%d ms=%lu\n", round, shown_ok, (unsigned long)(GetTickCount() - t_attach));
      fflush(stdout);
    }
    pump_ms(500);
    int n = drm_procs(procs, 64);
    drm_print_procs("caps-after-load", procs, n);
    CapsCtx c = { fn_push, sid, host, child, NULL };
    if (round == 0) {
      // 2. Focus: asked of the view, then lost by each way of leaving.
      STARTUPINFOW si;
      PROCESS_INFORMATION pi;
      ZeroMemory(&si, sizeof(si));
      si.cb = sizeof(si);
      si.dwFlags = STARTF_USESHOWWINDOW;
      si.wShowWindow = SW_SHOWNOACTIVATE;
      wchar_t cmd[] = L"notepad.exe";
      DWORD found[2] = { 0, 0 };
      if (CreateProcessW(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        WaitForInputIdle(pi.hProcess, 5000);
        found[0] = pi.dwProcessId;
        for (int i = 0; i < 20 && !found[1]; i++) { pump_ms(150); EnumWindows(caps_find_pid_window, (LPARAM)found); }
        c.other = g_caps_other = (HWND)(uintptr_t)found[1];
      }
      printf("DRM_CAPS other_app notepad pid=%lu window=%p\n", (unsigned long)found[0], (void*)c.other);
      fflush(stdout);
      const char* ways[] = { "host_focus", "other_app", "taskbar", "system_dialog", "minimize" };
      for (int i = 0; i < 5; i++) caps_leave(&c, ways[i]);
      // 3. Keys with the page holding them (before Alt+Tab, whose switcher can stay in front on a runner).
      int key_front = caps_refocus(&c);
      printf("DRM_CAPS keys begin host_front=%d page_focused=%d\n", GetForegroundWindow() == host, g_caps_focused);
      fflush(stdout);
      (void)key_front;
      caps_try_key(&c, "plain_x", 'X', 0);
      caps_try_key(&c, "ctrl_w", 'W', 1);
      caps_try_key(&c, "ctrl_l", 'L', 1);
      caps_try_key(&c, "ctrl_shift_t", 'T', 1 | 4);
      caps_try_key(&c, "ctrl_tab", VK_TAB, 1);
      caps_try_key(&c, "f5", VK_F5, 0);
      caps_try_key(&c, "f12", VK_F12, 0);
      caps_try_key(&c, "ctrl_alt_e", 'E', 1 | 2);
      caps_try_key(&c, "alt_left", VK_LEFT, 2);
      caps_try_key(&c, "escape", VK_ESCAPE, 0);
      caps_try_key(&c, "tab", VK_TAB, 0);
      caps_try_key(&c, "shift_tab", VK_TAB, 4);
      caps_try_key(&c, "enter", VK_RETURN, 0);
      caps_try_key(&c, "backspace", VK_BACK, 0);
      caps_try_key(&c, "home", VK_HOME, 0);
      caps_try_key(&c, "page_down", VK_NEXT, 0);
      caps_try_key(&c, "arrow_down", VK_DOWN, 0);
      caps_try_key(&c, "shift_f5", VK_F5, 4);
      caps_try_key(&c, "ctrl_page_down", VK_NEXT, 1);
      caps_try_key(&c, "ctrl_shift_tab", VK_TAB, 1 | 4);
      caps_try_key(&c, "f11", VK_F11, 0);
      caps_try_key(&c, "f6", VK_F6, 0);
      caps_altgr();
      printf("DRM_CAPS keys end host_front=%d page_focused=%d\n", GetForegroundWindow() == host, g_caps_focused);
      fflush(stdout);
      caps_leave(&c, "alt_tab");
      if (found[0]) { TerminateProcess(pi.hProcess, 0); CloseHandle(pi.hProcess); CloseHandle(pi.hThread); }
      // 4. Sound: started by the page's own script (the test lets it start without a press), then muted, then stopped.
      caps_push(fn_push, sid, "{\"cmd\":\"script\",\"js\":\"zanAudio(1)\"}");
      int audio_on = pump_until(pred_caps_nonzero, &g_caps_audio_true, 6000);
      printf("DRM_CAPS audio started_by_script told_playing=%d page_said=%d\n", audio_on, g_caps_said_audio);
      if (!audio_on) {
        caps_refocus(&c);
        caps_click_in(child, 500, 520);
        audio_on = pump_until(pred_caps_nonzero, &g_caps_audio_true, 6000);
        printf("DRM_CAPS audio started_by_press told_playing=%d page_said=%d\n", audio_on, g_caps_said_audio);
      }
      fflush(stdout);
      int f0 = g_caps_audio_false;
      caps_push(fn_push, sid, "{\"cmd\":\"mute\"}");
      pump_ms(1500);
      printf("DRM_CAPS audio muted told_not_playing=%d\n", g_caps_audio_false - f0);
      ShowWindow(child, SW_HIDE);
      pump_ms(2500);
      printf("DRM_CAPS audio hidden_2500ms told_not_playing=%d\n", g_caps_audio_false - f0);
      ShowWindow(child, SW_SHOWNA);
      caps_push(fn_push, sid, "{\"cmd\":\"unmute\"}");
      pump_ms(500);
      caps_push(fn_push, sid, "{\"cmd\":\"script\",\"js\":\"zanAudio(0)\"}");
      int* more[2] = { &g_caps_audio_false, &f0 };
      int audio_off = pump_until(pred_caps_more, more, 6000);
      printf("DRM_CAPS audio stopped told_not_playing=%d\n", audio_off);
      fflush(stdout);
      // 5. A new window asked for by a press, and the page's own fullscreen.
      caps_refocus(&c);
      caps_click_in(child, 500, 300);
      int tab = pump_until(pred_caps_nonzero, &g_caps_open_tab, 4000);
      printf("DRM_CAPS open_tab by_press=%d\n", tab);
      caps_refocus(&c);
      caps_key('F', 0);
      int full = pump_until(pred_caps_nonzero, &g_caps_full_true, 4000);
      RECT wr;
      GetWindowRect(child, &wr);
      printf("DRM_CAPS fullscreen told_entered=%d child=%ldx%ld\n", full, wr.right - wr.left, wr.bottom - wr.top);
      caps_key(VK_ESCAPE, 0);
      int unfull = pump_until(pred_caps_nonzero, &g_caps_full_false, 4000);
      printf("DRM_CAPS fullscreen told_left=%d\n", unfull);
      fflush(stdout);
      // 6. History and the committed address: a page that takes 3 s to answer, then b, back and forward.
      g_caps_loading_on_a = 0;
      caps_push(fn_push, sid, "{\"cmd\":\"load\",\"url\":\"http://127.0.0.1:18459/slow.html\"}");
      int slow = pump_until(pred_caps_nonzero, &g_caps_title_slow, 15000);
      printf("DRM_CAPS committed_url slow_page_came=%d states_still_on_a_while_loading=%d last=%s\n", slow,
             g_caps_loading_on_a, g_drm_last);
      caps_push(fn_push, sid, "{\"cmd\":\"load\",\"url\":\"http://127.0.0.1:18459/b.html\"}");
      int b = pump_until(pred_caps_nonzero, &g_caps_title_b, 15000);
      pump_ms(400);
      printf("DRM_CAPS history at_b=%d can_back=%d can_forward=%d\n", b, g_caps_can_back, g_caps_can_forward);
      g_caps_title_slow = 0;
      caps_push(fn_push, sid, "{\"cmd\":\"back\"}");
      int back = pump_until(pred_caps_nonzero, &g_caps_title_slow, 15000);
      pump_ms(400);
      printf("DRM_CAPS history went_back=%d can_back=%d can_forward=%d last=%s\n", back, g_caps_can_back,
             g_caps_can_forward, g_drm_last);
      g_caps_title_b = 0;
      caps_push(fn_push, sid, "{\"cmd\":\"forward\"}");
      int fwd = pump_until(pred_caps_nonzero, &g_caps_title_b, 15000);
      pump_ms(400);
      printf("DRM_CAPS history went_forward=%d can_back=%d can_forward=%d\n", fwd, g_caps_can_back, g_caps_can_forward);
      fflush(stdout);
      // 7. Cookies: one of no SameSite written, then those of the page's address read.
      caps_push(fn_push, sid, "{\"cmd\":\"cookies\"}");
      int ck = pump_until(pred_caps_nonzero, &g_caps_cookies_url, 15000);
      printf("DRM_CAPS cookies_for_url answered=%d\n", ck);
      fflush(stdout);
      // 7b. Cookies written, read both ways, deleted by what was read and read again: a store not kept, then one kept.
      for (int kept = 0; kept < 2; kept++) {
        g_caps_ckx_done = 0;
        caps_push(fn_push, sid, kept ? "{\"cmd\":\"cookie_cases\",\"kept\":true}" : "{\"cmd\":\"cookie_cases\",\"kept\":false}");
        int cx = pump_until(pred_caps_nonzero, &g_caps_ckx_done, 30000);
        printf("DRM_CAPS cookie_cases kept=%d finished=%d\n", kept, cx);
        fflush(stdout);
      }
      // 8. The page's own process ended.
      n = drm_procs(procs, 64);
      int ended = 0;
      for (int i = 0; i < n; i++) if (procs[i].kind == 2) ended += drm_end(procs[i].pid);
      int kind = pump_until(pred_caps_nonzero, &g_caps_kind_renderer, 15000);
      printf("DRM_CAPS crash ended_renderers=%d told_renderer_exited=%d last=%s\n", ended, kind, g_drm_last);
      fflush(stdout);
    } else {
      // 9a. Resized while hidden, then shown: the first look is the new size, never the old one or a blank.
      ShowWindow(child, SW_HIDE);
      pump_ms(600);
      SetWindowPos(child, NULL, 0, 0, 800, 500, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOMOVE);
      pump_ms(600);
      DWORD t_again = GetTickCount();
      ShowWindow(child, SW_SHOWNA);
      POINT small_pts[4] = { { 100, 300 }, { 700, 300 }, { 100, 470 }, { 700, 470 } };
      caps_sample(child, round, "shown_after_hidden_resize_800x500(want ccddee ccddee eeddcc eeddcc)", t_again, small_pts);
      caps_push(fn_push, sid, "{\"cmd\":\"script\",\"js\":\"zanSize()\"}");
      pump_ms(600);
      n = drm_procs(procs, 64);
      // 9. The whole browser process ended.
      int ended = 0;
      for (int i = 0; i < n; i++) if (procs[i].kind == 1) ended += drm_end(procs[i].pid);
      int kind = pump_until(pred_caps_nonzero, &g_caps_kind_browser, 15000);
      printf("DRM_CAPS crash ended_browsers=%d told_browser_exited=%d last=%s\n", ended, kind, g_drm_last);
      fflush(stdout);
    }
  caps_close:
    caps_push(fn_push, sid, "{\"cmd\":\"close\"}");
    pump_until(pred_drm_closed, NULL, 5000);
    ShowWindow(child, SW_HIDE);
    SetParent(child, HWND_MESSAGE);
    fn_detach(sid);
    if (show_only) {
      // As the product closes a private container: nothing written to or read from its cookies through the
      // framework, the partition not dropped. How many of the web view's processes are there, and for how long?
      int waits[4] = { 150, 850, 1000, 2000 };
      for (int i = 0; i < 4; i++) {
        pump_ms(waits[i]);
        printf("DRM_CAPS round=%d closed_without_cookies_or_drop ms_after_detach=%d webview_processes=%d\n", round,
               i == 0 ? 150 : i == 1 ? 1000 : i == 2 ? 2000 : 4000, drm_procs(procs, 64));
      }
      fflush(stdout);
    } else {
      pump_ms(4000);
    }
    int n2 = drm_procs(procs, 64);
    drm_print_procs("caps-after-detach", procs, n2);
    printf("DRM_CAPS round=%d closed=%d webview_processes_left=%d\n", round, g_drm_closed, n2);
    fflush(stdout);
  }
  DestroyWindow(host);
  printf("DRM_CAPS done\n");
  fflush(stdout);
  return 1;
}

int main(int argc, char** argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: %s <path-to-zan_invar_shell.dll> [--expect-clear-fail|--sidebar-corners [shots dir]]\n", argv[0]);
    return 2;
  }
  int expect_clear_fail = (argc >= 3 && strcmp(argv[2], "--expect-clear-fail") == 0);
  int sidebar_corners = (argc >= 3 && strcmp(argv[2], "--sidebar-corners") == 0);
  int drm_kept = (argc >= 3 && strcmp(argv[2], "--drm-probe-kept") == 0);
  int drm_caps = (argc >= 3 && strcmp(argv[2], "--drm-caps") == 0);
  int drm_probe = drm_caps || drm_kept || (argc >= 3 && strcmp(argv[2], "--drm-probe") == 0);
  if (sidebar_corners) {
    SetProcessDPIAware();
    if (argc >= 4 && (CreateDirectoryA(argv[3], NULL) || GetLastError() == ERROR_ALREADY_EXISTS)) {
      g_shots_dir = argv[3];
    }
  } else if (!expect_clear_fail && !drm_probe) {
    BOOL anim_was_on = TRUE;
    if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &anim_was_on, 0) && !anim_was_on) {
      if (SystemParametersInfoW(SPI_SETCLIENTAREAANIMATION, 0, (PVOID)(uintptr_t)TRUE, 0)) {
        g_anim_forced = 1;
        atexit(restore_client_area_animation);
      }
    }
  }

  CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);

  fprintf(stderr, "[smoke] loading %s\n", argv[1]);
  fflush(stderr);
  HMODULE dll = LoadLibraryA(argv[1]);
  if (!dll) {
    fprintf(stderr, "FAIL: LoadLibraryA(%s) err=%lu\n", argv[1],
            (unsigned long)GetLastError());
    return 1;
  }

  zan_invar_init_fn fn_init = (zan_invar_init_fn)GetProcAddress(dll, "zan_invar_init");
  zan_invar_attach_fn fn_attach = (zan_invar_attach_fn)GetProcAddress(dll, "zan_invar_attach");
  zan_invar_attach_ex_fn fn_attach_ex = (zan_invar_attach_ex_fn)GetProcAddress(dll, "zan_invar_attach_ex");
  zan_invar_native_view_fn fn_view = (zan_invar_native_view_fn)GetProcAddress(dll, "zan_invar_native_view");
  zan_invar_push_snapshot_fn fn_push = (zan_invar_push_snapshot_fn)GetProcAddress(dll, "zan_invar_push_snapshot");
  zan_invar_invoke_reply_fn fn_reply = (zan_invar_invoke_reply_fn)GetProcAddress(dll, "zan_invar_invoke_reply");
  zan_invar_set_insets_fn fn_insets = (zan_invar_set_insets_fn)GetProcAddress(dll, "zan_invar_set_insets");
  zan_invar_detach_fn fn_detach = (zan_invar_detach_fn)GetProcAddress(dll, "zan_invar_detach");
  zan_invar_tick_fn fn_tick = (zan_invar_tick_fn)GetProcAddress(dll, "zan_invar_tick");
  zan_invar_capabilities_fn fn_caps = (zan_invar_capabilities_fn)GetProcAddress(dll, "zan_invar_capabilities");
  zan_invar_present_now_fn fn_present_now = (zan_invar_present_now_fn)GetProcAddress(dll, "zan_invar_present_now");
  zan_invar_clear_visual_fn fn_clear_visual = (zan_invar_clear_visual_fn)GetProcAddress(dll, "zan_invar_clear_visual");
  zan_invar_present_now_ex_fn fn_present_now_ex = (zan_invar_present_now_ex_fn)GetProcAddress(dll, "zan_invar_present_now_ex");
  zan_invar_set_root_cloaked_fn fn_set_root_cloaked = (zan_invar_set_root_cloaked_fn)GetProcAddress(dll, "zan_invar_set_root_cloaked");
  if (!fn_init || !fn_attach || !fn_view || !fn_push || !fn_reply || !fn_insets ||
      !fn_detach || !fn_tick) {
    fprintf(stderr, "FAIL: missing exported zan_invar_* symbol in DLL\n");
    return 1;
  }

  int32_t init_rc = fn_init(ZAN_INVAR_ABI_VERSION);
  if (init_rc <= 0) {
    fprintf(stderr, "FAIL: zan_invar_init returned %d\n", init_rc);
    return 1;
  }

  ZanInvarHostVtable vt = {0};
  vt.struct_size = sizeof(vt);
  vt.invoke_json = on_invoke_json;
  vt.set_drag_rects = on_set_drag_rects;
  vt.on_unhandled_key = on_unhandled_key;

  if (expect_clear_fail) {
    // With INVAR_NO_DCOMP=1 and NO INVAR_ALLOW_OPAQUE_CLEAR, clear_bg=1 MUST fail (-1)
    // rather than silently degrading to an opaque HWND swap chain!
    int32_t sid_fail = fn_attach("overlay", 7, 1, &vt, (void*)9);
    // The transparent sidebar falls back to an opaque chain of its own instead.
    zan_invar_attach_composited_fn fn_composited =
        (zan_invar_attach_composited_fn)GetProcAddress(dll, "zan_invar_attach_composited");
    int32_t sid_card = fn_composited ? fn_composited("sidebar", 7, &vt, NULL, on_card_composed) : -1;
    if (sid_card > 0) fn_detach(sid_card);
    printf("{\"ok\":%s,\"clearBgRejectedWithoutDComp\":%s,\"sid\":%d,\"compositedSidebarFallsBack\":%s}\n",
           sid_fail <= 0 && sid_card > 0 ? "true" : "false",
           sid_fail <= 0 ? "true" : "false",
           sid_fail, sid_card > 0 ? "true" : "false");
    CoUninitialize();
    return sid_fail <= 0 && sid_card > 0 ? 0 : 1;
  }

  WNDCLASSEXW wc = {0};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = host_wndproc;
  wc.hInstance = GetModuleHandleW(NULL);
  wc.lpszClassName = L"ZanWinEmbedSmokeHost";
  if (drm_caps) wc.hbrBackground = CreateSolidBrush(RGB(255, 0, 255));
  RegisterClassExW(&wc);

  if (drm_probe) {
    int ok = drm_caps ? run_drm_caps(&vt, fn_attach, fn_view, fn_push, fn_detach, wc.lpszClassName)
                      : run_drm_probe(&vt, fn_attach, fn_view, fn_push, fn_detach, wc.lpszClassName, drm_kept);
    printf("DRM_PROBE leaving main ok=%d\n", ok);
    fflush(stdout);
    CoUninitialize();
    printf("DRM_PROBE after CoUninitialize\n");
    fflush(stdout);
    return 0;
  }
  if (sidebar_corners) {
    int ok = run_sidebar_corners(dll, &vt, fn_attach, fn_view, fn_push, fn_detach, fn_tick,
                                 wc.lpszClassName);
    CoUninitialize();
    return ok ? 0 : 1;
  }

  HWND host_side = CreateWindowExW(
      0, wc.lpszClassName, L"ZanSidebarHost", WS_OVERLAPPEDWINDOW,
      CW_USEDEFAULT, CW_USEDEFAULT, 320, 760, NULL, NULL, wc.hInstance, NULL);
  HWND host_ov = CreateWindowExW(
      0, wc.lpszClassName, L"ZanOverlayHost", WS_OVERLAPPEDWINDOW,
      CW_USEDEFAULT, CW_USEDEFAULT, 960, 640, NULL, NULL, wc.hInstance, NULL);
  if (!host_side || !host_ov) {
    fprintf(stderr, "FAIL: CreateWindowExW failed\n");
    return 1;
  }
  ShowWindow(host_side, SW_SHOWNOACTIVATE);
  ShowWindow(host_ov, SW_SHOWNOACTIVATE);

  int32_t sid_side = fn_attach("sidebar", 7, 0, &vt, (void*)1);
  int32_t sid_ov = fn_attach("overlay", 7, 1, &vt, (void*)2);
  if (sid_side <= 0 || sid_ov <= 0 || sid_side == sid_ov) {
    fprintf(stderr, "FAIL: attach returned invalid ids side=%d ov=%d\n", sid_side, sid_ov);
    return 1;
  }

  HWND child_side = (HWND)fn_view(sid_side);
  HWND child_ov = (HWND)fn_view(sid_ov);
  if (!child_side || !child_ov || child_side == child_ov ||
      !IsWindow(child_side) || !IsWindow(child_ov)) {
    fprintf(stderr, "FAIL: invalid native child HWNDs side=%p ov=%p\n",
            (void*)child_side, (void*)child_ov);
    return 1;
  }

  // Exact Chromium zan_invar_view_win.cc attach + parent verification + bounds sync.
  SetParent(child_side, host_side);
  SetParent(child_ov, host_ov);
  if (GetParent(child_side) != host_side || GetParent(child_ov) != host_ov) {
    fprintf(stderr, "FAIL: SetParent verification failed\n");
    return 1;
  }
  SetWindowPos(child_side, NULL, 0, 0, 240, 720, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
  SetWindowPos(child_ov, NULL, 0, 0, 960, 640, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);

  fn_insets(sid_side, 38, 76);
  const char* side_snap =
      "{\"windowId\":\"w1\",\"activeProfileId\":\"Default\",\"activeTabId\":1,"
      "\"activeUrl\":\"https://example.com\",\"topInset\":38,\"leadingInset\":76,"
      "\"tabs\":[{\"id\":1,\"title\":\"Example\",\"url\":\"https://example.com\"}]}";
  fn_push(sid_side, side_snap, (uint32_t)strlen(side_snap));
  pump_until(pred_drag_ready, NULL, 2000);

  float drag_w240 = g_last_drag_w;
  SetWindowPos(child_side, NULL, 0, 0, 320, 720, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
  if (drag_w240 > 0.0f) {
    pump_until(pred_drag_grew, &drag_w240, 2000);
  }
  float drag_w320 = g_last_drag_w;

  // Initialize UIA upfront and wake WM_GETOBJECT on both child HWNDs so each
  // overlay step can deterministically wait for its target UIA tree + focused
  // edit before injecting keyboard input (zero fixed-delay timing guesses).
  IUIAutomation* uia = NULL;
  if (SUCCEEDED(CoCreateInstance(&CLSID_CUIAutomation, NULL, CLSCTX_INPROC_SERVER,
                                 &IID_IUIAutomation, (void**)&uia)) && uia) {
    IUIAutomationElement* wake_s = NULL;
    IUIAutomationElement* wake_o = NULL;
    if (SUCCEEDED(uia->lpVtbl->ElementFromHandle(uia, child_side, &wake_s)) && wake_s)
      wake_s->lpVtbl->Release(wake_s);
    if (SUCCEEDED(uia->lpVtbl->ElementFromHandle(uia, child_ov, &wake_o)) && wake_o)
      wake_o->lpVtbl->Release(wake_o);
  }

  // 1. Tab search (`scope=tabs`) Enter activates tab with ZERO navigate calls!
  const char* ov_tabs =
      "{\"windowId\":\"w1\",\"activeProfileId\":\"Default\",\"activeTabId\":1,"
      "\"activeUrl\":\"https://example.com\",\"topToolbarVisible\":false,\"sidebarWidth\":240,"
      "\"overlay\":{\"open\":true,\"seq\":1,\"intent\":\"command\",\"scope\":\"tabs\",\"initialQuery\":\"\"},"
      "\"tabs\":[{\"id\":1,\"title\":\"Example\",\"url\":\"https://example.com\"}]}";
  fn_push(sid_ov, ov_tabs, (uint32_t)strlen(ov_tabs));
  UiaReadyCtx tabs_ready = {uia, child_ov, L"Switch to Example", 1};
  int tabs_ready_ok = pump_until(pred_uia_ready, &tabs_ready, 2500);
  if (tabs_ready_ok) {
    SendMessageW(child_ov, WM_KEYDOWN, VK_RETURN, 1);
    SendMessageW(child_ov, WM_KEYUP, VK_RETURN, 1);
    (void)pump_until(pred_tabs_activated, NULL, 2500);
  }

  // 2. Cmd+L (`intent=navigate` with prefilled URL): typing Chinese Unicode "你好Win" replaces old URL!
  int close_before_nav = g_close_count;
  const char* ov_snap =
      "{\"windowId\":\"w1\",\"activeProfileId\":\"Default\",\"activeTabId\":1,"
      "\"activeUrl\":\"https://old.example/path\",\"topToolbarVisible\":false,\"sidebarWidth\":240,"
      "\"overlay\":{\"open\":true,\"seq\":2,\"intent\":\"navigate\",\"scope\":\"all\",\"initialQuery\":\"https://old.example/path\"},"
      "\"tabs\":[{\"id\":1,\"title\":\"Example\",\"url\":\"https://old.example/path\"}]}";
  fn_push(sid_ov, ov_snap, (uint32_t)strlen(ov_snap));
  UiaReadyCtx nav_ready = {uia, child_ov, L"Omnibox Suggestions", 1};
  int nav_ready_ok = pump_until(pred_uia_ready, &nav_ready, 2500);
  if (nav_ready_ok) {
    const wchar_t kQuery[] = {0x4F60, 0x597D, L'W', L'i', L'n'};
    for (size_t i = 0; i < sizeof(kQuery) / sizeof(kQuery[0]); ++i) {
      SendMessageW(child_ov, WM_CHAR, (WPARAM)kQuery[i], 1);
    }
    SendMessageW(child_ov, WM_KEYDOWN, VK_RETURN, 1);
    SendMessageW(child_ov, WM_KEYUP, VK_RETURN, 1);
    (void)pump_until(pred_nav_submitted, &close_before_nav, 2500);
  }

  // 3. Real Windows UI Automation on BOTH embedded child HWNDs (sidebar + Settings overlay)!
  const char* ov_settings =
      "{\"windowId\":\"w1\",\"activeProfileId\":\"Default\",\"activeTabId\":1,"
      "\"activeUrl\":\"https://example.com\",\"topToolbarVisible\":false,\"sidebarWidth\":240,"
      "\"overlay\":{\"open\":true,\"seq\":3,\"intent\":\"settings\",\"scope\":\"all\",\"initialQuery\":\"\"},"
      "\"tabs\":[{\"id\":1,\"title\":\"Example\",\"url\":\"https://example.com\"}]}";
  fn_push(sid_ov, ov_settings, (uint32_t)strlen(ov_settings));

  int uia_side_ok = 0;
  int uia_ov_invoke_ok = 0;
  if (uia) {
    UiaReadyCtx side_ready = {uia, child_side, L"Reload", 0};
    UiaReadyCtx settings_ready = {uia, child_ov, L"Top Address Toolbar: Hidden", 0};
    pump_until(pred_uia_ready, &side_ready, 2500);
    pump_until(pred_uia_ready, &settings_ready, 2500);

    IUIAutomationElement* side_btn = uia_find_by_name(uia, child_side, L"Reload");
    if (side_btn) {
      uia_side_ok = 1;
      side_btn->lpVtbl->Release(side_btn);
    }

    IUIAutomationElement* tb_btn = uia_find_by_name(uia, child_ov, L"Top Address Toolbar: Hidden");
    if (tb_btn) {
      int before = g_toolbar_toggle_count;
      IUIAutomationTogglePattern* tog = NULL;
      if (SUCCEEDED(tb_btn->lpVtbl->GetCurrentPatternAs(tb_btn, UIA_TogglePatternId,
                                                        &IID_IUIAutomationTogglePattern,
                                                        (void**)&tog)) && tog) {
        if (SUCCEEDED(tog->lpVtbl->Toggle(tog))) {
          pump_until(pred_toolbar_toggled, &before, 2500);
          if (g_toolbar_toggle_count == before + 1) {
            uia_ov_invoke_ok = 1;
          }
        }
        tog->lpVtbl->Release(tog);
      } else {
        IUIAutomationInvokePattern* inv = NULL;
        if (SUCCEEDED(tb_btn->lpVtbl->GetCurrentPatternAs(tb_btn, UIA_InvokePatternId,
                                                          &IID_IUIAutomationInvokePattern,
                                                          (void**)&inv)) && inv) {
          if (SUCCEEDED(inv->lpVtbl->Invoke(inv))) {
            pump_until(pred_toolbar_toggled, &before, 2500);
            if (g_toolbar_toggle_count == before + 1) {
              uia_ov_invoke_ok = 1;
            }
          }
          inv->lpVtbl->Release(inv);
        }
      }
      tb_btn->lpVtbl->Release(tb_btn);
    }
  }

  int reopen_cloak_ok = check_overlay_reopen_cloak(
      host_ov, child_ov, sid_ov, fn_push, fn_tick, fn_caps, fn_present_now,
      fn_clear_visual, fn_present_now_ex, fn_set_root_cloaked, uia);
  if (!reopen_cloak_ok) {
    if (uia) {
      uia->lpVtbl->Release(uia);
    }
    fprintf(stderr, "FAIL: overlay warm-reopen DWMWA_CLOAK + synchronous tick check failed\n");
    return 1;
  }

  if (!check_page_menu(host_side, &vt, fn_attach, fn_view, fn_push, fn_detach)) {
    if (uia) {
      uia->lpVtbl->Release(uia);
    }
    fprintf(stderr, "FAIL: page menu focus/capture or command (measured=%d, activations=%d, target=%d)\n",
            g_menu_measured, g_menu_activations, g_menu_target);
    return 1;
  }

  if (!check_page_menu_warm_reopen(host_side, &vt, fn_attach, fn_view, fn_push,
                                   fn_detach, fn_clear_visual, fn_present_now_ex)) {
    if (uia) {
      uia->lpVtbl->Release(uia);
    }
    fprintf(stderr, "FAIL: page menu warm reopen (measures=%d, emptyMeasures=%d, lastH=%.1f, lastEpoch=%d)\n",
            g_menu_measure_count, g_menu_empty_measure_count, g_menu_last_h, g_menu_last_epoch);
    return 1;
  }

  int flyout_present_now_ok = check_sidebar_flyout_present_now(
      child_side, sid_side, fn_push, fn_present_now, uia);
  if (!flyout_present_now_ok) {
    if (uia) {
      uia->lpVtbl->Release(uia);
    }
    fprintf(stderr, "FAIL: sidebar hover-flyout hidden -> present_now -> show check failed\n");
    return 1;
  }

  // Park sidebar on HWND_MESSAGE before detach (exact zan_invar_view_win.cc order).
  ShowWindow(child_side, SW_HIDE);
  SetParent(child_side, HWND_MESSAGE);
  fn_detach(sid_side);
  pump_ms(80);
  if (!IsWindow(child_ov)) {
    if (uia) {
      uia->lpVtbl->Release(uia);
    }
    fprintf(stderr, "FAIL: detaching sidebar destroyed overlay child HWND\n");
    return 1;
  }

  ShowWindow(child_ov, SW_HIDE);
  SetParent(child_ov, HWND_MESSAGE);
  fn_detach(sid_ov);
  pump_ms(80);
  DestroyWindow(host_side);
  DestroyWindow(host_ov);

  int spinner_recovery_ok = check_spinner_recovery_after_hidden_detach(
      wc.lpszClassName, &vt, fn_attach, fn_view, fn_push, fn_detach, uia);
  int peek_rail_click_through_ok = check_peek_rail_click_through(
      wc.lpszClassName, &vt, fn_attach_ex, fn_view, fn_push, fn_detach, fn_tick);
  if (uia) {
    uia->lpVtbl->Release(uia);
  }
  CoUninitialize();

  const char kExpectedExact[] = "{\"url\":\"\xE4\xBD\xA0\xE5\xA5\xBDWin\"}";
  int ok = (drag_w240 > 0.0f) &&
           (drag_w320 > drag_w240) &&
           tabs_ready_ok &&
           nav_ready_ok &&
           (g_activate_count == 1) &&
           (g_nav_count == 1) &&
           (g_close_count >= 2) &&
           (strcmp(g_last_nav, kExpectedExact) == 0) &&
           uia_side_ok &&
           uia_ov_invoke_ok &&
           reopen_cloak_ok &&
           flyout_present_now_ok &&
           spinner_recovery_ok &&
           peek_rail_click_through_ok;

  printf("{\"ok\":%s,\"dragW240\":%.1f,\"dragW320\":%.1f,\"tabsReadyOk\":%s,\"navReadyOk\":%s,\"activateCount\":%d,\"navCount\":%d,\"closeCount\":%d,\"lastNav\":%s,\"pureMsgLoop\":true,\"uiaSideOk\":%s,\"uiaOverlayInvokeOk\":%s,\"reopenCloakOk\":%s,\"flyoutPresentNowOk\":%s,\"spinnerRecoveryOk\":%s,\"peekRailClickThroughOk\":%s}\n",
         ok ? "true" : "false", drag_w240, drag_w320,
         tabs_ready_ok ? "true" : "false", nav_ready_ok ? "true" : "false",
         g_activate_count, g_nav_count, g_close_count,
         g_last_nav[0] ? g_last_nav : "null",
         uia_side_ok ? "true" : "false",
         uia_ov_invoke_ok ? "true" : "false",
         reopen_cloak_ok ? "true" : "false",
         flyout_present_now_ok ? "true" : "false",
         spinner_recovery_ok ? "true" : "false",
         peek_rail_click_through_ok ? "true" : "false");
  return ok ? 0 : 1;
}
