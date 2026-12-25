// The sunset cat of the site (site/public/cat.js), for Direct3D 11 HLSL (vs_4_0 / ps_4_0):
// Strict #if PART dead-code isolation, CPU-precomputed 3x3 head rotation matrix, Index16 meshes
// for P0/P2/P3/P4/P5, and PART 7 premul-alpha layer composite blit for two-layer temporal caching.
static const float pi = 3.14159265;
static const float halfWidth = 1.18;
static const float topY = 1.6775;
static const float3 eyeCenter = float3(0.344, 0.178, 0.641);

cbuffer U : register(b0) {
  float4 u_pose_pet;      // tilt, turn, lift; pet
  float4 u_stroke;        // fingertip xy, displacement since the coat last caught up
  float4 u_ears_sway;     // ears; sway
  float4 u_shift_tilt;    // head shift; the tilt of the rim under each paw
  float4 u_paw[2];        // wrist xy, reach and uncurl
  float4 u_mood_lids;     // curiosity, focus; the two eyelids
  float4 u_look_entrance; // look; head rise and extra lift to clear the ledge
  float4 u_frame;         // vertical scale, ledge height, overhang_scale / blit dy, blit clip_enabled
  float4 u_rot0;          // R[0].xyz, cos(pose.x)
  float4 u_rot1;          // R[1].xyz, sin(pose.x)
  float4 u_rot2;          // R[2].xyz, 0
  float4 u_eye_w;         // eyeCenterWorldL.xy, eyeCenterWorldR.xy
};

#if PART == 7
Texture2D<float4> g_tex : register(t0);
SamplerState g_samp : register(s0);
struct BlitVOut {
  float4 position : SV_Position;
  float2 uv : TEXCOORD0;
  float clearance : SV_ClipDistance0;
};
BlitVOut vs_main(uint vid : SV_VertexID) {
  static const float2 corners[6] = {
    float2(0.0, 0.0), float2(1.0, 0.0), float2(0.0, 1.0),
    float2(0.0, 1.0), float2(1.0, 0.0), float2(1.0, 1.0)
  };
  float2 c = corners[vid];
  float ndc_x = c.x * 2.0 - 1.0;
  float ndc_y = 1.0 - c.y * 2.0;
  float y_world = topY + (ndc_y - 1.0) / u_frame.x;
  BlitVOut o;
  o.position = float4(ndc_x, ndc_y, 0.5, 1.0);
  o.uv = float2(c.x, c.y + 0.5 * u_frame.z * u_frame.x);
  o.clearance = u_frame.w > 0.5 ? (y_world - u_frame.y) : 1.0;
  return o;
}
float4 ps_main(BlitVOut f) : SV_Target {
  if (f.uv.y < 0.0 || f.uv.y > 1.0) return float4(0.0, 0.0, 0.0, 0.0);
  return g_tex.Sample(g_samp, f.uv);
}

#elif PART == 6
struct VOut {
  float4 position : SV_Position;
  float2 local_xy : TEXCOORD0;
};
VOut vs_main(uint vid : SV_VertexID) {
  static const uint corner[6] = {0u, 1u, 2u, 2u, 1u, 3u};
  uint v = corner[vid % 6u];
  float x = (v / 2u == 0u ? -1.0 : 1.0) * halfWidth;
  float y = u_frame.y - 0.245 * (float)(v % 2u);
  VOut o;
  o.position = float4(x / halfWidth, 1.0 + (y - topY) * u_frame.x, 0.95, 1.0);
  o.local_xy = float2(x, y);
  return o;
}
static float contactShadow(float2 local_xy, float2 entrance, float4 paw, float tilt) {
  float2 d = local_xy - paw.xy - float2(0.0, entrance.x + entrance.y);
  d.y -= tilt * d.x;
  float x = d.x / 0.25;
  float crease = (abs(d.x) - step(0.075, abs(d.x)) * 0.15) / 0.030;
  float height = 0.019 - 0.007 * sign(paw.x) - 0.078 * sqrt(max(0.0, 1.0 - x * x * 0.72)) +
                 0.011 / (1.0 + crease * crease);
  float2 foot = float2(max(0.0, abs(d.x) - 0.180) / 0.066, (d.y - 1.15 * height) / 0.020);
  d = (d - float2(0.003, -0.026)) / float2(0.30, 0.105);
  return (0.59 * exp(-dot(foot, foot)) + 0.36 * exp(-2.1 * dot(d, d))) *
         (1.0 - smoothstep(0.02, 0.34, paw.z));
}
float4 ps_main(VOut f) : SV_Target {
  float2 entrance = u_look_entrance.zw;
  float cast = max(contactShadow(f.local_xy, entrance, u_paw[0], u_shift_tilt.z),
                   contactShadow(f.local_xy, entrance, u_paw[1], u_shift_tilt.w));
  float a = min(0.94, cast) * smoothstep(-0.067, -0.027, entrance.x);
  return float4(float3(0.055, 0.026, 0.039) * a, a);
}

#else

struct VOut {
  float4 position : SV_Position;
  float3 normal : TEXCOORD0;
  float3 local : TEXCOORD1;
  float2 eyelid : TEXCOORD2;
  float strand : TEXCOORD3;
  float innerEar : TEXCOORD4;
  float shade : TEXCOORD5;
  float backlight : TEXCOORD6;
  float clearance : SV_ClipDistance0;
  nointerpolation int piece : TEXCOORD8;
};

#if PART == 0 || PART == 1 || PART == 2 || PART == 5
static float3 toWorldFast(float3 p) {
  return float3(dot(u_rot0.xyz, p), dot(u_rot1.xyz, p), dot(u_rot2.xyz, p));
}
static float2 rotPoseX(float2 v) {
  return float2(u_rot0.w * v.x - u_rot1.w * v.y, u_rot1.w * v.x + u_rot0.w * v.y);
}
static float2 rotNegPoseX(float2 v) {
  return float2(u_rot0.w * v.x + u_rot1.w * v.y, -u_rot1.w * v.x + u_rot0.w * v.y);
}
static float lidHeight(float x) {
  return 0.245 - 0.3 * x * x + 0.09 * x;
}
static float pawShadow(float2 p, float2 wrist) {
  float2 d = p - wrist - float2(0.03, -0.025);
  return smoothstep(0.15, 0.41, length(d));
}
#endif

#if PART == 1 || PART == 3 || PART == 4 || PART == 5
static float2 rot(float a, float2 v) {
  float c = cos(a), s = sin(a);
  return float2(c * v.x - s * v.y, s * v.x + c * v.y);
}
#endif

#if PART == 1 || PART == 4 || PART == 5
static float3 random3(float id) {
  float3 p = frac(id * float3(0.1031, 0.11369, 0.13787));
  p += dot(p, p.yxz + 19.19);
  return frac((p.xxy + p.yxx) * p.zyx);
}
#endif

#if PART == 0 || PART == 1 || PART == 5
static void sculpt(float2 uv, float2 ears, out float3 p, out float3 n, out float ear, out float innerEar) {
  float2 s = sin(uv), c = cos(uv);
  p = float3(s.x * c.y, 0.81 * c.x * c.y, 0.74 * s.y);
  float side = sign(uv.x);
  float flick = side < 0.0 ? ears.x : ears.y;
  float3 tip = float3(side * (0.066 + flick), 0.58 - 0.4 * flick, -0.05);
  float2 span = float2(0.48, 0.56);
  float2 d = float2(abs(uv.x) - 0.72, uv.y) / span;
  float h = max(0.0, 1.0 - dot(d, d));
  ear = h * h * (1.86 - 0.86 * h);
  p += tip * ear;
  float2 slope = -2.0 * d / span * h * (3.72 - 2.58 * h);
  float3 da = float3(c.x * c.y, -0.81 * s.x * c.y, 0.0) + tip * slope.x * side;
  float3 db = float3(-s.x * s.y, -0.81 * c.x * s.y, 0.74 * c.y) + tip * slope.y;
  float2 hollow = float2(0.23, 0.16);
  float2 v = float2(abs(uv.x) - 0.73, uv.y - 0.325) / hollow;
  float cup = max(0.0, 1.0 - dot(v, v));
  innerEar = cup * cup;
  p.z -= 0.11 * innerEar;
  da.z += 0.44 * cup * v.x * side / hollow.x;
  db.z += 0.44 * cup * v.y / hollow.y;
  n = abs(uv.y) > 1.56 ? float3(0.0, 0.0, sign(uv.y)) : normalize(cross(db, da));
}
#endif

#if PART == 1 || PART == 5
static float3 comb(float3 p, float3 n, float ear, float3 jitter) {
  float2 flow = float2(3.0 * p.x, 4.0 * (p.y - 0.24) - 1.65 * abs(p.x));
  float2 tuft = float2(3.0 * (0.79 * sign(p.x) - p.x), 1.0);
  flow = lerp(normalize(flow), tuft, smoothstep(0.025, 0.46, ear));
  float wave = sin(dot(p, float3(22.0, 16.0, 11.0))) + 0.7 * sin(dot(p, float3(47.0, -32.0, 23.0)));
  float lock = sin(dot(p, float3(96.0, 67.0, -58.0)) + 1.4 * wave);
  flow = rot(0.20 * wave + 0.18 * lock + 0.54 * (jitter.x - 0.5), flow);
  float3 brush = float3(flow, -0.44);
  float3 tangent = brush - dot(brush, n) * n;
  return tangent + n * (0.31 + 0.27 * jitter.y + 0.14 * lock);
}
#endif

#if PART == 3 || PART == 4
struct S {
  float3 normal, local, nap, surface;
  float strand, shade, backlight, pile, overhang;
};
static float folded(float open) { return 1.0 - smoothstep(0.035, 0.86, open); }
static float tucked(float open) { return 1.0 - smoothstep(0.07, 0.62, open); }
static void foldToes(inout S g, inout float3 p, float fold, float side, float lift, float rest) {
  float x = p.x + side * 0.002;
  float seam = abs(x) < 0.066 ? 0.0 : sign(x) * 0.131;
  float d = x - seam * (1.0 - 0.32 * p.y);
  float q = d / 0.031;
  float valley = 1.0 / (1.0 + q * q);
  float tip = 1.0 - smoothstep(-0.04, 0.073, p.y);
  float split = fold * tip * valley;
  float2 cut = float2(0.011, -0.050);
  g.normal.x += 2.0 * q * valley * split * dot(g.normal.yz, cut) / 0.031;
  p.yz += cut * split;
  p.y += 0.045 * fold - (0.026 + 0.007 * side) * rest + 0.112 * lift;
  p.z += 0.067 * fold + 0.075 * lift * g.local.y;
  g.shade *= 1.0 - 0.85 * fold * tip / (1.0 + d * d * 14000.0);
  g.nap = lerp(g.nap, float3(3.3 * x - 0.32 * split * q, -1.12, 0.45), fold);
  g.pile *= 1.0 - fold * (0.15 + 0.60 * tip + 0.13 * smoothstep(0.64, 0.99, abs(g.local.x)));
}
static float3 pawSurface(inout S g, float2 uv, int index, int hand) {
  float4 paw = hand == 0 ? u_paw[0] : u_paw[1];
  float side = hand == 0 ? -1.0 : 1.0;
  float reach = clamp(paw.z, 0.0, 1.0);
  float open = clamp(paw.w, 0.0, 1.0);
  float fold = folded(open);
  g.overhang = index == 1 ? fold : (float)(index >= 2 && index != 6);
  float size = 1.15 + 0.02 * reach;
  float roll = (side * 0.79 - paw.x) * 0.84 + side * 0.26 * reach;
  roll += (hand == 0 ? u_shift_tilt.z : u_shift_tilt.w) * (1.0 - smoothstep(0.0, 0.85, reach));
  float turn = side * (0.05 + 0.29 * reach);
  float flip = 0.79 - 0.63 * open;
  float3 heel = float3(0.0, 0.025, 0.064 + 0.092 * smoothstep(0.025, 0.61, open));
  float3 heelRadius = float3(0.097, 0.076, 0.039);
  float3 bean = float3(0.039, 0.047, 0.026);
  float2 axis = rot(roll, float2(0.0, 1.0));
  float3 wrist = float3(paw.xy, 1.0 + 0.07 * reach);
  float angle = 2.0 * pi * uv.x;
  float3 palm = float3(0.218 + 0.013 * open, 0.197 + 0.04 * open, 0.154 + 0.012 * open);
  g.nap = float3(0.0, 1.0, 0.0);
  g.pile = 1.0;
  if (index <= 1) {
    float lift = fold * smoothstep(0.0, 0.68, open);
    float rest = fold * (1.0 - smoothstep(0.0, 0.85, reach));
    float3 radius = palm;
    float lat = index == 0 ? 0.0 : (uv.y * 2.0 - 1.0) * pi * 0.5;
    if (index == 1) {
      angle = lerp(-0.58, pi + 0.58, uv.x);
      radius = lerp(palm, float3(0.215, 0.15 + 0.032 * rest, 0.175), fold);
      radius.y -= 0.112 * lift;
    }
    g.local = float3(cos(angle) * cos(lat), sin(lat), sin(angle) * cos(lat));
    float2 slope = float2(0.0, 0.0);
    float height = palm.y * g.local.y;
    if (index == 0) {
      float t = uv.y;
      float2 base = float2(side * 0.78, -0.59);
      float2 bend = paw.xy - axis * 0.205;
      float2 a = lerp(base, bend, t), b = lerp(bend, paw.xy, t);
      wrist.xy = lerp(a, b, t);
      axis = normalize(b - a);
      float2 foreleg = float2(0.25, 0.19);
      float along = smoothstep(0.0, 1.0, t);
      float2 wristRadius = palm.xz * (1.0 - 0.09 * fold);
      radius.xz = lerp(foreleg, wristRadius, along);
      slope = (wristRadius - foreleg) * 3.0 * t * (1.0 - t) * size / length(b - a);
      height = -length(wrist.xy - paw.xy) / size;
      turn *= along;
    }
    float3 v = g.local * radius;
    g.normal = g.local / radius;
    if (index == 1 && g.local.y < 0.0) {
      float pressure = 0.62 * rest;
      radius.y = lerp(radius.y, 0.078, rest);
      v.y = radius.y * g.local.y;
      v.xz *= sqrt(1.0 + pressure * g.local.y * g.local.y);
      g.normal.xz = v.xz / (radius.xz * radius.xz);
      g.normal.y = g.local.y * (1.0 - pressure + 2.0 * pressure * g.local.y * g.local.y) / radius.y;
    }
    g.normal.y -= dot(g.local.xz * slope, g.normal.xz);
    g.normal = normalize(g.normal);
    float rim = length(float2(v.x, height - rot(flip, heel.yz).x) / heelRadius.xy);
    float touch = smoothstep(0.13, 0.43, open) * smoothstep(0.1, 0.63, g.local.z);
    g.local.y = height / palm.y;
    g.shade = 1.0 - 0.27 * touch * (1.0 - smoothstep(0.85, 1.35, rim));
    g.pile *= 1.0 - touch * (1.0 - smoothstep(0.76, 1.32, rim));
    g.nap.x = 2.6 * v.x;
    g.nap.y *= 1.0 - 0.72 * touch * (1.0 - smoothstep(1.0, 1.47, rim));
    g.pile *= 1.0 - 0.52 * smoothstep(0.6, 1.0, g.local.y) * open;
    g.backlight = 0.74;
    if (index == 1 && fold > 0.0) {
      foldToes(g, v, fold, side, lift, rest);
      g.normal = normalize(g.normal);
      g.backlight *= 1.0 - fold * (1.0 - smoothstep(-0.38, 0.86, g.local.y));
    }
    v.xz = rot(turn, v.xz); g.normal.xz = rot(turn, g.normal.xz); g.nap.xz = rot(turn, g.nap.xz);
    v.xy = float2(axis.y * v.x + axis.x * v.y, axis.y * v.y - axis.x * v.x);
    g.normal.xy = float2(axis.y * g.normal.x + axis.x * g.normal.y, axis.y * g.normal.y - axis.x * g.normal.x);
    g.surface = g.normal;
    g.nap.xy = float2(axis.y * g.nap.x + axis.x * g.nap.y, axis.y * g.nap.y - axis.x * g.nap.x);
    return wrist + size * v;
  } else {
    float lat = (uv.y - 0.5) * pi;
    g.local = float3(cos(angle) * cos(lat), sin(angle) * cos(lat), sin(lat));
    bool pad = index > 5;
    int toe = (int)(((uint)(index - 1)) % 5u);
    float3 radii = heelRadius; float3 offset = heel;
    float fan = 0.0, curl = 0.0, padLift = 0.0, bank = 0.0, tuck = 0.0;
    if (toe > 0) {
      float digit = (float)toe - 2.5; float outer = abs(digit) - 0.5; float spread = digit * side;
      radii = pad ? bean : float3(0.084 + 0.012 * open, 0.087 + 0.01 * open, 0.087);
      float scale = 1.0 - 0.059 * outer - 0.015 * spread; radii *= scale;
      offset = float3(digit * (0.08 - 0.005 * open), 0.154 - 0.037 * outer, 0.053 + 0.031 * open);
      offset.y -= (0.024 + 0.012 * outer) * open + 0.009 * sign(spread) * reach;
      offset.z -= (0.008 * outer + 0.005 * spread) * open;
      fan = -digit * (0.09 + 0.4 * open);
      offset.xy += rot(fan, float2(0.0, 0.076 * open));
      curl = lerp(1.65 + 0.11 * outer + 0.055 * spread, 0.064 + 0.12 * outer + 0.04 * spread, open);
      bank = -digit * (0.047 + 0.088 * outer) * open;
      tuck = 0.078 - 0.044 * outer; padLift = 0.079 * scale;
    }
    float3 v = g.local * radii;
    g.normal = normalize(g.local / radii);
    if (index == 6) {
      float2 q = g.local.xy; float x = q.x * q.x, y = q.y * q.y;
      float s = 1.0 + 0.064 * q.y * (y - 3.0 * x) - 0.048 * q.y * (y * y - 10.0 * x * y + 5.0 * x * x);
      float2 ds = 0.064 * float2(-6.0 * q.x * q.y, 3.0 * (y - x)) -
                  0.048 * float2(20.0 * q.x * q.y * (x - y), 5.0 * (x * x - 6.0 * x * y + y * y));
      v.xy *= s;
      g.normal = normalize(float3((q - ds * dot(q, q) / (s + dot(q, ds))) / s, g.local.z) / radii);
      float cleft = 0.01 * exp(-1350.0 * v.x * v.x) * max(0.0, v.y / 0.076);
      v.y -= cleft; g.normal.x -= 2700.0 * v.x * cleft * g.normal.y;
    } else if (pad) {
      v.x *= 1.0 - 0.07 * g.local.y; g.normal.y += 0.057 * g.local.x * g.normal.x;
      v.y -= 0.014 * open; v.z += padLift;
    } else {
      float base = max(-g.local.y, 0.0);
      v.x *= 1.0 + 0.16 * base * base * open;
      g.normal.y += 0.32 * base * g.local.x * g.normal.x * open;
      float rim = length((v.xy + float2(0.0, 0.014 * open)) / (bean.xy * radii.z / 0.087));
      float front = smoothstep(0.18, 0.54, g.local.z);
      g.pile *= 1.0 - front * (1.0 - smoothstep(0.71, 1.28, rim));
      g.nap.xy = lerp(g.nap.xy, g.local.xy, 0.83 * front * (1.0 - smoothstep(1.17, 1.67, rim)));
      g.shade = 1.0 - 0.23 * front * (1.0 - smoothstep(0.88, 1.4, rim));
    }
#if PART == 4
    if (pad) {
      float2 rim = normalize(g.normal.xy);
      v.xy += rim * 0.004; v.z -= 0.007;
      g.nap = float3(-rim * (0.44 + 0.12 * rim.y), 1.0);
      g.normal = normalize(float3(-rim * 0.28, 1.0));
      g.shade = 0.96;
    }
#endif
    v.xz = rot(bank, v.xz); g.normal.xz = rot(bank, g.normal.xz); g.nap.xz = rot(bank, g.nap.xz);
    v.yz = rot(curl, v.yz); g.normal.yz = rot(curl, g.normal.yz); g.nap.yz = rot(curl, g.nap.yz);
    v.xy = rot(fan, v.xy);  g.normal.xy = rot(fan, g.normal.xy);  g.nap.xy = rot(fan, g.nap.xy);
    v += offset;
    v.yz = rot(flip, v.yz);
    if (toe > 0) v.yz += float2(-tuck, 0.017) * (1.0 - open);
    g.normal.yz = rot(flip, g.normal.yz); g.surface = normalize(g.normal); g.nap.yz = rot(flip, g.nap.yz);
    if (!pad) {
      g.backlight = (0.09 + 0.7 * open) * smoothstep(-0.45, 0.48, g.local.y);
      float3 q = v / palm; float3 gradient = q / palm;
      float gap = (dot(q, q) - 1.0) / max(0.01, 2.0 * length(gradient));
      float root = max(1.0 - smoothstep(-0.03, 0.089, gap), smoothstep(0.08, 0.78, -g.local.y)) * open;
      float3 up = normalize(gradient);
      float blend = clamp(0.048 - gap, 0.0, 0.086);
      v += up * (open * blend * blend / (4.0 * 0.048));
      g.normal = normalize(lerp(g.normal, up, root));
      g.nap = lerp(g.nap, float3(2.6 * v.x, 1.0, 0.0), root * 0.8);
      float crown = smoothstep(0.13, 0.94, g.local.y);
      g.pile *= 1.0 - 0.24 * smoothstep(0.42, 0.94, abs(g.local.x));
      g.nap *= 1.0 - 0.56 * crown; g.pile *= 1.0 - 0.28 * crown;
      g.shade = lerp(g.shade, 1.0, root);
      float joined = (1.0 - smoothstep(0.50, 0.93, open)) * smoothstep(0.13, 0.68, g.local.y);
      g.normal = normalize(lerp(g.normal, up, 0.62 * joined));
      g.nap = lerp(g.nap, float3(1.6 * v.x, -0.83, 0.52), joined);
      g.pile += 0.4 * joined;
    }
    float hidden = tucked(open);
    v = lerp(v, v * float3(0.8, 0.65, 0.46) + float3(0.0, 0.037, 0.04), hidden);
    g.pile *= 1.0 - hidden;
    v.xz = rot(turn, v.xz); g.normal.xz = rot(turn, g.normal.xz); g.surface.xz = rot(turn, g.surface.xz); g.nap.xz = rot(turn, g.nap.xz);
    v.xy = rot(roll, v.xy); g.normal.xy = rot(roll, g.normal.xy); g.surface.xy = rot(roll, g.surface.xy); g.nap.xy = rot(roll, g.nap.xy);
    return wrist + size * v;
  }
}
#endif

VOut vs_main(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
  VOut o = (VOut)0;
  float2 entrance = u_look_entrance.zw;
  float scaleY = u_frame.x;
  float ledge = u_frame.y;
  float3 p = float3(0.0, 0.0, 0.0);

#if PART == 3
  int piece = (int)(iid / 2u);
  int hand = (int)(iid % 2u);
  float2 uv = float2((float)(vid % 25u) / 24.0, (float)(vid / 25u) / 12.0);
  S g = (S)0; g.normal = float3(0,0,1); g.nap = float3(0,1,0); g.surface = float3(0,0,1); g.shade = 1.0; g.pile = 1.0;
  p = pawSurface(g, uv, piece, hand);
  p.y += entrance.x + entrance.y;
  o.position = float4(p.x / halfWidth, 1.0 + (p.y - topY) * scaleY, 0.5 - p.z * 0.31, 1.0);
  o.normal = g.normal; o.local = g.local; o.shade = g.shade; o.backlight = g.backlight;
  o.clearance = p.y - ledge + g.overhang * u_frame.z;
  o.piece = piece;
  return o;

#elif PART == 4
  uint id = iid / 2u;
  uint pieceU = id % 12u;
  int piece = (int)pieceU;
  if (pieceU >= 10u) {
    uint sub = (id / 12u) % 6u;
    piece = 6 + (sub > 1u ? (int)(sub - 1u) : 0);
  } else if (pieceU > 5u) {
    piece = (int)(pieceU % 2u);
  }
  float3 seed = random3((float)id);
  float open = (iid % 2u == 0u) ? u_paw[0].w : u_paw[1].w;
  if (piece >= 2 && frac((float)id * 0.618034) < tucked(open)) piece = 1;
  float2 uv = seed.xy;
  if (piece == 0) uv.y = sqrt(uv.y);
  else if (piece == 1) uv.y = 0.5 + asin(lerp(uv.y, 2.0 * uv.y - 1.0, folded(open))) / pi;
  else if (piece >= 6) uv.y = 0.47 + 0.145 * uv.y;
  else uv.y = acos(1.0 - 2.0 * uv.y) / pi;
  S g = (S)0; g.normal = float3(0,0,1); g.nap = float3(0,1,0); g.surface = float3(0,0,1); g.shade = 1.0; g.pile = 1.0;
  p = pawSurface(g, uv, piece, (int)(iid % 2u));
  if (g.surface.z < -0.35 || p.y + entrance.x + entrance.y + g.overhang * u_frame.z < ledge - 0.12) {
    o.position = float4(2.0, 2.0, 2.0, 1.0); o.clearance = -1.0; return o;
  }
  float3 jitter = random3((float)id + 32768.0);
  float wave = sin(dot(g.local, float3(8.0, 6.0, -5.0)));
  float lock = sin(dot(g.local, float3(18.0, -11.0, -9.0)) + 1.8 * wave);
  float guard = pow(max(seed.z, 0.0), 4.0);
  float t = (float)(vid >> 1u) * 0.5;
  float3 brush = g.nap;
  brush.xy = rot(0.23 * wave + 0.21 * lock + 0.64 * (jitter.x - 0.5), brush.xy);
  float3 growth = brush + g.surface * (0.38 + 0.31 * jitter.y + 0.085 * lock - dot(brush, g.surface));
  float crest = piece == 1 ? smoothstep(0.70, 0.99, g.local.y) * folded(open) : 0.0;
  growth.xy += float2(0.21 * lock, -0.25 + 0.19 * crest) * t * (0.42 + guard);
  float len = g.pile * (0.031 + 0.058 * guard);
  if (piece >= 6) {
    growth = brush;
    growth.xy += 0.31 * (jitter.xy - 0.5) * t;
    len = 0.009 + 0.017 * seed.z;
  }
  float2 width = normalize(float2(-growth.y, growth.x)) * (piece >= 6 ? 0.00085 : lerp(0.00172, 0.00099, guard));
  p += growth * (len * t);
  p.xy += ((vid & 1u) == 0u ? width : -width) * (1.0 - t);
  p.y += entrance.x + entrance.y;
  o.position = float4(p.x / halfWidth, 1.0 + (p.y - topY) * scaleY, 0.5 - p.z * 0.31, 1.0);
  o.normal = normalize(g.normal + growth * (0.18 * guard + 0.11 * (jitter.z - 0.5)));
  o.local = g.local;
  o.strand = (jitter.z - 0.5) * 0.6 - 0.29 + t * (0.84 + 0.36 * guard) + 0.09 * wave;
  o.shade = g.shade; o.backlight = g.backlight;
  o.clearance = p.y - ledge + g.overhang * u_frame.z;
  o.piece = piece;
  return o;

#elif PART == 2
  int piece = (int)iid;
  float angle = (float)(vid % 49u) * pi / 24.0;
  float lat = (float)(vid / 49u) * pi / 24.0 - pi * 0.5;
  float3 loc = float3(cos(angle) * cos(lat), sin(angle) * cos(lat), sin(lat));
  float3 radii = float3(0.34, 0.321, 0.252);
  float3 center = eyeCenter;
  if (piece == 0) center.x = -center.x;
  float3 offset = toWorldFast(loc * radii);
  p = toWorldFast(center) + offset;
  float3 norm = toWorldFast(loc / radii);
  loc.xy = rotNegPoseX(offset.xy) / radii.xy;
  p.xy += u_shift_tilt.xy;
  float shade = min(pawShadow(p.xy, u_paw[0].xy), pawShadow(p.xy, u_paw[1].xy));
  p.y += entrance.x;
  o.position = float4(p.x / halfWidth, 1.0 + (p.y - topY) * scaleY, 0.5 - p.z * 0.31, 1.0);
  o.normal = norm; o.local = loc; o.shade = shade;
  o.clearance = p.y - ledge;
  o.piece = piece;
  return o;

#else
#if PART == 0
  float2 uv = float2((float)(vid % 97u) / 48.0 - 1.0, (float)(vid / 97u) / 48.0 - 0.5) * pi;
#else
#if PART == 5
  uint root = iid + 200000u;
#else
  uint root = vid / 3u;
#endif
  float id = (float)root;
  float3 seed = random3(id);
  float2 uv = float2((seed.x - 0.5) * 4.4, seed.y * 1.87 - 0.4);
  if (root % 4u == 0u) {
    uv = float2(0.72 + (seed.x - 0.5) * 0.92, seed.y * 0.91 - 0.36);
    if (root % 8u == 0u) uv.x = -uv.x;
  }
#endif
  float3 loc, n;
  float ear, innerEar;
  sculpt(uv, u_ears_sway.xy, loc, n, ear, innerEar);
  float3 norm = toWorldFast(n);
  p = toWorldFast(loc);
#if PART != 0
  if (norm.z < -0.32 || p.y + u_shift_tilt.y + entrance.x < ledge - 0.14) {
    o.position = float4(2.0, 2.0, 2.0, 1.0); o.clearance = -1.0; return o;
  }
#endif
  float2 lids = u_mood_lids.zw;
  float shut = loc.x < 0.0 ? lids.x : lids.y;
  float lid = 0.0;
  float2 eyelid = float2(0.0, 0.0);
  if (shut > 0.0 && loc.z > 0.0) {
    float side = loc.x < 0.0 ? -1.0 : 1.0;
    float2 eyeXY = loc.x < 0.0 ? u_eye_w.xy : u_eye_w.zw;
    float2 dv = rotNegPoseX(p.xy - eyeXY) / float2(0.34, 0.321);
    dv.y -= lidHeight(side * dv.x) * shut;
    lid = shut * smoothstep(0.01, 0.15, abs(loc.x)) * (1.0 - smoothstep(0.02, 1.1, dot(dv, dv)));
    float cheek = lid * exp(-6.0 * (dv.y + 0.34) * (dv.y + 0.34));
    float fold = lid * exp(-87.0 * dv.y * dv.y);
    p.z += 0.086 * lid + 0.056 * cheek - 0.023 * fold;
    float2 slope = lid * dv * float2(0.9, 0.86);
    slope.y += 2.15 * cheek * (dv.y + 0.34) - 12.0 * dv.y * fold;
    norm = normalize(norm + float3(rotPoseX(slope), 0.0));
    eyelid = float2(lid, dv.y);
  }
  float pet = u_pose_pet.w;
  float pressure = 0.0;
  float2 brush = float2(0.0, 0.0);
  if (pet > 0.0) {
    float2 d = p.xy - u_stroke.xy;
    float2 trail = u_stroke.zw;
    float along = clamp(-dot(d, trail) / (0.001 + dot(trail, trail)), 0.0, 1.0);
    float2 r = (d + trail * along) * float2(3.45, 4.0);
    float falloff = max(0.0, 1.0 - dot(r, r));
    float weight = pet * (1.0 - 0.57 * along) * falloff;
    pressure = weight * falloff;
    p -= norm * (0.046 * pressure);
    norm = normalize(norm - float3(0.63 * weight * r, 0.0));
    brush = (1.25 * r + 5.6 * trail - float2(0.0, 0.19)) * weight;
  }
  float strand = 0.0;
#if PART != 0
  float3 jitter = random3(id + 8192.0);
  float3 growth = toWorldFast(comb(loc, n, ear, jitter));
  float socket = length(float3(abs(loc.x), loc.yz) - eyeCenter);
#if PART == 5
  float guard = 0.82 + 0.6 * seed.z;
  uint corner = vid;
  float t = (float)(corner >> 1u) * 0.5;
#else
  float guard = seed.z * seed.z * seed.z;
  uint corner = vid % 3u;
  float t = (float)(corner >> 1u);
#endif
  float hairLength = (0.026 + 0.064 * guard) * max(smoothstep(0.315, 0.408, socket), 0.75 * lid) * (1.0 - 0.36 * innerEar);
  if (lid > 0.0) {
    float2 fan = float2(0.8 * sign(loc.x), -0.06 + 0.74 * (jitter.y - 0.5));
    growth.xy = lerp(growth.xy, fan, 0.74 * lid);
    growth += norm * max(0.0, 0.34 - dot(norm, growth));
  }
  float2 sway = u_ears_sway.zw;
  float2 drag = float2(sway.x * (0.55 + p.y), sway.y - sway.x * p.x) * ((0.22 + 0.78 * guard) * (0.72 + 0.52 * jitter.x));
#if PART == 5
  drag += float2((jitter.y - 0.5) * 0.47, -0.19);
#endif
  growth.xy += drag * t;
  if (pressure > 0.0) {
    growth.xy = growth.xy * (1.0 - 0.36 * pressure) + brush * (0.66 + 0.34 * t);
    float loft = 0.28 + 0.22 * jitter.y - 0.14 * pressure;
    growth += norm * max(0.0, loft - dot(norm, growth));
  }
  float2 width = normalize(float2(-growth.y, growth.x)) * lerp(0.00188, 0.00108, min(guard, 1.0));
  p += growth * (hairLength * t);
  p.xy += ((corner & 1u) == 0u ? width : -width) * (1.0 - t);
  strand = (jitter.z - 0.5) * 0.75 - 0.5 + t * (0.98 + guard * 0.25);
  norm = normalize(norm + growth * (0.28 * guard + 0.12 * (jitter.z - 0.5)));
#endif
  strand -= 0.24 * pressure;
  p.xy += u_shift_tilt.xy;
  float shade = min(pawShadow(p.xy, u_paw[0].xy), pawShadow(p.xy, u_paw[1].xy));
  p.y += entrance.x;
  o.position = float4(p.x / halfWidth, 1.0 + (p.y - topY) * scaleY, 0.5 - p.z * 0.31, 1.0);
  o.normal = norm; o.local = loc; o.eyelid = eyelid; o.strand = strand; o.innerEar = innerEar; o.shade = shade;
  o.clearance = p.y - ledge;
  return o;
#endif
}

float4 ps_main(VOut f) : SV_Target {
  float3 n = normalize(f.normal);
#if PART == 2
  float2 mood = u_mood_lids.xy;
  float shut = f.piece == 0 ? u_mood_lids.z : u_mood_lids.w;
  float arch = f.local.x * f.local.x;
  float seam = lidHeight(f.piece == 0 ? -f.local.x : f.local.x) * shut;
  float curve = max(0.0, 1.0 - arch * (1.0 + 0.36 * shut));
  float aperture = 1.09 * (1.0 - shut) * sqrt(curve);
  float top = seam + aperture * (1.0 - 0.125 * mood.y);
  float bottom = seam - aperture;
  float gap = min(top - f.local.y, f.local.y - bottom);
  float feather = max(0.012, fwidth(gap));
  if (gap <= 0.0) discard;
  float pet = u_pose_pet.w;
  float2 look = u_look_entrance.xy;
  float2 focus = lerp(look, float2(look.x * 0.23, 0.16), pet);
  focus.x += (f.piece == 0 ? 0.075 : -0.075) * mood.x;
  float3 gaze = float3(focus, sqrt(max(0.0, 1.0 - dot(focus, focus))));
  float3 sphere = normalize(n * float3(1.0, 1.0, 0.76));
  float radius = distance(sphere, gaze) / (1.0 + 0.2 * mood.x + 0.045 * mood.y);
  float pupil = 1.0 - smoothstep(0.445, 0.46, radius);
  float fill = clamp(0.38 + dot(n, float3(-0.3, 0.42, 0.46)), 0.0, 1.0);
  float3 cream = lerp(float3(0.97, 0.61, 0.22), float3(1.0, 0.961, 0.803), fill);
  float sd = max(0.0, dot(n, float3(-0.3940552, 0.4728662, 0.7881104)));
  float s2 = sd * sd; float s4 = s2 * s2;
  cream += float3(0.05, 0.065, 0.11) * (s4 * s4);
  float3 iris = float3(0.042, 0.024, 0.065) + float3(0.123, 0.09, 0.15) * smoothstep(0.0, 0.9, n.y);
  float rr = min(1.0, radius * (1.0 / 0.46)); float rr2 = rr * rr;
  iris += float3(0.25, 0.116, 0.04) * (rr2 * rr2 * rr) * max(0.0, focus.y - sphere.y);
  float2 r = (sphere.xy - focus) * float2(1.0, 1.16);
  iris += float3(0.11, 0.09, 0.15) * smoothstep(0.02, 0.38, r.y + 0.45 * r.x * r.x);
  iris += float3(0.17, 0.07, 0.046) * smoothstep(0.31, 0.415, radius) * smoothstep(0.0, 0.38, -r.y);
  float nz1 = 1.0 - clamp(n.z, 0.0, 1.0);
  cream *= 1.0 - 0.14 * nz1 * nz1;
  float3 c = lerp(cream, iris, pupil);
  float2 reflection = (sphere.xy - focus * 0.7) * float2(1.0, 1.2);
  reflection.y += 0.135 * pet;
  float sparkle = length(reflection - float2(-0.1, 0.235));
  c += float3(0.95, 0.92, 0.84) * (1.0 - smoothstep(0.061, 0.074, sparkle));
  c += float3(0.65, 0.64, 0.71) * (1.0 - smoothstep(0.019, 0.030, length(reflection - float2(0.035, 0.285))));
  c += float3(0.29, 0.24, 0.24) * exp(-9.0 * sparkle);
  c *= 1.0 - (0.26 + 0.58 * shut) * (1.0 - smoothstep(0.0, 0.15 + 0.21 * shut, top - f.local.y));
  c = lerp(float3(0.07, 0.049, 0.087), c, smoothstep(0.0, feather, gap));
  return float4(c * lerp(0.63, 1.0, f.shade), 1.0);
#elif PART == 3 || PART == 4
  float key = max(0.0, dot(n, float3(-0.54, 0.74, 0.4)));
  float edge = 1.0 - clamp(n.z, 0.0, 1.0);
#if PART == 3
  if (f.piece >= 6) {
    float3 cell = frac(floor(f.local * (f.piece == 6 ? 65.0 : 29.0)) * 0.1031);
    cell += dot(cell, cell.yzx + 33.33);
    float grain = frac((cell.x + cell.y) * cell.z);
    float crease = smoothstep(0.13, 0.72, f.local.z);
    float fill = max(0.0, dot(n, float3(-0.38, 0.52, 0.76)));
    float3 rose = lerp(float3(0.21, 0.105, 0.145), float3(0.77, 0.425, 0.395), 0.14 + 0.5 * key + 0.36 * fill);
    rose += float3(0.13, 0.06, 0.046) * max(0.0, -n.y);
    float f2 = fill * fill; float f4 = f2 * f2;
    rose += float3(0.14, 0.1, 0.09) * (f4 * f4 * f4) * (0.6 + 0.8 * grain);
    return float4(rose * (0.57 + 0.43 * crease + 0.12 * (grain - 0.5)), 1.0);
  }
#endif
  float3 fur;
  float rim_s;
  if (f.piece == 1) {
    fur = float3(0.111, 0.073, 0.102) + float3(0.125, 0.114, 0.145) * (key * key);
    fur += float3(0.070, 0.052, 0.075) * (0.56 + 0.44 * n.z) * smoothstep(-1.0, -0.10, f.local.y);
    fur += float3(0.35, 0.17, 0.082) * (edge * edge) * smoothstep(-0.66, 0.38, f.local.y);
    rim_s = 0.12;
  } else {
    fur = float3(0.085, 0.062, 0.11) + float3(0.2, 0.175, 0.23) * (key * key)
        + float3(0.17, 0.075, 0.055) * max(0.0, -n.y);
    rim_s = 0.66;
  }
  float3 rim = float3(0.94, 0.55, 0.29) * (edge * edge * edge) * f.backlight;
  return float4((fur * (1.0 + f.strand * 0.66) + rim * (1.0 + f.strand * rim_s)) * f.shade, 1.0);
#else
  float2 lids = u_mood_lids.zw;
  float light = max(0.0, dot(n, float3(-0.54, 0.74, 0.4)));
  float rim = 1.0 - clamp(n.z, 0.0, 1.0);
  float rim2 = rim * rim;
  float socket = length(float3(abs(f.local.x), f.local.yz) - eyeCenter);
  float occlusion = max(smoothstep(0.28, 0.5, socket), f.local.x < 0.0 ? lids.x : lids.y);
  float ny_b = max(0.0, 0.21 - n.y);
  float3 ink = float3(0.067, 0.049, 0.087) + float3(0.168, 0.157, 0.209) * (light * light);
  ink += float3(0.32, 0.15, 0.1) * (ny_b * ny_b * ny_b);
  ink += float3(0.12, 0.10, 0.26) * rim2;
  float3 sun = lerp(float3(1.0, 0.39, 0.025), float3(1.0, 0.65, 0.16), clamp(n.y + 0.15, 0.0, 1.0));
  ink += sun * (rim2 * rim2 * 0.84 + rim2 * 0.31);
  ink *= lerp(0.46, 1.0, occlusion);
  float ear = smoothstep(0.55, 1.14, f.local.y) * smoothstep(0.34, 0.59, abs(f.local.x));
  ink += ear * float3(0.048, 0.015, 0.019);
  ink = lerp(ink, float3(0.24, 0.11, 0.16), f.innerEar * 0.63);
  if (f.eyelid.x > 0.0) {
    float y = f.eyelid.y;
    float cheek = exp(-8.0 * (y + 0.31) * (y + 0.31));
    ink += float3(0.19, 0.14, 0.17) * cheek * f.eyelid.x;
    ink *= 1.0 - 0.94 * smoothstep(0.0, 0.7, f.eyelid.x) * exp(-156.0 * y * y);
  }
  return float4(ink * ((1.0 + f.strand * 0.60) * lerp(0.51, 1.0, f.shade)), 1.0);
#endif
}
#endif
