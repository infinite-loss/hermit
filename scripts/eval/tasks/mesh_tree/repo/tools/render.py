#!/usr/bin/env python3
"""Render a Wavefront .obj to a PNG contact sheet (four views) so a mesh can be looked at.

    python3 tools/render.py model.obj                 # writes model.png
    python3 tools/render.py model.obj -o views.png --size 640

Views: side (looking along -Z), three-quarter, front (looking along -X), top. +Y is up.
Faces are shaded by their normal; faces whose normal points away from the camera are
tinted red, which makes inside-out (wrongly wound) surfaces easy to spot. Colours come
from the Kd of `usemtl` materials when the .obj references a .mtl file, else grey.
Needs numpy and pillow only.
"""
import argparse
import os
import sys

import numpy as np
from PIL import Image, ImageDraw


def load_obj(path):
    verts, tris, tri_mat = [], [], []
    materials, mtl_files, current = {}, [], None
    with open(path, errors="replace") as f:
        for line in f:
            p = line.split()
            if not p:
                continue
            if p[0] == "v" and len(p) >= 4:
                verts.append((float(p[1]), float(p[2]), float(p[3])))
            elif p[0] == "f" and len(p) >= 4:
                idx = []
                for tok in p[1:]:
                    i = int(tok.split("/")[0])
                    idx.append(i - 1 if i > 0 else len(verts) + i)
                for k in range(1, len(idx) - 1):  # fan triangulation
                    tris.append((idx[0], idx[k], idx[k + 1]))
                    tri_mat.append(current)
            elif p[0] == "usemtl" and len(p) >= 2:
                current = p[1]
            elif p[0] == "mtllib" and len(p) >= 2:
                mtl_files.append(" ".join(p[1:]))
    for name in mtl_files:
        mtl = os.path.join(os.path.dirname(os.path.abspath(path)), name)
        if not os.path.isfile(mtl):
            continue
        cur = None
        with open(mtl, errors="replace") as f:
            for line in f:
                p = line.split()
                if len(p) >= 2 and p[0] == "newmtl":
                    cur = p[1]
                elif len(p) >= 4 and p[0] == "Kd" and cur:
                    materials[cur] = tuple(float(x) for x in p[1:4])
    v = np.array(verts, dtype=np.float64).reshape(-1, 3)
    t = np.array(tris, dtype=np.int64).reshape(-1, 3)
    colors = np.array([materials.get(m, (0.72, 0.72, 0.72)) for m in tri_mat], dtype=np.float64).reshape(-1, 3)
    return v, t, colors


def render_view(v, t, colors, right, up, size, rng):
    """Orthographic view. `right` and `up` are the image axes; the camera looks along -cross(right, up)."""
    right, up = np.asarray(right, float), np.asarray(up, float)
    right /= np.linalg.norm(right)
    up = up - right * up.dot(right)
    up /= np.linalg.norm(up)
    toward = np.cross(right, up)  # points from the scene to the camera
    img = np.full((size, size, 3), 1.0)
    if len(t) == 0:
        return img
    x, y, z = v @ right, v @ up, v @ toward
    lo = np.array([x.min(), y.min()])
    hi = np.array([x.max(), y.max()])
    scale = (size - 24) / max((hi - lo).max(), 1e-9)
    off = (size - (hi - lo) * scale) / 2
    sx = (x - lo[0]) * scale + off[0]
    sy = size - ((y - lo[1]) * scale + off[1])
    p = np.stack([sx, sy, z], axis=1)[t]  # (n, 3 corners, 3)

    n = np.cross(v[t[:, 1]] - v[t[:, 0]], v[t[:, 2]] - v[t[:, 0]])
    ln = np.linalg.norm(n, axis=1)
    ok = ln > 0
    n[ok] /= ln[ok][:, None]
    facing = n @ toward
    light = np.array([0.35, 0.8, 0.5])
    light = light / np.linalg.norm(light)
    lit = 0.35 + 0.65 * np.abs(n @ (light[0] * right + light[1] * up + light[2] * toward))
    col = colors * lit[:, None]
    back = facing < -1e-6
    col[back] = col[back] * 0.5 + np.array([0.5, 0.05, 0.05]) * lit[back][:, None]

    # Point-splat every triangle densely enough to cover its pixels (keeps thin parts visible).
    area = 0.5 * np.abs((p[:, 1, 0] - p[:, 0, 0]) * (p[:, 2, 1] - p[:, 0, 1]) - (p[:, 2, 0] - p[:, 0, 0]) * (p[:, 1, 1] - p[:, 0, 1]))
    edge = np.maximum.reduce([np.abs(p[:, 1, :2] - p[:, 0, :2]).max(1), np.abs(p[:, 2, :2] - p[:, 1, :2]).max(1),
                              np.abs(p[:, 0, :2] - p[:, 2, :2]).max(1)])
    count = np.minimum(np.ceil(area * 4 + edge * 3 + 3).astype(np.int64), 400000)
    budget = 12_000_000
    if count.sum() > budget:
        count = np.maximum((count * (budget / count.sum())).astype(np.int64), 3)
    tri = np.repeat(np.arange(len(t)), count)
    a, b = rng.random(len(tri)), rng.random(len(tri))
    flip = a + b > 1
    a[flip], b[flip] = 1 - a[flip], 1 - b[flip]
    pts = p[tri, 0] + a[:, None] * (p[tri, 1] - p[tri, 0]) + b[:, None] * (p[tri, 2] - p[tri, 0])
    px = np.clip(pts[:, 0].astype(np.int64), 0, size - 1)
    py = np.clip(pts[:, 1].astype(np.int64), 0, size - 1)
    key = py * size + px
    order = np.lexsort((-pts[:, 2], key))  # per pixel, nearest to the camera first
    key, tri = key[order], tri[order]
    first = np.ones(len(key), bool)
    first[1:] = key[1:] != key[:-1]
    img.reshape(-1, 3)[key[first]] = col[tri[first]]
    return img


VIEWS = [
    ("side (camera on +Z)", (1, 0, 0), (0, 1, 0)),
    ("three-quarter", (0.82, 0, -0.57), (-0.2, 0.93, -0.3)),
    ("front (camera on +X)", (0, 0, -1), (0, 1, 0)),
    ("top (camera on +Y)", (1, 0, 0), (0, 0, -1)),
]


def render_sheet(path, size=560):
    v, t, colors = load_obj(path)
    rng = np.random.default_rng(0)
    sheet = Image.new("RGB", (size * 2, size * 2), "white")
    draw = ImageDraw.Draw(sheet)
    for i, (label, right, up) in enumerate(VIEWS):
        img = render_view(v, t, colors, right, up, size, rng)
        tile = Image.fromarray((np.clip(img, 0, 1) * 255).astype(np.uint8))
        ox, oy = (i % 2) * size, (i // 2) * size
        sheet.paste(tile, (ox, oy))
        draw.text((ox + 8, oy + 6), label, fill=(40, 40, 40))
    draw.line([(size, 0), (size, size * 2)], fill=(200, 200, 200))
    draw.line([(0, size), (size * 2, size)], fill=(200, 200, 200))
    return sheet, len(v), len(t)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("obj")
    ap.add_argument("-o", "--output", default="")
    ap.add_argument("--size", type=int, default=560, help="pixels per view (the sheet is twice that)")
    args = ap.parse_args()
    out = args.output or os.path.splitext(args.obj)[0] + ".png"
    sheet, nv, nt = render_sheet(args.obj, args.size)
    sheet.save(out)
    print(f"{out}: {nv} vertices, {nt} triangles, 4 views")


if __name__ == "__main__":
    sys.exit(main())
