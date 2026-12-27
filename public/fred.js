// Fred, drawn live on the graphics chip. The shader describes his shape with distance functions and lights it;
// the code below it moves him. Every pose is a set of numbers that springs pull towards, so nothing ever jumps.
'use strict';
const FRED_SHADER = `#version 300 es
precision highp float;
uniform vec2 uSize, uLook;
uniform vec3 uHead, uElbow[2], uHand[2], uPalm[2];
uniform float uTime, uBreath, uLid, uSquint, uOpen, uSmile, uBrow, uTilt, uLaptop, uFan[2];
out vec4 color;

const float SKIN = 1., EYE = 2., FRAME = 3., HAIR = 4., MOUTH = 5., TONGUE = 6., KNIT = 7., SHIRT = 8., TIE = 9., METAL = 10., BUTTON = 11.;

float smin(float a, float b, float k) { float h = max(k - abs(a - b), 0.) / k; return min(a, b) - h * h * k * .25; }
float smax(float a, float b, float k) { return -smin(-a, -b, k); }
mat2 rot(float a) { float c = cos(a), s = sin(a); return mat2(c, s, -s, c); }
float ellipsoid(vec3 p, vec3 r) { float a = length(p / r), b = length(p / (r * r)); return a * (a - 1.) / b; }
float limb(vec3 p, vec3 a, vec3 b, float ra, float rb) {
  vec3 pa = p - a, ba = b - a;
  float h = clamp(dot(pa, ba) / dot(ba, ba), 0., 1.);
  return length(pa - ba * h) - mix(ra, rb, h);
}
float box(vec3 p, vec3 b, float r) { vec3 q = abs(p) - b + r; return length(max(q, 0.)) + min(max(q.x, max(q.y, q.z)), 0.) - r; }

const vec3 NECK = vec3(0, -.9, -.05), EYES = vec3(.375, .19, .67);
vec3 intoHead(vec3 p) {
  p -= NECK + vec3(0, uBreath * .03, 0);
  p.xz = rot(uHead.x) * p.xz;
  p.yz = rot(uHead.y) * p.yz;
  p.xy = rot(uHead.z) * p.xy;
  return p + NECK;
}

vec2 best;
void put(float d, float what) { if (d < best.x) best = vec2(d, what); }

void head(vec3 p) {
  vec3 q = vec3(abs(p.x), p.yz);
  float around = length(p - vec3(0, .2, .1)) - 1.55;
  if (around > .4) { put(around + .1, SKIN); return; }

  float d = ellipsoid(p - vec3(0, .1, 0), vec3(.96, 1.04, .93));
  d = smin(d, ellipsoid(q - vec3(.2, -.36, .1), vec3(.68, .56, .76)), .4);
  float ear = ellipsoid(q - vec3(1.0, .04, -.05), vec3(.15, .25, .12));
  ear = smax(ear, -ellipsoid(q - vec3(1.07, .05, .06), vec3(.08, .15, .08)), .06);
  d = smin(d, ear, .1);
  d = smin(d, limb(p, vec3(0, .12, .86), vec3(0, -.08, 1.0), .07, .175), .1);
  // the mouth curves up with a smile and down without one
  vec3 m = p - vec3(0, -.62 + uSmile * .02, .8);
  m.y -= uSmile * .9 * p.x * p.x;
  float hole = ellipsoid(m, vec3(.2 + .07 * uSmile, .022 + .17 * uOpen, .34));
  float face = smax(d, -hole, .05);
  put(face, hole < .014 && p.z > .3 ? MOUTH : SKIN);
  if (uOpen > .08) put(max(ellipsoid(p - vec3(0, -.7 - .1 * uOpen, .6), vec3(.16, .09, .22)), hole + .03), TONGUE);

  vec3 e = q - EYES;
  put(length(e) - .3, EYE);
  float upper = mix(1.25, -.95, uLid), lower = mix(-1.15, -.42, uSquint);
  float shell = length(e) - .325;
  put(smax(shell, -dot(e, vec3(0, cos(upper), -sin(upper))), .025), SKIN);
  put(smax(shell, dot(e, vec3(0, cos(lower), -sin(lower))), .025), SKIN);

  float front = length(q - vec3(.35, .1, .85)) - .95;
  if (front > .25) put(front, FRAME);
  else {
  // glasses
  vec3 g = q - vec3(.4, .18, 1.0);
  g.xz = rot(-.16) * g.xz;
  float ring = pow(pow(abs(g.x) / .325, 2.3) + pow(abs(g.y) / .315, 2.3), 1. / 2.3);
  put((length(vec2((ring - 1.) * .32, g.z)) - .027) * .85, FRAME);
  put(limb(q, vec3(0, .29, 1.07), vec3(.09, .25, 1.05), .024, .026), FRAME);
  put(limb(q, vec3(.72, .24, .95), vec3(1.0, .2, .0), .025, .022), FRAME);

  // brows, moustache and quiff
  float up = uBrow * .11, inner = uTilt * .12;
  vec3 mid = vec3(.4, .73 + up, .77);
  float hair = smin(limb(q, vec3(.17, .66 + up + inner, .84), mid, .062, .075), limb(q, mid, vec3(.64, .61 + up, .61), .075, .03), .03);
  float lift = uSmile * .035 + uOpen * .03;
  vec3 a = vec3(.045, -.3 + uOpen * .015, 1.0), b = vec3(.3, -.38 + uOpen * .015, .95), c = vec3(.56, -.42 + lift, .74), t = vec3(.79, -.19 + lift * 1.6, .58);
  float comb = sin(q.y * 44. + q.x * q.x * 26.) + .5 * sin(q.y * 81. + q.x * 9.);
  float tache = smin(smin(limb(q, a, b, .115, .15), limb(q, b, c, .15, .095), .07), limb(q, c, t, .095, .012), .06);
  put((min(hair, tache - .0035 * comb)) * .9, HAIR);
  }
  float crown = length(p - vec3(.02, 1.28, .2)) - .62;
  if (crown > .25) { put(crown, HAIR); return; }
  vec3 h = p - vec3(0, 1.06, .12);
  h.xy = rot(uHead.z * .5 + sin(uTime * 1.7) * .02) * h.xy;
  float quiff = smin(limb(h, vec3(-.26, -.06, .1), vec3(-.12, .24, .2), .15, .13), limb(h, vec3(-.12, .24, .2), vec3(.2, .36, .2), .13, .035), .1);
  quiff = smin(quiff, smin(limb(h, vec3(.02, -.04, .08), vec3(.16, .17, .15), .16, .11), limb(h, vec3(.16, .17, .15), vec3(.44, .2, .12), .11, .025), .08), .06);
  quiff = smin(quiff, limb(h, vec3(-.22, -.05, -.1), vec3(-.32, .26, .02), .13, .025), .08);
  put((quiff + .0045 * sin(h.x * 30. - h.y * 24. + h.z * 14.)) * .9, HAIR);
}

void hand(vec3 p, int i) {
  vec3 to = normalize(uHand[i] - uElbow[i]), side = normalize(cross(to, uPalm[i])), at = uHand[i] + to * .12;
  float flip = i == 0 ? 1. : -1.;
  if (length(p - at) > .85) { put(length(p - at) - .6, SKIN); return; }
  vec3 r = p - at, n = cross(side, to);
  vec3 l = vec3(dot(r, side), dot(r, to), dot(r, n));
  float d = ellipsoid(l, vec3(.215, .21, .125));
  for (int k = 0; k < 4; k++) {
    float s = (float(k) - 1.5) / 1.5, turn = s * uFan[i] * .5;
    float size = .27 - .05 * abs(s - .2);
    vec3 root = vec3(s * .15, .12 - .03 * abs(s), 0);
    d = smin(d, limb(l, root, root + vec3(sin(turn), cos(turn), -.18 * (1. - uFan[i])) * size, .074, .068), .035);
  }
  d = smin(d, limb(l, vec3(.12 * flip, -.02, .02), vec3((.3 + .05 * uFan[i]) * flip, .13, .04), .078, .068), .05);
  put(d, SKIN);
}

void body(vec3 p) {
  vec3 q = vec3(abs(p.x), p.yz);
  p.y -= uBreath * .02;
  float d = ellipsoid(p - vec3(0, -2.2, -.1), vec3(1.02, 1.15, .72 + uBreath * .015));
  d = smin(d, limb(q, vec3(0, -1.42, -.1), vec3(.72, -1.58, -.1), .34, .3), .35);
  float neckline = (p.y + 2.02) * .46, what = KNIT;
  float lapel = smoothstep(.0, .05, neckline - q.x);
  if (p.z > .0) {
    d += .05 * lapel;
    d -= .028 * smoothstep(.1, .06, abs(neckline - q.x + .05)); // the band down the front
    if (neckline > q.x) what = SHIRT;
    float tie = .1 + .07 * smoothstep(-1.2, -1.9, p.y);
    if (what == SHIRT) { float in_ = smoothstep(.02, -.01, q.x - tie); d -= .045 * in_; if (in_ > .5) what = TIE; }
  }
  if (what == KNIT) d += .006 * sin(p.x * 70.) * sin(p.y * 46. + sin(p.x * 70.));
  put(d * .85, what);
  put(limb(p, vec3(0, -1.35, -.05), vec3(0, -.8, -.05), .3, .34), SKIN);
  put(ellipsoid(p - vec3(0, -1.235, .4), vec3(.115, .09, .09)), TIE);
  if (p.z > .0) put(limb(q, vec3(.1, -1.13, .36), vec3(.33, -1.27, .3), .055, .04), SHIRT);
  put(ellipsoid(p - vec3(.0, -2.06, .69), vec3(.055, .055, .03)), BUTTON);
  for (int i = 0; i < 2; i++) {
    vec3 shoulder = vec3(i == 0 ? -.84 : .84, -1.62, -.08);
    float near = min(limb(p, shoulder, uElbow[i], .3, .3), limb(p, uElbow[i], uHand[i], .3, .62));
    if (near > .25) { put(near, KNIT); continue; }
    vec3 to = normalize(uHand[i] - uElbow[i]), wrist = uHand[i] - to * .06;
    float arm = smin(limb(p, shoulder, uElbow[i], .27, .215), limb(p, uElbow[i], wrist, .215, .175), .08);
    float cuff = limb(p, wrist - to * .13, wrist, .195, .19) ;
    arm = smin(arm, cuff, .02);
    put((arm + .005 * sin(p.x * 60.) * sin(p.y * 60.) * sin(p.z * 60.)) * .9, KNIT);
    hand(p, i);
  }
}

vec3 intoLaptop(vec3 p) { p -= vec3(0, -1.6 - (1. - uLaptop) * 1.4, 1.3); p.yz = rot(.28) * p.yz; return p; }

vec2 scene(vec3 p) {
  best = vec2(1e3, 0);
  body(p);
  head(intoHead(p));
  if (uLaptop > .01) {
    vec3 l = intoLaptop(p);
    put(box(l, vec3(.72, .47, .028), .028), METAL);
  }
  return best;
}
float dist(vec3 p) { return scene(p).x; }

float shadow(vec3 p, vec3 l) {
  float t = .05, s = 1.;
  for (int i = 0; i < 12; i++) {
    float d = dist(p + l * t);
    s = min(s, 7. * d / t);
    t += clamp(d, .07, .4);
    if (s < .01 || t > 3.2) break;
  }
  s = clamp(s, 0., 1.);
  return s * s * (3. - 2. * s);
}
float occlusion(vec3 p, vec3 n) {
  float o = 0., w = 1.;
  for (int i = 1; i < 4; i++) { float h = .07 * float(i); o += (h - dist(p + n * h)) * w; w *= .72; }
  return clamp(1. - 2.3 * o, 0., 1.);
}
// A studio: a large soft window high on the left, a strip light on the right, and a dim room
vec3 room(vec3 r) {
  float window = smoothstep(.55, .75, dot(r, normalize(vec3(-.55, .62, .6)))) ;
  float bars = smoothstep(.0, .03, abs(r.x + .52)) * smoothstep(.0, .03, abs(r.y - .62));
  float strip = smoothstep(.9, .96, dot(normalize(r.xz), normalize(vec2(.95, .25)))) * smoothstep(-.3, .1, r.y) * smoothstep(.9, .5, r.y);
  return mix(vec3(.10, .12, .14), vec3(.42, .5, .56), smoothstep(-.6, 1., r.y)) + window * bars * vec3(2.6, 2.45, 2.2) + strip * vec3(.9, 1.1, 1.4);
}

vec3 shade(vec3 p, vec3 rd, float what) {
  vec2 e = vec2(.0016, -.0016);
  vec3 n = normalize(e.xyy * dist(p + e.xyy) + e.yyx * dist(p + e.yyx) + e.yxy * dist(p + e.yxy) + e.xxx * dist(p + e.xxx));
  vec3 h = intoHead(p), base = vec3(.5), soft = vec3(0);
  float rough = .55, shine = .04, sheen = 0.;
  if (what == SKIN) {
    base = vec3(.17, .53, .24);
    base = mix(base, vec3(.33, .68, .27), smoothstep(.2, 1.1, h.y) * .5);
    float cheek = smoothstep(.34, .05, length((vec3(abs(h.x), h.yz) - vec3(.66, -.2, .66)) * vec3(1., 1.25, 1.)));
    base = mix(base, vec3(.80, .27, .21), cheek * (.34 + .2 * max(uSmile, 0.)));
    base = mix(base, vec3(.42, .60, .27), smoothstep(.24, .1, length(h - vec3(0, -.06, 1.05))) * .6);
    soft = vec3(.42, .5, .12); rough = .42; sheen = .25;
  } else if (what == EYE) {
    vec3 c = EYES; if (h.x < 0.) c.x = -c.x;
    vec3 v = normalize(h - c), gaze = normalize(vec3(uLook.x, uLook.y, 1.));
    float a = acos(clamp(dot(v, gaze), -1., 1.));
    vec3 u = v - gaze * dot(v, gaze);
    float spokes = .5 + .5 * sin(atan(u.y, u.x) * 26.) * sin(atan(u.y, u.x) * 11. + 1.);
    vec3 iris = mix(vec3(.33, .15, .04), vec3(.12, .045, .015), smoothstep(.22, .5, a)) * (.75 + .5 * spokes) + vec3(.35, .19, .05) * smoothstep(.0, -.35, v.y - gaze.y) * .8;
    base = mix(iris, vec3(.86, .85, .82), smoothstep(.47, .505, a));
    base = mix(base, base * .35, smoothstep(.06, .0, abs(a - .475)) * .8);
    base = mix(vec3(.008), base, smoothstep(.235, .26, a));
    base *= mix(1., .62, smoothstep(.0, .3, h.y - EYES.y)); // shade under the lid
    rough = .06; shine = .05;
  } else if (what == FRAME) { base = vec3(.018, .024, .035); rough = .2; shine = .06; }
  else if (what == HAIR) { base = mix(vec3(.13, .05, .022), vec3(.2, .082, .036), smoothstep(-.5, 1.4, h.y + .3 * sin(h.x * 9.))); rough = .38; soft = vec3(.1, .04, .01); sheen = .3; }
  else if (what == MOUTH) { base = vec3(.16, .012, .018); rough = .35; }
  else if (what == TONGUE) { base = vec3(.62, .13, .13); rough = .3; soft = vec3(.3, .05, .05); }
  else if (what == KNIT) { base = mix(vec3(.74, .17, .055), vec3(.55, .11, .035), .5 + .5 * sin(p.x * 70.) * sin(p.y * 46.)); rough = .85; soft = vec3(.3, .08, .02); sheen = .55; }
  else if (what == SHIRT) { base = vec3(.83, .8, .72); rough = .75; }
  else if (what == TIE) { base = mix(vec3(.025, .15, .22), vec3(.32, .58, .62), smoothstep(.06, .1, abs(fract((p.y + p.x * .8) * 4.2) - .5) - .32)); rough = .45; sheen = .3; }
  else if (what == METAL) {
    vec3 l = intoLaptop(p); base = vec3(.2, .215, .24); rough = .34; shine = .35;
    // a little moustache where the maker's mark goes
    vec2 m = vec2(abs(l.x), l.y - .05);
    float logo = min(length((m - vec2(.055, 0)) / vec2(1.25, 1.)) - .05, length((m - vec2(.13, .02)) / vec2(1.5, .8)) - .035);
    if (l.z > 0.) base = mix(vec3(1.4, 1.5, 1.6), base, smoothstep(.0, .008, logo));
  } else if (what == BUTTON) { base = vec3(.85, .7, .42); rough = .25; }

  vec3 key = normalize(vec3(-.55, .75, .72)), v = -rd, r = reflect(rd, n);
  float ndl = dot(n, key), lit = shadow(p + n * .012, key), ao = occlusion(p, n), fres = pow(1. - max(dot(n, v), 0.), 5.);
  vec3 sun = vec3(2.55, 2.35, 2.05);
  float direct = max(ndl, 0.) * lit;
  vec3 c = base * sun * direct;
  c += base * soft * smoothstep(-.45, .35, ndl) * (1. - smoothstep(.1, .8, ndl)) * 1.5 * mix(.4, 1., lit); // light bleeding through
  c += base * mix(vec3(.34, .27, .24), vec3(.62, .74, .84), .5 + .5 * n.y) * ao * .85;
  c += base * vec3(.30, .5, .6) * max(dot(n, normalize(vec3(.9, .1, .35))), 0.) * ao * .5; // fill
  vec3 half_ = normalize(key + v);
  float al = rough * rough, dh = max(dot(n, half_), 0.), den = dh * dh * (al * al - 1.) + 1.;
  c += sun * direct * (shine + (1. - shine) * pow(1. - max(dot(v, half_), 0.), 5.)) * min(al * al / (3.1416 * den * den) * .25, 12.);
  c += room(r) * (shine + (1. - shine) * fres * (1. - rough)) * mix(1.6, .25, rough) * mix(ao, 1., .3);
  c += (base * .6 + .1) * sheen * pow(1. - max(dot(n, v), 0.), 3.) * vec3(.9, 1., 1.05) * ao;
  float rim = pow(1. - max(dot(n, v), 0.), 2.5) * max(dot(n, normalize(vec3(.75, .45, -.5))), 0.);
  c += rim * vec3(1.2, 1.35, 1.5) * (base * .7 + .3) * 1.1;
  if (uLaptop > .01) { // the glow of the screen
    vec3 to = vec3(0, -1.55, 1.0) - p;
    c += base * vec3(.45, .75, 1.1) * max(dot(n, normalize(to)), 0.) / (.5 + dot(to, to)) * uLaptop * (what == METAL ? 0. : 1.4) * (.93 + .07 * sin(uTime * 7.));
  }
  return c;
}

void main() {
  vec2 uv = (gl_FragCoord.xy * 2. - uSize) / uSize.y;
  float frame = max(1.95, 1.9 * uSize.y / uSize.x);
  vec3 ro = vec3(0, .02, 7.6), rd = normalize(vec3(uv * frame - vec2(0, .24), -7.6));
  float px = 2. * frame / uSize.y / 7.6 * .75;
  // skip the empty wall
  vec3 oc = ro - vec3(0, -.35, .2); float b = dot(oc, rd), disc = b * b - dot(oc, oc) + 2.75 * 2.75;
  if (disc < 0.) { color = vec4(0); return; }
  float t = max(-b - sqrt(disc), 0.), far = -b + sqrt(disc), near = 1e3, at = t, what = 0.;
  for (int i = 0; i < 64; i++) {
    vec2 d = scene(ro + rd * t);
    if (d.x / t < near) { near = d.x / t; at = t; what = d.y; }
    if (d.x < px * t * .3 || t > far) break;
    t += d.x * .97;
  }
  float cover = 1. - smoothstep(px * .35, px * 1.5, near);
  if (cover <= 0.) { color = vec4(0); return; }
  if (near < px) for (int i = 0; i < 3; i++) at += dist(ro + rd * at); // land exactly on the surface, or rings show
  vec3 c = shade(ro + rd * at, rd, what);
  c *= .47;
  c = clamp(c * (2.51 * c + .03) / (c * (2.43 * c + .59) + .14), 0., 1.); // film-like highlights
  c = pow(c, vec3(1. / 2.2));
  color = vec4(c, 1.) * cover;
}`;

// Where the numbers rest in each mood. Hands: 0 is on the left of the picture, 1 on the right.
const REST = { yaw: 0, pitch: 0, roll: 0, lid: .24, squint: .15, open: 0, smile: .8, brow: .1, tilt: 0, laptop: 0,
  e0: [-1.3, -1.82, .25], h0: [-.68, -1.72, 1.0], p0: [0, 1, 0], f0: .25, e1: [1.3, -1.82, .25], h1: [.68, -1.72, 1.0], p1: [0, 1, 0], f1: .25 };
const POSES = {
  idle: {},
  working: { pitch: .13, lid: .34, smile: .45, brow: -.2, laptop: 1 },
  happy: { smile: 1, open: .75, squint: .75, brow: .9, lid: .12, roll: -.07, e1: [1.5, -1.42, .2], h1: [1.6, -.5, .4], p1: [0, 0, 1], f1: 1 },
  bad: { smile: -.9, brow: .3, tilt: 1, lid: .28, pitch: .1, roll: .06 },
  asleep: { lid: 1, smile: .3, brow: -.3, pitch: .24, roll: .15 },
  listening: { smile: .5, brow: .8, lid: .1, roll: -.13, yaw: -.2, e1: [1.66, -1.2, .1], h1: [1.36, -.2, .2], p1: [-.75, 0, .66], f1: .1 },
  talking: { smile: .8, brow: .3, lid: .2 },
};

function animateFred(canvas) {
  const gl = canvas.getContext('webgl2', { alpha: true, premultipliedAlpha: true, antialias: false, powerPreference: 'high-performance' });
  if (!gl) return null;
  const program = gl.createProgram();
  for (const [type, source] of [[gl.VERTEX_SHADER, '#version 300 es\nvoid main(){gl_Position=vec4(vec2(gl_VertexID%2,gl_VertexID/2)*4.-1.,0,1);}'], [gl.FRAGMENT_SHADER, FRED_SHADER]]) {
    const s = gl.createShader(type);
    gl.shaderSource(s, source); gl.compileShader(s);
    if (!gl.getShaderParameter(s, gl.COMPILE_STATUS) && !gl.isContextLost()) console.error(gl.getShaderInfoLog(s));
    gl.attachShader(program, s);
  }
  gl.linkProgram(program);
  if (!gl.getProgramParameter(program, gl.LINK_STATUS)) return null;
  gl.useProgram(program);
  const spot = {}, at = name => spot[name] ??= gl.getUniformLocation(program, name);
  const still = matchMedia('(prefers-reduced-motion: reduce)').matches;

  const now = {}, speed = {}; // every number, and how fast it is changing
  for (const k in REST) { now[k] = [].concat(REST[k]); speed[k] = now[k].map(() => 0); }
  const STIFF = { lid: 420, open: 600, look: 300, laptop: 60, e0: 70, h0: 90, e1: 70, h1: 90, brow: 160 };
  now.look = [0, 0]; speed.look = [0, 0];

  let mood = 'idle', since = 0, aim = [0, 0], cursorAt = -1e9, glance = [0, 0], nextGlance = 0, nextBlink = 2, blinkUntil = 0, quality = 1, best = 1, slow = 0, smooth = 0, shown = 0, last = 0, clock = 0, dead = false;
  const hum = (t, seed) => Math.sin(t * .7 + seed) * .5 + Math.sin(t * 1.13 + seed * 2.1) * .3 + Math.sin(t * 2.3 + seed * .7) * .2;

  function pose(t) {
    const p = { ...REST, ...POSES[mood] }, life = still ? .25 : 1, asleep = mood === 'asleep';
    p.yaw += hum(t, 1) * .06 * life; p.pitch += hum(t * .9, 4) * .035 * life; p.roll += hum(t * .8, 7) * .03 * life;
    // eyes lead, the head follows
    let look = glance;
    if (t - cursorAt < 4 && !asleep) look = aim;
    if (mood === 'working') look = [Math.sin(t * 1.6) * .16, -.34];
    if (t > nextGlance) { glance = Math.random() < .45 ? [0, 0] : [(Math.random() - .5) * .7, (Math.random() - .5) * .3]; nextGlance = t + .8 + Math.random() * 3; }
    p.look = asleep ? [0, -.3] : look;
    p.yaw -= look[0] * .42; p.pitch -= look[1] * .3;
    if (!asleep) {
      if (t > nextBlink) { blinkUntil = t + .11; nextBlink = t + (Math.random() < .15 ? .28 : 2 + Math.random() * 3.5); }
      if (t < blinkUntil) p.lid = 1;
    }
    if (mood === 'talking') {
      // syllables at an ordinary speaking pace, with pauses for breath
      const beat = Math.abs(Math.sin(t * 9.5 + Math.sin(t * 3.1) * 1.4)) * (.55 + .45 * Math.sin(t * 5.3 + 1)), breath = Math.sin(t * 1.25) > -.82 ? 1 : 0;
      p.open = (.12 + .72 * beat) * breath; p.brow += hum(t * 2.2, 3) * .5; p.pitch += Math.sin(t * 4.6) * .035; p.yaw += hum(t * 1.7, 9) * .08;
      p.h1 = [.82 + hum(t * 2, 5) * .12, -1.58 + Math.sin(t * 2.6) * .13, 1.05]; p.p1 = [.3, .8, .5]; p.f1 = .75;
    }
    if (mood === 'happy') p.h1 = [1.6 + Math.sin(t * 9) * .2, -.5 + Math.abs(Math.cos(t * 9)) * .04, .4];
    if (mood === 'working') {
      p.h0 = [-.42, -1.8 + Math.max(0, Math.sin(t * 17)) * .07, .72]; p.h1 = [.42, -1.8 + Math.max(0, Math.sin(t * 13 + 2)) * .07, .72];
      if (Math.sin(t * .55) > .86) { p.look = [.1, .12]; p.pitch = -.03; p.brow = .5; } // looks up to think
    }
    if (mood === 'listening') p.pitch += Math.max(0, Math.sin(t * 1.9)) * .06;
    if (mood === 'bad') p.yaw += Math.sin(Math.min(t - since, 1.6) * 8) * .16 * Math.max(0, 1.6 - (t - since)); // shakes his head
    return p;
  }

  function step(p, dt) {
    for (const k in now) {
      const target = [].concat(p[k]), stiff = STIFF[k] || 110, damp = 2 * Math.sqrt(stiff) * (k === 'lid' || k === 'look' || k === 'open' ? 1 : .68);
      for (let i = 0; i < target.length; i++) {
        speed[k][i] += ((target[i] - now[k][i]) * stiff - speed[k][i] * damp) * dt;
        now[k][i] += speed[k][i] * dt;
      }
    }
  }

  function paint() {
    // on an ordinary screen, draw larger than needed and shrink, which smooths the edges
    const wide = canvas.clientWidth * canvas.clientHeight;
    if (Math.abs(wide - shown) > shown * .2) { shown = wide; quality = best = 1; slow = smooth = 0; }
    const scale = Math.min(Math.max(devicePixelRatio || 1, 1.6), 2) * quality, w = Math.max(1, Math.round(canvas.clientWidth * scale)), h = Math.max(1, Math.round(canvas.clientHeight * scale));
    if (canvas.width !== w || canvas.height !== h) { canvas.width = w; canvas.height = h; }
    gl.viewport(0, 0, w, h);
    const one = v => Math.min(1, Math.max(0, v));
    gl.uniform2f(at('uSize'), w, h); gl.uniform2f(at('uLook'), ...now.look);
    gl.uniform3f(at('uHead'), now.yaw[0], now.pitch[0], now.roll[0]);
    gl.uniform1f(at('uTime'), clock); gl.uniform1f(at('uBreath'), Math.sin(clock * (mood === 'asleep' ? 1.1 : 1.6)) * (mood === 'asleep' ? 1.8 : 1));
    for (const [u, k] of [['uLid', 'lid'], ['uSquint', 'squint'], ['uOpen', 'open'], ['uLaptop', 'laptop']]) gl.uniform1f(at(u), one(now[k][0]));
    for (const [u, k] of [['uSmile', 'smile'], ['uBrow', 'brow'], ['uTilt', 'tilt']]) gl.uniform1f(at(u), now[k][0]);
    gl.uniform3fv(at('uElbow'), [...now.e0, ...now.e1]); gl.uniform3fv(at('uHand'), [...now.h0, ...now.h1]); gl.uniform3fv(at('uPalm'), [...now.p0, ...now.p1]);
    gl.uniform1fv(at('uFan'), [now.f0[0], now.f1[0]]);
    gl.drawArrays(gl.TRIANGLES, 0, 3);
  }

  function advance(seconds) {
    for (let left = seconds; left > 0; left -= 1 / 240) { const dt = Math.min(left, 1 / 240); clock += dt; step(pose(clock), dt); }
  }

  function frame(ms) {
    if (dead) return;
    requestAnimationFrame(frame);
    const gap = ms - last, calm = mood === 'asleep' || still, idle = mood === 'idle' && clock - cursorAt > 4;
    if (document.hidden || gap < (calm ? 45 : idle ? 26 : 13)) return; // asleep, he can move at half speed and save power
    last = ms;
    if (gap < 200) {
      // if this Mac is too busy to keep up, draw fewer pixels rather than fewer frames
      slow = calm || idle ? 0 : slow * .95 + (gap > 22 ? .05 : 0);
      smooth = gap > 22 && !calm && !idle ? 0 : smooth + gap;
      if (slow > .5 && quality > .4) { best = quality -= .1; slow = 0; }
      else if (smooth > 20000 && quality < 1) { quality = Math.min(1, best + .1); best = quality; smooth = 0; } // whatever was in the way may have passed
    }
    advance(Math.min(gap / 1000, .05));
    paint();
  }
  canvas.addEventListener('webglcontextlost', e => { e.preventDefault(); dead = true; canvas.dispatchEvent(new Event('lost')); });
  requestAnimationFrame(frame);
  return {
    get quality() { return quality; },
    mood(m) { if (m !== mood && POSES[m]) { mood = m; since = clock; } },
    look(x, y) { aim = [Math.max(-.6, Math.min(.6, x)), Math.max(-.4, Math.min(.4, y))]; cursorAt = clock; },
    settle(seconds) { advance(seconds); paint(); }, // for still pictures
  };
}
