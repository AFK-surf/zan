// The sunset cat of the site (site/public/cat.js), for Metal. Meshes and tapered strands are built from vertex and
// instance indices, so the GPU only needs the current pose. One source makes seven pipelines: the host prepends
// `#define PART n` (head, coat, eyes, paw, paw fur, guard hairs, contact shadows). The site draws strips; a pass here
// draws lists, so each part maps its list vertex back to the strip vertex it stands for.
#include <metal_stdlib>
using namespace metal;

constant float pi = 3.14159265;
constant float halfWidth = 1.18;
constant float topY = 1.6775;
// The two globes and their shadows share one placement, in head radii.
constant float3 eyeCenter = float3(.344, .178, .641);

struct U {
  float4 pose_pet;       // tilt, turn, lift; pet
  float4 stroke;         // fingertip xy, displacement since the coat last caught up
  float4 ears_sway;      // ears; sway
  float4 shift_tilt;     // head shift; the tilt of the rim under each paw
  float4 paw[2];         // wrist xy, reach and uncurl
  float4 mood_lids;      // curiosity, focus; the two eyelids
  float4 look_entrance;  // look; head rise and extra lift to clear the ledge
  float4 frame;          // vertical scale, ledge height
};

struct VOut {
  float4 position [[position]];
  float3 normal;
  float3 local;
  float2 eyelid;
  float strand;
  float innerEar;
  float shade;
  float backlight;
  float clip_dist [[clip_distance]];
  int piece [[flat]];
};

// What the site keeps in shader globals.
struct S {
  float3 normal, local, nap, surface;
  float2 eyelid;
  float strand, innerEar, shade, backlight, pile, overhang;
};

static float lidHeight(float x) {
  return .245-.3*x*x+.09*x;
}

static float2 rot(float a, float2 v) {
  float c = cos(a), s = sin(a);
  return float2(c*v.x-s*v.y, s*v.x+c*v.y);
}

static float3 toWorld(float3 p, float3 pose) {
  p.xy = rot(pose.x, p.xy);
  p.xz = rot(-pose.y, p.xz);
  p.yz = rot(-pose.z, p.yz);
  return p;
}

// Longitude starts at the forehead. Pull two rounded points out of the same ellipsoid so there is no seam where the
// ears swivel.
static void sculpt(float2 uv, float2 ears, thread float3 &p, thread float3 &n, thread float &ear, thread float &innerEar) {
  float2 s = sin(uv), c = cos(uv);
  p = float3(s.x*c.y, .81*c.x*c.y, .74*s.y);
  float side = sign(uv.x);
  float flick = side < 0. ? ears.x : ears.y;
  float3 tip = float3(side*(.066 + flick), .58 - .4*flick, -.05);
  float2 span = float2(.48, .56);
  float2 d = float2(abs(uv.x)-.72, uv.y) / span;
  float h = max(0., 1.-dot(d,d));
  ear = h*h*(1.86-.86*h);
  p += tip*ear;

  // Differentiate the surface once at each root, including the bend of the ear. Both the light and the comb follow
  // its changing slope.
  float2 slope = -2.*d/span * h*(3.72-2.58*h);
  float3 da = float3(c.x*c.y, -.81*s.x*c.y, 0.) + tip*slope.x*side;
  float3 db = float3(-s.x*s.y, -.81*c.x*s.y, .74*c.y) + tip*slope.y;
  // A shallow hollow, just on the front of each ear.
  float2 hollow = float2(.23,.16);
  float2 v = float2(abs(uv.x)-.73, uv.y-.325)/hollow;
  float cup = max(0.,1.-dot(v,v));
  innerEar = cup*cup;
  p.z -= .11*innerEar;
  da.z += .44*cup*v.x*side/hollow.x;
  db.z += .44*cup*v.y/hollow.y;
  n = abs(uv.y) > 1.56 ? float3(0.,0.,sign(uv.y)) : normalize(cross(db,da));
}

// Stable per-strand variation; the coat rotates with the head.
static float3 random3(float id) {
  float3 p = fract(id * float3(.1031,.11369,.13787));
  p += dot(p,p.yxz+19.19);
  return fract((p.xxy+p.yxx)*p.zyx);
}

// The brow fans out from the bridge of the nose, the cheeks sweep down and the ears have their own nap running
// towards each tip.
static float3 comb(float3 p, float3 n, float ear, float3 jitter) {
  float2 flow = float2(3.*p.x, 4.*(p.y-.24) - 1.65*abs(p.x));
  float2 tuft = float2(3.*(.79*sign(p.x)-p.x), 1.);
  flow = mix(normalize(flow), tuft, smoothstep(.025,.46,ear));
  float wave = sin(dot(p,float3(22.,16.,11.))) + .7*sin(dot(p,float3(47.,-32.,23.)));
  float lock = sin(dot(p,float3(96.,67.,-58.)) + 1.4*wave);
  flow = rot(.20*wave + .18*lock + .54*(jitter.x-.5), flow);
  float3 brush = float3(flow, -.44);
  float3 tangent = brush - dot(brush,n)*n;
  return tangent + n*(.31 + .27*jitter.y + .14*lock);
}

// One continuous coat. Three short partings start at the contact edge and disappear into the uninterrupted back of
// the paw.
static void foldToes(thread S &g, thread float3 &p, float fold, float side, float lift, float rest) {
  float x = p.x + side*.002;
  float seam = abs(x) < .066 ? 0. : sign(x)*.131;
  float d = x-seam*(1.-.32*p.y);
  float q = d/.031;
  float valley = 1./(1.+q*q);
  float tip = 1.-smoothstep(-.04,.073,p.y);
  float split = fold*tip*valley;
  // Indent each cleft in depth. Lift the contact edge just a little.
  float2 cut = float2(.011,-.050);
  g.normal.x += 2.*q*valley*split*dot(g.normal.yz,cut)/.031;
  p.yz += cut*split;
  p.y += .045*fold-(.026+.007*side)*rest+.112*lift;
  p.z += .067*fold+.075*lift*g.local.y;
  g.shade *= 1.-.85*fold*tip/(1.+d*d*14000.);
  g.nap = mix(g.nap,float3(3.3*x-.32*split*q,-1.12,.45),fold);
  g.pile *= 1.-fold*(.15+.60*tip+.13*smoothstep(.64,.99,abs(g.local.x)));
}

static float folded(float open) {
  return 1.-smoothstep(.035,.86,open);
}

static float tucked(float open) {
  return 1.-smoothstep(.07,.62,open);
}

// Comb the coat in the moving frame of the foreleg and each digit.
static float3 pawSurface(thread S &g, constant U &u, float2 uv, int index, int hand) {
  float4 paw = u.paw[hand];
  float side = hand == 0 ? -1. : 1.;
  float reach = clamp(paw.z, 0., 1.);
  float open = clamp(paw.w, 0., 1.);
  float fold = folded(open);
  g.overhang = index == 1 ? fold : float(index >= 2 && index != 6);
  float size = 1.15+.02*reach;
  float roll = (side*.79-paw.x)*.84 + side*.26*reach;
  roll += (hand == 0 ? u.shift_tilt.z : u.shift_tilt.w)*(1.-smoothstep(0.,.85,reach));
  float turn = side*(.05+.29*reach);
  float flip = .79-.63*open;
  float3 heel = float3(0.,.025,.064+.092*smoothstep(.025,.61,open));
  float3 heelRadius = float3(.097,.076,.039);
  float3 bean = float3(.039,.047,.026);
  float2 axis = rot(roll, float2(0.,1.));
  float3 wrist = float3(paw.xy,1.+.07*reach);
  float angle = 2.*pi*uv.x;
  float3 palm = float3(.218+.013*open,.197+.04*open,.154+.012*open);
  g.nap = float3(0.,1.,0.);
  g.pile = 1.;
  if (index <= 1) {
    // Roll the coat up as the toes spread and the pads come forward.
    float lift = fold*smoothstep(0.,.68,open);
    float rest = fold*(1.-smoothstep(0.,.85,reach));
    float3 radius = palm;
    float lat = index == 0 ? 0. : (uv.y*2.-1.)*pi*.5;
    if (index == 1) {
      angle = mix(-.58,pi+.58,uv.x);
      radius = mix(palm,float3(.215,.15+.032*rest,.175),fold);
      radius.y -= .112*lift;
    }
    g.local = float3(cos(angle)*cos(lat),sin(lat),sin(angle)*cos(lat));
    float2 slope = float2(0.);
    float height = palm.y*g.local.y;
    if (index == 0) {
      float t = uv.y;
      float2 base = float2(side*.78,-.59);
      float2 bend = paw.xy - axis*.205;
      float2 a = mix(base,bend,t), b = mix(bend,paw.xy,t);
      wrist.xy = mix(a,b,t);
      axis = normalize(b-a);
      // The foreleg keeps its girth when the toes spread. Blend into the wrist without pinching the middle of the
      // limb.
      float2 foreleg = float2(.25,.19);
      float along = smoothstep(0.,1.,t);
      float2 wristRadius = palm.xz*(1.-.09*fold);
      radius.xz = mix(foreleg,wristRadius,along);
      slope = (wristRadius-foreleg)*3.*t*(1.-t)*size/length(b-a);
      height = -length(wrist.xy-paw.xy)/size;
      turn *= along;
    }
    float3 v = g.local*radius;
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
    float rim = length(float2(v.x,height-rot(flip,heel.yz).x)/heelRadius.xy);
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
    v.xy = float2(axis.y*v.x+axis.x*v.y, axis.y*v.y-axis.x*v.x);
    g.normal.xy = float2(axis.y*g.normal.x+axis.x*g.normal.y, axis.y*g.normal.y-axis.x*g.normal.x);
    g.surface = g.normal;
    g.nap.xy = float2(axis.y*g.nap.x+axis.x*g.nap.y, axis.y*g.nap.y-axis.x*g.nap.x);
    return wrist + size*v;
  }

  float lat = (uv.y-.5)*pi;
  g.local = float3(cos(angle)*cos(lat),sin(angle)*cos(lat),sin(lat));
  bool pad = index > 5;
  int toe = (index-1)%5;
  float3 radii = heelRadius;
  float3 offset = heel;
  float fan = 0., curl = 0., padLift = 0., bank = 0., tuck = 0.;
  if (toe > 0) {
    float digit = float(toe)-2.5;
    float outer = abs(digit)-.5;
    float spread = digit*side;
    radii = pad ? bean : float3(.084+.012*open,.087+.01*open,.087);
    float scale = 1.-.059*outer-.015*spread;
    radii *= scale;
    // Short, overlapping knuckles lie on one arc. Let the outer pair roll around the sides as the toes uncurl.
    offset = float3(digit*(.08-.005*open),.154-.037*outer,.053+.031*open);
    offset.y -= (.024+.012*outer)*open+.009*sign(spread)*reach;
    offset.z -= (.008*outer+.005*spread)*open;
    fan = -digit*(.09+.4*open);
    offset.xy += rot(fan,float2(0.,.076*open));
    curl = mix(1.65+.11*outer+.055*spread,.064+.12*outer+.04*spread,open);
    bank = -digit*(.047+.088*outer)*open;
    tuck = .078-.044*outer;
    padLift = .079*scale;
  }
  float3 v = g.local*radii;
  g.normal = normalize(g.local/radii);
  if (index == 6) {
    // One soft pad. A broad triangular base with a shallow split at the top and three rounded lobes across the
    // heel. Attenuate both harmonics towards the crown, including their slopes.
    float2 q = g.local.xy;
    float x = q.x*q.x, y = q.y*q.y;
    float s = 1.+.064*q.y*(y-3.*x) - .048*q.y*(y*y-10.*x*y+5.*x*x);
    float2 ds = .064*float2(-6.*q.x*q.y,3.*(y-x))
              - .048*float2(20.*q.x*q.y*(x-y),5.*(x*x-6.*x*y+y*y));
    v.xy *= s;
    g.normal = normalize(float3((q-ds*dot(q,q)/(s+dot(q,ds)))/s,g.local.z)/radii);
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
    float rim = length((v.xy+float2(0.,.014*open))/(bean.xy*radii.z/.087));
    float front = smoothstep(.18,.54,g.local.z);
    g.pile *= 1.-front*(1.-smoothstep(.71,1.28,rim));
    g.nap.xy = mix(g.nap.xy,g.local.xy,.83*front*(1.-smoothstep(1.17,1.67,rim)));
    g.shade = 1.-.23*front*(1.-smoothstep(.88,1.4,rim));
  }
#if PART == 4
  if (pad) {
    // Tiny tufts grow up around the contact line, then lean over the very edge of the skin. Follow the pad through
    // the curl.
    float2 rim = normalize(g.normal.xy);
    v.xy += rim*.004;
    v.z -= .007;
    g.nap = float3(-rim*(.44+.12*rim.y),1.);
    g.normal = normalize(float3(-rim*.28,1.));
    g.shade = .96;
  }
#endif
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
  if (toe > 0) v.yz += float2(-tuck,.017)*(1.-open);
  g.normal.yz = rot(flip,g.normal.yz);
  g.surface = normalize(g.normal);
  g.nap.yz = rot(flip,g.nap.yz);
  if (!pad) {
    // The palm blocks the sunset when the toes curl over it.
    g.backlight = (.09+.7*open)*smoothstep(-.45,.48,g.local.y);
    // Round the junction of each toe with the palm. As the toe sinks into the palm, match its surface, light and
    // fur flow.
    float3 q = v/palm;
    float3 gradient = q/palm;
    float gap = (dot(q,q)-1.)/max(.01,2.*length(gradient));
    float root = max(1.-smoothstep(-.03,.089,gap),smoothstep(.08,.78,-g.local.y))*open;
    float3 up = normalize(gradient);
    float blend = clamp(.048-gap,0.,.086);
    v += up*(open*blend*blend/(4.*.048));
    g.normal = normalize(mix(g.normal,up,root));
    g.nap = mix(g.nap,float3(2.6*v.x,1.,0.),root*.8);
    // Hair lies over the dome. The longest tufts are in the folds.
    float crown = smoothstep(.13,.94,g.local.y);
    g.pile *= 1.-.24*smoothstep(.42,.94,abs(g.local.x));
    g.nap *= 1.-.56*crown;
    g.pile *= 1.-.28*crown;
    g.shade = mix(g.shade,1.,root);
    // Keep the knuckles under a common nap until the toes fan out.
    float joined = (1.-smoothstep(.50,.93,open))*smoothstep(.13,.68,g.local.y);
    g.normal = normalize(mix(g.normal,up,.62*joined));
    g.nap = mix(g.nap,float3(1.6*v.x,-.83,.52),joined);
    g.pile += .4*joined;
  }
  // The individual digits and pads emerge as the folded coat lifts.
  float hidden = tucked(open);
  v = mix(v, v*float3(.8,.65,.46)+float3(0.,.037,.04),hidden);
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

// Soft shadow cast by each paw onto the cheeks and eyes.
static float pawShadow(float2 p, float2 wrist) {
  float2 d = p - wrist - float2(.03,-.025);
  return smoothstep(.15,.41,length(d));
}

// The strip vertex a list vertex stands for: two triangles to a quad, three to a five-vertex strand.
static int stripVertex(int v) {
#if PART == 1
  return v;
#elif PART == 4 || PART == 5
  const int corner[9] = {0,1,2, 2,1,3, 2,3,4};
  return corner[v%9];
#else
  const int corner[6] = {0,1,2, 2,1,3};
  return 2*(v/6)+corner[v%6];
#endif
}

vertex VOut vs_main(uint vertexId [[vertex_id]], uint instanceId [[instance_id]], constant U &u [[buffer(0)]]) {
  int vid = stripVertex(int(vertexId));
  int iid = int(instanceId);
  float3 pose = u.pose_pet.xyz;
  float pet = u.pose_pet.w;
  float2 lids = u.mood_lids.zw;
  float2 entrance = u.look_entrance.zw;
  float scaleY = u.frame.x;
  float ledge = u.frame.y;
  S g;
  g.normal = float3(0.,0.,1.);
  g.local = float3(0.);
  g.nap = float3(0.,1.,0.);
  g.surface = float3(0.,0.,1.);
  g.eyelid = float2(0.);
  g.strand = 0.;
  g.innerEar = 0.;
  g.shade = 1.;
  g.backlight = 0.;
  g.pile = 1.;
  g.overhang = 0.;
  VOut o;
  o.piece = 0;
  float3 p = float3(0.);
#if PART == 6
  // One quad on the paper carries both soft contact shadows.
  float x = (vid/2 == 0 ? -1. : 1.)*halfWidth;
  float y = ledge-.245*float(vid%2);
  o.position = float4(x/halfWidth,1.+(y-topY)*scaleY,.95,1.);
  o.normal = g.normal;
  o.local = float3(x,y,0.);
  o.eyelid = g.eyelid;
  o.strand = 0.;
  o.innerEar = 0.;
  o.shade = 1.;
  o.backlight = 0.;
  o.clip_dist = 0.;
  return o;
#elif PART == 3
  o.piece = iid/24;
  float2 uv = float2(float(vid/2)/24., float(iid/2%12 + vid%2)/12.);
  p = pawSurface(g,u,uv,o.piece,iid%2);
#elif PART == 4
  int id = iid/2;
  int piece = id%12;
  if (piece >= 10) piece = 6+max(0,(id/12)%6-1);
  else if (piece > 5) piece = piece%2;
  float3 seed = random3(float(id));
  // Reuse the hidden pads' and toes' strands on the folded coat.
  float open = u.paw[iid%2].w;
  if (piece >= 2 && fract(float(id)*.618034) < tucked(open)) piece = 1;
  o.piece = piece;
  float2 uv = seed.xy;
  if (piece == 0) uv.y = sqrt(uv.y);
  else if (piece == 1) uv.y = .5+asin(mix(uv.y,2.*uv.y-1.,folded(open)))/pi;
  else if (piece >= 6) uv.y = .47+.145*uv.y;
  else uv.y = acos(1.-2.*uv.y)/pi;
  p = pawSurface(g,u,uv,piece,iid%2);
  if (g.surface.z < -0.35 || p.y + entrance.x + entrance.y + .52 * g.overhang * smoothstep(-.067, -.027, entrance.x) < ledge - 0.12) {
    o.position = float4(2., 2., 2., 1.);
    o.clip_dist = -1.;
    return o;
  }
  float3 jitter = random3(float(id)+32768.);
  // Dense down and a few fine, longer hairs. Curl the tips in small groups, keeping the roots fixed while the paw
  // rolls.
  float wave = sin(dot(g.local,float3(8.,6.,-5.)));
  float lock = sin(dot(g.local,float3(18.,-11.,-9.))+1.8*wave);
  float guard = pow(seed.z,4.);
  float t = float(vid/2)*.5;
  float3 brush = g.nap;
  brush.xy = rot(.23*wave+.21*lock+.64*(jitter.x-.5),brush.xy);
  float3 growth = brush+g.surface*(.38+.31*jitter.y+.085*lock-dot(brush,g.surface));
  float crest = piece == 1 ? smoothstep(.70,.99,g.local.y)*folded(open) : 0.;
  growth.xy += float2(.21*lock,-.25+.19*crest)*t*(.42+guard);
  float len = g.pile*(.031+.058*guard);
  if (piece >= 6) {
    growth = brush;
    growth.xy += .31*(jitter.xy-.5)*t;
    len = .009+.017*seed.z;
  }
  float2 width = normalize(float2(-growth.y,growth.x))*(piece >= 6 ? .00085 : mix(.00172,.00099,guard));
  p += growth*len*t;
  p.xy += (vid%2 == 0 ? width : -width)*(1.-t);
  g.strand = (jitter.z-.5)*.6-.29+t*(.84+.36*guard)+.09*wave;
  g.normal = normalize(g.normal+growth*(.18*guard+.11*(jitter.z-.5)));
#elif PART == 2
  o.piece = iid%2;
  float angle = float(vid/2) * pi / 24.;
  float lat = float(iid/2 + vid%2) * pi/24. - pi*.5;
  g.local = float3(cos(angle)*cos(lat), sin(angle)*cos(lat), sin(lat));
  float3 radii = float3(.34, .321, .252);
  float3 center = eyeCenter;
  if (o.piece == 0) center.x = -center.x;
  float3 offset = toWorld(g.local*radii,pose);
  p = toWorld(center,pose) + offset;
  g.normal = toWorld(g.local/radii,pose);
  // Project the eyelids in the camera plane so they cover the far side of the globe as well, even on a sharp turn.
  g.local.xy = rot(-pose.x,offset.xy)/radii.xy;
#else
  float2 uv;
#if PART == 5
  int root = iid+200000;
#else
  int root = vid/3;
#endif
  float id = float(root);
  float3 seed = random3(id);
#if PART == 0
  uv = float2(float(vid/2)/48. - 1., float(iid + vid%2)/48. - .5) * pi;
#else
  uv = float2((seed.x-.5)*4.4, seed.y*1.87-.4);
  // Extra roots on the stretched surfaces of the ears.
  if (root%4 == 0) {
    uv = float2(.72+(seed.x-.5)*.92, seed.y*.91-.36);
    if (root%8 == 0) uv.x = -uv.x;
  }
#endif
  float3 n;
  float ear;
  sculpt(uv, u.ears_sway.xy, g.local, n, ear, g.innerEar);
  g.normal = toWorld(n,pose);
  p = toWorld(g.local,pose);
#if PART != 0
  if (g.normal.z < -0.32 || p.y + u.shift_tilt.y + entrance.x < ledge - 0.14) {
    o.position = float4(2., 2., 2., 1.);
    o.clip_dist = -1.;
    return o;
  }
#endif
  // As the eye closes, the short facial coat rolls over the globe. Use the same projection and crease as the
  // aperture in the fragment stage.
  float shut = g.local.x < 0. ? lids.x : lids.y;
  float lid = 0.;
  if (shut > 0. && g.local.z > 0.) {
    float side = g.local.x < 0. ? -1. : 1.;
    float3 center = eyeCenter;
    center.x *= side;
    float2 v = rot(-pose.x,p.xy-toWorld(center,pose).xy)/float2(.34,.321);
    v.y -= lidHeight(side*v.x)*shut;
    lid = shut*smoothstep(.01,.15,abs(g.local.x))*(1.-smoothstep(.02,1.1,dot(v,v)));
    float cheek = lid*exp(-6.*(v.y+.34)*(v.y+.34));
    float fold = lid*exp(-87.*v.y*v.y);
    p.z += .086*lid+.056*cheek-.023*fold;
    float2 slope = lid*v*float2(.9,.86);
    slope.y += 2.15*cheek*(v.y+.34)-12.*v.y*fold;
    g.normal = normalize(g.normal+float3(rot(pose.x,slope),0.));
    g.eyelid = float2(lid, v.y);
  }
  // Press the skin and the roots together. The tips part around the fingertip and lie down along the short wake of
  // the stroke.
  float pressure = 0.;
  float2 brush = float2(0.);
  if (pet > 0.) {
    float2 d = p.xy - u.stroke.xy;
    float2 trail = u.stroke.zw;
    float along = clamp(-dot(d,trail)/(.001+dot(trail,trail)),0.,1.);
    float2 r = (d+trail*along)*float2(3.45,4.);
    float falloff = max(0.,1.-dot(r,r));
    float weight = pet*(1.-.57*along)*falloff;
    pressure = weight*falloff;
    p -= g.normal*(.046*pressure);
    g.normal = normalize(g.normal-float3(.63*weight*r,0.));
    brush = (1.25*r+5.6*trail-float2(0.,.19))*weight;
  }
#if PART != 0
  float3 jitter = random3(id+8192.);
  float3 growth = toWorld(comb(g.local,n,ear,jitter),pose);
  float socket = length(float3(abs(g.local.x),g.local.yz) - eyeCenter);
  // Short pile uses one triangle. Longer locks have a joint midway up the shaft, so the root stays planted when the
  // tip trails.
#if PART == 5
  float guard = .82+.6*seed.z;
  int corner = vid;
  float t = float(corner/2)*.5;
#else
  float guard = seed.z*seed.z*seed.z;
  int corner = vid%3;
  float t = float(corner/2);
#endif
  float hairLength = (.026+.064*guard)*max(smoothstep(.315,.408,socket),.75*lid);
  if (lid > 0.) {
    float2 fan = float2(.8*sign(g.local.x),-.06+.74*(jitter.y-.5));
    growth.xy = mix(growth.xy,fan,.74*lid);
    growth += g.normal*max(0.,.34-dot(g.normal,growth));
  }
  hairLength *= 1.-.36*g.innerEar;
  float2 sway = u.ears_sway.zw;
  float2 drag = float2(sway.x*(.55+p.y),sway.y-sway.x*p.x);
  drag *= (.22+.78*guard)*(.72+.52*jitter.x);
#if PART == 5
  drag += float2((jitter.y-.5)*.47,-.19);
#endif
  growth.xy += drag*t;
  if (pressure > 0.) {
    growth.xy = growth.xy*(1.-.36*pressure) + brush*(.66+.34*t);
    // Keep the comb tangent to the dent, with enough loft that even the shortest hairs stay above the displaced
    // skin.
    float loft = .28+.22*jitter.y-.14*pressure;
    growth += g.normal*max(0.,loft-dot(g.normal,growth));
  }
  float2 width = normalize(float2(-growth.y, growth.x))*mix(.00188,.00108,min(guard,1.));
  p += growth*hairLength*t;
  p.xy += (corner%2 == 0 ? width : -width)*(1.-t);
  g.strand = (jitter.z-.5)*.75 - .5 + t*(.98 + guard*.25);
  g.normal = normalize(g.normal+growth*(.28*guard+.12*(jitter.z-.5)));
#endif
  g.strand -= .24*pressure;
#endif
#if PART != 6
#if PART == 3 || PART == 4
  const bool paw = true;
#else
  const bool paw = false;
  p.xy += u.shift_tilt.xy;
  g.shade = min(pawShadow(p.xy,u.paw[0].xy), pawShadow(p.xy,u.paw[1].xy));
#endif
  p.y += entrance.x + (paw ? entrance.y : 0.);
  // Only the digits pass in front, and only once they have lifted above the rim on entry.
  float clearance = p.y-ledge;
  if (paw) clearance += .52*g.overhang*smoothstep(-.067,-.027,entrance.x);
  o.position = float4(p.x/halfWidth, 1.+(p.y-topY)*scaleY, .5-p.z*.31, 1.);
  o.normal = g.normal;
  o.local = g.local;
  o.eyelid = g.eyelid;
  o.strand = g.strand;
  o.innerEar = g.innerEar;
  o.shade = g.shade;
  o.backlight = g.backlight;
  o.clip_dist = clearance;
  return o;
#endif
}

static float3 coat(thread const VOut &f, constant U &u, float3 n) {
  float2 lids = u.mood_lids.zw;
  float light = max(0., dot(n, float3(-.54,.74,.4)));
  float rim = 1. - clamp(n.z,0.,1.);
  float socket = length(float3(abs(f.local.x),f.local.yz) - eyeCenter);
  float occlusion = max(smoothstep(.28,.5,socket),f.local.x < 0. ? lids.x : lids.y);
  float3 ink = float3(.067,.049,.087) + float3(.168,.157,.209)*light*light;
  ink += float3(.32,.15,.1)*pow(max(0., .21-n.y),3.);
  ink += float3(.12,.10,.26)*rim*rim;
  float edge = pow(rim,4.);
  float3 sun = mix(float3(1.,.39,.025),float3(1.,.65,.16),clamp(n.y+.15,0.,1.));
  ink += sun * (edge*.84 + rim*rim*.31);
  ink *= mix(.46,1.,occlusion);
  // A little light comes through the thin velvet at the tips.
  float ear = smoothstep(.55,1.14,f.local.y)*smoothstep(.34,.59,abs(f.local.x));
  ink += ear*float3(.048,.015,.019);
  ink = mix(ink, float3(.24,.11,.16), f.innerEar*.63);
  if (f.eyelid.x > 0.) {
    float y = f.eyelid.y;
    float cheek = exp(-8.*(y+.31)*(y+.31));
    ink += float3(.19,.14,.17)*cheek*f.eyelid.x;
    ink *= 1.-.94*smoothstep(0.,.7,f.eyelid.x)*exp(-156.*y*y);
  }
  return ink*(1.+f.strand*.60);
}

static float3 pawColor(thread const VOut &f, float3 n) {
  float key = max(0., dot(n, float3(-.54,.74,.4)));
  float edge = 1.-clamp(n.z,0.,1.);
#if PART == 3
  if (f.piece >= 6) {
    // Soft, slightly mottled skin. The light stays in the sky as the paw rotates. The crease around each pad stays
    // in shadow.
    float3 cell = fract(floor(f.local*(f.piece == 6 ? 65. : 29.))*.1031);
    cell += dot(cell,cell.yzx+33.33);
    float grain = fract((cell.x+cell.y)*cell.z);
    float crease = smoothstep(.13,.72,f.local.z);
    float fill = max(0.,dot(n,float3(-.38,.52,.76)));
    float3 rose = mix(float3(.21,.105,.145),float3(.77,.425,.395),.14+.5*key+.36*fill);
    rose += float3(.13,.06,.046)*max(0.,-n.y);
    rose += float3(.14,.1,.09)*pow(fill,12.)*(.6+.8*grain);
    return rose*(.57+.43*crease+.12*(grain-.5));
  }
#endif
  float3 fur = float3(.085,.062,.11) + float3(.2,.175,.23)*key*key;
  if (f.piece == 1) {
    fur = float3(.111,.073,.102) + float3(.125,.114,.145)*key*key;
    fur += float3(.070,.052,.075)*(.56+.44*n.z)*smoothstep(-1.,-.10,f.local.y);
    fur += float3(.35,.17,.082)*edge*edge*smoothstep(-.66,.38,f.local.y);
  } else fur += float3(.17,.075,.055)*max(0.,-n.y);
  // The longest guard hairs transmit a warm rim without turning their individual tapered ends into white specks.
  float3 rim = float3(.94,.55,.29)*pow(edge,3.)*f.backlight;
  return (fur*(1.+f.strand*.66) + rim*(1.+f.strand*(f.piece == 1 ? .12 : .66)))*f.shade;
}

static float3 eye(thread const VOut &f, constant U &u, float3 n) {
  float pet = u.pose_pet.w;
  float2 mood = u.mood_lids.xy;
  float2 look = u.look_entrance.xy;
  // The pupil is a patch on the globe. Let it foreshorten as it turns.
  float2 focus = mix(look,float2(look.x*.23,.16),pet);
  focus.x += (f.piece == 0 ? .075 : -.075)*mood.x;
  float3 gaze = float3(focus, sqrt(max(0.,1.-dot(focus,focus))));
  float3 sphere = normalize(n * float3(1.,1.,.76));
  float radius = distance(sphere, gaze)/(1.+.2*mood.x+.045*mood.y);
  float pupil = 1.-smoothstep(.445,.46,radius);
  float fill = clamp(.38 + dot(n,float3(-.3,.42,.46)),0.,1.);
  float3 cream = mix(float3(.97,.61,.22),float3(1.,.961,.803),fill);
  cream += float3(.05,.065,.11) * pow(max(0.,dot(n,normalize(float3(-.5,.6,1.)))),8.);
  float3 iris = float3(.042,.024,.065) + float3(.123,.09,.15)*smoothstep(.0,.9,n.y);
  iris += float3(.25,.116,.04) * pow(min(1.,radius/.46),5.) * max(0.,focus.y-sphere.y);
  // A broad reflection of the sky and a thin amber bounce at the rim.
  float2 r = (sphere.xy-focus)*float2(1.,1.16);
  iris += float3(.11,.09,.15)*smoothstep(.02,.38,r.y+.45*r.x*r.x);
  iris += float3(.17,.07,.046)*smoothstep(.31,.415,radius)*smoothstep(.0,.38,-r.y);
  cream *= 1.-.14*pow(1.-clamp(n.z,0.,1.),2.);
  float3 c = mix(cream, iris, pupil);
  float2 reflection = (sphere.xy - focus*.7) * float2(1.,1.2);
  reflection.y += .135*pet;
  float sparkle = length(reflection-float2(-.1,.235));
  c += float3(.95,.92,.84)*(1.-smoothstep(.061,.074,sparkle));
  c += float3(.65,.64,.71)*(1.-smoothstep(.019,.030,length(reflection-float2(.035,.285))));
  c += float3(.29,.24,.24)*exp(-9.*sparkle);
  return c;
}

static float contactShadow(thread const VOut &f, float2 entrance, float4 paw, float tilt) {
  float2 d = f.local.xy-paw.xy-float2(0.,entrance.x+entrance.y);
  d.y -= tilt*d.x;
  float x = d.x/.25;
  float crease = (abs(d.x)-step(.075,abs(d.x))*.15)/.030;
  float height = .019-.007*sign(paw.x)-.078*sqrt(max(0.,1.-x*x*.72))+.011/(1.+crease*crease);
  float2 foot = float2(max(0.,abs(d.x)-.180)/.066,(d.y-1.15*height)/.020);
  d = (d-float2(.003,-.026))/float2(.30,.105);
  return (.59*exp(-dot(foot,foot))+.36*exp(-2.1*dot(d,d)))*(1.-smoothstep(.02,.34,paw.z));
}

fragment float4 fs_main(VOut f [[stage_in]], constant U &u [[buffer(0)]]) {
#if PART == 6
  float2 entrance = u.look_entrance.zw;
  float cast = max(contactShadow(f,entrance,u.paw[0],u.shift_tilt.z),contactShadow(f,entrance,u.paw[1],u.shift_tilt.w));
  float a = min(.94,cast)*smoothstep(-.067,-.027,entrance.x);
  return float4(float3(.055,.026,.039)*a,a);
#else
  float3 n = normalize(f.normal);
#if PART == 2
  // The lids move over the eye. Its pupil and catchlights keep their shape and disappear behind the upper lid first.
  float2 mood = u.mood_lids.xy;
  float shut = f.piece == 0 ? u.mood_lids.z : u.mood_lids.w;
  float arch = f.local.x*f.local.x;
  float seam = lidHeight(f.piece == 0 ? -f.local.x : f.local.x)*shut;
  float curve = max(0.,1.-arch*(1.+.36*shut));
  float aperture = 1.09*(1.-shut)*sqrt(curve);
  float top = seam + aperture*(1.-.125*mood.y);
  float bottom = seam - aperture;
  float gap = min(top-f.local.y,f.local.y-bottom);
  float feather = max(.012,fwidth(gap));
  if (gap <= 0.) discard_fragment();
  float3 iris = eye(f,u,n);
  iris *= 1.-(.26+.58*shut)*(1.-smoothstep(0.,.15+.21*shut,top-f.local.y));
  iris = mix(float3(.07,.049,.087),iris,smoothstep(0.,feather,gap));
  return float4(iris*mix(.63,1.,f.shade),1.);
#elif PART == 3 || PART == 4
  return float4(pawColor(f,n),1.);
#else
  return float4(coat(f,u,n)*mix(.51,1.,f.shade),1.);
#endif
#endif
}
