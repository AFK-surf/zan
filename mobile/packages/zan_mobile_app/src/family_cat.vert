precision highp float;
precision highp int;
const float pi = 3.14159265;
const float halfWidth = 1.18;
const float topY = 1.6775;
const vec3 eyeCenter = vec3(.344, .178, .641);

struct UData {
  vec4 pose_pet;       // tilt, turn, lift; pet
  vec4 stroke;         // fingertip xy, displacement since the coat last caught up
  vec4 ears_sway;      // ears; sway
  vec4 shift_tilt;     // head shift; the tilt of the rim under each paw
  vec4 paw[2];         // wrist xy, reach and uncurl
  vec4 mood_lids;      // curiosity, focus; the two eyelids
  vec4 look_entrance;  // look; head rise and extra lift to clear the ledge
  vec4 frame;          // vertical scale, ledge height, overhang_scale / blit dy, blit clip_enabled
  vec4 rot0;           // R[0].xyz, cos(pose.x)
  vec4 rot1;           // R[1].xyz, sin(pose.x)
  vec4 rot2;           // R[2].xyz, 0
  vec4 eye_w;          // eyeCenterWorldL.xy, eyeCenterWorldR.xy
};

struct VOut {
  vec4 position;
  vec3 normal;
  vec3 local;
  vec2 eyelid;
  float strand;
  float innerEar;
  float shade;
  float backlight;
  float clip_dist;
  int piece;
};

struct BlitVOut {
  vec4 position;
  vec2 uv;
  float clip_dist;
};

struct ShadowVOut {
  vec4 position;
  vec2 local_xy;
};

struct S {
  vec3 normal, local, nap, surface;
  float strand, shade, backlight, pile, overhang;
};

float lidHeight(float x) {
  return .245 - .3 * x * x + .09 * x;
}

vec2 rot(float a, vec2 v) {
  float c = cos(a), s = sin(a);
  return vec2(c * v.x - s * v.y, s * v.x + c * v.y);
}


layout(std140) uniform U { UData data; };

#if PART == 7
out vec2 texCoord;
#elif PART == 6
out vec2 xy;
#else
out vec3 normal, local;
out vec2 eyelid;
out float strand, innerEar, shade, backlight;
flat out int piece;
#endif
out float clipDistance;
vec3 toWorldFast(UData u, vec3 p) {
  return vec3(dot(u.rot0.xyz, p), dot(u.rot1.xyz, p), dot(u.rot2.xyz, p));
}

vec2 rotPoseX(UData u, vec2 v) {
  return vec2(u.rot0.w * v.x - u.rot1.w * v.y, u.rot1.w * v.x + u.rot0.w * v.y);
}

vec2 rotNegPoseX(UData u, vec2 v) {
  return vec2(u.rot0.w * v.x + u.rot1.w * v.y, -u.rot1.w * v.x + u.rot0.w * v.y);
}

void sculpt(vec2 uv, vec2 ears, inout vec3 p, inout vec3 n, inout float ear, inout float innerEar) {
  vec2 s = sin(uv), c = cos(uv);
  p = vec3(s.x*c.y, .81*c.x*c.y, .74*s.y);
  float side = sign(uv.x);
  float flick = side < 0. ? ears.x : ears.y;
  vec3 tip = vec3(side*(.066 + flick), .58 - .4*flick, -.05);
  vec2 span = vec2(.48, .56);
  vec2 d = vec2(abs(uv.x)-.72, uv.y) / span;
  float h = max(0., 1.-dot(d,d));
  ear = h*h*(1.86-.86*h);
  p += tip*ear;

  // Differentiate the surface once at each root, including the bend of the ear. Both the light and the comb follow
  // its changing slope.
  vec2 slope = -2.*d/span * h*(3.72-2.58*h);
  vec3 da = vec3(c.x*c.y, -.81*s.x*c.y, 0.) + tip*slope.x*side;
  vec3 db = vec3(-s.x*s.y, -.81*c.x*s.y, .74*c.y) + tip*slope.y;
  // A shallow hollow, just on the front of each ear.
  vec2 hollow = vec2(.23,.16);
  vec2 v = vec2(abs(uv.x)-.73, uv.y-.325)/hollow;
  float cup = max(0.,1.-dot(v,v));
  innerEar = cup*cup;
  p.z -= .11*innerEar;
  da.z += .44*cup*v.x*side/hollow.x;
  db.z += .44*cup*v.y/hollow.y;
  n = abs(uv.y) > 1.56 ? vec3(0.,0.,sign(uv.y)) : normalize(cross(db,da));
}

// Stable per-strand variation; the coat rotates with the head.
vec3 random3(float id) {
  vec3 p = fract(id * vec3(.1031,.11369,.13787));
  p += dot(p,p.yxz+19.19);
  return fract((p.xxy+p.yxx)*p.zyx);
}

// The brow fans out from the bridge of the nose, the cheeks sweep down and the ears have their own nap running
// towards each tip.
vec3 comb(vec3 p, vec3 n, float ear, vec3 jitter) {
  vec2 flow = vec2(3.*p.x, 4.*(p.y-.24) - 1.65*abs(p.x));
  vec2 tuft = vec2(3.*(.79*sign(p.x)-p.x), 1.);
  flow = mix(normalize(flow), tuft, smoothstep(.025,.46,ear));
  float wave = sin(dot(p,vec3(22.,16.,11.))) + .7*sin(dot(p,vec3(47.,-32.,23.)));
  float lock = sin(dot(p,vec3(96.,67.,-58.)) + 1.4*wave);
  flow = rot(.20*wave + .18*lock + .54*(jitter.x-.5), flow);
  vec3 brush = vec3(flow, -.44);
  vec3 tangent = brush - dot(brush,n)*n;
  return tangent + n*(.31 + .27*jitter.y + .14*lock);
}

// One continuous coat. Three short partings start at the contact edge and disappear into the uninterrupted back of
// the paw.
void foldToes(inout S g, inout vec3 p, float fold, float side, float lift, float rest) {
  float x = p.x + side*.002;
  float seam = abs(x) < .066 ? 0. : sign(x)*.131;
  float d = x-seam*(1.-.32*p.y);
  float q = d/.031;
  float valley = 1./(1.+q*q);
  float tip = 1.-smoothstep(-.04,.073,p.y);
  float split = fold*tip*valley;
  // Indent each cleft in depth. Lift the contact edge just a little.
  vec2 cut = vec2(.011,-.050);
  g.normal.x += 2.*q*valley*split*dot(g.normal.yz,cut)/.031;
  p.yz += cut*split;
  p.y += .045*fold-(.026+.007*side)*rest+.112*lift;
  p.z += .067*fold+.075*lift*g.local.y;
  g.shade *= 1.-.85*fold*tip/(1.+d*d*14000.);
  g.nap = mix(g.nap,vec3(3.3*x-.32*split*q,-1.12,.45),fold);
  g.pile *= 1.-fold*(.15+.60*tip+.13*smoothstep(.64,.99,abs(g.local.x)));
}

float folded(float open) {
  return 1.-smoothstep(.035,.86,open);
}

float tucked(float open) {
  return 1.-smoothstep(.07,.62,open);
}

// Comb the coat in the moving frame of the foreleg and each digit.
vec3 pawSurface(inout S g, UData u, vec2 uv, int index, int hand, bool for_fur) {
  vec4 paw = u.paw[hand];
  float side = hand == 0 ? -1. : 1.;
  float reach = clamp(paw.z, 0., 1.);
  float open = clamp(paw.w, 0., 1.);
  float fold = folded(open);
  g.overhang = index == 1 ? fold : (index >= 2 && index != 6 ? 1. : 0.);
  float size = 1.15+.02*reach;
  float roll = (side*.79-paw.x)*.84 + side*.26*reach;
  roll += (hand == 0 ? u.shift_tilt.z : u.shift_tilt.w)*(1.-smoothstep(0.,.85,reach));
  float turn = side*(.05+.29*reach);
  float flip = .79-.63*open;
  vec3 heel = vec3(0.,.025,.064+.092*smoothstep(.025,.61,open));
  vec3 heelRadius = vec3(.097,.076,.039);
  vec3 bean = vec3(.039,.047,.026);
  vec2 axis = rot(roll, vec2(0.,1.));
  vec3 wrist = vec3(paw.xy,1.+.07*reach);
  float angle = 2.*pi*uv.x;
  vec3 palm = vec3(.218+.013*open,.197+.04*open,.154+.012*open);
  g.nap = vec3(0.,1.,0.);
  g.pile = 1.;
  if (index <= 1) {
    // Roll the coat up as the toes spread and the pads come forward.
    float lift = fold*smoothstep(0.,.68,open);
    float rest = fold*(1.-smoothstep(0.,.85,reach));
    vec3 radius = palm;
    float lat = index == 0 ? 0. : (uv.y*2.-1.)*pi*.5;
    if (index == 1) {
      angle = mix(-.58,pi+.58,uv.x);
      radius = mix(palm,vec3(.215,.15+.032*rest,.175),fold);
      radius.y -= .112*lift;
    }
    g.local = vec3(cos(angle)*cos(lat),sin(lat),sin(angle)*cos(lat));
    vec2 slope = vec2(0.);
    float height = palm.y*g.local.y;
    if (index == 0) {
      float t = uv.y;
      vec2 base = vec2(side*.78,-.59);
      vec2 bend = paw.xy - axis*.205;
      vec2 a = mix(base,bend,t), b = mix(bend,paw.xy,t);
      wrist.xy = mix(a,b,t);
      axis = normalize(b-a);
      // The foreleg keeps its girth when the toes spread. Blend into the wrist without pinching the middle of the
      // limb.
      vec2 foreleg = vec2(.25,.19);
      float along = smoothstep(0.,1.,t);
      vec2 wristRadius = palm.xz*(1.-.09*fold);
      radius.xz = mix(foreleg,wristRadius,along);
      slope = (wristRadius-foreleg)*3.*t*(1.-t)*size/length(b-a);
      height = -length(wrist.xy-paw.xy)/size;
      turn *= along;
    }
    vec3 v = g.local*radius;
    g.normal = g.local/radius;
    if (index == 1 && g.local.y < 0.) {
      // A little flattening where the toes bear weight. Retain more of the arc at the shorter outer toes.
      float pressure = .62*rest;
      radius.y = mix(radius.y,.078,rest);
      v.y = radius.y*g.local.y;
      v.xz *= sqrt(1.+pressure*g.local.y*g.local.y);
      g.normal.xz = v.xz/(radius.xz*radius.xz);
      g.normal.y = g.local.y*(1.-pressure+2.*pressure*g.local.y*g.local.y)/radius.y;
    }
    g.normal.y -= dot(g.local.xz*slope,g.normal.xz);
    g.normal = normalize(g.normal);
    // The short coat under the heel follows its moving footprint.
    float rim = length(vec2(v.x,height-rot(flip,heel.yz).x)/heelRadius.xy);
    float touch = smoothstep(.13,.43,open)*smoothstep(.1,.63,g.local.z);
    g.local.y = height/palm.y;
    g.shade = 1.-.27*touch*(1.-smoothstep(.85,1.35,rim));
    g.pile *= 1.-touch*(1.-smoothstep(.76,1.32,rim));
    g.nap.x = 2.6*v.x;
    g.nap.y *= 1.-.72*touch*(1.-smoothstep(1.,1.47,rim));
    g.pile *= 1.-.52*smoothstep(.6,1.,g.local.y)*open;
    g.backlight = .74;
    if (index == 1 && fold > 0.) {
      foldToes(g,v,fold,side,lift,rest);
      g.normal = normalize(g.normal);
      g.backlight *= 1.-fold*(1.-smoothstep(-.38,.86,g.local.y));
    }
    v.xz = rot(turn,v.xz);
    g.normal.xz = rot(turn,g.normal.xz);
    g.nap.xz = rot(turn,g.nap.xz);
    // The frame whose second column is the limb's axis.
    v.xy = vec2(axis.y*v.x+axis.x*v.y, axis.y*v.y-axis.x*v.x);
    g.normal.xy = vec2(axis.y*g.normal.x+axis.x*g.normal.y, axis.y*g.normal.y-axis.x*g.normal.x);
    g.surface = g.normal;
    g.nap.xy = vec2(axis.y*g.nap.x+axis.x*g.nap.y, axis.y*g.nap.y-axis.x*g.nap.x);
    return wrist + size*v;
  }

  float lat = (uv.y-.5)*pi;
  g.local = vec3(cos(angle)*cos(lat),sin(angle)*cos(lat),sin(lat));
  bool pad = index > 5;
  int toe = (index-1)%5;
  vec3 radii = heelRadius;
  vec3 offset = heel;
  float fan = 0., curl = 0., padLift = 0., bank = 0., tuck = 0.;
  if (toe > 0) {
    float digit = float(toe)-2.5;
    float outer = abs(digit)-.5;
    float spread = digit*side;
    radii = pad ? bean : vec3(.084+.012*open,.087+.01*open,.087);
    float scale = 1.-.059*outer-.015*spread;
    radii *= scale;
    // Short, overlapping knuckles lie on one arc. Let the outer pair roll around the sides as the toes uncurl.
    offset = vec3(digit*(.08-.005*open),.154-.037*outer,.053+.031*open);
    offset.y -= (.024+.012*outer)*open+.009*sign(spread)*reach;
    offset.z -= (.008*outer+.005*spread)*open;
    fan = -digit*(.09+.4*open);
    offset.xy += rot(fan,vec2(0.,.076*open));
    curl = mix(1.65+.11*outer+.055*spread,.064+.12*outer+.04*spread,open);
    bank = -digit*(.047+.088*outer)*open;
    tuck = .078-.044*outer;
    padLift = .079*scale;
  }
  vec3 v = g.local*radii;
  g.normal = normalize(g.local/radii);
  if (index == 6) {
    // One soft pad. A broad triangular base with a shallow split at the top and three rounded lobes across the
    // heel. Attenuate both harmonics towards the crown, including their slopes.
    vec2 q = g.local.xy;
    float x = q.x*q.x, y = q.y*q.y;
    float s = 1.+.064*q.y*(y-3.*x) - .048*q.y*(y*y-10.*x*y+5.*x*x);
    vec2 ds = .064*vec2(-6.*q.x*q.y,3.*(y-x))
              - .048*vec2(20.*q.x*q.y*(x-y),5.*(x*x-6.*x*y+y*y));
    v.xy *= s;
    g.normal = normalize(vec3((q-ds*dot(q,q)/(s+dot(q,ds)))/s,g.local.z)/radii);
    float cleft = .01*exp(-1350.*v.x*v.x)*max(0.,v.y/.076);
    v.y -= cleft;
    g.normal.x -= 2700.*v.x*cleft*g.normal.y;
  } else if (pad) {
    // The soft pad sits partway inside its toe, broadest at its base.
    v.x *= 1.-.07*g.local.y;
    g.normal.y += .057*g.local.x*g.normal.x;
    v.y -= .014*open;
    v.z += padLift;
  } else {
    // Keep the entire crown round. Only widen the underside where the digit merges with the palm.
    float base = max(-g.local.y,0.);
    v.x *= 1.+.16*base*base*open;
    g.normal.y += .32*base*g.local.x*g.normal.x*open;
    float rim = length((v.xy+vec2(0.,.014*open))/(bean.xy*radii.z/.087));
    float front = smoothstep(.18,.54,g.local.z);
    g.pile *= 1.-front*(1.-smoothstep(.71,1.28,rim));
    g.nap.xy = mix(g.nap.xy,g.local.xy,.83*front*(1.-smoothstep(1.17,1.67,rim)));
    g.shade = 1.-.23*front*(1.-smoothstep(.88,1.4,rim));
  }
  if (for_fur && pad) {
    // Tiny tufts grow up around the contact line, then lean over the very edge of the skin. Follow the pad through
    // the curl.
    vec2 rim = normalize(g.normal.xy);
    v.xy += rim*.004;
    v.z -= .007;
    g.nap = vec3(-rim*(.44+.12*rim.y),1.);
    g.normal = normalize(vec3(-rim*.28,1.));
    g.shade = .96;
  }
  v.xz = rot(bank,v.xz);
  g.normal.xz = rot(bank,g.normal.xz);
  g.nap.xz = rot(bank,g.nap.xz);
  v.yz = rot(curl,v.yz);
  g.normal.yz = rot(curl,g.normal.yz);
  g.nap.yz = rot(curl,g.nap.yz);
  v.xy = rot(fan,v.xy);
  g.normal.xy = rot(fan,g.normal.xy);
  g.nap.xy = rot(fan,g.nap.xy);
  v += offset;
  v.yz = rot(flip,v.yz);
  // Curl the ends forward and down around the lip. The wrist stays behind it. Apply the same motion to pads, skin
  // and hair roots.
  if (toe > 0) v.yz += vec2(-tuck,.017)*(1.-open);
  g.normal.yz = rot(flip,g.normal.yz);
  g.surface = normalize(g.normal);
  g.nap.yz = rot(flip,g.nap.yz);
  if (!pad) {
    // The palm blocks the sunset when the toes curl over it.
    g.backlight = (.09+.7*open)*smoothstep(-.45,.48,g.local.y);
    // Round the junction of each toe with the palm. As the toe sinks into the palm, match its surface, light and
    // fur flow.
    vec3 q = v/palm;
    vec3 gradient = q/palm;
    float gap = (dot(q,q)-1.)/max(.01,2.*length(gradient));
    float root = max(1.-smoothstep(-.03,.089,gap),smoothstep(.08,.78,-g.local.y))*open;
    vec3 up = normalize(gradient);
    float blend = clamp(.048-gap,0.,.086);
    v += up*(open*blend*blend/(4.*.048));
    g.normal = normalize(mix(g.normal,up,root));
    g.nap = mix(g.nap,vec3(2.6*v.x,1.,0.),root*.8);
    // Hair lies over the dome. The longest tufts are in the folds.
    float crown = smoothstep(.13,.94,g.local.y);
    g.pile *= 1.-.24*smoothstep(.42,.94,abs(g.local.x));
    g.nap *= 1.-.56*crown;
    g.pile *= 1.-.28*crown;
    g.shade = mix(g.shade,1.,root);
    // Keep the knuckles under a common nap until the toes fan out.
    float joined = (1.-smoothstep(.50,.93,open))*smoothstep(.13,.68,g.local.y);
    g.normal = normalize(mix(g.normal,up,.62*joined));
    g.nap = mix(g.nap,vec3(1.6*v.x,-.83,.52),joined);
    g.pile += .4*joined;
  }
  // The individual digits and pads emerge as the folded coat lifts.
  float hidden = tucked(open);
  v = mix(v, v*vec3(.8,.65,.46)+vec3(0.,.037,.04),hidden);
  g.pile *= 1.-hidden;
  v.xz = rot(turn,v.xz);
  g.normal.xz = rot(turn,g.normal.xz);
  g.surface.xz = rot(turn,g.surface.xz);
  g.nap.xz = rot(turn,g.nap.xz);
  v.xy = rot(roll,v.xy);
  g.normal.xy = rot(roll,g.normal.xy);
  g.surface.xy = rot(roll,g.surface.xy);
  g.nap.xy = rot(roll,g.nap.xy);
  return wrist + size*v;
}

// Soft shadow shadowValue by each paw onto the cheeks and eyes.
float pawShadow(vec2 p, vec2 wrist) {
  vec2 d = p - wrist - vec2(.03,-.025);
  return smoothstep(.15,.41,length(d));
}

// The strip a list stands for: two triangles to a quad, three to a five-strand.

VOut head_or_hair(uint vid, uint iid, UData u, int part) {
  VOut o;
  o.position = vec4(2., 2., 2., 1.);
  o.normal = vec3(0., 0., 1.);
  o.local = vec3(0.);
  o.eyelid = vec2(0.);
  o.strand = 0.;
  o.innerEar = 0.;
  o.shade = 1.;
  o.backlight = 0.;
  o.clip_dist = -1.;
  o.piece = 0;

  vec2 uv;
  float id = 0.;
  vec3 seed = vec3(0.);
  if (part == 0) {
    uv = vec2(float(vid % 97u) / 48. - 1., float(vid / 97u) / 48. - .5) * pi;
  } else {
    uint root = (part == 5) ? (iid + 200000u) : (vid / 3u);
    id = float(root);
    seed = random3(id);
    uv = vec2((seed.x - .5) * 4.4, seed.y * 1.87 - .4);
    if (root % 4u == 0u) {
      uv = vec2(.72 + (seed.x - .5) * .92, seed.y * .91 - .36);
      if (root % 8u == 0u) uv.x = -uv.x;
    }
  }
  vec3 loc, n;
  float ear, innerEar;
  sculpt(uv, u.ears_sway.xy, loc, n, ear, innerEar);
  vec3 norm = toWorldFast(u, n);
  vec3 p = toWorldFast(u, loc);
  vec2 entrance = u.look_entrance.zw;
  float ledge = u.frame.y;
  if (part != 0) {
    if (norm.z < -0.32 || p.y + u.shift_tilt.y + entrance.x < ledge - 0.14) return o;
  }
  vec2 lids = u.mood_lids.zw;
  float shut = loc.x < 0. ? lids.x : lids.y;
  float lid = 0.;
  vec2 eyelid = vec2(0.);
  if (shut > 0. && loc.z > 0.) {
    float side = loc.x < 0. ? -1. : 1.;
    vec2 eyeXY = loc.x < 0. ? u.eye_w.xy : u.eye_w.zw;
    vec2 dv = rotNegPoseX(u, p.xy - eyeXY) / vec2(.34, .321);
    dv.y -= lidHeight(side * dv.x) * shut;
    lid = shut * smoothstep(.01, .15, abs(loc.x)) * (1. - smoothstep(.02, 1.1, dot(dv, dv)));
    float cheek = lid * exp(-6. * (dv.y + .34) * (dv.y + .34));
    float fold = lid * exp(-87. * dv.y * dv.y);
    p.z += .086 * lid + .056 * cheek - .023 * fold;
    vec2 slope = lid * dv * vec2(.9, .86);
    slope.y += 2.15 * cheek * (dv.y + .34) - 12. * dv.y * fold;
    norm = normalize(norm + vec3(rotPoseX(u, slope), 0.));
    eyelid = vec2(lid, dv.y);
  }
  float pet = u.pose_pet.w;
  float pressure = 0.;
  vec2 brush = vec2(0.);
  if (pet > 0.) {
    vec2 d = p.xy - u.stroke.xy;
    vec2 trail = u.stroke.zw;
    float along = clamp(-dot(d, trail) / (.001 + dot(trail, trail)), 0., 1.);
    vec2 r = (d + trail * along) * vec2(3.45, 4.);
    float falloff = max(0., 1. - dot(r, r));
    float weight = pet * (1. - .57 * along) * falloff;
    pressure = weight * falloff;
    p -= norm * (.046 * pressure);
    norm = normalize(norm - vec3(.63 * weight * r, 0.));
    brush = (1.25 * r + 5.6 * trail - vec2(0., .19)) * weight;
  }
  float strand = 0.;
  if (part != 0) {
    vec3 jitter = random3(id + 8192.);
    vec3 growth = toWorldFast(u, comb(loc, n, ear, jitter));
    float socket = length(vec3(abs(loc.x), loc.yz) - eyeCenter);
    float guard = (part == 5) ? (.82 + .6 * seed.z) : (seed.z * seed.z * seed.z);
    uint corner = (part == 5) ? vid : (vid % 3u);
    float t = (part == 5) ? (float(corner >> 1u) * .5) : float(corner >> 1u);
    float hairLength = (.026 + .064 * guard) * max(smoothstep(.315, .408, socket), .75 * lid) * (1. - .36 * innerEar);
    if (lid > 0.) {
      vec2 fan = vec2(.8 * sign(loc.x), -.06 + .74 * (jitter.y - .5));
      growth.xy = mix(growth.xy, fan, .74 * lid);
      growth += norm * max(0., .34 - dot(norm, growth));
    }
    vec2 sway = u.ears_sway.zw;
    vec2 drag = vec2(sway.x * (.55 + p.y), sway.y - sway.x * p.x) * ((.22 + .78 * guard) * (.72 + .52 * jitter.x));
    if (part == 5) drag += vec2((jitter.y - .5) * .47, -.19);
    growth.xy += drag * t;
    if (pressure > 0.) {
      growth.xy = growth.xy * (1. - .36 * pressure) + brush * (.66 + .34 * t);
      float loft = .28 + .22 * jitter.y - .14 * pressure;
      growth += norm * max(0., loft - dot(norm, growth));
    }
    vec2 width = normalize(vec2(-growth.y, growth.x)) * mix(.00188, .00108, min(guard, 1.));
    p += growth * (hairLength * t);
    p.xy += ((corner & 1u) == 0u ? width : -width) * (1. - t);
    strand = (jitter.z - .5) * .75 - .5 + t * (.98 + guard * .25);
    norm = normalize(norm + growth * (.28 * guard + .12 * (jitter.z - .5)));
  }
  strand -= .24 * pressure;
  p.xy += u.shift_tilt.xy;
  float shade = min(pawShadow(p.xy, u.paw[0].xy), pawShadow(p.xy, u.paw[1].xy));
  p.y += entrance.x;
  o.position = vec4(p.x / halfWidth, 1. + (p.y - topY) * u.frame.x, .5 - p.z * .31, 1.);
  o.normal = norm; o.local = loc; o.eyelid = eyelid; o.strand = strand; o.innerEar = innerEar; o.shade = shade;
  o.clip_dist = p.y - ledge;
  return o;
}

VOut vs_p0(uint vid, uint iid, UData u) { return head_or_hair(vid, iid, u, 0); }
VOut vs_p1(uint vid, uint iid, UData u) { return head_or_hair(vid, iid, u, 1); }
VOut vs_p5(uint vid, uint iid, UData u) { return head_or_hair(vid, iid, u, 5); }

VOut vs_p2(uint vid, uint iid, UData u) {
  int piece = int(iid);
  float angle = float(vid % 49u) * pi / 24.;
  float lat = float(vid / 49u) * pi / 24. - pi * .5;
  vec3 loc = vec3(cos(angle) * cos(lat), sin(angle) * cos(lat), sin(lat));
  vec3 radii = vec3(.34, .321, .252);
  vec3 center = eyeCenter;
  if (piece == 0) center.x = -center.x;
  vec3 offset = toWorldFast(u, loc * radii);
  vec3 p = toWorldFast(u, center) + offset;
  vec3 norm = toWorldFast(u, loc / radii);
  loc.xy = rotNegPoseX(u, offset.xy) / radii.xy;
  p.xy += u.shift_tilt.xy;
  float shade = min(pawShadow(p.xy, u.paw[0].xy), pawShadow(p.xy, u.paw[1].xy));
  p.y += u.look_entrance.z;
  VOut o;
  o.position = vec4(p.x / halfWidth, 1. + (p.y - topY) * u.frame.x, .5 - p.z * .31, 1.);
  o.normal = norm; o.local = loc; o.eyelid = vec2(0.); o.strand = 0.; o.innerEar = 0.; o.shade = shade; o.backlight = 0.;
  o.clip_dist = p.y - u.frame.y; o.piece = piece;
  return o;
}

VOut vs_p3(uint vid, uint iid, UData u) {
  int piece = int(iid / 2u);
  int hand = int(iid % 2u);
  vec2 uv = vec2(float(vid % 25u) / 24., float(vid / 25u) / 12.);
  S g; g.normal = vec3(0., 0., 1.); g.local = vec3(0.); g.nap = vec3(0., 1., 0.); g.surface = vec3(0., 0., 1.);
  g.strand = 0.; g.shade = 1.; g.backlight = 0.; g.pile = 1.; g.overhang = 0.;
  vec3 p = pawSurface(g, u, uv, piece, hand, false);
  vec2 entrance = u.look_entrance.zw;
  p.y += entrance.x + entrance.y;
  VOut o;
  o.position = vec4(p.x / halfWidth, 1. + (p.y - topY) * u.frame.x, .5 - p.z * .31, 1.);
  o.normal = g.normal; o.local = g.local; o.eyelid = vec2(0.); o.strand = 0.; o.innerEar = 0.; o.shade = g.shade; o.backlight = g.backlight;
  o.clip_dist = p.y - u.frame.y + g.overhang * u.frame.z; o.piece = piece;
  return o;
}

VOut vs_p4(uint vid, uint iid, UData u) {
  VOut o;
  o.position = vec4(2., 2., 2., 1.);
  o.normal = vec3(0., 0., 1.); o.local = vec3(0.); o.eyelid = vec2(0.);
  o.strand = 0.; o.innerEar = 0.; o.shade = 1.; o.backlight = 0.; o.clip_dist = -1.; o.piece = 0;
  uint id = iid / 2u;
  int piece = int(id % 12u);
  if (piece >= 10) piece = 6 + max(0, int((id / 12u) % 6u) - 1);
  else if (piece > 5) piece = piece % 2;
  vec3 seed = random3(float(id));
  float open = u.paw[iid % 2u].w;
  if (piece >= 2 && fract(float(id) * .618034) < tucked(open)) piece = 1;
  vec2 uv = seed.xy;
  if (piece == 0) uv.y = sqrt(uv.y);
  else if (piece == 1) uv.y = .5 + asin(mix(uv.y, 2. * uv.y - 1., folded(open))) / pi;
  else if (piece >= 6) uv.y = .47 + .145 * uv.y;
  else uv.y = acos(1. - 2. * uv.y) / pi;
  S g; g.normal = vec3(0., 0., 1.); g.local = vec3(0.); g.nap = vec3(0., 1., 0.); g.surface = vec3(0., 0., 1.);
  g.strand = 0.; g.shade = 1.; g.backlight = 0.; g.pile = 1.; g.overhang = 0.;
  vec3 p = pawSurface(g, u, uv, piece, int(iid % 2u), true);
  vec2 entrance = u.look_entrance.zw;
  if (g.surface.z < -0.35 || p.y + entrance.x + entrance.y + g.overhang * u.frame.z < u.frame.y - 0.12) return o;
  vec3 jitter = random3(float(id) + 32768.);
  float wave = sin(dot(g.local, vec3(8., 6., -5.)));
  float lock = sin(dot(g.local, vec3(18., -11., -9.)) + 1.8 * wave);
  float guard = pow(max(seed.z, 0.), 4.);
  float t = float(vid >> 1u) * .5;
  vec3 brush = g.nap;
  brush.xy = rot(.23 * wave + .21 * lock + .64 * (jitter.x - .5), brush.xy);
  vec3 growth = brush + g.surface * (.38 + .31 * jitter.y + .085 * lock - dot(brush, g.surface));
  float crest = piece == 1 ? smoothstep(.70, .99, g.local.y) * folded(open) : 0.;
  growth.xy += vec2(.21 * lock, -.25 + .19 * crest) * t * (.42 + guard);
  float len = g.pile * (.031 + .058 * guard);
  if (piece >= 6) {
    growth = brush;
    growth.xy += .31 * (jitter.xy - .5) * t;
    len = .009 + .017 * seed.z;
  }
  vec2 width = normalize(vec2(-growth.y, growth.x)) * (piece >= 6 ? .00085 : mix(.00172, .00099, guard));
  p += growth * (len * t);
  p.xy += ((vid & 1u) == 0u ? width : -width) * (1. - t);
  p.y += entrance.x + entrance.y;
  o.position = vec4(p.x / halfWidth, 1. + (p.y - topY) * u.frame.x, .5 - p.z * .31, 1.);
  o.normal = normalize(g.normal + growth * (.18 * guard + .11 * (jitter.z - .5)));
  o.local = g.local;
  o.strand = (jitter.z - .5) * .6 - .29 + t * (.84 + .36 * guard) + .09 * wave;
  o.shade = g.shade; o.backlight = g.backlight;
  o.clip_dist = p.y - u.frame.y + g.overhang * u.frame.z;
  o.piece = piece;
  return o;
}

ShadowVOut vs_p6(uint vid, UData u) {
  const uint corner[6] = uint[6](0u, 1u, 2u, 2u, 1u, 3u);
  uint v = corner[vid % 6u];
  float x = (v / 2u == 0u ? -1. : 1.) * halfWidth;
  float y = u.frame.y - .245 * float(v % 2u);
  ShadowVOut o;
  o.position = vec4(x / halfWidth, 1. + (y - topY) * u.frame.x, .95, 1.);
  o.local_xy = vec2(x, y);
  return o;
}

BlitVOut vs_blit(uint vid, UData u) {
  const vec2 corners[6] = vec2[6]( vec2(0., 0.), vec2(1., 0.), vec2(0., 1.), vec2(0., 1.), vec2(1., 0.), vec2(1., 1.) );
  vec2 c = corners[vid];
  float ndc_x = c.x * 2. - 1.;
  float ndc_y = 1. - c.y * 2.;
  float y_world = topY + (ndc_y - 1.) / u.frame.x;
  BlitVOut o;
  o.position = vec4(ndc_x, ndc_y, .5, 1.);
  o.uv = vec2(c.x, c.y + .5 * u.frame.z * u.frame.x);
  o.clip_dist = u.frame.w > .5 ? (y_world - u.frame.y) : 1.;
  return o;
}


void main() {
  uint id = uint(gl_VertexID);
  uint instance = uint(gl_InstanceID);
#if PART == 7
  BlitVOut f = vs_blit(id, data);
  texCoord = f.uv;
  clipDistance = f.clip_dist;
#elif PART == 6
  ShadowVOut f = vs_p6(id, data);
  xy = f.local_xy;
  clipDistance = 1.;
#else
#if PART == 2
  VOut f = vs_p2(id, instance, data);
#elif PART == 3
  VOut f = vs_p3(id, instance, data);
#elif PART == 4
  VOut f = vs_p4(id, instance, data);
#else
  VOut f = head_or_hair(id, instance, data, PART);
#endif
  normal = f.normal;
  local = f.local;
  eyelid = f.eyelid;
  strand = f.strand;
  innerEar = f.innerEar;
  shade = f.shade;
  backlight = f.backlight;
  piece = f.piece;
  clipDistance = f.clip_dist;
#endif
  // GLES maps [-1,1] to depth. The host owns the Y inversion.
  gl_Position = f.position;
  gl_Position.z = 2. * f.position.z - f.position.w;
}
