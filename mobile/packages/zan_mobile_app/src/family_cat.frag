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
in vec2 texCoord;
#elif PART == 6
in vec2 xy;
#else
in vec3 normal, local;
in vec2 eyelid;
in float strand, innerEar, shade, backlight;
flat in int piece;
#endif
in float clipDistance;
vec4 fs_blit(BlitVOut f, sampler2D g_tex) {
  if (f.uv.y < 0. || f.uv.y > 1.) return vec4(0.);
  return texture(g_tex, f.uv);
}

vec3 coat(VOut f, UData u, vec3 n) {
  vec2 lids = u.mood_lids.zw;
  float light = max(0., dot(n, vec3(-.54,.74,.4)));
  float rim = 1. - clamp(n.z,0.,1.);
  float socket = length(vec3(abs(f.local.x),f.local.yz) - eyeCenter);
  float occlusion = max(smoothstep(.28,.5,socket),f.local.x < 0. ? lids.x : lids.y);
  vec3 ink = vec3(.067,.049,.087) + vec3(.168,.157,.209)*light*light;
  ink += vec3(.32,.15,.1)*pow(max(0., .21-n.y),3.);
  ink += vec3(.12,.10,.26)*rim*rim;
  float edge = pow(rim,4.);
  vec3 sun = mix(vec3(1.,.39,.025),vec3(1.,.65,.16),clamp(n.y+.15,0.,1.));
  ink += sun * (edge*.84 + rim*rim*.31);
  ink *= mix(.46,1.,occlusion);
  // A little light comes through the thin velvet at the tips.
  float ear = smoothstep(.55,1.14,f.local.y)*smoothstep(.34,.59,abs(f.local.x));
  ink += ear*vec3(.048,.015,.019);
  ink = mix(ink, vec3(.24,.11,.16), f.innerEar*.63);
  if (f.eyelid.x > 0.) {
    float y = f.eyelid.y;
    float cheek = exp(-8.*(y+.31)*(y+.31));
    ink += vec3(.19,.14,.17)*cheek*f.eyelid.x;
    ink *= 1.-.94*smoothstep(0.,.7,f.eyelid.x)*exp(-156.*y*y);
  }
  return ink*(1.+f.strand*.60);
}

vec3 pawColor(VOut f, vec3 n, bool is_mesh) {
  float key = max(0., dot(n, vec3(-.54,.74,.4)));
  float edge = 1.-clamp(n.z,0.,1.);
  if (is_mesh && f.piece >= 6) {
    // Soft, slightly mottled skin. The light stays in the sky as the paw rotates. The crease around each pad stays
    // in shadow.
    vec3 cell = fract(floor(f.local*(f.piece == 6 ? 65. : 29.))*.1031);
    cell += dot(cell,cell.yzx+33.33);
    float grain = fract((cell.x+cell.y)*cell.z);
    float crease = smoothstep(.13,.72,f.local.z);
    float fill = max(0.,dot(n,vec3(-.38,.52,.76)));
    vec3 rose = mix(vec3(.21,.105,.145),vec3(.77,.425,.395),.14+.5*key+.36*fill);
    rose += vec3(.13,.06,.046)*max(0.,-n.y);
    rose += vec3(.14,.1,.09)*pow(fill,12.)*(.6+.8*grain);
    return rose*(.57+.43*crease+.12*(grain-.5));
  }
  vec3 fur = vec3(.085,.062,.11) + vec3(.2,.175,.23)*key*key;
  if (f.piece == 1) {
    fur = vec3(.111,.073,.102) + vec3(.125,.114,.145)*key*key;
    fur += vec3(.070,.052,.075)*(.56+.44*n.z)*smoothstep(-1.,-.10,f.local.y);
    fur += vec3(.35,.17,.082)*edge*edge*smoothstep(-.66,.38,f.local.y);
  } else fur += vec3(.17,.075,.055)*max(0.,-n.y);
  // The longest guard hairs transmit a warm rim without turning their individual tapered ends into white specks.
  vec3 rim = vec3(.94,.55,.29)*pow(edge,3.)*f.backlight;
  return (fur*(1.+f.strand*.66) + rim*(1.+f.strand*(f.piece == 1 ? .12 : .66)))*f.shade;
}

vec3 eye(VOut f, UData u, vec3 n) {
  float pet = u.pose_pet.w;
  vec2 mood = u.mood_lids.xy;
  vec2 look = u.look_entrance.xy;
  // The pupil is a patch on the globe. Let it foreshorten as it turns.
  vec2 focus = mix(look,vec2(look.x*.23,.16),pet);
  focus.x += (f.piece == 0 ? .075 : -.075)*mood.x;
  vec3 gaze = vec3(focus, sqrt(max(0.,1.-dot(focus,focus))));
  vec3 sphere = normalize(n * vec3(1.,1.,.76));
  float radius = distance(sphere, gaze)/(1.+.2*mood.x+.045*mood.y);
  float pupil = 1.-smoothstep(.445,.46,radius);
  float fill = clamp(.38 + dot(n,vec3(-.3,.42,.46)),0.,1.);
  vec3 cream = mix(vec3(.97,.61,.22),vec3(1.,.961,.803),fill);
  cream += vec3(.05,.065,.11) * pow(max(0.,dot(n,normalize(vec3(-.5,.6,1.)))),8.);
  vec3 iris = vec3(.042,.024,.065) + vec3(.123,.09,.15)*smoothstep(.0,.9,n.y);
  iris += vec3(.25,.116,.04) * pow(min(1.,radius/.46),5.) * max(0.,focus.y-sphere.y);
  // A broad reflection of the sky and a thin amber bounce at the rim.
  vec2 r = (sphere.xy-focus)*vec2(1.,1.16);
  iris += vec3(.11,.09,.15)*smoothstep(.02,.38,r.y+.45*r.x*r.x);
  iris += vec3(.17,.07,.046)*smoothstep(.31,.415,radius)*smoothstep(.0,.38,-r.y);
  cream *= 1.-.14*pow(1.-clamp(n.z,0.,1.),2.);
  vec3 c = mix(cream, iris, pupil);
  vec2 reflection = (sphere.xy - focus*.7) * vec2(1.,1.2);
  reflection.y += .135*pet;
  float sparkle = length(reflection-vec2(-.1,.235));
  c += vec3(.95,.92,.84)*(1.-smoothstep(.061,.074,sparkle));
  c += vec3(.65,.64,.71)*(1.-smoothstep(.019,.030,length(reflection-vec2(.035,.285))));
  c += vec3(.29,.24,.24)*exp(-9.*sparkle);
  return c;
}

float contactShadow(VOut f, vec2 entrance, vec4 paw, float tilt) {
  vec2 d = f.local.xy-paw.xy-vec2(0.,entrance.x+entrance.y);
  d.y -= tilt*d.x;
  float x = d.x/.25;
  float crease = (abs(d.x)-step(.075,abs(d.x))*.15)/.030;
  float height = .019-.007*sign(paw.x)-.078*sqrt(max(0.,1.-x*x*.72))+.011/(1.+crease*crease);
  vec2 foot = vec2(max(0.,abs(d.x)-.180)/.066,(d.y-1.15*height)/.020);
  d = (d-vec2(.003,-.026))/vec2(.30,.105);
  return (.59*exp(-dot(foot,foot))+.36*exp(-2.1*dot(d,d)))*(1.-smoothstep(.02,.34,paw.z));
}


vec4 fs_p6(ShadowVOut f, UData u) {
  VOut v;
  v.local = vec3(f.local_xy, 0.);
  vec2 entrance = u.look_entrance.zw;
  float shadowValue = max(contactShadow(v, entrance, u.paw[0], u.shift_tilt.z),
                   contactShadow(v, entrance, u.paw[1], u.shift_tilt.w));
  float a = min(.94, shadowValue) * u.frame.w;
  return vec4(vec3(.055, .026, .039) * a, a);
}

vec4 fs_coat(VOut f, UData u) {
  return vec4(coat(f, u, normalize(f.normal)) * mix(.51, 1., f.shade), 1.);
}

vec4 fs_eye(VOut f, UData u) {
  vec2 mood = u.mood_lids.xy;
  float shut = f.piece == 0 ? u.mood_lids.z : u.mood_lids.w;
  float arch = f.local.x * f.local.x;
  float seam = lidHeight(f.piece == 0 ? -f.local.x : f.local.x) * shut;
  float curve = max(0., 1. - arch * (1. + .36 * shut));
  float aperture = 1.09 * (1. - shut) * sqrt(curve);
  float top = seam + aperture * (1. - .125 * mood.y);
  float bottom = seam - aperture;
  float gap = min(top - f.local.y, f.local.y - bottom);
  float feather = max(.012, fwidth(gap));
  if (gap <= 0.) discard;
  vec3 color = eye(f, u, normalize(f.normal));
  color *= 1. - (.26 + .58 * shut) * (1. - smoothstep(0., .15 + .21 * shut, top - f.local.y));
  color = mix(vec3(.07, .049, .087), color, smoothstep(0., feather, gap));
  return vec4(color * mix(.63, 1., f.shade), 1.);
}

vec4 fs_paw(VOut f) {
  return vec4(pawColor(f, normalize(f.normal), true), 1.);
}

vec4 fs_pawfur(VOut f) {
  return vec4(pawColor(f, normalize(f.normal), false), 1.);
}

#if PART == 7
uniform highp sampler2D g_tex;
#endif
out vec4 pixelColor;
void main() {
  if (clipDistance < 0.) discard;
#if PART == 7
  pixelColor = fs_blit(BlitVOut(vec4(0.), texCoord, clipDistance), g_tex);
#elif PART == 6
  pixelColor = fs_p6(ShadowVOut(vec4(0.), xy), data);
#else
  VOut f = VOut(vec4(0.), normal, local, eyelid, strand, innerEar, shade, backlight, clipDistance, piece);
#if PART == 2
  pixelColor = fs_eye(f, data);
#elif PART == 3
  pixelColor = fs_paw(f);
#elif PART == 4
  pixelColor = fs_pawfur(f);
#else
  pixelColor = fs_coat(f, data);
#endif
#endif
}
