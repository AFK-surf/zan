// Offline C++20 unit test for the Peek motion model (`zan_peek_motion_policy.h`):
// card position and size, page opacity, background scale and opacity, and the
// side buttons, at the same timestamps as the reference (Zen Browser Glance at
// 826dd8e0, its springProgress / springVisualDuration / softenSettle / arc
// math evaluated from its source, sampled the way Element.animate() samples
// evenly spaced keyframes under a timing function). The golden rows below were
// computed once from that source; nothing of it is compiled here.
// Evidence tier: Mock host (pure math; the widget maps a Frame to paint).

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_peek_motion_policy.h"

namespace {

namespace pm = zan::peek_motion;

int g_checks = 0;

void Check(bool ok, const char* what, double t = -1) {
  ++g_checks;
  if (!ok) {
    std::fprintf(stderr, "PEEK_MOTION_FAIL: %s (t=%.3f)\n", what, t);
    std::exit(1);
  }
}

bool Near(double a, double b, double tol = 1e-6) {
  return std::abs(a - b) <= tol * std::max(1.0, std::abs(b));
}

// t, card x, y, w, h, page opacity, background scale, background opacity,
// rail opacity, rail x offset.
struct Golden {
  double t, x, y, w, h, content, bg_scale, bg_opacity, rail_opacity, rail_x;
};

constexpr double kPanelW = 1600, kPanelH = 1000, kViewportH = 1056;
// "Confirm" at 12 DIP medium as the host measures it; the room it keeps.
constexpr double kWords = 47.3;
const double kRoom = pm::RightRoom(kWords);

// open origin {300, 200, 160, 90} preview=true rail_lead=0
const std::vector<Golden> kOpenFromElement = {
    {0, 300.000000000, 200.000000000, 160.000000000, 90.0000000000, 0.00000000000, 1.00000000000, 1.00000000000, 0.00000000000, 0.00000000000},
    {8, 299.871232259, 199.924939484, 161.030141928, 90.8369903165, 0.0125210482319, 0.999785770530, 0.995001312374, 0.00000000000, 0.00000000000},
    {16.667, 299.435738824, 199.671084274, 164.514089405, 93.6676976419, 0.0561331261095, 0.999144703334, 0.980043077784, 0.00000000000, 0.00000000000},
    {33.333, 298.124050531, 198.906482836, 175.007595752, 102.193671549, 0.231770171629, 0.997032885858, 0.930767336686, 0.00000000000, 0.00000000000},
    {50, 294.508802457, 196.657589026, 203.929580344, 125.692784029, 0.500000000000, 0.994196396364, 0.864582581832, 0.00000000000, 0.00000000000},
    {75, 283.577581979, 188.866337142, 291.379344167, 196.745717136, 0.870838068953, 0.989410033374, 0.752900778734, 0.00000000000, 0.00000000000},
    {100, 254.532393435, 161.227807898, 523.740852521, 385.539442674, 1.00000000000, 0.984719400467, 0.643452677574, 0.00000000000, 0.00000000000},
    {125, 223.250838030, 120.079455222, 773.993295764, 588.869552808, 1.00000000000, 0.980586268756, 0.547012937649, 0.00000000000, 0.00000000000},
    {150, 192.028617115, 66.8829436189, 1023.77106308, 791.813988750, 1.00000000000, 0.977201296280, 0.468030246523, 0.00000000000, 0.00000000000},
    {200, 161.033243574, 2.35516331894, 1271.73405141, 993.283916768, 1.00000000000, 0.972673884636, 0.362390641497, 0.00000000000, -20.0000000000},
    {250, 158.822151788, -2.70071835855, 1289.42278570, 1007.65601338, 1.00000000000, 0.970481497243, 0.311234935677, 0.376148556403, -12.4770288719},
    {300, 159.005606291, -2.27895501359, 1287.95514967, 1006.46355911, 1.00000000000, 0.969681268743, 0.292562937330, 0.735605215072, -5.28789569856},
    {333.333, 159.105672030, -2.04907508861, 1287.15462376, 1005.81313180, 1.00000000000, 0.969550447775, 0.289510448092, 0.862760303801, -2.74479392398},
    {350, 159.226288484, -1.77234829120, 1286.18969213, 1005.02912486, 1.00000000000, 0.969548255119, 0.289459286102, 0.902632471323, -1.94735057355},
    {375, 159.718571489, -0.643975337904, 1282.25142809, 1001.82928532, 1.00000000000, 0.969588264964, 0.290392849153, 0.942648761406, -1.14702477189},
    {399, 159.999561405, -0.00100360945647, 1280.00350876, 1000.00285087, 1.00000000000, 0.969954838306, 0.298946227132, 0.965963237172, -0.680735256567},
    {400, 160.000000000, 0.00000000000, 1280.00000000, 1000.00000000, 1.00000000000, 0.970000000000, 0.300000000000, 0.966687417686, -0.666251646279},
};
// open origin {1400, 900, 0, 0} preview=false rail_lead=30
const std::vector<Golden> kOpenFromPointBelow = {
    {0, 1400.00000000, 900.000000000, 0.00000000000, 0.00000000000, 1.00000000000, 1.00000000000, 1.00000000000, 0.00000000000, 0.00000000000},
    {8, 1398.85948572, 899.063313979, 1.17730506059, 0.919769578583, 1.00000000000, 0.999785770530, 0.995001312374, 0.00000000000, 0.00000000000},
    {16.667, 1395.00225816, 895.895435060, 5.15895932051, 4.03043696915, 1.00000000000, 0.999144703334, 0.980043077784, 0.00000000000, 0.00000000000},
    {33.333, 1383.38444756, 886.353914194, 17.1515380025, 13.3996390644, 1.00000000000, 0.997032885858, 0.930767336686, 0.00000000000, 0.00000000000},
    {50, 1351.36367891, 860.197287423, 50.2052346785, 39.2228395926, 1.00000000000, 0.994196396364, 0.864582581832, 0.00000000000, 0.00000000000},
    {75, 1254.54429753, 782.100378408, 150.147821906, 117.302985864, 1.00000000000, 0.989410033374, 0.752900778734, 0.00000000000, 0.00000000000},
    {100, 997.286913280, 581.526711947, 415.703831453, 324.768618323, 1.00000000000, 0.984719400467, 0.643452677574, 0.00000000000, 0.00000000000},
    {125, 720.221708262, 376.891415010, 701.706623730, 548.208299789, 1.00000000000, 0.980586268756, 0.547012937649, 0.00000000000, 0.00000000000},
    {150, 443.682037308, 184.770476574, 987.166929230, 771.224163461, 1.00000000000, 0.977201296280, 0.468030246523, 0.00000000000, 0.00000000000},
    {200, 169.151585943, 5.76317904998, 1270.55320161, 992.619688756, 1.00000000000, 0.972673884636, 0.362390641497, 0.186540916849, -16.2691816630},
    {250, 149.567630120, -6.55380330896, 1290.76889794, 1008.41320152, 1.00000000000, 0.970481497243, 0.311234935677, 0.618411235855, -7.63177528291},
    {300, 151.192512861, -5.53413841614, 1289.09159963, 1007.10281221, 1.00000000000, 0.969681268743, 0.292562937330, 0.853361509336, -2.93276981329},
    {333.333, 152.078809413, -4.97778752909, 1288.17671286, 1006.38805693, 1.00000000000, 0.969550447775, 0.289510448092, 0.926642804551, -1.46714390898},
    {350, 153.147126570, -4.30681362221, 1287.07393386, 1005.52651083, 1.00000000000, 0.969548255119, 0.289459286102, 0.948679562051, -1.02640875899},
    {375, 157.507347474, -1.56724867680, 1282.57306067, 1002.01020365, 1.00000000000, 0.969588264964, 0.290392849153, 0.970249189036, -0.595016219272},
    {399, 159.996115302, -0.00244249352435, 1280.00401001, 1000.00313282, 1.00000000000, 0.969954838306, 0.298946227132, 0.982576273830, -0.348474523403},
    {400, 160.000000000, 0.00000000000, 1280.00000000, 1000.00000000, 1.00000000000, 0.970000000000, 0.300000000000, 0.982935950563, -0.341280988749},
};
// close origin {300, 200, 160, 90} preview=true rail_lead=0
const std::vector<Golden> kCloseToElement = {
    {0, 160.000000000, 0.00000000000, 1280.00000000, 1000.00000000, 1.00000000000, 0.970000000000, 0.300000000000, 1.00000000000, 0.00000000000},
    {8, 185.899192483, 55.0853584593, 1072.80646014, 831.655248861, 0.994496961773, 0.970342710983, 0.307996589603, 0.948790325869, 0.00000000000},
    {16.667, 208.720961737, 96.7892442210, 890.232306106, 683.313748711, 0.975544377243, 0.971298946836, 0.330308759511, 0.817279781286, 0.00000000000},
    {33.333, 241.264882698, 145.301926384, 629.880938418, 471.778262465, 0.898586810479, 0.974206861763, 0.398160107805, 0.505674591470, 0.00000000000},
    {50, 262.895159916, 170.361192471, 456.838720670, 331.181460545, 0.768225183697, 0.977725575416, 0.480263426365, 0.245863672888, 0.00000000000},
    {75, 282.133386155, 187.834102541, 302.932910764, 206.132989996, 0.500000000000, 0.982985258615, 0.602989367688, 0.0344051080064, 0.00000000000},
    {100, 291.902416696, 194.971222159, 224.780666428, 142.634291473, 0.231774816303, 0.987514801477, 0.708678701125, 0.00000000000, 0.00000000000},
    {125, 296.581401310, 197.974688994, 187.348789518, 112.220891484, 0.0561308193795, 0.991089806725, 0.792095490241, 0.00000000000, 0.00000000000},
    {150, 298.680161768, 199.235088676, 170.558705855, 98.5789485074, 0.00000000000, 0.993769573329, 0.854623377688, 0.00000000000, 0.00000000000},
    {200, 299.861685325, 199.920844635, 161.106517397, 90.8990453850, 0.00000000000, 0.997083500529, 0.931948345666, 0.00000000000, 0.00000000000},
    {250, 299.992907817, 199.995947007, 160.056737467, 90.0460991916, 0.00000000000, 0.998689063705, 0.969411486451, 0.00000000000, 0.00000000000},
    {300, 299.999901727, 199.999943844, 160.000786185, 90.0006387753, 0.00000000000, 0.999427061621, 0.986631437815, 0.00000000000, 0.00000000000},
    {333.333, 299.999998906, 199.999999375, 160.000008751, 90.0000071101, 0.00000000000, 0.999800894747, 0.995354210765, 0.00000000000, 0.00000000000},
    {350, 299.999999924, 199.999999956, 160.000000609, 90.0000004952, 0.00000000000, 1.00000000000, 1.00000000000, 0.00000000000, 0.00000000000},
    {375, 300.000000000, 200.000000000, 160.000000001, 90.0000000011, 0.00000000000, 1.00000000000, 1.00000000000, 0.00000000000, 0.00000000000},
    {399, 300.000000000, 200.000000000, 160.000000000, 90.0000000000, 0.00000000000, 1.00000000000, 1.00000000000, 0.00000000000, 0.00000000000},
    {400, 300.000000000, 200.000000000, 160.000000000, 90.0000000000, 0.00000000000, 1.00000000000, 1.00000000000, 0.00000000000, 0.00000000000},
};

void CheckRows(const pm::Motion& motion, double t0,
               const std::vector<Golden>& rows) {
  for (const Golden& g : rows) {
    const pm::Frame f = motion.At(t0 + g.t);
    Check(Near(f.card.x, g.x), "card x", g.t);
    Check(Near(f.card.y, g.y), "card y", g.t);
    Check(Near(f.card.sx * kPanelW * pm::kCardWidthFraction, g.w), "card w", g.t);
    Check(Near(f.card.sy * kPanelH, g.h), "card h", g.t);
    Check(Near(f.content_opacity, g.content), "page opacity", g.t);
    Check(Near(f.background_scale, g.bg_scale), "background scale", g.t);
    Check(Near(f.background_opacity, g.bg_opacity), "background opacity", g.t);
    Check(Near(f.rail_opacity, g.rail_opacity), "rail opacity", g.t);
    Check(Near(f.rail_offset_x, g.rail_x), "rail offset", g.t);
  }
}

void TestSprings() {
  // The opening spring is tuned to be still after exactly 400 ms.
  Check(Near(pm::OpeningSpring().duration_ms, 400.0), "opening settles at 400");
  Check(Near(pm::OpeningVisualDuration(), 342.441584869928), "opening visual");
  Check(Near(pm::SpringProgress(200, 0).duration_ms, 253.566370945325),
        "rail-in settle");
  Check(Near(pm::SpringProgress(pm::kBackgroundCloseVisualMs, 0).duration_ms,
             338.088494593767),
        "background close settle");
  Check(Near(pm::SpringProgress(120, 0.25).duration_ms, 144.563436603847),
        "rail-out settle");
  Check(pm::OpeningSpring().progress.size() == 50, "opening samples");
  Check(pm::OpeningSpring().progress.back() == 1, "opening lands on 1");
}

void TestOpenFromElement() {
  pm::Motion motion(kPanelW, kPanelH, kViewportH, kRoom);
  motion.BeginOpen(1000);
  Check(!motion.At(1000).background_active, "awaiting shows the live page");
  motion.StartArc(1000, {300, 200, 160, 90}, /*has_preview=*/true);
  CheckRows(motion, 1000, kOpenFromElement);
  // First frame starts exactly on the element; lands on the final card.
  const pm::Frame first = motion.At(1000);
  Check(first.card.x == 300 && first.card.y == 200, "starts on the element");
  const pm::Frame last = motion.At(1400);
  const pm::Rect card = pm::FinalCard(kPanelW, kPanelH, kRoom);
  Check(Near(last.card.x, card.x) && last.card.y == 0 && Near(last.card.sx, 1) &&
            Near(last.card.sy, 1),
        "lands on the final card");
  Check(last.at_rest && !motion.At(1399).at_rest, "at rest at 400 ms");
  // The buttons (counted from BeginOpen) settle last: 200 + 253.6 ms.
  Check(!motion.At(1453).settled && motion.At(1454).settled, "settled");
}

void TestCloseBeforeArc() {
  pm::Motion motion(kPanelW, kPanelH, kViewportH, kRoom);
  motion.BeginOpen(0);
  motion.BeginClose(20);
  Check(motion.closing() && motion.At(20).finished, "nothing shown: ends at once");
}

void TestOpenFromPoint() {
  pm::Motion motion(kPanelW, kPanelH, kViewportH, kRoom);
  motion.BeginOpen(970);  // the snapshots took 30 ms
  motion.StartArc(1000, {1400, 900, 0, 0}, /*has_preview=*/false);
  CheckRows(motion, 1000, kOpenFromPointBelow);
}

void TestCloseToElement() {
  pm::Motion motion(kPanelW, kPanelH, kViewportH, kRoom);
  motion.BeginOpen(0);
  motion.StartArc(0, {300, 200, 160, 90}, /*has_preview=*/true);
  motion.BeginClose(5000);  // long at rest
  Check(motion.closing(), "closing");
  CheckRows(motion, 5000, kCloseToElement);
  const pm::Frame done = motion.At(5400);
  Check(done.finished && !motion.At(5399).finished, "finished at 400 ms");
  Check(done.card.x == 300 && done.card.y == 200, "lands back on the element");
  Check(Near(done.background_scale, 1) && Near(done.background_opacity, 1),
        "background restored");
}

void TestCloseWhileOpening() {
  // Interrupted at 120 ms: the close starts from what is on screen.
  pm::Motion motion(kPanelW, kPanelH, kViewportH, kRoom);
  motion.BeginOpen(0);
  motion.StartArc(0, {300, 200, 160, 90}, /*has_preview=*/true);
  const pm::Frame shown = motion.At(120);
  motion.BeginClose(120);
  const pm::Frame start = motion.At(120);
  Check(Near(start.card.x, shown.card.x) && Near(start.card.y, shown.card.y) &&
            Near(start.card.sx, shown.card.sx) && Near(start.card.sy, shown.card.sy),
        "no jump at the interruption");
  Check(Near(start.background_scale, shown.background_scale) &&
            Near(start.background_opacity, shown.background_opacity) &&
            Near(start.content_opacity, shown.content_opacity),
        "background and page continue");
  const pm::Frame end = motion.At(520);
  Check(end.finished && end.card.x == 300 && end.card.y == 200,
        "still lands on the element");
  Check(end.rail_opacity == 0, "buttons never flash in");
}

void TestCubicBezier() {
  Check(pm::EaseInOut(0) == 0 && pm::EaseInOut(1) == 1, "ease-in-out ends");
  Check(Near(pm::EaseInOut(0.5), 0.5), "ease-in-out symmetric");
  Check(Near(pm::Ease(0.25), 0.40851059, 1e-6), "css ease");
  Check(pm::EaseOut(0.5) > 0.5, "ease-out leads");
}


// Split View drop (Zen's animateBrowserDrop: Motion spring, duration 0.2 s,
// bounce 0.4, delay 0.1 s, first keyframe held through the delay), from the
// Motion build Zen vendors: t, scale, opacity.
struct DropGolden {
  double t, scale, opacity;
};
const std::vector<DropGolden> kSplitDrop = {
    {0, 0.970000000000, 0.00000000000},
    {50, 0.970000000000, 0.00000000000},
    {99, 0.970000000000, 0.00000000000},
    {100, 0.970000000000, 0.00000000000},
    {108.333, 0.972614620686, 0.0871540228754},
    {116.667, 0.978492278400, 0.283075946666},
    {125, 0.985310211839, 0.510340394619},
    {150, 0.999945494663, 0.998183155449},
    {175, 1.00278557762, 1.00000000000},
    {200, 1.00110781641, 1.00000000000},
    {250, 0.999750544647, 0.991684821568},
    {299, 1.00001453831, 1.00000000000},
    {300, 1.00000000000, 1.00000000000},
    {350, 1.00000000000, 1.00000000000},
};
// Open as Tab pulse: keyframes [1, 1.005, 1], 250 ms ease-in-out.
const std::vector<std::pair<double, double>> kPulse = {
    {0, 1.00000000000},
    {25, 1.00019722454},
    {62.5, 1.00129161931},
    {100, 1.00331883870},
    {125, 1.00500000000},
    {150, 1.00331883870},
    {187.5, 1.00129161931},
    {225, 1.00019722454},
    {250, 1.00000000000},
    {300, 1.00000000000},

};

void TestSplitDropAndPulse() {
  for (const DropGolden& g : kSplitDrop) {
    const pm::Drop d = pm::SplitDrop(g.t);
    Check(Near(d.scale, g.scale), "split drop scale", g.t);
    Check(Near(d.opacity, g.opacity), "split drop opacity", g.t);
  }
  for (const auto& [t, scale] : kPulse) {
    Check(Near(pm::ExpandPulse(t), scale), "expand pulse", t);
  }
}

// The room kept right of the card and how the card gives it up: Zen's centered
// 80% wherever its margin holds the rail and the whole Close pill; else moved
// left (at least 12 DIP kept on its left); only then narrowed; never negative.
void TestRightRoom() {
  Check(Near(kRoom, 12 + 32 + 8 + kWords + 4), "room from the real words");
  Check(pm::RightRoom(0) == 56 && pm::RightRoom(200) == 12 + 32 + 8 + 64 + 4,
        "at least the rail, words capped at 64");
  // Roomy: untouched (0.1 W >= room from 1034 DIP on).
  for (double w : {1034.0, 1035.0, 1600.0, 1601.0, 3000.0}) {
    const pm::Rect c = pm::FinalCard(w, 900, kRoom);
    Check(Near(c.w, 0.8 * w) && Near(c.x, 0.1 * w), "Zen's card when roomy", w);
  }
  // 800: keeps 640 DIP, moved about 24 left.
  const pm::Rect c800 = pm::FinalCard(800, 900, kRoom);
  Check(Near(c800.w, 640) && Near(80 - c800.x, kRoom - 80), "800: 640 wide, moved left", 800);
  for (double w : {100.0, 120.0, 400.0, 401.0, 559.0, 560.0, 561.0, 800.0, 801.0,
                   1032.0, 1033.0}) {
    const pm::Rect c = pm::FinalCard(w, 900, kRoom);
    Check(c.x >= 0 && c.w >= 0, "never negative", w);
    Check(w - (c.x + c.w) >= kRoom - 1e-9 || c.w == 0, "room kept on the right", w);
    Check(c.x >= 12 - 1e-9 || w - kRoom < 12, "12 DIP on the left", w);
    Check(c.w <= 0.8 * w + 1e-9, "never wider than Zen's", w);
    if (c.w < 0.8 * w - 1e-9) {
      Check(Near(c.x, 12) || w - kRoom < 12, "narrowed only once fully left", w);
    }
  }
}

// One integer layout for every width (odd and even, both sides of every
// threshold) and height: the whole Close pill, at every step, within the
// content area and its room; each button's visible center inside its own
// rect and no other, never on the card (the backdrop would take it).
void TestRailLayout() {
  std::vector<double> heights = {900.0, 1601.0};
  for (int h = 0; h <= 200; ++h) {
    heights.push_back(h);
  }
  heights.push_back(119.5);
  for (double w : {100.0, 400.0, 401.0, 559.0, 560.0, 561.0, 799.0, 800.0, 801.0,
                   1032.0, 1033.0, 1034.0, 1600.0, 1601.0}) {
    int last_shown = 0;
    for (double h : heights) {
      for (int step = 0; step <= 10; ++step) {
        const pm::Pill pill = pm::ConfirmPill(pm::Ease(step / 10.0), kWords);
        const pm::RailLayout l = pm::LayOutRail(w, h, kRoom, pill.extra());
        const int ih = static_cast<int>(std::floor(h));
        // As many as fit: three from 112 DIP (4 DIP apart), two from 76, one from 32.
        const int want = ih >= 112 ? 3 : ih >= 76 ? 2 : ih >= 32 ? 1 : 0;
        Check(l.shown == want, "buttons that fit", h);
        if (step == 0 && h <= 200) {
          Check(last_shown <= l.shown, "more room never shows fewer", h);
          last_shown = l.shown;
        }
        if (l.shown == 0) {
          continue;
        }
        Check(l.column.x == l.card.x + l.card.w, "rail right of the card", w);
        // Zen's 12 DIP apart and 15 down; lower, evenly spaced and higher (15 down or up to the bottom).
        Check(l.gap == (ih >= 144 ? 12 : l.gap) && l.gap <= 12 && l.gap >= (l.shown > 1 ? 4 : 0) &&
                  l.column.h == l.shown * 32 + (l.shown + 1) * l.gap &&
                  l.column.y == std::min(15, ih - l.column.h) && l.column.y >= 0,
              "spaced and placed as Zen, or evenly when lower", h);
        const pm::IntRect& close = l.buttons[0];
        Check(close.w == 32 + static_cast<int>(std::lround(pill.extra())), "pill as wide as laid out", w);
        if (w >= 12 + kRoom) {
          Check(close.x + close.w + 4 <= w + 1, "the whole pill in the content area", w);
        }
        // What the Invar surface is told (the first button's corner in it and the gap) lays out every
        // button it draws exactly where the native one is pressed.
        const int left = close.x - l.surface.x, top = close.y - l.surface.y;
        Check(l.surface.y >= 0 && l.surface.y + l.surface.h <= ih, "surface inside the area, top to bottom", h);
        Check(l.surface.x + l.surface.w <= static_cast<int>(w), "surface cut at the edge", w);
        for (size_t i = 0; i < 3; ++i) {
          const pm::IntRect& b = l.buttons[i];
          if (static_cast<int>(i) >= l.shown) {
            Check(b.w == 0 && b.h == 0, "a button that does not fit is empty", h);
            continue;
          }
          Check(b.y >= 0 && b.y + b.h <= ih, "every button whole inside the area", h);
          Check(b.x == l.surface.x + left && b.y == l.surface.y + top + static_cast<int>(i) * (32 + l.gap),
                "drawn where pressed", h);
          Check(b.y >= l.surface.y && b.y + b.h <= l.surface.y + l.surface.h, "drawn inside the surface", h);
          const double cx = b.x + b.w / 2.0, cy = b.y + b.h / 2.0;
          Check(!l.card.Contains(cx, cy), "never on the card", w);
          for (size_t j = 0; j < 3; ++j) {
            Check(l.buttons[j].Contains(cx, cy) == (i == j), "its own button only", w);
          }
        }
      }
    }
  }
  // The leader's case: 120 DIP high keeps all three, the last ending inside it.
  const pm::RailLayout low = pm::LayOutRail(800, 120, kRoom, 0);
  Check(low.shown == 3 && low.gap == 6 && low.buttons[2].y + 32 == 114, "120 DIP: 6 apart, last ends at 114");
  // The pill only grows right: its circle never moves.
  const pm::RailLayout rest = pm::LayOutRail(800, 900, kRoom, 0);
  const pm::RailLayout open = pm::LayOutRail(800, 900, kRoom, 8 + kWords);
  Check(rest.buttons[0].x == open.buttons[0].x, "the circle stays");
  Check(pm::ConfirmPill(1, 90).label == 64, "words capped at 64 DIP");
  Check(pm::ConfirmPill(0.5, kWords).label == 32 && pm::ConfirmPill(0.5, kWords).gap == 4,
        "half way: min(words, 32) and 4");
}

void TestRailInput() {
  pm::Motion motion(kPanelW, kPanelH, kViewportH, kRoom);
  motion.BeginOpen(0);
  motion.StartArc(0, {300, 200, 160, 90}, true);
  Check(!motion.At(150).rail_input, "invisible buttons take no input");
  Check(motion.At(260).rail_input, "fading-in buttons take input");
  Check(motion.At(1000).rail_input, "buttons take input at rest");
  motion.BeginClose(1000);
  Check(!motion.At(1000).rail_input && !motion.At(1100).rail_input,
        "closing buttons take no input");
}

void TestResize() {
  // At rest, then resized: a close starts from the new card.
  pm::Motion motion(kPanelW, kPanelH, kViewportH, kRoom);
  motion.BeginOpen(0);
  motion.StartArc(0, {300, 200, 160, 90}, true);
  motion.Resize(1000, 1200, 800, 900);
  const pm::Frame rest = motion.At(1000);
  const pm::Rect card = pm::FinalCard(1200, 800, kRoom);
  Check(rest.at_rest && rest.settled && Near(rest.card.x, card.x) &&
            Near(rest.card.sx, 1) && Near(rest.background_scale, 0.97) &&
            Near(rest.rail_opacity, 1),
        "settled at the new size");
  motion.BeginClose(2000);
  const pm::Frame start = motion.At(2000);
  Check(Near(start.card.x, card.x) && Near(start.card.sx, 1),
        "close starts from the new card");
  Check(motion.At(2400).finished, "and still ends");
  // Mid-opening: settles at once.
  pm::Motion opening(kPanelW, kPanelH, kViewportH, kRoom);
  opening.BeginOpen(0);
  opening.StartArc(0, {300, 200, 160, 90}, true);
  opening.Resize(100, 900, 700, 800);
  Check(opening.At(100).at_rest, "mid-opening resize lands");
  // Mid-closing: ends.
  pm::Motion closing(kPanelW, kPanelH, kViewportH, kRoom);
  closing.BeginOpen(0);
  closing.StartArc(0, {300, 200, 160, 90}, true);
  closing.BeginClose(1000);
  closing.Resize(1100, 900, 700, 800);
  Check(closing.At(1100).finished, "mid-closing resize ends the close");
}

void TestNarrowWindow() {
  // 800 DIP: the card keeps 640 DIP, moved left, and the motion lands on it.
  pm::Motion motion(800, 600, 700, kRoom);
  motion.BeginOpen(0);
  motion.StartArc(0, {100, 100, 80, 40}, true);
  const pm::Frame f = motion.At(400);
  const pm::Rect card = pm::FinalCard(800, 600, kRoom);
  Check(Near(card.w, 640) && Near(f.card.x, card.x) && Near(f.card.sx, 1),
        "narrow card lands");
}

}  // namespace

int main() {
  TestSprings();
  TestCubicBezier();
  TestOpenFromElement();
  TestOpenFromPoint();
  TestCloseToElement();
  TestCloseWhileOpening();
  TestCloseBeforeArc();
  TestSplitDropAndPulse();
  TestRightRoom();
  TestRailLayout();
  TestRailInput();
  TestResize();
  TestNarrowWindow();
  std::printf("peek_motion_policy_test: PASS (%d checks)\n", g_checks);
  return 0;
}
