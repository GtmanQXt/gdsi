"""UI and audio parts of the GDSi packer (used by tools/pack.py).

Records written here must match source/gdsi/format.h (GscSound, GscUi, GscFont, GscGlyph, GscImage).
"""
import math, os, struct, subprocess

from PIL import Image, ImageDraw, ImageFont

UI_TYPES = {"Control": 0, "ColorRect": 1, "Panel": 2, "Label": 3, "Button": 4, "TextureRect": 5}
UIF_WRAP, UIF_STYLE, UIF_PRESSED_STYLE = 1, 2, 4
GLYPH_FIRST, GLYPH_COUNT = 32, 224          # code points 32..255: ASCII and Latin-1 (á é í ó ú ñ ¿ ¡ ...)


def _c15(c):
    r, g, b = (max(0, min(31, int(round(x * 31)))) for x in c[:3])
    return r | (g << 5) | (b << 10)


def _a5(a):
    return max(0, min(31, int(round(a * 31))))


def _mod(c, m):
    return [c[i] * m[i] for i in range(4)]


# ------------------------------------------------------------------ fonts
class Fonts:
    def __init__(self, doc, base, blob):
        self.recs, self.glyphs = [], []
        for f in doc.get("fonts", []):
            path = os.path.join(base, f["file"]) if f["file"] else None
            try:
                font = (ImageFont.truetype(path, f["size"], layout_engine=ImageFont.Layout.BASIC) if path
                        else ImageFont.load_default(f["size"]))
            except Exception as e:
                print("warning: font %s: %s; using the default" % (f["file"], e))
                font = ImageFont.load_default(f["size"])
            ascent, descent = font.getmetrics()
            first = len(self.glyphs)
            for cp in range(GLYPH_FIRST, GLYPH_FIRST + GLYPH_COUNT):
                ch = chr(cp)
                if 127 <= cp < 160:           # control codes: nothing to draw
                    self.glyphs.append(struct.pack("<BBbbBBHI", 0, 0, 0, 0, 0, 0, 0, 0))
                    continue
                adv = int(round(font.getlength(ch)))
                l, t, r, b = font.getbbox(ch, anchor="ls")
                w, h = max(0, r - l), max(0, b - t)
                off = 0
                if w and h and cp not in (32, 160):
                    img = Image.new("L", (w, h), 0)
                    ImageDraw.Draw(img).text((-l, -t), ch, font=font, fill=255, anchor="ls")
                    px = img.load()
                    row = (w + 1) // 2
                    bits = bytearray(row * h)
                    for y in range(h):
                        for x in range(w):
                            v = px[x, y] >> 4
                            bits[y * row + x // 2] |= v << (4 * (x & 1))
                    off = blob.add(bytes(bits))
                else:
                    w = h = 0
                self.glyphs.append(struct.pack("<BBbbBBHI", w, h, l, t, adv, 0, 0, off))
            self.recs.append(struct.pack("<BBBBHH", f["size"], ascent + descent, ascent, 0, first, GLYPH_COUNT))


# ------------------------------------------------------------------ UI
def stretch_image(path, w, h, mode):
    """TextureRect stretch modes, baked at the node's laid-out size."""
    src = Image.open(path).convert("RGBA")
    out = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    if mode in (2, 3):                      # keep, keep centered
        x, y = ((w - src.width) // 2, (h - src.height) // 2) if mode == 3 else (0, 0)
        out.paste(src, (x, y))
    elif mode in (4, 5, 6):                 # keep aspect (centered), covered
        k = (max if mode == 6 else min)(w / src.width, h / src.height)
        im = src.resize((max(1, round(src.width * k)), max(1, round(src.height * k))), Image.LANCZOS)
        out.paste(im, ((w - im.width) // 2, (h - im.height) // 2))
        if mode == 6:
            out = out.crop((0, 0, w, h))
    elif mode == 1:                         # tile
        for y in range(0, h, src.height):
            for x in range(0, w, src.width):
                out.paste(src, (x, y))
    else:                                   # scale
        out = src.resize((w, h), Image.LANCZOS)
    return out


def ui_record(n, blob, base, doc, images):
    kind = UI_TYPES.get(n["type"], 0)
    x, y, w, h = (int(round(v)) for v in n["rect"])
    mod = n.get("modulate", [1, 1, 1, 1])
    flags = 0
    color, alpha = 0, 0
    border, balpha, bw = 0, 0, (0, 0, 0, 0)
    pcolor, palpha, radius = 0, 0, 0
    style = n.get("style") or {}
    if kind == 1:
        c = _mod(n["color"], mod)
        color, alpha = _c15(c), _a5(c[3])
    if style:
        flags |= UIF_STYLE
        c = _mod(style["bg"], mod)
        color, alpha = _c15(c), _a5(c[3]) if style.get("draw_center", True) else 0
        bc = _mod(style["border"], mod)
        border, balpha = _c15(bc), _a5(bc[3])
        bw = tuple(min(255, int(v)) for v in style["border_width"])
        radius = min(255, int(style.get("radius", 0)))
    ps = n.get("style_pressed") or {}
    if ps:
        flags |= UIF_PRESSED_STYLE
        c = _mod(ps["bg"], mod)
        pcolor, palpha = _c15(c), _a5(c[3]) if ps.get("draw_center", True) else 0
    if n.get("wrap"):
        flags |= UIF_WRAP
    fc = _mod(n.get("font_color", [1, 1, 1, 1]), mod)
    fpc = _mod(n.get("font_pressed_color", n.get("font_color", [1, 1, 1, 1])), mod)
    text = blob.string(n.get("text", "")) if n.get("text") else 0xFFFFFFFF
    image = -1
    if kind == 5 and n.get("image", -1) >= 0 and w > 0 and h > 0:
        im = doc["ui_images"][n["image"]]
        img = stretch_image(os.path.join(base, im["file"]), w, h, im.get("stretch", 0))
        a = (mod[3] if len(mod) > 3 else 1)
        px = []
        for r, g, b, al in img.getdata():
            r, g, b = r * mod[0], g * mod[1], b * mod[2]
            px.append(_c15([r / 255, g / 255, b / 255]) | (0x8000 if al * a >= 128 else 0))
        image = len(images)
        images.append(struct.pack("<HHI", w, h, blob.add(struct.pack("<%dH" % len(px), *px))))
    return struct.pack("<BBBBhhhhHBBHBB4BHBBHBBHBBIhH",
                       kind, flags, n.get("halign", 0), n.get("valign", 0), x, y, w, h,
                       color, alpha, n.get("font", 0) if n.get("font", -1) >= 0 else 0,
                       border, balpha, radius, *bw,
                       pcolor, palpha, max(-128, min(127, int(n.get("line_spacing", 0)))) & 0xFF,
                       _c15(fc), _a5(fc[3]), 0,
                       _c15(fpc), _a5(fpc[3]), 0,
                       text, image, 0)


# ------------------------------------------------------------------ audio
STEP = [7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80,
        88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598,
        658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327,
        3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289,
        16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767]
INDEX = [-1, -1, -1, -1, 2, 4, 6, 8]


def adpcm_step(pred, idx, code):
    """One IMA-ADPCM decode step as the DS sound hardware does it (clamped to +-0x7FFF)."""
    step = STEP[idx]
    diff = step >> 3
    if code & 1: diff += step >> 2
    if code & 2: diff += step >> 1
    if code & 4: diff += step
    pred = max(-0x7FFF, pred - diff) if code & 8 else min(0x7FFF, pred + diff)
    idx = max(0, min(88, idx + INDEX[code & 7]))
    return pred, idx


def adpcm_encode(pcm, mark=None):
    """DS IMA-ADPCM: a header word (first sample, step index) then 4-bit codes, low nibble first.
    The encoder tracks the decoder state exactly, so the error does not drift.
    With mark=(sample, dict), the decoder state just before that sample is stored in the dict."""
    pred, idx = pcm[0] if pcm else 0, 0
    out = bytearray(struct.pack("<hBB", pred, idx, 0))
    nib = []
    for i, s in enumerate(pcm):
        if mark and i == mark[0]:
            mark[1]["pred"], mark[1]["idx"] = pred, idx
        step = STEP[idx]
        d = s - pred
        code = 8 if d < 0 else 0
        d = abs(d)
        # pick the code whose decoded value is closest (the bit-by-bit method, then a check of neighbours)
        best = None
        for c in range(8):
            p2, _ = adpcm_step(pred, idx, code | c)
            e = abs(p2 - s)
            if best is None or e < best[0]:
                best = (e, code | c)
        code = best[1]
        pred, idx = adpcm_step(pred, idx, code)
        nib.append(code)
    if len(nib) % 8:
        nib += [0] * (8 - len(nib) % 8)
    for i in range(0, len(nib), 2):
        out.append(nib[i] | (nib[i + 1] << 4))
    return bytes(out)


def adpcm_decode(data):
    pred, idx = struct.unpack_from("<hB", data, 0)
    out = []
    for b in data[4:]:
        for code in (b & 15, b >> 4):
            pred, idx = adpcm_step(pred, idx, code)
            out.append(pred)
    return out


def load_pcm(path, rate):
    raw = subprocess.run(["ffmpeg", "-v", "error", "-i", path, "-ac", "1", "-ar", str(rate), "-f", "s16le", "-"],
                         check=True, capture_output=True).stdout
    return list(struct.unpack("<%dh" % (len(raw) // 2), raw))


STREAM_HEADER = 32


def sound_record(snd, blob, max_rate, stream_min=None, stream_path=None):
    """GscSound: IMA-ADPCM data, frequency and loop start (in words, counted from the header).
    Sounds of stream_min bytes or more go to their own file (stream_path) and are streamed:
    the record then holds format 3 and, in data, the blob offset of the file's name suffix."""
    if not snd.get("file") or not os.path.exists(snd["file"]):
        return struct.pack("<IIHHBBH", 0, 0, 0, 0, 0, 0, 0), 0, 0
    src_rate = snd.get("mix_rate") or 0
    rate = min(max_rate, src_rate) if src_rate else max_rate
    pcm = load_pcm(snd["file"], rate)
    loop_word, begin = 0, 0
    if snd.get("loop"):
        k = rate / src_rate if src_rate else 1.0
        if "loop_offset" in snd:
            begin = int(snd["loop_offset"] * rate)
            end = len(pcm)
        else:
            begin = int(snd.get("loop_begin", 0) * k)
            end = int((snd.get("loop_end", -1) + 1) * k) if snd.get("loop_end", -1) > 0 else len(pcm)
        begin -= begin % 8                     # a word holds 8 samples
        end = begin + max(8, (min(end, len(pcm)) - begin) // 8 * 8)
        pcm = pcm[:end]
        loop_word = 1 + begin // 8
    state = {}
    data = adpcm_encode(pcm, (begin, state))
    loop = 1 if snd.get("loop") else 0
    if stream_min is not None and stream_path and len(data) >= stream_min:
        # GSST header: rate, samples, loop sample, loop byte (file offset), loop state, loop flag,
        # start state; then the codes (the in-RAM header word is not needed)
        head = b"GSST" + struct.pack("<IIIIhBBhBB", rate, len(pcm), begin, STREAM_HEADER + begin // 2,
                                     state.get("pred", 0), state.get("idx", 0), loop,
                                     *struct.unpack_from("<hB", data, 0), 0)
        head += bytes(STREAM_HEADER - len(head))
        with open(stream_path, "wb") as f:
            f.write(head + data[4:])
        off = blob.string("." + stream_path.rsplit(".", 1)[1])
        return struct.pack("<IIHHBBH", off, len(data), rate, 0, loop, 3, 0), 0, len(data)
    off = blob.add(data)
    return struct.pack("<IIHHBBH", off, len(data), rate, loop_word, loop, 2, 0), len(data), 0
