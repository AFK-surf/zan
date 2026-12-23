// The opening's coloured light, for Direct3D 11 HLSL (vs_4_0 / ps_4_0):
// 1:1 port of onboarding_light.metal.
cbuffer U : register(b0) {
  float4 u_time;     // seconds into the hint, seconds into the shock, shock begun, how much still shows
  float4 u_gain;     // rainbow, fringe, ripple fringe, the arc's radius at its largest (screen heights)
  float4 u_ridge;    // how far up the ridge runs, its width, its bow, the screen's width over its height
  float4 u_motes;    // how long the hint lasts (s), how strong they are, how big, how many are born a second
  float4 u_more;     // how soft the arc is, -, -, -
  float4 u_glow_at;  // the three glows: how far down the screen each one's middle is (screen heights)
  float4 u_glow_lit; // how strong each is
};
struct VOut {
  float4 position : SV_Position;
  float2 uv : TEXCOORD0;
  float4 tint : TEXCOORD1;
};
static float ca(float t, float begin, float pace) {
  float l = max(t - begin, 0.0) * 0.7 * pace;
  return saturate(1.0 - 3.0 * exp(-10.0 * l) + 2.0 * exp(-15.0 * l));
}
static float caLoose(float t, float begin, float pace) {
  float l = max(t - begin, 0.0) * 0.7 * pace;
  return 1.0 - exp(-3.0 * l) * (cos(11.87434 * l) + 0.252646 * sin(11.87434 * l));
}
#if PART == 1
static float chance(uint seed) {
  uint t = seed + 0x6D2B79F5u;
  t = (t ^ (t >> 15)) * (t | 1u);
  t ^= t + (t ^ (t >> 7)) * (t | 61u);
  return (float)(t ^ (t >> 14)) / 4294967296.0;
}
VOut vs_main(uint id : SV_VertexID, uint i : SV_InstanceID) {
  VOut o;
  o.position = float4(2.0, 2.0, 0.0, 1.0);
  o.uv = float2(0.0, 0.0);
  o.tint = float4(0.0, 0.0, 0.0, 0.0);
  float ht = u_time.x, st = u_time.y, on = u_time.z;
  float begun = u_motes.x, now = ht + st;
  float rate = u_motes.w;
  int k = (int)ceil((now - 5.0) * rate) + (int)i;
  float birth = (float)k / rate, age = now - birth;
  if (age <= 0.0 || age >= 5.0) return o;
  float seen = ca(ht, 0.3, 1.2);
  if (on > 0.0) seen = (seen + (1.0 - seen) * ca(st, 0.0, 1.0)) * (1.0 - ca(st, 1.595, 1.0));
  float soft = lerp(5.0, 0.25, ca(ht, 0.055, 0.5)) + 1.75 * ca(st, 0.11, 0.616) * on;
  float base_gain = seen * u_motes.y * u_time.w / (1.0 + soft * 0.6);
  if (base_gain < 0.003) return o;
  uint seed = (uint)k * 1013904223u;
  float2 p = float2(576.41, 1803.44) +
             (float2(chance(seed), chance(seed + 1u)) - 0.5) * float2(1275.12, 757.68);
  float2 v = float2(0.0, 0.0);
  float t = birth;
  [loop]
  for (int n = 0; n < 76 && t < now - 1e-6; n++) {
    float dt = min(1.0 / 15.0, now - t);
    float stiff = t < 0.0 ? -2.0 : (t < begun ? 2.5 : -50.0);
    float2 to = float2(554.85, 2327.08) - p;
    float pull = stiff * max(1.0 - (length(to) + 1e-4) / 1084.16, 0.0) * 0.16;
    v += pull * to * dt;
    p += v * dt;
    t += dt;
  }
  float life = age / 5.0;
  float alpha = life < 0.0486 ? life / 0.0486 : (life > 0.957 ? (1.0 - life) / 0.043 : 1.0);
  alpha *= 1.0 + (chance(seed + 2u) - 0.5) * 0.4;
  float lit = 0.38 + max(1.0 - length(p - float2(533.29, 2348.63)) / 924.0, 0.0);
  alpha *= min(lit, 1.0) * base_gain;
  if (alpha < 0.004) return o;
  float size = 20.0 * max(0.15 + (chance(seed + 3u) - 0.5) * 0.5, 0.02) * 3.08 *
               (1.0 + soft * 0.35) * u_motes.z;
  p.y += 94.0 * ca(st, 0.0, 1.0) * on;
  float2 corner = float2(
      (id == 1u || id == 2u || id == 4u) ? 1.0 : 0.0,
      (id == 2u || id == 4u || id == 5u) ? 1.0 : 0.0);
  float2 at = float2(p.x / 1179.0, p.y / 2556.0) +
              (corner - 0.5) * max(size / 2556.0, 0.0011) * float2(1.0 / u_ridge.w, 1.0);
  o.position = float4(at.x * 2.0 - 1.0, 1.0 - at.y * 2.0, 0.0, 1.0);
  o.uv = corner * 2.0 - 1.0;
  o.tint = float4(
      (1.0 + (float3(chance(seed + 4u), chance(seed + 5u), chance(seed + 6u)) - 0.5)) * lit,
      alpha);
  return o;
}
float4 ps_main(VOut f) : SV_Target {
  float a = exp(-3.6 * dot(f.uv, f.uv)) * f.tint.a;
  return float4(saturate(f.tint.rgb) * a, a);
}
#else
VOut vs_main(uint id : SV_VertexID) {
  float2 p = float2((float)((id << 1) & 2), (float)(id & 2));
  VOut o;
  o.position = float4(p * 2.0 - 1.0, 0.0, 1.0);
  o.uv = float2(p.x, 1.0 - p.y);
  o.tint = float4(0.0, 0.0, 0.0, 0.0);
  return o;
}
static float erf_of(float x) {
  float x2 = x * x;
  return sign(x) * sqrt(max(0.0, 1.0 - exp(-x2 * (1.2732395 + 0.147 * x2) / (1.0 + 0.147 * x2))));
}
static float glow(float2 p, float2 ext, float mid, float soft) {
  float k = 0.70710678 / soft;
  float reach = ext.x - 0.3 * ext.y;
  return 0.25 * (erf_of((reach - p.x) * k) + erf_of((reach + p.x) * k)) *
         (erf_of((ext.y - (p.y - mid)) * k) + erf_of((ext.y + (p.y - mid)) * k));
}
static float3 spectrum(float t) {
  t = saturate(t);
  float3 blue = float3(0.16, 0.30, 1.0);
  float3 green = float3(0.20, 0.95, 0.55);
  float3 gold = float3(1.0, 0.86, 0.22);
  float3 red = float3(1.0, 0.22, 0.12);
  float3 c = lerp(blue, green, smoothstep(0.0, 0.36, t));
  c = lerp(c, gold, smoothstep(0.30, 0.62, t));
  return lerp(c, red, smoothstep(0.58, 1.0, t));
}
float4 ps_main(VOut f) : SV_Target {
  float st = u_time.y, on = u_time.z;
  float3 light = float3(0.0, 0.0, 0.0);
  float dark = 0.0;
  float wide = u_ridge.w;
  float2 p = float2((f.uv.x - 0.5) * wide, f.uv.y);
  float grow = ca(st, 0.105, 1.0) * on;
  float out_fade = ca(st, 0.15, 0.652) * on;
  float soften = ca(st, 0.25, 1.0) * on;
  float radius = lerp(0.16, u_gain.w, grow);
  float2 centre = float2(0.0, lerp(1.022, 0.746, grow) + radius);
  float2 from = p - centre;
  float d = length(from) - radius;
  float ends = (1.0 - smoothstep(0.62, 0.97, abs(from.x) / radius)) * step(from.y, 0.0);
  float half_width = lerp(0.010, 0.019, soften) * u_more.x;
  float band = exp(-(d / half_width) * (d / half_width)) * ends;
  float halo = 0.30 * exp(-(d / (half_width * 3.2)) * (d / (half_width * 3.2))) * ends;
  float haze = 0.06 * exp(-((d + 0.05) / 0.08) * ((d + 0.05) / 0.08)) * ends;
  float3 hue = spectrum(0.5 + 0.5 * d / half_width);
  light += (hue * (band + halo) * lerp(0.78, 0.52, soften) + haze) * (1.0 - out_fade) * on * u_gain.x;
  float2 sfrom = p - float2(0.0, lerp(1.022, 0.640, ca(st, 0.105, 1.044) * on) + radius + 0.03);
  float sd = length(sfrom) - radius;
  dark += 0.30 * exp(-(sd / 0.07) * (sd / 0.07)) *
          (1.0 - smoothstep(0.75, 1.1, abs(sfrom.x) / radius)) * step(sfrom.y, 0.0) *
          (1.0 - out_fade) * on * u_gain.x;
  float2 hp = float2(p.x / (0.62 * wide),
                     (p.y - lerp(0.702, 0.486, ca(st, 0.26, 1.0) * on)) / 0.105);
  float mound = exp(-1.15 * dot(hp, hp));
  light += spectrum(0.5 + 0.42 * hp.y) * mound * 0.62 * 0.5 * ca(st, 0.105, 1.0) * on *
           (1.0 - ca(st, 0.315, 0.5) * on) * u_gain.x;
  float x = (f.uv.x - 0.5) * 2.0, y = 1.0 - f.uv.y;
  float q = (y - (lerp(-0.18, u_ridge.x, ca(st, 0.105, 1.068) * on) + u_ridge.z * x * x)) / u_ridge.y;
  float bend = -2.0 * q * exp(-q * q) * (1.0 - ca(st, 0.105, 0.46) * on) * on;
  float at = 0.12 + 0.16 * caLoose(st, 0.105, 0.70) * on + 0.035 * ca(st, 0.105, 0.30) * on;
  float rq = (y - (at + 0.030 * x * x)) / 0.085;
  float ripple = -2.0 * rq * exp(-rq * rq) * ca(st, 0.105, 3.0) * on;
  float lean = bend * u_gain.y + ripple * u_gain.z;
  light += (max(lean, 0.0) * float3(1.0, 0.26, 0.10) + max(-lean, 0.0) * float3(0.10, 0.34, 1.0)) * 0.20;
  light = saturate(light * u_time.w);
  float cover = 0.8 * max(light.r, max(light.g, light.b));
  float alpha = saturate(dark * u_time.w);
  alpha = alpha + (1.0 - alpha) * cover;
  float g = saturate(glow(p, float2(0.31 * wide, 0.10), u_glow_at.x, 0.07) * u_glow_lit.x);
  g = g + (1.0 - g) * saturate(glow(p, float2(0.17 * wide, 0.06), u_glow_at.y, 0.04) * u_glow_lit.y);
  g = g + (1.0 - g) * saturate(glow(p, float2(0.55 * wide, 0.11), u_glow_at.z, 0.09) * u_glow_lit.z);
  return float4(light * (1.0 - g) + float3(1.0, 0.984, 0.941) * g, alpha * (1.0 - g) + g);
}
#endif
