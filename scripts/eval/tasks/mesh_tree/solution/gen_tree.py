#!/usr/bin/env python3
"""Procedural broadleaf tree: writes tree.obj and tree.mtl (metres, +Y up, trunk base at the origin)."""
import math

import numpy as np

rng = np.random.default_rng(7)
verts = []
faces = {"trunk": [], "branches": [], "leaves": []}
twigs = []  # (points, radii) of the thinnest branches, for the leaves


def unit(a):
    return a / np.linalg.norm(a)


def perpendicular(d):
    helper = np.array([0.0, 1.0, 0.0]) if abs(d[1]) < 0.9 else np.array([1.0, 0.0, 0.0])
    return unit(np.cross(helper, d))


def rotate(vec, axis, angle):
    axis = unit(axis)
    return vec * math.cos(angle) + np.cross(axis, vec) * math.sin(angle) + axis * axis.dot(vec) * (1 - math.cos(angle))


def limb(group, points, radii, sides, flare=0.0):
    """Capped generalised cylinder along `points`. Rings use a parallel-transported frame so they do not twist."""
    points = np.asarray(points, float)
    n = len(points)
    base = len(verts)
    u = perpendicular(unit(points[1] - points[0]))
    for i in range(n):
        d = unit(points[min(i + 1, n - 1)] - points[max(i - 1, 0)])
        u = unit(u - d * u.dot(d))
        w = np.cross(d, u)
        for k in range(sides):
            a = 2 * math.pi * k / sides
            r = radii[i]
            if flare and i < 4:  # root flare: lobed and wider near the ground
                r *= 1 + flare * (1 - i / 4) ** 2 * (1 + 0.35 * math.sin(5 * a + 1.3))
            verts.append(points[i] + r * (math.cos(a) * u + math.sin(a) * w))
    verts.append(points[0])
    verts.append(points[-1])
    out = faces[group]
    for i in range(n - 1):
        for k in range(sides):
            l = (k + 1) % sides
            out.append([base + i * sides + k, base + i * sides + l, base + (i + 1) * sides + l, base + (i + 1) * sides + k])
    for k in range(sides):
        l = (k + 1) % sides
        out.append([base + n * sides, base + l, base + k])
        out.append([base + n * sides + 1, base + (n - 1) * sides + k, base + (n - 1) * sides + l])


def grow(start, direction, length, radius, depth):
    """One branch as a wandering, tapering path, then its children."""
    segments = max(4, int(length / (0.35 if depth == 0 else 0.22)))
    end_radius = radius * (0.62 if depth == 0 else 0.45 if depth < 3 else 0.3)
    pts, radii = [np.asarray(start, float)], [radius]
    d = unit(direction)
    for i in range(segments):
        wander = 0.06 if depth == 0 else 0.16
        d = unit(d + rng.normal(0, wander, 3) + np.array([0, 0.035 if depth else 0.0, 0]))  # twigs bend toward the light
        if depth >= 2:
            d = unit(d + np.array([0, -0.02 * depth, 0]) * (i / segments))                    # and sag a little
        pts.append(pts[-1] + d * length / segments)
        radii.append(radius + (end_radius - radius) * (i + 1) / segments)
    sides = {0: 20, 1: 12, 2: 8, 3: 6}.get(depth, 5)
    limb("trunk" if depth == 0 else "branches", pts, radii, sides, flare=0.35 if depth == 0 else 0.0)
    if depth == 4 or radius < 0.012:
        twigs.append((np.array(pts), np.array(radii)))
        return
    children = {0: 6, 1: 5, 2: 4, 3: 4}[depth] + int(rng.integers(0, 2))
    first = 0.45 if depth == 0 else 0.25
    spin = rng.uniform(0, 2 * math.pi)
    for c in range(children + 1):
        tip = c == children                         # the branch carries on as a thinner leader
        s = 1.0 if tip else first + (1 - first) * (c + rng.uniform(0.1, 0.9)) / children
        f = min(s * segments, segments - 1e-6)
        i = int(f)
        origin = pts[i] + (pts[i + 1] - pts[i]) * (f - i)
        here = radii[i] + (radii[i + 1] - radii[i]) * (f - i)
        along = unit(pts[i + 1] - pts[i])
        if tip:
            child_dir, child_r, child_len = along + rng.normal(0, 0.15, 3), here * 0.95, length * 0.6
        else:
            spin += 2.4 + rng.normal(0, 0.4)        # golden-angle phyllotaxis
            angle = math.radians(rng.uniform(38, 62) if depth == 0 else rng.uniform(28, 55))
            side = rotate(perpendicular(along), along, spin)
            child_dir = rotate(along, np.cross(along, side), angle)
            child_r = here * rng.uniform(0.5, 0.68)
            child_len = length * rng.uniform(0.5, 0.72) * (1.15 - 0.4 * s)
            origin = origin - unit(child_dir) * here * 0.3  # start inside the parent so the joint is covered
        if child_r > 0.004:
            grow(origin, child_dir, max(child_len, 0.25), child_r, depth + 1)


def leaf(base_point, direction, normal, size):
    """Pointed oval blade with a short stalk, folded slightly along the midrib: 8 triangles."""
    d = unit(direction)
    side = unit(np.cross(normal, d))
    up = np.cross(d, side)
    stalk = base_point + d * size * 0.15
    spine = [stalk + d * size * s for s in (0.0, 0.3, 0.62, 0.85)]
    half = [0.0, 0.26, 0.24, 0.0]
    base = len(verts)
    verts.append(base_point)
    verts.append(spine[0])
    for s, h in zip(spine[1:3], half[1:3]):
        verts.append(s + side * size * h + up * size * 0.05)
        verts.append(s)
        verts.append(s - side * size * h + up * size * 0.05)
    verts.append(spine[3] - up * size * 0.03)
    b = base
    out = faces["leaves"]
    out.append([b, b + 1, b + 2])            # stalk and base of the blade
    out.append([b, b + 4, b + 1])
    out.append([b + 1, b + 3, b + 2])
    out.append([b + 1, b + 4, b + 3])
    out.append([b + 2, b + 3, b + 6, b + 5])
    out.append([b + 3, b + 4, b + 7, b + 6])
    out.append([b + 5, b + 6, b + 8])
    out.append([b + 6, b + 7, b + 8])


def foliage():
    for pts, radii in twigs:
        seg = np.linalg.norm(np.diff(pts, axis=0), axis=1)
        total = seg.sum()
        count = max(5, int(total / 0.035))
        spin = rng.uniform(0, 2 * math.pi)
        for j in range(count + 1):
            s = min(0.25 + 0.75 * j / count, 0.999) * total
            i = int(np.searchsorted(np.cumsum(seg), s))
            i = min(i, len(seg) - 1)
            f = (s - (np.cumsum(seg)[i] - seg[i])) / seg[i]
            point = pts[i] + (pts[i + 1] - pts[i]) * f
            along = unit(pts[i + 1] - pts[i])
            spin += 2.4
            out = rotate(perpendicular(along), along, spin)
            direction = unit(out * 0.9 + along * 0.5 + np.array([0, -0.25, 0]) + rng.normal(0, 0.15, 3))
            normal = unit(np.array([0, 1.0, 0]) + rng.normal(0, 0.45, 3))       # blades face the sky, loosely
            leaf(point + out * (radii[i] + (radii[i + 1] - radii[i]) * f) * 0.5, direction, normal, rng.uniform(0.065, 0.11))


def write():
    with open("tree.mtl", "w") as f:
        f.write("newmtl bark\nKd 0.36 0.25 0.16\n\nnewmtl leaf\nKd 0.24 0.50 0.16\n")
    with open("tree.obj", "w") as f:
        f.write("# procedural tree\nmtllib tree.mtl\n")
        for x, y, z in verts:
            f.write(f"v {x:.5f} {y:.5f} {z:.5f}\n")
        for group, material in (("trunk", "bark"), ("branches", "bark"), ("leaves", "leaf")):
            f.write(f"g {group}\nusemtl {material}\n")
            for face in faces[group]:
                f.write("f " + " ".join(str(i + 1) for i in face) + "\n")


if __name__ == "__main__":
    grow([0, 0, 0], [0.03, 1, 0.02], 4.6, 0.21, 0)
    foliage()
    write()
    print(f"tree.obj: {len(verts)} vertices, {sum(len(f) for f in faces.values())} faces, {len(faces['leaves']) // 8} leaves")
