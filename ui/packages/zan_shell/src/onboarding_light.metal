// The opening's coloured light, for Metal. Single shader library with two entry-point pairs
// (`vs_p0`/`fs_p0` for the arc/glow/fringes and `vs_p1`/`fs_p1` for instanced motes) so Metal
// compiles the library once and shares it across both pipelines.
#include <metal_stdlib>
using namespace metal;

struct U {
  float4 p0;       // wide, show, radius, inv_radius
  float4 p1;       // centre_y, inv_hw, inv_hw32, arc_color_scale
  float4 p2;       // haze_scale, s_centre_y, s_scale, inv_sheen_x
  float4 p3;       // sheen_y, sheen_scale, ridge_y0, inv_ridge_w
  float4 p4;       // ridge_bow, ridge_scale, ring_at, ring_scale
  float4 glow_at;  // glow_at.xyz, shock_active (1 or 0)
  float4 glow_lit; // glow_lit.xyz, 0
};

struct VOut {
  float4 position [[position]];
  float2 uv;
  float4 tint;
};

struct MoteIn {
  float4 pos_half [[attribute(0)]];
  float4 tint [[attribute(1)]];
};

vertex VOut vs_p1(uint id [[vertex_id]], MoteIn inst [[stage_in]]) {
  float2 corner = float2((id & 1u) ? 1.0 : -1.0, (id >= 2u) ? 1.0 : -1.0);
  VOut o;
  o.position = float4(inst.pos_half.xy + corner * inst.pos_half.zw, 0.0, 1.0);
  o.uv = corner;
  o.tint = inst.tint;
  return o;
}

fragment float4 fs_p1(VOut f [[stage_in]]) {
  float a = exp(-3.6 * dot(f.uv, f.uv)) * f.tint.a;
  return float4(saturate(f.tint.rgb) * a, a);
}

vertex VOut vs_p0(uint id [[vertex_id]]) {
  float2 p = float2((id << 1) & 2, id & 2);
  VOut o;
  o.position = float4(p * 2.0 - 1.0, 0.0, 1.0);
  o.uv = float2(p.x, 1.0 - p.y);
  o.tint = float4(0.0);
  return o;
}

static float erf_of(float x) {
  float x2 = x * x;
  return sign(x) * sqrt(max(0.0, 1.0 - exp(-x2 * (1.2732395 + 0.147 * x2) / (1.0 + 0.147 * x2))));
}

static float glow(float2 p, float reach, float ext_y, float mid, float k) {
  return 0.25 * (erf_of((reach - p.x) * k) + erf_of((reach + p.x) * k)) *
         (erf_of((ext_y - (p.y - mid)) * k) + erf_of((ext_y + (p.y - mid)) * k));
}

static float3 spectrum(float t) {
  t = saturate(t);
  float3 blue = float3(0.16, 0.30, 1.0), green = float3(0.20, 0.95, 0.55), gold = float3(1.0, 0.86, 0.22), red = float3(1.0, 0.22, 0.12);
  float3 c = mix(blue, green, smoothstep(0.0, 0.36, t));
  c = mix(c, gold, smoothstep(0.30, 0.62, t));
  return mix(c, red, smoothstep(0.58, 1.0, t));
}

fragment float4 fs_p0(VOut f [[stage_in]], constant U &u [[buffer(0)]]) {
  float wide = u.p0.x;
  float show = u.p0.y;
  float2 p = float2((f.uv.x - 0.5) * wide, f.uv.y);
  float3 light = float3(0.0);
  float dark = 0.0;
  if (u.glow_at.w > 0.0) {
    float radius = u.p0.z;
    float inv_r = u.p0.w;
    float2 from = float2(p.x, p.y - u.p1.x);
    if (from.y <= 0.0) {
      float ends = 1.0 - smoothstep(0.62, 0.97, abs(from.x) * inv_r);
      if (ends > 0.0) {
        float d = length(from) - radius;
        float d_hw = d * u.p1.y;
        float d_hw32 = d * u.p1.z;
        float d_hz = (d + 0.05) * 12.5;
        float band = exp(-d_hw * d_hw) * ends;
        float halo = 0.30 * exp(-d_hw32 * d_hw32) * ends;
        float haze = 0.06 * exp(-d_hz * d_hz) * ends;
        light += spectrum(0.5 + 0.5 * d_hw) * (band + halo) * u.p1.w + haze * u.p2.x;
      }
    }
    float2 sfrom = float2(p.x, p.y - u.p2.y);
    if (sfrom.y <= 0.0) {
      float sends = 1.0 - smoothstep(0.75, 1.1, abs(sfrom.x) * inv_r);
      if (sends > 0.0) {
        float sd = (length(sfrom) - radius) * (1.0 / 0.07);
        dark += u.p2.z * exp(-sd * sd) * sends;
      }
    }
    if (u.p3.y > 0.0) {
      float2 hp = float2(p.x * u.p2.w, (p.y - u.p3.x) * (1.0 / 0.105));
      float h2 = dot(hp, hp);
      if (h2 < 12.0) {
        light += spectrum(0.5 + 0.42 * hp.y) * exp(-1.15 * h2) * u.p3.y;
      }
    }
    float x = (f.uv.x - 0.5) * 2.0, y = 1.0 - f.uv.y;
    float x2 = x * x;
    float q = (y - (u.p3.z + u.p4.x * x2)) * u.p3.w;
    float bend = (q * q < 14.0) ? (-2.0 * q * exp(-q * q) * u.p4.y) : 0.0;
    float rq = (y - (u.p4.z + 0.030 * x2)) * (1.0 / 0.085);
    float ripple = (rq * rq < 14.0) ? (-2.0 * rq * exp(-rq * rq) * u.p4.w) : 0.0;
    float lean = bend + ripple;
    light += (max(lean, 0.0) * float3(1.0, 0.26, 0.10) + max(-lean, 0.0) * float3(0.10, 0.34, 1.0)) * 0.20;
  }
  light = saturate(light * show);
  float cover = 0.8 * max(light.r, max(light.g, light.b));
  float alpha = saturate(dark * show);
  alpha = alpha + (1.0 - alpha) * cover;
  float g = 0.0;
  if (u.glow_lit.x > 0.0 && abs(p.y - u.glow_at.x) < 0.42) {
    g = saturate(glow(p, 0.31 * wide - 0.03, 0.10, u.glow_at.x, 10.1015254) * u.glow_lit.x);
  }
  if (u.glow_lit.y > 0.0 && abs(p.y - u.glow_at.y) < 0.24) {
    g = g + (1.0 - g) * saturate(glow(p, 0.17 * wide - 0.018, 0.06, u.glow_at.y, 17.6776695) * u.glow_lit.y);
  }
  if (u.glow_lit.z > 0.0 && abs(p.y - u.glow_at.z) < 0.52) {
    g = g + (1.0 - g) * saturate(glow(p, 0.55 * wide - 0.033, 0.11, u.glow_at.z, 7.8567420) * u.glow_lit.z);
  }
  return float4(light * (1.0 - g) + float3(1.0, 0.984, 0.941) * g, alpha * (1.0 - g) + g);
}
