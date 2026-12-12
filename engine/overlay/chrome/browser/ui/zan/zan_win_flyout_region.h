#ifndef CHROME_BROWSER_UI_ZAN_ZAN_WIN_FLYOUT_REGION_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_WIN_FLYOUT_REGION_H_

// The Windows flyout card's window region, one half at a time (rows y0..y1,
// both corners of that half rounded by `radius` pixels). Plain C so the Win32
// smoke host (`ui/scripts/win_embed_smoke.c`) shapes its child exactly as the
// browser does. Include <windows.h> (or a stand-in) first.
//
// `coverage` 0: the corners as a hard GDI round rect, for a child drawn
// opaque. `coverage` 1: for a child drawn transparent with antialiased
// corners of its own: every pixel the quarter circle touches stays in the
// region (painted, hit tested), each pixel wholly outside it is left out, so a
// click in the empty corner reaches the browser beneath.

#include <math.h>

static inline HRGN ZanFlyoutRegionHalf(int width,
                                       int y0,
                                       int y1,
                                       int radius,
                                       int is_top,
                                       int coverage) {
  if (radius <= 0) {
    return CreateRectRgn(0, y0, width, y1);
  }
  if (!coverage) {
    const int top = is_top ? y0 : (y0 - radius);
    const int bottom = is_top ? (y1 + radius + 1) : (y1 + 1);
    HRGN rounded = CreateRoundRectRgn(0, top, width + 1, bottom, radius * 2,
                                      radius * 2);
    HRGN clip = CreateRectRgn(0, y0, width, y1);
    if (!rounded || !clip || CombineRgn(rounded, rounded, clip, RGN_AND) == ERROR) {
      if (rounded) {
        DeleteObject(rounded);
      }
      if (clip) {
        DeleteObject(clip);
      }
      return NULL;
    }
    DeleteObject(clip);
    return rounded;
  }
  HRGN region = CreateRectRgn(0, is_top ? y0 + radius : y0, width,
                              is_top ? y1 : y1 - radius);
  if (!region) {
    return NULL;
  }
  const double r = radius;
  for (int row = 0; row < radius; ++row) {
    // (the row's edge nearest the circle's centre: where the circle is widest)
    const double dy = radius - row - 1;
    const int inset = (int)floor(r - sqrt(r * r - dy * dy));
    const int y = is_top ? y0 + row : y1 - row - 1;
    HRGN span = CreateRectRgn(inset, y, width - inset, y + 1);
    const int ok = span && CombineRgn(region, region, span, RGN_OR) != ERROR;
    if (span) {
      DeleteObject(span);
    }
    if (!ok) {
      DeleteObject(region);
      return NULL;
    }
  }
  return region;
}

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_WIN_FLYOUT_REGION_H_
