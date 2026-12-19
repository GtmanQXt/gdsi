#!/usr/bin/env python3
"""GDSi packer: Godot scene JSON (tools/godot/export_scene.gd) -> .gsc binary for the DS / DSi.

    python3 tools/pack.py <scene.json> <out.gsc> [--tex-max 128] [--tri-budget 1800]

What it does for the old hardware:
  * positions, rotations, scales and animation keys become 20.12 fixed point (the ARM9 has no FPU)
  * each mesh surface is compiled to a packed GX display list (BEGIN_VTXS / TEXCOORD / NORMAL /
    VTX_16), ready to DMA into the geometry FIFO with glCallList()
  * meshes are simplified (meshoptimizer, if installed) until the scene fits the polygon budget:
    the DS 3D engine holds at most 2048 polygons / 6144 vertices per frame
  * textures are resized to a power of two (max --tex-max) and converted to the DS formats:
    256-colour palette, palette with colour 0 transparent, or A3I5 for translucency
  * colour: Godot lights in linear space, then tonemaps and encodes to sRGB; the DS multiplies sRGB
    colours. Its per-vertex lighting is linear in N.L (emission + diffuse * N.L), so for each material
    the emission and diffuse are fitted to Godot's real curve sRGB(tonemap(albedo * (ambient + sun * N.L)))
    (see fit_lighting). Ambient goes into the emission: the DS has no global ambient term

The layout must match source/gdsi/format.h. All little endian.
"""
import argparse, glob, json, math, os, struct, sys

try:
    import numpy as np
except ImportError:
    np = None
try:
    import meshoptimizer as mo
except ImportError:
    mo = None
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import pack_ui_audio as uia
import gdsc

MAGIC = b"GDSI"
VERSION = 4

NODE_TYPES = {"Node": 0, "Node3D": 1, "MeshInstance3D": 2, "Camera3D": 3,
              "DirectionalLight3D": 4, "OmniLight3D": 5, "AnimationPlayer": 6, "Skeleton3D": 7,
              "AudioStreamPlayer": 8, "AudioStreamPlayer3D": 9,
              "Control": 10, "ColorRect": 10, "Panel": 10, "Label": 10, "Button": 10, "TextureRect": 10}
PROPS = {"position": 0, "rotation": 1, "scale": 2, "visible": 3}

# material flags (format.h)
MF_UNSHADED, MF_ALPHA, MF_CULL_NONE, MF_CULL_FRONT, MF_VCOLOR, MF_TEXTURED = (1 << i for i in range(6))
# texture formats: values are libnds GL_TEXTURE_TYPE_ENUM
TF_A3I5, TF_RGB16, TF_RGB256 = 1, 3, 4
TXF_COLOR0_TRANSPARENT = 1

V16_MAX = 7.99          # VTX_16 holds 4.12 fixed: -8 .. +8
# Skinning: each bind's matrix is stored in the hardware matrix stack (slots 1..29; slot 0 is left
# for glPushMatrix) and the display list switches between them with MTX_RESTORE.
SKIN_SLOT_BASE = 1
SKIN_MAX_BINDS = 29


def fx(v):
    return int(round(v * 4096))


def clamp(v, lo, hi):
    return lo if v < lo else hi if v > hi else v


def rgb15(c):
    r, g, b = (clamp(int(round(x * 31)), 0, 31) for x in c[:3])
    return r | (g << 5) | (b << 10)


# ------------------------------------------------------------------ colour
def srgb2lin(c):
    return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4


def lin2srgb(c):
    c = clamp(c, 0.0, 1.0)
    return c * 12.92 if c <= 0.0031308 else 1.055 * c ** (1 / 2.4) - 0.055


def tonemap(x, env):
    """Godot 4's tonemappers (servers/rendering/renderer_rd/shaders/effects/tonemap.glsl)."""
    mode, white = env.get("tonemap", 0), max(env.get("white", 1.0), 1e-3)
    x *= env.get("exposure", 1.0)
    if mode == 1:    # Reinhard
        return x * (1 + x / (white * white)) / (1 + x)
    if mode == 2:    # Filmic
        A, B, C, D, E, F = 0.15, 0.50, 0.10, 0.20, 0.02, 0.30
        f = lambda v: ((v * (A * v + C * B) + D * E) / (v * (A * v + B) + D * F)) - E / F
        return f(x) / f(white)
    if mode == 3:    # ACES (fitted)
        A, B, C, D, E = 0.0245786, 0.000090537, 0.983729, 0.432951, 0.238081
        f = lambda v: (v * (v + A) - B) / (v * (C * v + D) + E)
        return f(x * 1.8) / f(white * 1.8)
    return x         # Linear


def fit_lighting(albedo, emission_lin, ambient_lin, key_lin, env):
    """DS material (emission, diffuse) per channel, so that emission + diffuse * N.L follows Godot's
    sRGB(tonemap(albedo * (ambient + key * N.L) + emission)) for N.L in [0, 1]. A texture multiplies
    both sides alike (sRGB(lin(t) * x) ~ t * sRGB(x)), so textured materials use the same fit.

    The emission is the exact unlit colour (N.L <= 0 covers the whole dark side of a model); the
    diffuse is the least-squares slope over the lit part. The curve is concave, so this slope is
    steeper than the chord and keeps the mid tones, which a chord would darken."""
    ns = [i / 32 for i in range(1, 33)]
    em, df = [], []
    for c in range(3):
        a = srgb2lin(albedo[c])
        f = lambda n: lin2srgb(tonemap(a * (ambient_lin[c] + key_lin[c] * n) + emission_lin[c], env))
        e = f(0.0)
        d = sum(n * (f(n) - e) for n in ns) / sum(n * n for n in ns)
        em.append(clamp(e, 0.0, 1.0))
        df.append(clamp(d, 0.0, 1.0))
    return em, df


def rgb15_lit(c):
    """rgb15 for lighting terms: the DS truncates in its lighting maths, so round up here."""
    r, g, b = (clamp(int(math.ceil(x * 31 - 0.25)), 0, 31) for x in c[:3])
    return r | (g << 5) | (b << 10)


class Blob:
    def __init__(self):
        self.data = bytearray()
        self.strings = {}

    def align(self, n=4):
        while len(self.data) % n:
            self.data.append(0)

    def add(self, b, align=4):
        self.align(align)
        off = len(self.data)
        self.data += b
        return off

    def string(self, s):
        if s not in self.strings:
            self.strings[s] = self.add(s.encode("utf-8") + b"\0", 1)
        return self.strings[s]


# ------------------------------------------------------------------ geometry
def surface_tris(s):
    n = len(s["positions"]) // 3
    idx = s.get("indices") or list(range(n))
    tris = [tuple(idx[i:i + 3]) for i in range(0, len(idx) - len(idx) % 3, 3)]
    # Godot winds front faces clockwise; the DS (like OpenGL) culls by counter-clockwise front faces
    return [(a, c, b) for a, b, c in tris]


def generate_normals(s):
    """Smooth, area-weighted normals for a surface that has none (--generate-normals).
    Vertices at the same position share one normal, as with Godot's SurfaceTool.generate_normals()."""
    pos = s["positions"]
    n = len(pos) // 3
    key = [tuple(round(c, 5) for c in pos[3 * i:3 * i + 3]) for i in range(n)]
    acc = {}
    for a, b, c in surface_tris(s):
        # surface_tris() gives counter-clockwise front faces, so this cross product points outward
        pa, pb, pc = (pos[3 * a:3 * a + 3], pos[3 * b:3 * b + 3], pos[3 * c:3 * c + 3])
        u = [pb[k] - pa[k] for k in range(3)]
        v = [pc[k] - pa[k] for k in range(3)]
        fn = [u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]]
        for i in (a, b, c):
            t = acc.setdefault(key[i], [0.0, 0.0, 0.0])
            for k in range(3):
                t[k] += fn[k]
    out = []
    for i in range(n):
        t = acc.get(key[i], [0.0, 1.0, 0.0])
        l = math.sqrt(sum(x * x for x in t)) or 1.0
        out += [x / l for x in t]
    s["normals"] = out


def simplify(s, tris, target):
    """Cut a surface down to about `target` triangles.

    Vertices split by UV / normal seams stop meshoptimizer from collapsing edges, so the topology
    is simplified on positions welded together; each corner of a kept triangle then takes the
    original vertex whose UV agrees best with the other two corners.
    """
    if mo is None or np is None or len(tris) <= target:
        return tris
    pos = s["positions"]
    uv = s.get("uv")
    weld, cand, wpos = {}, [], []
    remap = []
    for i in range(len(pos) // 3):
        key = tuple(round(c, 5) for c in pos[3 * i:3 * i + 3])
        if key not in weld:
            weld[key] = len(wpos)
            wpos.append(pos[3 * i:3 * i + 3])
            cand.append([])
        remap.append(weld[key])
        cand[weld[key]].append(i)
    wp = np.array(wpos, dtype=np.float32).reshape(-1, 3)
    idx = np.array([remap[i] for t in tris for i in t], dtype=np.uint32)
    out = np.zeros_like(idx)
    n = len(idx)
    # relax the allowed error until the target is met
    for err in (0.02, 0.05, 0.1, 0.25, 0.5, 1.0):
        try:
            n = mo.simplify(out, idx, wp, len(idx), len(wp), 12, target * 3, err)
        except Exception:
            return tris
        if n <= target * 3 * 1.05:
            break
    if n == 0:
        return tris

    def uvd(a, b):
        return abs(uv[2 * a] - uv[2 * b]) + abs(uv[2 * a + 1] - uv[2 * b + 1])

    result = []
    for k in range(0, n, 3):
        cs = [cand[int(w)] for w in out[k:k + 3]]
        if not uv or all(len(c) == 1 for c in cs):
            result.append(tuple(c[0] for c in cs))
            continue
        best, bd = None, None
        for a in cs[0]:
            for b in cs[1]:
                for c in cs[2]:
                    d = uvd(a, b) + uvd(b, c) + uvd(a, c)
                    if bd is None or d < bd:
                        best, bd = (a, b, c), d
        result.append(best)
    return result


class DList:
    """Packed GX command list: one word holds up to four command ids, their parameters follow."""
    BEGIN, END, COLOR, NORMAL, TEXCOORD, VTX16, MTX_RESTORE = 0x40, 0x41, 0x20, 0x21, 0x22, 0x23, 0x14

    def __init__(self):
        self.cmds = []  # (id, [params])

    def cmd(self, c, *params):
        self.cmds.append((c, list(params)))

    def pack(self):
        words = []
        for i in range(0, len(self.cmds), 4):
            group = self.cmds[i:i + 4]
            head = 0
            for j, (c, _) in enumerate(group):
                head |= c << (8 * j)
            words.append(head)
            for _, p in group:
                words += p
        return struct.pack("<I", len(words)) + struct.pack("<%dI" % len(words), *[w & 0xFFFFFFFF for w in words])


def n10(v):
    return clamp(int(round(v * 511)), -512, 511) & 0x3FF


def dominant_binds(s):
    """Per vertex, the skin bind with the largest weight (the DS can only do rigid skinning)."""
    n = len(s["positions"]) // 3
    bones, weights = s.get("bones"), s.get("weights")
    if not bones or not weights:
        return None
    k = len(bones) // n
    out = []
    for i in range(n):
        w = weights[i * k:i * k + k]
        out.append(bones[i * k + max(range(k), key=lambda j: w[j])])
    return out


def build_dlist(s, tris, mat, tex_size, lit, inv_scale, vslot=None):
    pos = s["positions"]
    nrm = s.get("normals")
    uv = s.get("uv")
    col = s.get("colors")
    d = DList()
    d.cmd(DList.BEGIN, 0)  # triangles
    tw, th = tex_size if tex_size else (0, 0)
    cur = -1
    if vslot is not None:
        # fewer matrix switches: group triangles by the matrix of their first vertex
        tris = sorted(tris, key=lambda t: vslot[t[0]])
    for tri in tris:
        for i in tri:
            if vslot is not None and vslot[i] != cur:
                cur = vslot[i]
                d.cmd(DList.MTX_RESTORE, cur)
            if tex_size and uv:
                u = clamp(int(round(uv[2 * i] * tw * 16)), -32768, 32767) & 0xFFFF
                v = clamp(int(round(uv[2 * i + 1] * th * 16)), -32768, 32767) & 0xFFFF
                d.cmd(DList.TEXCOORD, u | (v << 16))
            if lit and nrm:
                nx, ny, nz = nrm[3 * i:3 * i + 3]
                d.cmd(DList.NORMAL, n10(nx) | (n10(ny) << 10) | (n10(nz) << 20))
            elif not lit and col and mat and (mat["flags"] & MF_VCOLOR):
                a = mat["albedo"]
                d.cmd(DList.COLOR, rgb15([col[3 * i] * a[0], col[3 * i + 1] * a[1], col[3 * i + 2] * a[2]]))
            x, y, z = (clamp(fx(c * inv_scale), -32768, 32767) & 0xFFFF for c in pos[3 * i:3 * i + 3])
            d.cmd(DList.VTX16, x | (y << 16), z)
    d.cmd(DList.END)
    return d.pack()


# ------------------------------------------------------------------ textures
def pow2_floor(n, lo=8, hi=1024):
    p = lo
    while p * 2 <= n and p * 2 <= hi:
        p *= 2
    return p


def convert_texture(path, tex_max):
    img = Image.open(path).convert("RGBA")
    w, h = pow2_floor(img.width, hi=tex_max), pow2_floor(img.height, hi=tex_max)
    img = img.resize((w, h), Image.LANCZOS)
    alpha = img.getchannel("A")
    amin, amax = alpha.getextrema()
    hist = alpha.histogram()
    partial = sum(hist[16:240])
    flags = 0
    if amin >= 240:                     # opaque: 256 colours
        q = img.convert("RGB").quantize(256, method=Image.MEDIANCUT, dither=Image.NONE)
        pal = q.getpalette()[:256 * 3]
        texels = bytes(q.get_flattened_data() if hasattr(q, "get_flattened_data") else q.getdata())
        fmt, ncol = TF_RGB256, 256
    elif partial < w * h * 0.02:        # cut-out: colour 0 is transparent
        q = img.convert("RGB").quantize(255, method=Image.MEDIANCUT, dither=Image.NONE)
        src = q.get_flattened_data() if hasattr(q, "get_flattened_data") else q.getdata()
        a = alpha.get_flattened_data() if hasattr(alpha, "get_flattened_data") else alpha.getdata()
        texels = bytes(0 if a[i] < 128 else src[i] + 1 for i in range(w * h))
        pal = [0, 0, 0] + q.getpalette()[:255 * 3]
        fmt, ncol, flags = TF_RGB256, 256, TXF_COLOR0_TRANSPARENT
    else:                               # translucent: 32 colours, 3 alpha bits
        q = img.convert("RGB").quantize(32, method=Image.MEDIANCUT, dither=Image.NONE)
        src = q.get_flattened_data() if hasattr(q, "get_flattened_data") else q.getdata()
        a = alpha.get_flattened_data() if hasattr(alpha, "get_flattened_data") else alpha.getdata()
        texels = bytes(src[i] | ((a[i] * 7 + 127) // 255) << 5 for i in range(w * h))
        pal = q.getpalette()[:32 * 3]
        fmt, ncol = TF_A3I5, 32
    pal = pal + [0] * (ncol * 3 - len(pal))
    pal15 = struct.pack("<%dH" % ncol, *[rgb15([pal[3 * i] / 255, pal[3 * i + 1] / 255, pal[3 * i + 2] / 255]) for i in range(ncol)])
    return w, h, fmt, flags, texels, pal15


# ------------------------------------------------------------------ input
# DS keys (libnds KEY_*)
DS_KEYS = {"A": 1, "B": 2, "SELECT": 4, "START": 8, "RIGHT": 16, "LEFT": 32, "UP": 64, "DOWN": 128, "R": 256,
           "L": 512, "X": 1024, "Y": 2048, "TOUCH": 4096}
# Godot joypad buttons by position (Godot's A is the bottom face button, which is B on a DS)
JOY_TO_DS = {0: "B", 1: "A", 2: "Y", 3: "X", 4: "SELECT", 6: "START", 9: "L", 10: "R", 11: "UP", 12: "DOWN",
             13: "LEFT", 14: "RIGHT"}
# keyboard keys (Godot Key codes) for projects that only map the keyboard
KEY_TO_DS = {4194319: "LEFT", 4194320: "UP", 4194321: "RIGHT", 4194322: "DOWN", 87: "UP", 65: "LEFT", 83: "DOWN",
             68: "RIGHT", 32: "A", 90: "A", 74: "A", 88: "B", 75: "B", 4194308: "B", 67: "X", 76: "X", 86: "Y",
             73: "Y", 81: "L", 69: "R", 4194309: "START", 4194310: "START", 4194305: "SELECT", 4194306: "SELECT",
             4194325: "SELECT"}
# Godot's built-in ui_* actions, the way a DS player expects them
UI_ACTIONS = {"ui_accept": "A", "ui_cancel": "B", "ui_select": "X", "ui_left": "LEFT", "ui_right": "RIGHT",
              "ui_up": "UP", "ui_down": "DOWN", "ui_page_up": "L", "ui_page_down": "R", "ui_menu": "START"}


def input_masks(actions):
    out = {}
    for name, evs in actions.items():
        if name in UI_ACTIONS:
            out[name] = DS_KEYS[UI_ACTIONS[name]]
            continue
        mask = 0
        for e in evs:
            key = None
            if "joy" in e:
                key = JOY_TO_DS.get(e["joy"])
            elif "axis" in e:
                key = {(0, -1): "LEFT", (0, 1): "RIGHT", (1, -1): "UP", (1, 1): "DOWN"}.get((e["axis"], int(e["dir"])))
            elif "key" in e:
                key = KEY_TO_DS.get(e["key"])
            elif "mouse" in e:
                key = "TOUCH" if e["mouse"] == 1 else None
            if key:
                mask |= DS_KEYS[key]
        if name.startswith("ui_") and not mask:
            continue
        out[name] = mask
    for name, key in UI_ACTIONS.items():
        out.setdefault(name, DS_KEYS[key])
    return out


# ------------------------------------------------------------------ main
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("scene_json")
    ap.add_argument("out")
    ap.add_argument("--tex-max", type=int, default=128)
    ap.add_argument("--tri-budget", type=int, default=1800)
    ap.add_argument("--generate-normals", action="store_true",
                    help="smooth normals for meshes without any (default: Godot's constant (0, 0, 1))")
    ap.add_argument("--audio-rate", type=int, default=22050, help="highest sample rate for sounds (Hz)")
    ap.add_argument("--stream-min", type=int, default=64,
                    help="stream sounds of this many KB of ADPCM or more from their own file (-1: never)")
    args = ap.parse_args()

    base = os.path.dirname(os.path.abspath(args.scene_json))
    doc = json.load(open(args.scene_json))
    env = doc.get("environment", {})
    ambient = [srgb2lin(c) * env.get("ambient_energy", 0.0) for c in env.get("ambient_color", [0, 0, 0])]

    # key light: the strongest visible light. Its colour and energy are fitted into each material, and
    # it is sent to the DS as white; other lights are sent relative to it.
    def light_lin(n):
        return [srgb2lin(c) * n["energy"] for c in n["color"][:3]]
    lights = [n for n in doc["nodes"] if n["type"] in ("DirectionalLight3D", "OmniLight3D") and n.get("visible", True)]
    key = max(lights, key=lambda n: (n["type"] == "DirectionalLight3D", max(light_lin(n))), default=None)
    key_lin = light_lin(key) if key else [0.0, 0.0, 0.0]

    def ds_light_color(n):
        if n is key:
            return [1.0, 1.0, 1.0]
        return [clamp(l / k, 0.0, 1.0) if k > 0 else 0.0 for l, k in zip(light_lin(n), key_lin)]
    blob = Blob()

    # textures
    tex_recs, tex_sizes = [], []
    for t in doc["textures"]:
        p = os.path.join(base, t["file"])
        if not os.path.exists(p):
            tex_recs.append(struct.pack("<HHHHIIIHH", 8, 8, 0, 0, 0, 0, 0, 0, 0))
            tex_sizes.append(None)
            continue
        w, h, fmt, flags, texels, pal = convert_texture(p, args.tex_max)
        toff = blob.add(texels)
        poff = blob.add(pal)
        tex_recs.append(struct.pack("<HHHHIIIHH", w, h, fmt, flags, toff, len(texels), poff, len(pal) // 2, 0))
        tex_sizes.append((w, h))

    # materials
    mats, mat_recs = [], []
    for m in doc["materials"]:
        flags = 0
        if m["unshaded"]: flags |= MF_UNSHADED
        if m["alpha"]: flags |= MF_ALPHA
        if m["cull"] == "none": flags |= MF_CULL_NONE
        if m["cull"] == "front": flags |= MF_CULL_FRONT
        if m["vertex_color"]: flags |= MF_VCOLOR
        if m["texture"] >= 0 and tex_sizes[m["texture"]]: flags |= MF_TEXTURED
        a = m["albedo"]
        alpha = clamp(int(round(a[3] * 31)), 1, 31) if m["alpha"] else 31
        mats.append({"flags": flags, "albedo": a, "texture": m["texture"] if flags & MF_TEXTURED else -1})
        if flags & MF_UNSHADED:
            diffuse, em = a, [0, 0, 0]   # drawn with glColor(diffuse): Godot shows the albedo as is
        else:
            e_lin = [srgb2lin(c) * m.get("emission_energy", 1.0) for c in m["emission"][:3]]
            em, diffuse = fit_lighting(a, e_lin, ambient, key_lin, env)
        lit15 = rgb15 if flags & MF_UNSHADED else rgb15_lit
        mat_recs.append(struct.pack("<HHHHhBB", lit15(diffuse), lit15(em), 0, flags, mats[-1]["texture"], alpha, 0))
    default_mat = len(mats)
    mats.append({"flags": 0, "albedo": [1, 1, 1, 1], "texture": -1})
    em, diffuse = fit_lighting([0.8] * 3, [0, 0, 0], ambient, key_lin, env)
    mat_recs.append(struct.pack("<HHHHhBB", rgb15_lit(diffuse), rgb15_lit(em), 0, 0, -1, 31, 0))

    # polygon budget: count what every visible mesh node draws, then simplify proportionally
    use = {}
    for n in doc["nodes"]:
        if n["type"] == "MeshInstance3D":
            use[n["mesh"]] = use.get(n["mesh"], 0) + 1
    total = 0
    for mi, cnt in use.items():
        for s in doc["meshes"][mi]["surfaces"]:
            total += len(surface_tris(s)) * cnt
    ratio = min(1.0, args.tri_budget / total) if total else 1.0
    # the budget is shared "water-filling" style: every mesh may keep up to `cap` triangles, so
    # small meshes stay whole and the big ones are cut
    mesh_tris = {mi: sum(len(surface_tris(s)) for s in doc["meshes"][mi]["surfaces"]) for mi in use}
    cap = max(mesh_tris.values() or [0])
    if ratio < 1.0:
        lo, hi = 0, cap
        while lo < hi:
            mid = (lo + hi + 1) // 2
            if sum(min(t, mid) * use[mi] for mi, t in mesh_tris.items()) <= args.tri_budget:
                lo = mid
            else:
                hi = mid - 1
        cap = lo
    if ratio < 1.0 and mo is None:
        print("warning: %d triangles > budget %d and meshoptimizer is not installed" % (total, args.tri_budget))

    # A surface without normals (a glTF mesh may leave them out): Godot lights it with the default
    # normal (0, 0, 1) on every vertex, so the whole mesh takes one colour that follows its
    # orientation. Do the same by default, so the DS looks like Godot; --generate-normals gives the
    # mesh smooth normals instead.
    for mesh in doc["meshes"]:
        for sf in mesh["surfaces"]:
            if not sf.get("normals"):
                if args.generate_normals:
                    generate_normals(sf)
                else:
                    sf["normals"] = [0.0, 0.0, 1.0] * (len(sf["positions"]) // 3)
                print("note: mesh %r has no normals; %s" % (mesh["name"], "generated smooth normals"
                      if args.generate_normals else "using Godot's default (0, 0, 1); --generate-normals to smooth"))

    # meshes -> per (surface, material) display lists
    dl_cache = {}
    mesh_info = []  # per mesh: (scale, [(surface tris, surf)])
    drawn = 0
    for mi, mesh in enumerate(doc["meshes"]):
        maxabs = max([abs(v) for s in mesh["surfaces"] for v in s["positions"]] or [1.0])
        scale = max(1.0, maxabs / V16_MAX)
        surfs = []
        for s in mesh["surfaces"]:
            tris = surface_tris(s)
            mt = mesh_tris.get(mi, 0)
            if ratio < 1.0 and mt > cap:
                tris = simplify(s, tris, max(12, int(len(tris) * cap / mt)))
            surfs.append((s, tris))
            drawn += len(tris) * use.get(mi, 0)
        mesh_info.append((scale, surfs))

    def skin_for(node):
        """Binds this node's mesh really uses, merged down to SKIN_MAX_BINDS, and the slot of each."""
        mesh = doc["meshes"][node["mesh"]]
        binds = node["binds"]
        bones = doc["nodes"][node["skeleton"]]["bones"]
        per_surf = [dominant_binds(sf) for sf in mesh["surfaces"]]
        count = {}
        for vb in per_surf:
            for b in vb or []:
                count[b] = count.get(b, 0) + 1
        target = {b: b for b in count}
        used = set(count)
        bind_of_bone = {bd["bone"]: i for i, bd in enumerate(binds)}
        while len(used) > SKIN_MAX_BINDS:
            victim = min(used, key=lambda b: count[b])
            used.discard(victim)
            # move its vertices to the nearest ancestor bone that still has a slot
            bone = bones[binds[victim]["bone"]]["parent"] if binds[victim]["bone"] >= 0 else -1
            dest = None
            while bone >= 0:
                if bind_of_bone.get(bone) in used:
                    dest = bind_of_bone[bone]
                    break
                bone = bones[bone]["parent"]
            if dest is None:
                dest = max(used, key=lambda b: count[b])
            count[dest] += count[victim]
            for b, t in target.items():
                if t == victim:
                    target[b] = dest
        order = sorted(used)
        slot = {b: SKIN_SLOT_BASE + order.index(target[b]) for b in target}
        if len(count) > SKIN_MAX_BINDS:
            print("note: %s uses %d bones; merged to %d (hardware matrix stack)" % (node["name"], len(count), len(order)))
        vslots = [[slot[b] for b in vb] if vb else None for vb in per_surf]
        return order, vslots

    skin_cache = {}

    def dlist_for(mi, si, mat_id, node=None):
        mat = mats[mat_id]
        lit = not (mat["flags"] & MF_UNSHADED)
        tsize = tex_sizes[mat["texture"]] if mat["texture"] >= 0 else None
        vslot = skin_cache[id(node)][1][si] if node is not None and id(node) in skin_cache else None
        key = (mi, si, tsize, lit, mat["flags"] & MF_VCOLOR, tuple(mat["albedo"]) if mat["flags"] & MF_VCOLOR else None,
               tuple(vslot) if vslot else None)
        if key not in dl_cache:
            scale, surfs = mesh_info[mi]
            s, tris = surfs[si]
            dl_cache[key] = (blob.add(build_dlist(s, tris, mat, tsize, lit, 1.0 / scale, vslot)), len(tris))
        return dl_cache[key]

    # nodes
    draw_recs, node_recs, bone_recs, bind_recs = [], [], [], []
    ui_recs, image_recs = [], []
    fonts = uia.Fonts(doc, base, blob)
    sound_recs, audio_bytes, stream_bytes = [], 0, 0
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    for old in glob.glob(glob.escape(args.out) + ".s*"):   # streams of an earlier pack
        os.remove(old)
    for i, snd in enumerate(doc.get("sounds", [])):
        rec, nbytes, sbytes = uia.sound_record(snd, blob, args.audio_rate,
                                               args.stream_min * 1024 if args.stream_min >= 0 else None,
                                               "%s.s%d" % (args.out, i))
        sound_recs.append(rec)
        audio_bytes += nbytes
        stream_bytes += sbytes
    for n in doc["nodes"]:
        t = NODE_TYPES.get(n["type"], 0)
        pos = n.get("pos", [0, 0, 0])
        rot = n.get("rot", [0, 0, 0, 1])
        scl = n.get("scale", [1, 1, 1])
        flags = 1 if n.get("visible", True) else 0
        extra = [0, 0, 0, 0]
        first_draw, ndraw = len(draw_recs), 0
        if t == 2:
            mi = n["mesh"]
            scale, surfs = mesh_info[mi]
            extra[0] = fx(scale)
            if n.get("skeleton") is not None and n.get("binds"):
                order, vslots = skin_for(n)
                skin_cache[id(n)] = (order, vslots)
                extra[1] = n["skeleton"] + 1
                extra[2] = len(bind_recs)
                extra[3] = len(order)
                for b in order:
                    bd = n["binds"][b]
                    bind_recs.append(struct.pack("<hH12i", bd["bone"], 0, *[fx(v) for v in bd["inverse"]]))
            for si, (s, tris) in enumerate(surfs):
                ov = n["materials"][si] if si < len(n["materials"]) else -1
                mat_id = ov if ov >= 0 else (s["material"] if s["material"] >= 0 else default_mat)
                off, ntri = dlist_for(mi, si, mat_id, n)
                draw_recs.append(struct.pack("<IhH", off, mat_id, min(ntri, 65535)))
                ndraw += 1
        elif t == 3:
            extra = [fx(n["fov"]), fx(n["near"]), fx(n["far"]), 1 if n["current"] else 0]
        elif t in (4, 5):
            extra = [rgb15(ds_light_color(n)), fx(n.get("range", 0)), 0, 0]
        elif t == 6:
            extra = [blob.string(n.get("autoplay", "")), 0, 0, 0]
        elif t in (8, 9):
            vol = 10 ** (n.get("volume_db", 0) / 20)
            extra = [n.get("sound", -1), clamp(int(round(vol * 127)), 0, 127),
                     fx(n.get("unit_size", 10)), fx(n.get("max_distance", 0))]
            if n.get("autoplay"):
                flags |= 2
        elif t == 10:
            extra = [len(ui_recs), 0, 0, 0]
            ui_recs.append(uia.ui_record(n, blob, base, doc, image_recs))
        elif t == 7:
            bones = n["bones"]
            for bi, b in enumerate(bones):
                if b["parent"] >= bi:
                    sys.exit("error: skeleton %s: bone %s comes before its parent" % (n["name"], b["name"]))
            extra = [len(bone_recs), len(bones), 0, 0]
            for b in bones:
                bone_recs.append(struct.pack("<Ih2x3i4i3i", blob.string(b["name"]), b["parent"],
                                             *[fx(v) for v in b["pos"]], *[fx(v) for v in b["rot"]],
                                             *[fx(v) for v in b["scale"]]))
        node_recs.append(struct.pack("<IhBB3i4i3iHH4i", blob.string(n["name"]), n["parent"], t, flags,
                                     *[fx(v) for v in pos], *[fx(v) for v in rot], *[fx(v) for v in scl],
                                     first_draw, ndraw, *extra))

    # animations
    anim_recs, track_recs, key_recs = [], [], []
    for a in doc["animations"]:
        first_track = len(track_recs)
        for tr in a["tracks"]:
            first_key = len(key_recs)
            for k in tr["keys"]:
                v = list(k["v"]) + [0] * (4 - len(k["v"]))
                key_recs.append(struct.pack("<i4i", fx(k["t"]), *[fx(x) for x in v]))
            track_recs.append(struct.pack("<hBBhHII", tr["node"], PROPS[tr["prop"]], 0 if tr["interp"] == 0 else 1,
                                          tr.get("bone", -1), 0, first_key, len(tr["keys"])))
        anim_recs.append(struct.pack("<IhHiII", blob.string(a["name"]), a["player"], 1 if a["loop"] else 0,
                                     fx(a["length"]), first_track, len(a["tracks"])))

    # scripts: one bytecode module (tools/gdsc.py)
    script_mod = b""
    if doc.get("scripts"):
        insts = [(i, n["script"], n.get("script_vars", {})) for i, n in enumerate(doc["nodes"]) if "script" in n]
        conns = [(i, c["signal"], c["target"], c["method"]) for i, n in enumerate(doc["nodes"])
                 for c in n.get("connections", [])]
        try:
            script_mod = gdsc.build_module([(sc["path"], sc["source"]) for sc in doc["scripts"]], insts, conns,
                                           input_masks(doc.get("input_actions", {})))
        except gdsc.CompileError as e:
            print("error: %s" % e)
            sys.exit(1)

    # file: header, tables, blob
    sections = [node_recs, draw_recs, mat_recs, tex_recs, anim_recs, track_recs, key_recs, bone_recs, bind_recs,
                sound_recs, ui_recs, fonts.recs, fonts.glyphs, image_recs, script_mod]
    hdr_size = 4 + 4 + 12 + len(sections) * 8 + 4
    out = bytearray()
    table = []
    off = hdr_size
    payload = bytearray()
    for sec in sections:
        data = sec if isinstance(sec, bytes) else b"".join(sec)   # bytes: the count is its size
        table.append((len(sec), off + len(payload)))
        payload += data
        while len(payload) % 4:
            payload.append(0)
    blob_off = off + len(payload)
    clear = env.get("clear", [0.1, 0.1, 0.12])
    out += MAGIC + struct.pack("<I", VERSION)
    out += struct.pack("<HHII", rgb15(clear), rgb15([lin2srgb(c) for c in ambient]), 1 if env.get("fog") else 0, drawn)
    for cnt, o in table:
        out += struct.pack("<II", cnt, o)
    out += struct.pack("<I", blob_off)
    assert len(out) == hdr_size, (len(out), hdr_size)
    out += payload + blob.data
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    open(args.out, "wb").write(out)
    print("%s: %d nodes, %d draws, %d materials, %d textures, %d animations; %d/%d triangles per frame%s; %.1f KB"
          % (args.out, len(node_recs), len(draw_recs), len(mat_recs), len(tex_recs), len(anim_recs), drawn, 2048,
             " (simplified from %d)" % total if ratio < 1 else "", len(out) / 1024))
    if sound_recs or ui_recs:
        print("  %d sounds (%.1f KB ADPCM in RAM, %.1f KB streamed), %d UI nodes, %d fonts, %d UI images"
              % (len(sound_recs), audio_bytes / 1024, stream_bytes / 1024, len(ui_recs), len(fonts.recs),
                 len(image_recs)))
    if audio_bytes > 1024 * 1024:
        print("warning: %.1f MB of audio; a DS (not DSi) has 4 MB of RAM in all" % (audio_bytes / 1048576))
    if script_mod:
        print("  %d scripts on %d nodes: %.1f KB of bytecode" % (len(doc["scripts"]),
              sum(1 for n in doc["nodes"] if "script" in n), len(script_mod) / 1024))
    if drawn > 2048:
        print("warning: more than 2048 triangles; the DS will drop polygons")


if __name__ == "__main__":
    main()
