"""Renders docs/hero.png: the brand mark, a grid of geometric modules each run through a different effect.

usage: python tools/branding/make_hero.py <fxrender executable>
"""

import os
import subprocess
import sys
import tempfile

import mark

# per module, row by row: shape, then a chain of (effect, params); "matte" is a local step and "@u,v" a point in
# the module (0..1, y down) given to the effect in frame units
MODULES = [
    ("quarter_br", [("f_halftone", {"color1": "0,0,0", "color0": "1,1,1", "dots_frequency": 60}), ("matte", {})]),
    ("square", [("f_bitshift", {"rotate": 1, "channel_spread": 2})]),
    ("ring", [("f_glowaura", {"affect_alpha": 1, "glow_width": 0.1, "frequency": 3})]),
    ("half_top", [("f_melt", {"amount": 0.15})]),
    ("circle", [("f_liquidglass", {"bevel": 0.08, "refraction": 0.08, "highlight": 0.9})]),
    ("quarter_bl", [("f_rays", {"affect_alpha": 1, "center": "@0.5,0.5"})]),
    ("quarter_tr", [("f_mosaic", {"pixel_frequency": 50})]),
    ("frame", [("f_ascii", {"scale": 3.0, "font_color_mode": 0, "dither_intensity": 4}), ("matte", {"gain": 2.5})]),
    ("bars", [("f_heatdistortion", {"distortion": 0.012, "diffusion": 0.005, "scale": 0.04})]),
    ("triangle", [("f_edgedetect", {"style": 2, "brightness": 4, "edge_smooth": 0.03}), ("matte", {"gain": 2, "floor": 0.2})]),
    ("half_bottom", [("f_lensflare", {"lens": 3, "brightness": 0.7, "other_brightness": 0, "hotspot": "@0.5,0.5"})]),
    ("arcs_tl", [("f_digitize", {"horizontal": 1, "horizontal_strength": 1})]),
]


def point(index, value):
    if isinstance(value, str) and value.startswith("@"):
        u, v = (float(c) for c in value[1:].split(","))
        return "%.4f,%.4f" % mark.tile_point_units(index, u, v)
    return value


def run(fxrender, work, only=None):
    acc = bytearray(mark.W * mark.H * 4)
    for i, (shape, chain) in enumerate(MODULES):
        if only is not None and i not in only:
            continue
        src = os.path.join(work, "m%02d.pam" % i)
        mark.write_pam(src, mark.render_tile(i, shape))
        for k, (effect, params) in enumerate(chain):
            dst = os.path.join(work, "m%02d_%d.pam" % (i, k))
            if effect == "matte":
                mark.write_pam(dst, mark.matte(mark.read_pam(src)[2], **params))
            else:
                values = {n: point(i, v) for n, v in params.items()}
                args = [fxrender, effect, "--in", src, "--out", dst] + ["%s=%s" % kv for kv in values.items()]
                subprocess.run(args, check=True, stdout=subprocess.DEVNULL)
            src = dst
        mark.over(acc, mark.clip(mark.read_pam(src)[2], i))
    return bytes(acc)


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__.strip())
    out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "docs", "hero.png")
    with tempfile.TemporaryDirectory() as work:
        # rendered at double size, then halved: a smaller file, and every effect keeps its full-size look
        mark.write_png(out, mark.half(run(os.path.abspath(sys.argv[1]), work)), mark.W // 2, mark.H // 2)
