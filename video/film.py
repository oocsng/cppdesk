# The CppDesk film, shot by shot. Runs inside Blender:
#   blender -b --factory-startup -P film.py -- look  <picture.png> <shot:second> ...   small test pictures on one sheet
#   blender -b --factory-startup -P film.py -- build <shot> ...                        saves the shots as .blend files
# 120 beats a minute: a beat is 0.5 s. sound.py and screens.html use the same times.
import sys, os, math, random, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bpy, bmesh
import numpy as np
from mathutils import Vector, Matrix, Quaternion, Euler, noise
import kit
from kit import *

FPS = 60
PICS = TOOLS + '/screens/'
pi = math.pi
V = Vector

def key(t, K):
    """K: (time, value) or (time, value, ease into it). Values are numbers or tuples."""
    if t <= K[0][0]: return K[0][1]
    for a, b in zip(K, K[1:]):
        if t < b[0]:
            k = (b[2] if len(b) > 2 else ease)((t - a[0]) / (b[0] - a[0]))
            return tuple(mix(p, q, k) for p, q in zip(a[1], b[1])) if isinstance(a[1], (tuple, list, Vector)) else mix(a[1], b[1], k)
    return K[-1][1]
def linear(x): return x
def ease(x): x = clamp(x); return 4 * x ** 3 if x < .5 else 1 - (2 - 2 * x) ** 3 / 2
def soft(x): x = clamp(x); return x * x * (3 - 2 * x)
def drift(t, seed, size=.01, speed=.35):
    """The small, slow unrest of a real camera."""
    return V([noise.noise((t * speed, seed + 7.3 * i, 1.7)) * size for i in range(3)])

OPEN = 108
def opening(u): return OPEN * soft(clamp(u / 1.15))          # u: seconds since the lid began to rise. Shutting is this, backwards
def lit(u): return soft(clamp((u - .18) / .6))

class Cam:
    """loc, aim, lens, f-stop and focus as functions of time."""
    def __init__(s, loc, aim, lens=50, stop=2.8, focus=None, roll=0, shake=None, unrest=.012):
        s.o = camera((0, -10, 1), (0, 0, 1)); s.f = [x if callable(x) else (lambda t, x=x: x) for x in (loc, aim, lens, stop, roll)]; s.focus = focus; s.shake = shake; s.unrest = unrest
        track(s.o, 'location'); track(s.o, 'rotation_quaternion'); track(s.o.data, 'lens'); track(s.o.data, 'dof.focus_distance'); track(s.o.data, 'dof.aperture_fstop')
    def __call__(s, t):
        l, a, f, n, r = [g(t) for g in s.f]; l, a = V(l) + drift(t, 3, s.unrest), V(a) + drift(t, 31, s.unrest * .8)
        if s.shake: l = l + s.shake(t)
        look(s.o, l, a, r); c = s.o.data; c.lens = f; c.dof.aperture_fstop = n; p = V(s.focus(t)) if s.focus else a
        c.dof.focus_distance = max(.05, (p - l).dot((a - l).normalized()))

# ---------- what moves is written down frame by frame ----------
TRACKS = []
def track(block, path): TRACKS.append((block, path))

def write_down(step, f0, f1):
    """Runs step(t) for every frame and keeps what it set as keys."""
    n = f1 - f0 + 3; data = [None] * len(TRACKS)
    for i, f in enumerate(range(f0 - 1, f1 + 2)):
        step(f / FPS)
        for j, (b, p) in enumerate(TRACKS):
            v = b.path_resolve(p); v = tuple(v) if hasattr(v, '__len__') else (v,)
            if data[j] is None: data[j] = np.zeros((n, len(v)))
            if p == 'rotation_quaternion' and i and np.dot(data[j][i - 1], v) < 0: v = tuple(-x for x in v)
            data[j][i] = v
    bags = {}
    for (b, p), d in zip(TRACKS, data):
        for c in range(d.shape[1]):
            if np.ptp(d[:, c]) < 1e-9 and p != 'rotation_quaternion': continue
            if b not in bags:
                a = bpy.data.actions.new('a ' + b.name); ad = b.animation_data_create(); ad.action = a; s = a.slots.new(b.id_type, b.name); ad.action_slot = s
                bags[b] = a.layers.new('L').strips.new(type='KEYFRAME').channelbag(s, ensure=True)
            fc = bags[b].fcurves.new(p, index=c) if d.shape[1] > 1 else bags[b].fcurves.new(p)
            fc.keyframe_points.add(n); co = np.zeros((n, 2)); co[:, 0] = np.arange(f0 - 1, f1 + 2); co[:, 1] = d[:, c]
            fc.keyframe_points.foreach_set('co', co.ravel()); fc.keyframe_points.foreach_set('interpolation', [1] * n); fc.update()

def watch(L):
    """Writes down what a laptop does."""
    track(L['lid'], 'rotation_euler'); track(L['mat'].node_tree, 'nodes["Principled BSDF"].inputs[%d].default_value' % list(nodes(L['mat'])[0]['Principled BSDF'].inputs).index(nodes(L['mat'])[0]['Principled BSDF'].inputs['Emission Strength'])); track(L['light'].data, 'energy')
    for o in L['keys'].values(): track(o, 'location')
    return L

def knob(m, name): track(m.node_tree, f'nodes["{name}"].outputs[0].default_value')
def turn(m, name, v): m.node_tree.nodes[name].outputs[0].default_value = v

def machine(name, pic, loc=(0, 0, 0), yaw=0, throw=2.2, seq=None, **kw):
    """seq: (first frame, last frame) when the picture moves."""
    if seq:
        L = laptop(name, None, 1.0, **kw); p = f'{PICS}{pic}/{seq[0]:05d}.png'; L['throw'] = throw; picture(L, p); picture(L, p, seq[1] - seq[0] + 1, seq[0])
        n = L['mat'].node_tree.nodes['picture']; n.image_user.frame_offset = seq[0] - 1
    else: L = laptop(name, None, 1.0, **kw); L['throw'] = throw; picture(L, PICS + pic + '.png')
    L['root'].location = loc; L['root'].rotation_euler = (0, 0, math.radians(yaw)); openness(L, OPEN); return L

def ripple(L, u, v):
    """Returns f(seconds since the touch, height)."""
    m = L['mat']; turn(m, 'hit x', u); turn(m, 'hit y', v); knob(m, 'since'); knob(m, 'ripple')
    def f(s, a): turn(m, 'since', max(0, s)); turn(m, 'ripple', a * math.exp(-1.5 * s) * clamp(s / .05) if s > 0 else 0)
    return f

def glass(L, px, py, off=0.0, deg=OPEN):
    """The place of a pixel of the picture in the world, lifted off the glass."""
    a = -math.radians(deg); p = V(((px / 2560 - .5) * GW, GLASS_Y - (py / 1600 - .5) * -GH, -off))
    p.y = GLASS_Y + (.5 - py / 1600) * -GH
    q = Matrix.Rotation(a, 3, 'X') @ p + HINGE
    return Matrix.Rotation(L['root'].rotation_euler.z, 3, 'Z') @ q + L['root'].location

class Word:
    def __init__(s, text, size, loc, yaw=0, tilt=0, depth=None, base=.72, gain=.55, color=(1, 1, 1)):
        s.m = glowing('face ' + text, base, gain, color); mat('side', (.30, .30, .32), 1, .22)
        s.root = empty('word ' + text, loc); s.root.rotation_euler = (math.radians(tilt), 0, math.radians(yaw)); d = depth or size * .16
        s.letters, s.width = letters(text, size, d, size * .012, [s.m, 'side'], s.root)
        s.root.location.z += max(0, -min(o.location.z + min(v.co.z for v in o.data.vertices) for o in s.letters) - .02 * size)   # a g or a y stands on the floor, it does not sink into it
        for k in ('show', 'gleam', 'level'): knob(s.m, k)
        s.size, s.home = size, [o.location.z for o in s.letters]
    def __call__(s, show=1.3, gleam=-9, level=1): turn(s.m, 'show', show); turn(s.m, 'gleam', gleam); turn(s.m, 'level', level)
    def rise(s, t, at):
        """From second at, the letters come up out of the floor, one after another."""
        for i, o in enumerate(s.letters): o.location.z = s.home[i] - 1.15 * s.size * (1 - clamp((t - at - .02 * i) / .6)) ** 3

class Thread:
    """The line of light from one machine to the other, with the bright head that runs ahead of it."""
    def __init__(s, r=.010, power=9, head=True):
        s.m = emitter('thread', GLOW, power); bm = bmesh.new(); bmesh.ops.create_cone(bm, segments=16, radius1=r, radius2=r, depth=1, cap_ends=True); bm.transform(Matrix.Translation((0, 0, .5)))
        s.o = obj('thread', bm, [s.m]); s.o.rotation_mode = 'QUATERNION'; s.o.data.shade_smooth(); s.power = power; s.parts = [s.o]
        for p in ('location', 'rotation_quaternion', 'scale'): track(s.o, p)
        s.b = list(nodes(s.m)[0]['Principled BSDF'].inputs).index(nodes(s.m)[0]['Principled BSDF'].inputs['Emission Strength']); track(s.m.node_tree, f'nodes["Principled BSDF"].inputs[{s.b}].default_value')
        s.head = None
        if head:
            bm = bmesh.new(); bmesh.ops.create_icosphere(bm, subdivisions=3, radius=.03); s.head = obj('head', bm, [emitter('head', (1, .45, .16), 60)]); s.head.data.shade_smooth()
            l = bpy.data.lights.new('head', 'POINT'); l.color = (1, .30, .08); l.shadow_soft_size = .05; s.lamp = link(bpy.data.objects.new('head light', l)); s.lamp.visible_glossy = False
            track(s.head, 'location'); track(s.head, 'scale'); track(s.lamp, 'location'); track(l, 'energy')
    def __call__(s, a, b, k=1.0, head=0.0):
        a, b = V(a), V(b); d = b - a; n = max(1e-4, d.length); s.o.location = a; s.o.rotation_quaternion = d.to_track_quat('Z', 'Y') if d.length > 1e-4 else Quaternion(); s.o.scale = (min(1, n * 20), min(1, n * 20), n)
        nodes(s.m)[0]['Principled BSDF'].inputs[s.b].default_value = s.power * k
        if s.head: s.head.location = b; s.lamp.location = b; h = max(1e-3, head); s.head.scale = (h, h, h); s.lamp.data.energy = 130 * head

def motes(n, size, at, r=(.0015, .005), seed=1, move=(.05, .02, .03), bright=.8):
    """Dust that hangs in the light."""
    rnd = random.Random(seed); ball = bmesh.new(); bmesh.ops.create_icosphere(ball, subdivisions=1, radius=1); m = mat('dust', (bright,) * 3, 0, .6); N, L = nodes(m); add = N.new('ShaderNodeAddShader'); L.new(N['Principled BSDF'].outputs[0], add.inputs[0]); L.new(N.new('ShaderNodeBsdfTransparent').outputs[0], add.inputs[1]); L.new(add.outputs[0], next(n for n in N if n.type == 'OUTPUT_MATERIAL').inputs[0])      # it only ever adds light: no dark specks in front of a bright screen
    me = bpy.data.meshes.new('dust'); ball.to_mesh(me); ball.free(); me.materials.append(m); me.shade_smooth(); root = empty('dust', at)
    for i in range(n):
        o = link(bpy.data.objects.new('dust', me)); o.parent = root; o.location = [(rnd.random() - .5) * s for s in size]; q = mix(r[0], r[1], rnd.random() ** 3); o.scale = (q, q, q)
    track(root, 'location'); return lambda t: setattr(root, 'location', V(at) + V(move) * t)

def moving(o, *paths):
    for p in paths: track(o, p)
    return o

MID = V((0, 1.42, 1.148))             # the middle of the glass of an open laptop, where the line starts
def line_end(deg):
    """Where the line meets the glass of a lid that is open by deg, measured in the laptop."""
    return 1.085 - 1.032 / math.tan(math.radians(max(29, deg)))

class Spark:
    """The one who goes through the whole film: a grain of light."""
    def __init__(s, r=.016, power=260, lamp=60):
        bm = bmesh.new(); bmesh.ops.create_icosphere(bm, subdivisions=3, radius=r); s.o = moving(obj('spark', bm, [emitter('spark', (1, .42, .15), power)]), 'location', 'scale'); s.o.data.shade_smooth()
        l = bpy.data.lights.new('spark', 'POINT'); l.color = (1, .36, .12); l.shadow_soft_size = r * 1.5; s.l = moving(link(bpy.data.objects.new('spark light', l)), 'location'); s.l.visible_glossy = False; track(l, 'energy'); s.lamp = lamp
    def __call__(s, p, k=1.0): s.o.location = p; s.l.location = p; q = max(1e-3, k); s.o.scale = (q, q, q); s.l.data.energy = s.lamp * k

class Trace:
    """A line that light leaves behind on its way. points: the way; s(a, b) shows it from a to b (0 to 1, by length)."""
    def __init__(s, points, r, m):
        s.P = [V(p) for p in points]; s.L = np.cumsum([0] + [(q - p).length for p, q in zip(s.P, s.P[1:])]); s.length = float(s.L[-1])
        cu = bpy.data.curves.new('trace', 'CURVE'); cu.dimensions = '3D'; sp = cu.splines.new('POLY'); sp.points.add(len(s.P) - 1)
        for q, p in zip(sp.points, s.P): q.co = (*p, 1)
        cu.bevel_depth = r; cu.bevel_resolution = 2; cu.use_fill_caps = True; cu.bevel_factor_mapping_start = cu.bevel_factor_mapping_end = 'SPLINE'; cu.materials.append(m); s.cu = cu
        s.o = link(bpy.data.objects.new('trace', cu)); s.o.cycles.use_motion_blur = False; track(cu, 'bevel_factor_start'); track(cu, 'bevel_factor_end'); track(s.o, 'hide_render')
    def at(s, k):
        d = clamp(k) * s.length; i = min(len(s.P) - 2, max(0, int(np.searchsorted(s.L, d)) - 1)); n = s.L[i + 1] - s.L[i]; return s.P[i].lerp(s.P[i + 1], (d - s.L[i]) / n if n else 0)
    def __call__(s, a, b): a, b = clamp(a), clamp(b); s.o.hide_render = b - a < 1e-4; s.cu.bevel_factor_start = a; s.cu.bevel_factor_end = max(b, a + 1e-4)

def marks(width, lift, place, r, m):
    """The outlines of the mark as three traces: first machine, arrow, second machine. place: matrix."""
    s = width / 1375; O = []
    for k in ('black', 'arrow', 'orange'):
        P = polygon(LOGO[k]); i = {'black': 0, 'arrow': 0, 'orange': len(P) - 1}[k]; P = P[i:] + P[:i] + [P[i]]
        O.append(Trace([place @ V(((p.x - 749.5) * s, (471.5 - p.y) * s, lift)) for p in P], r, m))
    return O

def physics(Q, held, f0, f1, gravity=-15):
    """Bullet drops the letters. Q: dicts with the object and the frame ('free') at which held(q, t) lets go. Gives the place of each, frame by frame."""
    sc = bpy.context.scene; sc.frame_start, sc.frame_end = f0, f1; sc.gravity = (0, 0, gravity)
    bpy.ops.rigidbody.world_add(); rw = sc.rigidbody_world; rw.substeps_per_frame = 20; rw.solver_iterations = 40; rw.point_cache.frame_start = f0; rw.point_cache.frame_end = f1
    def body(o, kind, shape):
        bpy.context.view_layer.objects.active = o; o.select_set(True); bpy.ops.rigidbody.object_add(type=kind); o.select_set(False); b = o.rigid_body; b.collision_shape = shape; b.friction = .55; b.restitution = .12; b.use_margin = True; b.collision_margin = .004; return b
    bm = bmesh.new(); bmesh.ops.create_cube(bm, size=1); ground = obj('ground', bm, [], loc=(0, 0, -.518)); ground.scale = (60, 60, 1); body(ground, 'PASSIVE', 'BOX')
    for q in Q:
        o = q['o']; b = body(o, 'ACTIVE', 'CONVEX_HULL'); b.mass = max(.2, o.dimensions.x * o.dimensions.z * 3); b.angular_damping = .12; b.linear_damping = .03; o.rotation_mode = 'QUATERNION'
        b.kinematic = True; o.keyframe_insert('rigid_body.kinematic', frame=f0); b.kinematic = False; o.keyframe_insert('rigid_body.kinematic', frame=q['free'])
        for f in range(f0, q['free'] + 2):
            m = held(q, f / FPS); o.location = m.to_translation(); o.rotation_quaternion = m.to_quaternion(); o.keyframe_insert('location', frame=f); o.keyframe_insert('rotation_quaternion', frame=f)
    path = [[] for q in Q]
    for f in range(f0, f1 + 1):
        sc.frame_set(f); dg = bpy.context.evaluated_depsgraph_get()
        for q, p in zip(Q, path): p.append(q['o'].evaluated_get(dg).matrix_world.copy())
    for q in Q: q['o'].animation_data_clear()
    bpy.ops.rigidbody.world_remove(); bpy.data.objects.remove(ground)
    for q in Q: track(q['o'], 'location'); track(q['o'], 'rotation_quaternion')
    return path

CUES = {}                                                                # what the sound has to hit: lists of (second, left to right -1 to 1, strength 0 to 1)
def landings(Q, path, f0, width):
    """Every knock of a letter: where its speed jumps."""
    C = []
    for q, p in zip(Q, path):
        X = [m.to_translation() for m in p]; last = -99
        for i in range(2, len(X)):
            d = ((X[i] - X[i - 1]) - (X[i - 1] - X[i - 2])).length * FPS
            if d > .55 and i - last > 5 and (f0 + i) > q['free']: C.append(((f0 + i) / FPS, clamp(X[i].x / width, -1, 1), clamp(d / 5))); last = i
    return sorted(C)

# ---------- the shots ----------
def s_edge(t0, t1):
    """Nothing but black, and a grain of light that finds an edge."""
    A = machine('A', 'home', mark=True); openness(A, 0); shine(A, 0); keylight(0); floor(.20); sp = Spark(.009, 900, 45); trail = emitter('trail', GLOW, 22)
    way = [(-3.6 + .075 * i, -1.245 - .035 * math.sin(i * .33) - .9 * math.exp(-i / 8), .135 + .03 * math.sin(i * .41 + 1) + .5 * math.exp(-i / 7)) for i in range(90)]; tr = Trace(way, .0017, trail)
    panel('back', (1.5, 4.5, 2.2), (0, 0, .1), (4.5, .30), 7, spread=90); over = moving(panel('over', (0, .4, 3.2), (0, 0, .1), (.5, 3.0), 7), 'location'); track(over.data, 'energy'); dust = motes(260, (6, 2.5, 1.2), (0, -1.8, .5), (.001, .003))
    def k(t): return key(t, [(.10, .06), (2.6, .76, lambda x: x * .75 + soft(x) * .25)])
    def near(t): return tr.at(k(t - .05))
    cam = Cam(lambda t: V((near(t).x * .86 - .62, -2.95, .62)) + V((.16 * t, 0, -.05 * t)), lambda t: V((near(t).x * .93 + .10, -1.10, .10)), 74, .8, roll=lambda t: -.05, focus=lambda t: V((near(t).x, -1.2, .12)))
    def step(t): cam(t); dust(t); q = k(t); tr(q - .085 * soft(t / .6), q - .022 / tr.length); sp(tr.at(q), soft((t - .02) / .25)); over.location.x = mix(-3.4, 2.6, t / 2.5); over.data.energy = 7 * soft((t - .5) / 1.2)
    return step

def s_mark(t0, t1):
    """It draws the mark into the lid, and goes inside."""
    A = machine('A', 'home'); openness(A, 0); shine(A, 0); keylight(0); floor(.2); top = HINGE.z + .0500
    over = moving(panel('over', (0, 2.6, 3.0), (0, 0, .1), (.55, 3.2), 15), 'location'); m = emitter('ember', (1, .24, .06), 9); ix = list(nodes(m)[0]['Principled BSDF'].inputs).index(nodes(m)[0]['Principled BSDF'].inputs['Emission Strength']); track(m.node_tree, f'nodes["Principled BSDF"].inputs[{ix}].default_value')
    T = marks(.44, 0, Matrix.Translation((0, 0, top + .0012)), .0021, m); sp = Spark(.011, lamp=12); inn, off = V((-1.5, -.6, top + .5)), T[2].at(1)
    when = [(2.85, 3.35), (3.35, 3.65), (3.65, 4.15)]
    cam = Cam(lambda t: key(t, [(t0, (.66, -1.26, .84)), (t1, (.36, -1.36, 1.00), linear)]), lambda t: key(t, [(t0, (.05, .02, .165)), (t1, (.0, .0, .165), linear)]), 62, .7, roll=lambda t: .10 - .04 * (t - t0))
    def step(t):
        cam(t); over.location.x = mix(-2.9, 2.6, soft((t - t0) / (t1 - t0))); p = inn.lerp(T[0].at(0), soft((t - t0) / .35)) + V((0, 0, .02))
        for tr, (a, b) in zip(T, when):
            k = span(t, a, b); tr(0, k)
            if t >= a: p = tr.at(k) + V((0, 0, .006))
        nodes(m)[0]['Principled BSDF'].inputs[ix].default_value = 9 * (1 + 1.6 * math.exp(-8 * max(0, t - 4.15)) * (t > 4.15)) * (1 - .55 * soft((t - 4.2) / .3)); sp(p, 1 - soft((t - 4.12) / .1))
    return step

def s_keys(t0, t1):
    A = watch(machine('A', 'home')); shine(A, 0); floor(.2); panel('over', (1.5, 2.5, 3.0), (0, .3, .1), (3.5, .4), 7); panel('side', (-4, .5, 1.0), (0, .3, .1), (.3, 2), 5)
    for n in ('legend', 'leak'): knob(bpy.data.materials[n], 'wave'); knob(bpy.data.materials[n], 'level')
    cam = Cam(lambda t: key(t, [(t0, (-1.55, -.95, .62)), (t1, (-.75, -1.05, .56), linear)]), lambda t: key(t, [(t0, (-.55, .28, .12)), (t1, (.10, .30, .12), linear)]), 52, .8, roll=.06)
    def step(t): cam(t); keylight(1.15, mix(-1.7, 2.6, (t - t0 - .05) / 1.15)); shine(A, 0)
    return step

def s_two(t0, t1):
    A, B = watch(machine('A', 'home', (2.15, .2, 0), -13, throw=3.2)), watch(machine('B', 'office', (-3.1, 3.4, 0), 24)); openness(B, 0); shine(B, 0); floor(.13); mist(.014)
    panel('rim A', (3.5, 5, 2.8), (2, .6, .3), (4, .25), 22, spread=90); panel('rim B', (-3.8, 8.5, 3.4), (-3.1, 3.4, .1), (4.5, .5), 75, spread=100); panel('over', (-1, 2, 6), (-1, 2, 0), (8, .4), 22); panel('edge', (4.5, -6.5, .7), (2.2, -.9, .08), (5, .25), 16, spread=90)
    w = Word('Two machines.', .92, (-1.0, -3.3, -.012), 0); dust = motes(500, (9, 9, 3), (0, -1, 1.4))
    for n in ('legend', 'leak'): knob(bpy.data.materials[n], 'level')
    cam = Cam(lambda t: key(t, [(t0, (4.9, -4.5, .50)), (7.45, (4.2, -5.3, .95), linear), (8.75, (.4, -11.7, 2.45)), (t1, (-.6, -12.3, 2.85), soft)]), lambda t: key(t, [(t0, (2.25, -.1, .45)), (7.45, (2.05, .1, .78), linear), (8.75, (-.25, .2, .58)), (t1, (-.35, .2, .52), soft)]), 43, 1.5, focus=lambda t: key(t, [(t0, (2.2, -.9, .3)), (7.5, (2.1, .5, .7)), (8.6, (-1, -3.0, .4))]))
    def step(t): cam(t); u = t - 6.25; openness(A, opening(u)); shine(A, lit(u)); keylight(.9 * lit(u)); w(mix(-.1, 1.35, soft((t - 8.15) / 1.1)), mix(-.3, 1.4, (t - 8.3) / 2.6)); dust(t); shine(B, 0)
    return step

def s_wall(t0, t1):
    """'No' stays. What people expect in between falls over, one word after the other."""
    materials(); size, dep = 1.62, .34; floor(.14); mist(.020, (40, 44, 12), (0, 0, 5.9), .5); A = watch(machine('A', 'home', (0, 6.6, 0), 0, throw=9)); A['strength'] = 1.1
    panel('front', (-2.5, -17, 3.4), (0, 0, .5), (9, 2.6), 560, spread=60); panel('left', (-7, -2.5, 2), (0, 0, .8), (.4, 4), 60, (1, .72, .55), spread=100); panel('right', (7, -2, 2.5), (0, 0, .8), (.4, 4), 45, (.75, .85, 1), spread=100)
    face = grain(mat('steel', (.50, .50, .52), 1, .27), 300, .05, .04); mat('steel side', (.42, .42, .44), 1, .20); rnd = random.Random(4); L = []
    probe, total = letters('No installer.', size, dep, .022, ['steel', 'steel side']); M = []; x0 = -total / 2; nx = min(o.location.x for o in probe) * 0 - total / 2
    for o in probe: bpy.data.objects.remove(o)
    gap = 0
    def put(word, drop, fall):
        m = glowing('face ' + word, .80, .35); turn(m, 'show', 2); turn(m, 'gleam', .2); knob(m, 'level'); M.append((m, drop, fall)); O, w = letters(word, size, dep, .022, [m, 'steel side']); left = nx if word == 'No' else nx + gap
        for i, o in enumerate(O):
            o.location.x += w / 2 + left; L.append({'o': o, 'rest': o.location.copy(), 'drop': None if drop is None else drop + i * .035, 'fall': fall + i * .055, 'spin': (rnd.random() - .5) * 1.1, 'dot': o.dimensions.z < .5, 'i': i})
        return w
    wn = put('No', None, 17.05); gap = wn + size * .27
    put('server.', None, 12.45); put('account.', 13.5 - .42, 14.45); put('installer.', 15.5 - .42, 16.45)
    def held(q, t):
        """Where a letter is while nothing has let go of it yet."""
        p = q['rest'].copy(); r = Matrix.Identity(4)
        if q['drop'] is not None:
            u = (t - q['drop']) / .42; p.z += 7.5 * (1 - clamp(u) ** 2) if u > 0 else 7.5
        a = clamp((t - q['fall']) / .34); h = q['o'].dimensions.z / 2 if False else q['rest'].z
        if a > 0:
            if q['dot']: p.y -= 1.1 * a ** 3; r = Matrix.Rotation(q['spin'] * .2 * a, 4, 'Z')
            else:
                piv = V((p.x, p.y - dep / 2, 0)); push = V((0, -.95 * a ** 2.2, 0)); r = Matrix.Rotation(q['spin'] * .10 * a ** 2, 4, 'Z') @ Matrix.Rotation(math.radians(27) * a ** 2, 4, 'X'); p = piv + push + r.to_3x3() @ (p - piv)
        return Matrix.Translation(p) @ r
    f0, f1 = round(t0 * FPS) - 2, round(t1 * FPS) + 2
    for q in L: q['free'] = round((q['fall'] + .34) * FPS)
    path = physics(L, held, f0, f1); CUES['letters'] = landings(L, path, f0, 5)
    hits = [(12.45 + .34 + .42, 1.0), (13.5, .7), (14.45 + .76, 1.0), (15.5, .7), (16.45 + .76, 1.1), (17.05 + .76, .8)]
    def shake(t): return sum((V((math.sin(70 * (t - h)), math.sin(83 * (t - h) + 1), math.sin(95 * (t - h) + 2))) * .020 * k * math.exp(-9 * (t - h)) for h, k in hits if t > h), V())
    cam = Cam(lambda t: key(t, [(t0, (.9, -11.0, 2.75)), (17.5, (-.1, -9.7, 2.55), linear), (t1 + .05, (.0, 5.9, 1.22), lambda x: into(x, 2.6))]), lambda t: key(t, [(t0, (.15, 0, .74)), (17.5, (0, 0, .80), linear), (t1 + .05, (0, 8.0, 1.14))]), 40, 2.2, focus=lambda t: key(t, [(t0, (0, -.2, .6)), (17.6, (0, -.2, .6)), (18.3, (0, 7.9, 1.2))]), shake=shake)
    dust = motes(900, (12, 12, 4), (0, -3, 2), (.0015, .004), move=(.06, .02, .05), bright=.35)
    def step(t):
        cam(t); dust(t); i = max(0, min(f1 - f0, round(t * FPS) - f0))
        for q, p in zip(L, path): m = p[i]; q['o'].location = m.to_translation(); q['o'].rotation_quaternion = m.to_quaternion()
        for m, d, e in M: turn(m, 'level', (1 if d is None else .05 + .95 * soft((t - d - .44) / .12) + .9 * math.exp(-9 * max(0, t - d - .5)) * (t > d + .5)) * (1 - .97 * soft((t - e - .05) / .30)))
        shine(A, 1); pulse = sum(k * .5 * math.exp(-5 * (t - h)) for h, k in hits if t > h); A['light'].data.energy *= 1 + 1.2 * pulse - .55 * key(t, [(17.6, 0.0), (t1, 1.0)])
    return step

PRESS = [('5', 19.25), ('5', 19.41), ('5', 19.57), ('0', 19.8), ('0', 19.95), ('0', 20.1), ('4', 20.4), ('0', 20.58), ('1', 20.76)]
def s_type(t0, t1):
    f = (round(t0 * FPS), round(t1 * FPS)); A = watch(machine('A', 'type', seq=f, movable='5401')); shine(A, 1); floor(.2); panel('over', (1.5, 2.5, 3), (0, .3, .1), (3.5, .4), 8); panel('side', (-4, -.5, 1.2), (0, .3, .1), (.3, 2), 9, (1, .7, .5))
    y = KB_Y + KD / 2 - 1.5 * U; x = lambda n: -KW / 2 + (n + .5) * U
    cam = Cam(lambda t: V(key(t, [(t0, (.05, -.72, .66)), (20.3, (.42, -.66, .60), linear)])) if t < 20.3 else glass(A, key(t, [(20.3, 1030), (20.9, 1120, linear), (21.45, 1930)]), 420, key(t, [(20.3, .92), (21.3, 1.0, linear), (t1, .82)])) + V((-.22, 0, .03)),
              lambda t: V(key(t, [(t0, (-.25, y, .13)), (20.3, (.42, y, .13), linear)])) if t < 20.3 else glass(A, key(t, [(20.3, 1090), (20.9, 1180, linear), (21.45, 2010)]), 300), lambda t: 44 if t < 20.3 else 40, lambda t: .7 if t < 20.3 else 1.1, roll=lambda t: .05 if t < 20.3 else -.05)
    def step(t):
        cam(t); shine(A, 1)
        for k, o in A['keys'].items(): d = max([0.0] + [soft((t - a + .05) / .05) * (1 - soft((t - a - .05) / .09)) for n, a in PRESS if n == k]); o.location.z = H - .020 - .0125 * d
    return step

def s_run(t0, t1):
    A, B = watch(machine('A', 'session')), watch(machine('B', 'office', (0, -14, 0), 180, throw=3.0, liquid=True)); splash = ripple(B, .5, .5); floor(.11); mist(.014, (30, 46, 12), (0, -6, 5.9), .45)
    panel('rim A', (-2.5, 4.2, 2.4), (0, 1, .8), (2.5, .4), 30, spread=90); panel('lid A', (-3.2, 6.5, 3.4), (0, 1.2, 1.1), (2.6, 1.6), 70, spread=110); panel('rim B', (3, -18, 2.4), (0, -14, .2), (3.5, .3), 30, spread=90); panel('over B', (0, -14, 5), (0, -14, 0), (4, .5), 12)
    th = Thread(); dust = motes(900, (6, 20, 3), (0, -7, 1.5), move=(.05, .05, .02))
    def y(t): return key(t, [(22.2, 1.42), (23.35, -12.55, lambda x: soft(x) * .55 + x * .45)])
    cam = Cam(lambda t: key(t, [(t0, (2.15, 4.5, 2.15)), (22.45, (2.35, 3.4, 2.0), linear), (23.5, (1.25, -8.2, 1.55), ease), (t1, (.62, -10.0, 1.50), lambda x: out(x, 2.2))]), lambda t: key(t, [(t0, (.1, -2.0, 1.0)), (22.7, (0, -6, 1.05)), (23.5, (0, -14.4, .72)), (t1, (0, -15.1, .95))]), lambda t: key(t, [(t0, 40), (22.9, 30), (24.2, 42)]), 1.6,
              focus=lambda t: key(t, [(t0, (0, 1.6, 1.0)), (22.4, (0, 1.2, 1.1)), (22.9, (0, -6, 1.1)), (23.5, (0, -13.2, .5)), (24.6, (0, -15, 1))]), roll=lambda t: key(t, [(22.2, 0), (22.9, -.09), (23.8, 0)]))
    def step(t):
        splash(t - 23.72, .020); cam(t); dust(t); shine(A, 1); u = t - 23.3; deg = opening(u); openness(B, deg); shine(B, lit(u)); e = y(t)
        if t >= 23.35: e = -14 - max(-1.45, 1.085 - 1.032 / math.tan(math.radians(max(22, deg)))) if deg > 22 else -12.55
        th(MID, (0, e, MID.z), 1, 0 if t < 22.2 else key(t, [(22.2, 1.0), (23.35, 1.2), (23.9, 0.0)]))
    return step

def facing(size=5.25, yaw=54, throw=2.4, a='session', b='office'):
    """Both machines, turned half to us, with the line between them."""
    A, B = watch(machine('A', a, (-size, 0, 0), yaw, throw=throw)), watch(machine('B', b, (size, 0, 0), -yaw, throw=throw)); return A, B, glass(A, 1280, 800), glass(B, 1280, 800)

def s_between(t0, t1):
    A, B, a, b = facing(); floor(.12); mist(.014, (40, 40, 12), (0, 0, 5.9), .4); th = Thread(head=False); w = Word('Nothing between.', 1.0, (0, .15, -.012)); dust = motes(700, (14, 7, 3), (0, -1, 1.5))
    panel('rim', (0, 7, 3.2), (0, 0, .6), (13, .35), 70, spread=90); panel('over', (0, -2, 6), (0, 0, 0), (12, .4), 20)
    cam = Cam(lambda t: key(t, [(t0, (-4.1, -2.9, 1.55)), (27.05, (-.9, -3.5, 1.38), linear), (28.0, (-.5, -18.0, 1.05)), (t1, (.9, -17.2, 1.35), soft)]), lambda t: key(t, [(t0, (-1.9, 0, 1.06)), (27.05, (.7, 0, 1.06), linear), (28.0, (0, 0, .92))]), 41, 1.4); [track(o, 'location') for o in w.letters]
    bm = bmesh.new(); bmesh.ops.create_icosphere(bm, subdivisions=2, radius=.025); bead = obj('bead', bm, [emitter('bead', (1, .55, .28), 120)]); P = [moving(bead if not i else link(bead.copy()), 'location', 'scale') for i in range(7)]
    def step(t):
        for i, o in enumerate(P): u = (t * .42 * (1 + .25 * (i % 3)) + i * .381) % 1; s = soft(u / .08) * soft((1 - u) / .08) + 1e-4; o.location = a.lerp(b, u if i % 2 else 1 - u); o.scale = (s, s, s)
        cam(t); dust(t); shine(A, 1); shine(B, 1); th(a, b, 1); w.rise(t, 27.15); w(mix(-.1, 1.35, soft((t - 27.55) / 1.1)), mix(-.3, 1.4, (t - 27.7) / 2.4))
    return step

def s_files(t0, t1):
    f = (round(t0 * FPS), round(t1 * FPS)); A, B = watch(machine('A', 'files', seq=f, throw=3)), watch(machine('B', 'office', (0, -14, 0), 180, throw=3)); floor(.12); mist(.010, (30, 46, 12), (0, -6, 5.9), .45); th = Thread(head=False)
    panel('rim B', (3, -18, 2.4), (0, -14, .6), (3.5, .3), 40, spread=90); panel('over', (-1, -7, 5.5), (0, -7, .8), (2, 9), 210, spread=140); panel('side', (5, -6, 2.5), (0, -7, 1), (.6, 8), 90, (1, .82, .7), spread=120)
    w = Word('Move files.', 1.26, (4.95, -13.2, -.012), 180 - 10); rnd = random.Random(9); S = []
    for n in ('text', 'table', 'photo', 'zip'):
        m = mat('sheet ' + n, (1, 1, 1), 0, .38); N, L = nodes(m); im = N.new('ShaderNodeTexImage'); im.image = bpy.data.images.load(PICS + f'sheet-{n}.png'); L.new(im.outputs[0], N['Principled BSDF'].inputs['Base Color'])
        bm = loft(.60, .776, .045, fillet(.012, .004, 2), 6); uv = bm.loops.layers.uv.new('UVMap')
        for fc in bm.faces:
            for l in fc.loops: l[uv].uv = (l.vert.co.x / .60 + .5, l.vert.co.y / .776 + .5)
        me = bpy.data.meshes.new('sheet'); bm.to_mesh(me); bm.free(); me.materials.append(m); S.append(me)
    Q = []
    for i in range(120):
        o = link(bpy.data.objects.new('sheet', S[rnd.choice((0, 0, 1, 1, 2, 2, 2, 3))])); o.rotation_mode = 'QUATERNION'; moving(o, 'location', 'rotation_quaternion', 'scale')
        Q.append((o, 28.4 + i * .0425 + rnd.random() * .04, rnd.random() * 2 * pi, mix(.30, 1.15, rnd.random() ** .8), (rnd.random() - .5) * 1.6, V([rnd.random() - .5 for _ in range(3)]).normalized(), mix(1.5, 2.1, rnd.random())))
    CUES['sheets'] = [(a + dur, clamp(r * math.cos(ph + 2.2), -1, 1), r / 1.15) for o, a, ph, r, wob, ax, dur in Q]
    flat_a, flat_b = Euler((pi / 2 - math.radians(-18), 0, pi)).to_quaternion(), Euler((pi / 2 - math.radians(18), 0, pi)).to_quaternion()
    cam = Cam(lambda t: key(t, [(t0, (2.05, -2.7, 1.95)), (t1, (1.85, -4.4, 1.75), linear)]), lambda t: key(t, [(t0, (1.9, -13, 1.05)), (t1, (2.35, -13, 1.0), linear)]), 33, 1.5, focus=lambda t: key(t, [(t0, (.3, -7.0, 1)), (30.9, (.3, -7.6, 1)), (31.9, (3, -12.4, .6))]), roll=.03)
    def step(t):
        cam(t); shine(A, 1); shine(B, 1); th(MID, (0, -15.42, MID.z), 1); w(mix(-.1, 1.35, soft((t - 30.9) / 1.0)), mix(-.3, 1.4, (t - 31) / 2.4))
        for o, a, ph, r, wob, ax, dur in Q:
            u = (t - a) / dur
            if u <= 0 or u >= 1: o.scale = (1e-4,) * 3; o.location = (0, 1.5 if u <= 0 else -15.5, MID.z); continue
            e = u * .75 + soft(u) * .25; env = math.sin(pi * clamp(u)) ** .7; ang = ph + 2.2 * u
            o.location = (r * env * math.cos(ang), mix(1.40, -15.40, e), MID.z + r * env * .72 * math.sin(ang) + .12 * env); z = min(1, u / .22, (1 - u) / .16); z = soft(z); o.scale = (z, z, z)
            o.rotation_quaternion = Quaternion(ax, (wob * 2.4 + 2.6 * (u - .5)) * env) @ flat_a
    return step

def s_tabs(t0, t1):
    """The light runs through the aisles like through a circuit, and wakes one machine after the other."""
    floor(.10); mist(.006, (80, 90, 14), (0, 14, 6.9), .4); G = []; pics = ['session', 'home', 'office', 'tabs', 'deskpal', 'filesdone', 'termdone']; m = emitter('circuit', GLOW, 5); DX, DY, SPEED = 3.95, 3.85, 25
    for j in range(9):
        for i in range(-5, 6):
            L = watch(machine(f'{i}.{j}', pics[(i * 3 + j * 5) % 7] if (i, j) != (0, 0) else 'tabs', (i * DX, j * DY, 0), throw=1.6, mark=j < 1))
            if (i, j) == (0, 0): G.append((L, None, 0)); continue
            s = 1 if i > 0 or (i == 0 and j % 2) else -1; n = abs(i) if i else 0; front = -1.40 - .085 * (5 - n); z = -.008
            if j == 0: P = [(s * (.12 + .085 * n), -1.10, z), (s * (.12 + .085 * n), front, z, .10), (i * DX, front, z, .10), (i * DX, -1.10, z)]
            else:
                x = s * ((n - .5) * DX + (.05 if n == 1 else 0)) if n else s * (.5 * DX - .05); y = j * DY + .15; edge = i * DX - s * 1.56 if n else s * 1.56
                P = [(s * (.12 + .085 * n), -1.10, z), (s * (.12 + .085 * n), front, z, .10), (x, front, z, .14), (x, y, z, .14), (edge, y, z)]
            way = [(p.x, p.y, z) for p in polygon([(0, 0)] + [(p[0], p[1], p[3] if len(p) > 3 else 0) for p in P], 6)[1:]]; G.append((L, Trace(way, .0095, m), 33.62)); CUES.setdefault('lids', []).append((33.62 + G[-1][1].length / SPEED, i / 5, 1 - j / 10))
    w = Word('Every machine in a tab.', 1.20, (0, -4.2, -.012), base=.85); panel('rim', (0, 44, 10), (0, 14, 0), (46, 1), 1100, spread=90); panel('over', (0, 8, 13), (0, 8, 0), (36, .8), 200)
    cam = Cam(lambda t: key(t, [(t0, (-2.6, -7.6, 2.5)), (t1, (.5, -17.6, 8.8), lambda x: soft(x) * .7 + x * .3)]), lambda t: key(t, [(t0, (.4, 2.5, .2)), (t1, (0, 2.3, .2), soft)]), 32, 1.6, focus=lambda t: key(t, [(t0, (0, 0, .3)), (35, (0, -2.5, .5))]))
    def step(t):
        cam(t); w(mix(-.1, 1.35, soft((t - 35.3) / 1.0)), mix(-.3, 1.4, (t - 35.4) / 2.2))
        for L, tr, a in G:
            if not tr: openness(L, OPEN); shine(L, 1); continue
            d = (t - a) * SPEED; tr(0, d / tr.length); u = (t - a - tr.length / SPEED) * 1.3; openness(L, opening(u)); shine(L, lit(u))
    return step

def beside(lines, size, x=-2.05, z=0):
    return [Word(s, size, (x, .55, -.012 + (len(lines) - 1 - i) * size * .98), 0) for i, s in enumerate(lines)]

def studio():
    floor(.12); panel('rim', (-2.6, 4.6, 2.7), (0, .8, .6), (5, .35), 26, spread=90); panel('over', (-1, .4, 5), (-1, 0, 0), (7, .5), 20); panel('low', (-6, -2, 1.2), (0, 0, .4), (.4, 2.5), 10, (1, .72, .52))

def s_fix(t0, t1):
    """The words lie about in pieces, and the fall runs backwards until they stand again."""
    f = (round(t0 * FPS), round(t1 * FPS)); A = watch(machine('A', 'term', seq=f, pixels=True)); studio(); w = Word('Fix things.', .96, (-4.05, .55, -.012), 6); knob(A['mat'], 'pixels'); rnd = random.Random(12); Q = []; bpy.context.view_layer.update()
    for i, o in enumerate(w.letters):
        m = o.matrix_world.copy(); o.parent = None; o.matrix_world = m; Q.append({'o': o, 'rest': m, 'free': 6, 'v': V((.5 - .17 * i - .6 * rnd.random(), -.4 - 2.6 * rnd.random(), 2.2 + 2.2 * rnd.random())), 'w': V((rnd.random() - .7, (rnd.random() - .5), rnd.random() - .5)).normalized(), 's': 3 + 4 * rnd.random()})
    def held(q, t): u = max(0, t - 1 / FPS); return Matrix.Translation(q['v'] * u) @ Matrix.Translation(q['rest'].to_translation()) @ Matrix.Rotation(q['s'] * u, 4, q['w']) @ q['rest'].to_3x3().to_4x4()
    N = 110; path = physics(Q, held, 0, N)
    cam = Cam(lambda t: key(t, [(t0, tuple(glass(A, 1842, 440, .20) + V((.01, 0, -.02)))), (38.7, tuple(glass(A, 2010, 560, .72) + V((-.02, 0, -.05))), lambda x: into(x, 1.7)), (39.3, (-.70, -9.6, 1.80)), (t1, (-1.0, -9.3, 1.74), linear)]), lambda t: key(t, [(t0, tuple(glass(A, 1842, 428))), (38.7, tuple(glass(A, 1990, 500)), lambda x: into(x, 1.7)), (39.3, (-1.90, .6, .86)), (t1, (-1.93, .6, .86), linear)]), 42, lambda t: key(t, [(38.7, .8), (39.3, 1.8)]), roll=lambda t: key(t, [(38.7, -.045), (39.3, 0)]), unrest=.003)
    def step(t):
        cam(t); shine(A, 1); turn(A['mat'], 'pixels', 1 - soft((t - 38.0) / .8)); s = key(t, [(38.75, float(N)), (39.75, 0.0, lambda x: mix(x, soft(x), .6))]); i = int(s); a = s - i
        for q, p in zip(Q, path): m, n = p[i], p[min(N, i + 1)]; q['o'].location = m.to_translation().lerp(n.to_translation(), a); q['o'].rotation_quaternion = m.to_quaternion().slerp(n.to_quaternion(), a)
        w(2, mix(-.3, 1.4, (t - 39.7) / .8), .16 + .84 * soft((t - 39.62) / .22) + .8 * math.exp(-9 * max(0, t - 39.75)) * (t > 39.75))
    return step

def pointer():
    """Deskpal's arrow, as a thing you could pick up. Its tip is at the origin, it lies in the xy plane."""
    m = mat('pointer', ORANGE, 0, .22, Coat_Weight=1.0, Coat_Roughness=.03, Emission_Color=ORANGE, Emission_Strength=.75); cu = bpy.data.curves.new('pointer', 'CURVE'); cu.dimensions = '2D'; cu.fill_mode = 'BOTH'; sp = cu.splines.new('POLY')
    P = polygon([(0, 0, .07), (1.0, -.36, .10), (.47, -.47, .07), (.36, -1.0, .10)][::-1], 10); sp.points.add(len(P) - 1); sp.use_cyclic_u = True
    for q, p in zip(sp.points, P): q.co = (p.x, p.y, 0, 1)
    cu.extrude = .05; cu.bevel_depth = .045; cu.bevel_resolution = 6; cu.offset = -.045; cu.materials.append(m); o = link(bpy.data.objects.new('pointer', cu)); o.rotation_mode = 'QUATERNION'; return o

def s_pal(t0, t1):
    f = (round(t0 * FPS), round(t1 * FPS)); A = watch(machine('A', 'pal', seq=f, liquid=True)); splash = ripple(A, 361 / 2560, 1 - 609 / 1600); studio(); W = [Word('Deskpal points.', .66, (-4.0, .55, .76), 6), Word('You click.', .66, (-4.0, .55, -.012), 6)]
    W[1].root.location.x -= (W[0].width - W[1].width) / 2 * math.cos(math.radians(6)); W[1].root.location.y -= (W[0].width - W[1].width) / 2 * math.sin(math.radians(6))
    p = moving(pointer(), 'location', 'rotation_quaternion', 'scale'); base = (Matrix.Rotation(-math.radians(OPEN), 3, 'X') @ Matrix.Rotation(pi, 3, 'X')).to_quaternion()
    a, b = (1856, 578), (443, 624)
    def at(t):
        k = key(t, [(42.45, 0.0), (43.62, 1.0, ease)]); off = key(t, [(42.45, .012), (42.85, .24, soft), (43.2, .26, soft), (43.62, .020, lambda x: into(x, 2)), (43.72, .034, soft), (43.9, .018, soft)]); return k, off
    def way(t): k = at(t)[0]; return mix(a[0], b[0], k), mix(a[1], b[1], k) + 120 * math.sin(pi * k)
    def eye(t):
        if t < 42.45: return glass(A, *key(t, [(t0, (2160, 400)), (42.45, (2140, 540), linear)]), key(t, [(t0, 1.02), (42.45, .96, linear)])) + V((.08, 0, 0))
        px, py = way(t - .05); return glass(A, px + key(t, [(42.45, 284), (43.0, 60, soft), (43.7, 117, soft)]), py + key(t, [(42.45, -38), (43.0, 130, soft), (43.7, 96, soft)]), key(t, [(42.45, .96), (43.05, 1.25, soft), (43.75, .74, soft), (44.35, .70, linear)])) + V((.08, 0, 0))
    def see(t):
        if t < 42.45: return glass(A, *key(t, [(t0, (2190, 400)), (42.45, (2160, 520), linear)]))
        px, py = way(t); return glass(A, px + key(t, [(42.45, 304), (43.0, 40, soft), (43.7, 57, soft)]), py + key(t, [(42.45, -58), (43.0, 0, soft), (43.7, 11, soft)]))
    def wide(t, p, w0, w1): k = ease((t - 44.35) / .7); q = V(w0).lerp(V(w1), clamp((t - 45.05) / (t1 - 45.05))); return p(min(t, 44.35)).lerp(q, k)
    cam = Cam(lambda t: wide(t, eye, (-.70, -9.6, 1.80), (-1.0, -9.3, 1.74)), lambda t: wide(t, see, (-1.90, .6, .86), (-1.93, .6, .86)), 42, lambda t: key(t, [(44.35, .9), (45, 1.8)]), roll=lambda t: key(t, [(t0, .04), (42.45, .03, linear), (43.5, -.05), (44.35, -.04, linear), (45, 0)]), unrest=.004)
    def step(t):
        splash(t - 43.62, .011); cam(t); shine(A, 1); k, off = at(t); px, py = mix(a[0], b[0], k), mix(a[1], b[1], k) + 120 * math.sin(pi * k); p.location = glass(A, px, py, off); s = key(t, [(42.38, .0005), (42.45, .018), (42.95, .20, soft), (43.25, .20, linear), (43.66, .034, ease)]); p.scale = (s, s, s)
        fly = math.sin(pi * clamp(k)); p.rotation_quaternion = base @ Quaternion((0, 0, 1), .25 * fly) @ Quaternion((0, 1, 0), -1.0 * fly) @ Quaternion((1, 0, 0), .55 * fly)
        W[0](mix(-.1, 1.35, soft((t - 44.6) / .7)), mix(-.3, 1.4, (t - 44.7) / 1.8)); W[1](mix(-.1, 1.35, soft((t - 45.1) / .6)), mix(-.3, 1.4, (t - 45.2) / 1.4))
    return step

def s_armour(t0, t1):
    floor(.12); mist(.006, (40, 30, 12), (0, 0, 5.9), .4); mat('inside', (.42, .42, .44), 1, .30); w = Word('Encrypted end to end.', 1.02, (0, 1.9, -.012)); th = Thread(r=.020, power=20, head=False); z = 1.28
    over = panel('over', (0, .6, 4.6), (0, 0, z), (22, .35), 150, spread=120); panel('rim', (0, 5, 2.6), (0, 0, z), (22, .5), 130, spread=100); panel('low', (0, -5, .4), (0, 0, z), (20, .25), 26, (1, .6, .4))
    front = panel('front', (0, -8, 5.2), (0, 0, z), (24, 1.6), 1, spread=130); track(front.data, 'energy'); run = moving(panel('run', (0, -3.2, 2.6), (0, 0, z), (1.6, .8), 1, spread=100), 'location'); track(run.data, 'energy')
    # one half of a link of the armour: a turned profile, swept half way round
    R0, R1, LN, b = .105, .165, .292, .010; prof = [(R0, LN / 2 - b), (R0 + b, LN / 2), (R1 - b, LN / 2)] + [(R1 - b + b * math.sin(q), LN / 2 - b + b * math.cos(q)) for q in (pi / 6, pi / 3, pi / 2)]
    prof += [(R1, LN * .30), (R1 - .008, LN * .285), (R1 - .008, LN * .245), (R1, LN * .23)]; prof = prof + [(r, -x) for r, x in prof[::-1]]
    bm = bmesh.new(); N = 28; rows = []
    for i in range(N + 1):
        q = mix(.012, pi - .012, i / N); rows.append([bm.verts.new((x, r * math.cos(q), r * math.sin(q))) for r, x in prof])
    for i in range(N):
        for j in range(len(prof)):
            k = (j + 1) % len(prof); fc = bm.faces.new((rows[i][j], rows[i + 1][j], rows[i + 1][k], rows[i][k])); fc.smooth = True; fc.material_index = 1 if k == 0 or j in (0, len(prof) - 2) else 2 if 5 < j < 9 or 9 < j < 14 and j in (10, 11, 12) else 0
    bm.faces.new(rows[0]); bm.faces.new(rows[-1][::-1]); bmesh.ops.recalc_face_normals(bm, faces=bm.faces); me = bpy.data.meshes.new('link'); bm.to_mesh(me); bm.free()
    for m in ('alu', 'inside', 'cut'): me.materials.append(bpy.data.materials[m]) if bpy.data.materials.get(m) else (materials(), me.materials.append(bpy.data.materials[m]))
    me.set_sharp_from_angle(angle=math.radians(35)); S = []
    for i in range(-36, 37):
        r = empty('link', (i * .300, 0, z)); moving(r, 'rotation_euler'); x = i * .3
        for s in (0, 1): o = link(bpy.data.objects.new('half', me)); o.parent = r; o.rotation_euler = (s * pi, 0, 0); moving(o, 'location', 'rotation_euler'); S.append((o, r, s, x, 46.75 + (x + 2.9) * .245 if x > -2.9 else 46.3 - .01 * i))
    CUES['links'] = [(c, clamp(x / 6, -1, 1), 1) for o, r, s, x, c in S if s == 0]
    cam = Cam(lambda t: key(t, [(t0, (-2.9, -1.75, 1.62)), (48.1, (.75, -1.95, 1.55), lambda x: x * .6 + soft(x) * .4), (49.0, (.25, -13.2, 1.62)), (t1, (-.25, -12.7, 1.55), linear)]), lambda t: key(t, [(t0, (-1.7, 0, z)), (48.1, (2.0, 0, z), lambda x: x * .6 + soft(x) * .4), (49.0, (0, 0, .86)), (t1, (0, 0, .86), linear)]), 45, lambda t: key(t, [(48.1, .9), (48.9, 1.7)]), roll=lambda t: key(t, [(t0, .07), (48.1, .05, linear), (48.9, 0)]))
    [track(o, 'location') for o in w.letters]
    def step(t):
        cam(t); k = soft((t - 48.2) / .7); front.data.energy = 190 * k + .001; run.data.energy = 120 * k + .001; run.location.x = mix(-9, 9, soft((t - 48.9) / 1.5)); th((-11, 0, z), (11, 0, z), 1); w.rise(t, 48.25); w(mix(-.1, 1.35, soft((t - 48.5) / .9)), mix(-.3, 1.4, (t - 48.6) / 2.2))
        for o, r, s, x, c in S:
            k = clamp((t - c + .30) / .30); d = .62 * (1 - into(k, 2.4)) if k < 1 else 0
            g = 1 if s == 0 else -1; o.location = (0, 0, g * d); o.rotation_euler = (s * pi + .5 * d, 0, 0); r.rotation_euler.x = math.radians(45) * soft((t - c - .04) / .16)
    return step

def s_shut(t0, t1):
    A, B, a, b = facing(4.5, 46, 2.4); floor(.12); sp = Spark(.030, 300, 90); mist(.014, (40, 40, 12), (0, 0, 5.9), .4); th = Thread(head=False); m = (a + b) / 2; end = 52.95
    rims = [panel('rim', (0, 7, 3.2), (0, 0, .2), (13, .35), 70, spread=90), panel('over', (0, 1.5, 6), (0, 0, 0), (12, .5), 46)]; [track(r.data, 'energy') for r in rims]; E = [r.data.energy for r in rims]
    for n in ('legend', 'leak'): knob(bpy.data.materials[n], 'level')
    cam = Cam(lambda t: key(t, [(t0, (.8, -16.8, 2.3)), (t1, (0, -12.6, 2.1), soft)]), lambda t: key(t, [(t0, (0, .1, .72)), (t1, (0, .1, 1.15), soft)]), 42, 1.6, focus=lambda t: key(t, [(51.5, (-4, -.4, .5)), (52.3, (0, -1, 1))]))
    def step(t):
        cam(t); u = end - t
        for L in (A, B): openness(L, opening(u)); shine(L, lit(u))
        keylight(lit(u)); k = key(t, [(50.75, 0.0), (51.65, 1.0, lambda x: into(x, 2))]); th(a.lerp(m, k), b.lerp(m, k), 1 - key(t, [(51.62, 0.0), (51.72, 1.0, linear)])); sp(m + V((0, 0, .10 * soft((t - 52) / 1.5))), key(t, [(51.5, 0.0), (51.75, 1.35), (52.2, 1.0)]) * (1 + .06 * math.sin(t * 23)))
        for r, e in zip(rims, E): r.data.energy = e * (1 - soft((t - 52.75) / .65))
    return step

def s_name(t0, t1):
    materials(); mat('tile', (.90, .885, .85), 0, .16, Coat_Weight=1.0, Coat_Roughness=.02); mat('ink', (.012, .011, .009), 0, .20, Coat_Weight=1.0, Coat_Roughness=.03); mat('enamel', (.60, .115, .045), 0, .20, Coat_Weight=1.0, Coat_Roughness=.03)
    root = moving(empty('icon', (0, 0, 1.36)), 'location', 'rotation_euler', 'scale'); s = 1.42; tile = obj('tile', loft(s, s, s * .225, fillet(.16, .045, 8), 20), ['tile'], root); soften(tile); mark = moving(logo(s * .70, .05, .014, ['ink', 'enamel', 'enamel'], root, loc=(0, .01, .158)), 'scale', 'location')
    w = Word('CppDesk', 1.46, (0, 0, -.62 - .3)); q = Word('Free and open source', .36, (0, 0, -1.17 - .09), depth=.03, base=.62, gain=.2); r = Word('Windows and Linux', .36, (0, 0, -1.63 - .09), depth=.03, base=.62, gain=.2); w.root.location.z = -.62; q.root.location.z = -1.17; r.root.location.z = -1.63
    K = [moving(panel('key', (-5, -4, 4.5), (0, 0, 1.3), (1.1, 4.5), 1, spread=140), 'location'), panel('face', (-2.5, -12, 8.5), (0, 0, 1.2), (6, 2.5), 1, spread=90), panel('fill', (5, -5, .5), (0, 0, 1), (.8, 5), 1, (1, .8, .65)), panel('top', (0, 1.5, 5), (0, 0, 1.3), (5, .6), 1)]; E = (150, 260, 30, 90); [track(x.data, 'energy') for x in K]
    m = emitter('ember', (1, .24, .06), 14); ix = list(nodes(m)[0]['Principled BSDF'].inputs).index(nodes(m)[0]['Principled BSDF'].inputs['Emission Strength']); track(m.node_tree, f'nodes["Principled BSDF"].inputs[{ix}].default_value')
    T = marks(s * .70, .222, Matrix.Translation((0, 0, 1.37)) @ Matrix.Rotation(pi / 2, 4, 'X'), .0075, m); sp = Spark(.030, 300, 30); start = V((0, -.25, .45)); when = [(53.95, 54.45), (54.45, 54.75), (54.75, 55.25)]
    cam = Cam(lambda t: (0, mix(-15.6, -14.8, soft((t - t0) / 5.5)), .02), lambda t: (0, 0, .02), 60, 3.2, focus=lambda t: (0, -.1, .2), unrest=.004)
    def step(t):
        cam(t); u = t - 55.2; k = spring(u, 1.1, .72); on = soft(u / .45); root.rotation_euler = (pi / 2, 0, 0); mark.scale = (1, 1, max(.01, spring(u, 1.5, .6))); mark.location.z = .158 if u > 0 else .10; root.location = (0, mix(.9, 0, k) if u < 3 else 0, 1.36); K[0].location.x = key(t, [(55.1, -7.5), (58.0, -2.2, soft)])
        for x, e in zip(K, E): x.data.energy = e * on
        p = start.lerp(T[0].at(0), ease((t - t0) / .45))
        for tr, (a, b) in zip(T, when):
            h = span(t, a, b); tr(0, h)
            if t >= a: p = tr.at(h) + V((0, -.01, 0))
        gone = soft((u - .15) / .7); nodes(m)[0]['Principled BSDF'].inputs[ix].default_value = 14 * (1 + 1.5 * math.exp(-7 * u) * (u > 0)) * (1 - gone); sp(p, 1 - soft((t - 55.25) / .12))
        if gone >= 1: [tr(0, 0) for tr in T]
        w(mix(-.1, 1.35, soft((t - 55.5) / .9)), mix(-.3, 1.5, (t - 55.7) / 3.0)); q(mix(-.1, 1.35, soft((t - 56.3) / .8))); r(mix(-.1, 1.35, soft((t - 56.8) / .8)))
    return step

# name, first second, last second, how much glow, exposure
SHOTS = [(s_edge, 0, 2.5, .08), (s_mark, 2.5, 4.5, .08), (s_keys, 4.5, 6, .11), (s_two, 6, 11, .08), (s_wall, 11, 19, .12), (s_type, 19, 22, .035), (s_run, 22, 26, .08), (s_between, 26, 30, .08),
         (s_files, 30, 33.5, .06), (s_tabs, 33.5, 37.5, .06), (s_fix, 37.5, 40.5, .04), (s_pal, 40.5, 46.5, .04), (s_armour, 46.5, 50.5, .09), (s_shut, 50.5, 53.5, .08), (s_name, 53.5, 59, .06)]
NAMES = [s[0].__name__[2:] for s in SHOTS]
CUTS = (1217, 1218)     # the cut inside s_type, at 20.3: motion blur would mix the two pictures
LENGTH = 59

def build(name, width=3840, height=2160, samples=48):
    fn, t0, t1, bloom = SHOTS[NAMES.index(name)]; clear(); TRACKS.clear(); kit.FONTS.clear(); s = scene(width, height, samples, FPS)
    f0, f1 = round(t0 * FPS), round(t1 * FPS) - 1; step = fn(t0, t1); write_down(step, f0, f1); s.frame_start, s.frame_end = f0, f1; s['bloom'] = bloom; return s

if __name__ == '__main__':
    args = sys.argv[sys.argv.index('--') + 1:]; mode = args.pop(0)
    if mode == 'look':
        import grade
        target = args.pop(0); W, HT, N = 960, 540, 40
        if 'x' in args[0] and ':' not in args[0]: W, HT, N = map(int, args.pop(0).split('x'))
        want = {}
        for a in args: n, t = a.split(':'); want.setdefault(n, []).extend(float(x) for x in t.split(','))
        cells = []
        for n, T in want.items():
            b = time.time(); s = build(n, W, HT, N); print('BUILT', n, round(time.time() - b, 1)); r = s.render.image_settings; r.media_type = 'IMAGE' if hasattr(r, 'media_type') else r.media_type; r.file_format = 'OPEN_EXR'; r.color_mode = 'RGB'; r.color_depth = '16'
            for t in T:
                b = time.time(); f = round(t * FPS); s.frame_set(f); s.render.filepath = os.path.dirname(target) + '/look.exr'; bpy.ops.render.render(write_still=True); note = None
                cells.append(grade.finish(grade.load(s.render.filepath), f, s['bloom'])); print('  ', t, round(time.time() - b, 1))
        cols = 3 if W < 1200 else 2; rows = -(-len(cells) // cols); sheet = np.zeros((rows * (HT + 4), cols * (W + 4), 3), np.uint8)
        for i, c in enumerate(cells): y, x = i // cols * (HT + 4), i % cols * (W + 4); sheet[y:y + HT, x:x + W] = c
        grade.save(target, sheet)
    elif mode == 'render':      # blender -b <shot.blend> -P film.py -- render <folder> <width> <samples> <first> <step>: the frames that are not there yet
        import ctypes; ctypes.windll.kernel32.SetThreadExecutionState(0x80000001) if os.name == 'nt' else None      # the computer stays awake while this runs
        out_, W, N, first, by = args[0], int(args[1]), int(args[2]), int(args[3]), int(args[4]); s = bpy.context.scene; r = s.render; os.makedirs(out_, exist_ok=True)
        p = bpy.context.preferences.addons['cycles'].preferences; p.compute_device_type = 'OPTIX'; p.get_devices()
        for d in p.devices: d.use = d.type == 'OPTIX'
        r.resolution_x, r.resolution_y = W, W * 9 // 16; s.cycles.samples = N; i = r.image_settings; i.media_type = 'IMAGE'; i.file_format = 'OPEN_EXR'; i.color_mode = 'RGB'; i.color_depth = '16'; i.exr_codec = 'DWAA'
        for f in range(s.frame_start, s.frame_end + 1):
            path = f'{out_}/{f:05d}.exr'
            if f % by != first % by or os.path.exists(path): continue
            s.frame_set(f); s.cycles.seed = f; r.use_motion_blur = f not in CUTS; r.filepath = path[:-4] + '.part.exr'; bpy.ops.render.render(write_still=True); os.replace(r.filepath, path)
    elif mode == 'build':
        os.makedirs(TOOLS + '/shots', exist_ok=True)
        import json; json.dump([dict(name=n, first=round(a * FPS), last=round(b * FPS) - 1, bloom=g) for n, (_, a, b, g) in zip(NAMES, SHOTS)], open(TOOLS + '/shots/shots.json', 'w'))
        for n in args or NAMES:
            CUES.clear(); s = build(n); CUES and json.dump(CUES, open(f'{TOOLS}/shots/cue-{n}.json', 'w')); bpy.ops.wm.save_as_mainfile(filepath=f'{TOOLS}/shots/{NAMES.index(n) + 1:02d}-{n}.blend', compress=True); print('BUILT', n, s.frame_start, s.frame_end)
