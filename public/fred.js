// Fred himself: a core of light inside turning rings, drawn live on the graphics chip. His mood sets the colour,
// how fast everything turns, how far the rings swing apart and how much the surface stirs.
const FRED_COMMON = `#version 300 es
precision highp float;
uniform vec2 uSize, uLook;
uniform vec3 uTint, uHot;
uniform float uTime, uSpin, uGyro, uOpen, uPower, uStir, uVoice;
const float CORE = .40;
mat2 turn(float a) { float c = cos(a), s = sin(a); return mat2(c, s, -s, c); }
float hash(vec3 p) { p = fract(p * vec3(.1031, .1030, .0973)); p += dot(p, p.yxz + 33.33); return fract((p.x + p.y) * p.z); }
float noise(vec3 p) {
  vec3 i = floor(p), f = fract(p); f = f * f * (3. - 2. * f);
  return mix(mix(mix(hash(i), hash(i + vec3(1,0,0)), f.x), mix(hash(i + vec3(0,1,0)), hash(i + vec3(1,1,0)), f.x), f.y),
             mix(mix(hash(i + vec3(0,0,1)), hash(i + vec3(1,0,1)), f.x), mix(hash(i + vec3(0,1,1)), hash(i + vec3(1,1,1)), f.x), f.y), f.z);
}
vec3 facing(vec3 n) { n.yz *= turn(uLook.y); n.xz *= turn(-uLook.x); return n; }
`;

const FRED_LIGHT = FRED_COMMON + `
out vec4 colour;
float px;
// Thin bright threads where two fields of noise cross
float threads(vec3 n) {
  vec3 q = n * 2.6 + vec3(0, uTime * .12, 0);
  q += (noise(q * 1.7 + uTime * .2) - .5) * (.7 + uStir);
  float a = abs(noise(q * 1.5) - .5), b = abs(noise(q * 2.7 + 7.) - .5);
  return .010 / (a + .012) * .75 + .008 / (b + .014) * .45;
}
// A flat ring seen at an angle: x is distance from the centre, y the way round, z the depth
vec3 ring(vec2 p, float lean, float about) {
  vec3 n = vec3(0, 0, 1); n.yz *= turn(lean); n.xy *= turn(about); n = facing(n);
  float z = -(n.x * p.x + n.y * p.y) / max(n.z, .16);
  vec3 q = vec3(p, z), u = normalize(cross(vec3(0, 1, .001), n)), v = cross(n, u);
  return vec3(length(q), atan(dot(q, v), dot(q, u)), z);
}
float line(float d, float width) { return smoothstep(px * 1.4, 0., abs(d) - width) + .16 * exp(-abs(d) * 34.); }
float dim(vec3 r, float len) { return (r.z < 0. && len < CORE ? .12 : 1.) * (.62 + .5 * smoothstep(-.5, .5, r.z)); }

void main() {
  vec2 p = (gl_FragCoord.xy * 2. - uSize) / min(uSize.x, uSize.y) * 1.08;
  px = 2.16 / min(uSize.x, uSize.y);
  float len = length(p), size = CORE * (1. + uVoice * .05);
  vec3 c = vec3(0);

  // The core
  if (len < size) {
    float z = sqrt(size * size - len * len);
    for (int side = 0; side < 2; side++) {
      vec3 n = facing(vec3(p, side == 0 ? z : -z) / size);
      n.xz *= turn(uSpin * .35); n.xy *= turn(.35);
      float t = threads(n);
      c += mix(uTint, uHot, clamp(t * .35, 0., 1.)) * t * (side == 0 ? .52 : .2) * (.55 + uPower * .6);
    }
    c += uTint * pow(1. - z / size, 2.6) * .75;
  }
  float beat = 1. + uVoice * .9 + .06 * sin(uTime * 1.7);
  c += uHot * (exp(-len * len * 95.) * 1.5 + exp(-len * 13.) * .7) * uPower * beat;
  c += uTint * exp(-len * 4.6) * .55 * uPower * beat;
  c += uTint * .05 * exp(-abs(len - size) * 9.) * (1. + uPower);

  // The voice: a ring that moves with what he says
  float a = atan(p.y, p.x), wave = sin(a * 9. + uTime * 7.) * sin(a * 4. - uTime * 5.) + .5 * sin(a * 23. - uTime * 11.);
  c += mix(uTint, uHot, .5) * line(len - CORE * 1.14 - uOpen * .04 - wave * uVoice * .055, px * .5) * (.28 + uVoice * 1.1);

  float s = uSpin, g = uGyro, wide = 1. + uOpen * .07;
  // Broken circle
  vec3 r = ring(p, .30 + g * .75, s * .21);
  float way = r.y + s * .5;
  c += uTint * line(r.x - .555 * wide, px * .6) * smoothstep(-.75, -.68, sin(way * 3.)) * dim(r, len) * .85;
  // Ticks, like a dial
  r = ring(p, -.24 - g * .55, 1.3 - s * .13);
  way = r.y - s * .22;
  float cell = fract(way * 19.0986), big = step(.9, fract((floor(way * 19.0986) + .5) / 10.));
  c += uTint * smoothstep(.16, .06, abs(cell - .5)) * smoothstep(px, 0., abs(r.x - .655 * wide) - .010 - big * .011) * dim(r, len) * (.42 + big * .5);
  // Three heavy arcs
  r = ring(p, .16 + g * .95, 2.4 + s * .17);
  way = r.y - s * .9;
  float arcs = smoothstep(.30, .33, sin(way * 3.) * .5 + .5 - .22);
  c += mix(uTint, uHot, .25) * (line(r.x - .765 * wide, .0085) * arcs * .8 + line(r.x - .79 * wide, px * .3) * .28) * dim(r, len);
  // Data running round the outside
  r = ring(p, -.12 - g * .35, .5 + s * .06);
  way = (r.y + 3.14159) / 6.28318 * 90.;
  float id = floor(way), on = step(.58 - uStir * .22, hash(vec3(id, floor(uTime * (1. + uStir * 7.) + hash(vec3(id, 1, 1)) * 9.), 3.)));
  c += uTint * on * smoothstep(.42, .34, abs(fract(way) - .5)) * smoothstep(px, 0., abs(r.x - .885 * wide) - .013) * dim(r, len) * .55;
  c += uTint * line(r.x - .925 * wide, px * .3) * dim(r, len) * .38;
  // A sweep of light, like radar
  float sweep = fract((r.y - s * .8) / 6.28318);
  c += uTint * pow(sweep, 7.) * smoothstep(.93 * wide, .9 * wide, r.x) * smoothstep(.42, .8, r.x) * .13 * (.4 + uPower);

  c = 1. - exp(-c * 1.35);
  c += (hash(vec3(gl_FragCoord.xy, 1.)) - .5) / 255.;
  c = max(c, 0.);
  colour = vec4(c, max(c.r, max(c.g, c.b)));
}`;

// A cloud of sparks: most of them sit just off the core's surface, the rest drift among the rings
const FRED_SPARKS = 1500;
const FRED_DUST = FRED_COMMON + `
out float glow;
void main() {
  float i = float(gl_VertexID), many = ${FRED_SPARKS}.;
  float y = 1. - 2. * (i + .5) / many, a = i * 2.3999632;
  vec3 n = vec3(cos(a) * sqrt(1. - y * y), y, sin(a) * sqrt(1. - y * y));
  n = normalize(n + (vec3(hash(vec3(i, 1., 1.)), hash(vec3(i, 3., 7.)), hash(vec3(i, 9., 4.))) - .5) * .16); // not too tidy
  float luck = hash(vec3(i, 2., 5.)), lift = noise(n * 2.4 + uTime * (.25 + uStir * .5));
  float away = CORE * (1.02 + (lift - .4) * (.16 + uStir * .5) + uVoice * .3 * pow(noise(n * 4. + uTime * 2.4), 2.));
  if (luck > .84) away = CORE * 1.2 + fract(luck * 71. + uTime * .013) * .62; // the drifters
  n.xz *= turn(uSpin * (luck > .84 ? .25 : .35));
  n.xy *= turn(-.35);
  n = facing(n);
  float depth = n.z * .5 + .5;
  gl_Position = vec4(n.xy * away / 1.08 * min(uSize.x, uSize.y) / uSize, 0, 1);
  gl_PointSize = min(uSize.x, uSize.y) * (.0038 + .0062 * depth * luck);
  glow = (.12 + .88 * depth * depth) * (.35 + .65 * lift) * (.5 + uPower * .5);
}`;
const FRED_SPARK = FRED_COMMON + `
in float glow;
out vec4 colour;
void main() {
  float d = length(gl_PointCoord * 2. - 1.), a = smoothstep(1., .1, d) * glow;
  vec3 c = mix(uTint, uHot, .45) * a;
  colour = vec4(c, max(c.r, max(c.g, c.b)));
}`;

const FRED_MOODS = {
  //          colour of the light                bright parts            turning  swing      reach      strength    stir
  idle:      { tint: [.10, .62, 1.00], hot: [.72, .95, 1.0], spin: .35, gyro: .10, open: 0, power: .72, stir: .10 },
  listening: { tint: [.08, .86, .95], hot: [.82, 1.0, 1.0], spin: .22, gyro: 0, open: 1, power: 1.0, stir: .22 },
  talking:   { tint: [.14, .66, 1.00], hot: [.84, .97, 1.0], spin: .55, gyro: .16, open: .4, power: 1.0, stir: .25 },
  working:   { tint: [1.0, .52, .12], hot: [1.0, .90, .62], spin: 1.9, gyro: .85, open: .2, power: 1.05, stir: .75 },
  happy:     { tint: [.10, .90, .58], hot: [.80, 1.0, .90], spin: .8, gyro: .30, open: .6, power: 1.15, stir: .20 },
  bad:       { tint: [1.0, .20, .16], hot: [1.0, .74, .64], spin: .18, gyro: .22, open: 0, power: .8, stir: 1.0 },
  asleep:    { tint: [.12, .34, .56], hot: [.42, .62, .80], spin: .07, gyro: .04, open: -.5, power: .26, stir: 0 },
};

function animateFred(canvas) {
  const gl = canvas.getContext('webgl2', { alpha: true, premultipliedAlpha: true, antialias: false, powerPreference: 'low-power' });
  if (!gl) return null;
  const build = (...sources) => {
    const program = gl.createProgram();
    sources.forEach((source, i) => {
      const s = gl.createShader(i ? gl.FRAGMENT_SHADER : gl.VERTEX_SHADER);
      gl.shaderSource(s, source); gl.compileShader(s);
      if (!gl.getShaderParameter(s, gl.COMPILE_STATUS) && !gl.isContextLost()) console.error(gl.getShaderInfoLog(s));
      gl.attachShader(program, s);
    });
    gl.linkProgram(program);
    const spot = {};
    return gl.getProgramParameter(program, gl.LINK_STATUS) && { program, at: name => spot[name] ??= gl.getUniformLocation(program, name) };
  };
  const light = build('#version 300 es\nvoid main(){gl_Position=vec4(vec2(gl_VertexID%2,gl_VertexID/2)*4.-1.,0,1);}', FRED_LIGHT), dust = build(FRED_DUST, FRED_SPARK);
  if (!light || !dust) return null;
  const still = matchMedia('(prefers-reduced-motion: reduce)').matches;

  const now = structuredClone(FRED_MOODS.idle);
  let mood = 'idle', since = 0, aim = [0, 0], look = [0, 0], cursorAt = -1e9, voice = 0, turned = 0, clock = 0;
  let last = 0, quality = 1, slow = 0, smooth = 0, shown = 0, dead = false;

  function advance(dt) {
    clock += dt;
    const to = FRED_MOODS[mood], ease = 1 - Math.exp(-dt * 3.2), age = clock - since, blend = (a, b, k) => a + (b - a) * k;
    for (const k in now) now[k] = Array.isArray(now[k]) ? now[k].map((v, i) => blend(v, to[k][i], ease)) : blend(now[k], to[k], ease);
    turned += now.spin * dt * (still ? .1 : 1);
    let say = 0;
    if (mood === 'talking') { // syllables at an ordinary speaking pace, with pauses for breath
      const beat = Math.abs(Math.sin(clock * 9.5 + Math.sin(clock * 3.1) * 1.4)) * (.55 + .45 * Math.sin(clock * 5.3 + 1));
      say = Math.sin(clock * 1.25) > -.82 ? .16 + .84 * beat : 0;
    } else if (mood === 'listening') say = .14 + .08 * Math.sin(clock * 2.2);
    else if (mood === 'happy') say = Math.max(0, 1 - age * 1.1);
    else if (mood === 'bad') say = age < 1.4 ? .5 + .5 * Math.sin(age * 26) : .04;
    else if (mood === 'working') say = .1;
    voice = blend(voice, say * (still ? .3 : 1), 1 - Math.exp(-dt * 22));
    const goal = clock - cursorAt < 4 && mood !== 'asleep' ? aim : [Math.sin(clock * .31) * .16, Math.sin(clock * .23 + 1) * .12];
    look = look.map((v, i) => blend(v, goal[i], 1 - Math.exp(-dt * 4)));
  }

  function paint() {
    const area = canvas.clientWidth * canvas.clientHeight;
    if (Math.abs(area - shown) > shown * .2) { shown = area; quality = 1; slow = smooth = 0; }
    const scale = Math.min(Math.max(devicePixelRatio || 1, 1.5), 2) * quality, w = Math.max(1, Math.round(canvas.clientWidth * scale)), h = Math.max(1, Math.round(canvas.clientHeight * scale));
    if (canvas.width !== w || canvas.height !== h) { canvas.width = w; canvas.height = h; }
    gl.viewport(0, 0, w, h);
    gl.clearColor(0, 0, 0, 0); gl.clear(gl.COLOR_BUFFER_BIT);
    for (const { program, at } of [light, dust]) {
      gl.useProgram(program);
      gl.uniform2f(at('uSize'), w, h); gl.uniform2f(at('uLook'), ...look);
      gl.uniform3f(at('uTint'), ...now.tint); gl.uniform3f(at('uHot'), ...now.hot);
      gl.uniform1f(at('uTime'), clock); gl.uniform1f(at('uSpin'), turned); gl.uniform1f(at('uVoice'), voice);
      gl.uniform1f(at('uGyro'), now.gyro); gl.uniform1f(at('uOpen'), now.open); gl.uniform1f(at('uPower'), now.power); gl.uniform1f(at('uStir'), now.stir);
      if (program === light.program) { gl.disable(gl.BLEND); gl.drawArrays(gl.TRIANGLES, 0, 3); }
      else { gl.enable(gl.BLEND); gl.blendFunc(gl.ONE, gl.ONE); gl.drawArrays(gl.POINTS, 0, FRED_SPARKS); }
    }
  }

  function frame(ms) {
    if (dead) return;
    requestAnimationFrame(frame);
    const gap = ms - last, calm = mood === 'asleep' || still, idle = mood === 'idle' && clock - cursorAt > 4;
    if (document.hidden || gap < (calm ? 60 : idle ? 30 : 13)) return; // resting, he can move at a lower rate and save power
    last = ms;
    if (gap < 200 && !calm && !idle) {
      // if this Mac is too busy to keep up, draw fewer pixels rather than fewer frames
      slow = slow * .95 + (gap > 22 ? .05 : 0);
      smooth = gap > 22 ? 0 : smooth + gap;
      if (slow > .5 && quality > .5) { quality -= .1; slow = 0; }
      else if (smooth > 20000 && quality < 1) { quality = Math.min(1, quality + .1); smooth = 0; }
    }
    advance(Math.min(gap / 1000, .1));
    paint();
  }
  canvas.addEventListener('webglcontextlost', e => { e.preventDefault(); dead = true; canvas.dispatchEvent(new Event('lost')); });
  requestAnimationFrame(frame);
  return {
    get quality() { return quality; },
    mood(m) { if (m !== mood && FRED_MOODS[m]) { mood = m; since = clock; } },
    look(x, y) { aim = [Math.max(-.5, Math.min(.5, x * .6)), Math.max(-.4, Math.min(.4, y * .6))]; cursorAt = clock; },
    settle(seconds) { for (let t = 0; t < seconds; t += 1 / 60) advance(Math.min(1 / 60, seconds - t)); paint(); }, // for still pictures
  };
}
