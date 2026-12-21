// The opening's coloured light, for Metal: what rides the ridge as it runs up the desktop. A rainbow arc on its
// leading edge, a soft shadow behind the arc, a broad spectral sheen that follows, and red and blue fringes on the
// two slopes of the ridge and of the ripple after it; and (`#define PART 1`, a second pipeline over the first) the
// motes: specks adrift over the foot of the screen, drawn in toward a point there through the hint and flung from it
// by the shock. All of it is worked out here; nothing is sampled. The colour is
// premultiplied: rgb is the light, alpha how much of the desktop under it gives way.
#include <metal_stdlib>
using namespace metal;

struct U {
  float4 time;   // seconds into the hint, seconds into the shock, shock begun, how much still shows
  float4 gain;   // rainbow, fringe, ripple fringe, the arc's radius at its largest (screen heights)
  float4 ridge;  // how far up the ridge runs, its width, its bow, the screen's width over its height
  float4 motes;  // how long the hint lasts (s), how strong they are, how big, how many are born a second
  float4 more;   // how soft the arc is, -, -, -
  float4 glow_at;   // the three glows: how far down the screen each one's middle is (screen heights)
  float4 glow_lit;  // how strong each is
};

struct VOut {
  float4 position [[position]];
  float2 uv;
  float4 tint;
};

// The opening's one spring (mass 2, damping 50, stiffness 300), begun at `begin` and run at `pace`.
static float ca(float t, float begin, float pace) {
  float l = max(t-begin, 0.)*.7*pace;
  return saturate(1.-3.*exp(-10.*l)+2.*exp(-15.*l));
}

static float caLoose(float t, float begin, float pace) {
  float l = max(t-begin, 0.)*.7*pace;
  return 1.-exp(-3.*l)*(cos(11.87434*l)+.252646*sin(11.87434*l));
}

#if PART == 1
// One of 2^32 evenly spread numbers in 0..1 for `seed`.
static float chance(uint seed) {
  uint t = seed+0x6D2B79F5u;
  t = (t^(t>>15))*(t|1u);
  t ^= t+(t^(t>>7))*(t|61u);
  return float(t^(t>>14))/4294967296.;
}

// The motes: `motes.w` are born a second and each lives 5; instance `i` is the i-th of those
// that could be alive now. Where one is follows from its birth alone: it is walked from there to now, 30 steps a
// second, pushed off a point near the foot of the screen before the hint, drawn to it through the hint, and thrown
// from it once the shock begins.
vertex VOut vs_main(uint id [[vertex_id]], uint i [[instance_id]], constant U &u [[buffer(0)]]) {
  VOut o;
  o.position = float4(2., 2., 0., 1.);
  o.uv = float2(0.);
  o.tint = float4(0.);
  float ht = u.time.x, st = u.time.y, on = u.time.z;
  float begun = u.motes.x, now = ht+st;
  float rate = u.motes.w;
  int k = int(ceil((now-5.)*rate))+int(i);
  float birth = float(k)/rate, age = now-birth;
  if (age <= 0. || age >= 5.) return o;
  uint seed = uint(k)*1013904223u;
  float2 p = float2(576.41, 1803.44)+(float2(chance(seed), chance(seed+1u))-.5)*float2(1275.12, 757.68);
  float2 v = float2(0.);
  float t = birth;
  for (int n = 0; n < 152 && t < now-1e-6; n++) {
    float dt = min(1./30., now-t);
    float stiff = t < 0. ? -2. : (t < begun ? 2.5 : -50.);
    float2 to = float2(554.85, 2327.08)-p;
    float pull = stiff*max(1.-(length(to)+1e-4)/1084.16, 0.)*.16;
    v += pull*to*dt;
    p += v*dt;
    t += dt;
  }
  float life = age/5.;
  float alpha = life < .0486 ? life/.0486 : (life > .957 ? (1.-life)/.043 : 1.);
  alpha *= 1.+(chance(seed+2u)-.5)*.4;
  float lit = .38+max(1.-length(p-float2(533.29, 2348.63))/924., 0.);
  float seen = ca(ht, .3, 1.2);
  if (on > 0.) seen = (seen+(1.-seen)*ca(st, 0., 1.))*(1.-ca(st, 1.595, 1.));
  // (they are soft before the hint, sharp through it, a little soft again in the shock: bigger and fainter for it)
  float soft = mix(5., .25, ca(ht, .055, .5))+1.75*ca(st, .11, .616)*on;
  // (the page is a phone's, far narrower than the screen it is laid over: spread that wide, as many motes would lie
  // thin, so more are born, each fainter)
  alpha *= min(lit, 1.)*seen*u.motes.y*u.time.w/(1.+soft*.6);
  if (alpha < .004) return o;
  float size = 20.*max(.15+(chance(seed+3u)-.5)*.5, .02)*3.08*(1.+soft*.35)*u.motes.z;
  p.y += 94.*ca(st, 0., 1.)*on;
  float2 corner = float2(id == 1u || id == 2u || id == 4u ? 1. : 0., id == 2u || id == 4u || id == 5u ? 1. : 0.);
  // (the page is as tall as the screen: a size on it is that many 2556ths of the height, whatever the width)
  float2 at = float2(p.x/1179., p.y/2556.)+(corner-.5)*max(size/2556., .0011)*float2(1./u.ridge.w, 1.);
  o.position = float4(at.x*2.-1., 1.-at.y*2., 0., 1.);
  o.uv = corner*2.-1.;
  o.tint = float4((1.+(float3(chance(seed+4u), chance(seed+5u), chance(seed+6u))-.5))*lit, alpha);
  return o;
}

// A mote: a soft round speck.
fragment float4 fs_main(VOut f [[stage_in]]) {
  float a = exp(-3.6*dot(f.uv, f.uv))*f.tint.a;
  return float4(saturate(f.tint.rgb)*a, a);
}
#else
vertex VOut vs_main(uint id [[vertex_id]]) {
  float2 p = float2((id << 1) & 2, id & 2);
  VOut o;
  o.position = float4(p*2.-1., 0., 1.);
  o.uv = float2(p.x, 1.-p.y);
  o.tint = float4(0.);
  return o;
}

static float erf_of(float x) {
  float x2 = x*x;
  return sign(x)*sqrt(1.-exp(-x2*(1.2732395+.147*x2)/(1.+.147*x2)));
}

// A white pill `ext` across and tall with its middle `mid` down the screen, as a Gaussian of deviation `soft` leaves
// it (all in screen heights): how much of it is at `p`.
static float glow(float2 p, float2 ext, float mid, float soft) {
  float k = .70710678/soft;
  float reach = ext.x-.3*ext.y;
  return .25*(erf_of((reach-p.x)*k)+erf_of((reach+p.x)*k))*(erf_of((ext.y-(p.y-mid))*k)+erf_of((ext.y+(p.y-mid))*k));
}

// Blue through green and yellow to red, as `t` goes 0..1.
static float3 spectrum(float t) {
  t = saturate(t);
  float3 blue = float3(.16,.30,1.), green = float3(.20,.95,.55), gold = float3(1.,.86,.22), red = float3(1.,.22,.12);
  float3 c = mix(blue, green, smoothstep(0., .36, t));
  c = mix(c, gold, smoothstep(.30, .62, t));
  return mix(c, red, smoothstep(.58, 1., t));
}

fragment float4 fs_main(VOut f [[stage_in]], constant U &u [[buffer(0)]]) {
  float st = u.time.y, on = u.time.z;
  float3 light = float3(0.);
  float dark = 0.;

  // The screen in its own heights: across from the middle, and down from the top.
  float wide = u.ridge.w;
  float2 p = float2((f.uv.x-.5)*wide, f.uv.y);
  float grow = ca(st, .105, 1.)*on;
  float out = ca(st, .15, .652)*on;
  float soften = ca(st, .25, 1.)*on;

  // The arc: part of a ring that swells from under the foot of the screen, its top climbing a quarter of the way up.
  // A phone shows so little of the ring that it reads as nearly level; over a screen this wide its bow shows whole.
  float radius = mix(.16, u.gain.w, grow);
  float2 centre = float2(0., mix(1.022, .746, grow)+radius);
  float2 from = p-centre;
  float d = length(from)-radius;
  float ends = (1.-smoothstep(.62, .97, abs(from.x)/radius))*step(from.y, 0.);
  float half_width = mix(.010, .019, soften)*u.more.x;
  float band = exp(-(d/half_width)*(d/half_width))*ends;
  float halo = .30*exp(-(d/(half_width*3.2))*(d/(half_width*3.2)))*ends;
  float haze = .06*exp(-((d+.05)/.08)*((d+.05)/.08))*ends;
  // (red leads, on the outside of the ring; blue trails)
  float3 hue = spectrum(.5+.5*d/half_width);
  light += (hue*(band+halo)*mix(.78, .52, soften)+haze)*(1.-out)*on*u.gain.x;

  // Its shadow: the same ring, a little behind and far softer.
  float2 sfrom = p-float2(0., mix(1.022, .640, ca(st, .105, 1.044)*on)+radius+.03);
  float sd = length(sfrom)-radius;
  dark += .30*exp(-(sd/.07)*(sd/.07))*(1.-smoothstep(.75, 1.1, abs(sfrom.x)/radius))*step(sfrom.y, 0.)*(1.-out)*on*u.gain.x;

  // The sheen: a wide low mound of colour, blue on top, gold through the middle, red beneath.
  float2 hp = float2(p.x/(.62*wide), (p.y-mix(.702, .486, ca(st, .26, 1.)*on))/.105);
  float mound = exp(-1.15*dot(hp, hp));
  light += spectrum(.5+.42*hp.y)*mound*.62*.5*ca(st, .105, 1.)*on*(1.-ca(st, .315, .5)*on)*u.gain.x;

  // The fringes: where the ridge bends the desktop one way the light leans red, the other way blue.
  float x = (f.uv.x-.5)*2., y = 1.-f.uv.y;
  float q = (y-(mix(-.18, u.ridge.x, ca(st, .105, 1.068)*on)+u.ridge.z*x*x))/u.ridge.y;
  float bend = -2.*q*exp(-q*q)*(1.-ca(st, .105, .46)*on)*on;
  float at = .12+.16*caLoose(st, .105, .70)*on+.035*ca(st, .105, .30)*on;
  float rq = (y-(at+.030*x*x))/.085;
  float ripple = -2.*rq*exp(-rq*rq)*ca(st, .105, 3.)*on;
  float lean = bend*u.gain.y+ripple*u.gain.z;
  light += (max(lean, 0.)*float3(1., .26, .10)+max(-lean, 0.)*float3(.10, .34, 1.))*.20;

  // Light this strong would only wash out over a pale desktop: it also covers what is under it, by as much as its
  // strongest colour, so the colour holds.
  light = saturate(light*u.time.w);
  float cover = .8*max(light.r, max(light.g, light.b));
  float alpha = saturate(dark*u.time.w);
  alpha = alpha+(1.-alpha)*cover;
  // The glows, over all of it: one swelling at the screen's foot with the hint, a smaller one in it, and one riding
  // up behind the ridge.
  float g = saturate(glow(p, float2(.31*wide, .10), u.glow_at.x, .07)*u.glow_lit.x);
  g = g+(1.-g)*saturate(glow(p, float2(.17*wide, .06), u.glow_at.y, .04)*u.glow_lit.y);
  g = g+(1.-g)*saturate(glow(p, float2(.55*wide, .11), u.glow_at.z, .09)*u.glow_lit.z);
  return float4(light*(1.-g)+float3(1., .984, .941)*g, alpha*(1.-g)+g);
}
#endif
