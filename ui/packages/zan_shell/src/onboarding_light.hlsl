// The opening's coloured light, for Direct3D 11 HLSL (vs_4_0 / ps_4_0):
// Frame-constant spring curves and reciprocals are hoisted into cbuffer U on CPU,
// and visible motes are integrated incrementally on CPU and drawn via instanced quads.
cbuffer U : register(b0) {
  float4 u_p0;      // wide, show, radius, inv_radius
  float4 u_p1;      // centre_y, inv_hw, inv_hw32, arc_color_scale
  float4 u_p2;      // haze_scale, s_centre_y, s_scale, inv_sheen_x
  float4 u_p3;      // sheen_y, sheen_scale, ridge_y0, inv_ridge_w
  float4 u_p4;      // ridge_bow, ridge_scale, ring_at, ring_scale
  float4 u_glow_at; // glow_at.xyz, shock_active (1 or 0)
  float4 u_glow_lit;// glow_lit.xyz, 0
};
struct VOut {
  float4 position : SV_Position;
  float2 uv : TEXCOORD0;
  float4 tint : TEXCOORD1;
};
#if PART == 1
struct MoteIn {
  float4 pos_half : ATTR0;
  float4 tint : ATTR1;
};
VOut vs_main(uint id : SV_VertexID, MoteIn inst) {
  float2 corner = float2((id & 1u) ? 1.0 : -1.0, (id >= 2u) ? 1.0 : -1.0);
  VOut o;
  o.position = float4(inst.pos_half.xy + corner * inst.pos_half.zw, 0.0, 1.0);
  o.uv = corner;
  o.tint = inst.tint;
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
static float glow(float2 p, float reach, float ext_y, float mid, float k) {
  return 0.25 * (erf_of((reach - p.x) * k) + erf_of((reach + p.x) * k)) *
         (erf_of((ext_y - (p.y - mid)) * k) + erf_of((ext_y + (p.y - mid)) * k));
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
  float wide = u_p0.x;
  float show = u_p0.y;
  float2 p = float2((f.uv.x - 0.5) * wide, f.uv.y);
  float3 light = float3(0.0, 0.0, 0.0);
  float dark = 0.0;
  if (u_glow_at.w > 0.0) {
    float radius = u_p0.z;
    float inv_r = u_p0.w;
    float2 from = float2(p.x, p.y - u_p1.x);
    if (from.y <= 0.0) {
      float ends = 1.0 - smoothstep(0.62, 0.97, abs(from.x) * inv_r);
      if (ends > 0.0) {
        float d = length(from) - radius;
        float d_hw = d * u_p1.y;
        float d_hw32 = d * u_p1.z;
        float d_hz = (d + 0.05) * 12.5;
        float band = exp(-d_hw * d_hw) * ends;
        float halo = 0.30 * exp(-d_hw32 * d_hw32) * ends;
        float haze = 0.06 * exp(-d_hz * d_hz) * ends;
        light += spectrum(0.5 + 0.5 * d_hw) * (band + halo) * u_p1.w + haze * u_p2.x;
      }
    }
    float2 sfrom = float2(p.x, p.y - u_p2.y);
    if (sfrom.y <= 0.0) {
      float sends = 1.0 - smoothstep(0.75, 1.1, abs(sfrom.x) * inv_r);
      if (sends > 0.0) {
        float sd = (length(sfrom) - radius) * (1.0 / 0.07);
        dark += u_p2.z * exp(-sd * sd) * sends;
      }
    }
    if (u_p3.y > 0.0) {
      float2 hp = float2(p.x * u_p2.w, (p.y - u_p3.x) * (1.0 / 0.105));
      float h2 = dot(hp, hp);
      if (h2 < 12.0) {
        light += spectrum(0.5 + 0.42 * hp.y) * exp(-1.15 * h2) * u_p3.y;
      }
    }
    float x = (f.uv.x - 0.5) * 2.0, y = 1.0 - f.uv.y;
    float x2 = x * x;
    float q = (y - (u_p3.z + u_p4.x * x2)) * u_p3.w;
    float bend = (q * q < 14.0) ? (-2.0 * q * exp(-q * q) * u_p4.y) : 0.0;
    float rq = (y - (u_p4.z + 0.030 * x2)) * (1.0 / 0.085);
    float ripple = (rq * rq < 14.0) ? (-2.0 * rq * exp(-rq * rq) * u_p4.w) : 0.0;
    float lean = bend + ripple;
    light += (max(lean, 0.0) * float3(1.0, 0.26, 0.10) + max(-lean, 0.0) * float3(0.10, 0.34, 1.0)) * 0.20;
  }
  light = saturate(light * show);
  float cover = 0.8 * max(light.r, max(light.g, light.b));
  float alpha = saturate(dark * show);
  alpha = alpha + (1.0 - alpha) * cover;
  float g = 0.0;
  if (u_glow_lit.x > 0.0 && abs(p.y - u_glow_at.x) < 0.42) {
    g = saturate(glow(p, 0.31 * wide - 0.03, 0.10, u_glow_at.x, 10.1015254) * u_glow_lit.x);
  }
  if (u_glow_lit.y > 0.0 && abs(p.y - u_glow_at.y) < 0.24) {
    g = g + (1.0 - g) * saturate(glow(p, 0.17 * wide - 0.018, 0.06, u_glow_at.y, 17.6776695) * u_glow_lit.y);
  }
  if (u_glow_lit.z > 0.0 && abs(p.y - u_glow_at.z) < 0.52) {
    g = g + (1.0 - g) * saturate(glow(p, 0.55 * wide - 0.033, 0.11, u_glow_at.z, 7.8567420) * u_glow_lit.z);
  }
  return float4(light * (1.0 - g) + float3(1.0, 0.984, 0.941) * g, alpha * (1.0 - g) + g);
}
#endif
