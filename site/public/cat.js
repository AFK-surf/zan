// The sunset cat. Meshes and tapered strands are built from vertex and
// instance indices, so the GPU only needs the current pose.
(function () {
  "use strict";

  const canvas = document.querySelector(".hero-art canvas");
  if (!canvas || !window.IntersectionObserver || !window.ResizeObserver) return;
  const frames = document.querySelectorAll(".hero-art .cat, .night-peek .cat");
  const visible = new Set();
  let art, rim;
  const reduced = matchMedia("(prefers-reduced-motion: reduce)");
  const halfWidth = 1.18, topY = 1.6775;
  const arc = new Float32Array(33);

  // The two globes and their shadows share one placement, in head radii.
  const eyeCenter = "vec3(.344, .178, .641)";
  const lidCurve = `
    float lidHeight(float x) {
      return .245-.3*x*x+.09*x;
    }`;
  const vertex = `#version 300 es
    precision highp float;
    uniform highp int part; // head, coat, eyes, paw, paw fur, guard hairs, contact shadows
    uniform float edgeY[${arc.length}];
    uniform vec2 entrance; // head rise and extra lift to clear the ledge
    uniform float scaleY;
    uniform vec3 pose; // tilt, turn, lift
    uniform float pet;
    uniform vec4 stroke; // fingertip xy, displacement since the coat last caught up
    uniform vec2 ears, sway, headShift;
    uniform vec4 paws[2]; // wrist xy, reach and uncurl
    uniform vec2 rimTilt;
    uniform vec2 mood, lids; // curiosity, focus and the two eyelids
    uniform float pixel; // one canvas pixel, in head radii
    uniform int pieces; // paw meshes to draw
    out vec3 normal, local;
    out vec2 eyelid;
    out float strand, innerEar, shade, backlight, lift;
    flat out int piece;
    const float pi = 3.14159265;
    ${lidCurve}

    mat2 rotate(float a) {
      float c = cos(a), s = sin(a);
      return mat2(c,s,-s,c);
    }

    vec3 toWorld(vec3 p) {
      p.xy = rotate(pose.x) * p.xy;
      p.xz = rotate(-pose.y) * p.xz;
      p.yz = rotate(-pose.z) * p.yz;
      return p;
    }

    // Longitude starts at the forehead. Pull two rounded points out of
    // the same ellipsoid so there is no seam where the ears swivel.
    void sculpt(vec2 uv, out vec3 p, out vec3 n, out float ear) {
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

      // Differentiate the surface once at each root, including the bend of
      // the ear. Both the light and the comb follow its changing slope.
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

    // The brow fans out from the bridge of the nose, the cheeks sweep
    // down and the ears have their own nap running towards each tip.
    vec3 comb(vec3 p, vec3 n, float ear, vec3 jitter) {
      vec2 flow = vec2(3.*p.x, 4.*(p.y-.24) - 1.65*abs(p.x));
      vec2 tuft = vec2(3.*(.79*sign(p.x)-p.x), 1.);
      flow = mix(normalize(flow), tuft, smoothstep(.025,.46,ear));
      float wave = sin(dot(p,vec3(22.,16.,11.))) + .7*sin(dot(p,vec3(47.,-32.,23.)));
      float lock = sin(dot(p,vec3(96.,67.,-58.)) + 1.4*wave);
      flow = rotate(.20*wave + .18*lock + .54*(jitter.x-.5)) * flow;
      vec3 brush = vec3(flow, -.44);
      vec3 tangent = brush - dot(brush,n)*n;
      return tangent + n*(.31 + .27*jitter.y + .14*lock);
    }

    // Comb the coat in the moving frame of the foreleg and each digit.
    vec3 nap, surface;
    float pile, overhang;

    // One continuous coat. Three short partings start at the contact
    // edge and disappear into the uninterrupted back of the paw.
    void foldToes(inout vec3 p, float fold, float side, float lift, float rest) {
      float x = p.x + side*.002;
      float seam = abs(x) < .066 ? 0. : sign(x)*.131;
      float d = x-seam*(1.-.32*p.y);
      float q = d/.031;
      float valley = 1./(1.+q*q);
      float tip = 1.-smoothstep(-.04,.073,p.y);
      float split = fold*tip*valley;
      // Indent each cleft in depth. Lift the contact edge just a little.
      vec2 cut = vec2(.011,-.050);
      normal.x += 2.*q*valley*split*dot(normal.yz,cut)/.031;
      p.yz += cut*split;
      p.y += .045*fold-(.026+.007*side)*rest+.112*lift;
      p.z += .067*fold+.075*lift*local.y;
      shade *= 1.-.85*fold*tip/(1.+d*d*14000.);
      nap = mix(nap,vec3(3.3*x-.32*split*q,-1.12,.45),fold);
      pile *= 1.-fold*(.15+.60*tip+.13*smoothstep(.64,.99,abs(local.x)));
    }

    float folded(float open) {
      return 1.-smoothstep(.035,.86,open);
    }

    float tucked(float open) {
      return 1.-smoothstep(.07,.62,open);
    }

    vec3 pawSurface(vec2 uv, int index, int hand) {
      vec4 paw = paws[hand];
      float side = hand == 0 ? -1. : 1.;
      float reach = clamp(paw.z, 0., 1.);
      float open = clamp(paw.w, 0., 1.);
      float fold = folded(open);
      overhang = index == 1 ? fold : float(index >= 2 && index != 6);
      float size = 1.15+.02*reach;
      float roll = (side*.79-paw.x)*.84 + side*.26*reach;
      roll += rimTilt[hand]*(1.-smoothstep(0.,.85,reach));
      float turn = side*(.05+.29*reach);
      float flip = .79-.63*open;
      vec3 heel = vec3(0.,.025,.064+.092*smoothstep(.025,.61,open));
      vec3 heelRadius = vec3(.097,.076,.039);
      vec3 bean = vec3(.039,.047,.026);
      vec2 axis = rotate(roll)*vec2(0.,1.);
      vec3 wrist = vec3(paw.xy,1.+.07*reach);
      float angle = 2.*pi*uv.x;
      vec3 palm = vec3(.218+.013*open,.197+.04*open,.154+.012*open);
      nap = vec3(0.,1.,0.);
      pile = 1.;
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
        local = vec3(cos(angle)*cos(lat),sin(lat),sin(angle)*cos(lat));
        vec2 slope = vec2(0.);
        float height = palm.y*local.y;
        if (index == 0) {
          float t = uv.y;
          vec2 base = vec2(side*.78,-.59);
          vec2 bend = paw.xy - axis*.205;
          vec2 a = mix(base,bend,t), b = mix(bend,paw.xy,t);
          wrist.xy = mix(a,b,t);
          axis = normalize(b-a);
          // The foreleg keeps its girth when the toes spread. Blend
          // into the wrist without pinching the middle of the limb.
          vec2 foreleg = vec2(.25,.19);
          float along = smoothstep(0.,1.,t);
          vec2 wristRadius = palm.xz*(1.-.09*fold);
          radius.xz = mix(foreleg,wristRadius,along);
          slope = (wristRadius-foreleg)*3.*t*(1.-t)*size/length(b-a);
          height = -length(wrist.xy-paw.xy)/size;
          turn *= along;
        }
        vec3 v = local*radius;
        normal = local/radius;
        if (index == 1 && local.y < 0.) {
          // A little flattening where the toes bear weight. Retain more
          // of the arc at the shorter outer toes.
          float pressure = .62*rest;
          radius.y = mix(radius.y,.078,rest);
          v.y = radius.y*local.y;
          v.xz *= sqrt(1.+pressure*local.y*local.y);
          normal.xz = v.xz/(radius.xz*radius.xz);
          normal.y = local.y*(1.-pressure+2.*pressure*local.y*local.y)/radius.y;
        }
        normal.y -= dot(local.xz*slope,normal.xz);
        normal = normalize(normal);
        // The short coat under the heel follows its moving footprint.
        float rim = length(vec2(v.x,height-(rotate(flip)*heel.yz).x)/heelRadius.xy);
        float contact = smoothstep(.13,.43,open)*smoothstep(.1,.63,local.z);
        local.y = height/palm.y;
        shade = 1.-.27*contact*(1.-smoothstep(.85,1.35,rim));
        pile *= 1.-contact*(1.-smoothstep(.76,1.32,rim));
        nap.x = 2.6*v.x;
        nap.y *= 1.-.72*contact*(1.-smoothstep(1.,1.47,rim));
        pile *= 1.-.52*smoothstep(.6,1.,local.y)*open;
        backlight = .74;
        if (index == 1 && fold > 0.) {
          foldToes(v,fold,side,lift,rest);
          normal = normalize(normal);
          backlight *= 1.-fold*(1.-smoothstep(-.38,.86,local.y));
        }
        v.xz = rotate(turn)*v.xz;
        normal.xz = rotate(turn)*normal.xz;
        nap.xz = rotate(turn)*nap.xz;
        mat2 frame = mat2(axis.y,-axis.x,axis);
        v.xy = frame*v.xy;
        normal.xy = frame*normal.xy;
        surface = normal;
        nap.xy = frame*nap.xy;
        return wrist + size*v;
      }

      float lat = (uv.y-.5)*pi;
      local = vec3(cos(angle)*cos(lat),sin(angle)*cos(lat),sin(lat));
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
        // Short, overlapping knuckles lie on one arc. Let the outer
        // pair roll around the sides as the toes uncurl.
        offset = vec3(digit*(.08-.005*open),.154-.037*outer,.053+.031*open);
        offset.y -= (.024+.012*outer)*open+.009*sign(spread)*reach;
        offset.z -= (.008*outer+.005*spread)*open;
        fan = -digit*(.09+.4*open);
        offset.xy += rotate(fan)*vec2(0.,.076*open);
        curl = mix(1.65+.11*outer+.055*spread,.064+.12*outer+.04*spread,open);
        bank = -digit*(.047+.088*outer)*open;
        tuck = .078-.044*outer;
        padLift = .079*scale;
      }
      vec3 v = local*radii;
      normal = normalize(local/radii);
      if (index == 6) {
        // One soft pad. A broad triangular base with a shallow split
        // at the top and three rounded lobes across the heel. Attenuate
        // both harmonics towards the crown, including their slopes.
        vec2 q = local.xy;
        float x = q.x*q.x, y = q.y*q.y;
        float s = 1.+.064*q.y*(y-3.*x) - .048*q.y*(y*y-10.*x*y+5.*x*x);
        vec2 ds = .064*vec2(-6.*q.x*q.y,3.*(y-x))
                - .048*vec2(20.*q.x*q.y*(x-y),5.*(x*x-6.*x*y+y*y));
        v.xy *= s;
        normal = normalize(vec3((q-ds*dot(q,q)/(s+dot(q,ds)))/s,local.z)/radii);
        float cleft = .01*exp(-1350.*v.x*v.x)*max(0.,v.y/.076);
        v.y -= cleft;
        normal.x -= 2700.*v.x*cleft*normal.y;
      } else if (pad) {
        // The soft pad sits partway inside its toe, broadest at its base.
        v.x *= 1.-.07*local.y;
        normal.y += .057*local.x*normal.x;
        v.y -= .014*open;
        v.z += padLift;
      } else {
        // Keep the entire crown round. Only widen the underside where
        // the digit merges with the palm.
        float base = max(-local.y,0.);
        v.x *= 1.+.16*base*base*open;
        normal.y += .32*base*local.x*normal.x*open;
        float rim = length((v.xy+vec2(0.,.014*open))/(bean.xy*radii.z/.087));
        float front = smoothstep(.18,.54,local.z);
        pile *= 1.-front*(1.-smoothstep(.71,1.28,rim));
        nap.xy = mix(nap.xy,local.xy,.83*front*(1.-smoothstep(1.17,1.67,rim)));
        shade = 1.-.23*front*(1.-smoothstep(.88,1.4,rim));
      }
      if (pad && part == 4) {
        // Tiny tufts grow up around the contact line, then lean over
        // the very edge of the skin. Follow the pad through the curl.
        vec2 rim = normalize(normal.xy);
        v.xy += rim*.004;
        v.z -= .007;
        nap = vec3(-rim*(.44+.12*rim.y),1.);
        normal = normalize(vec3(-rim*.28,1.));
        shade = .96;
      }
      v.xz = rotate(bank)*v.xz;
      normal.xz = rotate(bank)*normal.xz;
      nap.xz = rotate(bank)*nap.xz;
      v.yz = rotate(curl)*v.yz;
      normal.yz = rotate(curl)*normal.yz;
      nap.yz = rotate(curl)*nap.yz;
      v.xy = rotate(fan)*v.xy;
      normal.xy = rotate(fan)*normal.xy;
      nap.xy = rotate(fan)*nap.xy;
      v += offset;
      v.yz = rotate(flip)*v.yz;
      // Curl the ends forward and down around the lip. The wrist stays
      // behind it. Apply the same motion to pads, skin and hair roots.
      if (toe > 0) v.yz += vec2(-tuck,.017)*(1.-open);
      normal.yz = rotate(flip)*normal.yz;
      surface = normalize(normal);
      nap.yz = rotate(flip)*nap.yz;
      if (!pad) {
        // The palm blocks the sunset when the toes curl over it.
        backlight = (.09+.7*open)*smoothstep(-.45,.48,local.y);
        // Round the junction of each toe with the palm. As the toe
        // sinks into the palm, match its surface, light and fur flow.
        vec3 q = v/palm;
        vec3 gradient = q/palm;
        float gap = (dot(q,q)-1.)/max(.01,2.*length(gradient));
        float root = max(1.-smoothstep(-.03,.089,gap),smoothstep(.08,.78,-local.y))*open;
        vec3 up = normalize(gradient);
        float blend = clamp(.048-gap,0.,.086);
        v += up*(open*blend*blend/(4.*.048));
        normal = normalize(mix(normal,up,root));
        nap = mix(nap,vec3(2.6*v.x,1.,0.),root*.8);
        // Hair lies over the dome. The longest tufts are in the folds.
        float crown = smoothstep(.13,.94,local.y);
        pile *= 1.-.24*smoothstep(.42,.94,abs(local.x));
        nap *= 1.-.56*crown;
        pile *= 1.-.28*crown;
        shade = mix(shade,1.,root);
        // Keep the knuckles under a common nap until the toes fan out.
        float joined = (1.-smoothstep(.50,.93,open))*smoothstep(.13,.68,local.y);
        normal = normalize(mix(normal,up,.62*joined));
        nap = mix(nap,vec3(1.6*v.x,-.83,.52),joined);
        pile += .4*joined;
      }
      // The individual digits and pads emerge as the folded coat lifts.
      float hidden = tucked(open);
      v = mix(v, v*vec3(.8,.65,.46)+vec3(0.,.037,.04),hidden);
      pile *= 1.-hidden;
      v.xz = rotate(turn)*v.xz;
      normal.xz = rotate(turn)*normal.xz;
      surface.xz = rotate(turn)*surface.xz;
      nap.xz = rotate(turn)*nap.xz;
      v.xy = rotate(roll)*v.xy;
      normal.xy = rotate(roll)*normal.xy;
      surface.xy = rotate(roll)*surface.xy;
      nap.xy = rotate(roll)*nap.xy;
      return wrist + size*v;
    }

    // Soft shadow cast by each paw onto the cheeks and eyes.
    float shadow(vec2 p, vec2 wrist) {
      vec2 d = p - wrist - vec2(.03,-.025);
      return smoothstep(.15,.41,length(d));
    }

    void main() {
      vec3 p;
      eyelid = vec2(0.);
      strand = 0.;
      innerEar = 0.;
      shade = 1.;
      backlight = 0.;
      lift = 0.;
      piece = 0;
      if (part == 6) {
        // A narrow strip on the paper carries both soft contact shadows
        // and reaches every soft edge, to premultiply it.
        int i = gl_VertexID/2;
        float x = (2.*float(i)/${arc.length-1}.-1.)*${halfWidth};
        float y = edgeY[i]+(gl_VertexID%2 == 0 ? 2.*pixel : -.27);
        local = vec3(x,y,0.);
        gl_Position = vec4(x/${halfWidth},1.+(y-${topY})*scaleY,0.,1.);
        return;
      } else if (part == 3) {
        // The foreleg comes last. Its soft end can pass in front of the toes.
        piece = (gl_InstanceID/48+1)%pieces;
        vec2 uv = vec2(float(gl_VertexID/2)/48.,
                       float(gl_InstanceID/2%24 + gl_VertexID%2)/24.);
        p = pawSurface(uv,piece,gl_InstanceID%2);
      } else if (part == 4) {
        int id = gl_InstanceID/2;
        piece = id%12;
        if (piece >= 10) piece = 6+max(0,(id/12)%6-1);
        else if (piece > 5) piece = piece%2;
        vec3 seed = random3(float(id));
        // Reuse the hidden pads' and toes' strands on the folded coat.
        float open = paws[gl_InstanceID%2].w;
        if (piece >= 2 && fract(float(id)*.618034) < tucked(open)) piece = 1;
        vec2 uv = seed.xy;
        if (piece == 0) uv.y = sqrt(uv.y);
        else if (piece == 1) uv.y = .5+asin(mix(uv.y,2.*uv.y-1.,folded(open)))/pi;
        else if (piece >= 6) uv.y = .47+.145*uv.y;
        else uv.y = acos(1.-2.*uv.y)/pi;
        p = pawSurface(uv,piece,gl_InstanceID%2);
        vec3 jitter = random3(float(id)+32768.);
        // Dense down and a few fine, longer hairs. Curl the tips in
        // small groups, keeping the roots fixed while the paw rolls.
        float wave = sin(dot(local,vec3(8.,6.,-5.)));
        float lock = sin(dot(local,vec3(18.,-11.,-9.))+1.8*wave);
        float guard = pow(seed.z,4.);
        float t = float(gl_VertexID/2)*.5;
        vec3 brush = nap;
        brush.xy = rotate(.23*wave+.21*lock+.64*(jitter.x-.5))*brush.xy;
        vec3 growth = brush+surface*(.38+.31*jitter.y+.085*lock-dot(brush,surface));
        float crest = piece == 1 ? smoothstep(.70,.99,local.y)*folded(open) : 0.;
        growth.xy += vec2(.21*lock,-.25+.19*crest)*t*(.42+guard);
        float len = pile*(.031+.058*guard);
        if (piece >= 6) {
          growth = brush;
          growth.xy += .31*(jitter.xy-.5)*t;
          len = .009+.017*seed.z;
        }
        vec2 width = normalize(vec2(-growth.y,growth.x))*(piece >= 6 ? .00085 : mix(.0014,.00081,guard));
        p += growth*len*t;
        p.xy += (gl_VertexID%2 == 0 ? width : -width)*(1.-t);
        strand = (jitter.z-.5)*.6-.29+t*(.84+.36*guard)+.09*wave;
        normal = normalize(normal+growth*(.18*guard+.11*(jitter.z-.5)));
      } else if (part == 2) {
        piece = gl_InstanceID%2;
        float angle = float(gl_VertexID/2) * pi / 48.;
        float lat = float(gl_InstanceID/2 + gl_VertexID%2) * pi/48. - pi*.5;
        local = vec3(cos(angle)*cos(lat), sin(angle)*cos(lat), sin(lat));
        vec3 radii = vec3(.34, .321, .252);
        vec3 center = ${eyeCenter};
        if (piece == 0) center.x = -center.x;
        vec3 offset = toWorld(local*radii);
        p = toWorld(center) + offset;
        normal = toWorld(local/radii);
        // Project the eyelids in the camera plane so they cover the
        // far side of the globe as well, even on a sharp turn.
        local.xy = rotate(-pose.x)*offset.xy/radii.xy;
      } else {
        vec2 uv;
        bool wispy = part == 5;
        int root = wispy ? gl_InstanceID+200000 : gl_VertexID/3;
        float id = float(root);
        vec3 seed = random3(id);
        if (part != 0) {
          uv = vec2((seed.x-.5)*4.4, seed.y*1.87-.4);
          // Extra roots on the stretched surfaces of the ears.
          if (root%4 == 0) {
            uv = vec2(.72+(seed.x-.5)*.92, seed.y*.91-.36);
            if (root%8 == 0) uv.x = -uv.x;
          }
        } else {
          uv = vec2(float(gl_VertexID/2)/96. - 1.,
                    float(gl_InstanceID + gl_VertexID%2)/96. - .5) * pi;
        }
        vec3 n;
        float ear;
        sculpt(uv, local, n, ear);
        normal = toWorld(n);
        p = toWorld(local);
        // As the eye closes, the short facial coat rolls over the globe.
        // Use the same projection and crease as the aperture below.
        float shut = local.x < 0. ? lids.x : lids.y;
        float lid = 0.;
        if (shut > 0. && local.z > 0.) {
          float side = local.x < 0. ? -1. : 1.;
          vec3 center = ${eyeCenter};
          center.x *= side;
          vec2 v = rotate(-pose.x)*(p.xy-toWorld(center).xy)/vec2(.34,.321);
          v.y -= lidHeight(side*v.x)*shut;
          lid = shut*smoothstep(.01,.15,abs(local.x))*(1.-smoothstep(.02,1.1,dot(v,v)));
          float cheek = lid*exp(-6.*(v.y+.34)*(v.y+.34));
          float fold = lid*exp(-87.*v.y*v.y);
          p.z += .086*lid+.056*cheek-.023*fold;
          vec2 slope = lid*v*vec2(.9,.86);
          slope.y += 2.15*cheek*(v.y+.34)-12.*v.y*fold;
          normal = normalize(normal+vec3(rotate(pose.x)*slope,0.));
          eyelid = vec2(lid, v.y);
        }
        // Press the skin and the roots together. The tips part around
        // the fingertip and lie down along the short wake of the stroke.
        float pressure = 0.;
        vec2 brush = vec2(0.);
        if (pet > 0.) {
          vec2 d = p.xy - stroke.xy;
          vec2 trail = stroke.zw;
          float along = clamp(-dot(d,trail)/(.001+dot(trail,trail)),0.,1.);
          vec2 r = (d+trail*along)*vec2(3.45,4.);
          float falloff = max(0.,1.-dot(r,r));
          float weight = pet*(1.-.57*along)*falloff;
          pressure = weight*falloff;
          p -= normal*(.046*pressure);
          normal = normalize(normal-vec3(.63*weight*r,0.));
          brush = (1.25*r+5.6*trail-vec2(0.,.19))*weight;
        }
        if (part != 0) {
          vec3 jitter = random3(id+8192.);
          vec3 growth = toWorld(comb(local,n,ear,jitter));
          float socket = length(vec3(abs(local.x),local.yz) - ${eyeCenter});
          // Short pile uses one triangle. Longer locks have a joint midway
          // up the shaft, so the root stays planted when the tip trails.
          float guard = wispy ? .82+.6*seed.z : seed.z*seed.z*seed.z;
          float hairLength = (.026+.064*guard)*max(smoothstep(.315,.408,socket),.75*lid);
          if (lid > 0.) {
            vec2 fan = vec2(.8*sign(local.x),-.06+.74*(jitter.y-.5));
            growth.xy = mix(growth.xy,fan,.74*lid);
            growth += normal*max(0.,.34-dot(normal,growth));
          }
          hairLength *= 1.-.36*innerEar;
          int corner = wispy ? gl_VertexID : gl_VertexID%3;
          float t = wispy ? float(corner/2)*.5 : float(corner/2);
          vec2 drag = vec2(sway.x*(.55+p.y),sway.y-sway.x*p.x);
          drag *= (.22+.78*guard)*(.72+.52*jitter.x);
          if (wispy) drag += vec2((jitter.y-.5)*.47,-.19);
          growth.xy += drag*t;
          if (pressure > 0.) {
            growth.xy = growth.xy*(1.-.36*pressure) + brush*(.66+.34*t);
            // Keep the comb tangent to the dent, with enough loft that
            // even the shortest hairs stay above the displaced skin.
            float loft = .28+.22*jitter.y-.14*pressure;
            growth += normal*max(0.,loft-dot(normal,growth));
          }
          vec2 width = normalize(vec2(-growth.y, growth.x))*mix(.00153,.00088,min(guard,1.));
          p += growth*hairLength*t;
          p.xy += (corner%2 == 0 ? width : -width)*(1.-t);
          strand = (jitter.z-.5)*.75 - .5 + t*(.98 + guard*.25);
          normal = normalize(normal+growth*(.28*guard+.12*(jitter.z-.5)));
        }
        strand -= .24*pressure;
      }
      bool paw = part == 3 || part == 4;
      if (!paw) {
        p.xy += headShift;
        shade = min(shadow(p.xy,paws[0].xy), shadow(p.xy,paws[1].xy));
      }
      p.y += entrance.x + (paw ? entrance.y : 0.);
      // Only the digits pass in front, and only once they have lifted
      // above the rim on entry. The remaining silhouette follows the SVG.
      lift = paw ? .26*overhang*smoothstep(-.067,-.027,entrance.x) : 0.;
      gl_Position = vec4(p.x/${halfWidth}, 1.+(p.y-${topY})*scaleY, -p.z*.62, 1.);
    }`;

  const fragment = `#version 300 es
    precision highp float;
    uniform highp int part;
    uniform vec2 look, mood, lids;
    uniform float pet;
    uniform vec4 paws[2];
    uniform vec2 rimTilt;
    uniform vec2 entrance;
    uniform float edgeY[${arc.length}];
    uniform float pixel, height; // canvas pixel in head radii, canvas height
    in vec3 normal, local;
    in vec2 eyelid;
    in float strand, innerEar, shade, backlight, lift;
    flat in int piece;
    out vec4 color;
    ${lidCurve}

    vec3 coat(vec3 n) {
      float light = max(0., dot(n, vec3(-.54,.74,.4)));
      float rim = 1. - clamp(n.z,0.,1.);
      float socket = length(vec3(abs(local.x),local.yz) - ${eyeCenter});
      float occlusion = max(smoothstep(.28,.5,socket),local.x < 0. ? lids.x : lids.y);
      vec3 ink = vec3(.067,.049,.087) + vec3(.168,.157,.209)*light*light;
      ink += vec3(.32,.15,.1)*pow(max(0., .21-n.y),3.);
      ink += vec3(.12,.10,.26)*rim*rim;
      float edge = pow(rim,4.);
      vec3 sun = mix(vec3(1.,.39,.025),vec3(1.,.65,.16),clamp(n.y+.15,0.,1.));
      ink += sun * (edge*.84 + rim*rim*.31);
      ink *= mix(.46,1.,occlusion);
      // A little light comes through the thin velvet at the tips.
      float ear = smoothstep(.55,1.14,local.y)*smoothstep(.34,.59,abs(local.x));
      ink += ear*vec3(.048,.015,.019);
      ink = mix(ink, vec3(.24,.11,.16), innerEar*.63);
      if (eyelid.x > 0.) {
        float y = eyelid.y;
        float cheek = exp(-8.*(y+.31)*(y+.31));
        ink += vec3(.19,.14,.17)*cheek*eyelid.x;
        ink *= 1.-.94*smoothstep(0.,.7,eyelid.x)*exp(-156.*y*y);
      }
      return ink*(1.+strand*.60);
    }

    vec3 pawColor(vec3 n) {
      float key = max(0., dot(n, vec3(-.54,.74,.4)));
      float edge = 1.-clamp(n.z,0.,1.);
      if (part == 3 && piece >= 6) {
        // Soft, slightly mottled skin. The light stays in the sky as
        // the paw rotates. The crease around each pad stays in shadow.
        vec3 cell = fract(floor(local*(piece == 6 ? 65. : 29.))*.1031);
        cell += dot(cell,cell.yzx+33.33);
        float grain = fract((cell.x+cell.y)*cell.z);
        float crease = smoothstep(.13,.72,local.z);
        float fill = max(0.,dot(n,vec3(-.38,.52,.76)));
        vec3 rose = mix(vec3(.21,.105,.145),vec3(.77,.425,.395),.14+.5*key+.36*fill);
        rose += vec3(.13,.06,.046)*max(0.,-n.y);
        rose += vec3(.14,.1,.09)*pow(fill,12.)*(.6+.8*grain);
        return rose*(.57+.43*crease+.12*(grain-.5));
      }
      vec3 fur = vec3(.085,.062,.11) + vec3(.2,.175,.23)*key*key;
      if (piece == 1) {
        fur = vec3(.111,.073,.102) + vec3(.125,.114,.145)*key*key;
        fur += vec3(.070,.052,.075)*(.56+.44*n.z)*smoothstep(-1.,-.10,local.y);
        fur += vec3(.35,.17,.082)*edge*edge*smoothstep(-.66,.38,local.y);
      } else fur += vec3(.17,.075,.055)*max(0.,-n.y);
      // The longest guard hairs transmit a warm rim without turning
      // their individual tapered ends into white specks.
      vec3 rim = vec3(.94,.55,.29)*pow(edge,3.)*backlight;
      return (fur*(1.+strand*.66) + rim*(1.+strand*(piece == 1 ? .12 : .66)))*shade;
    }

    vec3 eye(vec3 n) {
      // The pupil is a patch on the globe. Let it foreshorten as it turns.
      vec2 focus = mix(look,vec2(look.x*.23,.16),pet);
      focus.x += (piece == 0 ? .075 : -.075)*mood.x;
      vec3 gaze = vec3(focus, sqrt(1.-dot(focus,focus)));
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

    float contact(vec4 paw, float tilt) {
      vec2 d = local.xy-paw.xy-vec2(0.,entrance.x+entrance.y);
      d.y -= tilt*d.x;
      float x = d.x/.25;
      float crease = (abs(d.x)-step(.075,abs(d.x))*.15)/.030;
      float height = .019-.007*sign(paw.x)-.078*sqrt(max(0.,1.-x*x*.72))+.011/(1.+crease*crease);
      vec2 foot = vec2(max(0.,abs(d.x)-.180)/.066,(d.y-1.15*height)/.020);
      d = (d-vec2(.003,-.026))/vec2(.30,.105);
      return (.59*exp(-dot(foot,foot))+.36*exp(-2.1*dot(d,d)))*(1.-smoothstep(.02,.34,paw.z));
    }

    // Coverage of this pixel above the horizon. Measure it from the pixel
    // itself, so every layer of skin and hair fades along the same line.
    float aboveLedge() {
      vec2 p = vec2(gl_FragCoord.x*pixel-${halfWidth},
                    ${topY}-(height-gl_FragCoord.y)*pixel);
      float u = clamp(p.x/${halfWidth}*.5+.5,0.,1.)*${arc.length-1}.;
      int i = min(int(u),${arc.length-2});
      float rise = edgeY[i+1]-edgeY[i];
      float slope = rise*${arc.length-1}./${2*halfWidth};
      float gap = p.y+lift-edgeY[i]-rise*(u-float(i));
      return clamp(gap/(pixel*sqrt(1.+slope*slope))+.5,0.,1.);
    }

    void main() {
      if (part == 6) {
        float shadow = max(contact(paws[0],rimTilt.x),contact(paws[1],rimTilt.y));
        float a = min(.94,shadow)*smoothstep(-.067,-.027,entrance.x);
        a *= 1.-aboveLedge();
        color = vec4(vec3(.055,.026,.039)*a,a);
        return;
      }
      float cover = aboveLedge();
      if (cover <= 0.) discard;
      vec3 n = normalize(normal);
      if (part == 2) {
        // The lids move over the eye. Its pupil and catchlights keep
        // their shape and disappear behind the upper lid first.
        float shut = lids[piece];
        float arch = local.x*local.x;
        float seam = lidHeight(piece == 0 ? -local.x : local.x)*shut;
        float curve = max(0.,1.-arch*(1.+.36*shut));
        float aperture = 1.09*(1.-shut)*sqrt(curve);
        float top = seam + aperture*(1.-.125*mood.y);
        float bottom = seam - aperture;
        float gap = min(top-local.y,local.y-bottom);
        float feather = max(.012,fwidth(gap));
        if (gap <= 0.) discard;
        vec3 iris = eye(n);
        iris *= 1.-(.26+.58*shut)*(1.-smoothstep(0.,.15+.21*shut,top-local.y));
        iris = mix(vec3(.07,.049,.087),iris,smoothstep(0.,feather,gap));
        color = vec4(iris*mix(.63,1.,shade),1.);
      } else if (part == 3 || part == 4) {
        color = vec4(pawColor(n),1.);
      } else {
        color = vec4(coat(n)*mix(.51,1.,shade),1.);
      }
      color.a = cover;
    }`;

  function renderer(gl) {
    const program = gl.createProgram();
    for (const [type, source] of [[gl.VERTEX_SHADER, vertex], [gl.FRAGMENT_SHADER, fragment]]) {
      const shader = gl.createShader(type);
      gl.shaderSource(shader, source);
      gl.compileShader(shader);
      gl.attachShader(program, shader);
      gl.deleteShader(shader);
    }
    gl.linkProgram(program);
    if (!gl.getProgramParameter(program, gl.LINK_STATUS)) {
      console.warn("Cat shader:", gl.getProgramInfoLog(program));
      return null;
    }

    gl.useProgram(program);
    const uniform = name => gl.getUniformLocation(program, name);
    const part = uniform("part"), pose = uniform("pose"), look = uniform("look");
    const lids = uniform("lids"), ears = uniform("ears");
    const hands = [uniform("paws[0]"), uniform("paws[1]")];
    const rimTilt = uniform("rimTilt");
    const sway = uniform("sway"), mood = uniform("mood");
    const pet = uniform("pet"), stroke = uniform("stroke"), headShift = uniform("headShift");
    const entrance = uniform("entrance"), edge = uniform("edgeY[0]"), scaleY = uniform("scaleY");
    const pixel = uniform("pixel"), height = uniform("height");
    const pieceCount = uniform("pieces");
    gl.enable(gl.BLEND);
    return function draw(x, y, turn, lift, tilt, closed, leftEar, rightEar, rise) {
      gl.viewport(0, 0, canvas.width, canvas.height);
      gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT);
      gl.uniform3f(pose, tilt, turn, lift);
      gl.uniform2f(look, x, y);
      gl.uniform1f(pet, comfort);
      const [curious, focused, left, right] = expression.value;
      const leftLid = clamp(left,closed,1), rightLid = clamp(right,closed,1);
      gl.uniform2f(lids, leftLid, rightLid);
      gl.uniform2f(ears, leftEar, rightEar);
      gl.uniform2fv(sway, fur.value);
      gl.uniform2f(mood, curious, focused);
      gl.uniform1fv(edge, arc);
      gl.uniform1f(scaleY, canvas.width/(halfWidth*canvas.height));
      gl.uniform1f(pixel, 2*halfWidth/canvas.width);
      gl.uniform1f(height, canvas.height);
      // Show both open paws on the way up. Curl the toes before the
      // wrists settle, easing back into the live pointer pose.
      const raised = 1-ease(.62,1,rise);
      const spread = 1-ease(.61,.83,rise);
      const offset = -1.92*Math.max(0,1-rise/.68)**3;
      gl.uniform2f(entrance, offset, .306*ease(.12,.46,rise)*raised);
      const live = 1-raised;
      // Lean away from a raised paw, then bow into the stroke. Project
      // the fingertip back into the same space as the coat roots.
      const shiftX = .034*live*(paws[0].value[2]-paws[1].value[2]);
      const shiftY = .061*(.90*raised+live*Math.max(paws[0].value[2],paws[1].value[2]))-.059*comfort;
      browTilt = tilt;
      browY = offset+shiftY;
      gl.uniform2f(headShift, shiftX, shiftY);
      gl.uniform4f(stroke, fingerX-shiftX, fingerY-browY, fingerX-trailX, fingerY-trailY);
      for (let i = 0; i < paws.length; i++) {
        const { value, home } = paws[i];
        gl.uniform4f(hands[i], home[0]*raised+value[0]*live, home[1]*raised+value[1]*live,
                     .90*raised+value[2]*live, spread*raised+value[3]*live);
      }
      gl.uniform2f(rimTilt, paws[0].tilt, paws[1].tilt);
      // The nearest colour wins, with the most coverage of any layer, so
      // the soft end of the foreleg can't cut through the toes behind it.
      gl.blendEquationSeparate(gl.FUNC_ADD, gl.MAX);
      gl.blendFunc(gl.ONE, gl.ZERO);
      gl.enable(gl.DEPTH_TEST);
      // Opaque shapes first, so hidden fur can fail the depth test early.
      gl.uniform1i(part, 3);
      // The forelegs and folded coats hide all nine toe and pad meshes.
      const pieces = spread || paws[0].value[3] > 0 || paws[1].value[3] > 0 ? 11 : 2;
      gl.uniform1i(pieceCount, pieces);
      gl.drawArraysInstanced(gl.TRIANGLE_STRIP, 0, 98, 2*pieces*24);
      if (leftLid < 1 || rightLid < 1) {
        gl.uniform1i(part, 2);
        gl.drawArraysInstanced(gl.TRIANGLE_STRIP, 0, 194, 96);
      }
      gl.uniform1i(part, 0);
      gl.drawArraysInstanced(gl.TRIANGLE_STRIP, 0, 386, 96);
      gl.uniform1i(part, 1);
      // Spend part of the coat budget on longer, jointed hairs.
      const strands = Math.min(125000, canvas.width * 110);
      gl.drawArrays(gl.TRIANGLES, 0, strands * 3);
      gl.uniform1i(part, 5);
      gl.drawArraysInstanced(gl.TRIANGLE_STRIP, 0, 5, Math.floor(strands/12));
      gl.uniform1i(part, 4);
      gl.drawArraysInstanced(gl.TRIANGLE_STRIP, 0, 5, 2*Math.floor(strands/7));
      gl.uniform1i(part, 6);
      // Premultiply the coat and lay the shadows under its soft edge.
      gl.disable(gl.DEPTH_TEST);
      gl.blendEquation(gl.FUNC_ADD);
      gl.blendFuncSeparate(gl.ONE_MINUS_DST_ALPHA, gl.DST_ALPHA, gl.ONE_MINUS_DST_ALPHA, gl.ONE);
      gl.drawArrays(gl.TRIANGLE_STRIP, 0, 2*arc.length);
    };
  }

  // One spring per axis. The eyes lead, the head catches up a beat later.
  // Small integration steps keep the same response at different frame rates.
  const star = [.64, .77];
  function spring(...home) {
    return { home, value: home.slice(), speed: home.map(() => 0) };
  }
  const eyes = spring(...star), head = spring(...star);
  const fur = spring(0, 0), expression = spring(0, 0, 0, 0);
  const paws = [-1, 1].map(side => ({ ...spring(.79*side, -.2, 0, 0), side, tilt: 0 }));
  let target = star;
  function follow({ value, speed }, goal, elapsed) {
    let moving = false;
    for (let i = 0; i < value.length; i++) {
      for (let t = elapsed; t > 0; t -= 1/120) {
        const dt = Math.min(t, 1/120);
        speed[i] += (100*(goal[i]-value[i]) - 10*speed[i])*dt;
        value[i] += speed[i]*dt;
      }
      if (Math.abs(goal[i]-value[i]) + Math.abs(speed[i])*.1 < .002) {
        value[i] = goal[i];
        speed[i] = 0;
      } else moving = true;
    }
    return moving;
  }

  let draw, frame, timer, entered, last = 0, gesture = 0;
  let contextLost = false, twitchLeft = true, aimPending = false;
  let side = 0, pounce = 0, chase = 0, pointX = 0, pointY = 0;
  let caught = false;
  let petting = false, comfort = 0, browY = 0, browTilt = 0;
  let fingerX = 0, fingerY = 0, trailX = 0, trailY = 0;
  const holdOpen = 480, curlTime = 190;
  const clamp = (x, min, max) => Math.max(min, Math.min(max, x));
  function ease(start, end, t) {
    const u = clamp((t-start)/(end-start),0,1);
    return u*u*(3-2*u);
  }

  function requestFrame() {
    if (!frame && art) frame = requestAnimationFrame(update);
  }

  function update(now) {
    frame = 0;
    // Limit expensive draws on high-refresh displays. Pointer and scroll
    // events share a single geometry read on the next rendered frame.
    if (last && now-last < 15.5) return requestFrame();
    if (aimPending) aim();
    const rise = clamp((now-entered)/1100,0,1);
    const dt = last ? Math.min((now-last)/1000, .05) : 1/60;
    const tapping = now < touchReady;
    let moving = follow(eyes, target, dt*2.4) || tapping;
    if (follow(head, target, dt)) moving = true;
    // A short, damped trail combs the fur along the drag. Both a held
    // press and a released stroke can settle completely between gestures.
    if (petting || comfort) {
      const goal = petting && !tapping ? 1 : 0;
      comfort += (goal-comfort)*(1-Math.exp(-dt*(petting ? 14 : 8)));
      const lag = Math.exp(-dt*9);
      trailX = fingerX+clamp((trailX-fingerX)*lag,-.29,.29);
      trailY = fingerY+clamp((trailY-fingerY)*lag,-.19,.19);
      if (Math.abs(goal-comfort) + Math.hypot(fingerX-trailX,fingerY-trailY) < .002) {
        comfort = goal;
        trailX = fingerX;
        trailY = fingerY;
      } else moving = true;
    }
    // Angular velocity bends the coat against the turn. Its own spring
    // lets the tips settle after the skull stops, without idle noise.
    const drag = [clamp(-head.speed[0]*.076,-.62,.62), clamp(-head.speed[1]*.046,-.4,.4)];
    if (follow(fur, drag, dt*1.65)) moving = true;

    // Follow with the toes spread. Only start the scoop after the pointer
    // settles, so a moving target can't close the paw mid-reach.
    const still = side ? now-chase : Infinity;
    const age = side ? now-pounce : Infinity;
    const grip = still - holdOpen;
    const reaching = grip < curlTime && !tapping;
    for (const hand of paws) {
      let goal = hand.home;
      if (reaching && hand.side === side && age > 45) {
        const sweep = clamp(grip/155,0,1);
        const x = clamp(pointX*side+.13,.22,.79);
        const y = clamp(pointY-.13,hand.home[1]+.19,hand.home[1]+.268);
        goal = [side*(x-.095*sweep), y-.1*sweep, 1, age > 80 && grip < 0 ? 1 : 0];
        if (hand.value[3] > .8 && Math.hypot(pointX-hand.value[0],pointY-hand.value[1]-.13) < .24) {
          caught = true;
        }
      }
      if (follow(hand, goal, dt*(reaching && hand.side === side ? 2.45 : 1.7))) moving = true;
      // Leave room for the outer toe on a fast centre-to-edge sweep.
      if (hand.value[0]*hand.side > .805) {
        hand.value[0] = .805*hand.side;
        hand.speed[0] = 0;
      }
    }
    const afterGrip = grip - curlTime;
    const smiling = caught && afterGrip >= 120 && afterGrip < 340;
    const face = [side ? 1 : 0, reaching ? 1 : 0,
                  smiling && pointX < .6 ? 1 : 0, smiling && pointX > -.6 ? 1 : 0];
    if (follow(expression, face, dt*1.9)) moving = true;
    const [curious, focused, left, right] = expression.value;

    // Keep the pupil on the globe even when the spring overshoots.
    const gaze = (.58-.12*curious)/Math.max(1, Math.hypot(...eyes.value));
    const [turn, lift] = head.value;
    const tilt = clamp(.07+.36*turn,-.26,.30);
    // Straighten up when looking down so both pupils clear the horizon.
    const down = clamp(-lift, 0, 1);
    const blinkAge = Math.max(0, now-gesture);
    const blink = gesture && blinkAge < 180 && !reaching && !smiling ? Math.sin(Math.PI*blinkAge/180) : 0;
    const flick = gesture && blinkAge < 500 ? .087*Math.sin(blinkAge*.021)*Math.exp(-blinkAge*.006) : 0;
    const ear = -.05*curious + .08*focused + .153*comfort;
    const bow = ease(0,1,comfort);
    const roll = tilt*(1-.8*down)*(1-.2*focused)*(1-bow) + .15*turn*bow;
    const pitch = Math.max(-.012, lift*.07)*(1-bow) - .103*bow;
    const shut = Math.max(blink, ease(.06,.84,comfort));
    draw(eyes.value[0]*gaze, eyes.value[1]*gaze, turn*(.3-.18*bow), pitch,
         roll, shut, ear+.08*left+(twitchLeft ? flick : 0),
         ear+.08*right+(twitchLeft ? 0 : flick), rise);
    if (!last) canvas.parentElement.classList.add("is-live");
    if (rise < 1 || moving || reaching || (caught && afterGrip < 340) || (gesture && blinkAge < 500)) requestFrame();
    last = frame ? now : 0;
  }

  // Most of the time the cat is still. Sleep between gestures and stop
  // completely between the two horizons or when motion is reduced.
  function scheduleBlink() {
    timer = setTimeout(function () {
      gesture = performance.now();
      twitchLeft = !twitchLeft;
      requestFrame();
      scheduleBlink();
    }, 2800 + Math.random()*2400);
  }

  let pointer, releaseTimer, touchReady = 0;
  function queueAim() {
    if (!pointer) return;
    aimPending = true;
    requestFrame();
  }
  function aim(pressed = false) {
    aimPending = false;
    const box = art.getBoundingClientRect();
    const scale = 2*halfWidth/box.width;
    const x = (pointer.clientX-box.left)*scale-halfWidth;
    const y = topY-(pointer.clientY-box.top)*scale;
    const distance = Math.hypot(x, y-.178, .31);
    target = [x/distance, (y-.178)/distance];
    // Decide on contact, so a drag that starts on the face keeps steering
    // the gaze even if it crosses the forehead. Allow for the head bowing.
    const height = y-browY-browTilt*x;
    const forehead = browY > -.36 && Math.abs(x) < .62 && height > .45 && height < .88-.22*x*x;
    if (pressed && forehead) {
      petting = true;
      trailX = x;
      trailY = y;
    }
    if (petting) {
      if (Math.abs(x) > .8 || height < .28 || height > 1.04) petting = false;
      else {
        fingerX = x;
        fingerY = y;
      }
    }
    // Wait for the pointer to come down from the ears to the face.
    // Give the current paw some leeway at the nose and silhouette.
    const near = !petting && !forehead && y > -.25 && Math.hypot(x/1.14,(y-.21)/.59) < (side ? 1.08 : 1);
    const closest = Math.abs(x) < .16 && side ? side : Math.sign(x) || 1;
    const next = near ? closest : 0;
    if (next !== side || Math.hypot(x-pointX,y-pointY) > .018) {
      const now = performance.now();
      if (next !== side || now-chase > holdOpen+curlTime) pounce = now;
      chase = now;
      caught = false;
      pointX = x;
      pointY = y;
    }
    side = next;
  }

  function rest() {
    clearTimeout(releaseTimer);
    pointer = null;
    touchReady = 0;
    petting = false;
    aimPending = false;
    side = 0;
    caught = false;
    target = star;
    requestFrame();
  }

  function resize() {
    if (!art) return;
    const box = art.getBoundingClientRect();
    const width = Math.min(1600, Math.round(box.width*Math.min(devicePixelRatio,2)));
    // Sample the actual SVG curve only on layout changes. The two resting
    // heights differ markedly when the hero stacks on narrow screens.
    const transform = rim.getScreenCTM();
    const scale = box.width/(2*halfWidth);
    const length = rim.getTotalLength();
    // Browsers paint both the curve and the canvas on whole device pixels.
    const snap = y => Math.round((y+scrollY)*devicePixelRatio)/devicePixelRatio-scrollY;
    const top = snap(box.top), svgTop = rim.ownerSVGElement.getBoundingClientRect().top;
    for (let i = 0; i < arc.length; i++) {
      const x = box.left+box.width*i/(arc.length-1);
      let lo = 0, hi = length, point;
      for (let j = 0; j < 16; j++) {
        const mid = (lo+hi)/2;
        point = rim.getPointAtLength(mid).matrixTransform(transform);
        if (point.x < x) lo = mid;
        else hi = mid;
      }
      // Fade out within the solid part of the 2px stroke.
      arc[i] = point.y+snap(svgTop)-svgTop-top-.5;
    }
    // Leave space for the toes and their shadows on steep, narrow arcs.
    const height = Math.ceil(width*(Math.max(...arc)/scale+.25)/(2*halfWidth));
    const painted = snap(box.top+height*box.width/width)-top;
    for (let i = 0; i < arc.length; i++) {
      arc[i] = topY-arc[i]*height/painted*2*halfWidth/width;
    }
    for (const hand of paws) {
      const u = (.5+hand.home[0]/(2*halfWidth))*(arc.length-1);
      const i = Math.floor(u);
      const y = arc[i]+(arc[i+1]-arc[i])*(u-i);
      // Follow steep mobile curves, keeping the grip nearly level on desktop.
      const k = Math.round(u);
      const angle = Math.atan((arc[k+3]-arc[k-3])*(arc.length-1)/(12*halfWidth));
      hand.tilt = angle-clamp(angle*.8,-.06,.06);
      if (hand.value[1] === hand.home[1]) hand.value[1] = y;
      hand.home[1] = y;
    }
    if (width !== canvas.width) canvas.width = width;
    if (height !== canvas.height) canvas.height = height;
    aimPending = !!pointer;
    requestFrame();
  }

  // Both ends of the page share a single drawing buffer, program and
  // animation clock. Observe the fixed frames including the overhanging
  // toes, so they don't disappear as the horizon scrolls past the top.
  function sync() {
    const enabled = !reduced.matches && !contextLost;
    const next = enabled && !document.hidden ? visible.values().next().value : undefined;
    if (next && !draw) {
      const gl = canvas.getContext("webgl2", { antialias: true, powerPreference: "low-power" });
      if (!gl) return;
      draw = renderer(gl);
      if (!draw) return;
    }
    document.documentElement.classList.toggle("has-webgl-cat", enabled && !!draw);
    if (next === art) return;
    if (art) {
      art.classList.remove("is-visible");
      canvas.parentElement.classList.remove("is-live");
      layout.disconnect();
      window.removeEventListener("pointerdown", press);
      window.removeEventListener("pointermove", track);
      window.removeEventListener("pointerup", release);
      window.removeEventListener("pointercancel", cancel);
      window.removeEventListener("scroll", scrollAim);
      art = undefined;
      cancelAnimationFrame(frame);
      clearTimeout(timer);
      gesture = frame = last = comfort = browY = browTilt = 0;
      rest();
      for (const state of [eyes, head, fur, expression, ...paws]) {
        state.value = state.home.slice();
        state.speed.fill(0);
      }
    }
    if (!next) return;
    art = next;
    entered = performance.now();
    rim = art.parentElement.querySelector(".horizon-rim");
    art.querySelector(".cat").appendChild(canvas);
    art.classList.add("is-visible");
    layout.observe(art);
    layout.observe(rim.ownerSVGElement);
    window.addEventListener("pointerdown", press, { passive: true });
    window.addEventListener("pointermove", track, { passive: true });
    window.addEventListener("pointerup", release, { passive: true });
    window.addEventListener("pointercancel", cancel, { passive: true });
    window.addEventListener("scroll", scrollAim, { passive: true });
    scheduleBlink();
  }

  function press(e) {
    if (!e.isPrimary) return rest();
    if (e.button !== 0 || !art.parentElement.contains(e.target) ||
        e.target.closest("a, button, input, select, textarea, [contenteditable]")) return;
    clearTimeout(releaseTimer);
    // Follow immediately. Give a tap or the start of a scroll a short
    // head start before committing to a swat or a stroke.
    touchReady = e.pointerType === "touch" ? performance.now()+100 : 0;
    pointer = e;
    aim(true);
    requestFrame();
  }
  function track(e) {
    if ((e.pointerType === "touch" || pointer?.pointerType === "touch") &&
        e.pointerId !== pointer?.pointerId) return;
    clearTimeout(releaseTimer);
    if (!(e.buttons & 1)) petting = false;
    pointer = e;
    queueAim();
  }
  function release(e) {
    if (pointer?.pointerId !== e.pointerId) return;
    if (e.pointerType !== "touch") return track(e);
    // A tap can begin and end between two frames. Let the cat glance
    // at that spot before looking back up at the star.
    if (performance.now() >= touchReady) return rest();
    pointer = null;
    petting = aimPending = caught = false;
    side = 0;
    releaseTimer = setTimeout(rest, 300);
    requestFrame();
  }
  function cancel(e) {
    if (pointer?.pointerId === e.pointerId) rest();
  }
  function scrollAim() {
    if (pointer?.pointerType === "touch") rest();
    else queueAim();
  }
  document.documentElement.addEventListener("pointerleave", cancel);
  window.addEventListener("blur", rest);
  reduced.addEventListener("change", sync);
  document.addEventListener("visibilitychange", sync);
  canvas.addEventListener("webglcontextlost", function (e) {
    e.preventDefault();
    contextLost = true;
    draw = null;
    sync();
  });
  canvas.addEventListener("webglcontextrestored", function () {
    contextLost = false;
    sync();
  });
  const layout = new ResizeObserver(resize);
  const observer = new IntersectionObserver(function (entries) {
    for (const entry of entries) {
      const scene = entry.target.parentElement;
      if (!entry.isIntersecting) visible.delete(scene);
      else if (entry.intersectionRatio >= .18) visible.add(scene);
    }
    sync();
  }, { threshold: [0, .18] });
  frames.forEach(frame => observer.observe(frame));
})();
