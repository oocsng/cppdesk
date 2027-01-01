// Makes the music and the sounds of the film: out/sound.wav. Every sound is worked out here; there are no recordings.
// 120 beats a minute, and the same times as film.js.
import { execFileSync } from 'node:child_process';
import { mkdirSync, rmSync, writeFileSync } from 'node:fs';
import { fileURLToPath } from 'node:url';

const RATE = 48000, LENGTH = 38, N = RATE * LENGTH, TAU = Math.PI * 2;
const out = fileURLToPath(new URL('out/', import.meta.url)); mkdirSync(out, { recursive: true });
const bus = () => [new Float32Array(N), new Float32Array(N)];
const music = bus(), hits = bus(), room = bus();   // room: what goes into the echo
let seed = 5; const noise = () => { seed = (seed * 1664525 + 1013904223) >>> 0; return seed / 2147483648 - 1; };
const midi = (n) => 440 * 2 ** ((n - 69) / 12);

/** f(time since start, sample number) gives one sample */
function put(to, at, length, gain, pan, echo, f) {
  const a = Math.round(at * RATE), n = Math.min(N - a, Math.round(length * RATE)), l = gain * Math.cos((pan + 1) * Math.PI / 4) * 1.414, r = gain * Math.sin((pan + 1) * Math.PI / 4) * 1.414;
  for (let i = 0; i < n; i++) { if (a + i < 0) continue; const fade = Math.min(1, (n - i) / 200), v = f(i / RATE, i) * fade; to[0][a + i] += v * l; to[1][a + i] += v * r; room[0][a + i] += v * l * echo; room[1][a + i] += v * r * echo; }
}
/** A filter that can move: returns low, band and high */
function filter() { let low = 0, band = 0; return (x, f, q = 0.7) => { const g = 2 * Math.sin(Math.PI * Math.min(f, 11000) / RATE / 2); let high; for (let k = 0; k < 2; k++) { high = x - low - q * band; band += g * high; low += g * band; } return [low, band, high]; }; }

// ---- Instruments ----
const kick = (t, g = 0.9) => { let p = 0; put(hits, t, 0.34, g, 0, 0.02, (s) => { p += TAU * (47 + 130 * Math.exp(-s * 38)) / RATE; return Math.tanh(1.7 * Math.sin(p)) * Math.exp(-s * 9); }); };
const clap = (t, g = 0.3) => { const f = filter(); put(hits, t, 0.3, g, 0.05, 0.35, (s) => f(noise(), 1900, 0.6)[1] * (Math.exp(-s * 22) + 0.7 * Math.exp(-Math.abs(s - 0.012) * 300))); };
const hat = (t, g = 0.07, long = 60) => { const f = filter(); put(hits, t, 0.16, g, 0.25, 0.05, (s) => f(noise(), 9000, 0.9)[2] * Math.exp(-s * long)); };
const bass = (t, n, len = 0.22, g = 0.3) => { const f = filter(), w = midi(n); put(music, t, len + 0.06, g, 0, 0, (s) => { const p = s * w % 1; return f((p * 2 - 1) * 0.6 + Math.sin(TAU * w * s), 190 + 900 * Math.exp(-s * 16), 0.8)[0] * Math.min(1, s * 300) * (s > len ? Math.exp(-(s - len) * 90) : 1); }); };
const pluck = (t, n, g = 0.1, pan = 0, soft = 9) => { const w = midi(n); put(music, t, 0.7, g, pan, 0.45, (s) => (Math.sin(TAU * w * s + 1.5 * Math.exp(-s * 26) * Math.sin(TAU * w * 3 * s)) + 0.25 * Math.sin(TAU * w * 2 * s)) * Math.exp(-s * soft) * Math.min(1, s * 900)); };
const pad = (t, len, notes, g = 0.05, bright = 900, rise = 0.4) => { for (const n of notes) for (const d of [-0.07, 0.06]) { const w = midi(n + d), f = filter(); put(music, t, len + 0.5, g, d * 8, 0.3, (s) => f((s * w % 1) * 2 - 1, bright * (0.5 + 0.5 * Math.min(1, s / len)), 1)[0] * Math.min(1, s / rise) * (s > len ? 1 - (s - len) / 0.5 : 1)); } };
const whoosh = (t, len, g = 0.3, from = 300, to = 4200, p0 = -0.7, p1 = 0.7) => { for (const side of [0, 1]) { const f = filter(); put(hits, t, len, g, side ? 0.9 : -0.9, 0.25, (s) => { const k = s / len, pan = p0 + (p1 - p0) * k; return f(noise(), from * (to / from) ** Math.sin(k * Math.PI), 0.5)[1] * Math.sin(k * Math.PI) ** 2 * (side ? 1 + pan : 1 - pan) * 0.6; }); } };
const riser = (t, len, g = 0.22) => { const f = filter(); let p = 0; put(hits, t, len, g, 0, 0.3, (s) => { const k = s / len; p += TAU * 110 * 2 ** (k * 3) / RATE; return (f(noise(), 300 + 7000 * k * k, 0.6)[1] + 0.25 * Math.sin(p)) * k * k; }); };
const boom = (t, g = 0.9) => { let p = 0; const f = filter(); put(hits, t, 1.7, g, 0, 0.35, (s) => { p += TAU * (34 + 80 * Math.exp(-s * 9)) / RATE; return Math.sin(p) * Math.exp(-s * 2.8) + 0.5 * f(noise(), 2600 * Math.exp(-s * 5) + 80, 0.8)[0] * Math.exp(-s * 5); }); };
const tick = (t, g = 0.16, tone = 2300, pan = 0) => put(hits, t, 0.05, g, pan, 0.12, (s) => (noise() * 0.5 + Math.sin(TAU * tone * s)) * Math.exp(-s * 190));
const click = (t, g = 0.5) => { tick(t, g, 1500); tick(t + 0.07, g * 0.6, 2500); };
const pop = (t, n = 72, g = 0.24, pan = 0) => { let p = 0; put(hits, t, 0.16, g, pan, 0.25, (s) => { p += TAU * midi(n) * (1 + 0.9 * Math.exp(-s * 55)) / RATE; return Math.sin(p) * Math.exp(-s * 26); }); };
const thud = (t, g = 0.5) => { let p = 0; put(hits, t, 0.2, g, 0, 0.15, (s) => { p += TAU * (70 + 160 * Math.exp(-s * 45)) / RATE; return (Math.sin(p) + 0.3 * noise() * Math.exp(-s * 80)) * Math.exp(-s * 18); }); };
const buzz = (t) => put(hits, t, 0.15, 0.13, 0, 0.1, (s) => Math.sign(Math.sin(TAU * 155 * s)) * Math.min(1, s * 200) * (s < 0.12 ? 1 : 0));
const bell = (t, n, g = 0.13, pan = 0) => { const w = midi(n); put(music, t, 2, g, pan, 0.6, (s) => (Math.sin(TAU * w * s) + 0.4 * Math.sin(TAU * w * 2.76 * s) * Math.exp(-s * 6)) * Math.exp(-s * 3.2)); };

// ---- Music ----
// F, C, G, A minor, one bar each
const chords = [[53, 57, 60, 64, 67], [48, 55, 60, 64, 71], [55, 59, 62, 66, 69], [57, 60, 64, 67, 71]], roots = [41, 36, 43, 45];
const bar = (t) => Math.floor(t / 2) % 4;
pad(0, 4, chords[3].map((n) => n - 12), 0.03, 420, 1.5); pad(4, 2, chords[0], 0.03, 700); pad(6, 2, chords[2], 0.035, 1500);
for (const t of [0, 0.25, 1, 1.25, 2.5, 2.75, 3.25, 3.5]) kick(t, t % 0.5 ? 0.35 : 0.6);          // a heartbeat
for (let t = 4; t < 7.5; t += 0.25) { bass(t, t < 6 ? 41 : 43, 0.12, 0.14 + 0.03 * (t - 4)); hat(t, 0.03 + 0.012 * (t - 4)); if (t >= 6) hat(t + 0.125, 0.06); }
for (let t = 4.5; t < 7.5; t += 0.5) kick(t, 0.6);
for (let i = 0; i < 8; i++) clap(7 + i / 16, 0.06 + i * 0.016);
function groove(from, to, full = 1) {
  for (let t = from; t < to - 0.01; t += 0.5) { const b = Math.round(t * 2) % 4; kick(t); if (b % 2) clap(t); hat(t + 0.25, 0.1, 30); hat(t + 0.125, 0.045); hat(t + 0.375, 0.045); }
  for (let t = from; t < to - 0.01; t += 0.25) { const r = roots[bar(t)]; if (t % 0.5) bass(t, r + (t % 1 === 0.75 ? 12 : 0)); else bass(t + 0.125, r, 0.1, 0.2); }
  const pattern = [0, 2, 4, 3, 1, 3, 4, 2];
  for (let t = from, i = 0; t < to - 0.01; t += 0.125, i++) if ([0, 3, 6, 8, 11, 14].includes(i % 16) || full > 1) pluck(t, chords[bar(t)][pattern[i % 8]] + 12 + (i % 16 > 7 ? 12 : 0), 0.085, Math.sin(i) * 0.6);
  for (let t = Math.floor(from / 2) * 2; t < to; t += 2) for (const o of [0, 0.75, 1.5]) if (t + o >= from && t + o < to) pad(t + o, 0.22, chords[bar(t)].slice(1), 0.045, 2600, 0.01);
}
groove(8, 13); groove(13.5, 19.5);
// Deskpal: quiet, then it comes back step by step
pad(20, 2, [33, 45, 52], 0.04, 300, 0.1); pad(22.4, 1.6, chords[2], 0.03, 1400); pad(24, 2, chords[0], 0.03, 1300); pad(26, 2, chords[1], 0.032, 1500); pad(28, 1, chords[2], 0.035, 2200);
for (let t = 22.5, i = 0; t < 28.95; t += 0.25, i++) pluck(t, chords[bar(t)][[0, 2, 4, 2, 3, 1, 4, 3][i % 8]] + 12, 0.075, i % 2 ? 0.5 : -0.5, 7);
for (let t = 24; t < 28.9; t += 0.5) { kick(t, 0.5); hat(t + 0.25, 0.06); bass(t + 0.25, roots[bar(t)], 0.14, 0.2); }
groove(29, 32.5, 2);
pad(33, 3.4, [41, 53, 60, 64, 67, 72], 0.05, 2600, 0.02); bass(33, 29, 2.4, 0.3);
[72, 76, 79, 84].forEach((n, i) => bell(33.5 + i * 0.125, n, 0.11, i * 0.3 - 0.4)); [79, 84, 88].forEach((n, i) => bell(34.75 + i * 0.25, n, 0.08, 0.4 - i * 0.4)); bell(36, 84, 0.06);

// ---- What is seen is heard ----
pop(0.02, 60, 0.3); pop(0.5, 72); whoosh(1.7, 0.65, 0.5); thud(2.25, 0.45); whoosh(3.7, 0.65, 0.5, 300, 4200, 0.7, -0.7);
whoosh(4.25, 0.9, 0.35, 400, 2600); whoosh(5.35, 0.8, 0.35, 400, 3000); whoosh(6.35, 0.8, 0.35, 400, 3600); riser(5.5, 2.45, 0.35);
for (const [t, c] of [[4.55, 10], [5.6, 11], [6.6, 13]]) for (let i = 0; i < c; i++) pluck(t + i * 0.05, 72 + [0, 2, 4, 7, 9, 12, 14][i % 7], 0.05, i / c - 0.5, 16);   // the wire plucks the letters
boom(8); click(8, 0.8); put(hits, 8.02, 0.9, 0.16, 0, 0.3, (s) => Math.sin(TAU * 98 * s + 3 * Math.sin(TAU * 24 * s)) * Math.exp(-s * 5));
whoosh(8.25, 0.7, 0.3, 200, 1800); whoosh(9.9, 0.8, 0.45, 200, 3200);
'555 000 401'.split('').forEach((c, i) => c !== ' ' && tick(10.95 + i * 0.1, 0.34, 1900 + 130 * (i % 4), i / 20 - 0.3));
whoosh(12.2, 0.6, 0.22, 300, 1800); click(13, 0.9); boom(13, 0.7); pop(13.14, 67, 0.25); whoosh(13.65, 0.5, 0.5, 300, 5000);
for (let i = 1; i < 6; i++) whoosh(13.84 + i, 0.3, 0.26, 600, 4200, i % 2 ? -0.8 : 0.8, i % 2 ? 0.8 : -0.8);
for (let i = 0; i < 6; i++) pop(15.34 + i * 0.1, 62 + i * 2, 0.22); for (let i = 0; i < 24; i++) tick(16.1 + i * 0.027, 0.13, 2000 + 300 * (i % 3));
for (let i = 0; i < 6; i++) put(hits, 17.1 + i * 0.13, 0.12, 0.12, i % 2 ? 0.4 : -0.4, 0.2, (s) => Math.sin(TAU * (190 + 40 * (i % 3)) * s + 2 * Math.sin(TAU * 420 * s)) * Math.sin(Math.PI * s / 0.12));
whoosh(18.14, 0.4, 0.2, 1800, 5200, -0.3, 0.3); whoosh(18.56, 0.28, 0.2, 1800, 5200); thud(19.4, 0.7); whoosh(19.55, 0.45, 0.35, 1800, 200); boom(20, 0.75);
buzz(20.5); buzz(20.75); thud(20.03, 0.5); whoosh(21.45, 0.4, 0.28, 800, 4200, 0, 0.2); pop(21.85, 76, 0.34); pop(21.95, 83, 0.2);
whoosh(22.35, 0.65, 0.3, 300, 3000); click(23, 0.5); whoosh(23.02, 0.45, 0.24, 500, 2400, 0, 0.8); tick(23.5, 0.6, 900); tick(23.56, 0.4, 1700); whoosh(23.55, 0.5, 0.32, 500, 3800, -0.5, 0.6);
for (let i = 0; i < 20; i++) tick(24.08 + i * 0.031, 0.17, 2100 + 170 * (i % 4), 0.25); pop(24.86, 79, 0.28, 0.3); whoosh(24.9, 0.45, 0.2, 400, 2400);
for (let i = 0; i < 17; i++) pluck(25.35 + i * 0.068, 84 + [0, 4, 7, 4][i % 4], 0.02, 0.3, 22);
pop(26.6, 76, 0.25, 0.3); whoosh(26.88, 0.6, 0.36, 500, 4400, 0.7, -0.2); pop(27.5, 84, 0.34); bell(27.5, 91, 0.06); whoosh(28.02, 0.5, 0.25, 300, 1700);
riser(27.9, 1.08, 0.2); click(29, 1); boom(29, 0.8); [79, 84, 91].forEach((n, i) => bell(29.1 + i * 0.08, n, 0.1, i * 0.4 - 0.4)); for (let i = 0; i < 6; i++) pop(29.22 + i * 0.09, 66 + i * 2, 0.13, i % 2 ? 0.6 : -0.6);
whoosh(30.1, 1, 0.45, 200, 2600, 0, 0); for (let i = 0; i < 22; i++) pop(30.65 + i * 0.07, 72 + [0, 4, 7, 11, 14][i % 5], 0.07, Math.sin(i * 2) * 0.8);
riser(32, 0.98, 0.3); whoosh(32.45, 0.55, 0.45, 200, 5200, 0, 0); boom(33, 1); for (let i = 0; i < 4; i++) tick(33.12 + i * 0.16, 0.2, 1400); whoosh(34, 0.75, 0.3, 500, 3200); pop(34.7, 72, 0.25, 0.5);

// ---- Mix: the music steps back for every kick, then the echo, then a soft ceiling ----
const beats = []; for (let t = 8; t < 32.5; t += 0.5) if ((t < 13 || t >= 13.5) && (t < 19.5 || t >= 24)) beats.push(t);
for (const b of beats) for (let i = 0, a = Math.round(b * RATE); i < RATE * 0.3 && a + i < N; i++) { const g = 1 - 0.55 * Math.exp(-i / RATE * 11); music[0][a + i] *= g; music[1][a + i] *= g; }
for (const c of [0, 1]) {
  const wet = new Float32Array(N), x = room[c];
  for (const [ms, back] of [[29.7, 0.8], [37.1, 0.78], [41.1, 0.76], [43.7, 0.74]]) { const d = Math.round((ms + c * 0.9) * RATE / 1000), line = new Float32Array(N); let damp = 0; for (let i = 0; i < N; i++) { const e = i >= d ? line[i - d] : 0; damp += 0.35 * (e - damp); line[i] = x[i] + damp * back; wet[i] += e * 0.25; } }
  for (const ms of [5, 1.7]) { const d = Math.round(ms * RATE / 1000), b = new Float32Array(N); for (let i = 0; i < N; i++) { const e = i >= d ? b[i - d] : 0; b[i] = wet[i] + 0.7 * e; wet[i] = e - 0.7 * b[i]; } }
  for (let i = 0; i < N; i++) { const end = Math.min(1, (N - i) / (RATE * 1.2)); music[c][i] = Math.tanh((music[c][i] * 1.15 + hits[c][i] * 0.8 + wet[i] * 0.5) * 0.95) * end; }
}
const raw = Buffer.alloc(N * 8); for (let i = 0; i < N; i++) { raw.writeFloatLE(music[0][i], i * 8); raw.writeFloatLE(music[1][i], i * 8 + 4); }
writeFileSync(out + 'sound.raw', raw);
execFileSync('ffmpeg', ['-y', '-loglevel', 'error', '-f', 'f32le', '-ar', String(RATE), '-ac', '2', '-i', out + 'sound.raw', '-af', 'highpass=f=28,loudnorm=I=-14:TP=-1.2:LRA=9', '-ar', String(RATE), '-c:a', 'pcm_s16le', out + 'sound.wav'], { stdio: 'inherit' });
rmSync(out + 'sound.raw');
