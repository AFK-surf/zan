// Experimental recovery reproducer mirroring run 48683458034 (zan_rebuild.cpp),
// extended to test all three policies (`opaque`, `strict`, `optin`) on Invar #985.
#define main invar_existing_vbuf_tests
#include "win_vbuf_test.cpp"
#undef main

static int present_probe(int wid, double red) {
  rw = &render_wins[wid];
  if (!dev || !ctx) return -1;
  mb_render_set_size(120, 120, 120.0, 120.0, 1.0);
  float rect[MB_INST];
  fill_p0_rect(rect, 0, 0, 120, 120, 0, red, .2, .3, 1, 0);
  mb_host_render_dirty(0, 0, 120, 120);
  return mb_render_present_opts(rect, 1, 0.0, 0.0, 0.0, 1);
}

int main(int argc, char** argv) {
  const char* mode = argc >= 2 ? argv[1] : "optin";
  int clear_bg = 2;
  if (strcmp(mode, "opaque") == 0) clear_bg = 0;
  else if (strcmp(mode, "strict") == 0) clear_bg = 1;
  else if (strcmp(mode, "optin") == 0) clear_bg = 2;
  else return 2;

  SetEnvironmentVariableW(L"MBUI_ALLOW_OPAQUE_CLEAR", NULL);
  SetEnvironmentVariableW(L"MBUI_NO_DCOMP", NULL);
  HWND primary = CreateWindowExW(0, L"STATIC", L"Rebuild control", WS_POPUP | WS_VISIBLE,
                                 30, 30, 520, 200, NULL, NULL, NULL, NULL);
  HWND side = CreateWindowExW(0, L"STATIC", L"Sidebar", WS_CHILD | WS_VISIBLE,
                              0, 0, 120, 120, primary, NULL, NULL, NULL);
  HWND sibling = CreateWindowExW(0, L"STATIC", L"Opaque sibling", WS_CHILD | WS_VISIBLE,
                                 200, 0, 120, 120, primary, NULL, NULL, NULL);
  if (!primary || !side || !sibling || !mb_render_init(primary) || !dcomp ||
      !mb_render_open_ex(1, side, clear_bg) || !mb_render_open_ex(2, sibling, 0)) {
    fprintf(stderr, "REBUILD init failed for mode=%s\n", mode);
    return 2;
  }
  const int before_side = present_probe(1, .9);
  const int before_sibling = present_probe(2, .8);
  const int comp_before = mb_render_composed(1);
  if (before_side != 1 || before_sibling != 1) return 3;

  rw = &render_wins[0];
  const uint32_t before = dev_rebuild_count;
  SetEnvironmentVariableW(L"MBUI_NO_DCOMP", L"1");
  win_handle_device_lost();
  for (int attempt = 0; attempt < 2 && !dev; ++attempt) {
    Sleep(450);
    win_device_rebuild();
  }
  const uint32_t rebuilds = dev_rebuild_count - before;
  const int comp_after_loss = mb_render_composed(1);
  const int after_side_1 = present_probe(1, .25);
  const int after_side_2 = present_probe(1, .26);
  const int after_sibling = present_probe(2, .35);
  printf("REBUILD policy=%s before=%d/%d comp_before=%d after_side=%d,%d after_sibling=%d "
         "comp_after_loss=%d completed=%u device=%d dcomp=%d bothHwndLive=%d\n",
         mode, before_side, before_sibling, comp_before, after_side_1, after_side_2,
         after_sibling, comp_after_loss, rebuilds, dev != NULL, dcomp != NULL,
         IsWindow(side) && IsWindow(sibling));

  if (clear_bg == 0) {
    return (rebuilds == 1 && dev && after_side_1 == 1 && after_sibling == 1) ? 0 : 4;
  }
  if (clear_bg == 1) {
    // Strict surface waits (returns 0), while device rebuilds and opaque sibling keeps drawing!
    return (rebuilds == 1 && dev && comp_after_loss == 0 && after_side_1 == 0 &&
            after_side_2 == 0 && after_sibling == 1) ? 0 : 5;
  }
  // optin (clear_bg == 2):
  // First present after loss skips (returns 0) so on_before_frame can read composed=0;
  // second present draws opaque (returns 1); sibling draws (returns 1).
  if (!(rebuilds == 1 && dev && comp_after_loss == 0 && after_side_1 == 0 &&
        after_side_2 == 1 && after_sibling == 1)) {
    return 6;
  }
  // Now restore DComp and verify opaque -> composed transition without rebuilding device.
  SetEnvironmentVariableW(L"MBUI_NO_DCOMP", NULL);
  mb_render_chains_retry_now();
  const int back_1 = present_probe(1, .55);
  const int comp_back_1 = mb_render_composed(1);
  const int held_after_1 = render_wins[1].own_held != NULL;
  const int back_2 = present_probe(1, .56);
  const int comp_back_2 = mb_render_composed(1);
  const int held_after_2 = render_wins[1].own_held != NULL;
  const uint32_t rebuilds_after_back = dev_rebuild_count - before;
  printf("REBUILD_BACK policy=optin back=%d,%d comp_back=%d,%d held=%d,%d rebuilds=%u dcomp=%d\n",
         back_1, back_2, comp_back_1, comp_back_2, held_after_1, held_after_2,
         rebuilds_after_back, dcomp != NULL);
  return (back_1 == 0 && comp_back_1 == 1 && held_after_1 == 1 &&
          back_2 == 1 && comp_back_2 == 1 && held_after_2 == 0 &&
          rebuilds_after_back == 1 && dcomp != NULL) ? 0 : 7;
}
