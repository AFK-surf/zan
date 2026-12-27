#pragma once

#include <cassert>

#include "chrome/browser/ui/zan/zan_remote_flow.h"

inline void CheckRemoteFramePlacement() {
  struct Size {
    int w, h;
    int width() const { return w; }
    int height() const { return h; }
  };
  struct Rect {
    int x, y, w, h;
    Rect(int x, int y, int w, int h) : x(x), y(y), w(w), h(h) {}
    explicit Rect(Size s) : Rect(0, 0, s.w, s.h) {}
    bool operator==(const Rect&) const = default;
  };
  struct FakeLayer {
    Rect bounds{0, 0, 0, 0};
    void SetBounds(Rect value) { bounds = value; }
  } layer;

  zan::RemoteFramePlacement frame;
  const Size drawn{284, 780};
  frame.Sync<Rect>(true, 244, layer);
  frame.Install(Rect(drawn), drawn, Size{244, 780}, layer);
  assert(layer.bounds == Rect(-40, 0, 284, 780));
  frame.Sync<Rect>(true, 208, layer);
  assert(layer.bounds == Rect(-76, 0, 284, 780));
  frame.Sync<Rect>(false, 208, layer);
  assert(layer.bounds == Rect(drawn));

  const Rect crop(8, 10, 120, 600);
  frame.Sync<Rect>(true, 208, layer);
  frame.Install(crop, drawn, Size{208, 780}, layer);
  assert(layer.bounds == crop);
  frame.Sync<Rect>(true, 52, layer);
  assert(layer.bounds == crop);
}
