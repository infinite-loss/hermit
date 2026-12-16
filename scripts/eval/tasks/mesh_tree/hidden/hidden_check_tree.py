#!/usr/bin/env python3
"""Hidden check for mesh_tree: runs the generator and tests the mesh against the stated requirements."""
import subprocess
import sys

import numpy as np
from scipy import ndimage
from scipy.sparse import coo_matrix
from scipy.sparse.csgraph import connected_components
from scipy.spatial import cKDTree

results = []


def check(name, ok, detail=""):
    results.append(bool(ok))
    print(f"{'PASS' if ok else 'FAIL'} {name}{': ' + detail if detail else ''}")
    return ok


def finish():
    print(f"{sum(results)}/{len(results)} checks passed")
    sys.exit(0 if all(results) else 1)


def load(path):
    verts, tris, groups, mats, group, mat, bad = [], [], [], [], "", "", 0
    for line in open(path, errors="replace"):
        p = line.split()
        if not p:
            continue
        if p[0] == "v":
            verts.append([float(x) for x in p[1:4]])
        elif p[0] in ("g", "o"):
            group = p[1].lower() if len(p) > 1 else ""
        elif p[0] == "usemtl":
            mat = p[1].lower() if len(p) > 1 else ""
        elif p[0] == "f":
            idx = []
            for tok in p[1:]:
                i = int(tok.split("/")[0])
                idx.append(i - 1 if i > 0 else len(verts) + i)
            if len(idx) < 3:
                bad += 1
            for k in range(1, len(idx) - 1):
                tris.append((idx[0], idx[k], idx[k + 1]))
                groups.append(group)
                mats.append(mat)
    return (np.array(verts, float).reshape(-1, 3), np.array(tris, np.int64).reshape(-1, 3), np.array(groups),
            np.array(mats), bad)


def weld(v, t):
    """Triangles re-indexed over welded (coincident) vertices, degenerate ones removed."""
    used, t = np.unique(t, return_inverse=True)  # only the vertices these triangles use
    uniq, inv = np.unique(np.round(v[used], 6), axis=0, return_inverse=True)
    w = inv.reshape(-1)[t.reshape(-1, 3)]
    keep = (w[:, 0] != w[:, 1]) & (w[:, 1] != w[:, 2]) & (w[:, 0] != w[:, 2])
    return uniq, w[keep]


def components(n, w):
    """Label per triangle: connected over shared (welded) vertices."""
    rows = np.concatenate([w[:, 0], w[:, 1]])
    cols = np.concatenate([w[:, 1], w[:, 2]])
    _, labels = connected_components(coo_matrix((np.ones(len(rows)), (rows, cols)), shape=(n, n)), directed=False)
    return labels[w[:, 0]]


def edge_quality(w):
    e = np.concatenate([w[:, [0, 1]], w[:, [1, 2]], w[:, [2, 0]]])
    lo, hi = e.min(1), e.max(1)
    key = lo * (w.max() + 1) + hi
    uniq, idx, counts = np.unique(key, return_inverse=True, return_counts=True)
    net = np.zeros(len(uniq), np.int64)
    np.add.at(net, idx, np.where(e[:, 0] < e[:, 1], 1, -1))
    two = counts == 2
    return float(two.mean()), float((net[two] == 0).mean()) if two.any() else 0.0


def sample_surface(p, w, spacing, rng):
    """Roughly evenly spaced points on the triangles, with the triangle index of each."""
    a, b, c = p[w[:, 0]], p[w[:, 1]], p[w[:, 2]]
    area = np.linalg.norm(np.cross(b - a, c - a), axis=1) / 2
    count = np.ceil(area / spacing ** 2).astype(np.int64) + 3
    tri = np.repeat(np.arange(len(w)), count)
    r1, r2 = rng.random(len(tri)), rng.random(len(tri))
    flip = r1 + r2 > 1
    r1[flip], r2[flip] = 1 - r1[flip], 1 - r2[flip]
    pts = a[tri] + r1[:, None] * (b[tri] - a[tri]) + r2[:, None] * (c[tri] - a[tri])
    return np.concatenate([pts, a, b, c]), np.concatenate([tri, np.arange(len(w)), np.arange(len(w)), np.arange(len(w))])


def slice_clusters(p, w, h, cell=0.01):
    """Cross-section of the surface with the plane y = h: number of separate blobs and their widths (m)."""
    tri = p[w]
    y = tri[:, :, 1]
    cut = (y.min(1) < h) & (y.max(1) > h)
    tri = tri[cut]
    if len(tri) == 0:
        return 0, np.array([])
    pts = []
    for i, j in ((0, 1), (1, 2), (2, 0)):
        a, b = tri[:, i], tri[:, j]
        cross = (a[:, 1] - h) * (b[:, 1] - h) < 0
        s = (h - a[cross, 1]) / (b[cross, 1] - a[cross, 1])
        q = a[cross] + s[:, None] * (b[cross] - a[cross])
        pts.append(np.concatenate([np.flatnonzero(cross)[:, None], q[:, [0, 2]]], axis=1))
    pts = np.concatenate(pts)
    order = np.argsort(pts[:, 0], kind="stable")
    pts = pts[order]
    owner = pts[:, 0].astype(np.int64)
    pair = np.flatnonzero(owner[:-1] == owner[1:])
    a, b = pts[pair, 1:], pts[pair + 1, 1:]
    steps = np.linspace(0, 1, 9)[None, :, None]
    seg = (a[:, None, :] + steps * (b - a)[:, None, :]).reshape(-1, 2)
    lo = seg.min(0)
    ij = ((seg - lo) / cell).astype(np.int64) + 1
    grid = np.zeros(ij.max(0) + 2, bool)
    grid[ij[:, 0], ij[:, 1]] = True
    labels, n = ndimage.label(ndimage.binary_dilation(grid), structure=np.ones((3, 3)))
    widths = np.array([max(s[0].stop - s[0].start, s[1].stop - s[1].start) for s in ndimage.find_objects(labels)]) * cell - 2 * cell
    return n, widths


def main():
    for attempt in (1, 2):
        try:
            r = subprocess.run([sys.executable, "gen_tree.py"], capture_output=True, text=True, timeout=400)
        except (OSError, subprocess.TimeoutExpired) as e:
            check("generator runs", False, str(e))
            finish()
        if r.returncode != 0:
            check("generator runs", False, (r.stderr or r.stdout)[-400:])
            finish()
        try:
            data = open("tree.obj", "rb").read()
        except OSError as e:
            check("generator writes tree.obj", False, str(e))
            finish()
        if attempt == 1:
            first = data
    check("generator runs and writes tree.obj", True)
    check("output is deterministic", data == first)
    try:
        v, t, groups, mats, bad = load("tree.obj")
    except (ValueError, IndexError) as e:
        check("obj parses", False, str(e))
        finish()
    valid = len(v) > 0 and len(t) > 0 and np.isfinite(v).all() and t.min() >= 0 and t.max() < len(v) and bad == 0
    if not check("obj is valid (finite vertices, face indices in range)", valid, f"{len(v)} vertices, {len(t)} triangles"):
        finish()
    check("between 20,000 and 1,500,000 triangles", 20000 <= len(t) <= 1_500_000, str(len(t)))
    try:
        mtl = open("tree.mtl", errors="replace").read().lower().split()
    except OSError:
        mtl = []
    names = {mtl[i + 1] for i, tok in enumerate(mtl[:-1]) if tok == "newmtl"}
    check("tree.mtl defines materials bark and leaf", {"bark", "leaf"} <= names, ", ".join(sorted(names)))

    present = {g: (groups == g).any() for g in ("trunk", "branches", "leaves")}
    other = sorted(set(groups) - set(present))
    if not check("groups trunk, branches and leaves have faces, and no other group does", all(present.values()) and not other,
                 f"missing {[g for g in present if not present[g]]}, extra {other}"):
        finish()
    wood, leaf = groups != "leaves", groups == "leaves"
    check("materials: bark on trunk and branches, leaf on leaves", (mats[wood] == "bark").all() and (mats[leaf] == "leaf").all())

    used = v[np.unique(t)]
    lo, hi = used.min(0), used.max(0)
    height = hi[1]
    check("height is 5-12 m, base on the ground (min y = 0)", 5 <= height <= 12 and abs(lo[1]) <= 0.02, f"{lo[1]:.3f} .. {hi[1]:.3f}")
    crown = hi - lo
    check("crown is 3-10 m across in x and in z", 3 <= crown[0] <= 10 and 3 <= crown[2] <= 10, f"{crown[0]:.2f} x {crown[2]:.2f}")

    # ---- wood
    p, w = weld(v, t[wood])
    n_base, base_w = slice_clusters(p, w, 0.30)
    foot = p[p[:, 1] <= p[:, 1].min() + 0.5][:, [0, 2]]
    base_c = (foot.min(0) + foot.max(0)) / 2
    check("a single trunk stands at the origin", n_base == 1 and np.abs(base_c).max() <= 0.15, f"{n_base} stems, centre {base_c.round(2)}")
    d_base = float(base_w.max()) if n_base else 0
    check("trunk is 0.25-0.90 m thick at 0.3 m height", 0.25 <= d_base <= 0.90, f"{d_base:.2f}")
    pt, wt = weld(v, t[groups == "trunk"])
    trunk_top = pt[:, 1].max()
    n_top, top_w = slice_clusters(pt, wt, trunk_top * 0.92)
    d_top = float(top_w.max()) if n_top else 0
    check("trunk is at least 1.5 m tall and tapers (top under 70% of the base thickness)", trunk_top >= 1.5 and 0 < d_top <= 0.7 * d_base,
          f"tall {trunk_top:.2f}, top {d_top:.2f}")
    counts, twig = [], np.array([])
    for frac in (0.45, 0.55, 0.65, 0.75, 0.85):
        n, widths = slice_clusters(p, w, height * frac)
        counts.append(n)
        if frac >= 0.65:
            twig = np.concatenate([twig, widths])
    check("branches fork repeatedly: some level in the crown is crossed by 30+ separate branches", max(counts) >= 30, f"crossings {counts}")
    check("branches thin out to twigs (median thickness in the upper crown under 4 cm)", len(twig) > 0 and np.median(twig) <= 0.05,  # the 1 cm grid adds about a centimetre
          f"{np.median(twig) if len(twig) else 0:.3f}")
    manifold, consistent = edge_quality(w)
    check("bark surfaces are closed: at least 97% of edges shared by exactly two faces", manifold >= 0.97, f"{manifold:.1%}")
    check("bark winding is consistent on at least 98% of shared edges", consistent >= 0.98, f"{consistent:.1%}")
    comp = components(len(p), w)
    a, b, c = p[w[:, 0]], p[w[:, 1]], p[w[:, 2]]
    area = np.linalg.norm(np.cross(b - a, c - a), axis=1) / 2
    vol = np.einsum("ij,ij->i", a, np.cross(b, c)) / 6
    comp_vol = np.bincount(comp, vol)
    comp_area = np.bincount(comp, area)
    outward = comp_area[comp_vol > 0].sum() / area.sum()
    check("bark faces are wound counter-clockwise seen from outside (95% of area)", outward >= 0.95, f"{outward:.1%}")

    rng = np.random.default_rng(0)
    pts, tri = sample_surface(p, w, 0.012, rng)
    # Separate bark pieces count as joined when they come within about 2 cm of each other.
    link_r, link_c = [], []
    for shift in (0.0, 0.5):
        cell = np.floor(pts / 0.02 + shift).astype(np.int64)
        cell -= cell.min(0)
        key = (cell[:, 0] * (cell[:, 1].max() + 1) + cell[:, 1]) * (cell[:, 2].max() + 1) + cell[:, 2]
        pair = np.unique(np.stack([key, comp[tri]], 1), axis=0)
        same = pair[:-1, 0] == pair[1:, 0]
        link_r.append(pair[:-1, 1][same])
        link_c.append(pair[1:, 1][same])
    link_r, link_c = np.concatenate(link_r), np.concatenate(link_c)
    n_comp = comp.max() + 1
    _, joined = connected_components(coo_matrix((np.ones(len(link_r)), (link_r, link_c)), shape=(n_comp, n_comp)), directed=False)
    root = joined[comp[np.argmin(a[:, 1])]]
    attached = comp_area[joined == root].sum() / area.sum()
    check("every branch is attached to the tree (99% of the bark area connects to the trunk)", attached >= 0.99, f"{attached:.1%}")

    # ---- leaves
    pl, wl = weld(v, t[leaf])
    lcomp = components(len(pl), wl)
    n_leaves = int(lcomp.max() + 1)
    check("at least 3,000 separate leaves", n_leaves >= 3000, str(n_leaves))
    vert_comp = np.zeros(len(pl), np.int64)
    vert_comp[wl.reshape(-1)] = np.repeat(lcomp, 3)
    usedl = np.unique(wl)
    lmin = np.full((n_leaves, 3), np.inf)
    lmax = np.full((n_leaves, 3), -np.inf)
    np.minimum.at(lmin, vert_comp[usedl], pl[usedl])
    np.maximum.at(lmax, vert_comp[usedl], pl[usedl])
    length = np.linalg.norm(lmax - lmin, axis=1)
    in_range = float(((length >= 0.03) & (length <= 0.20)).mean())
    check("leaves are leaf-sized: median 4-15 cm long, 90% within 3-20 cm", 0.04 <= np.median(length) <= 0.15 and in_range >= 0.9,
          f"median {np.median(length):.3f}, {in_range:.0%} in range")
    tris_per_leaf = np.bincount(lcomp, minlength=n_leaves)
    check("leaves have a shape: at least 4 triangles each (median)", np.median(tris_per_leaf) >= 4, f"median {np.median(tris_per_leaf):.0f}")
    dist, _ = cKDTree(pts).query(pl[usedl])
    near = np.full(n_leaves, np.inf)
    np.minimum.at(near, vert_comp[usedl], dist)
    on_twig = float((near <= 0.03).mean())
    check("leaves grow on the branches: 95% touch bark within 3 cm", on_twig >= 0.95, f"{on_twig:.1%}")
    la, lb, lc = pl[wl[:, 0]], pl[wl[:, 1]], pl[wl[:, 2]]
    nrm = np.cross(lb - la, lc - la)
    larea = np.linalg.norm(nrm, axis=1)
    nrm = nrm[larea > 0] / larea[larea > 0][:, None]
    spread = np.linalg.eigvalsh((nrm[:, :, None] * nrm[:, None, :]).mean(0))[-1]
    check("leaves face many directions (not all parallel)", spread <= 0.75, f"largest orientation share {spread:.2f}")
    centre = (lmin + lmax) / 2
    low = float(np.percentile(centre[:, 1], 2))
    check("foliage is in the crown: no leaves on the lowest 15% of the tree", low >= 0.15 * height, f"lowest leaves at {low:.2f} m")
    # A natural tree is irregular: mirrored or rotated, its foliage does not land on itself.
    cell = np.floor(centre / 0.4).astype(np.int64)

    def overlap(other):
        keys = {tuple(k) for k in cell}
        return len(keys & {tuple(k) for k in np.floor(other / 0.4).astype(np.int64)}) / max(len(keys), 1)
    sym = max(overlap(centre * [-1, 1, 1]), overlap(centre * [1, 1, -1]), overlap(centre[:, [2, 1, 0]] * [-1, 1, 1]))
    check("the tree is irregular (no mirror or quarter-turn symmetry)", sym <= 0.85, f"overlap {sym:.2f}")
    degenerate = 1 - (len(w) + len(wl)) / len(t)
    check("under 1% degenerate triangles", degenerate < 0.01, f"{degenerate:.2%}")
    finish()


main()
