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

// Sample the final desktop over two solid parent colors. The transparent
// exterior follows the parent, the interior stays fixed, and the 12 DIP arc
// must contain pixels with fractional coverage.
static int sample_sidebar(HWND parent, HWND child, zan_invar_set_sidebar_corners_fn corners,
                          int32_t sid, zan_invar_tick_fn tick) {
  COLORREF samples[2][144];
  const COLORREF bg[] = {RGB(200, 32, 56), RGB(32, 88, 208)};
  POINT origin = {0};
  ClientToScreen(child, &origin);
  corners(sid, 12, 12);
  for (int phase = 0; phase < 2; ++phase) {
    HBRUSH brush = CreateSolidBrush(bg[phase]);
    SetClassLongPtrW(parent, GCLP_HBRBACKGROUND, (LONG_PTR)brush);
    RedrawWindow(parent, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW);
    for (int frame = 0; frame < 6; ++frame) {
      tick();
      pump_ms(40);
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
  int partial = 0;
  for (int i = 0; i < 144; ++i) {
    int transmitted = GetRValue(samples[0][i]) - GetRValue(samples[1][i]);
    if (transmitted > 18 && transmitted < 150) ++partial;
  }
  corners(sid, 0, 0);
  for (int frame = 0; frame < 6; ++frame) {
    tick();
    pump_ms(40);
  }
  HDC screen = GetDC(NULL);
  COLORREF docked = GetPixel(screen, origin.x, origin.y);
  ReleaseDC(NULL, screen);
  printf("Windows CI / WARP / 96 DPI: sidebar partial coverage %d/144, "
         "outside %06lx/%06lx, inside %06lx/%06lx, docked corner %06lx\n",
         partial, samples[0][0], samples[1][0], samples[0][143], samples[1][143], docked);
  return partial >= 3 && samples[0][0] == bg[0] && samples[1][0] == bg[1] &&
         samples[0][143] == samples[1][143] && docked == samples[1][143];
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
  zan_invar_invoke_reply_fn fn_reply = (zan_invar_invoke_reply_fn)GetProcAddress(dll, "zan_invar_invoke_reply");
  zan_invar_set_insets_fn fn_insets = (zan_invar_set_insets_fn)GetProcAddress(dll, "zan_invar_set_insets");
  zan_invar_detach_fn fn_detach = (zan_invar_detach_fn)GetProcAddress(dll, "zan_invar_detach");
  zan_invar_tick_fn fn_tick = (zan_invar_tick_fn)GetProcAddress(dll, "zan_invar_tick");
  zan_invar_set_sidebar_corners_fn corners = (zan_invar_set_sidebar_corners_fn)GetProcAddress(dll, "zan_invar_set_sidebar_corners");
  if (!corners || !fn_init || !fn_attach || !fn_view || !fn_push || !fn_reply || !fn_insets ||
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
    // With MBUI_NO_DCOMP=1 and NO MBUI_ALLOW_OPAQUE_CLEAR, clear_bg=1 MUST fail (-1)
    // rather than silently degrading to an opaque HWND swap chain!
    int32_t sid_fail = fn_attach("overlay", 7, 1, &vt, (void*)9);
    printf("{\"ok\":%s,\"clearBgRejectedWithoutDComp\":%s,\"sid\":%d}\n",
           sid_fail <= 0 ? "true" : "false",
           sid_fail <= 0 ? "true" : "false",
           sid_fail);
    int32_t clear = fn_attach("sidebar", 7, 1, &vt, NULL);
    int32_t opaque = fn_attach("sidebar", 7, 0, &vt, NULL);
    if (opaque > 0) fn_detach(opaque);
    CoUninitialize();
    return sid_fail <= 0 && clear <= 0 && opaque > 0 ? 0 : 1;
  }

  WNDCLASSEXW wc = {0};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = host_wndproc;
  wc.hInstance = GetModuleHandleW(NULL);
  wc.lpszClassName = L"ZanWinEmbedSmokeHost";
  RegisterClassExW(&wc);

  if (test_corners) {
    HWND parent = CreateWindowExW(WS_EX_TOPMOST, wc.lpszClassName, L"Sidebar pixels",
        WS_POPUP | WS_VISIBLE, 40, 40, 320, 400, NULL, NULL, wc.hInstance, NULL);
    int32_t sid = fn_attach("sidebar", 7, 1, &vt, NULL);
    HWND child = sid > 0 ? (HWND)fn_view(sid) : NULL;
    if (!parent || !child || GetDpiForWindow(parent) != 96) return 1;
    SetParent(child, parent);
    SetWindowPos(child, HWND_TOP, 32, 32, 232, 290, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    int ok = GetParent(child) == parent && sample_sidebar(parent, child, corners, sid, fn_tick);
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
