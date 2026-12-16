#!/usr/bin/env python3
"""Hidden check for mesh_bicycle: runs the generator and tests the mesh against the stated requirements."""
import math
import subprocess
import sys
from collections import defaultdict

import numpy as np

GROUPS = ["front_wheel", "rear_wheel", "frame", "fork", "handlebar", "saddle", "crankset", "pedals", "chain"]
results = []


def check(name, ok, detail=""):
    results.append(bool(ok))
    print(f"{'PASS' if ok else 'FAIL'} {name}{': ' + detail if detail else ''}")
    return ok


def finish():
    print(f"{sum(results)}/{len(results)} checks passed")
    sys.exit(0 if all(results) else 1)


def load(path):
    verts, tris, groups, current = [], [], [], ""
    bad = 0
    for line in open(path, errors="replace"):
        p = line.split()
        if not p:
            continue
        if p[0] == "v":
            verts.append([float(x) for x in p[1:4]])
        elif p[0] in ("g", "o"):
            current = p[1].lower() if len(p) > 1 else ""
        elif p[0] == "f":
            idx = []
            for tok in p[1:]:
                i = int(tok.split("/")[0])
                idx.append(i - 1 if i > 0 else len(verts) + i)
            if len(idx) < 3:
                bad += 1
            for k in range(1, len(idx) - 1):
                tris.append((idx[0], idx[k], idx[k + 1]))
                groups.append(current)
    return np.array(verts, float).reshape(-1, 3), np.array(tris, np.int64).reshape(-1, 3), np.array(groups), bad


def quality(v, t):
    """Welds coincident vertices, then: share of manifold edges, of consistently wound edges, of outward area."""
    _, inv = np.unique(np.round(v, 6), axis=0, return_inverse=True)
    w = inv.reshape(-1)[t]
    w = w[(w[:, 0] != w[:, 1]) & (w[:, 1] != w[:, 2]) & (w[:, 0] != w[:, 2])]
    e = np.concatenate([w[:, [0, 1]], w[:, [1, 2]], w[:, [2, 0]]])
    lo, hi = e.min(1), e.max(1)
    key = lo * (w.max() + 1) + hi
    uniq, idx, counts = np.unique(key, return_inverse=True, return_counts=True)
    direction = np.where(e[:, 0] < e[:, 1], 1, -1)
    net = np.zeros(len(uniq), np.int64)
    np.add.at(net, idx, direction)
    manifold = float((counts == 2).mean())
    two = counts == 2
    consistent = float((net[two] == 0).mean()) if two.any() else 0.0
    # Components over shared vertices; signed volume tells whether a closed part is inside out.
    parent = np.arange(w.max() + 1)

    def find(a):
        while parent[a] != a:
            parent[a] = parent[parent[a]]
            a = parent[a]
        return a
    for a, b in np.unique(np.stack([lo, hi], 1), axis=0):
        ra, rb = find(a), find(b)
        if ra != rb:
            parent[ra] = rb
    comp = np.array([find(a) for a in w[:, 0]])
    p0, p1, p2 = v_weld(v, inv)[w[:, 0]], v_weld(v, inv)[w[:, 1]], v_weld(v, inv)[w[:, 2]]
    vol = np.einsum("ij,ij->i", p0, np.cross(p1, p2)) / 6
    area = np.linalg.norm(np.cross(p1 - p0, p2 - p0), axis=1) / 2
    vols, areas = defaultdict(float), defaultdict(float)
    for c, a, b in zip(comp, vol, area):
        vols[c] += a
        areas[c] += b
    outward = sum(areas[c] for c in vols if vols[c] > 0) / max(sum(areas.values()), 1e-12)
    return manifold, consistent, outward, len(vols)


def v_weld(v, inv):
    out = np.zeros((inv.max() + 1, 3))
    out[inv.reshape(-1)] = v
    return out


def side_mask(v, t, cx, cy, radius, size=400):
    """Rasterises triangles (projected on XY) into a mask centred on (cx, cy) spanning +-radius."""
    p = v[t][:, :, :2]
    scale = size / (2 * radius)
    p = (p - np.array([cx - radius, cy - radius])) * scale
    area = 0.5 * np.abs((p[:, 1, 0] - p[:, 0, 0]) * (p[:, 2, 1] - p[:, 0, 1]) - (p[:, 2, 0] - p[:, 0, 0]) * (p[:, 1, 1] - p[:, 0, 1]))
    edge = np.abs(p[:, 1] - p[:, 0]).max(1) + np.abs(p[:, 2] - p[:, 1]).max(1) + np.abs(p[:, 0] - p[:, 2]).max(1)
    count = np.minimum(np.ceil(area * 6 + edge * 3 + 3).astype(np.int64), 200000)
    tri = np.repeat(np.arange(len(t)), count)
    rng = np.random.default_rng(0)
    a, b = rng.random(len(tri)), rng.random(len(tri))
    flip = a + b > 1
    a[flip], b[flip] = 1 - a[flip], 1 - b[flip]
    pts = p[tri, 0] + a[:, None] * (p[tri, 1] - p[tri, 0]) + b[:, None] * (p[tri, 2] - p[tri, 0])
    ij = pts.astype(np.int64)
    ok = (ij >= 0).all(1) & (ij < size).all(1)
    mask = np.zeros((size, size), bool)
    mask[ij[ok, 1], ij[ok, 0]] = True
    return mask


def spoke_stats(mask):
    size = mask.shape[0]
    yy, xx = np.mgrid[0:size, 0:size]
    r = np.hypot(xx - size / 2 + 0.5, yy - size / 2 + 0.5) / (size / 2)
    ring = (r > 0.3) & (r < 0.75)
    coverage = float(mask[ring].mean())
    ang = np.linspace(0, 2 * math.pi, 1440, endpoint=False)
    sx = (size / 2 + 0.55 * size / 2 * np.cos(ang)).astype(int)
    sy = (size / 2 + 0.55 * size / 2 * np.sin(ang)).astype(int)
    on = mask[sy, sx]
    runs = int((on & ~np.roll(on, 1)).sum())
    return coverage, runs


def main():
    for attempt in (1, 2):
        try:
            r = subprocess.run([sys.executable, "gen_bicycle.py"], capture_output=True, text=True, timeout=300)
        except (OSError, subprocess.TimeoutExpired) as e:
            check("generator runs", False, str(e))
            finish()
        if r.returncode != 0:
            check("generator runs", False, (r.stderr or r.stdout)[-400:])
            finish()
        try:
            data = open("bicycle.obj", "rb").read()
        except OSError as e:
            check("generator writes bicycle.obj", False, str(e))
            finish()
        if attempt == 1:
            first = data
    check("generator runs and writes bicycle.obj", True)
    check("output is deterministic", data == first)
    try:
        v, t, groups, bad = load("bicycle.obj")
    except (ValueError, IndexError) as e:
        check("obj parses", False, str(e))
        finish()
    valid = len(v) > 0 and len(t) > 0 and np.isfinite(v).all() and t.min() >= 0 and t.max() < len(v) and bad == 0
    if not check("obj is valid (finite vertices, face indices in range)", valid, f"{len(v)} vertices, {len(t)} triangles"):
        finish()
    check("between 5,000 and 1,000,000 triangles", 5000 <= len(t) <= 1_000_000, str(len(t)))

    lo, hi = v[np.unique(t)].min(0), v[np.unique(t)].max(0)
    ext = hi - lo
    check("length along X is 1.55-1.95 m", 1.55 <= ext[0] <= 1.95, f"{ext[0]:.3f}")
    check("height is 0.90-1.25 m", 0.90 <= ext[1] <= 1.25, f"{ext[1]:.3f}")
    check("width along Z is 0.35-0.80 m", 0.35 <= ext[2] <= 0.80, f"{ext[2]:.3f}")
    check("stands on the ground (min y = 0)", abs(lo[1]) <= 0.01, f"{lo[1]:.4f}")
    check("centred on z = 0", abs((lo[2] + hi[2]) / 2) <= 0.03, f"{(lo[2] + hi[2]) / 2:.4f}")

    box = {}
    for g in GROUPS:
        sel = groups == g
        if sel.any():
            pts = v[np.unique(t[sel])]
            box[g] = (pts.min(0), pts.max(0))
    missing = [g for g in GROUPS if g not in box]
    check("all required groups have faces", not missing, "missing: " + ", ".join(missing) if missing else "")

    def centre(g):
        return (box[g][0] + box[g][1]) / 2

    def size(g):
        return box[g][1] - box[g][0]

    axle = {}
    for g in ("front_wheel", "rear_wheel"):
        if g not in box:
            continue
        s, c = size(g), centre(g)
        axle[g] = c
        check(f"{g}: outer diameter 0.62-0.74 m and round", 0.62 <= s[0] <= 0.74 and abs(s[0] - s[1]) <= 0.03 * s[0], f"{s[0]:.3f} x {s[1]:.3f}")
        check(f"{g}: at most 0.14 m wide, centred on z = 0", s[2] <= 0.14 and abs(c[2]) <= 0.01, f"width {s[2]:.3f}, z {c[2]:.3f}")
        check(f"{g}: touches the ground", abs(box[g][0][1]) <= 0.01, f"min y {box[g][0][1]:.4f}")
        mask = side_mask(v, t[groups == g], c[0], c[1], s[0] / 2)
        coverage, runs = spoke_stats(mask)
        check(f"{g}: spoked, not a solid disc (see-through between hub and rim)", 0.01 <= coverage <= 0.6, f"coverage {coverage:.2f}")
        check(f"{g}: at least 12 separate spokes", runs >= 12, f"{runs} found")
    if len(axle) == 2:
        base = axle["front_wheel"][0] - axle["rear_wheel"][0]
        check("front wheel is toward +X, wheelbase 0.90-1.15 m", 0.90 <= base <= 1.15, f"{base:.3f}")
        rear, front = axle["rear_wheel"], axle["front_wheel"]
        mid = (rear[0] + front[0]) / 2
        if "saddle" in box:
            c, s = centre("saddle"), size("saddle")
            check("saddle: top 0.85-1.15 m high, over the rear half", 0.85 <= box["saddle"][1][1] <= 1.15 and rear[0] < c[0] < mid,
                  f"top {box['saddle'][1][1]:.3f}, x {c[0]:.3f}")
            check("saddle: 0.20-0.32 m long, 0.10-0.22 m wide", 0.20 <= s[0] <= 0.32 and 0.10 <= s[2] <= 0.22, f"{s[0]:.3f} x {s[2]:.3f}")
        if "handlebar" in box:
            c, s = centre("handlebar"), size("handlebar")
            check("handlebar: 0.38-0.75 m wide, in the front half, 0.85-1.25 m high",
                  0.38 <= s[2] <= 0.75 and c[0] > mid and 0.85 <= box["handlebar"][1][1] <= 1.25,
                  f"width {s[2]:.3f}, x {c[0]:.3f}, top {box['handlebar'][1][1]:.3f}")
        if "crankset" in box:
            c = centre("crankset")
            check("crankset: between the wheels, 0.22-0.36 m above the ground", rear[0] < c[0] < front[0] and 0.22 <= c[1] <= 0.36,
                  f"x {c[0]:.3f}, y {c[1]:.3f}")
        if "pedals" in box:
            check("pedals: one on each side", box["pedals"][0][2] < -0.08 and box["pedals"][1][2] > 0.08,
                  f"z {box['pedals'][0][2]:.3f} .. {box['pedals'][1][2]:.3f}")
        if "chain" in box and "crankset" in box:
            b, c = box["chain"], centre("crankset")
            check("chain: runs from the rear axle to the crankset", b[0][0] <= rear[0] + 0.02 and b[1][0] >= c[0] - 0.01,
                  f"x {b[0][0]:.3f} .. {b[1][0]:.3f}")
            check("chain: on the rider's right-hand side (+Z), under 3 cm wide", b[0][2] > 0.02 and size("chain")[2] <= 0.03,
                  f"z {b[0][2]:.3f} .. {b[1][2]:.3f}")
        if "fork" in box:
            b = box["fork"]
            check("fork: reaches from the front axle up to the head tube", b[0][1] <= front[1] + 0.03 and b[1][1] >= 0.65 and
                  b[0][0] <= front[0] <= b[1][0] + 0.03, f"y {b[0][1]:.3f} .. {b[1][1]:.3f}")
        if "frame" in box:
            b = box["frame"]
            check("frame: spans from the rear axle to the head tube", b[0][0] <= rear[0] + 0.03 and b[1][0] >= mid + 0.2 and
                  b[0][1] <= rear[1] + 0.03 and b[1][1] >= 0.7, f"x {b[0][0]:.3f} .. {b[1][0]:.3f}, y {b[0][1]:.3f} .. {b[1][1]:.3f}")

    # Every part must touch another one: no floating pieces.
    names = list(box)
    linked = {names[0]} if names else set()
    grew = True
    while grew:
        grew = False
        for g in names:
            if g in linked:
                continue
            if any(((box[g][0] <= box[o][1] + 0.01) & (box[o][0] <= box[g][1] + 0.01)).all() for o in linked):
                linked.add(g)
                grew = True
    check("no group floats apart from the rest", len(linked) == len(names), ", ".join(sorted(set(names) - linked)))

    p0, p1, p2 = v[t[:, 0]], v[t[:, 1]], v[t[:, 2]]
    degenerate = float((np.linalg.norm(np.cross(p1 - p0, p2 - p0), axis=1) < 1e-12).mean())
    check("under 1% degenerate triangles", degenerate < 0.01, f"{degenerate:.2%}")
    manifold, consistent, outward, parts = quality(v, t)
    check("closed surfaces: at least 98% of edges shared by exactly two faces", manifold >= 0.98, f"{manifold:.1%} ({parts} parts)")
    check("consistent winding on at least 98% of shared edges", consistent >= 0.98, f"{consistent:.1%}")
    check("faces wound counter-clockwise seen from outside (95% of area)", outward >= 0.95, f"{outward:.1%}")
    finish()


main()
