// The CppDesk film. render(t) draws the picture at t seconds and nothing else, so every frame can be made on its own.
// 120 beats a minute: a beat is 0.5 s, a bar 2 s. sound.mjs uses the same times.
const LENGTH = 38;
const $ = (id) => document.getElementById(id);
const all = (q) => [...document.querySelectorAll(q)];
const PAPER = '#EEE8DE', CREAM = '#FBF8F2', INK = '#1B1714', ORANGE = '#C4542E', LIT = '#E8683A';

// ---- Time ----
const clamp = (x, a = 0, b = 1) => Math.min(b, Math.max(a, x));
const mix = (a, b, p) => a + (b - a) * p;
const linear = (x) => x;
const out = (x) => 1 - (1 - x) ** 4;
const outX = (x) => (x >= 1 ? 1 : 1 - 2 ** (-10 * x));
const into = (x) => x ** 3;
const both = (x) => (x < 0.5 ? 4 * x ** 3 : 1 - (2 - 2 * x) ** 3 / 2);
const whip = (x) => (x < 0.5 ? 16 * x ** 5 : 1 - (2 - 2 * x) ** 5 / 2);
const back = (x) => 1 + 2.4 * (x - 1) ** 3 + 1.4 * (x - 1) ** 2;
const P = (t, a, b, ease = out) => ease(clamp((t - a) / (b - a)));
const ring = (t, t0, freq = 22, decay = 6) => (t < t0 ? 0 : Math.exp(-decay * (t - t0)) * Math.sin(freq * (t - t0)));
/** keys: [time, value(s), ease into this key] */
function K(t, keys) {
  if (t <= keys[0][0]) return keys[0][1];
  for (let i = 1; i < keys.length; i++) {
    const [t1, v1, ease = both] = keys[i], [t0, v0] = keys[i - 1];
    if (t < t1) { const p = ease((t - t0) / (t1 - t0)); return Array.isArray(v1) ? v1.map((v, k) => mix(v0[k], v, p)) : mix(v0, v1, p); }
  }
  return keys.at(-1)[1];
}
function random(seed) { let s = seed; return () => { s = (s * 1664525 + 1013904223) >>> 0; return s / 4294967296; }; }
const show = (el, on) => { el.style.display = on ? '' : 'none'; return on; };

// ---- Letters ----
function split(el, words) {
  const parts = words ? el.textContent.split(/(?<= )/) : [...el.textContent];
  el.innerHTML = '';
  return (el.letters = parts.map((ch) => { const s = document.createElement('span'); s.className = 'c'; s.textContent = ch; el.append(s); return s; }));
}
/** The letters rise out of the line at a and leave through its top at b */
function say(el, t, a, b, gap = 0.022) {
  if (!show(el, t >= a && t < b + 0.35)) return;
  el.letters.forEach((s, i) => {
    const y = 115 * (1 - P(t, a + i * gap, a + i * gap + 0.45, outX)) - 120 * P(t, b + i * 0.008, b + i * 0.008 + 0.24, into);
    s.style.transform = `translateY(${y}%) rotate(${(1 - P(t, a + i * gap, a + i * gap + 0.5)) * 9}deg)`;
  });
}

// ---- The wire ----
const A = 640, B = 9360, WY = 150;
const headKeys = [[4.25, A], [5, 3100], [5.4, 3900, linear], [6, 5700], [6.4, 6350, linear], [7, 8150], [7.5, 8550, linear], [8, B, into]];
const head = (t) => K(t, headKeys);
function passed(x) { let a = 4.25, b = 8; for (let i = 0; i < 24; i++) { const m = (a + b) / 2; head(m) < x ? (a = m) : (b = m); } return b; }
function wireY(x, t) {
  const h = head(t), u = (x - A) / (B - A);
  if (t < 8) return WY + 75 * Math.sin(x / 300 - t * 9) * clamp((x - A) / 500) * clamp((h - x) / 700);
  const k = t - 8;
  return WY + Math.sin(Math.PI * u) * 330 * (1 - Math.exp(-3 * k)) + 420 * Math.exp(-2.1 * k) * Math.sin(k * 24) * Math.sin(3 * Math.PI * u);
}
/** A wire across the whole picture, plucked at the given times */
function plucked(y, t, times, x1 = 1970) {
  let d = '', a = 0;
  for (const k of times) a += 46 * ring(t, k, 30, 5);
  for (let x = -50; x <= x1; x += 20) d += (d ? 'L' : 'M') + x + ' ' + (y + a * Math.sin(Math.PI * (x + 50) / 1010) + 7 * Math.sin(x / 210 + t * 2.4));
  return d;
}

// ---- Cameras ----
// [x, y, zoom, turn x, turn y, turn z]
const cam = (t) => K(t, [
  [0, [0, -190, 0.74, 0, 0, 0]], [1.7, [40, -190, 0.68, 0, 0, 0], linear], [2.3, [10430, -190, 0.6, 0, 0, 0], whip],
  [3.7, [10520, -190, 0.63, 0, 0, 0], linear], [4.3, [1150, 20, 0.62, 0, -14, 0], whip],
  [5, [2560, -60, 0.6, 0, -12, 1.5]], [5.4, [2800, -60, 0.58, 0, -10, 1], linear], [6, [4950, -60, 0.6, 0, -12, -1.5]], [6.4, [5150, -60, 0.58, 0, -10, -1], linear],
  [7, [7450, -60, 0.6, 0, -12, 1.5]], [7.5, [7750, -60, 0.6, 0, -8, 0], linear], [8, [9560, 60, 0.95, 0, -4, 0], into],
  [8.18, [9600, 60, 1.0, 0, 0, 0], out], [9, [5000, -900, 0.152, 0, 0, 0]], [9.9, [5000, -900, 0.146, 0, 0, 0], linear],
  [10.7, [120, -220, 2.1, 7, -16, 2], whip], [12.2, [210, -225, 2.25, 5, 9, -1], linear], [12.8, [392, -264, 3.1, 0, 0, 0]], [13.2, [392, -264, 3.6, 0, 0, 0]],
]);
const sessionCam = (t) => K(t, [
  [20, [550, 335, 1.5, 0, 0]], [22.35, [550, 335, 1.62, 0, 0], linear], [22.95, [620, 360, 1.16, 4, 10]], [23.45, [740, 372, 1.1, 3, -4]],
  [24.0, [1215, 585, 2.05, 5, -16], whip], [24.9, [1240, 580, 2.15, 4, -11], linear], [25.35, [1235, 205, 2.05, -3, -13]], [26.7, [1245, 215, 2.15, -2, -7], linear],
  [27.45, [640, 395, 1.9, 3, 9], whip], [28.05, [620, 400, 1.95, 2, 5], linear], [28.5, [740, 282, 0.95, 0, 0], whip], [30.05, [740, 285, 0.97, 0, 0], linear], [30.9, [740, 370, 0.13, 0, 0], both],
]);
const lens = (c, depth) => `translate(960px,540px) perspective(${depth}px) rotateX(${c[3]}deg) rotateY(${c[4]}deg) rotateZ(${c[5] || 0}deg) scale(${c[2]}) translate(${-c[0]}px,${-c[1]}px)`;
const hole = (el, x, y, r) => { el.style.clipPath = `circle(${Math.max(0, r)}px at ${x}px ${y}px)`; };

// ---- Once ----
all('h1').forEach((h) => split(h));
const route = all('.route');
const measure = () => route.forEach((h) => h.letters.forEach((s) => { s.world = h.offsetLeft - h.offsetWidth / 2 + s.offsetLeft + s.offsetWidth / 2; s.hit = passed(s.world); }));
$('digits').textContent = '555 000 401'; const digits = split($('digits'));
const answer = $('ans'); answer.textContent = 'The service that passes documents to the printer has stopped. Choose Start the service, then print again.'; split(answer, true);
const sheets = all('.sheet'), paper = all('#sheets i'), mons = all('.mon'), slots = all('.slot'), grounds = all('#feat .bg').slice(0, 6);
for (let i = 0; i < 21; i++) $('bars').append(document.createElement('i'));
const bars = all('#bars i'), strokes = all('#ink path'), logoLines = all('#logo path:not(.mask)');
for (const p of [...strokes, ...logoLines]) { p.size = p.getTotalLength(); p.style.strokeDasharray = p.size + ' 9999'; }
const draw = (p, k) => { p.style.strokeDashoffset = p.size * (1 - k); p.style.opacity = k > 0 ? 1 : 0; };
const fx = $('fx').getContext('2d'), net = $('net').getContext('2d');

// ---- Light and sparks ----
function burst(t, t0, x, y, colour, count, reach, seed = 1) {
  const k = (t - t0) / 0.6;
  if (k <= 0 || k >= 1) return;
  const r = random(seed);
  fx.strokeStyle = colour; fx.lineCap = 'round';
  for (let i = 0; i < count; i++) {
    const a = (i + r() * 0.8) / count * Math.PI * 2, far = reach * (0.45 + r() * 0.55), p0 = out(k), p1 = out(clamp(k - 0.12));
    fx.lineWidth = (4 + r() * 9) * (1 - k);
    fx.beginPath(); fx.moveTo(x + Math.cos(a) * far * p1, y + Math.sin(a) * far * p1); fx.lineTo(x + Math.cos(a) * far * p0, y + Math.sin(a) * far * p0); fx.stroke();
  }
}
function ripple(t, t0, x, y, colour, reach, width = 16) {
  const k = (t - t0) / 0.55;
  if (k <= 0 || k >= 1) return;
  fx.strokeStyle = colour; fx.lineWidth = width * (1 - k); fx.beginPath(); fx.arc(x, y, reach * out(k), 0, 7); fx.stroke();
}
const streaks = (() => { const r = random(7); return Array.from({ length: 70 }, () => [r() * 1920, r() * 1080, 0.4 + r() * 1.5, r()]); })();
function speedLines(t) {
  const a = cam(t), b = cam(t - 1 / 60), v = (a[0] - b[0]) * a[2];
  if (Math.abs(v) < 12 || t > 8.05) return;
  for (const [x0, y, depth, c] of streaks) {
    const x = ((x0 - a[0] * a[2] * depth) % 2600 + 2600) % 2600 - 340, w = v * depth * 2.2;
    fx.strokeStyle = c > 0.8 ? LIT : CREAM; fx.globalAlpha = Math.min(0.34, Math.abs(v) / 400) * (0.4 + c * 0.6); fx.lineWidth = 1 + depth * 2;
    fx.beginPath(); fx.moveTo(x, y); fx.lineTo(x + w, y); fx.stroke();
  }
  fx.globalAlpha = 1;
}

// ---- 0 to 14 s: two machines, one wire ----
function machines(t) {
  const on = show($('world'), t < 13.5);
  show($('dot'), t < 0.75);
  $('dot').style.transform = `translate(960px,540px) scale(${P(t, 0, 0.25, back) * (1 + 0.35 * ring(t, 0.25, 18, 7)) * (1 - P(t, 0.5, 0.62))})`;
  say($('onewire'), t, 8.65, 9.85); $('onewire').style.top = '120px'; $('onewire').style.fontSize = '360px';
  say($('type'), t, 10.9, 12.3); $('type').style.top = '740px'; $('type').style.fontSize = '210px';
  show($('paperA'), t >= 8 && t < 14.4);
  const c = cam(t);
  const hitX = 960 + (B - cam(8)[0]) * cam(8)[2], hitY = 540 + (WY - 60) * 0.95;
  if (t >= 8) hole($('paperA'), hitX, hitY, 2300 * P(t, 8, 8.5, (x) => x ** 1.6));
  if (!on) return;
  const shake = 26 * ring(t, 8, 60, 9);
  $('world').style.transform = `translate(${shake}px,${shake * 0.6}px) ` + lens(c, 1800);
  $('world').style.setProperty('--fg', t < 8.12 ? CREAM : INK);
  $('world').style.setProperty('--wire', t < 8.12 ? LIT : ORANGE);

  say($('here'), t, 0.75, 4.1); say($('there'), t, 2.15, 3.8);
  const wake = P(t, 0.5, 1.0, back);
  $('home').style.transform = `scale(${Math.max(0.001, wake)})`; $('home').style.opacity = t < 0.5 ? 0 : 1;
  all('#home .side > *, #home .main > *').forEach((el, i) => { const p = P(t, 0.65 + i * 0.025, 1.05 + i * 0.025); el.style.opacity = p; el.style.transform = `translateY(${(1 - p) * 26}px)`; });
  $('sleep').style.opacity = 0.86 * (1 - P(t, 8, 8.3)) ;
  $('far').style.transform = `translateX(${70 * ring(t, 8, 26, 7)}px) rotate(${1.6 * ring(t, 8, 26, 6)}deg)`;

  // The wire runs; every letter it passes lights up and hops
  const h = head(t), wired = t >= 4.25;
  show($('wire'), wired); show($('plug'), wired);
  route.forEach((w) => show(w, t > 4 && t < 10.6) && w.letters.forEach((s) => {
    const k = t - s.hit;
    s.style.opacity = mix(0.13, 1, P(t, s.hit - 0.03, s.hit + 0.08));
    s.style.transform = k > 0 ? `translateY(${-150 * Math.exp(-5 * k) * Math.sin(Math.min(k * 11, 1e3))}px) rotate(${9 * Math.exp(-5 * k) * Math.sin(k * 15)}deg)` : '';
  }));
  if (wired) {
    let d = '';
    for (let x = A; x < h; x += 36) d += (d ? 'L' : 'M') + x + ' ' + wireY(x, t).toFixed(1);
    d += `L${h} ${wireY(h, t).toFixed(1)}`;
    all('#wire path').forEach((p) => p.setAttribute('d', d));
    const thick = t < 8 ? 22 : mix(22, 58, P(t, 8.3, 9)) - 36 * P(t, 9.9, 10.5);
    all('#wire path')[1].style.strokeWidth = thick;
    const slope = Math.atan2(wireY(h, t) - wireY(h - 60, t), 60);
    $('plug').style.transform = `translate(${h}px,${wireY(h, t)}px) rotate(${t < 8 ? slope : 0}rad)`; $('plug').style.left = $('plug').style.top = 0;
  }

  // Typing the number
  digits.forEach((s, i) => { const a = 10.95 + i * 0.1, p = P(t, a, a + 0.18, back); s.style.opacity = t >= a ? 1 : 0; s.style.width = t >= a ? '' : 0; s.style.transform = `translateY(${(1 - p) * 20}px) scale(${mix(1.8, 1, p)})`; });
  show($('hint'), t < 10.95);
  $('caret').style.opacity = t > 10.9 && t < 12.1 ? 1 : Math.floor(t * 2) % 2;
  const found = P(t, 11.05, 11.3);
  all('.row').forEach((r, i) => { r.style.background = i ? '' : `rgba(196,84,46,${0.14 * found})`; if (i) r.style.opacity = Math.min(r.style.opacity, 1 - found); });
  const press = P(t, 12.9, 13, linear) - P(t, 13, 13.1, linear);
  $('go').style.transform = `scale(${1 - 0.07 * press})`;
  const go = K(t, [[12, [720, 60]], [12.75, [400, -256], both], [13, [396, -258], linear]]);
  show($('handA'), t > 12 && t < 13.5);
  $('handA').style.transform = `translate(${go[0] - 9}px,${go[1] - 4}px) scale(${1 - 0.12 * press})`; $('handA').style.left = $('handA').style.top = 0; $('handA').style.transformOrigin = '9px 4px';
}

// ---- 13 to 14 s: connected ----
function connected(t) {
  if (show($('flood'), t >= 13 && t < 14.4)) hole($('flood'), 960, 540, 1150 * P(t, 13, 13.35, (x) => x ** 1.5));
  if (!show($('in'), t >= 13.12 && t < 14.15)) return;
  const fly = P(t, 13.72, 14.12, into);
  $('in').style.transform = `scale(${1 + 0.05 * (t - 13.1) + fly * 9})`; $('in').style.transformOrigin = '905px 235px'; $('in').style.opacity = 1 - P(t, 13.98, 14.1, linear);
  $('in').letters.forEach((s, i) => { const p = P(t, 13.12 + i * 0.025, 13.5 + i * 0.025, back); s.style.transform = `scale(${Math.max(0.001, p)}) rotate(${(1 - p) * 24}deg)`; });
}

// ---- 14 to 20 s: six things in six beats ----
const wipes = [(p) => `circle(${p * 1150}px at 960px 540px)`, (p) => `inset(0 0 0 ${100 - p * 100}%)`, (p) => `inset(${100 - p * 100}% 0 0 0)`, (p) => `inset(0 ${100 - p * 100}% 0 0)`, (p) => `circle(${p * 1300}px at 960px 670px)`, (p) => `inset(0 0 ${100 - p * 100}% 0)`];
const lines = ['$ systemctl restart cups', '$ systemctl status cups', '  active (running)', '$ _'];
function features(t) {
  if (!show($('feat'), t >= 13.85 && t < 20.3)) return;
  const n = clamp(Math.floor(t - 14), 0, 5), k = t - 14 - n;
  grounds.forEach((g, i) => { const a = i ? 13.94 + i : 13.8; if (show(g, t >= a && t < a + 1.5)) g.style.clipPath = wipes[i](P(t, a, a + 0.34, both)); });
  slots.forEach((s, i) => { s.style.color = i % 2 ? CREAM : INK; say(s.firstElementChild, t, 14 + i, 14.84 + i, 0.012); show(s, t >= 14 + i && t < 15.05 + i); });
  const fw = $('fwire').firstElementChild;
  fw.setAttribute('d', plucked(0, t, [14, 15, 16, 17, 18, 19])); $('fwire').style.top = '670px';
  fw.style.stroke = n === 1 || n === 5 ? CREAM : n === 3 ? LIT : ORANGE;

  // One box that is each thing in turn
  const box = K(t, [
    [14, [300, 190, 30, 0, 1]], [14.3, [760, 470, 26, 0, 1], back], [14.9, [780, 482, 26, 0, 1], linear],
    [15.2, [600, 380, 24, 0, 1], back], [15.9, [600, 380, 24, 0, 1]], [16.2, [1060, 430, 26, 0, 1], back], [16.9, [1080, 438, 26, 0, 1], linear],
    [17.12, [1130, 20, 10, 0, 1]], [17.9, [1130, 20, 10, 0, 1]], [18.2, [900, 560, 26, -2, 1], back], [18.9, [915, 568, 26, -1, 1], linear], [19.2, [900, 560, 26, 0, 1], back], [20, [900, 560, 26, 0, 1]],
  ]);
  const core = $('core'), gulp = n === 1 ? [0, 1, 2, 3, 4, 5].reduce((s, i) => s + 0.07 * ring(t, 15.34 + i * 0.1, 30, 16), 0) : 0;
  Object.assign(core.style, { width: box[0] + 'px', height: box[1] + 'px', left: -box[0] / 2 + 'px', top: -box[1] / 2 + 'px', borderRadius: box[2] + 'px', transform: `rotate(${box[3]}deg) scale(${1 + gulp},${1 - gulp})`,
    background: n === 1 ? `linear-gradient(${CREAM} 0 24%, ${INK} 24% 25.2%, #E4DCCD 25.2%)` : n === 2 ? INK : n === 3 ? LIT : '#fff', opacity: n === 3 ? 1 - P(t, 17.06, 17.16, linear) : 1, borderColor: n === 3 ? LIT : INK });
  show($('fwire'), t >= 13.95); $('obj').style.transform = `scale(${Math.max(0.001, P(t, 13.95, 14.2, back))})`; $('obj').style.left = '960px'; $('obj').style.top = 670 + 14 * ring(t, 14 + n, 34, 7) + 'px';
  show(core.querySelector('.wall'), n === 0 || n === 5); show($('term'), n === 2); show($('board'), n === 4); show($('curtain'), n === 5);

  mons.forEach((m, i) => { const side = i ? 1 : -1, p = P(t, 14.1, 14.5, back) * (1 - P(t, 14.86, 15.04, into)); show(m, n === 0) && (m.style.transform = `translateX(${side * 690 * p}px) rotateY(${-side * 32 * p}deg) scale(${0.7 + 0.3 * p})`); });
  show($('tab'), n === 1);
  Object.assign($('tab').style, { left: -box[0] / 2 + 'px', top: -box[1] / 2 - 46 + 'px', width: '230px', height: '80px', background: CREAM, border: '4px solid ' + INK });
  sheets.forEach((s, i) => { const a = 14.98 + i * 0.1, p = P(t, a, a + 0.42, linear), x = mix(-1250, 0, out(p)), y = -340 * Math.sin(Math.PI * Math.min(1, p * 1.02)) ** 0.8 + 40 * p; show(s, n === 1 && p > 0 && p < 1) && (s.style.transform = `translate(${x}px,${y}px) rotate(${(1 - p) * -70 + i * 5}deg) scale(${mix(1.15, 0.7, p)})`); });
  if (n === 2) { let left = Math.floor(clamp((k - 0.08) / 0.66) * lines.join('').length), text = ''; for (const l of lines) { text += l.slice(0, Math.max(0, left)) + '\n'; left -= l.length; } $('term').textContent = text; $('term').style.fontSize = '44px'; }
  show($('bars'), n === 3) && bars.forEach((b, i) => { const m = 1 - Math.abs(i - 10) / 11, hgt = 30 + 470 * m ** 0.7 * Math.abs(Math.sin(t * 9 + i * 1.7) * 0.55 + Math.sin(t * 15.7 + i * 0.9) * 0.45) * P(t, 17.06 + Math.abs(i - 10) * 0.008, 17.3 + Math.abs(i - 10) * 0.008, back) * (1 - P(t, 17.84, 17.98, into)); Object.assign(b.style, { left: (i - 10) * 56 - 15 + 'px', height: hgt + 'px', top: -hgt / 2 + 'px', background: i % 3 === 1 ? CREAM : LIT }); });
  const p1 = P(t, 18.14, 18.52, both), p2 = P(t, 18.56, 18.66, linear);
  if (show($('ink'), n === 4)) {
    draw(strokes[0], p1); draw(strokes[1], P(t, 18.58, 18.84, both));
    const s = t < 18.56 ? strokes[0] : strokes[1], at = s.getPointAtLength(s.size * (t < 18.56 ? p1 : P(t, 18.58, 18.84, both)));
    $('pen').style.transform = `translate(${at.x - 490}px,${at.y - 280}px)`; $('pen').style.left = $('pen').style.top = 0;
  }
  show($('pen'), n === 4 && t > 18.1);
  const hand = K(t, [[14.2, [420, 900]], [14.45, [760, 690]], [14.85, [1600, 640], both]]);
  show($('handF'), n === 0 && t > 14.2); $('handF').style.transform = `translate(${hand[0]}px,${hand[1]}px)`; $('handF').style.left = $('handF').style.top = 0;
  const fall = P(t, 19.1, 19.4, into) ; $('curtain').style.transform = `translateY(${-101 + 101 * fall + 3 * ring(t, 19.4, 30, 9)}%)`;
  show($('winonly'), n === 5) && Object.assign($('winonly').style, { left: 0, width: '1920px', textAlign: 'center', top: '985px', opacity: P(t, 19.1, 19.25) });
  $('drop').style.transform = `translateY(${-100 + 100 * P(t, 19.66, 20, into)}%)`;
}

// ---- 20 to 31 s: Deskpal ----
function deskpal(t) {
  if (!show($('pal'), t >= 20 && t < 31)) return;
  const c = sessionCam(t), at = (x, y) => [960 + (x - c[0]) * c[2], 540 + (y - c[1]) * c[2]];
  $('sess').style.transform = lens(c, 2200);
  say($('stuck'), t, 20.5, 21.62); say($('ask'), t, 21.75, 23); $('stuck').style.top = '60px'; $('ask').style.top = '60px'; $('ask').style.fontSize = '240px';
  say($('points'), t, 27.95, 30); say($('click'), t, 28.9, 30.05);
  const lit = P(t, 22.35, 22.95, (x) => x ** 2);
  const mid = at(690, 300);
  hole($('light'), mid[0], mid[1], lit >= 1 ? 9999 : 2200 * lit); hole($('frame'), 690, 300, lit >= 1 ? 4000 : 1400 * lit);
  show($('frame'), t >= 22.35);
  $('light').style.background = `color-mix(in srgb, ${INK} ${100 * P(t, 30.05, 30.6, linear)}%, ${PAPER})`;
  const open = P(t, 23.02, 23.5);
  $('frame').style.width = 1100 + 380 * open + 'px';

  // The problem
  const jolt = 24 * (ring(t, 20.02, 50, 9) + ring(t, 20.5, 55, 10) + ring(t, 20.75, 55, 10));
  const pop = P(t, 20, 20.25, back), fixed = P(t, 29.05, 29.35, back);
  $('dlg').style.transform = `translateX(${jolt}px) scale(${pop * (1 + 0.1 * ring(t, 29.04, 20, 6))})`;
  $('dlg').querySelector('.done').style.clipPath = `circle(${560 * P(t, 29.04, 29.4)}px at 300px 158px)`;
  const tick = $('dlg').querySelector('.done path'); tick.size ??= tick.getTotalLength(); tick.style.strokeDasharray = tick.size; tick.style.strokeDashoffset = tick.size * (1 - P(t, 29.14, 29.42)); $('dlg').querySelector('.done h3').style.transform = `scale(${Math.max(0.01, fixed)})`;
  paper.forEach((s, i) => { const a = 29.22 + i * 0.09, p = (t - a) / 1.1, side = i % 2 ? 1 : -1; show(s, p > 0 && p < 1) && (s.style.transform = `translate(${550 + side * (60 + 95 * i) * p * 1.3}px,${330 - 620 * p + 660 * p * p}px) rotate(${side * 130 * p}deg) scale(${0.62})`); });

  // The question: a picture of the screen goes along
  const snap = P(t, 23.55, 24.05, both);
  show($('shot'), t >= 23.5 && t < 24.05);
  Object.assign($('shot').style, { left: mix(0, 1131, snap) + 'px', top: mix(46, 605, snap) - 150 * Math.sin(Math.PI * snap) + 'px', width: mix(1100, 48, snap) + 'px', height: mix(694, 27, snap) + 'px', borderWidth: mix(9, 1, snap) + 'px', filter: `brightness(${1 + 0.6 * (1 - P(t, 23.5, 23.62))})` });
  const sent = P(t, 24.86, 25.16);
  $('chip').style.opacity = P(t, 24.02, 24.1, linear) * (1 - P(t, 24.86, 24.92, linear));
  const q = 'What does this mean?'; $('typed').textContent = t < 24.86 ? q.slice(0, Math.floor(clamp((t - 24.08) / 0.62) * q.length)) : '';
  $('caret2').style.opacity = t > 24 && t < 24.86 ? 1 : 0.3;
  $('send').style.transform = `scale(${1 - 0.12 * (P(t, 24.76, 24.84) - P(t, 24.86, 25))})`;
  $('q').style.opacity = t >= 24.86 ? 1 : 0; $('q').style.transform = `translate(${(1 - sent) * -110}px,${(1 - sent) * 560}px)`;
  answer.letters.forEach((s, i) => { const a = 25.35 + i * 0.068, p = P(t, a, a + 0.2); s.style.opacity = p; s.style.transform = `translateY(${(1 - p) * 14}px)`; });
  const link = P(t, 26.55, 26.8, back); $('link').style.opacity = clamp(link); $('link').style.transform = `scale(${mix(0.7, 1, link) + 0.08 * ring(t, 26.86, 24, 8)})`; $('link').style.transformOrigin = '0 50%'; $('warn').style.opacity = P(t, 26.6, 26.8);

  // The pointer: drops in, opens the panel, later shows the place
  const arc = (p, a, b, lift) => [mix(a[0], b[0], p), mix(a[1], b[1], p) - lift * Math.sin(Math.PI * p)];
  const where = (u) => u < 22.3 ? [700, mix(-320, 262, P(u, 21.5, 21.85)) + 26 * ring(u, 21.85, 24, 8)] : u < 24 ? arc(P(u, 22.35, 22.95, both), [700, 262], [958, 24], 60) : arc(P(u, 26.9, 27.5, both), [1128, 258], [684, 452], 170);
  const g = where(t), vis = (t >= 21.5 && t < 23.25) || (t >= 26.88);
  show($('guide'), vis);
  $('guide').style.transform = `translate(${g[0]}px,${g[1]}px) scale(${(1 - P(t, 23.05, 23.22)) + P(t, 26.88, 27, back) - 0.15 * ring(t, 23, 20, 9)})`;
  const tag = $('guide').lastElementChild; tag.textContent = t < 24 ? 'Deskpal' : 'Start the service'; tag.style.transform = `scale(${t < 24 ? P(t, 21.8, 22.05, back) : P(t, 27.5, 27.75, back)})`;
  let d = ''; if (vis && t > 21.5) for (let u = Math.max(t < 24 ? 21.5 : 26.9, t - 0.17); u <= t; u += 0.006) { const w = where(u); d += (d ? 'L' : 'M') + w[0] + ' ' + w[1]; }
  $('trail').firstElementChild.setAttribute('d', d); $('trail').style.opacity = 0.75;
  const r = P(t, 27.46, 27.76, back); show($('ring'), t >= 27.46 && t < 29.06);
  $('ring').style.transform = `scale(${mix(1.9, 1, r) + 0.035 * Math.sin((t - 27.7) * 8) * P(t, 27.8, 28)})`; $('ring').style.opacity = clamp(r * 1.5);

  const press = P(t, 28.92, 29, linear) - P(t, 29.02, 29.14, linear);
  const h = K(t, [[28.35, [1010, 800]], [28.85, [590, 440], both], [29.3, [592, 442], linear], [29.9, [860, 640], both]]);
  show($('handP'), t > 28.35 && t < 30.3); $('handP').style.transform = `translate(${h[0] - 9}px,${h[1] - 4}px) scale(${1.15 - 0.2 * press})`; $('handP').style.left = $('handP').style.top = 0;
  $('ok').style.transform = `scale(${1 - 0.06 * press})`;
  $('own').style.opacity = P(t, 23.1, 23.3, linear) * (1 - P(t, 23.62, 23.75, linear)) + P(t, 28.3, 28.5, linear) * (1 - P(t, 29.95, 30.1, linear));
  $('sess').style.opacity = 1 - P(t, 30.72, 30.86, linear);
  burst(t, 23.0, ...at(958, 24), LIT, 12, 150, 3); ripple(t, 29, ...at(590, 440), ORANGE, 300);
  burst(t, 29.04, ...at(550, 375), ORANGE, 16, 760, 9);
}

// ---- 30.5 to 33 s: many machines ----
const nodes = (() => { const r = random(21), list = [[0, 0, 0, 0]]; while (list.length < 64) { const p = [(r() - 0.5) * 9000, (r() - 0.5) * 5200, (r() - 0.5) * 5200, Math.floor(r() * 4)]; if (list.every((q) => Math.hypot(p[0] - q[0], p[1] - q[1], p[2] - q[2]) > 780)) list.push(p); } return list; })();
const links = nodes.flatMap((a, i) => nodes.map((b, j) => [j, Math.hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2])]).filter(([j]) => j > i).sort((x, y) => x[1] - y[1]).slice(0, 2).map(([j]) => [i, j]));
function network(t) {
  if (!show($('net'), t >= 30.05 && t < 33.1)) return;
  const g = net, turn = (t - 30.5) * 0.3, away = K(t, [[30.05, 1100], [31.3, 5200, both], [32.5, 6100, linear], [33, 6100]]), fall = P(t, 32.5, 33, into);
  g.clearRect(0, 0, 1920, 1080);
  const see = nodes.map(([x, y, z, kind], i) => {
    const X = x * Math.cos(turn) + z * Math.sin(turn), Z = -x * Math.sin(turn) + z * Math.cos(turn), depth = Z + away, s = depth > 350 ? 1500 / depth : 0;
    return { x: 960 + X * s * (1 - fall), y: 540 + y * s * (1 - fall), s: s * (1 - fall), depth, kind, born: 30.55 + Math.hypot(x, y, z) / 7500, i };
  });
  g.lineCap = 'round';
  for (const [i, j] of links) {
    const a = see[i], b = see[j], k = P(t, Math.max(a.born, b.born), Math.max(a.born, b.born) + 0.35, both);
    if (!a.s || !b.s || !k) continue;
    const cx = (a.x + b.x) / 2, cy = (a.y + b.y) / 2 + 240 * Math.min(a.s, b.s), fog = clamp(1.25 - (a.depth + b.depth) / 2 / 9500, 0.12);
    g.strokeStyle = LIT; g.globalAlpha = fog * 0.85; g.lineWidth = Math.max(1.5, 26 * (a.s + b.s) / 2);
    const N = 22; g.beginPath(); for (let n = 0; n <= N * k; n++) { const u = n / N, v = 1 - u; g.lineTo(v * v * a.x + 2 * v * u * cx + u * u * b.x, v * v * a.y + 2 * v * u * cy + u * u * b.y); } g.stroke();
    const u = (t * 1.3 + i * 0.37) % 1, v = 1 - u; if (k === 1) { g.globalAlpha = fog; g.fillStyle = CREAM; g.beginPath(); g.arc(v * v * a.x + 2 * v * u * cx + u * u * b.x, v * v * a.y + 2 * v * u * cy + u * u * b.y, 34 * (a.s + b.s) / 2, 0, 7); g.fill(); }
  }
  for (const n of [...see].sort((a, b) => b.depth - a.depth)) {
    const pop = n.i ? P(t, n.born - 0.1, n.born + 0.3, back) : P(t, 30.7, 30.85, linear), s = n.s * pop;
    if (s <= 0.005) continue;
    const w = 560 * s, h = 350 * s, x = n.x - w / 2, y = n.y - h / 2, r = 26 * s;
    g.globalAlpha = clamp(1.3 - n.depth / 9500, 0.14);
    g.fillStyle = ORANGE; g.beginPath(); g.roundRect(x + 20 * s, y + 20 * s, w, h, r); g.fill();
    g.fillStyle = [CREAM, '#D9CDB8', '#BDB6C4', CREAM][n.kind]; g.beginPath(); g.roundRect(x, y, w, h, r); g.fill();
    g.fillStyle = INK; g.fillRect(x + 36 * s, y + 46 * s, w * 0.34, 26 * s);
    g.globalAlpha *= 0.3; for (let k = 0; k < 3; k++) g.fillRect(x + 36 * s, y + (120 + k * 62) * s, w * (0.82 - 0.17 * ((k + n.kind) % 3)), 24 * s);
  }
  // A shade behind the word
  g.globalAlpha = P(t, 30.85, 31.05, linear) * (1 - P(t, 32.5, 32.7, linear)) * 0.8;
  const v = g.createRadialGradient(960, 540, 60, 960, 540, 900); v.addColorStop(0, '#1B1714'); v.addColorStop(0.45, '#1B1714D0'); v.addColorStop(1, '#1B171400');
  g.fillStyle = v; g.save(); g.translate(0, 270); g.scale(1, 0.5); g.fillRect(0, -540, 1920, 2160); g.restore(); g.globalAlpha = 1;
}

// ---- 33 to 38 s: the name ----
function ending(t) {
  say($('n0'), t, 31, 31.42, 0.012); say($('n1'), t, 31.5, 31.92, 0.01); say($('n2'), t, 32, 32.42, 0.012);
  if (!show($('end'), t >= 33)) return;
  hole($('paperE'), 960, 540, 1150 * P(t, 33, 33.4, (x) => x ** 1.5));
  logoLines.forEach((p, i) => draw(p, P(t, 33.12 + i * 0.16, 33.72 + i * 0.16, both)));
  $('logo').querySelector('.mask').style.opacity = t > 33.28 ? 1 : 0;
  const bump = 0.07 * ring(t, 34, 20, 6);
  $('logo').style.transform = `scale(${1.12 + bump})`;
  say($('name'), t, 33.5, 99, 0.035);
  const run = P(t, 34, 34.7, both), e = $('ewire').firstElementChild; e.setAttribute('d', plucked(635, t, [34.7], -50 + 2020 * run)); show(e, run > 0);
  for (const [el, a] of [[$('os'), 34.7], [$('url'), 35]]) { const p = P(t, a, a + 0.5); el.style.opacity = p; el.style.transform = `translateY(${(1 - p) * 40}px)`; }
}

function render(t) {
  fx.clearRect(0, 0, 1920, 1080);
  speedLines(t); machines(t); connected(t); features(t); deskpal(t); network(t); ending(t);
  const hitX = 960 + (B - cam(8)[0]) * cam(8)[2];
  burst(t, 8, hitX, 625, LIT, 34, 1100, 5); ripple(t, 8, hitX, 625, LIT, 1000, 60);
  burst(t, 13, 960, 540, CREAM, 20, 700, 2);
  burst(t, 33, 960, 540, ORANGE, 30, 900, 8);
}
window.ready = document.fonts.ready.then(() => Promise.all([...document.fonts].map((f) => f.load()))).then(measure);

// Opened by hand: play it, with the sound if it was made
if (!navigator.webdriver && !location.hash) {
  const fit = () => { $('stage').style.transform = `scale(${Math.min(innerWidth / 1920, innerHeight / 1080)})`; };
  addEventListener('resize', fit); fit();
  const sound = new Audio('out/sound.wav'); let start = performance.now();
  const loop = () => { const t = sound.paused ? (performance.now() - start) / 1000 : sound.currentTime; render(Math.min(t, LENGTH)); requestAnimationFrame(loop); };
  addEventListener('click', () => { start = performance.now(); sound.currentTime = 0; sound.play().catch(() => {}); });
  window.ready.then(loop);
}
