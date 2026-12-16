// The sunset cat. Each strip of the head and eyes and each tapered strand
// is built from its vertex index, so the GPU only needs the current pose.
(function () {
  "use strict";

  const art = document.querySelector(".hero-art");
  if (!art || !window.IntersectionObserver || !window.ResizeObserver) return;
  const canvas = art.querySelector("canvas");
  const reduced = matchMedia("(prefers-reduced-motion: reduce)");
  const mouse = matchMedia("(hover: hover) and (pointer: fine)");

  // The two globes and their shadows share one placement, in head radii.
  const eyeCenter = "vec3(.344, .178, .641)";
  const vertex = `#version 300 es
    precision highp float;
    uniform highp int part; // 0: head, 1: coat, 2: eyes
    uniform vec3 pose; // tilt, turn, lift
    uniform vec2 ears;
    out vec3 normal, local;
    out float strand, innerEar;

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

    void main() {
      const float pi = 3.14159265;
      vec3 p;
      strand = 0.;
      innerEar = 0.;
      if (part == 2) {
        float angle = float(gl_VertexID/2) * pi / 48.;
        float lat = float(gl_InstanceID/2 + gl_VertexID%2) * pi/48. - pi*.5;
        local = vec3(cos(angle)*cos(lat), sin(angle)*cos(lat), sin(lat));
        vec3 radii = vec3(.34, .321, .252);
        vec3 center = ${eyeCenter};
        if (gl_InstanceID%2 == 0) center.x = -center.x;
        p = toWorld(center + local*radii);
        normal = toWorld(local/radii);
      } else {
        vec2 uv;
        float id = float(gl_VertexID/3);
        vec3 seed = random3(id);
        if (part == 1) {
          uv = vec2((seed.x-.5)*4.4, seed.y*1.87-.4);
          // Extra roots on the stretched surfaces of the ears.
          if (gl_VertexID%12 < 3) {
            uv = vec2(.72+(seed.x-.5)*.92, seed.y*.91-.36);
            if (gl_VertexID%24 < 12) uv.x = -uv.x;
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
        if (part == 1) {
          vec3 jitter = random3(id+8192.);
          vec3 growth = toWorld(comb(local,n,ear,jitter));
          float socket = length(vec3(abs(local.x),local.yz) - ${eyeCenter});
          // Dense short pile with fewer, finer guard hairs above it.
          float guard = seed.z*seed.z*seed.z;
          float hairLength = (.026+.064*guard)*smoothstep(.315,.408,socket);
          hairLength *= 1.-.36*innerEar;
          vec2 width = normalize(vec2(-growth.y, growth.x))*mix(.00153,.00088,guard);
          strand = (jitter.z-.5)*.75;
          normal = normalize(normal+growth*(.28*guard+.12*(jitter.z-.5)));
          if (gl_VertexID%3 == 2) {
            p += growth*hairLength;
            strand += .48 + guard*.25;
          } else {
            p.xy += gl_VertexID%3 == 0 ? width : -width;
            strand -= .5;
          }
        }
      }
      // Orthographic camera, looking down -Z. The bottom runs under the SVG rim.
      gl_Position = vec4(p.x/1.18, (p.y-.645)/1.0325, -p.z*.8, 1.);
    }`;

  const fragment = `#version 300 es
    precision highp float;
    uniform highp int part;
    uniform vec2 look;
    uniform float blink;
    in vec3 normal, local;
    in float strand, innerEar;
    out vec4 color;

    vec3 coat(vec3 n) {
      float light = max(0., dot(n, vec3(-.54,.74,.4)));
      float rim = 1. - clamp(n.z,0.,1.);
      float socket = length(vec3(abs(local.x),local.yz) - ${eyeCenter});
      float occlusion = smoothstep(.28,.5,socket);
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
      return ink*(1.+strand*.60);
    }

    vec3 eye(vec3 n) {
      // The pupil is a patch on the globe. Let it foreshorten as it turns.
      vec3 gaze = vec3(look, sqrt(1.-dot(look,look)));
      vec3 sphere = normalize(n * vec3(1.,1.,.76));
      float radius = distance(sphere, gaze);
      float pupil = 1.-smoothstep(.445,.46,radius);
      float fill = clamp(.38 + dot(n,vec3(-.3,.42,.46)),0.,1.);
      vec3 cream = mix(vec3(.97,.61,.22),vec3(1.,.961,.803),fill);
      cream += vec3(.05,.065,.11) * pow(max(0.,dot(n,normalize(vec3(-.5,.6,1.)))),8.);
      vec3 iris = vec3(.042,.024,.065) + vec3(.123,.09,.15)*smoothstep(.0,.9,n.y);
      iris += vec3(.25,.116,.04) * pow(min(1.,radius/.46),5.) * max(0.,look.y-sphere.y);
      // A broad reflection of the sky and a thin amber bounce at the rim.
      vec2 r = (sphere.xy-look)*vec2(1.,1.16);
      iris += vec3(.11,.09,.15)*smoothstep(.02,.38,r.y+.45*r.x*r.x);
      iris += vec3(.17,.07,.046)*smoothstep(.31,.415,radius)*smoothstep(.0,.38,-r.y);
      cream *= 1.-.14*pow(1.-clamp(n.z,0.,1.),2.);
      vec3 c = mix(cream, iris, pupil);
      vec2 reflection = (sphere.xy - look*.7) * vec2(1.,1.2);
      float sparkle = length(reflection-vec2(-.1,.235));
      c += vec3(.95,.92,.84)*(1.-smoothstep(.061,.074,sparkle));
      c += vec3(.65,.64,.71)*(1.-smoothstep(.019,.030,length(reflection-vec2(.035,.285))));
      c += vec3(.29,.24,.24)*exp(-9.*sparkle);
      return c;
    }

    void main() {
      vec3 n = normalize(normal);
      if (part == 2) {
        if (abs(local.y+.08*local.x*local.x) > 1.1*(1.-blink)) discard;
        color = vec4(eye(n),1.);
      } else {
        color = vec4(coat(n),1.);
      }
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
    gl.enable(gl.DEPTH_TEST);
    const uniform = name => gl.getUniformLocation(program, name);
    const part = uniform("part"), pose = uniform("pose"), look = uniform("look");
    const blink = uniform("blink"), ears = uniform("ears");
    return function draw(x, y, turn, lift, tilt, closed, leftEar, rightEar) {
      gl.viewport(0, 0, canvas.width, canvas.height);
      gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT);
      gl.uniform3f(pose, tilt, turn, lift);
      gl.uniform2f(look, x, y);
      gl.uniform1f(blink, closed);
      gl.uniform2f(ears, leftEar, rightEar);
      gl.uniform1i(part, 0);
      gl.drawArraysInstanced(gl.TRIANGLE_STRIP, 0, 386, 96);
      gl.uniform1i(part, 1);
      // Fewer hairs on small canvases. Keep them in a single batch.
      const strands = Math.min(185000, canvas.width * 145);
      gl.drawArrays(gl.TRIANGLES, 0, strands * 3);
      gl.uniform1i(part, 2);
      gl.drawArraysInstanced(gl.TRIANGLE_STRIP, 0, 194, 96);
    };
  }

  // One spring per axis. The eyes lead, the head catches up a beat later.
  // Small integration steps keep the same response at different frame rates.
  const star = [.64, .77];
  const eyes = star.slice(), head = star.slice();
  const eyeVelocity = [0, 0], headVelocity = [0, 0];
  let target = star;
  function follow(position, speed, elapsed) {
    let moving = false;
    for (let i = 0; i < 2; i++) {
      for (let t = elapsed; t > 0; t -= 1/120) {
        const dt = Math.min(t, 1/120);
        speed[i] += (100*(target[i]-position[i]) - 10*speed[i])*dt;
        position[i] += speed[i]*dt;
      }
      if (Math.abs(target[i]-position[i]) + Math.abs(speed[i])*.1 < .002) {
        position[i] = target[i];
        speed[i] = 0;
      } else moving = true;
    }
    return moving;
  }

  let draw, frame, timer, last = 0, gesture = 0;
  let visible = false, active = false, contextLost = false, twitchLeft = true;

  function requestFrame() {
    if (!frame && active) frame = requestAnimationFrame(update);
  }

  function update(now) {
    frame = 0;
    const dt = last ? Math.min((now-last)/1000, .05) : 1/60;
    const moving = follow(eyes, eyeVelocity, dt*2.4);
    const turning = follow(head, headVelocity, dt);

    // Keep the pupil on the globe even when the spring overshoots.
    const gaze = .58/Math.max(1, Math.hypot(...eyes));
    const tilt = Math.max(-.26, Math.min(.30, .07+.36*head[0]));
    // Straighten up when looking down so both pupils clear the horizon.
    const down = Math.max(0, -head[1]);
    const age = Math.max(0, now-gesture);
    const blink = gesture && age < 180 ? Math.sin(Math.PI*age/180) : 0;
    const flick = gesture && age < 500 ? .087*Math.sin(age*.021)*Math.exp(-age*.006) : 0;
    draw(eyes[0]*gaze, eyes[1]*gaze, head[0]*.3, Math.max(-.012, head[1]*.07),
         tilt*(1-.8*down), blink, twitchLeft ? flick : 0, twitchLeft ? 0 : flick);
    canvas.parentElement.classList.add("is-live");
    if (moving || turning || (gesture && age < 500)) requestFrame();
    last = frame ? now : 0;
  }

  // Most of the time the cat is still. Sleep between gestures and stop
  // completely when the hero scrolls away or reduced motion is requested.
  function scheduleBlink() {
    timer = setTimeout(function () {
      gesture = performance.now();
      twitchLeft = !twitchLeft;
      requestFrame();
      scheduleBlink();
    }, 2800 + Math.random()*2400);
  }

  let pointer;
  function aim() {
    if (!pointer || !active) return;
    const box = art.getBoundingClientRect();
    const x = pointer.clientX - box.left - box.width*.5;
    const y = box.top + box.height*.83 - pointer.clientY;
    const distance = Math.hypot(x, y, box.width*.13);
    target = [x/distance, y/distance];
    requestFrame();
  }

  function rest() {
    pointer = null;
    target = star;
    requestFrame();
  }

  function resize() {
    if (!active) return;
    const width = Math.min(1280, Math.round(canvas.clientWidth*devicePixelRatio));
    if (width !== canvas.width) {
      canvas.width = width;
      canvas.height = Math.round(width*7/8);
    }
    aim();
    requestFrame();
  }

  let scrolling = false, resumeTimer;
  function sync() {
    const play = visible && !document.hidden && !reduced.matches && !contextLost;
    art.classList.toggle("is-visible", play);
    // Keep the last composited frame during scroll. On first entry the
    // static image stays in place until the first WebGL draw completes.
    if (!play) {
      rest();
      canvas.parentElement.classList.remove("is-live");
    }
    const run = play && !scrolling;
    if (run === active) return;
    if (run) {
      if (!draw) {
        const gl = canvas.getContext("webgl2", { antialias: true, powerPreference: "low-power" });
        if (!gl) return;
        draw = renderer(gl);
        if (!draw) return;
      }
      active = true;
      resize();
      scheduleBlink();
    } else {
      active = false;
      cancelAnimationFrame(frame);
      clearTimeout(timer);
      gesture = frame = last = 0;
    }
  }

  window.addEventListener("pointermove", function (e) {
    if (reduced.matches || !mouse.matches || e.pointerType === "touch") return;
    pointer = e;
    aim();
  }, { passive: true });
  function resume() {
    clearTimeout(resumeTimer);
    scrolling = false;
    sync();
  }
  function settle(delay) {
    clearTimeout(resumeTimer);
    // A brief stop during a reversal should not pay for a first frame.
    // A cat already on screen can resume tracking immediately.
    if (!canvas.parentElement.classList.contains("is-live")) delay += 280;
    resumeTimer = setTimeout(resume, delay);
  }
  function pause() {
    if (!scrolling) {
      scrolling = true;
      if (active) sync();
    }
    // Also handles engines without scrollend and interrupted gestures.
    settle(180);
  }
  function end() {
    if (!scrolling) return;
    // Some wheels emit a separate end event for every notch.
    settle(90);
  }
  // On touch screens the visibility observer alone starts and stops the cat.
  const tour = document.querySelector(".tour");
  if (tour) {
    const swipe = matchMedia(tour.dataset.swipe);
    function bind() {
      if (swipe.matches) {
        window.removeEventListener("scroll", pause);
        document.removeEventListener("scrollend", end);
        resume();
      } else {
        window.addEventListener("scroll", pause, { passive: true });
        document.addEventListener("scrollend", end);
      }
    }
    swipe.addEventListener("change", bind);
    bind();
  }
  document.documentElement.addEventListener("pointerleave", rest);
  window.addEventListener("blur", rest);
  mouse.addEventListener("change", rest);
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
  new ResizeObserver(resize).observe(art);
  new IntersectionObserver(function (entries) {
    visible = entries[0].isIntersecting;
    sync();
  }).observe(art);
})();
