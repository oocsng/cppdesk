# From light to picture: glow, lens, tone, grain. Takes the .exr frames that Blender saved, gives finished pictures. The graphics card does the work (CuPy is NumPy on the card).
import cupy as np, OpenImageIO as oiio

def load(path):
    b = oiio.ImageBuf(path); a = np.asarray(b.get_pixels(oiio.FLOAT)); return np.nan_to_num(a[:, :, :3], nan=0, posinf=50, neginf=0).clip(0, 50)

def half(a):
    h, w = a.shape[0] // 2 * 2, a.shape[1] // 2 * 2; a = a[:h, :w]
    return (a[0::2, 0::2] + a[1::2, 0::2] + a[0::2, 1::2] + a[1::2, 1::2]) * .25

def soft(a):
    """A small blur, so that the glow has no blocks in it."""
    for ax in (0, 1):
        p = np.pad(a, [(2, 2) if i == ax else (0, 0) for i in range(3)], 'edge'); n = a.shape[ax]
        s = lambda k: p[k:k + n] if ax == 0 else p[:, k:k + n]
        a = (s(0) + s(4)) * .0625 + (s(1) + s(3)) * .25 + s(2) * .375
    return a

def grow(a, h, w):
    """Twice the size, smoothly."""
    def axis(a, n, ax):
        m = a.shape[ax]; x = (np.arange(n, dtype=np.float32) + .5) * m / n - .5; i = np.floor(x).astype(int); f = (x - i).astype(np.float32)
        lo = np.take(a, i.clip(0, m - 1), ax); hi = np.take(a, (i + 1).clip(0, m - 1), ax); f = f.reshape((-1, 1, 1) if ax == 0 else (1, -1, 1)); return lo + (hi - lo) * f
    return axis(axis(a, h, 0), w, 1)

def glow(a, amount):
    L = []; b = a * np.minimum(1, 14 / np.maximum(a.max(2, keepdims=True), 1e-6))
    for _ in range(7): b = soft(half(b)); L.append(b)
    s = L[-1] * 1.0
    for x in L[-2::-1]: s = x + grow(s, x.shape[0], x.shape[1]) * 1.05
    s = grow(s, a.shape[0], a.shape[1]) / 7.6
    return a + (s - a * .55) * amount

def tone(c):
    """Colours stay as they are up to bright, then ease into white (the curve of Khronos PBR Neutral, with a gentler foot)."""
    x = c.min(2, keepdims=True); c = c - np.where(x < .05, x - 10 * x * x, .025) * .5; c = np.maximum(c, 0)
    p = c.max(2, keepdims=True); s = .80; d = 1 - s; n = 1 - d * d / (np.maximum(p, s) + d - s); k = np.where(p < s, 1, n / np.maximum(p, 1e-6)); c = c * k
    g = np.where(p < s, 0, 1 - 1 / (.12 * (p - n) + 1)); return c * (1 - g) + n * g

def finish(a, frame, bloom=.10, exposure=1.0, fade=1.0, note=None, notek=0.0, vignette=.16):
    h, w = a.shape[:2]; a = a.astype(np.float32) * exposure
    a = glow(a, bloom)
    y, x = np.mgrid[0:h, 0:w].astype(np.float32); r = ((x / w - .5) ** 2 + ((y / h - .5) * h / w) ** 2) / .33; a *= (1 - vignette * r)[:, :, None]
    c = tone(a * fade)
    c = np.where(c <= .0031308, c * 12.92, 1.055 * np.maximum(c, 1e-8) ** (1 / 2.4) - .055)
    if note is not None and notek > 0:
        nh, nw = note.shape[:2]; f = w / nw; n = note if nw == w else grow(note, round(nh * f), w); y0 = round(h * .925) - n.shape[0] // 2
        k = n[:, :, 3:4] * .62 * notek * fade; c[y0:y0 + n.shape[0]] = c[y0:y0 + n.shape[0]] * (1 - k) + k
    g = np.random.default_rng(frame); s = h / 2160
    n = g.standard_normal((h, w, 1), dtype=np.float32); l = c.mean(2, keepdims=True); c = c + n * (.0035 + .011 * np.sqrt(np.clip(l * (1 - l), 0, 1))) * (1 if s > .9 else .8)
    return (np.clip(c, 0, 1) * 255 + g.random((h, w, 3), dtype=np.float32) - .5 + .5).clip(0, 255).astype(np.uint8).get()

def save(path, c):
    b = oiio.ImageBuf(oiio.ImageSpec(c.shape[1], c.shape[0], 3, oiio.UINT8)); b.set_pixels(oiio.ROI(), c.copy()); b.write(path)

FPS, LENGTH = 60, 59
def one(job):
    """One frame of the film, by its number."""
    import json
    f, folder, tools, width = job; S = next(s for s in json.load(open(tools + '/shots/shots.json')) if s['first'] <= f <= s['last']); t = f / FPS; note, k = None, 0
    def up(a, b): return min(1, max(0, (t - a) / (b - a)))
    if S['name'] == 'pal': note, k = 'deskpal', up(44.9, 45.3)
    if S['name'] == 'name': note, k = 'name', up(57.0, 57.5)
    n = None
    if k: b = oiio.ImageBuf(f'{tools}/screens/note-{note}.png'); n = np.asarray(b.get_pixels(oiio.FLOAT))
    return finish(load(f'{folder}/{f:05d}.exr'), f, S['bloom'], fade=1 - up(58.2, 58.85) ** 1.5, note=n, notek=k).tobytes()

if __name__ == '__main__':
    # python grade.py <folder with .exr> <result.mp4> <width> <step: 1 is 60 pictures a second, 2 is 30> [sound.wav]
    import sys, os, subprocess
    from multiprocessing.pool import ThreadPool
    folder, out, W, by = sys.argv[1], sys.argv[2], int(sys.argv[3]), int(sys.argv[4]); wav = sys.argv[5:6]; tools = os.environ.get('FILM_TOOLS', 'D:/Blender/film'); F = [f for f in range(0, LENGTH * FPS, by)]
    lost = [f for f in F if not os.path.exists(f'{folder}/{f:05d}.exr')]
    if lost: print('missing', len(lost), lost[:10]); F = [f for f in F if f not in set(lost)]
    ff = subprocess.Popen(['ffmpeg', '-y', '-loglevel', 'error', '-f', 'rawvideo', '-pix_fmt', 'rgb24', '-s', f'{W}x{W * 9 // 16}', '-r', str(FPS // by), '-i', '-', *(['-i', wav[0]] if wav else []), '-vf', 'scale=out_color_matrix=bt709:out_range=tv', '-c:v', 'h264_nvenc', '-preset', 'p7', '-tune', 'hq', '-rc', 'vbr', '-cq', '18', '-b:v', '0', '-maxrate', '140M', '-bufsize', '280M', '-spatial-aq', '1', '-pix_fmt', 'yuv420p',
        '-colorspace', 'bt709', '-color_primaries', 'bt709', '-color_trc', 'bt709', *(['-c:a', 'aac', '-b:a', '320k'] if wav else []), '-movflags', '+faststart', out], stdin=subprocess.PIPE)
    with ThreadPool(2) as pool:
        for i, b in enumerate(pool.imap(one, [(f, folder, tools, W) for f in F], 2)): ff.stdin.write(b)
    ff.stdin.close(); print(out, len(F), 'frames, ffmpeg', ff.wait())
