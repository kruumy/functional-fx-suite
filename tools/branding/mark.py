"""Text-free brand mark: a grid of flat geometric modules drawn from signed distances, one RGBA canvas each."""

import math
import struct
import zlib

COLS, ROWS = 6, 2
TILE = 260
GAP = 14
MARGIN = 24
W = COLS * TILE + (COLS - 1) * GAP + 2 * MARGIN
H = ROWS * TILE + (ROWS - 1) * GAP + 2 * MARGIN
PALETTE = [(255, 92, 56), (255, 46, 136), (139, 92, 246), (59, 130, 246), (6, 182, 212)]


def _circle(x, y, cx, cy, r):
    return math.hypot(x - cx, y - cy) - r


def _box(x, y, x0, y0, x1, y1):
    qx, qy = abs(x - (x0 + x1) / 2) - (x1 - x0) / 2, abs(y - (y0 + y1) / 2) - (y1 - y0) / 2
    return math.hypot(max(qx, 0.0), max(qy, 0.0)) + min(max(qx, qy), 0.0)


def _tile(x, y):
    return _box(x, y, 0, 0, 1, 1)


# shapes in tile space (0..1, y down): signed distance, negative inside
SHAPES = {
    "quarter_br": lambda x, y: max(_circle(x, y, 1, 1, 1), _tile(x, y)),
    "quarter_tr": lambda x, y: max(_circle(x, y, 1, 0, 1), _tile(x, y)),
    "quarter_bl": lambda x, y: max(_circle(x, y, 0, 1, 1), _tile(x, y)),
    "half_bottom": lambda x, y: max(_circle(x, y, 0.5, 1, 0.5), _tile(x, y)),
    "half_top": lambda x, y: max(_circle(x, y, 0.5, 0, 0.5), _tile(x, y)),
    "circle": lambda x, y: _circle(x, y, 0.5, 0.5, 0.46),
    "ring": lambda x, y: abs(_circle(x, y, 0.5, 0.5, 0.34)) - 0.12,
    "square": lambda x, y: _box(x, y, 0.06, 0.06, 0.94, 0.94),
    "frame": lambda x, y: max(_tile(x, y), -_circle(x, y, 0.5, 0.5, 0.36)),
    "arch": lambda x, y: max(_tile(x, y), min(_circle(x, y, 0.5, 0.5, 0.5), _box(x, y, 0, 0.5, 1, 1))),
    "triangle": lambda x, y: max(_tile(x, y), (x - y) * 0.7071),
    "arcs_tl": lambda x, y: max(_circle(x, y, 0, 0, 1), _tile(x, y), abs((math.hypot(x, y) * 5.0) % 1.0 - 0.5) / 5.0 - 0.06),
    "bars": lambda x, y: max(_tile(x, y), abs(((x + y) * 3.0) % 1.0 - 0.5) / 3.0 * 1.4142 - 0.09),
}


def _color(u):
    u = max(0.0, min(1.0, u)) * (len(PALETTE) - 1)
    i = min(int(u), len(PALETTE) - 2)
    f = u - i
    a, b = PALETTE[i], PALETTE[i + 1]
    return tuple(a[c] + (b[c] - a[c]) * f for c in range(3))


def tile_origin(index):
    col, row = index % COLS, index // COLS
    return MARGIN + col * (TILE + GAP), MARGIN + row * (TILE + GAP)


def tile_point_units(index, u, v):
    """Tile-local point (0..1, y down) as fxrender frame units."""
    x0, y0 = tile_origin(index)
    return (x0 + u * TILE - W / 2) / W, -(y0 + v * TILE - H / 2) / W


def render_tile(index, shape, shade=0.35):
    """Straight RGBA of one module (all else transparent): brand gradient across the grid, darkened by `shade`
    along the tile diagonal so effects that read brightness have a ramp to work with."""
    x0, y0 = tile_origin(index)
    sdf = SHAPES[shape]
    buf = bytearray(W * H * 4)
    for py in range(y0 - 2, y0 + TILE + 2):
        v = (py + 0.5 - y0) / TILE
        for px in range(x0 - 2, x0 + TILE + 2):
            u = (px + 0.5 - x0) / TILE
            a = max(0.0, min(1.0, 0.5 - sdf(u, v) * TILE))
            if a <= 0:
                continue
            base = color_at(px, py)
            k = 1.0 - shade * (u + v) / 2
            i = (py * W + px) * 4
            buf[i:i + 4] = bytes((int(base[0] * k), int(base[1] * k), int(base[2] * k), int(round(a * 255))))
    return bytes(buf)


def color_at(px, py):
    return _color((px - MARGIN + (py - MARGIN) * 0.6) / (W - 2 * MARGIN + (H - 2 * MARGIN) * 0.6))


def matte(rgba, gain=1.0, floor=0.0):
    """Brightness becomes coverage and the brand gradient the colour: turns a light-on-dark result into ink."""
    out = bytearray(len(rgba))
    for i in range(0, len(rgba), 4):
        if rgba[i + 3] == 0:
            continue
        luma = (0.3 * rgba[i] + 0.59 * rgba[i + 1] + 0.11 * rgba[i + 2]) / 255.0
        a = max(0.0, min(1.0, (luma - floor) * gain)) * rgba[i + 3]
        if a > 0:
            p = i // 4
            out[i:i + 3] = bytes(int(c) for c in color_at(p % W, p // W))
            out[i + 3] = int(a)
    return bytes(out)


def clip(rgba, index, bleed=0):
    """Clears everything outside module `index`'s square (grown by `bleed` pixels)."""
    x0, y0 = tile_origin(index)
    xa, xb, ya, yb = x0 - bleed, x0 + TILE + bleed, y0 - bleed, y0 + TILE + bleed
    out = bytearray(rgba)
    for py in range(H):
        row = py * W * 4
        if py < ya or py >= yb:
            out[row:row + W * 4] = bytes(W * 4)
            continue
        out[row:row + max(0, xa) * 4] = bytes(max(0, xa) * 4)
        out[row + min(W, xb) * 4:row + W * 4] = bytes((W - min(W, xb)) * 4)
    return bytes(out)


def write_pam(path, rgba, w=W, h=H):
    with open(path, "wb") as f:
        f.write(b"P7\nWIDTH %d\nHEIGHT %d\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n" % (w, h))
        f.write(rgba)


def read_pam(path):
    with open(path, "rb") as f:
        raw = f.read()
    end = raw.index(b"ENDHDR\n") + 7
    head = dict(line.split(b" ", 1) for line in raw[:end].split(b"\n")[1:-2])
    if head.get(b"DEPTH") != b"4" or head.get(b"MAXVAL") != b"255":
        raise ValueError("%s: expected an 8-bit RGBA PAM" % path)
    w, h = int(head[b"WIDTH"]), int(head[b"HEIGHT"])
    return w, h, raw[end:end + w * h * 4]


def over(dst, src):
    """Straight-alpha `src` over `dst` in place (bytearray, RGBA)."""
    for i in range(0, len(src), 4):
        sa = src[i + 3]
        if sa == 0:
            continue
        if sa == 255 or dst[i + 3] == 0:
            dst[i:i + 4] = src[i:i + 4]
            continue
        a = sa / 255.0
        da = dst[i + 3] / 255.0
        oa = a + da * (1 - a)
        for c in range(3):
            dst[i + c] = int(round((src[i + c] * a + dst[i + c] * da * (1 - a)) / oa))
        dst[i + 3] = int(round(oa * 255))


def half(rgba, w=W, h=H):
    """Straight RGBA box-filtered to half size (w and h even), colour weighted by alpha so edges don't darken."""
    out = bytearray((w // 2) * (h // 2) * 4)
    for y in range(h // 2):
        for x in range(w // 2):
            taps = [((2 * y + dy) * w + 2 * x + dx) * 4 for dy in (0, 1) for dx in (0, 1)]
            alpha = sum(rgba[t + 3] for t in taps)
            if alpha == 0:
                continue
            o = (y * (w // 2) + x) * 4
            for c in range(3):
                out[o + c] = round(sum(rgba[t + c] * rgba[t + 3] for t in taps) / alpha)
            out[o + 3] = round(alpha / 4)
    return bytes(out)


def _paeth_row(cur, prev):
    """PNG filter type 4 for one RGBA row: each byte minus its Paeth predictor from left, up and up-left."""
    out = bytearray(len(cur))
    for i in range(len(cur)):
        a = cur[i - 4] if i >= 4 else 0
        b = prev[i]
        c = prev[i - 4] if i >= 4 else 0
        pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
        out[i] = (cur[i] - (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 0xFF
    return out


def write_png(path, rgba, w=W, h=H):
    stride = w * 4
    rows = [rgba[y * stride:(y + 1) * stride] for y in range(h)]
    raw = b"".join(b"\x04" + _paeth_row(row, rows[y - 1] if y else bytes(stride)) for y, row in enumerate(rows))

    def chunk(tag, body):
        return struct.pack(">I", len(body)) + tag + body + struct.pack(">I", zlib.crc32(tag + body) & 0xFFFFFFFF)

    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
                + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))
