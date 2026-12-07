import assert from "node:assert/strict";
import test from "node:test";
import { assertDragSamplesAligned } from "./probe-window-group.mjs";

test("assertDragSamplesAligned passes when host moves every step and member stays within 2px on all 4 edges", () => {
  const initialHost = { x: 320, y: 80, width: 1040, height: 820 };
  const samples = [1, 2, 3, 4].map((step) => ({
    step,
    hostContentBounds: { x: 320 + step * 10, y: 80 + step * 8, width: 1040, height: 820 },
    memberBounds: { x: 320 + step * 10, y: 80 + step * 8, width: 1040, height: 820 },
  }));
  assert.doesNotThrow(() => assertDragSamplesAligned(samples, initialHost, 2));
});

test("assertDragSamplesAligned fails when an intermediate step drifts >2px even if the final step catches up", () => {
  const initialHost = { x: 320, y: 80, width: 1040, height: 820 };
  const samples = [
    { step: 1, hostContentBounds: { x: 330, y: 88, width: 1040, height: 820 }, memberBounds: { x: 330, y: 88, width: 1040, height: 820 } },
    { step: 2, hostContentBounds: { x: 340, y: 96, width: 1040, height: 820 }, memberBounds: { x: 330, y: 88, width: 1040, height: 820 } },
    { step: 3, hostContentBounds: { x: 350, y: 104, width: 1040, height: 820 }, memberBounds: { x: 350, y: 104, width: 1040, height: 820 } },
    { step: 4, hostContentBounds: { x: 360, y: 112, width: 1040, height: 820 }, memberBounds: { x: 360, y: 112, width: 1040, height: 820 } },
  ];
  assert.throws(() => assertDragSamplesAligned(samples, initialHost, 2), /Step 2: member drifted/);
});

test("assertDragSamplesAligned fails when right/bottom edge drifts >2px even if dx/dy/dw/dh are each <=2px", () => {
  const initialHost = { x: 80, y: 80, width: 100, height: 100 };
  const samples = [
    { step: 1, hostContentBounds: { x: 90, y: 88, width: 100, height: 100 }, memberBounds: { x: 92, y: 90, width: 102, height: 102 } },
    { step: 2, hostContentBounds: { x: 100, y: 96, width: 100, height: 100 }, memberBounds: { x: 100, y: 96, width: 100, height: 100 } },
  ];
  assert.throws(
    () => assertDragSamplesAligned(samples, initialHost, 2),
    /Step 1: member drifted.*dLeft=2, dTop=2, dRight=4, dBottom=4/
  );
});

test("assertDragSamplesAligned fails when host does not move or bounds are missing", () => {
  const initialHost = { x: 320, y: 80, width: 1040, height: 820 };
  assert.throws(
    () =>
      assertDragSamplesAligned(
        [{ step: 1, hostContentBounds: { x: 320, y: 80, width: 1040, height: 820 }, memberBounds: { x: 320, y: 80, width: 1040, height: 820 } }],
        initialHost,
        2
      ),
    /host did not move/
  );
  assert.throws(
    () =>
      assertDragSamplesAligned(
        [{ step: 1, hostContentBounds: { x: 330, y: 88, width: 1040, height: 820 }, memberBounds: null }],
        initialHost,
        2
      ),
    /missing hostContentBounds or memberBounds/
  );
});
