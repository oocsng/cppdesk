# Everything that is built rather than filmed: the laptop, the letters, the light, the floor.
# One unit is ten centimetres.
import bpy, bmesh, math, os, random
import numpy as np
from mathutils import Vector, Matrix, Quaternion, noise

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
TOOLS = os.environ.get('FILM_TOOLS', 'D:/Blender/film')
INTER = TOOLS + '/inter/extras/ttf/'
ORANGE = (0.56, 0.082, 0.024)          # the app's #C4512D, linear
GLOW = (1.0, 0.20, 0.045)

W, D, H = 3.12, 2.20, 0.112            # the base
HINGE = Vector((0, 1.085, H + 0.004))
GW, GH = 2.96, 1.85                    # the glass that lights up, 16:10
GLASS_Y = -1.085                       # middle of the glass, measured from the hinge

# ---------- small helpers ----------
def clamp(x, a=0.0, b=1.0): return max(a, min(b, x))
def mix(a, b, k): return a + (b - a) * k
def span(t, a, b): return clamp((t - a) / (b - a)) if b > a else float(t >= a)
def smooth(x): x = clamp(x); return x * x * x * (x * (6 * x - 15) + 10)
def out(x, p=4): return 1 - (1 - clamp(x)) ** p
def into(x, p=3): return clamp(x) ** p
def spring(t, f=1.6, d=0.55):
    """From 0 to 1 with a little overshoot; t in seconds since it was let go."""
    if t <= 0: return 0.0
    w = 2 * math.pi * f; wd = w * math.sqrt(1 - d * d)
    return 1 - math.exp(-d * w * t) * (math.cos(wd * t) + d * w / wd * math.sin(wd * t))

def link(ob, coll=None):
    (coll or bpy.context.scene.collection).objects.link(ob); return ob

def empty(name, loc=(0, 0, 0), parent=None, coll=None):
    o = bpy.data.objects.new(name, None); o.location = loc; o.empty_display_size = .1
    if parent: o.parent = parent
    return link(o, coll)

# ---------- materials ----------
def mat(name, color=(0.8, 0.8, 0.8), metal=0.0, rough=0.5, **more):
    m = bpy.data.materials.get(name)
    if m: return m
    m = bpy.data.materials.new(name)
    if not m.node_tree: m.use_nodes = True
    b = m.node_tree.nodes['Principled BSDF']
    b.inputs['Base Color'].default_value = (*color, 1)
    b.inputs['Metallic'].default_value = metal
    b.inputs['Roughness'].default_value = rough
    for k, v in more.items():
        s = b.inputs[k.replace('_', ' ')]
        s.default_value = (*v, 1) if isinstance(v, tuple) and len(v) == 3 and s.type == 'RGBA' else v
    return m

def nodes(m): return m.node_tree.nodes, m.node_tree.links

def grain(m, scale, bump, rough=0.0, detail=2.0):
    """Blasted or moulded surface: a fine bump, and a roughness that is never quite even."""
    N, L = nodes(m); b = N['Principled BSDF']
    c = N.new('ShaderNodeTexCoord'); n = N.new('ShaderNodeTexNoise')
    n.inputs['Scale'].default_value = scale; n.inputs['Detail'].default_value = detail
    L.new(c.outputs['Object'], n.inputs['Vector'])
    if bump:
        p = N.new('ShaderNodeBump'); p.inputs['Strength'].default_value = bump; p.inputs['Distance'].default_value = 0.002
        L.new(n.outputs[0], p.inputs['Height']); L.new(p.outputs[0], b.inputs['Normal'])
    if rough:
        w = N.new('ShaderNodeTexNoise'); w.inputs['Scale'].default_value = 2.3; w.inputs['Detail'].default_value = 5
        L.new(c.outputs['Object'], w.inputs['Vector'])
        r = N.new('ShaderNodeMapRange'); q = b.inputs['Roughness'].default_value
        r.inputs['From Min'].default_value = .3; r.inputs['From Max'].default_value = .7
        r.inputs['To Min'].default_value = max(0, q - rough); r.inputs['To Max'].default_value = q + rough
        L.new(w.outputs[0], r.inputs['Value']); L.new(r.outputs[0], b.inputs['Roughness'])
    return m

def materials():
    grain(mat('alu', (0.19, 0.195, 0.205), 1, 0.34), 620, 0.10, 0.03)
    mat('cut', (0.62, 0.63, 0.65), 1, 0.10)                       # the diamond-cut edge
    mat('mirror', (0.80, 0.80, 0.82), 1, 0.035)                   # the mark on the lid
    grain(mat('black', (0.010, 0.010, 0.011), 0, 0.42), 900, 0.10)
    grain(mat('key', (0.012, 0.012, 0.013), 0, 0.40, Coat_Weight=0.12, Coat_Roughness=0.35), 700, 0.16)
    mat('well', (0.006, 0.006, 0.007), 0.3, 0.45)
    mat('bezel', (0.002, 0.002, 0.002), 0, 0.035, Coat_Weight=1.0, Coat_Roughness=0.01)
    grain(mat('pad', (0.17, 0.175, 0.185), 1, 0.27), 620, 0.05)
    mat('rubber', (0.008, 0.008, 0.008), 0, 0.7)

def emitter(name, color=(1, 1, 1), strength=1.0):
    m = bpy.data.materials.get(name)
    if m: return m
    return mat(name, (0, 0, 0), 0, .4, Emission_Color=color, Emission_Strength=strength)

def value(N, name, v):
    n = N.new('ShaderNodeValue'); n.name = name; n.outputs[0].default_value = v; return n.outputs[0]

def sums(N, L, op, a, b):
    n = N.new('ShaderNodeMath'); n.operation = op
    for i, x in enumerate((a, b)):
        if x is None: continue
        if isinstance(x, (int, float)): n.inputs[i].default_value = x
        else: L.new(x, n.inputs[i])
    return n.outputs[0]

def ramp(N, L, x, a, b):
    n = N.new('ShaderNodeMapRange'); n.interpolation_type = 'SMOOTHSTEP'; n.inputs['From Min'].default_value = a; n.inputs['From Max'].default_value = b
    L.new(x, n.inputs['Value']); return n.outputs[0]

def waking(name, strength):
    """Key light that comes on from left to right as 'wave' goes by, orange at the front of the wave."""
    m = mat(name, (0, 0, 0), 0, .4); N, L = nodes(m); b = N['Principled BSDF']
    g = N.new('ShaderNodeNewGeometry'); s = N.new('ShaderNodeSeparateXYZ'); L.new(g.outputs['Position'], s.inputs[0])
    d = sums(N, L, 'SUBTRACT', value(N, 'wave', 99), s.outputs[0]); on = ramp(N, L, d, 0, .25); front = ramp(N, L, d, .9, 0)
    c = N.new('ShaderNodeMix'); c.data_type = 'RGBA'; L.new(front, c.inputs[0]); c.inputs[6].default_value = (1, .93, .86, 1); c.inputs[7].default_value = (1, .25, .06, 1); L.new(c.outputs[2], b.inputs['Emission Color'])
    k = sums(N, L, 'MULTIPLY', on, sums(N, L, 'ADD', sums(N, L, 'MULTIPLY', front, 2.5), 1))
    L.new(sums(N, L, 'MULTIPLY', k, value(N, 'level', strength)), b.inputs['Emission Strength']); m['strength'] = strength; return m

def keylight(k, wave=99):
    for n in ('legend', 'leak'):
        m = bpy.data.materials[n]; m.node_tree.nodes['level'].outputs[0].default_value = m['strength'] * k; m.node_tree.nodes['wave'].outputs[0].default_value = wave

def glowing(name, base=.5, gain=.6, color=(1, 1, 1)):
    """The face of a word: it comes on from left to right ('show' 0 to 1.3) and a gleam ('gleam') runs along it."""
    m = mat(name, (.72, .72, .74), 1, .24); N, L = nodes(m); b = N['Principled BSDF']
    a = N.new('ShaderNodeAttribute'); a.attribute_name = 'along'; x = a.outputs['Fac']
    on = ramp(N, L, sums(N, L, 'SUBTRACT', value(N, 'show', 0), x), 0, .24)
    band = ramp(N, L, sums(N, L, 'ABSOLUTE', sums(N, L, 'SUBTRACT', x, value(N, 'gleam', -9)), None), .30, 0)
    e = sums(N, L, 'MULTIPLY', on, sums(N, L, 'ADD', sums(N, L, 'MULTIPLY', band, gain), base))
    b.inputs['Emission Color'].default_value = (*color, 1); L.new(sums(N, L, 'MULTIPLY', e, value(N, 'level', 1)), b.inputs['Emission Strength']); return m

# ---------- shapes ----------
def rr(w, d, r, n=10, e=2.35):
    """A rounded rectangle whose corners ease in and out of the straight, counter-clockwise."""
    r = max(1e-5, min(r, w / 2, d / 2)); P = []
    for cx, cy, a0 in ((1, 1, 0), (-1, 1, 1), (-1, -1, 2), (1, -1, 3)):
        for i in range(n + 1):
            a = (a0 + i / n) * math.pi / 2; c, s = math.cos(a), math.sin(a)
            P.append((cx * (w / 2 - r) + r * math.copysign(abs(c) ** (2 / e), c), cy * (d / 2 - r) + r * math.copysign(abs(s) ** (2 / e), s)))
    return P

def loft(w, d, r, rings, n=10, cap=(0, 0), at=(0, 0)):
    """Stacks rounded rectangles. rings: (inset, z, material of the band above it)."""
    bm = bmesh.new(); last = None
    for i, (ins, z, m) in enumerate(rings):
        V = [bm.verts.new((x + at[0], y + at[1], z)) for x, y in rr(w - 2 * ins, d - 2 * ins, r - ins, n)]
        k = len(V)
        if last:
            for j in range(k):
                f = bm.faces.new((last[j], last[(j + 1) % k], V[(j + 1) % k], V[j])); f.smooth = True; f.material_index = lm
        else:
            f = bm.faces.new(V[::-1]); f.material_index = cap[0]
        last, lm = V, m
    f = bm.faces.new(last); f.material_index = cap[1]
    return bm

def fillet(h, b, k=6, m=0, edge=None, z=0.0, low=None):
    """The rings of a plate of height h with its edges rounded by b (edge: material of the top round)."""
    low = b if low is None else low; R = []
    for i in range(k + 1):
        a = i / k * math.pi / 2; R.append((low * (1 - math.sin(a)), z + low * (1 - math.cos(a)), m))
    for i in range(k + 1):
        a = i / k * math.pi / 2; R.append((b * (1 - math.cos(a)), z + h - b * (1 - math.sin(a)), m if edge is None or i == k else edge))
    return R

def obj(name, bm, mats, parent=None, coll=None, loc=(0, 0, 0)):
    me = bpy.data.meshes.new(name); bm.to_mesh(me); bm.free()
    for m in mats: me.materials.append(bpy.data.materials[m] if isinstance(m, str) else m)
    o = bpy.data.objects.new(name, me); o.location = loc
    if parent: o.parent = parent
    return link(o, coll)

def join(bms):
    a = bmesh.new()
    for b in bms:
        me = bpy.data.meshes.new('t'); b.to_mesh(me); b.free(); a.from_mesh(me); bpy.data.meshes.remove(me)
    return a

def flat(o):
    """Level faces stay level; only the rounds are shaded as rounds."""
    for f in o.data.polygons: f.use_smooth = abs(f.normal.z) < .9995

def soften(o, angle=35):
    o.data.shade_smooth(); o.data.set_sharp_from_angle(angle=math.radians(angle)); flat(o); return o

def bake(o):
    """Applies the modifiers."""
    me = bpy.data.meshes.new_from_object(o.evaluated_get(bpy.context.evaluated_depsgraph_get()))
    o.modifiers.clear(); old = o.data; o.data = me; bpy.data.meshes.remove(old); return o

def cut(o, cutters):
    for c in cutters:
        m = o.modifiers.new('cut', 'BOOLEAN'); m.operation = 'DIFFERENCE'; m.solver = 'EXACT'; m.object = c
        if hasattr(m, 'material_mode'): m.material_mode = 'TRANSFER'
    bpy.context.view_layer.update(); bake(o)
    for c in cutters: bpy.data.objects.remove(c)
    return o

def polygon(points, n=8):
    """Points are (x, y) or (x, y, radius); returns the outline with those corners rounded."""
    P = [(Vector(p[:2]), p[2] if len(p) > 2 else 0) for p in points]; O = []
    for i, (p, r) in enumerate(P):
        if not r: O.append(p); continue
        a = (P[i - 1][0] - p).normalized(); b = (P[(i + 1) % len(P)][0] - p).normalized()
        t = r / math.tan(a.angle(b) / 2); c = p + (a + b).normalized() * (r / math.sin(a.angle(b) / 2))
        s, e = p + a * t - c, p + b * t - c; w = s.angle_signed(e)
        for k in range(n + 1): O.append(c + Matrix.Rotation(-w * k / n, 2) @ s)
    return O

LOGO = {'black': [(810, 145), (810, 75, 55), (62, 75, 55), (62, 625, 55), (358, 625), (337, 690), (265, 708), (265, 745), (608, 745), (608, 708), (537, 690), (516, 625), (634, 625), (634, 556), (130, 556), (130, 145)],
 'orange': [(687, 387), (687, 196, 55), (1437, 196, 55), (1437, 746, 55), (1141, 746), (1162, 812), (1233, 828), (1233, 868), (890, 868), (890, 828), (961, 812), (982, 746), (687, 746, 55), (687, 556), (755, 556), (755, 677), (1368, 677), (1368, 266), (755, 266), (755, 387)],
 'arrow': [(523, 440), (860, 440), (799, 379), (840, 338), (973, 471), (840, 606), (799, 565), (860, 503), (523, 503)]}

def logo(width, thick, bevel, mats, parent=None, coll=None, loc=(0, 0, 0)):
    """The mark as solid metal, standing on the xy plane. mats: black, orange, arrow."""
    s = width / 1375; root = empty('mark', loc, parent, coll); parts = []
    for (k, pts), m in zip(LOGO.items(), mats):
        cu = bpy.data.curves.new('mark ' + k, 'CURVE'); cu.dimensions = '2D'; cu.fill_mode = 'BOTH'
        sp = cu.splines.new('POLY'); P = polygon(pts); sp.points.add(len(P) - 1); sp.use_cyclic_u = True
        for q, p in zip(sp.points, P): q.co = ((p.x - 749.5) * s, (471.5 - p.y) * s, 0, 1)
        cu.extrude = max(0, thick / 2 - bevel); cu.bevel_depth = bevel; cu.bevel_resolution = 3; cu.offset = -bevel
        o = link(bpy.data.objects.new('mark ' + k, cu), coll); o.parent = root; o.location.z = thick / 2
        cu.materials.append(bpy.data.materials[m] if isinstance(m, str) else m); parts.append(o)
    root['parts'] = [p.name for p in parts]
    return root

FONTS = {}
def font(weight='SemiBold', family='InterDisplay'):
    p = f'{INTER}{family}-{weight}.ttf'
    if p not in FONTS or FONTS[p].name not in bpy.data.fonts: FONTS[p] = bpy.data.fonts.load(p)
    return FONTS[p]

def text(s, size=1.0, extrude=0.0, bevel=0.0, weight='SemiBold', align='CENTER', family='InterDisplay', tight=0.97, res=10, offset=True):
    cu = bpy.data.curves.new('text ' + s, 'FONT'); cu.body = s; cu.font = font(weight, family); cu.size = size
    cu.align_x = align; cu.space_character = tight; cu.extrude = extrude; cu.bevel_depth = bevel; cu.bevel_resolution = 3
    if offset: cu.offset = -bevel
    cu.resolution_u = res
    return cu

def letters(s, size, depth, bevel, mats, parent=None, coll=None, weight='SemiBold', tight=0.97):
    """Each letter a solid of its own, standing up in the xz plane, feet at z = 0, facing -y.
    Returns [(object, x of its middle)]. mats: face and side."""
    dg = bpy.context.evaluated_depsgraph_get(); O = []
    def width(a):
        c = text(a, size, 0, 0, weight, 'LEFT', tight=tight); o = link(bpy.data.objects.new('m', c)); bpy.context.view_layer.update()
        w = max((v[0] for v in o.bound_box), default=0) if a else 0; lo = min((v[0] for v in o.bound_box), default=0)
        bpy.data.objects.remove(o); bpy.data.curves.remove(c); return lo, w
    total = width(s)[1]
    for i, ch in enumerate(s):
        if ch == ' ': continue
        c = text(ch, size, depth / 2 - bevel, bevel, weight, 'LEFT', tight=tight); o = link(bpy.data.objects.new('l ' + ch, c)); bpy.context.view_layer.update()
        me = bpy.data.meshes.new_from_object(o.evaluated_get(bpy.context.evaluated_depsgraph_get()))
        bpy.data.objects.remove(o); bpy.data.curves.remove(c)
        x1 = width(s[:i + 1])[1]; xs = [v.co.x for v in me.vertices]; x0 = x1 - max(xs) - total / 2
        cx = (max(xs) + min(xs)) / 2
        ys = [v.co.y for v in me.vertices]; cy = (max(ys) + min(ys)) / 2
        me.transform(Matrix.Rotation(math.pi / 2, 4, 'X') @ Matrix.Translation((-cx, -cy, 0)))
        at = me.attributes.new('along', 'FLOAT', 'POINT'); at.data.foreach_set('value', [(v.co.x + x0 + cx) / total + .5 for v in me.vertices])
        me.materials.clear()
        for m in mats: me.materials.append(bpy.data.materials[m] if isinstance(m, str) else m)
        for f in me.polygons:
            f.material_index = 0 if (len(mats) == 1 or f.normal.y < -0.98) else 1; f.use_smooth = abs(f.normal.y) < .98
        try: me.set_sharp_from_angle(angle=math.radians(32))
        except Exception: pass
        o = link(bpy.data.objects.new('letter ' + ch, me), coll); o.location = (x0 + cx, 0, cy)
        if parent: o.parent = parent
        O.append(o)
    return O, total

# ---------- the laptop ----------
ROWS = [
 [('esc', 1.5)] + [('F%d' % i, 1) for i in range(1, 13)] + [('', 1)],
 [(c, 1) for c in '`1234567890-='] + [('delete', 1.5)],
 [('tab', 1.5)] + [(c, 1) for c in 'QWERTYUIOP[]'] + [('\\', 1)],
 [('caps', 1.75)] + [(c, 1) for c in "ASDFGHJKL;'"] + [('enter', 1.75)],
 [('shift', 2.25)] + [(c, 1) for c in 'ZXCVBNM,./'] + [('shift', 2.25)],
 [('ctrl', 1), ('fn', 1), ('alt', 1), ('ctrl', 1.25), ('', 5), ('ctrl', 1.25), ('alt', 1), ('\u2190', 1), ('\u2191\u2193', 1), ('\u2192', 1)]]
U, CAP = 0.187, 0.168
KB_Y = 0.300                            # middle of the keyboard
KW, KD = 14.5 * U, 6 * U

def keyspots():
    for r, row in enumerate(ROWS):
        x = -KW / 2; y = KB_Y + KD / 2 - (r + .5) * U
        for name, w in row:
            if name == '\u2191\u2193':
                yield '\u2191', x + U / 2, y + U / 4, U, U / 2, r; yield '\u2193', x + U / 2, y - U / 4, U, U / 2, r
            else: yield name, x + w * U / 2, y, w * U, U, r
            x += w * U

def laptop(name='A', screen=None, strength=3.0, movable='', mark=True, liquid=False, pixels=False):
    """Returns a dict: root, lid (rotate x by -open), keys that can move, screen material, and its light."""
    coll = bpy.data.collections.new('laptop ' + name); bpy.context.scene.collection.children.link(coll)
    root = empty('laptop ' + name, coll=coll)
    first = bpy.data.objects.get('proto base')
    if not first:
        materials()
        # the base: one block of aluminium with a cut edge, then everything is milled out of it
        R = fillet(H, 0.010, 6, 0, None, low=0.045)
        b = obj('proto base', loft(W, D, 0.155, R, 16), ['alu', 'cut', 'well', 'black'])
        C = [obj('c', loft(KW + .045, KD + .045, 0.040, [(0, H - .030, 0), (0, H + .05, 0)], 8, at=(0, KB_Y)), ['well'])]
        C.append(obj('c', loft(1.30, 0.80, 0.045, [(0, H - .012, 0), (0, H + .05, 0)], 8, at=(0, -0.695)), ['well']))
        C.append(obj('c', join([loft(.46, .11, .05, [(.012, H - .022, 0), (0, H - .010, 0), (0, H + .05, 0)], 8, at=(0, -D / 2))]), ['cut']))
        holes = []
        for s in (-1, 1):
            for i in range(5):
                for j in range(46 - (i % 2)):
                    holes.append(loft(.0125, .0125, .00625, [(0, H - .02, 0), (0, H + .05, 0)], 2, at=(s * (KW / 2 + .060 + i * .0205), KB_Y + KD / 2 - .04 - (j + (i % 2) / 2) * .0232)))
        C.append(obj('c', join(holes), ['well']))
        ports = []
        for s in (-1, 1):
            for j in range(2 if s < 0 else 1):
                q = loft(.030, .090, .0149, [(0, -.06, 0), (0, .06, 0)], 6); q.transform(Matrix.Translation((s * W / 2, .62 - j * .19, H * .56)) @ Matrix.Rotation(math.pi / 2, 4, 'Y')); ports.append(q)
        C.append(obj('c', join(ports), ['well']))
        cut(b, C)
        v = b.modifiers.new('v', 'BEVEL'); v.width = .0028; v.segments = 2; v.limit_method = 'ANGLE'; v.angle_limit = math.radians(50); v.use_clamp_overlap = True; v.material = 1
        bpy.context.view_layer.update(); bake(b)
        soften(b)
        # keycaps, and the letters lit from below
        caps = {}
        for k, x, y, w, d, r in keyspots():
            m = loft(w - U + CAP, d - U + CAP, .020, fillet(.030, .0055, 4, low=.002), 5, at=(x, y)); caps[(k, r, x)] = m
        keep = {k: m for k, m in caps.items() if k[0] and k[0] in movable}
        q = obj('proto keys', join([m for k, m in caps.items() if k not in keep]), ['key'], loc=(0, 0, H - .020))
        soften(q)
        leg = waking('legend', 1.6); L = {}
        for k, x, y, w, d, r in keyspots():
            if not k: continue
            one = len(k) == 1; sz = .062 if one else .034
            cu = text(k, sz, weight='Medium', family='Inter', tight=1, res=4); cu.align_y = 'CENTER'
            o = link(bpy.data.objects.new('leg', cu)); o.location = (x if one else x, y, H + .0104)
            bpy.context.view_layer.update(); me = bpy.data.meshes.new_from_object(o.evaluated_get(bpy.context.evaluated_depsgraph_get())); me.transform(o.matrix_world)
            bpy.data.objects.remove(o); L[(k, r, x)] = me
        def merged(name, meshes):
            bm = bmesh.new(); [bm.from_mesh(m) for m in meshes]; return obj(name, bm, [leg])
        merged('proto legends', [m for k, m in L.items() if k not in keep])
        for k, m in keep.items():
            o = obj('proto key ' + k[0], m, ['key'], loc=(0, 0, H - .020)); soften(o)
            g = merged('proto legend ' + k[0], [L[k]]); g.parent = o; g.location.z = -(H - .020)
        # light that leaks out round the caps
        obj('proto leak', loft(KW + .02, KD + .02, .03, [(0, H - .0292, 0), (.0001, H - .0290, 0)], 4, at=(0, KB_Y)), [waking('leak', .10)])
        o = obj('proto pad', loft(1.292, .792, .041, fillet(.0105, .0022, 3, 0, 1, low=.0005), 8, at=(0, -0.695)), ['pad', 'cut'], loc=(0, 0, H - .0112))
        flat(o)
        # feet
        obj('proto feet', join([loft(.20, .20, .0999, fillet(.02, .006, 3, z=-.018), 8, at=(x, y)) for x in (-1.3, 1.3) for y in (-.85, .8)]), ['rubber'])
        # the hinge
        c = loft(.074, .074, .0369, fillet(2.42, .004, 2, z=-1.21), 8); c.transform(Matrix.Rotation(math.pi / 2, 4, 'Y')); o = obj('proto hinge', c, ['black'], loc=(0, HINGE.y + .004, HINGE.z - .006)); soften(o)
        # the lid, shut: outside up
        LD = 2.185
        R = [(.0022, .003, 1), (0, .0052, 0)] + [(0, .030, 0)] + [(.020 * (1 - math.cos(a)), .030 + .0185 * math.sin(a), 0) for a in [i / 8 * math.pi / 2 for i in range(1, 9)]]
        o = obj('proto lid', loft(W, LD, .155, R, 16, at=(0, -LD / 2 + .004)), ['alu', 'cut']); flat(o)
        o = obj('proto bezel', loft(W - .012, LD - .012, .149, [(.0015, .0012, 0), (0, .0030, 0)], 16, at=(0, -LD / 2 + .004)), ['bezel'])
    keys = {}
    for o in [x for x in bpy.data.objects if x.name.startswith('proto ')]:
        o.hide_render = True
        if o.name == 'proto lid' or o.name == 'proto bezel' or o.name.startswith('proto legend '): continue
        c = link(bpy.data.objects.new(o.name.replace('proto', name), o.data), coll); c.parent = root; c.location = o.location
        if o.name.startswith('proto key '):
            keys[o.name[10:]] = c
            g = bpy.data.objects['proto legend ' + o.name[10:]]; h = link(bpy.data.objects.new(name + ' legend', g.data), coll); h.parent = c; h.location = g.location
    lid = empty(name + ' lid', HINGE, root, coll)
    for n in ('lid', 'bezel'):
        o = bpy.data.objects['proto ' + n]
        c = link(bpy.data.objects.new(f'{name} {n}', o.data), coll); c.parent = lid
        if n == 'bezel': spare(c)
    if mark: logo(.44, .0016, .0005, ['mirror'] * 3, lid, coll, (0, GLASS_Y, .0484))
    # the picture
    bm = bmesh.new(); uv = bm.loops.layers.uv.new('UVMap')
    f = bm.faces.new([bm.verts.new((x, y + GLASS_Y, .0008)) for x, y in rr(GW, GH, .05, 8)][::-1])
    for l in f.loops: l[uv].uv = (l.vert.co.x / GW + .5, .5 - (l.vert.co.y - GLASS_Y) / GH)
    sm = bpy.data.materials.new('screen ' + name)
    if not sm.node_tree: sm.use_nodes = True
    N, LK = nodes(sm); b = N['Principled BSDF']; b.inputs['Base Color'].default_value = (.002, .002, .002, 1); b.inputs['Roughness'].default_value = .05
    im = N.new('ShaderNodeTexImage'); im.name = 'picture'; im.interpolation = 'Cubic'; im.extension = 'EXTEND'
    if liquid:                                                   # the glass gives way like water where something touches it
        c = N.new('ShaderNodeTexCoord'); x = N.new('ShaderNodeSeparateXYZ'); LK.new(c.outputs['UV'], x.inputs[0])
        dx = sums(N, LK, 'MULTIPLY', sums(N, LK, 'SUBTRACT', x.outputs[0], value(N, 'hit x', .5)), GW); dy = sums(N, LK, 'MULTIPLY', sums(N, LK, 'SUBTRACT', x.outputs[1], value(N, 'hit y', .5)), GH)
        d = sums(N, LK, 'SQRT', sums(N, LK, 'ADD', sums(N, LK, 'MULTIPLY', dx, dx), sums(N, LK, 'MULTIPLY', dy, dy)), None); tau = value(N, 'since', 0)
        away = sums(N, LK, 'DIVIDE', sums(N, LK, 'SUBTRACT', d, sums(N, LK, 'MULTIPLY', tau, 1.15)), .20)
        w = sums(N, LK, 'MULTIPLY', sums(N, LK, 'SINE', sums(N, LK, 'MULTIPLY', away, 5.2), None), sums(N, LK, 'EXPONENT', sums(N, LK, 'MULTIPLY', sums(N, LK, 'MULTIPLY', away, away), -1), None))
        w = sums(N, LK, 'MULTIPLY', w, value(N, 'ripple', 0)); safe = sums(N, LK, 'MAXIMUM', d, .002)
        u2 = sums(N, LK, 'ADD', x.outputs[0], sums(N, LK, 'MULTIPLY', sums(N, LK, 'DIVIDE', dx, safe), w)); v2 = sums(N, LK, 'ADD', x.outputs[1], sums(N, LK, 'MULTIPLY', sums(N, LK, 'DIVIDE', dy, safe), w))
        j = N.new('ShaderNodeCombineXYZ'); LK.new(u2, j.inputs[0]); LK.new(v2, j.inputs[1]); LK.new(j.outputs[0], im.inputs['Vector'])
        p = N.new('ShaderNodeBump'); p.inputs['Distance'].default_value = 1.6; LK.new(w, p.inputs['Height']); LK.new(p.outputs[0], b.inputs['Normal'])
    colour = im.outputs[0]
    if pixels:                                                   # close enough, a screen is red, green and blue bars
        im.interpolation = 'Closest'; c = N.new('ShaderNodeTexCoord'); x = N.new('ShaderNodeSeparateXYZ'); LK.new(c.outputs['UV'], x.inputs[0])
        fx = sums(N, LK, 'FRACT', sums(N, LK, 'MULTIPLY', x.outputs[0], 2560), None); fy = sums(N, LK, 'FRACT', sums(N, LK, 'MULTIPLY', x.outputs[1], 1600), None)
        def bar(q, a, z): return sums(N, LK, 'MULTIPLY', sums(N, LK, 'GREATER_THAN', q, a), sums(N, LK, 'LESS_THAN', q, z))
        j = N.new('ShaderNodeCombineColor'); row = sums(N, LK, 'MULTIPLY', bar(fy, .07, .93), 1 / (.86 * .27))
        for k in range(3): LK.new(sums(N, LK, 'MULTIPLY', bar(fx, k / 3 + .03, k / 3 + .30), row), j.inputs[k])
        m = N.new('ShaderNodeMix'); m.data_type = 'RGBA'; m.blend_type = 'MULTIPLY'; m.clamp_factor = True; LK.new(value(N, 'pixels', 1), m.inputs[0]); LK.new(im.outputs[0], m.inputs[6]); LK.new(j.outputs[0], m.inputs[7]); colour = m.outputs[2]
    LK.new(colour, b.inputs['Emission Color']); b.inputs['Emission Strength'].default_value = strength
    s = obj(name + ' screen', bm, [sm], lid, coll)
    s.visible_diffuse = False; s.visible_volume_scatter = False; spare(s)
    li = bpy.data.lights.new(name + ' light', 'AREA'); li.shape = 'RECTANGLE'; li.size = GW * .97; li.size_y = GH * .97
    lo = link(bpy.data.objects.new(name + ' light', li), coll); lo.parent = lid; lo.location = (0, GLASS_Y, -.004); lo.visible_camera = False; lo.visible_glossy = False
    L = {'root': root, 'lid': lid, 'keys': keys, 'screen': s, 'mat': sm, 'light': lo, 'coll': coll, 'name': name, 'strength': strength}
    if screen: picture(L, screen)
    return L

def shine(L, k):
    """Sets how bright the picture is, and the light that it throws, together."""
    L['mat'].node_tree.nodes['Principled BSDF'].inputs['Emission Strength'].default_value = L['strength'] * k
    c = L.get('color', (1, 1, 1)); L['light'].data.color = c
    L['light'].data.energy = L['strength'] * k * L.get('throw', 1) * math.pi * GW * GH * .97 ** 2

def picture(L, path, frames=0, start=1):
    im = bpy.data.images.load(path, check_existing=True); im.colorspace_settings.name = 'sRGB'
    n = L['mat'].node_tree.nodes['picture']; n.image = im
    if frames:
        im.source = 'SEQUENCE'; n.image_user.frame_duration = frames; n.image_user.frame_start = start; n.image_user.use_auto_refresh = True; n.image_user.use_cyclic = False
    else:
        small = im.copy(); small.scale(32, 20); p = np.array(small.pixels[:]).reshape(-1, 4)[:, :3]; bpy.data.images.remove(small)
        p = np.where(p <= .04045, p / 12.92, ((p + .055) / 1.055) ** 2.4); L['color'] = tuple(float(x) for x in p.mean(0))
    shine(L, 1)

def openness(L, deg): L['lid'].rotation_euler = (-math.radians(deg), 0, 0)

# ---------- the room ----------
def floor(rough=0.16, color=(0.0045, 0.0045, 0.005), size=400):
    """Black glass. Its reflection ends where it should: the usual one has a long faint tail, which a renderer turns into noise."""
    m = mat('floor', color, 0, 1, Specular_IOR_Level=0); N, L = nodes(m); g = N.new('ShaderNodeBsdfAnisotropic'); g.distribution = 'BECKMANN'; g.inputs['Color'].default_value = (1, 1, 1, 1); g.inputs['Roughness'].default_value = rough * 1.15
    f = N.new('ShaderNodeFresnel'); f.inputs[0].default_value = 1.5; x = N.new('ShaderNodeMixShader')
    L.new(f.outputs[0], x.inputs[0]); L.new(N['Principled BSDF'].outputs[0], x.inputs[1]); L.new(g.outputs[0], x.inputs[2]); L.new(x.outputs[0], N['Material Output'].inputs['Surface'])
    bm = bmesh.new(); bmesh.ops.create_grid(bm, x_segments=1, y_segments=1, size=size / 2); o = obj('floor', bm, [m], loc=(0, 0, -.018))
    spare(o); return o

def mist(density=0.02, size=(60, 60, 20), at=(0, 0, 9.9), g=0.35):
    bm = bmesh.new(); bmesh.ops.create_cube(bm, size=1); m = bpy.data.materials.new('mist')
    if not m.node_tree: m.use_nodes = True
    N, L = nodes(m); N.remove(N['Principled BSDF']); s = N.new('ShaderNodeVolumeScatter'); s.inputs['Density'].default_value = density; s.inputs['Anisotropy'].default_value = g; s.name = 'scatter'
    L.new(s.outputs[0], N['Material Output'].inputs['Volume']); o = obj('mist', bm, [m], loc=at); o.scale = size; return o

def dry():
    """The studio lights leave the floor and the glass alone, or those would mirror them."""
    return bpy.data.collections.get('dry') or bpy.data.collections.new('dry')

def spare(o):
    c = dry(); c.objects.link(o)
    for x in c.collection_objects: x.light_linking.link_state = 'EXCLUDE'

def panel(name, loc, aim, size, energy, color=(1, 1, 1), spread=180, seen=True, diffuse=True, fog=False):
    """A studio softbox."""
    l = bpy.data.lights.new(name, 'AREA'); l.shape = 'RECTANGLE'; l.size, l.size_y = size; l.energy = energy; l.color = color; l.spread = math.radians(spread)
    o = link(bpy.data.objects.new(name, l)); o.location = loc; o.rotation_euler = (Vector(aim) - Vector(loc)).to_track_quat('-Z', 'Y').to_euler()
    o.visible_camera = False; o.visible_glossy = seen; o.visible_diffuse = diffuse; o.visible_volume_scatter = fog; o.light_linking.receiver_collection = dry(); return o

def camera(loc, aim, lens=50, focus=None, fstop=2.8, roll=0.0):
    c = bpy.data.cameras.new('camera'); o = link(bpy.data.objects.new('camera', c)); bpy.context.scene.camera = o
    o.rotation_mode = 'QUATERNION'; look(o, loc, aim, roll); c.lens = lens; c.sensor_width = 36; c.clip_start = .005; c.clip_end = 500
    c.dof.use_dof = True; c.dof.aperture_fstop = fstop; c.dof.aperture_blades = 0
    c.dof.focus_distance = focus if focus else (Vector(aim) - Vector(loc)).length
    return o

def look(o, loc, aim, roll=0.0):
    loc, aim = Vector(loc), Vector(aim); o.location = loc
    o.rotation_quaternion = (aim - loc).to_track_quat('-Z', 'Y') @ Quaternion((0, 0, 1), roll)

def scene(width=1920, height=1080, samples=128, fps=60):
    s = bpy.context.scene; s.render.engine = 'CYCLES'
    p = bpy.context.preferences.addons['cycles'].preferences; p.compute_device_type = 'OPTIX'; p.get_devices()
    for d in p.devices: d.use = d.type == 'OPTIX'
    c = s.cycles; c.device = 'GPU'; c.samples = samples; c.use_adaptive_sampling = True; c.adaptive_threshold = .01; c.adaptive_min_samples = 24      # with fewer, a speck of moving dust has ragged edges
    c.use_denoising = True; c.denoiser = 'OPENIMAGEDENOISE'; c.denoising_use_gpu = True; c.denoising_input_passes = 'RGB_ALBEDO_NORMAL'; c.denoising_prefilter = 'ACCURATE'; c.denoising_quality = 'HIGH'
    c.max_bounces = 8; c.diffuse_bounces = 2; c.glossy_bounces = 5; c.transmission_bounces = 8; c.volume_bounces = 0; c.transparent_max_bounces = 8
    c.sample_clamp_indirect = 6; c.sample_clamp_direct = 0; c.caustics_reflective = False; c.caustics_refractive = False; c.blur_glossy = .3; c.light_sampling_threshold = .005
    r = s.render; r.resolution_x, r.resolution_y, r.resolution_percentage = width, height, 100; r.fps = fps; r.use_persistent_data = True; r.film_transparent = False; r.threads_mode = 'AUTO'
    r.use_motion_blur = True; r.motion_blur_shutter = 1; c = r.motion_blur_shutter_curve; P = c.curves[0].points; [P.remove(P[1]) for _ in range(len(P) - 2)]; P[0].location = (0, 0); P[1].location = (1, 0); P.new(.25, .6); P.new(.5, 1); P.new(.75, .6); c.update()      # it opens and closes softly
    r.use_compositing = False; r.use_sequencer = False
    w = bpy.data.worlds.new('black'); s.world = w
    if not w.node_tree: w.use_nodes = True
    w.node_tree.nodes['Background'].inputs[0].default_value = (0, 0, 0, 1)
    s.view_settings.view_transform = 'AgX'; s.view_settings.look = 'AgX - Medium High Contrast'; s.render.dither_intensity = 1
    return s

def clear():
    bpy.ops.wm.read_factory_settings(use_empty=True)
