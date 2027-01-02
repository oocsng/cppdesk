"""Makes the music and the sounds of the film: <tools>/sound.wav.
The instruments are recordings (VSCO 2 CE and VCSL, both public domain, CC0) played by the notes below; the rest is worked out here.
120 beats a minute, the same seconds as film.py. What lands, opens or locks in the picture comes from shots/cue-*.json."""
import glob, json, math, os, re, sys, wave
import numpy as np

TOOLS = sys.argv[1]; RATE = 48000; LENGTH = 59; N = RATE * (LENGTH + 5); rnd = np.random.default_rng(5); pi = math.pi
S = TOOLS + '/samples/'; ST, VC = S + 'vsco/Strings/', S + 'vcsl/Idiophones/Struck Idiophones/'
BUS = {k: np.zeros((N, 2), np.float32) for k in ('strings', 'brass', 'keys', 'drums', 'low', 'fx')}
WET = {'strings': .34, 'brass': .36, 'keys': .42, 'drums': .16, 'low': .04, 'fx': .30}
NOTE = dict(zip(['C', 'C#', 'D', 'D#', 'E', 'F', 'F#', 'G', 'G#', 'A', 'A#', 'B'], range(12)))

def read(path):
    with wave.open(path) as w: n, c, b, r = w.getnframes(), w.getnchannels(), w.getsampwidth(), w.getframerate(); d = w.readframes(n)
    if b == 3: a = np.frombuffer(d, np.uint8).reshape(-1, 3).astype(np.int32); a = ((a[:, 0] << 8 | a[:, 1] << 16 | a[:, 2] << 24) >> 8) / 2 ** 23
    else: a = np.frombuffer(d, {2: np.int16, 4: np.int32}[b]) / 2 ** (8 * b - 1)
    a = a.reshape(-1, c).astype(np.float32); return (a if c == 2 else np.repeat(a[:, :1], 2, 1)), r

def level(x, ms=20, rate=RATE):
    """How loud, in short steps."""
    k = int(rate * ms / 1000); m = (x ** 2).mean(1); n = len(m) // k; return np.sqrt(m[:n * k].reshape(n, k).mean(1) + 1e-12), k

def resample(x, step):
    """Reads x with another speed (smooth four-point curve)."""
    p = np.arange(1, len(x) - 3, step); i = p.astype(int); f = (p - i)[:, None].astype(np.float32); a, b, c, d = x[i - 1], x[i], x[i + 1], x[i + 2]
    return b + .5 * f * (c - a + f * (2 * a - 5 * b + 4 * c - d + f * (3 * (b - c) + d - a)))

def pitch(x, rate, near):
    """The real pitch in half tones, close to the one on the label; None when it is not clear (autocorrelation)."""
    m = x.mean(1); a = int(.12 * rate); m = m[a:a + int(.5 * rate)]
    if len(m) < rate * .1: return None
    m = m - m.mean(); n = len(m); f = np.fft.rfft(m, 2 * n); c = np.fft.irfft(f * np.conj(f))[:n]; c = c / (c[0] + 1e-12) * (n / np.maximum(1, n - np.arange(n)))
    f0 = 440 * 2 ** ((near - 69) / 12); lag = np.arange(int(rate / f0 / 2 ** (.8 / 12)), int(rate / f0 * 2 ** (.8 / 12)) + 2); lag = lag[(lag > 1) & (lag < n - 1)]
    if len(lag) < 3: return None
    i = lag[np.argmax(c[lag])]; y0, y1, y2 = c[i - 1], c[i], c[i + 1]; i = i + (.5 * (y0 - y2) / (y0 - 2 * y1 + y2) if y1 > max(y0, y2) else 0)
    return (69 + 12 * math.log2(rate / i / 440)) if y1 > .55 else None

class Player:
    """One instrument. lift: how many half tones the label lies under the real note (middle C = 60)."""
    def __init__(s, folder, pick='', lift=12, lead=.0):
        s.by = {}; s.turn = {}; s.lead = lead; s.kept = {}; s.lift = lift
        for p in sorted(glob.glob(glob.escape(folder) + '/*.wav')):
            b = os.path.basename(p); m = re.search(r'_([A-G]#?)(-?\d)_', b)
            if not m or pick not in b: continue
            v = re.search(r'_vl?(\d)', b); s.by.setdefault(NOTE[m[1]] + 12 * (int(m[2]) + 1) + lift, {}).setdefault(int(v[1]) if v else 1, []).append(p)
    def sample(s, p, label):
        if p not in s.kept:
            x, r = read(p); e, k = level(x, 10, r); top = e.max(); a = max(0, int(np.argmax(e > top * .04)) * k - int(.004 * r)); x = x[a:]; t = pitch(x, r, label); s.kept[p] = (x / (top + 1e-9) * .25, r, t if t is not None else label)
        return s.kept[p]
    def __call__(s, bus, note, t, dur=1.0, vel=.7, pan=0., attack=.002, release=.12, gain=1.0):
        key = min(s.by, key=lambda k: (abs(k - note), k)); L = s.by[key]; v = sorted(L); layer = L[v[min(len(v) - 1, int(vel * len(v)))]]; i = s.turn.get((key, vel > .5), 0); s.turn[(key, vel > .5)] = i + 1; x, r, real = s.sample(layer[i % len(layer)], key)
        step = 2 ** ((note - real) / 12) * r / RATE; need = int((dur + release) * RATE * step) + 8; y = resample(x[:need], step); n = len(y); e = np.ones(n, np.float32); a = min(n, max(1, int(attack * RATE))); e[:a] = np.sin(np.linspace(0, pi / 2, a)) ** 2
        z = min(n, int(release * RATE)); q = min(int(dur * RATE), n - z); e[q:q + z] *= np.cos(np.linspace(0, pi / 2, z)) ** 2; e[q + z:] = 0; add(bus, y * e[:, None], t - s.lead, gain * vel ** 1.4, pan)

def add(bus, x, t, gain=1.0, pan=0.0):
    i = int(round(t * RATE)); x = x if x.ndim == 2 else np.repeat(x[:, None], 2, 1); a = max(0, -i); x = x[a:N - i]; l, r = math.cos((pan + 1) * pi / 4) * 1.414, math.sin((pan + 1) * pi / 4) * 1.414
    BUS[bus][max(0, i):max(0, i) + len(x)] += (x * np.array([l, r]) * gain).astype(np.float32)

KEPT = {}
def one(path, peak=.5):
    if path not in KEPT:
        x, r = read(path); e, k = level(x, 5, r); x = x[max(0, int(np.argmax(e > e.max() * .05)) * k - 64):]; KEPT[path] = (x / (np.abs(x).max() + 1e-9) * peak, r)
    return KEPT[path]
RING = {}
def in_key(path, speed):
    """Drums and metal ring too: a little faster or slower, so that what rings loudest is a D or an A, which fits every chord here."""
    if path not in RING:
        x, r = one(path); m = x[int(.03 * r):int(1.03 * r)].mean(1); F = np.abs(np.fft.rfft(m * np.hanning(len(m)), 1 << 18)); f = np.fft.rfftfreq(1 << 18, 1 / r); k = (f > 45) & (f < 4000); RING[path] = 69 + 12 * math.log2(f[k][np.argmax(F[k])] / 440)
    note = RING[path] + 12 * math.log2(speed); near = min((n for n in range(140) if n % 12 in (2, 9)), key=lambda n: abs(n - note)); return speed * 2 ** ((near - note) / 12)
def hit(bus, path, t, gain=1.0, speed=1.0, pan=0.0, dur=None, back=False):
    """A recording as it is, faster or slower, or backwards so that it ends at t."""
    if path.startswith((BD, BK, AN, TM)) and 'roll' not in path: speed = in_key(path, speed)
    x, r = one(path); y = resample(x, speed * r / RATE)
    if dur: n = min(len(y), int(dur * RATE)); y = y[:n] * (np.cos(np.linspace(0, pi / 2, n)) ** 1.0)[:, None]
    if back: y = y[::-1]; t -= len(y) / RATE
    add(bus, y, t, gain, pan)

# ---------- sounds worked out here ----------
def air(dur, centre, width, env, seed=1):
    """Noise whose colour moves. centre(t): Hz, width: octaves, env(t): how loud."""
    n = int(dur * RATE); g = np.random.default_rng(seed); W, H = 2048, 512; out = np.zeros((n + W, 2), np.float32); win = np.hanning(W); f = np.fft.rfftfreq(W, 1 / RATE) + 1
    for i in range(0, n, H):
        t = i / RATE; shape = np.exp(-.5 * (np.log2(f / centre(t)) / width) ** 2)
        for c in (0, 1): out[i:i + W, c] += win * np.fft.irfft(np.fft.rfft(g.standard_normal(W) * win) * shape)
    t = np.arange(len(out)) / RATE; out *= np.vectorize(env)(t[::64]).repeat(64)[:len(out), None] if len(t) % 64 == 0 else np.interp(t, t[::64], [env(q) for q in t[::64]])[:, None]; out = out[:n]; return out / (np.abs(out).max() + 1e-9) * .5
def sweep(x, pan0, pan1):
    k = np.linspace(pan0, pan1, len(x)); return x * np.stack([np.cos((k + 1) * pi / 4), np.sin((k + 1) * pi / 4)], 1) * 1.414
def tone(dur, f, env): n = int(dur * RATE); t = np.arange(n) / RATE; return np.sin(2 * pi * np.cumsum(np.broadcast_to(f(t), n)) / RATE) * env(t)
def boom(t, gain=1.0, f0=95, f1=36.7, dur=2.4):
    x = tone(dur, lambda u: f1 + (f0 - f1) * np.exp(-u * 16), lambda u: np.minimum(1, u / .003) * np.exp(-u * 2.6 / dur * 2)); add('low', np.tanh(x * 1.6) * .5, t, gain)
def kick(t, gain=1.0):
    add('drums', tone(.34, lambda u: 55 + 115 * np.exp(-u * 42), lambda u: np.minimum(1, u / .0015) * np.exp(-u * 11)) * .6, t, gain); hit('drums', BD + 'bassdrum_hit_mf1.wav', t, .30 * gain, 1.1, dur=.5)
def click(t, gain=1.0, pan=0.0, size=1.0):
    """A key of a laptop: the cap, the plate under it, and the way back up."""
    for dt, k in ((0, 1.0), (.072, .38)):
        n = int(.07 * RATE); u = np.arange(n) / RATE; low = 293.7 if size < 1.2 else 146.8; x = sum(a * np.sin(2 * pi * f * u + p) * np.exp(-u / d) for f, a, d, p in ((low, .9, .012, 0), (low * 1.5, .5, .009, 1), (1650 / size, .35, .006, 2), (2900 / size, .30, .004, .5), (4700 / size, .18, .003, 1.5))); x += rnd.standard_normal(n) * np.exp(-u / .0022) * .22
        add('fx', x * .35, t + dt, gain * k, pan)
def drop(t, gain=1.0, pan=0.0):
    """A drop of water: the pitch goes up as the bubble closes."""
    add('fx', tone(.16, lambda u: 520 + 1500 * (u / .16) ** 1.4, lambda u: np.minimum(1, u / .002) * np.exp(-u * 26)) * .4, t, gain, pan)
def spark(t0, t1, gain, pan0, pan1, pitch0=1.0, pitch1=1.0):
    """The grain of light while it moves: a thin glassy hum with a fizz in it."""
    d = t1 - t0; n = int((d + .25) * RATE); u = np.arange(n) / RATE; k = np.clip(u / d, 0, 1); bend = pitch0 + (pitch1 - pitch0) * k; e = np.minimum(1, u / .06) * np.where(u < d, 1, np.exp(-(u - d) * 22)); x = np.zeros(n)
    for f, a, w in ((1174.7, .5, 5.1), (1762, .32, 6.3), (2349.3, .28, 7.7), (3520, .16, 9.1), (4698.6, .10, 11.3)): x += a * np.sin(2 * pi * np.cumsum(f * bend * (1 + .0018 * np.sin(2 * pi * w * u))) / RATE) * (.65 + .35 * np.sin(2 * pi * (w * 1.7) * u + w))
    g = np.random.default_rng(int(t0 * 100)); z = g.standard_normal(n); z = np.diff(z, prepend=0); z *= (np.convolve((g.random(n) > .9985) * g.random(n), np.exp(-np.arange(900) / 160), 'same') * 1.4 + .05); add('fx', sweep(np.repeat(((x * .16 + z * .12) * e)[:, None], 2, 1), pan0, pan1), t0, gain)
def whoosh(t, before, after, lo, hi, gain, pan0=0, pan1=0, seed=1):
    """Rushes past at t."""
    d = before + after; add('fx', sweep(air(d, lambda u: lo * (hi / lo) ** (min(1, u / before) if u < before else max(0, 1 - (u - before) / after) ** .7), .55, lambda u: (min(1, u / before) ** 2.6) if u < before else max(0, 1 - (u - before) / after) ** 2, seed), pan0, pan1), t - before, gain)
def rise(t, dur, gain): add('fx', air(dur, lambda u: 300 * 22 ** (u / dur), .8, lambda u: (u / dur) ** 2.4 * (1 if u < dur - .02 else max(0, (dur - u) / .02)), 7), t - dur, gain)

# ---------- the players ----------
BD = S + 'vcsl/Membranophones/Struck Membranophones/Bass Drum 2/'; CY = VC + 'Suspended Cymbal 1/'; HH = VC + 'Hi-Hat Cymbal/'; CL = VC + 'Claps/'; AN = VC + 'Anvil/'; BK = VC + 'Brake Drum/'; TM = S + 'vcsl/Membranophones/Struck Membranophones/'
P = dict(vln=Player(ST + 'Violin Section/Spic'), vla=Player(ST + 'Viola Section/spic'), vc=Player(ST + 'Cello Section/spic'), cb=Player(ST + 'Solo Contrabass/Spic'), vlns=Player(ST + 'Violin Section/susVib', lead=.07), vlas=Player(ST + 'Viola Section/susvib', lead=.07), vcs=Player(ST + 'Cello Section/susvib', lead=.07), cbs=Player(ST + 'Solo Contrabass/SusVib', lead=.06),
    vlnt=Player(ST + 'Violin Section/Trem', lead=.05), vct=Player(ST + 'Cello Section/trem', lead=.05), horn=Player(S + 'vsco/Brass/F Horn/sus', lead=.05), horns=Player(S + 'vsco/Brass/F Horn/stac'), tbn=Player(S + 'vsco/Brass/Tenor Trombone/sus', lead=.04), tbns=Player(S + 'vsco/Brass/Tenor Trombone/stac'), tuba=Player(S + 'vsco/Brass/Tuba/sus', lead=.04), tubas=Player(S + 'vsco/Brass/Tuba/stac'),
    harp=Player(ST + 'Harp', lift=0), piano=Player(S + 'vcsl/Chordophones/Zithers/Grand Piano, Steinway B/Sus', lift=0), chime=Player(VC + 'Hand Chimes'), vibes=Player(VC + 'Vibraphone/Soft Mallets'), bowed=Player(VC + 'Vibraphone/Bowed'), glass=Player(S + 'vcsl/Idiophones/Friction Idiophones/Wine Glasses/Sustains/Slow'))

if sys.argv[2:] == ['check']:                                            # is every recording the note its label says?
    for n, p in P.items():
        row = []
        for k in sorted(p.by):
            f = next(iter(p.by[k].values()))[0]; x, r = read(f); e, q = level(x, 10, r); x = x[int(np.argmax(e > e.max() * .04)) * q:]; best = []
            for d in (-24, -12, 0, 12, 24):
                t = pitch(x, r, k + d)
                if t is not None: best.append((d, round((t - k - d) * 100)))
            row.append((k, best, round(len(x) / r, 1)))
        print(n, *row, sep='\n   ')
    sys.exit()

def chord(who, bus, notes, t, dur, vel, spread=.5, **k):
    for i, n in enumerate(notes): P[who](bus, n, t, dur, vel, (i / max(1, len(notes) - 1) - .5) * 2 * spread, **k)
DM, BB, FF, CC, GM, AA = 'Dm', 'Bb', 'F', 'C', 'Gm', 'A'
BASS = {DM: 38, BB: 34, FF: 41, CC: 36, GM: 43, AA: 45}; TRIAD = {DM: (62, 65, 69), BB: (62, 65, 70), FF: (60, 65, 69), CC: (60, 64, 67), GM: (62, 67, 70), AA: (61, 64, 69)}
CELL = (0, 7, 12, 7, 15, 12, 7, 12)

def pulse(t0, t1, harmony, loud, violas=True, violins=False, basses=True):
    """The motor: short bows in sixteenths, three, three and two."""
    for i in range(int(round((t1 - t0) / .125))):
        t = t0 + i * .125; h = harmony(t); b = BASS[h]; b = b + 12 if b < 36 else b; n = i % 16; accent = n % 8 in (0, 3, 6); third = 15 if h in (DM, GM) else 16; c = (0, 7, 12, 7, third, 12, 7, 12)[n % 8]; v = loud(t) * (1.0 if accent else .62) * (1 + .06 * rnd.standard_normal()); j = rnd.normal(0, .003)
        P['vc']('strings', b + c, t + j, .20, min(1, v), .30, release=.09)
        if violas and n % 2 == 0 or violas and accent: P['vla']('strings', TRIAD[h][(n // 2) % 3], t + j, .20, min(1, v * .85), -.10, release=.09)
        if violins: P['vln']('strings', TRIAD[h][(0, 1, 2, 1, 0, 2, 1, 2)[n % 8]] + 12, t + j, .18, min(1, v * .72), -.42, release=.08)
        if basses and accent: P['cb']('strings', max(28, b - 12), t + j, .26, min(1, v), .46, release=.10, gain=1.1)
def groove(t0, t1, k=1.0, claps=True, hats=True):
    for i in range(int(round((t1 - t0) / .125))):
        t = t0 + i * .125; n = i % 16; g = k * (1 + .08 * rnd.standard_normal())
        if n in (0, 6, 10): kick(t, g * (1.0 if n == 0 else .78))
        if claps and n in (4, 12): hit('drums', CL + f'Clap_rr{1 + i // 4 % 6}.wav', t, .34 * g, 1.0, .05); hit('drums', HH + 'HiHat_HitLoose_rr1_Mid.wav', t, .07 * g, 1.1, .2, .3)
        if hats and n % 2 == 0: hit('drums', HH + f'HiHat_HitC_v{(3 if n % 4 else 2)}_rr{1 + i % 2}_Mid.wav', t, (.15 if n % 4 else .09) * g, 1.15, .28, .16)
        if n in (3, 7, 11, 14, 15): hit('drums', TM + f'Tom {2 if n != 14 else 1}/Mallet/Tom{"L" if n != 14 else "H"}_HitM_v{3 if n == 7 else 2}_rr{1 + i % 2}_Mid.wav', t, .26 * g, 1.0, -.25, .5)
def strike(t, k=1.0):
    """Everything at once."""
    boom(t, .95 * k); hit('drums', BD + 'bassdrum_hit_ff.wav', t, .75 * k); hit('drums', CY + 'susCymb1_hit_f1.wav', t, .20 * k, 1.0, .2); hit('drums', BK + 'BrakeDrum1_Hammer_v3_rr1_Mid.wav', t, .10 * k, .5, -.2, 1.2)

# ---------- 0 to 6: darkness, and a grain of light ----------
MOTIF = (74, 81, 88)                                                     # the three strokes of the mark: first machine, arrow, second machine
P['glass']('keys', 74, .0, 5.2, .5, -.2, attack=1.2, release=1.6, gain=.55); P['bowed']('keys', 69, 1.0, 3.6, .5, .3, attack=1.4, release=1.2, gain=.55); P['cbs']('strings', 38, .2, 4.0, .30, .1, attack=1.5, release=.8); P['cbs']('strings', 38, 3.4, 2.4, .42, .1, attack=.8, release=.3)
P['chime']('keys', 86, .12, 2.5, .55, -.5, release=1.0, gain=.8); drop(.10, .25, -.5); spark(.10, 2.55, .22, -.6, .45, .92, 1.0); whoosh(1.45, 1.3, 1.1, 260, 1500, .22, -.7, .6, 3)
for (a, b), n, x in zip(((2.85, 3.35), (3.35, 3.65), (3.65, 4.15)), MOTIF, (-.25, 0, .25)): spark(a, b - .03, .22, x - .15, x + .2, 1, 1.12); P['chime']('keys', n, a, 2.6, .8, x, release=1.2); P['harp']('keys', n - 12, a, 2.0, .55, x, release=.8); P['piano']('keys', n, a, 2.4, .45, x, release=1.0, gain=.7)
boom(4.15, .55); chord('vlns', 'strings', (74, 81), 3.3, 1.2, .35, attack=.8, release=.3); chord('vcs', 'strings', (50, 57), 3.6, .9, .40, attack=.5, release=.25)
for i, n in enumerate((50, 57, 62, 65, 69, 74, 77, 81, 86, 89)): t = 4.5 + i * .125; P['harp']('keys', n, t, 1.2, .40 + i * .03, -.7 + i * .15, release=.5); click(t + .03, .10 + .01 * i, -.7 + i * .15, .9)
for i in range(12): P['vc']('strings', 50 if i % 2 else 38, 4.5 + i * .125, .2, .25 + .04 * i, .3)
hit('fx', CY + 'susCymb1_cresc_1.5s.wav', 4.35, .30); rise(6.0, 1.5, .16)

# ---------- 6 to 11: two machines ----------
H1 = lambda t: DM if t < 8 else BB if t < 10 else CC
strike(6.0, .62); whoosh(6.55, .30, .75, 220, 900, .20, .4, .1, 4); pulse(6, 10.95, H1, lambda t: .48 + .30 * (t - 6) / 5, violas=True); chord('tuba', 'brass', (38,), 6, 1.9, .5, attack=.03); chord('tuba', 'brass', (34,), 8, 1.9, .55, attack=.03); chord('tuba', 'brass', (36,), 10, .95, .65, attack=.03)
for t, n, d in ((6.5, 57, 1.4), (8.0, 62, .95), (9.0, 65, .95), (10.0, 67, .92)): P['horn']('brass', n, t, d, .5 + (t - 6) * .05, -.25, attack=.05, release=.18); P['vcs']('strings', n, t, d, .5, .25, attack=.08, release=.2)
chord('vlns', 'strings', (74, 77, 81), 8, 1.95, .35, attack=.5); chord('vlns', 'strings', (72, 76, 79), 10, .93, .5, attack=.2, release=.06)
whoosh(8.1, .55, .6, 180, 800, .15, .3, -.2, 13)
for t in (7.5, 8.0, 8.75, 9.0, 9.5, 9.75): kick(t, .55)
for i in range(8): hit('drums', TM + f'Tom 2/Mallet/TomL_HitM_v{2 + i // 3}_rr{1 + i % 2}_Mid.wav', 10 + i * .125, .18 + .05 * i, 1, -.2, .5)
hit('fx', CY + 'susCymb1_cresc_1.5s.wav', 9.45, .28)

# ---------- 11 to 19: what people expect falls over ----------
strike(11.0, 1.0); H2 = lambda t: DM if t < 13.5 else BB if t < 15.5 else GM if t < 17.2 else AA
for a, b, n in ((11.1, 13.4, (38, 45)), (13.5, 15.4, (34, 41, 50)), (15.5, 17.1, (43, 50, 55)), (17.2, 18.95, (45, 52, 57, 61))): chord('vct', 'strings', [q if q >= 36 else q + 12 for q in n], a, b - a, .42 + (a - 11) * .05, attack=.25, release=.2)
pulse(11.5, 12.45, H2, lambda t: .40, violas=False); pulse(13.5, 14.45, H2, lambda t: .55, violas=False); pulse(15.5, 16.45, H2, lambda t: .68, violas=True); pulse(17.25, 18.9, H2, lambda t: .60 + .3 * (t - 17.25) / 1.65, violas=True, violins=True)
for t, k, notes in ((13.5, .8, (46, 53)), (15.5, .9, (43, 50, 55))): strike(t, k); chord('tbn', 'brass', notes, t, 1.1, .75, attack=.01, release=.25); chord('tuba', 'brass', (notes[0] - 12,), t, 1.1, .75, attack=.01, release=.25); hit('fx', AN + 'Anvil_Hit1_v3_rr1_Mid.wav', t, .16, .42, 0, 1.2)
chord('tbn', 'brass', (38 + 12, 57), 11.0, 1.2, .8, attack=.01, release=.3); chord('tuba', 'brass', (38,), 11.0, 1.3, .8, attack=.01, release=.3)
for t in (12.45, 14.45, 16.45): whoosh(t + .72, .55, .18, 160, 620, .26, -.2, .3, int(t))
for t, k in ((13.21, .8), (15.21, .9), (17.21, 1.0), (17.81, .7)): boom(t, .62 * k, 75, 36.7, 1.6); hit('drums', BD + 'bassdrum_hit_f.wav', t, .42 * k, .8)
for i, (t, x, k) in enumerate(json.load(open(TOOLS + '/shots/cue-wall.json'))['letters']):       # every knock of every letter
    f = (AN + 'Anvil_Hit2_v2_rr1_Mid.wav', BK + 'BrakeDrum2_Hammer3_v2_rr1_Mid.wav', AN + 'Anvil_Hit3_v2_rr1_Mid.wav', BK + 'BrakeDrum1_Hammer_v2_rr1_Mid.wav')[i % 4]; hit('fx', f, t, .30 * k ** 1.2, .38 + .22 * rnd.random() + .15 * (1 - k), x * .8, .5)
hit('fx', CY + 'susCymb1_cresc_2s.wav', 17.0, .42); rise(19.0, 1.9, .20); hit('drums', BD + 'bassdrum_roll_fast_mf.wav', 17.3, .30, 1, 0, 1.7)

# ---------- 19 to 22: nine digits ----------
for (t, n) in zip((19.25, 19.41, 19.57, 19.8, 19.95, 20.1, 20.4, 20.58, 20.76), (74, 76, 77, 81, 79, 77, 81, 84, 86)): click(t, .62, rnd.uniform(-.25, .25)); P['vibes']('keys', n, t, 1.0, .5, rnd.uniform(-.4, .4), release=.6, gain=.5); P['vln']('strings', n, t, .2, .30, -.3)
P['cbs']('strings', 38, 19.1, 2.3, .40, .1, attack=.4, release=.3); P['bowed']('keys', 69, 19.3, 2.2, .5, .3, attack=.8, release=.5, gain=.6)
for i in range(6): hit('drums', BD + f'bassdrum_hit_{"mp1" if i % 2 else "mp2"}.wav', 19.5 + i * .5, .26, 1.1, 0, .4)
for i in range(8): P['vc']('strings', 38 if i % 2 == 0 else 50, 21.0 + i * .125, .2, .28 + .06 * i, .3)
click(21.44, .9, .1, 1.25); drop(21.44, .28, .1); hit('fx', CY + 'susCymb1_cresc_1.5s.wav', 20.55, .34); rise(22.0, .9, .20)

# ---------- 22 to 37.5: connected ----------
H3 = lambda t: (DM, BB, FF, CC, DM, BB, FF, CC)[min(7, int((t - 22) // 2))]
strike(22.0, .95); spark(22.15, 23.5, .40, .3, -.2, .9, 1.35); whoosh(22.85, .65, .7, 240, 2600, .60, .7, -.5, 11); whoosh(23.45, .2, .6, 200, 900, .18, 0, 0, 12)
whoosh(27.55, .45, .5, 200, 1000, .20, 0, 0, 14); drop(23.72, .7); P['glass']('keys', 86, 23.70, 1.6, .9, 0, attack=.004, release=1.2, gain=.9); P['chime']('keys', 86, 23.72, 2.2, .8, .1, release=1.0); P['chime']('keys', 93, 23.78, 1.8, .5, -.2, release=1.0); boom(23.72, .45, 80, 36.7, 1.2)
def swell(t): return .66 if t < 26 else .58 if t < 30 else .78 + .12 * (t - 30) / 7.5
pulse(22, 37.5, H3, swell, True, True); groove(22, 26, .85); groove(26, 30, .62, claps=False); groove(30, 37.5, 1.0); strike(26.0, .7); strike(30.0, .85); strike(34.0, .8)
for i in range(8):
    t = 22 + 2 * i; h = H3(t); d = 1.95 if i < 7 else 1.42; b = BASS[h]; v = .55 + .03 * i; chord('tuba', 'brass', (b if b >= 34 else b + 12,), t, d, v, attack=.02, release=.12); chord('tbn', 'brass', [q - 12 for q in TRIAD[h]], t, d, v * .9, .35, attack=.04, release=.14, gain=.8); chord('vlas', 'strings', TRIAD[h], t, d, .5, .3, attack=.10, release=.2); chord('vcs', 'strings', (b + 12 if b < 40 else b,), t, d, .6, attack=.06, release=.2, spread=.0)
THEME = ((22.0, 74, 1.0), (23.0, 69, .5), (23.5, 72, .5), (24.0, 74, 1.5), (25.5, 77, .5), (26.0, 81, 2.0), (28.0, 79, 1.0), (29.0, 76, 1.0), (30.0, 77, 1.5), (31.5, 74, .5), (32.0, 74, 1.0), (33.0, 77, .5), (33.5, 81, .5), (34.0, 84, 2.0), (36.0, 79, 1.0), (37.0, 76, .46))
for t, n, d in THEME: v = .72 if t < 30 else .85; P['horn']('brass', n - 12, t, d, v, -.3, attack=.03, release=.14); P['vlns']('strings', n, t, d, v, -.35, attack=.05, release=.18); P['vlns']('strings', n - 12, t, d, v * .8, -.15, attack=.05, release=.18); P['piano']('keys', n, t, d + .5, .55, .1, release=.4, gain=.6)
for i, (t, x, k) in enumerate(json.load(open(TOOLS + '/shots/cue-files.json'))['sheets']):                 # the files fly in
    if 29.8 < t < 33.6: add('fx', air(.13, lambda u: 2600 + 1400 * (i % 5) / 5, .5, lambda u: min(1, u / .03) * math.exp(-u * 26), i), t, .10 + .05 * k, x * .8)
S5 = (62, 65, 67, 69, 72, 74, 77, 79, 81, 84, 86, 89, 91, 93)
for i, (t, x, k) in enumerate(sorted(json.load(open(TOOLS + '/shots/cue-tabs.json'))['lids'])): P['harp' if i % 2 else 'vibes']('keys', S5[min(13, int((t - 33.6) * 5) + i % 3)], t, .7, .26 + .20 * k, x * .85, release=.4, gain=.42); i % 3 or click(t + .02, .12 * k, x * .85, 1.5)
spark(33.62, 35.6, .16, -.1, .1, .9, 1.5); hit('fx', CY + 'susCymb1_cresc_2s.wav', 35.5, .40); rise(37.5, 1.5, .26)
for i in range(10): hit('drums', TM + f'Tom {1 + i % 2}/Mallet/Tom{"LH"[1 - i % 2]}_HitM_v{2 + i // 4}_rr{1 + i % 2}_Mid.wav', 36.25 + i * .125, .18 + .035 * i, 1, .3 - .06 * i, .5)

# ---------- 37.5 to 46.5: fix things, and the helper ----------
boom(37.5, .6); hit('drums', BD + 'bassdrum_hit_f.wav', 37.5, .5)
for t, n in ((37.5, 6), (37.95, 8), (38.4, 8)): [click(t + i * .042 + rnd.uniform(0, .01), .24, rnd.uniform(-.2, .2), .85) for i in range(n)]
P['cbs']('strings', 43, 37.5, 2.3, .40, .1, attack=.03, release=.25); pulse(37.5, 38.75, lambda t: GM, lambda t: .34, violas=False, basses=False)
for i in range(11): hit('fx', (AN + 'Anvil_Hit2_v2_rr1_Mid.wav', BK + 'BrakeDrum2_Hammer3_v2_rr1_Mid.wav', AN + 'Anvil_Hit3_v2_rr1_Mid.wav')[i % 3], 38.95 + .8 * (i / 10) ** .8, .10 + .012 * i, .5 + .05 * (i % 5), (.5 - i / 10) * .9, .42, back=True)      # the fall, backwards
hit('fx', CY + 'susCymb1_hit_mp1.wav', 39.75, .45, 1, 0, 1.3, back=True); rise(39.75, .95, .24); strike(39.75, .42); hit('fx', AN + 'Anvil_Hit1_v3_rr1_Mid.wav', 39.75, .18, .75, -.3, .7); click(39.75, .8, -.3, 1.4)
H4 = lambda t: BB if t < 42 else FF if t < 44 else CC if t < 46 else AA
for i in range(int((46.5 - 40) / .25)):
    t = 40 + i * .25; h = H4(t); n = (TRIAD[h][0], TRIAD[h][1], TRIAD[h][2], TRIAD[h][0] + 12, TRIAD[h][2], TRIAD[h][1], TRIAD[h][0] + 12, TRIAD[h][1] + 12)[i % 8]; P['vibes']('keys', n + 12 if n < 70 else n, t, .8, .42 + .10 * (i % 4 == 0), (-.4, .4)[i % 2], release=.5); P['harp']('keys', n + 12, t, .8, .40, (.3, -.3)[i % 2], release=.4)
    if i % 2 == 0: P['vc']('strings', max(36, BASS[h]), t, .22, .36 + .012 * i, .3)
    if i % 4 == 2: hit('drums', CL + f'SoloClap_vl{1 + i % 2}.wav', t, .10, 1, .2, .2)
    if i % 8 in (0, 3): kick(t, .40 + .01 * i)
for t, h, d in ((40, BB, 1.95), (42, FF, 1.95), (44, CC, 1.95), (46, AA, .5)): chord('vlas', 'strings', TRIAD[h], t, d, .34, .4, attack=.35, release=.3); P['cbs']('strings', BASS[h] if BASS[h] > 30 else BASS[h] + 12, t, d, .42, .2, attack=.05, release=.2)
whoosh(43.05, .55, .55, 420, 2400, .36, .6, -.5, 21); drop(42.45, .22, .4); drop(43.62, .55, -.3); P['chime']('keys', 84, 43.62, 2.0, .85, -.3, release=1.0); P['chime']('keys', 88, 43.74, 1.8, .6, -.2, release=1.0); P['glass']('keys', 84, 43.60, 1.2, .6, -.3, attack=.004, release=.8, gain=.5); click(45.2, .75, -.35, 1.3)
hit('fx', CY + 'susCymb1_cresc_1.5s.wav', 44.95, .30); rise(46.5, 1.0, .18)

# ---------- 46.5 to 50.5: the armour ----------
H5 = lambda t: GM if t < 48 else AA if t < 49 else DM
strike(46.5, .75); pulse(46.5, 50.45, H5, lambda t: .72 + .05 * (t - 46.5), True, True); groove(46.5, 49, .9, claps=False, hats=False); groove(49, 50.5, .95)
for i, (t, x, k) in enumerate(sorted(json.load(open(TOOLS + '/shots/cue-armour.json'))['links'])):
    if t < 46.5 or t > 50.4: continue
    pan = max(-.8, min(.8, x * (.4 if t < 48.3 else 1))); g = 1.0 if t < 48.4 else .5; hit('fx', (AN + 'Anvil_Hit3_v2_rr1_Mid.wav', BK + 'BrakeDrum2_Hammer1_v2_rr1_Mid.wav', AN + 'Anvil_Hit2_v1_rr1_Mid.wav')[i % 3], t, .20 * g, 1.25 + .12 * (i % 4), pan, .16); click(t, .34 * g, pan, 1.6)
for t, h, d in ((46.5, GM, 1.45), (48, AA, .95), (49, DM, 1.45)): chord('tbn', 'brass', [q - 12 for q in TRIAD[h]], t, d, .8, .35, attack=.015, release=.12); b = BASS[h]; chord('tuba', 'brass', (b - 12 if b > 42 else b,), t, d, .8, attack=.015, release=.12); chord('vlns', 'strings', [q + 12 for q in TRIAD[h]], t, d, .6, .4, attack=.06, release=.15)
for t, n, d in ((46.5, 62, 1.0), (47.5, 67, .5), (48, 69, 1.0), (49, 74, 1.45)): P['horn']('brass', n, t, d, .85, -.3, attack=.02, release=.15)
strike(49.0, .9); whoosh(48.55, .45, .5, 200, 1100, .30, 0, 0, 31)

# ---------- 50.5 to 59: shut, and the name ----------
strike(50.5, .5); P['vlns']('strings', 81, 50.5, 2.6, .34, -.3, attack=.05, release=.9); P['vlns']('strings', 74, 50.5, 2.4, .30, .1, attack=.05, release=.9); P['cbs']('strings', 38, 50.5, 2.2, .40, .1, attack=.03, release=.8)
for t, n in ((50.5, 74), (51.0, 69), (51.5, 72), (52.0, 74), (52.5, 69)): P['piano']('keys', n, t, 1.6, .42, .1, release=.9); P['piano']('keys', n - 12, t, 1.6, .30, -.1, release=.9)
spark(50.75, 51.68, .24, 0, 0, .7, 1.3); whoosh(51.66, .85, .25, 300, 2200, .30, 0, 0, 41); drop(51.72, .5); P['chime']('keys', 86, 51.72, 2.2, .75, 0, release=1.0); boom(51.72, .35, 70, 36.7, 1.2)
for x, t in ((-.55, 52.90), (.55, 52.93)): hit('fx', BD + 'bassdrum_hit_mp1.wav', t, .30, 1.7, x, .25); click(t, .5, x, 2.0)
spark(53.5, 53.93, .16, 0, -.1, .9, 1.0)
for (a, b), n, x in zip(((53.95, 54.45), (54.45, 54.75), (54.75, 55.25)), MOTIF, (-.25, 0, .25)): spark(a, b - .03, .22, x - .15, x + .2, 1, 1.12); P['chime']('keys', n, a, 2.8, .85, x, release=1.4); P['harp']('keys', n - 12, a, 2.4, .6, x, release=1.0); P['piano']('keys', n, a, 2.6, .5, x, release=1.2, gain=.8)
hit('fx', CY + 'susCymb1_cresc_1.5s.wav', 53.72, .24); END = 55.22                                       # minor all the way, and now major
strike(END, .8); chord('vcs', 'strings', (38, 50, 57), END, 2.3, .62, .3, attack=.03, release=1.5); chord('vlas', 'strings', (62, 66, 69), END, 2.3, .55, .3, attack=.05, release=1.5); chord('vlns', 'strings', (74, 78, 81, 88), END, 2.3, .55, .5, attack=.05, release=1.5); P['cbs']('strings', 38, END, 2.3, .7, .1, attack=.02, release=1.5)
chord('horn', 'brass', (57, 62, 66), END, 2.0, .50, .4, attack=.05, release=1.3); chord('tuba', 'brass', (38,), END, 2.0, .5, attack=.03, release=1.2)
for n, v in ((26, .7), (38, .7), (50, .5), (57, .45), (66, .5), (74, .55), (81, .5)): P['piano']('keys', n, END, 3.2, v, (n - 55) / 60, release=.9)
for t, n in ((56.3, 81), (56.8, 86), (57.3, 90)): P['chime']('keys', n, t, 1.9, .55, rnd.uniform(-.4, .4), release=.9); P['vibes']('keys', n - 12, t, 1.9, .35, 0, release=.9)

# ---------- the room, the balance and the level ----------
def room(seconds, dark, lead):
    """An echo: noise that dies away, the high part sooner."""
    n = int(seconds * 1.5 * RATE); g = np.random.default_rng(9); W, H = 1024, 256; out = np.zeros((n + W, 2)); f = np.fft.rfftfreq(W, 1 / RATE); win = np.hanning(W); rt = seconds * (1 / (1 + (f / dark) ** 1.2) * .85 + .15); rt[f < 120] *= .6
    for i in range(0, n, H):
        for c in (0, 1): out[i:i + W, c] += win * np.fft.irfft(np.fft.rfft(g.standard_normal(W) * win) * 10 ** (-3 * (i / RATE) / rt))
    out = np.concatenate([np.zeros((int(lead * RATE), 2)), out]); return out / np.sqrt((out ** 2).sum(0).mean())
def through(x, ir): n = 1 << int(math.ceil(math.log2(len(x) + len(ir)))); return np.stack([np.fft.irfft(np.fft.rfft(x[:, c], n) * np.fft.rfft(ir[:, c], n), n)[:len(x)] for c in (0, 1)], 1)
def shape(x, curve): f = np.fft.rfftfreq(len(x), 1 / RATE); g = curve(np.maximum(f, 1)); return np.stack([np.fft.irfft(np.fft.rfft(x[:, c]) * g, len(x)) for c in (0, 1)], 1)
def bell(f, at, db, w): return 10 ** (db / 20 * np.exp(-.5 * (np.log2(f / at) / w) ** 2))
def highpass(f, at): return 1 / np.sqrt(1 + (at / f) ** 6)
TONE = {'strings': lambda f: highpass(f, 55) * bell(f, 320, -2.5, .7) * bell(f, 3200, 2.0, .9), 'brass': lambda f: highpass(f, 40) * bell(f, 300, -2, .7), 'keys': lambda f: highpass(f, 60) * bell(f, 5000, 2, 1), 'drums': lambda f: highpass(f, 32) * bell(f, 280, -3, .6) * bell(f, 4500, 2, .9), 'low': lambda f: highpass(f, 26) / (1 + (f / 220) ** 4), 'fx': lambda f: highpass(f, 70)}
GAIN = json.loads(os.environ.get('GAIN', '{}')); MIX = {'strings': .42, 'brass': .46, 'keys': .80, 'drums': 1.25, 'low': .68, 'fx': 1.5}; MIX.update(GAIN)
hall, mix, wet = room(2.3, 3200, .022), np.zeros((N, 2)), np.zeros((N, 2)); dry = {}
for k, x in BUS.items(): x = shape(x.astype(np.float64), TONE[k]) * MIX[k]; dry[k] = x; wet += x * WET[k]
e, k = level(dry['low'] + dry['drums'] * .7, 10); duck = np.zeros(len(e)); q = 0.0                     # a big hit pushes the rest down for a moment
for i, v in enumerate(e): q = max(v, q * .90); duck[i] = q
duck = 1 / (1 + 1.6 * np.maximum(0, np.interp(np.arange(N), np.arange(len(duck)) * k + k / 2, duck) - .05))[:, None]
mix = sum(dry[k] * (duck if k in ('strings', 'brass', 'keys') else 1) for k in dry) + shape(through(wet, hall), lambda f: highpass(f, 160)) * .55 * duck ** .5
def press(x, limit, ratio, fast, slow, k=48):
    """Evens out the loudness."""
    n = len(x) // k; p = np.sqrt((x[:n * k] ** 2).mean(1).reshape(n, k).mean(1) + 1e-12); a, b, s, g = math.exp(-k / RATE / fast), math.exp(-k / RATE / slow), 0.0, np.ones(n)
    for i, v in enumerate(p): c = a if v > s else b; s = c * s + (1 - c) * v; g[i] = 1 if s < limit else (s / limit) ** (1 / ratio - 1)
    return x * np.interp(np.arange(len(x)), np.arange(n) * k, g)[:, None]
def limit(x, top):
    """Nothing goes over the top: looks 3 ms ahead."""
    k = 48; n = len(x) // k; p = np.abs(x[:n * k]).max(1).reshape(n, k).max(1); p = np.maximum.reduce([np.roll(p, s) for s in range(-4, 5)]); g = np.minimum(1, top / (p + 1e-9)); s, out = 1.0, np.ones(n)
    for i, v in enumerate(g): s = min(v, s + (1 - s) * .012); out[i] = s
    out = np.convolve(np.pad(out, 3, 'edge'), np.ones(7) / 7, 'valid'); return x * np.interp(np.arange(len(x)), np.arange(n) * k + k / 2, out)[:, None]
# how loud each part is (middle level in dB): nearly nothing, the first steps, and so on up to the big places and down again
PART = ((0, 2.5, -35), (2.5, 4.5, -29), (4.5, 6, -24), (6, 11, -19.5), (11, 17.2, -18), (17.2, 19, -17.5), (19, 22, -25), (22, 26, -15.5), (26, 30, -18), (30, 37.5, -14.5), (37.5, 39.72, -25), (39.72, 46.5, -21), (46.5, 50.5, -14.5), (50.5, 53.95, -29), (53.95, 55.2, -26), (55.2, 59, -18))
mix = press(mix, .16, 1.8, .012, .18); ride = np.zeros(N)
for a, b, db in PART: i, j = int(a * RATE), int(b * RATE); ride[i:j if b < LENGTH else N] = 10 ** (db / 20) / (np.sqrt((mix[i:j] ** 2).mean()) + 1e-9)
ride = np.exp(np.convolve(np.pad(np.log(ride), 1200, 'edge'), np.hanning(2400) / np.hanning(2400).sum(), 'same')[1200:-1200]); mix = limit(np.tanh(mix * ride[:, None] * .7) / .7, .80)[:RATE * LENGTH]; t = np.arange(len(mix)) / RATE; mix *= (np.clip((LENGTH - .02 - t) / 1.3, 0, 1) ** 1.5)[:, None]
y = np.clip(mix + (rnd.random(mix.shape) - rnd.random(mix.shape)) / 2 ** 23, -1, 1); b = (y * (2 ** 23 - 1)).astype('<i4').reshape(-1, 1).view(np.uint8).reshape(-1, 4)[:, :3].tobytes()
with wave.open(TOOLS + '/sound.wav', 'wb') as w: w.setnchannels(2); w.setsampwidth(3); w.setframerate(RATE); w.writeframes(b)
print('peak', round(float(np.abs(mix).max()), 3), {k: round(20 * math.log10(float(np.sqrt((x ** 2).mean())) + 1e-9), 1) for k, x in dry.items()})
