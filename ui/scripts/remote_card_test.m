// Offline unit tests for zan_remote_card high-water-mark retention and reset boundaries.
#include "../native/zan_remote.m"
#include <assert.h>
#include <math.h>
#include <stdio.h>

void iv_remote_invalidate(int id) { (void)id; }
iv_result iv_remote_resize_with_target(int id, double w, double h, double scale,
                                       const iv_bounds *target) {
  (void)id; (void)w; (void)h; (void)scale; (void)target;
  return IV_OK;
}
void zan_diag_remote(int sid, int kind, int detail, int64_t us) {
  (void)sid; (void)kind; (void)detail; (void)us;
}

static ZanRemoteBox *make_box(int sid, double w, double h, double scale) {
  ZanRemoteBox *b = [ZanRemoteBox new];
  b.surface = sid;
  b.overlay = YES;
  b.layout = NSMakeSize(w, h);
  b.scale = scale;
  boxes[sid] = b;
  return b;
}

// Runs the main loop until every side wait asked for before this has run out.
static void side_waits_run_out(void) {
  __block BOOL out = NO;
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, kSideBackdropWaitNs + 20 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{ out = YES; });
  while (!out) [NSRunLoop.currentRunLoop runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.05]];
}

int main(void) {
  @autoreleasepool {
    ZanRemoteBox *box = make_box(1, 1440, 840, 2.0);

    // 1. Initial unshaded card establishes region and high-water mark.
    zan_remote_card(1, 420, 140, 600, 320, 0, 96, 80, 96, 100);
    ZanRemoteRegion r1 = box.region;
    assert(r1.width > 0 && r1.height > 0 && r1.shade == 0);
    assert(box.highWaterRegion.height == r1.height);

    // 2. Shrinking height with identical x/y/width and alpha==0 holds high-water height.
    zan_remote_card(1, 420, 140, 600, 120, 0, 96, 80, 96, 100);
    ZanRemoteRegion r_shrunk = box.region;
    assert(r_shrunk.x == r1.x && r_shrunk.y == r1.y && r_shrunk.width == r1.width);
    assert(r_shrunk.height == r1.height && r_shrunk.shade == 0);

    // 3. Growing height updates high-water mark, and subsequent shrink holds the taller height.
    zan_remote_card(1, 420, 140, 600, 420, 0, 96, 80, 96, 100);
    ZanRemoteRegion r_tall = box.region;
    assert(r_tall.x == r1.x && r_tall.y == r1.y && r_tall.width == r1.width);
    assert(r_tall.height > r1.height && box.highWaterRegion.height == r_tall.height);

    zan_remote_card(1, 420, 140, 600, 160, 0, 96, 80, 96, 100);
    assert(box.region.height == r_tall.height);

    // 4. Clearing card (w <= 0 || h <= 0) resets high-water mark.
    zan_remote_card(1, 0, 0, 0, 0, 0, 0, 0, 0, 0);
    assert(box.region.width == 0 && box.region.height == 0);
    assert(box.highWaterRegion.width == 0 && box.highWaterRegion.height == 0);
    zan_remote_card(1, 420, 140, 600, 120, 0, 96, 80, 96, 100);
    ZanRemoteRegion r_small = box.region;
    assert(r_small.height < r1.height && box.highWaterRegion.height == r_small.height);

    // 5. Invalid params (NaN / negative outset) reset high-water mark.
    zan_remote_card(1, 420, 140, 600, 320, 0, 96, 80, 96, 100);
    assert(box.highWaterRegion.height == r1.height);
    zan_remote_card(1, NAN, 140, 600, 320, 0, 96, 80, 96, 100);
    assert(box.highWaterRegion.height == 0);
    zan_remote_card(1, 420, 140, 600, 320, 0, 96, 80, 96, 100);
    zan_remote_card(1, 420, 140, 600, 320, 0, -1, 80, 96, 100);
    assert(box.highWaterRegion.height == 0);

    // 6. Shaded modal (alpha != 0, e.g. Settings) resets high-water mark and does not reuse it.
    zan_remote_card(1, 420, 140, 600, 420, 0, 96, 80, 96, 100);
    assert(box.highWaterRegion.height == r_tall.height);
    zan_remote_card(1, 420, 140, 600, 120, 115, 96, 80, 96, 100);
    assert(box.region.shade == 115 && box.region.height == r_small.height);
    assert(box.highWaterRegion.width == 0 && box.highWaterRegion.height == 0);
    zan_remote_card(1, 420, 140, 600, 120, 0, 96, 80, 96, 100);
    assert(box.region.height == r_small.height);

    // 7. Changing x, y, or width resets high-water mark.
    zan_remote_card(1, 420, 140, 600, 420, 0, 96, 80, 96, 100);
    assert(box.highWaterRegion.height == r_tall.height);
    zan_remote_card(1, 100, 140, 600, 120, 0, 96, 80, 96, 100);  // x changed
    assert(box.region.height == r_small.height && box.highWaterRegion.height == r_small.height);

    zan_remote_card(1, 420, 140, 600, 420, 0, 96, 80, 96, 100);
    zan_remote_card(1, 420, 200, 600, 120, 0, 96, 80, 96, 100);  // y changed
    assert(box.region.height == r_small.height && box.highWaterRegion.height == r_small.height);

    zan_remote_card(1, 420, 140, 600, 420, 0, 96, 80, 96, 100);
    zan_remote_card(1, 420, 140, 480, 120, 0, 96, 80, 96, 100);  // width changed
    assert(box.region.height == r_small.height && box.highWaterRegion.height == r_small.height);

    // 8. resize_region with same layout & scale preserves high-water mark;
    //    changing layout or scale resets high-water mark.
    zan_remote_card(1, 420, 140, 600, 420, 0, 96, 80, 96, 100);
    assert(box.highWaterRegion.height == r_tall.height);
    assert(resize_region(1, 1440, 840, 2.0, box.region));
    assert(box.highWaterRegion.height == r_tall.height);

    assert(resize_region(1, 1280, 840, 2.0, (ZanRemoteRegion){0}));  // layout width changed
    assert(box.highWaterRegion.width == 0 && box.highWaterRegion.height == 0);

    zan_remote_card(1, 340, 140, 600, 420, 0, 96, 80, 96, 100);
    assert(box.highWaterRegion.height == r_tall.height);
    assert(resize_region(1, 1280, 760, 2.0, (ZanRemoteRegion){0}));  // layout height changed
    assert(box.highWaterRegion.width == 0 && box.highWaterRegion.height == 0);

    zan_remote_card(1, 340, 140, 600, 420, 0, 96, 80, 96, 100);
    assert(box.highWaterRegion.height == r_tall.height);
    assert(resize_region(1, 1280, 760, 1.0, (ZanRemoteRegion){0}));  // scale changed
    assert(box.highWaterRegion.width == 0 && box.highWaterRegion.height == 0);

    // 9. Guard against prev.height exceeding box.layout.height.
    box.layout = NSMakeSize(1440, 840);
    box.scale = 2.0;
    zan_remote_card(1, 420, 140, 600, 420, 0, 96, 80, 96, 100);
    assert(box.highWaterRegion.height == r_tall.height);
    box.layout = NSMakeSize(1440, (double)r_tall.y + (double)r_tall.height - 16.0);
    zan_remote_card(1, 420, 140, 600, 120, 0, 96, 80, 96, 100);
    assert(box.region.height == r_small.height && box.highWaterRegion.height == r_small.height);

    // 10. A side card's material goes with the frame drawn with it; its frame canceled, with a later one, on its way
    //     already or not, or without any once a wait from then on runs out.
    __block int laid = 0;
    ZanSideBackdrop *side = [ZanSideBackdrop new];
    box.sides = [NSMutableDictionary dictionaryWithObject:side forKey:@1];
    ZanRemoteLease frame = {.surface = 1, .serial = 7};
    zan_side_change(side, ^{ laid++; });
    side.serial = 7;
    zan_side_canceled(frame);
    assert(!laid && side.change);
    frame.serial = 8;
    zan_side_drawn(frame);
    assert(laid == 1 && !side.change);
    zan_side_change(side, ^{ laid++; });
    side.serial = frame.serial = 9;
    side_waits_run_out();
    assert(laid == 1 && side.change);  // (a frame on its way is waited for, however late)
    zan_side_canceled(frame);
    assert(laid == 1);
    side_waits_run_out();
    assert(laid == 2 && !side.change);

    // 11. One dropped with its change still waiting is let go of.
    __weak ZanSideBackdrop *dropped = nil;
    @autoreleasepool {
      ZanSideBackdrop *closing = [ZanSideBackdrop new];
      box.sides = [NSMutableDictionary dictionaryWithObject:closing forKey:@1];
      zan_remote_set_backdrop_rect(1, 1, 0, 0, 0, 0, 0);
      assert(closing.change);
      closing.serial = 10;  // (a frame that never comes back: nothing lays the change)
      dropped = closing;
      box.sides = nil;
    }
    @autoreleasepool { side_waits_run_out(); }
    assert(!dropped);

    boxes[1] = nil;
    puts("REMOTE_CARD_OK high-water hold, grow, clear, invalid, shade, geometry, layout/scale and bounds resets; side card frames");
  }
}
