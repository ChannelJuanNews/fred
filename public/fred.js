// Fred himself: a frog on a lily pad, drawn live. What he is doing sets his face, his arms and what he holds.
// Distances are in frog units: he is about 290 tall, his feet are at 0 and up is negative.
const FRED_MOODS = {
  //          eyes open  smile     mouth    laptop     arms up   worry     throat   breaths  light left
  idle:      { eyes: 1, smile: 1, gape: 0, laptop: 0, cheer: 0, worry: 0, puff: .10, breath: 1.5, light: 1 },
  listening: { eyes: 1.08, smile: .6, gape: 0, laptop: 0, cheer: 0, worry: 0, puff: .55, breath: 1.8, light: 1 },
  talking:   { eyes: 1, smile: .8, gape: 1, laptop: 0, cheer: 0, worry: 0, puff: .30, breath: 1.8, light: 1 },
  working:   { eyes: .84, smile: .5, gape: 0, laptop: 1, cheer: 0, worry: 0, puff: .05, breath: 2.0, light: 1 },
  happy:     { eyes: 1, smile: 1.25, gape: .75, laptop: 0, cheer: 1, worry: 0, puff: .05, breath: 2.2, light: 1 },
  bad:       { eyes: .9, smile: -.75, gape: 0, laptop: 0, cheer: 0, worry: 1, puff: 0, breath: 2.4, light: .95 },
  asleep:    { eyes: 0, smile: .45, gape: 0, laptop: 0, cheer: 0, worry: 0, puff: .12, breath: .9, light: .7 },
};
const FROG = { top: '#b4f07a', skin: '#74cc5a', low: '#3c9650', dark: '#2b7741', line: '#184a2b', belly: '#f3f9cf', bellyLow: '#cfe59c', ink: '#14201a', gold: '#ffc65c' };

const frogOval = (x, y, rx, ry, turn = 0) => { const p = new Path2D(); p.ellipse(x, y, rx, ry, turn, 0, 7); return p; };
const FROG_HEAD = new Path2D('M-124 -172C-126 -216 -84 -240 0 -240S126 -216 124 -172C122 -124 70 -104 0 -104S-122 -124 -124 -172Z');
const FROG_BODY = new Path2D('M-84 -118C-104 -86 -112 -8 -62 -4C-30 0 30 0 62 -4C112 -8 104 -86 84 -118Z');

// A rounded, lit shape: light from above, a bright edge at the top and shade gathering underneath
function frogSolid(g, path, top, bottom, colours, edge = 1) {
  const fill = g.createLinearGradient(0, top, 0, bottom);
  colours.forEach((c, i) => fill.addColorStop(i / (colours.length - 1), c));
  g.fillStyle = fill; g.fill(path);
  if (!edge) return;
  g.save(); g.clip(path); g.lineJoin = 'round';
  for (const w of [26, 17, 9]) { g.save(); g.translate(0, -2); g.strokeStyle = `rgba(12,60,40,${.10 * edge})`; g.lineWidth = w; g.stroke(path); g.restore(); }
  g.translate(0, 5); g.globalCompositeOperation = 'lighter'; g.strokeStyle = `rgba(190,255,150,${.16 * edge})`; g.lineWidth = 5; g.stroke(path);
  g.restore();
}

function frogHand(g, x, y, spread, side) { // three round fingers
  g.lineCap = 'round'; g.strokeStyle = FROG.skin; g.lineWidth = 11;
  for (const a of [-1, 0, 1]) {
    const angle = spread + a * .62, tx = x + Math.cos(angle) * 15 * side, ty = y + Math.sin(angle) * 12;
    g.beginPath(); g.moveTo(x, y); g.lineTo(tx, ty); g.stroke();
    g.fillStyle = FROG.top; g.beginPath(); g.arc(tx, ty, 6.6, 0, 7); g.fill();
  }
}

// `p` is his pose: the numbers of a mood, plus where he looks and what is moving at this moment
function drawFrog(g, p) {
  const mix = (a, b, k) => a + (b - a) * k, [lx, ly] = p.look, breath = Math.sin(p.breathing) * .5 + .5;
  if (p.pad) {
    const pad = (y, colour) => { g.fillStyle = colour; g.beginPath(); g.moveTo(60, y + 4); g.ellipse(0, y, 178, 33, 0, .68, .50 + Math.PI * 2); g.closePath(); g.fill(); };
    g.fillStyle = '#123f2e'; g.fill(frogOval(0, 9, 178, 33));
    const c = g.createRadialGradient(0, -6, 10, 0, 0, 180); c.addColorStop(0, '#3f9a5c'); c.addColorStop(1, '#1f6a45');
    pad(0, c);
    g.strokeStyle = 'rgba(160,235,160,.17)'; g.lineWidth = 2.5; g.lineCap = 'round';
    for (const a of [1.25, 2, 2.7, 3.5, 4.2, 5, 5.8]) { g.beginPath(); g.moveTo(Math.cos(a) * 26, Math.sin(a) * 5); g.lineTo(Math.cos(a) * 158, Math.sin(a) * 28); g.stroke(); }
  }
  const air = Math.min(1, p.hop / 60);
  g.fillStyle = `rgba(3,20,16,${.5 - .25 * air})`; g.beginPath(); g.ellipse(0, 1, 128 - 30 * air, 15 - 4 * air, 0, 0, 7); g.fill();

  g.save();
  g.translate(p.shake, -p.hop); g.scale(1 - p.stretch * .5, 1 + p.stretch);
  // back legs
  for (const s of [-1, 1]) {
    g.save(); g.scale(s, 1); g.lineCap = 'round';
    g.strokeStyle = FROG.low; g.lineWidth = 15;
    for (const [x, y] of [[148, -9], [136, 0], [112, 4]]) { g.beginPath(); g.moveTo(88, -10); g.lineTo(x, y); g.stroke(); }
    g.fillStyle = FROG.skin; for (const [x, y] of [[149, -9], [137, 0], [113, 4]]) { g.beginPath(); g.arc(x, y, 8, 0, 7); g.fill(); }
    frogSolid(g, frogOval(88, -46, 40, 46, -.42), -96, 0, [FROG.skin, FROG.low, FROG.dark]);
    g.restore();
  }
  frogSolid(g, FROG_BODY, -120, 0, [FROG.skin, FROG.low]);
  g.save(); g.clip(FROG_BODY);
  const pale = g.createLinearGradient(0, -110, 0, 0); pale.addColorStop(0, FROG.bellyLow); pale.addColorStop(.35, FROG.belly); pale.addColorStop(1, FROG.bellyLow);
  g.fillStyle = pale; g.fill(frogOval(0, -48, 62 + breath * 2, 64 + breath * 2)); g.restore();

  // front legs: on the ground, at the keys, or in the air
  const arms = () => {
    for (const s of [-1, 1]) {
      const tap = p.laptop * Math.max(0, Math.sin(p.typing + (s > 0 ? 2.1 : 0))) * 9, wave = p.cheer * Math.sin(p.breathing * 5 + s) * 7;
      const x = mix(mix(50, 84, p.laptop), 146, p.cheer), y = mix(mix(-7, -34 - tap, p.laptop), -186 + wave, p.cheer);
      const ex = mix(mix(84, 112, p.laptop), 138, p.cheer), ey = mix(mix(-52, -66, p.laptop), -104, p.cheer);
      g.save(); g.scale(s, 1); g.lineCap = 'round';
      for (const [w, c] of [[27, FROG.dark], [23, FROG.skin]]) { g.strokeStyle = c; g.lineWidth = w; g.beginPath(); g.moveTo(66, -100); g.quadraticCurveTo(ex, ey, x, y); g.stroke(); }
      frogHand(g, x, y, mix(mix(1.35, 2.4, p.laptop), -1.3, p.cheer), 1);
      g.restore();
    }
  };
  if (p.cheer < .4) arms();

  g.save();
  g.translate(lx * 9, -ly * 6 + breath * 2.4 + p.laptop * 3); g.rotate(p.tilt);
  // throat, which fills when he listens or speaks
  const throat = 24 + p.puff * 34, t = g.createRadialGradient(-10, -116, 4, 0, -104, throat * 1.7); t.addColorStop(0, '#fffde6'); t.addColorStop(1, FROG.bellyLow);
  g.fillStyle = 'rgba(20,70,45,.28)'; g.fill(frogOval(0, -103 + p.puff * 12, throat * 1.55 + 3, throat + 4));
  g.fillStyle = t; g.fill(frogOval(0, -107 + p.puff * 12, throat * 1.55, throat));
  // eye bumps sit behind the brow, then the head, then the eyes
  const ex = 66, ey = -238;
  for (const s of [-1, 1]) frogSolid(g, frogOval(s * ex + lx * 3, ey, 43, 43), ey - 43, ey + 43, [FROG.top, FROG.skin]);
  frogSolid(g, FROG_HEAD, -240, -104, [FROG.top, FROG.skin, FROG.low]);
  g.fillStyle = 'rgba(43,125,66,.33)';
  for (const [x, y, r] of [[-104, -196, 7], [-92, -212, 4.500], [103, -200, 6], [111, -184, 4], [6, -226, 4.500], [-9, -231, 3]]) { g.beginPath(); g.ellipse(x, y, r * 1.15, r * .9, 0, 0, 7); g.fill(); }
  const fx = lx * 13, fy = -ly * 9; // the face slides over the head as he turns
  for (const s of [-1, 1]) {
    const x = s * ex + lx * 6, y = ey + 1 - ly * 3, r = 32, open = Math.max(0, p.eyes * (1 - p.blink));
    g.save(); g.clip(frogOval(x, y, r, r));
    const white = g.createRadialGradient(x - 6, y - 4, 6, x, y, r); white.addColorStop(0, '#fff'); white.addColorStop(.75, '#f6faf0'); white.addColorStop(1, '#c4d8bf');
    g.fillStyle = white; g.fillRect(x - r, y - r, r * 2, r * 2);
    const px = x + lx * 21 - s * 3, py = y - ly * 20 + p.laptop * 6, pr = 20.500 + p.puff * 1.500;
    g.fillStyle = '#c98a22'; g.beginPath(); g.arc(px, py, pr + 2.500, 0, 7); g.fill();
    g.fillStyle = FROG.ink; g.beginPath(); g.arc(px, py, pr, 0, 7); g.fill();
    g.fillStyle = '#fff'; g.beginPath(); g.arc(px + 7, py - 8, 6.800, 0, 7); g.fill();
    g.globalAlpha = .75; g.beginPath(); g.arc(px - 7.500, py + 8, 3, 0, 7); g.fill(); g.globalAlpha = 1;
    // lids
    g.translate(x, y); g.rotate(p.worry * s * .34);
    const lid = -r + (1 - Math.min(1, open)) * r * 2 + p.worry * 9 - 1;
    g.fillStyle = 'rgba(15,50,30,.22)'; g.fillRect(-50, -60, 100, 64 + lid); g.fillStyle = FROG.skin; g.fillRect(-50, -60, 100, 60 + lid);
    if (lid > -r + 3) { g.fillStyle = FROG.low; g.fillRect(-50, lid - 3, 100, 3.500); }
    g.restore();
    const shut = Math.max(p.grin, open < .12 ? 1 : 0);
    if (shut > .5) { // closed in sleep, or squeezed shut with joy
      g.fillStyle = FROG.skin; g.fill(frogOval(x, y, r + .5, r + .5));
      const bend = p.grin > .5 ? -19 : 13;
      g.strokeStyle = FROG.line; g.lineWidth = 7; g.lineCap = 'round'; g.beginPath(); g.moveTo(x - 19, y + 3 - bend * .3); g.quadraticCurveTo(x, y + 3 + bend * 1.5, x + 19, y + 3 - bend * .3); g.stroke();
    }
  }
  g.fillStyle = 'rgba(24,74,43,.75)'; for (const s of [-1, 1]) { g.beginPath(); g.ellipse(s * 11 + fx, -199 + fy, 3.200, 2.400, s * .5, 0, 7); g.fill(); }
  for (const s of [-1, 1]) {
    const x = s * 92 + fx * .6, y = -165 + fy, c = g.createRadialGradient(x, y, 1, x, y, 17); c.addColorStop(0, 'rgba(255,146,98,.72)'); c.addColorStop(1, 'rgba(255,146,98,0)');
    g.fillStyle = c; g.beginPath(); g.arc(x, y, 17, 0, 7); g.fill();
  }
  // mouth
  const w = mix(46, 70, Math.min(1, Math.abs(p.smile))), my = -170 + fy + (p.smile < 0 ? 12 : 0), deep = p.smile * 26, gape = p.gape * 34;
  g.strokeStyle = FROG.line; g.lineWidth = 6; g.lineCap = g.lineJoin = 'round';
  if (gape > 1.500) {
    const mouth = new Path2D(`M${fx - w} ${my}Q${fx} ${my + deep * 1.5} ${fx + w} ${my}Q${fx + w * .55} ${my + deep * 1.3 + gape * 1.7} ${fx} ${my + deep * 1.1 + gape * 1.250}Q${fx - w * .55} ${my + deep * 1.3 + gape * 1.7} ${fx - w} ${my}Z`);
    g.fillStyle = '#5d1f2b'; g.fill(mouth); g.save(); g.clip(mouth); g.fillStyle = '#f7828c'; g.fill(frogOval(fx, my + deep + gape * 1.500, 34, 6 + gape * .5)); g.restore(); g.stroke(mouth);
  } else { g.beginPath(); g.moveTo(fx - w, my); g.quadraticCurveTo(fx, my + deep * 2, fx + w, my); g.stroke(); }
  if (p.smile > .3) { g.lineWidth = 5; for (const s of [-1, 1]) { g.beginPath(); g.moveTo(fx + s * (w - 3), my + 4); g.quadraticCurveTo(fx + s * (w + 5), my - 1, fx + s * (w + 6), my - 7); g.stroke(); } }
  if (p.tongue) { // out to a firefly
    const [x, y, k] = p.tongue, sx = fx, sy = my + deep * .9, tx = mix(sx, x, k), ty = mix(sy, y, k);
    g.strokeStyle = '#f7828c'; g.lineWidth = 9; g.beginPath(); g.moveTo(sx, sy); g.quadraticCurveTo((sx + tx) / 2, (sy + ty) / 2 + 12 * k, tx, ty); g.stroke();
    g.fillStyle = '#ff9aa2'; g.beginPath(); g.arc(tx, ty, 9, 0, 7); g.fill();
  }
  if (p.worry > .3) { // a drop of sweat
    const slide = (p.breathing * .35) % 1, x = 112, y = -226 + slide * 34; g.globalAlpha = Math.min(1, (1 - slide) * 2) * p.worry;
    g.fillStyle = '#8fd6ff'; g.beginPath(); g.moveTo(x, y - 17); g.quadraticCurveTo(x + 11, y, x, y + 5); g.quadraticCurveTo(x - 11, y, x, y - 17); g.fill(); g.globalAlpha = 1;
  }
  g.restore();
  if (p.cheer >= .4) arms();

  if (p.laptop > .02) {
    g.save(); g.globalAlpha = Math.min(1, p.laptop * 1.6); g.translate(0, (1 - p.laptop) * 34);
    // light from the screen on his face
    g.save(); g.globalCompositeOperation = 'source-atop';
    const c = g.createRadialGradient(0, -100, 10, 0, -110, 150), flicker = .24 + .05 * Math.sin(p.typing * .7); c.addColorStop(0, `rgba(255,205,105,${flicker * 1.4})`); c.addColorStop(1, 'rgba(255,190,80,0)');
    g.fillStyle = c; g.fillRect(-160, -270, 320, 320); g.restore();
    const lid = new Path2D(); lid.roundRect(-76, -92, 152, 92, 11);
    const m = g.createLinearGradient(-76, -92, 60, 0); m.addColorStop(0, '#e6edf2'); m.addColorStop(1, '#95a5b3'); g.fillStyle = m; g.fill(lid);
    g.strokeStyle = '#ffe2a0'; g.lineWidth = 3; g.beginPath(); g.moveTo(-66, -92); g.lineTo(66, -92); g.stroke();
    g.fillStyle = '#7b8b99'; g.beginPath(); g.roundRect(-88, -5, 176, 10, 5); g.fill();
    g.fillStyle = FROG.low; g.beginPath(); g.moveTo(0, -47); g.arc(0, -47, 14, -.35, -1.05 + Math.PI * 2); g.closePath(); g.fill(); // a lily pad for a badge
    g.restore();
  }
  g.restore();
}

function animateFred(canvas) {
  const g = canvas.getContext('2d');
  if (!g) return null;
  const still = matchMedia('(prefers-reduced-motion: reduce)').matches;
  const now = { ...FRED_MOODS.idle }, flies = Array.from({ length: 9 }, (_, i) => ({ a: i * 2.4, r: .45 + (i * .37) % .55, h: (i * .61) % 1, seed: i * 1.7, back: 0 }));
  let mood = 'idle', since = 0, aim = [0, 0], look = [0, 0], cursorAt = -1e9, clock = 0, last = 0, voice = 0, breathing = 0, typing = 0, blinkAt = 2, hunt = null, huntAt = 14, view = { w: 1, h: 1, big: true };

  const place = f => { // where a firefly is, in frog units
    const wide = Math.min(330, view.w / view.k / 2 - 14);
    return [Math.sin(f.a + clock * .11 + Math.sin(clock * .23 + f.seed) * .5) * wide * f.r, -70 - f.h * 215 + Math.sin(clock * .6 + f.seed * 3) * 16];
  };
  function advance(dt) {
    clock += dt;
    const to = FRED_MOODS[mood], age = clock - since, near = k => 1 - Math.exp(-dt * k);
    for (const k in now) now[k] += (to[k] - now[k]) * near(k === 'cheer' || k === 'eyes' ? 11 : 7);
    breathing += now.breath * dt; typing += dt * (Math.sin(clock * .9) > -.6 ? 17 : 3);
    let say = 0;
    if (mood === 'talking') { // syllables at an ordinary speaking pace, with pauses for breath
      const beat = Math.abs(Math.sin(clock * 9.5 + Math.sin(clock * 3.1) * 1.4)) * (.55 + .45 * Math.sin(clock * 5.3 + 1));
      say = Math.sin(clock * 1.25) > -.82 ? .12 + .88 * beat : 0;
    }
    voice += (say - voice) * near(22);
    if (clock > blinkAt + .16) blinkAt = clock + (Math.sin(clock * 77) > .6 ? .12 : 2.2 + 2.4 * Math.abs(Math.sin(clock * 13)));
    let goal = clock - cursorAt < 4 && mood !== 'asleep' ? aim : [Math.sin(clock * .43) * Math.sin(clock * .19) * .42, Math.sin(clock * .31 + 1) * .14];
    if (mood === 'working') goal = [Math.sin(clock * 1.3) * .14, -.26];
    if (mood === 'bad' && age < 6) goal = [Math.sin(clock * .8) * .12, -.12];
    // now and then, with nothing to do, he catches a firefly
    if (mood !== 'idle' || !view.big || still) hunt = null, huntAt = Math.max(huntAt, clock + 10);
    else if (!hunt && clock > huntAt) {
      const fly = flies.find(f => { const [x, y] = place(f); return !f.back && Math.abs(x) > 90 && Math.abs(x) < 250 && y > -270 && y < -120; });
      if (fly) hunt = { fly, at: clock }; else huntAt = clock + 1;
    }
    if (hunt) {
      const [x, y] = hunt.spot || place(hunt.fly), t = clock - hunt.at;
      goal = [Math.max(-.5, Math.min(.5, x / 320)), Math.max(-.3, Math.min(.3, (-y - 190) / 260))];
      if (t > .9 && !hunt.spot) hunt.spot = place(hunt.fly);
      if (t > 1.0) hunt.fly.back = clock + 6;
      if (t > 1.25) { hunt = null; huntAt = clock + 25 + 20 * Math.abs(Math.sin(clock)); }
    }
    for (const f of flies) if (f.back && clock > f.back) f.back = 0, f.a += 2;
    look = look.map((v, i) => v + (goal[i] - v) * near(hunt ? 9 : 6));
  }

  function pose() {
    const age = clock - since, p = { ...now, look, breathing, typing, hop: 0, stretch: 0, shake: 0, grin: 0, tongue: null, pad: view.big, blink: 0 };
    p.tilt = still ? 0 : mood === 'listening' ? .07 : Math.sin(clock * .37) * .018 + (mood === 'talking' ? Math.sin(clock * 2.1) * .022 : 0);
    const b = clock - blinkAt; if (b > 0 && b < .16 && mood !== 'asleep') p.blink = Math.sin(b / .16 * Math.PI);
    p.gape = mood === 'talking' ? voice : mood === 'idle' ? 0 : now.gape;
    p.puff = Math.max(0, now.puff + voice * .35 + (mood === 'listening' ? Math.sin(clock * 3) * .14 : 0) + Math.sin(breathing * 2) * .03);
    if (mood === 'happy') {
      p.grin = 1;
      if (!still && age < 1.5) { // three hops, each smaller
        const k = Math.min(2, Math.floor(age / .5)), t = (age % .5) / .5, tall = [1, .7, .4][k];
        p.hop = Math.sin(t * Math.PI) * 46 * tall * (view.big ? 1 : .12); p.stretch = (t < .1 || t > .9 ? -.09 : .05 * Math.cos((t - .5) * Math.PI)) * tall;
      }
    } else if (mood === 'bad' && age < .7 && !still) p.shake = Math.sin(age * 42) * 7 * (1 - age / .7);
    if (hunt?.spot) { const t = clock - hunt.at - .9; if (t > 0) { p.tongue = [...hunt.spot, t < .1 ? t / .1 : Math.max(0, 1 - (t - .1) / .2)]; p.gape = .45; } }
    return p;
  }

  function paint() {
    const scale = Math.min(Math.max(devicePixelRatio || 1, 1.5), 2), cw = canvas.clientWidth, ch = canvas.clientHeight, w = Math.max(1, Math.round(cw * scale)), h = Math.max(1, Math.round(ch * scale));
    if (canvas.width !== w || canvas.height !== h) { canvas.width = w; canvas.height = h; }
    const big = Math.min(cw, ch) > 120, k = big ? Math.min(cw / 370, ch / 372) : Math.min(cw, ch) / 312;
    view = { w: cw, h: ch, k, big };
    g.setTransform(1, 0, 0, 1, 0, 0); g.clearRect(0, 0, w, h);
    g.setTransform(scale * k, 0, 0, scale * k, w / 2, h - (big ? 48 : 14) * k * scale);
    drawFrog(g, pose());
    if (now.light < .99) { g.save(); g.globalCompositeOperation = 'source-atop'; g.fillStyle = `rgba(8,22,46,${1 - now.light})`; g.fillRect(-2000, -2000, 4000, 4000); g.restore(); }
    if (big) for (const f of flies) { // behind him, except the one he is about to catch
      if (f.back) continue;
      g.globalCompositeOperation = hunt?.fly === f ? 'source-over' : 'destination-over';
      const [x, y] = hunt?.fly === f && hunt.spot ? hunt.spot : place(f), glow = (.35 + .65 * Math.abs(Math.sin(clock * .9 + f.seed * 2))) * (mood === 'asleep' ? .5 : 1);
      const c = g.createRadialGradient(x, y, 0, x, y, 15); c.addColorStop(0, `rgba(255,236,170,${glow})`); c.addColorStop(.16, `rgba(255,200,92,${glow * .85})`); c.addColorStop(.4, `rgba(255,180,60,${glow * .22})`); c.addColorStop(1, 'rgba(255,170,50,0)');
      g.fillStyle = c; g.fillRect(x - 15, y - 15, 30, 30);
    }
    g.globalCompositeOperation = 'source-over';
    if (mood === 'asleep' && now.eyes < .2) for (const i of [0, 1, 2]) {
      const t = ((still ? .5 : clock * .22) + i / 3) % 1; g.globalAlpha = Math.sin(t * Math.PI) * .8; g.fillStyle = '#a9c8e6'; g.font = `700 ${(big ? 17 : 34) + t * 20}px -apple-system, sans-serif`;
      g.fillText('z', 84 + t * 48 + Math.sin(t * 7) * 6, -258 - t * (big ? 52 : 10)); g.globalAlpha = 1;
    }
  }

  function frame(ms) {
    if (!canvas.isConnected) return;
    requestAnimationFrame(frame);
    const calm = mood === 'asleep' || still, idle = mood === 'idle' && clock - cursorAt > 4 && !hunt;
    if (document.hidden || ms - last < (calm ? 60 : idle ? 30 : 13)) return; // resting, he can move at a lower rate and save power
    advance(Math.min((ms - last) / 1000, .1)); last = ms;
    paint();
  }
  requestAnimationFrame(frame);
  return {
    mood(m) { if (m !== mood && FRED_MOODS[m]) { mood = m; since = clock; } },
    look(x, y) { aim = [Math.max(-.5, Math.min(.5, x * .6)), Math.max(-.4, Math.min(.4, y * .6))]; cursorAt = clock; },
    settle(seconds) { for (let t = 0; t < seconds; t += 1 / 60) advance(Math.min(1 / 60, seconds - t)); paint(); }, // for still pictures
  };
}
