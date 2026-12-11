// Real Win32 host smoke test for Zan's Pion+Invar native GPU cdylib
// (`zan_invar_shell.dll`). Mirrors Chromium's `zan_invar_view_win.cc`
// `LoadLibraryA` + `SetParent` + `SetWindowPos` path AND tests:
// 1. Strict transparent enforcement (`--expect-clear-fail` with MBUI_NO_DCOMP=1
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

#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <oleauto.h>
#include <uiautomation.h>

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "zan_invar_abi.h"

static int g_nav_count = 0;
static int g_close_count = 0;
static int g_activate_count = 0;
static int g_toolbar_toggle_count = 0;
static char g_last_nav[512];
static float g_last_drag_w = 0.0f;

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
  if (method_len == 8 && memcmp(method, "navigate", 8) == 0) {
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

static void on_unhandled_key(void* host_ctx, uint32_t key_code, uint32_t mods) {
  (void)host_ctx;
  (void)key_code;
  (void)mods;
}

static void pump_ms(DWORD ms) {
  // Pure Win32 message loop — NO manual host tick polling (proves WM_APP /
  // WM_TIMER drive embedded frames autonomously!).
  DWORD end = GetTickCount() + ms;
  for (;;) {
    MSG msg;
    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
    if ((int32_t)(GetTickCount() - end) >= 0) {
      break;
    }
    Sleep(8);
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

static HRGN create_half_opaque_rgn(int px_w, int y0, int y1, int radius, int is_top) {
  const int h = y1 - y0;
  if (h <= 0 || px_w <= 0) return NULL;
  if (radius <= 0) return CreateRectRgn(0, y0, px_w, y1);
  const int diam = radius * 2;
  const int pad = radius;
  HRGN rounded = CreateRoundRectRgn(
      0, is_top ? y0 : y0 - pad, px_w + 1, is_top ? y1 + pad + 1 : y1 + 1,
      diam, diam);
  if (!rounded) return NULL;
  HRGN clip = CreateRectRgn(0, y0, px_w, y1);
  if (!clip) { DeleteObject(rounded); return NULL; }
  if (CombineRgn(rounded, rounded, clip, RGN_AND) == ERROR) {
    DeleteObject(rounded);
    DeleteObject(clip);
    return NULL;
  }
  DeleteObject(clip);
  return rounded;
}

static HRGN create_half_coverage_rgn(int width, int y0, int y1, int radius, int top) {
  HRGN region = CreateRectRgn(0, top ? y0 + radius : y0, width,
                              top ? y1 : y1 - radius);
  if (!region) return NULL;
  for (int row = 0; row < radius; ++row) {
    const double dy = (double)(radius - row - 1);
    const int inset = (int)floor(
        (double)radius - sqrt((double)radius * (double)radius - dy * dy));
    const int y = top ? y0 + row : y1 - row - 1;
    HRGN span = CreateRectRgn(inset, y, width - inset, y + 1);
    int ok = span && CombineRgn(region, region, span, RGN_OR) != ERROR;
    if (span) DeleteObject(span);
    if (!ok) { DeleteObject(region); return NULL; }
  }
  return region;
}

static void apply_flyout_rgn(HWND child, int w, int h, int tr, int br, int composited) {
  if (tr <= 0 && br <= 0) {
    SetWindowRgn(child, NULL, TRUE);
    return;
  }
  int mid_y = h / 2;
  HRGN top_half = composited ? create_half_coverage_rgn(w, 0, mid_y, tr, 1)
                             : create_half_opaque_rgn(w, 0, mid_y, tr, 1);
  HRGN bot_half = composited ? create_half_coverage_rgn(w, mid_y, h, br, 0)
                             : create_half_opaque_rgn(w, mid_y, h, br, 0);
  if (!top_half || !bot_half) {
    if (top_half) DeleteObject(top_half);
    if (bot_half) DeleteObject(bot_half);
    return;
  }
  if (CombineRgn(top_half, top_half, bot_half, RGN_OR) == ERROR) {
    DeleteObject(top_half);
    DeleteObject(bot_half);
    return;
  }
  DeleteObject(bot_half);
  if (!SetWindowRgn(child, top_half, TRUE)) {
    DeleteObject(top_half);
  }
}

static void save_screen_bmp(const char* path, int sx, int sy, int w, int h) {
  HDC scr = GetDC(NULL);
  HDC mem = CreateCompatibleDC(scr);
  BITMAPINFO bmi = {0};
  bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bmi.bmiHeader.biWidth = w;
  bmi.bmiHeader.biHeight = -h;
  bmi.bmiHeader.biPlanes = 1;
  bmi.bmiHeader.biBitCount = 24;
  bmi.bmiHeader.biCompression = BI_RGB;
  void* bits = NULL;
  HBITMAP bmp = CreateDIBSection(scr, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
  if (bmp && bits) {
    HGDIOBJ old = SelectObject(mem, bmp);
    BitBlt(mem, 0, 0, w, h, scr, sx, sy, SRCCOPY | CAPTUREBLT);
    SelectObject(mem, old);
    int stride = ((w * 3) + 3) & ~3;
    int img_size = stride * h;
    BITMAPFILEHEADER bfh = {0};
    bfh.bfType = 0x4D42;
    bfh.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    bfh.bfSize = bfh.bfOffBits + img_size;
    FILE* f = fopen(path, "wb");
    if (f) {
      fwrite(&bfh, sizeof(bfh), 1, f);
      fwrite(&bmi.bmiHeader, sizeof(bmi.bmiHeader), 1, f);
      fwrite(bits, (size_t)img_size, 1, f);
      fclose(f);
    }
    DeleteObject(bmp);
  }
  DeleteDC(mem);
  ReleaseDC(NULL, scr);
}

typedef struct ComposedHostCtx {
  HWND child;
  int32_t wid;
  int w;
  int h;
  int tr;
  int br;
  int cb_count;
  int last_composed;
} ComposedHostCtx;

static void on_composed_cb(void* ctx_ptr, int32_t composed) {
  ComposedHostCtx* ctx = (ComposedHostCtx*)ctx_ptr;
  ctx->cb_count++;
  ctx->last_composed = composed;
  fprintf(stderr, "[exp-composed] HOST_SET_RGN wid=%d composited=%d mode=%s tr=%d br=%d\n",
          ctx->wid, composed, composed ? "CreateCoverageHalf" : "CreateHalfAllCornersRoundedRgn",
          ctx->tr, ctx->br);
  fflush(stderr);
  apply_flyout_rgn(ctx->child, ctx->w, ctx->h, ctx->tr, ctx->br, composed);
}

// Sample the final desktop over two solid parent colors. The transparent
// exterior follows the parent, the interior stays fixed, and the 12 DIP arc
// must contain pixels with fractional coverage.
static int sample_sidebar(HWND parent, HWND child, zan_invar_set_sidebar_corners_fn corners,
                          int32_t sid, zan_invar_tick_fn tick, ComposedHostCtx* cctx) {
  COLORREF samples[2][144];
  const COLORREF bg[] = {RGB(200, 32, 56), RGB(32, 88, 208)};
  POINT origin = {0};
  ClientToScreen(child, &origin);
  cctx->tr = 12;
  cctx->br = 12;
  corners(sid, 12, 12);
  for (int phase = 0; phase < 2; ++phase) {
    HBRUSH brush = CreateSolidBrush(bg[phase]);
    SetClassLongPtrW(parent, GCLP_HBRBACKGROUND, (LONG_PTR)brush);
    RedrawWindow(parent, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW);
    for (int frame = 0; frame < 6; ++frame) {
      tick();
      pump_ms(40);
    }
    if (phase == 0) {
      RECT pr = {0};
      GetWindowRect(parent, &pr);
      save_screen_bmp("ui\\out\\sidebar_dcomp_composed_red.bmp",
                      pr.left, pr.top, pr.right - pr.left, pr.bottom - pr.top);
    }
    HDC screen = GetDC(NULL);
    for (int y = 0; y < 12; ++y) {
      for (int x = 0; x < 12; ++x) {
        samples[phase][12*y+x] = GetPixel(screen, origin.x+x, origin.y+y);
      }
    }
    ReleaseDC(NULL, screen);
    SetClassLongPtrW(parent, GCLP_HBRBACKGROUND, 0);
    DeleteObject(brush);
  }
  POINT ext_pt = {origin.x + 1, origin.y + 1};
  POINT int_pt = {origin.x + 40, origin.y + 40};
  HWND hit_ext = WindowFromPoint(ext_pt);
  HWND hit_int = WindowFromPoint(int_pt);
  int hit_ok = (hit_ext == parent && hit_int == child);
  int partial = 0;
  for (int i = 0; i < 144; ++i) {
    int transmitted = GetRValue(samples[0][i]) - GetRValue(samples[1][i]);
    if (transmitted > 18 && transmitted < 150) ++partial;
  }
  cctx->tr = 0;
  cctx->br = 0;
  apply_flyout_rgn(child, cctx->w, cctx->h, 0, 0, 1);
  corners(sid, 0, 0);
  for (int frame = 0; frame < 6; ++frame) {
    tick();
    pump_ms(40);
  }
  HDC screen = GetDC(NULL);
  COLORREF docked = GetPixel(screen, origin.x, origin.y);
  ReleaseDC(NULL, screen);
  printf("Windows CI / WARP / 96 DPI [DComp composed]: partial=%d/144, "
         "outside=%06lx/%06lx, inside=%06lx/%06lx, docked=%06lx, hit_ok=%d (ext=%d int=%d), cb=%d last_composed=%d\n",
         partial, samples[0][0], samples[1][0], samples[0][143], samples[1][143], docked,
         hit_ok, hit_ext == parent, hit_int == child, cctx->cb_count, cctx->last_composed);
  return partial >= 3 && samples[0][0] == bg[0] && samples[1][0] == bg[1] &&
         samples[0][143] == samples[1][143] && docked == samples[1][143] &&
         hit_ok && cctx->cb_count >= 1 && cctx->last_composed == 1;
}

typedef void (*zan_invar_exp_set_no_dcomp_fn)(int32_t);
static zan_invar_exp_set_no_dcomp_fn g_fn_set_no_dcomp = NULL;
static zan_invar_push_snapshot_fn g_fn_push = NULL;

static int probe_corner_partial(HWND parent, HWND child, POINT origin,
                                zan_invar_tick_fn tick, const char* label,
                                const char* bmp_path) {
  const COLORREF bg[] = {RGB(200, 32, 56), RGB(32, 88, 208)};
  COLORREF s[2][144];
  for (int phase = 0; phase < 2; ++phase) {
    HBRUSH brush = CreateSolidBrush(bg[phase]);
    SetClassLongPtrW(parent, GCLP_HBRBACKGROUND, (LONG_PTR)brush);
    RedrawWindow(parent, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW);
    for (int frame = 0; frame < 6; ++frame) {
      tick();
      pump_ms(40);
    }
    if (phase == 0 && bmp_path) {
      RECT pr = {0};
      GetWindowRect(parent, &pr);
      save_screen_bmp(bmp_path, pr.left, pr.top, pr.right - pr.left, pr.bottom - pr.top);
    }
    HDC screen = GetDC(NULL);
    for (int y = 0; y < 12; ++y) {
      for (int x = 0; x < 12; ++x) {
        s[phase][12 * y + x] = GetPixel(screen, origin.x + x, origin.y + y);
      }
    }
    ReleaseDC(NULL, screen);
    SetClassLongPtrW(parent, GCLP_HBRBACKGROUND, 0);
    DeleteObject(brush);
  }
  int partial = 0;
  for (int i = 0; i < 144; ++i) {
    int transmitted = GetRValue(s[0][i]) - GetRValue(s[1][i]);
    if (transmitted > 18 && transmitted < 150) ++partial;
  }
  COLORREF p70_r = s[0][0 * 12 + 7], p70_b = s[1][0 * 12 + 7];
  COLORREF p51_r = s[0][1 * 12 + 5], p51_b = s[1][1 * 12 + 5];
  COLORREF pin_r = s[0][11 * 12 + 11], pin_b = s[1][11 * 12 + 11];
  printf("PROBE [%s]: partial=%d/144 p(7,0)=%06lx/%06lx p(5,1)=%06lx/%06lx inside(11,11)=%06lx/%06lx outside(0,0)=%06lx/%06lx\n",
         label, partial, p70_r, p70_b, p51_r, p51_b, pin_r, pin_b, s[0][0], s[1][0]);
  fflush(stdout);
  return partial;
}

static int sample_sidebar_opaque_fallback(HWND parent, HWND child,
                                          zan_invar_set_sidebar_corners_fn corners,
                                          int32_t sid, zan_invar_tick_fn tick,
                                          ComposedHostCtx* cctx) {
  const COLORREF bg[] = {RGB(200, 32, 56), RGB(32, 88, 208)};
  const int w = cctx->w;
  const int h = cctx->h;
  COLORREF tl_box[2][144];
  COLORREF ext_c[2][4];
  COLORREF int_c[2][4];
  COLORREF seam_in[2][4];
  COLORREF seam_out[2][4];
  POINT origin = {0};
  ClientToScreen(child, &origin);
  cctx->tr = 12;
  cctx->br = 12;
  corners(sid, 12, 12);
  for (int phase = 0; phase < 2; ++phase) {
    HBRUSH brush = CreateSolidBrush(bg[phase]);
    SetClassLongPtrW(parent, GCLP_HBRBACKGROUND, (LONG_PTR)brush);
    RedrawWindow(parent, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW);
    for (int frame = 0; frame < 6; ++frame) {
      tick();
      pump_ms(40);
    }
    if (phase == 0) {
      RECT pr = {0};
      GetWindowRect(parent, &pr);
      save_screen_bmp("ui\\out\\sidebar_opaque_fallback_red.bmp",
                      pr.left, pr.top, pr.right - pr.left, pr.bottom - pr.top);
    }
    HDC screen = GetDC(NULL);
    for (int y = 0; y < 12; ++y) {
      for (int x = 0; x < 12; ++x) {
        tl_box[phase][12 * y + x] = GetPixel(screen, origin.x + x, origin.y + y);
      }
    }
    // 4 exterior corners
    ext_c[phase][0] = GetPixel(screen, origin.x, origin.y);
    ext_c[phase][1] = GetPixel(screen, origin.x + w - 1, origin.y);
    ext_c[phase][2] = GetPixel(screen, origin.x, origin.y + h - 1);
    ext_c[phase][3] = GetPixel(screen, origin.x + w - 1, origin.y + h - 1);
    // 4 interior corners (inset 12px)
    int_c[phase][0] = GetPixel(screen, origin.x + 12, origin.y + 12);
    int_c[phase][1] = GetPixel(screen, origin.x + w - 13, origin.y + 12);
    int_c[phase][2] = GetPixel(screen, origin.x + 12, origin.y + h - 13);
    int_c[phase][3] = GetPixel(screen, origin.x + w - 13, origin.y + h - 13);
    // 4 straight seams (top, bottom, left, right): inside edge vs 1px outside
    seam_in[phase][0]  = GetPixel(screen, origin.x + w / 2, origin.y);
    seam_out[phase][0] = GetPixel(screen, origin.x + w / 2, origin.y - 1);
    seam_in[phase][1]  = GetPixel(screen, origin.x + w / 2, origin.y + h - 1);
    seam_out[phase][1] = GetPixel(screen, origin.x + w / 2, origin.y + h);
    seam_in[phase][2]  = GetPixel(screen, origin.x, origin.y + h / 2);
    seam_out[phase][2] = GetPixel(screen, origin.x - 1, origin.y + h / 2);
    seam_in[phase][3]  = GetPixel(screen, origin.x + w - 1, origin.y + h / 2);
    seam_out[phase][3] = GetPixel(screen, origin.x + w, origin.y + h / 2);
    ReleaseDC(NULL, screen);
    SetClassLongPtrW(parent, GCLP_HBRBACKGROUND, 0);
    DeleteObject(brush);
  }
  int black_in_tl = 0;
  for (int i = 0; i < 144; ++i) {
    if (tl_box[0][i] == RGB(0, 0, 0) || tl_box[1][i] == RGB(0, 0, 0)) black_in_tl++;
  }
  int corners_ok = 1;
  for (int k = 0; k < 4; ++k) {
    if (ext_c[0][k] != bg[0] || ext_c[1][k] != bg[1]) corners_ok = 0;
    if (int_c[0][k] != int_c[1][k] || int_c[0][k] == RGB(0, 0, 0)) corners_ok = 0;
  }
  int seams_ok = 1;
  for (int k = 0; k < 4; ++k) {
    if (seam_out[0][k] != bg[0] || seam_out[1][k] != bg[1]) seams_ok = 0;
    if (seam_in[0][k] != seam_in[1][k] || seam_in[0][k] == RGB(0, 0, 0)) seams_ok = 0;
  }
  POINT ext_pt = {origin.x + 1, origin.y + 1};
  POINT int_pt = {origin.x + 40, origin.y + 40};
  HWND hit_ext = WindowFromPoint(ext_pt);
  HWND hit_int = WindowFromPoint(int_pt);
  int hit_ok = (hit_ext == parent && hit_int == child);
  HWND own_child_opaque = GetWindow(child, GW_CHILD);
  printf("Windows CI / WARP / 96 DPI [MBUI_NO_DCOMP opaque fallback]: "
         "cb=%d last_composed=%d own_hwnd=%p corners_ok=%d seams_ok=%d black_in_tl=%d hit_ok=%d (ext=%d int=%d)\n",
         cctx->cb_count, cctx->last_composed, (void*)own_child_opaque, corners_ok, seams_ok, black_in_tl,
         hit_ok, hit_ext == parent, hit_int == child);
  printf("  ext_red=[%06lx %06lx %06lx %06lx] ext_blue=[%06lx %06lx %06lx %06lx]\n",
         ext_c[0][0], ext_c[0][1], ext_c[0][2], ext_c[0][3],
         ext_c[1][0], ext_c[1][1], ext_c[1][2], ext_c[1][3]);
  printf("  int_red=[%06lx %06lx %06lx %06lx] int_blue=[%06lx %06lx %06lx %06lx]\n",
         int_c[0][0], int_c[0][1], int_c[0][2], int_c[0][3],
         int_c[1][0], int_c[1][1], int_c[1][2], int_c[1][3]);
  printf("  seam_in_red=[%06lx %06lx %06lx %06lx] seam_in_blue=[%06lx %06lx %06lx %06lx]\n",
         seam_in[0][0], seam_in[0][1], seam_in[0][2], seam_in[0][3],
         seam_in[1][0], seam_in[1][1], seam_in[1][2], seam_in[1][3]);
  int opaque_ok = cctx->cb_count >= 1 && cctx->last_composed == 0 &&
                  corners_ok && seams_ok && black_in_tl == 0 && hit_ok;
  if (!opaque_ok) return 0;

  // Now exercise runtime opaque -> composed transition (Invar #985 45975b61):
  // re-enable DComp, wait past the 100 ms initial retry backoff, tick/pump so
  // win_chain_back_try() recovers the composed chain, skips the transition frame,
  // updates on_before_frame -> on_composed_cb(1) -> CreateCoverageHalf, and
  // presents the first composed frame with AA corners and zero stale HRGN residue.
  fprintf(stderr, "[exp-composed] RUNTIME_RECOVER: clearing MBUI_NO_DCOMP (Win32 SetEnvironmentVariableW only, verifying 5c6de624 app_env) and sending WM_DISPLAYCHANGE + WM_WTSSESSION_CHANGE\n");
  fflush(stderr);
  SetEnvironmentVariableW(L"MBUI_NO_DCOMP", NULL);
  SendMessageW(child, WM_DISPLAYCHANGE, 32, MAKELPARAM(1920, 1080));
  SendMessageW(child, 0x02B1 /* WM_WTSSESSION_CHANGE */, 0x8 /* WTS_SESSION_UNLOCK */, 0);
  Sleep(150);
  COLORREF rec_samples[2][144];
  for (int phase = 0; phase < 2; ++phase) {
    HBRUSH brush = CreateSolidBrush(bg[phase]);
    SetClassLongPtrW(parent, GCLP_HBRBACKGROUND, (LONG_PTR)brush);
    RedrawWindow(parent, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW);
    // Poke corners slightly or push snapshot to ensure frames run through win_chain_back_try
    corners(sid, 12, 12);
    for (int frame = 0; frame < 8; ++frame) {
      tick();
      pump_ms(40);
    }
    if (phase == 0) {
      RECT pr = {0};
      GetWindowRect(parent, &pr);
      save_screen_bmp("ui\\out\\sidebar_runtime_recovered_red.bmp",
                      pr.left, pr.top, pr.right - pr.left, pr.bottom - pr.top);
    }
    HDC screen = GetDC(NULL);
    for (int y = 0; y < 12; ++y) {
      for (int x = 0; x < 12; ++x) {
        rec_samples[phase][12 * y + x] = GetPixel(screen, origin.x + x, origin.y + y);
      }
    }
    ReleaseDC(NULL, screen);
    SetClassLongPtrW(parent, GCLP_HBRBACKGROUND, 0);
    DeleteObject(brush);
  }
  int rec_partial = 0;
  for (int i = 0; i < 144; ++i) {
    int transmitted = GetRValue(rec_samples[0][i]) - GetRValue(rec_samples[1][i]);
    if (transmitted > 18 && transmitted < 150) ++rec_partial;
  }
  HWND rec_hit_ext = WindowFromPoint(ext_pt);
  HWND rec_hit_int = WindowFromPoint(int_pt);
  int rec_hit_ok = (rec_hit_ext == parent && rec_hit_int == child);
  // Also verify docking clears HRGN cleanly with zero residue
  cctx->tr = 0;
  cctx->br = 0;
  apply_flyout_rgn(child, cctx->w, cctx->h, 0, 0, 1);
  corners(sid, 0, 0);
  for (int frame = 0; frame < 6; ++frame) {
    tick();
    pump_ms(40);
  }
  HDC screen_rec = GetDC(NULL);
  COLORREF rec_docked = GetPixel(screen_rec, origin.x, origin.y);
  ReleaseDC(NULL, screen_rec);
  HWND own_child_rec = GetWindow(child, GW_CHILD);
  printf("Windows CI / WARP / 96 DPI [runtime opaque->composed recovery]: "
         "cb=%d last_composed=%d own_hwnd=%p partial=%d/144 outside=%06lx/%06lx inside=%06lx/%06lx "
         "docked=%06lx hit_ok=%d (ext=%d int=%d)\n",
         cctx->cb_count, cctx->last_composed, (void*)own_child_rec, rec_partial,
         rec_samples[0][0], rec_samples[1][0], rec_samples[0][143], rec_samples[1][143],
         rec_docked, rec_hit_ok, rec_hit_ext == parent, rec_hit_int == child);
  // Restore 12px rounded corners for discriminating Experiments 2 & 3
  cctx->tr = 12;
  cctx->br = 12;
  apply_flyout_rgn(child, cctx->w, cctx->h, 12, 12, 1);
  corners(sid, 12, 12);
  // Experiment 2: switch sidebar background to Dark mode after recovery to prove zero stale light halo
  if (g_fn_push) {
    const char* dark_snap =
        "{\"windowId\":\"w1\",\"activeProfileId\":\"Default\",\"activeTabId\":1,"
        "\"activeUrl\":\"https://example.com\",\"darkMode\":true,\"topInset\":12,\"leadingInset\":0,"
        "\"tabs\":[{\"id\":1,\"title\":\"Example\",\"url\":\"https://example.com\"}]}";
    g_fn_push(sid, dark_snap, (uint32_t)strlen(dark_snap));
  }
  int dark_partial = probe_corner_partial(parent, child, origin, tick, "exp2_recolor_dark",
                                          "ui\\out\\sidebar_recovered_recolored_red.bmp");
  return cctx->cb_count >= 2 && cctx->last_composed == 1 &&
         rec_partial >= 3 && dark_partial >= 3 &&
         rec_samples[0][0] == bg[0] && rec_samples[1][0] == bg[1] &&
         rec_samples[0][143] == rec_samples[1][143] && rec_docked == rec_samples[1][143] &&
         rec_hit_ok;
}

static LRESULT CALLBACK host_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  return DefWindowProcW(hwnd, msg, wp, lp);
}

int main(int argc, char** argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: %s <path-to-zan_invar_shell.dll> [--expect-clear-fail]\n", argv[0]);
    return 2;
  }
  SetProcessDPIAware();
  int test_corners = argc >= 3 && strcmp(argv[2], "--sidebar-corners") == 0;
  int test_opaque_fallback = argc >= 3 && strcmp(argv[2], "--sidebar-opaque-fallback") == 0;
  int expect_clear_fail = (argc >= 3 && strcmp(argv[2], "--expect-clear-fail") == 0);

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
  zan_invar_native_view_fn fn_view = (zan_invar_native_view_fn)GetProcAddress(dll, "zan_invar_native_view");
  zan_invar_push_snapshot_fn fn_push = (zan_invar_push_snapshot_fn)GetProcAddress(dll, "zan_invar_push_snapshot");
  g_fn_push = fn_push;
  zan_invar_invoke_reply_fn fn_reply = (zan_invar_invoke_reply_fn)GetProcAddress(dll, "zan_invar_invoke_reply");
  zan_invar_set_insets_fn fn_insets = (zan_invar_set_insets_fn)GetProcAddress(dll, "zan_invar_set_insets");
  zan_invar_detach_fn fn_detach = (zan_invar_detach_fn)GetProcAddress(dll, "zan_invar_detach");
  zan_invar_tick_fn fn_tick = (zan_invar_tick_fn)GetProcAddress(dll, "zan_invar_tick");
  zan_invar_set_sidebar_corners_fn corners = (zan_invar_set_sidebar_corners_fn)GetProcAddress(dll, "zan_invar_set_sidebar_corners");
  zan_invar_set_composed_cb_fn fn_composed_cb = (zan_invar_set_composed_cb_fn)GetProcAddress(dll, "zan_invar_set_composed_cb");
  typedef int32_t (*zan_invar_exp_mismatch_fn)(int32_t);
  zan_invar_exp_mismatch_fn fn_mismatch = (zan_invar_exp_mismatch_fn)GetProcAddress(dll, "zan_invar_exp_mode_mismatch_count");
  g_fn_set_no_dcomp = (zan_invar_exp_set_no_dcomp_fn)GetProcAddress(dll, "zan_invar_exp_set_no_dcomp");
  if (!corners || !fn_composed_cb || !fn_mismatch || !g_fn_set_no_dcomp || !fn_init || !fn_attach || !fn_view || !fn_push || !fn_reply || !fn_insets ||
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
    // With MBUI_NO_DCOMP=1 and NO MBUI_ALLOW_OPAQUE_CLEAR:
    // - overlay (clear_bg=1, NOT opted in) MUST fail (-1)
    // - sidebar (clear_bg=1, opted in to opaque_fallback=true) MUST succeed on opaque chain
    // - sidebar (clear_bg=0) MUST succeed
    int32_t sid_fail = fn_attach("overlay", 7, 1, &vt, (void*)9);
    int32_t clear_optin = fn_attach("sidebar", 7, 1, &vt, NULL);
    int32_t opaque = fn_attach("sidebar", 7, 0, &vt, NULL);
    printf("{\"ok\":%s,\"overlayClearRejected\":%s,\"sidebarOptInAttached\":%s,\"sidOverlay\":%d,\"sidSidebarClear\":%d,\"sidSidebarOpaque\":%d}\n",
           (sid_fail <= 0 && clear_optin > 0 && opaque > 0) ? "true" : "false",
           sid_fail <= 0 ? "true" : "false",
           clear_optin > 0 ? "true" : "false",
           sid_fail, clear_optin, opaque);
    if (clear_optin > 0) fn_detach(clear_optin);
    if (opaque > 0) fn_detach(opaque);
    CoUninitialize();
    return sid_fail <= 0 && clear_optin > 0 && opaque > 0 ? 0 : 1;
  }

  WNDCLASSEXW wc = {0};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = host_wndproc;
  wc.hInstance = GetModuleHandleW(NULL);
  wc.lpszClassName = L"ZanWinEmbedSmokeHost";
  RegisterClassExW(&wc);

  if (test_corners || test_opaque_fallback) {
    HWND parent = CreateWindowExW(WS_EX_TOPMOST, wc.lpszClassName, L"Sidebar pixels",
        WS_POPUP | WS_VISIBLE, 40, 40, 320, 400, NULL, NULL, wc.hInstance, NULL);
    int32_t sid = fn_attach("sidebar", 7, 1, &vt, NULL);
    HWND child = sid > 0 ? (HWND)fn_view(sid) : NULL;
    if (!parent || !child || GetDpiForWindow(parent) != 96) {
      fprintf(stderr, "FAIL: parent=%p child=%p sid=%d\n", (void*)parent, (void*)child, sid);
      return 1;
    }
    ComposedHostCtx cctx = {0};
    cctx.child = child;
    cctx.wid = sid;
    cctx.w = 232;
    cctx.h = 290;
    cctx.tr = 12;
    cctx.br = 12;
    cctx.last_composed = -1;
    fn_composed_cb(sid, on_composed_cb, &cctx);
    SetParent(child, parent);
    SetWindowPos(child, HWND_TOP, 32, 32, 232, 290, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    const char* side_snap =
        "{\"windowId\":\"w1\",\"activeProfileId\":\"Default\",\"activeTabId\":1,"
        "\"activeUrl\":\"https://example.com\",\"topInset\":12,\"leadingInset\":0,"
        "\"tabs\":[{\"id\":1,\"title\":\"Example\",\"url\":\"https://example.com\"}]}";
    fn_push(sid, side_snap, (uint32_t)strlen(side_snap));
    int ok = 0;
    if (GetParent(child) == parent) {
      if (test_opaque_fallback) {
        ok = sample_sidebar_opaque_fallback(parent, child, corners, sid, fn_tick, &cctx);
      } else {
        ok = sample_sidebar(parent, child, corners, sid, fn_tick, &cctx);
      }
      int32_t mismatches = fn_mismatch(sid);
      printf("Windows CI / WARP / 96 DPI: presented_mode_mismatches=%d\n", mismatches);
      if (mismatches != 0) ok = 0;
    }
    ShowWindow(child, SW_HIDE);
    SetParent(child, HWND_MESSAGE);
    fn_detach(sid);
    DestroyWindow(parent);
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
  pump_ms(160);

  float drag_w240 = g_last_drag_w;
  SetWindowPos(child_side, NULL, 0, 0, 320, 720, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
  pump_ms(160);
  float drag_w320 = g_last_drag_w;

  // 1. Tab search (`scope=tabs`) Enter activates tab with ZERO navigate calls!
  const char* ov_tabs =
      "{\"windowId\":\"w1\",\"activeProfileId\":\"Default\",\"activeTabId\":1,"
      "\"activeUrl\":\"https://example.com\",\"topToolbarVisible\":false,\"sidebarWidth\":240,"
      "\"overlay\":{\"open\":true,\"seq\":1,\"intent\":\"command\",\"scope\":\"tabs\",\"initialQuery\":\"\"},"
      "\"tabs\":[{\"id\":1,\"title\":\"Example\",\"url\":\"https://example.com\"}]}";
  fn_push(sid_ov, ov_tabs, (uint32_t)strlen(ov_tabs));
  pump_ms(160);
  SendMessageW(child_ov, WM_KEYDOWN, VK_RETURN, 1);
  SendMessageW(child_ov, WM_KEYUP, VK_RETURN, 1);
  pump_ms(160);

  // 2. Cmd+L (`intent=navigate` with prefilled URL): typing Chinese Unicode "你好Win" replaces old URL!
  const char* ov_snap =
      "{\"windowId\":\"w1\",\"activeProfileId\":\"Default\",\"activeTabId\":1,"
      "\"activeUrl\":\"https://old.example/path\",\"topToolbarVisible\":false,\"sidebarWidth\":240,"
      "\"overlay\":{\"open\":true,\"seq\":2,\"intent\":\"navigate\",\"scope\":\"all\",\"initialQuery\":\"https://old.example/path\"},"
      "\"tabs\":[{\"id\":1,\"title\":\"Example\",\"url\":\"https://old.example/path\"}]}";
  fn_push(sid_ov, ov_snap, (uint32_t)strlen(ov_snap));
  pump_ms(160);

  const wchar_t kQuery[] = {0x4F60, 0x597D, L'W', L'i', L'n'};
  for (size_t i = 0; i < sizeof(kQuery) / sizeof(kQuery[0]); ++i) {
    SendMessageW(child_ov, WM_CHAR, (WPARAM)kQuery[i], 1);
  }
  SendMessageW(child_ov, WM_KEYDOWN, VK_RETURN, 1);
  SendMessageW(child_ov, WM_KEYUP, VK_RETURN, 1);
  pump_ms(160);

  // 3. Real Windows UI Automation on BOTH embedded child HWNDs (sidebar + Settings overlay)!
  const char* ov_settings =
      "{\"windowId\":\"w1\",\"activeProfileId\":\"Default\",\"activeTabId\":1,"
      "\"activeUrl\":\"https://example.com\",\"topToolbarVisible\":false,\"sidebarWidth\":240,"
      "\"overlay\":{\"open\":true,\"seq\":3,\"intent\":\"settings\",\"scope\":\"all\",\"initialQuery\":\"\"},"
      "\"tabs\":[{\"id\":1,\"title\":\"Example\",\"url\":\"https://example.com\"}]}";
  fn_push(sid_ov, ov_settings, (uint32_t)strlen(ov_settings));
  pump_ms(160);

  int uia_side_ok = 0;
  int uia_ov_invoke_ok = 0;
  IUIAutomation* uia = NULL;
  if (SUCCEEDED(CoCreateInstance(&CLSID_CUIAutomation, NULL, CLSCTX_INPROC_SERVER,
                                 &IID_IUIAutomation, (void**)&uia)) && uia) {
    // First query wakes WM_GETOBJECT (setting slot.asked = true); pump so trees publish.
    IUIAutomationElement* wake_s = NULL;
    IUIAutomationElement* wake_o = NULL;
    if (SUCCEEDED(uia->lpVtbl->ElementFromHandle(uia, child_side, &wake_s)) && wake_s)
      wake_s->lpVtbl->Release(wake_s);
    if (SUCCEEDED(uia->lpVtbl->ElementFromHandle(uia, child_ov, &wake_o)) && wake_o)
      wake_o->lpVtbl->Release(wake_o);
    pump_ms(220);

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
          pump_ms(180);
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
            pump_ms(180);
            if (g_toolbar_toggle_count == before + 1) {
              uia_ov_invoke_ok = 1;
            }
          }
          inv->lpVtbl->Release(inv);
        }
      }
      tb_btn->lpVtbl->Release(tb_btn);
    }
    uia->lpVtbl->Release(uia);
  }

  // Park sidebar on HWND_MESSAGE before detach (exact zan_invar_view_win.cc order).
  ShowWindow(child_side, SW_HIDE);
  SetParent(child_side, HWND_MESSAGE);
  fn_detach(sid_side);
  pump_ms(80);
  if (!IsWindow(child_ov)) {
    fprintf(stderr, "FAIL: detaching sidebar destroyed overlay child HWND\n");
    return 1;
  }

  ShowWindow(child_ov, SW_HIDE);
  SetParent(child_ov, HWND_MESSAGE);
  fn_detach(sid_ov);
  pump_ms(80);
  DestroyWindow(host_side);
  DestroyWindow(host_ov);
  CoUninitialize();

  const char kExpectedExact[] = "{\"url\":\"\xE4\xBD\xA0\xE5\xA5\xBDWin\"}";
  int ok = (drag_w320 > drag_w240) &&
           (g_activate_count == 1) &&
           (g_nav_count == 1) &&
           (g_close_count >= 2) &&
           (strcmp(g_last_nav, kExpectedExact) == 0) &&
           uia_side_ok &&
           uia_ov_invoke_ok;

  printf("{\"ok\":%s,\"dragW240\":%.1f,\"dragW320\":%.1f,\"activateCount\":%d,\"navCount\":%d,\"closeCount\":%d,\"lastNav\":%s,\"pureMsgLoop\":true,\"uiaSideOk\":%s,\"uiaOverlayInvokeOk\":%s}\n",
         ok ? "true" : "false", drag_w240, drag_w320, g_activate_count, g_nav_count, g_close_count,
         g_last_nav[0] ? g_last_nav : "null",
         uia_side_ok ? "true" : "false",
         uia_ov_invoke_ok ? "true" : "false");
  return ok ? 0 : 1;
}
