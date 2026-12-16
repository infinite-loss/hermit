#!/usr/bin/env python3
"""Procedural bicycle: writes bicycle.obj (metres, +Y up, front toward +X, drive side +Z)."""
import math

import numpy as np


class Mesh:
    def __init__(self):
        self.verts, self.groups = [], {}
        self.group = None

    def start(self, name):
        self.group = self.groups.setdefault(name, [])

    def add(self, verts, faces):
        base = len(self.verts)
        self.verts.extend(np.asarray(verts, float).tolist())
        self.group.extend([[base + i for i in f] for f in faces])

    def write(self, path):
        with open(path, "w") as f:
            f.write("# procedural bicycle\n")
            for x, y, z in self.verts:
                f.write(f"v {x:.6f} {y:.6f} {z:.6f}\n")
            for name, faces in self.groups.items():
                f.write(f"g {name}\n")
                for face in faces:
                    f.write("f " + " ".join(str(i + 1) for i in face) + "\n")


def frame_for(direction):
    d = np.asarray(direction, float)
    d = d / np.linalg.norm(d)
    helper = np.array([0.0, 0.0, 1.0]) if abs(d[2]) < 0.9 else np.array([1.0, 0.0, 0.0])
    u = np.cross(helper, d)
    u /= np.linalg.norm(u)
    return d, u, np.cross(d, u)


def tube(mesh, a, b, ra, rb=None, sides=16):
    """Capped cylinder / cone from a to b. With (u, w, d) right-handed, rings run counter-clockwise seen from +d."""
    a, b = np.asarray(a, float), np.asarray(b, float)
    rb = ra if rb is None else rb
    d, u, w = frame_for(b - a)
    ang = np.arange(sides) * 2 * math.pi / sides
    circle = np.cos(ang)[:, None] * u + np.sin(ang)[:, None] * w
    verts = np.concatenate([a + ra * circle, b + rb * circle, [a], [b]])
    faces = []
    for i in range(sides):
        j = (i + 1) % sides
        faces.append([i, j, sides + j, sides + i])
        faces.append([2 * sides, j, i])
        faces.append([2 * sides + 1, sides + i, sides + j])
    mesh.add(verts, faces)


def sweep(mesh, path, radius, sides=10, squash=1.0):
    """Closed loop of points swept with a circular (or flattened in z) section."""
    path = np.asarray(path, float)
    n = len(path)
    verts = []
    for i in range(n):
        tangent = path[(i + 1) % n] - path[i - 1]
        tangent /= np.linalg.norm(tangent)
        z = np.array([0.0, 0.0, 1.0])
        normal = np.cross(z, tangent)  # in the XY plane
        for k in range(sides):
            a = k * 2 * math.pi / sides
            verts.append(path[i] + radius * (math.cos(a) * normal + math.sin(a) * squash * z))
    faces = []
    for i in range(n):
        j = (i + 1) % n
        for k in range(sides):
            l = (k + 1) % sides
            faces.append([i * sides + k, i * sides + l, j * sides + l, j * sides + k])
    mesh.add(verts, faces)


def ring(mesh, centre, big, small, segments=64, sides=12, squash=1.0):
    ang = np.arange(segments) * 2 * math.pi / segments
    path = np.asarray(centre, float) + big * np.stack([np.cos(ang), np.sin(ang), np.zeros(segments)], 1)
    sweep(mesh, path, small, sides, squash)


def box(mesh, centre, half, yaw=0.0):
    c, h = np.asarray(centre, float), np.asarray(half, float)
    corners = np.array([[x, y, z] for x in (-1, 1) for y in (-1, 1) for z in (-1, 1)], float) * h
    cs, sn = math.cos(yaw), math.sin(yaw)
    rot = np.array([[cs, -sn, 0], [sn, cs, 0], [0, 0, 1]])
    faces = [[0, 1, 3, 2], [4, 6, 7, 5], [0, 4, 5, 1], [2, 3, 7, 6], [0, 2, 6, 4], [1, 5, 7, 3]]
    mesh.add(corners @ rot.T + c, faces)


def ellipsoid(mesh, centre, radii, taper=0.0, stacks=10, slices=20):
    """Ellipsoid; `taper` narrows it in z toward +x (a saddle nose)."""
    c, r = np.asarray(centre, float), np.asarray(radii, float)
    verts = [[0, 1, 0]]
    for i in range(1, stacks):
        phi = math.pi * i / stacks
        for k in range(slices):
            th = 2 * math.pi * k / slices
            verts.append([math.sin(phi) * math.cos(th), math.cos(phi), math.sin(phi) * math.sin(th)])
    verts.append([0, -1, 0])
    verts = np.array(verts)
    verts[:, 2] *= 1 - taper * (verts[:, 0] + 1) / 2
    faces = []
    last = len(verts) - 1
    for k in range(slices):
        l = (k + 1) % slices
        faces.append([0, 1 + l, 1 + k])
        for i in range(stacks - 2):
            a, b = 1 + i * slices, 1 + (i + 1) * slices
            faces.append([a + k, a + l, b + l, b + k])
        faces.append([last, 1 + (stacks - 2) * slices + k, 1 + (stacks - 2) * slices + l])
    mesh.add(verts * r + c, faces)


def wheel(mesh, name, axle, radius=0.34, spokes=32):
    mesh.start(name)
    c = np.array([axle[0], axle[1], 0.0])
    tyre = 0.016
    ring(mesh, c, radius - tyre, tyre, 72, 12)
    rim_r = radius - 2 * tyre - 0.006
    ring(mesh, c, rim_r, 0.011, 72, 8, squash=0.9)
    tube(mesh, c - [0, 0, 0.05], c + [0, 0, 0.05], 0.011, sides=12)          # axle
    tube(mesh, c - [0, 0, 0.034], c + [0, 0, 0.034], 0.019, sides=16)        # hub shell
    for side in (-1, 1):
        tube(mesh, c + [0, 0, side * 0.030], c + [0, 0, side * 0.036], 0.027, sides=20)  # flange
    for i in range(spokes):
        side = 1 if i % 2 else -1
        a_hub = 2 * math.pi * (i + (0.9 if (i // 2) % 2 else -0.9)) / spokes
        a_rim = 2 * math.pi * i / spokes
        start = c + [0.025 * math.cos(a_hub), 0.025 * math.sin(a_hub), side * 0.033]
        end = c + [(rim_r - 0.004) * math.cos(a_rim), (rim_r - 0.004) * math.sin(a_rim), 0.0]
        tube(mesh, start, end, 0.0011, sides=6)


def chain_path(c1, r1, c2, r2, step=0.0127):
    """Loop around two sprockets (external tangents), sampled about every `step` metres."""
    c1, c2 = np.asarray(c1, float), np.asarray(c2, float)
    d = np.linalg.norm(c2 - c1)
    base = math.atan2(c2[1] - c1[1], c2[0] - c1[0])
    beta = math.acos((r1 - r2) / d)
    pts = []

    def arc(c, r, a0, a1):
        n = max(int(abs(a1 - a0) * r / step), 4)
        for i in range(n):
            a = a0 + (a1 - a0) * i / n
            pts.append([c[0] + r * math.cos(a), c[1] + r * math.sin(a), c[2]])

    def line(p, q):
        n = max(int(np.linalg.norm(np.subtract(q, p)) / step), 2)
        for i in range(n):
            pts.append((np.asarray(p) + (np.asarray(q) - p) * i / n).tolist())

    def at(c, r, a):
        return [c[0] + r * math.cos(a), c[1] + r * math.sin(a), c[2]]
    arc(c1, r1, base + beta, base + 2 * math.pi - beta)
    line(at(c1, r1, base - beta), at(c2, r2, base - beta))
    arc(c2, r2, base - beta, base + beta)
    line(at(c2, r2, base + beta), at(c1, r1, base + beta))
    return pts


def build():
    m = Mesh()
    R = 0.34
    rear, front = (-0.50, R), (0.52, R)
    bb = np.array([-0.07, 0.275, 0.0])
    seat_top = np.array([-0.215, 0.80, 0.0])
    head_top = np.array([0.335, 0.855, 0.0])
    head_bottom = np.array([0.375, 0.735, 0.0])
    rear3, front3 = np.array([rear[0], rear[1], 0.0]), np.array([front[0], front[1], 0.0])

    wheel(m, "rear_wheel", rear, R)
    wheel(m, "front_wheel", front, R)

    m.start("frame")
    tube(m, bb, seat_top, 0.016)                                   # seat tube
    tube(m, seat_top - [0, 0.03, 0], head_top - [0.004, 0.02, 0], 0.015)   # top tube
    tube(m, bb, head_bottom + [-0.006, 0.02, 0], 0.019)            # down tube
    tube(m, head_bottom, head_top, 0.021)                          # head tube
    tube(m, bb - [0, 0, 0.036], bb + [0, 0, 0.036], 0.022)         # bottom bracket shell
    for s in (-1, 1):
        drop = rear3 + [0, 0, s * 0.062]
        tube(m, bb + [-0.01, 0, s * 0.03], drop, 0.010, 0.007)     # chain stay
        tube(m, seat_top + [0, -0.05, s * 0.014], drop, 0.008, 0.006)   # seat stay
        box(m, drop, [0.014, 0.014, 0.004])                        # dropout
    direction = (seat_top - bb) / np.linalg.norm(seat_top - bb)
    post_top = seat_top + direction * 0.13
    tube(m, seat_top - direction * 0.02, post_top, 0.0125)         # seat post

    m.start("saddle")
    ellipsoid(m, post_top + [0.0, 0.03, 0], [0.135, 0.022, 0.075], taper=0.72)
    tube(m, post_top - [0, 0.005, 0], post_top + [0, 0.022, 0], 0.016)

    m.start("fork")
    steer = (head_top - head_bottom) / np.linalg.norm(head_top - head_bottom)
    crown = head_bottom - steer * 0.02
    tube(m, crown, head_top + steer * 0.05, 0.0125)                # steerer
    tube(m, crown - [0, 0, 0.062], crown + [0, 0, 0.062], 0.013)   # crown
    for s in (-1, 1):
        tube(m, crown + [0, 0, s * 0.056], front3 + [0, 0, s * 0.056], 0.012, 0.007)
        box(m, front3 + [0, 0, s * 0.056], [0.012, 0.012, 0.004])

    m.start("handlebar")
    stem_base = head_top + steer * 0.04
    clamp = stem_base + [0.08, 0.035, 0]
    tube(m, stem_base, clamp, 0.014)
    tube(m, clamp - [0, 0, 0.29], clamp + [0, 0, 0.29], 0.011)
    for s in (-1, 1):
        tube(m, clamp + [0, 0, s * 0.19], clamp + [0, 0, s * 0.30], 0.016)              # grip
        tube(m, clamp + [0.0, -0.005, s * 0.17], clamp + [0.07, -0.045, s * 0.15], 0.005)   # brake lever

    m.start("crankset")
    ring_z, ring_r, cog_r = 0.047, 0.095, 0.038
    tube(m, bb + [0, 0, -0.065], bb + [0, 0, 0.065], 0.010)        # spindle
    teeth = 44
    tube(m, bb + [0, 0, ring_z - 0.002], bb + [0, 0, ring_z + 0.002], ring_r - 0.004, sides=teeth)
    for i in range(teeth):
        a = 2 * math.pi * (i + 0.5) / teeth
        box(m, bb + [(ring_r - 0.001) * math.cos(a), (ring_r - 0.001) * math.sin(a), ring_z], [0.004, 0.0025, 0.0015], yaw=a)
    crank_angle = math.radians(-35)
    pedal_centres = []
    for s in (1, -1):
        a = crank_angle if s == 1 else crank_angle + math.pi
        z = s * 0.068
        end = bb + [0.170 * math.cos(a), 0.170 * math.sin(a), z]
        tube(m, bb + [0, 0, z], end, 0.013, 0.010, sides=12)
        tube(m, end, end + [0, 0, s * 0.02], 0.006, sides=10)
        pedal_centres.append(end + [0, 0, s * 0.062])

    m.start("pedals")
    for centre in pedal_centres:
        box(m, centre, [0.045, 0.010, 0.042])
        box(m, centre, [0.050, 0.006, 0.036])

    m.start("chain")
    cog = rear3 + [0, 0, ring_z]
    tube(m, cog - [0, 0, 0.002], cog + [0, 0, 0.002], cog_r - 0.003, sides=18)          # sprocket, rides with the chain
    sweep(m, chain_path(cog, cog_r, bb + [0, 0, ring_z], ring_r), 0.0045, sides=8, squash=0.8)
    return m


if __name__ == "__main__":
    mesh = build()
    mesh.write("bicycle.obj")
    print(f"bicycle.obj: {len(mesh.verts)} vertices, {sum(len(g) for g in mesh.groups.values())} faces")
