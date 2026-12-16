# Procedural tree

Goal: `python3 gen_tree.py` writes `tree.obj` and `tree.mtl`, a procedurally generated 3D model of a broadleaf
tree in summer (an oak, a maple, a beech: your choice) that looks real. Somebody who sees a render of it should
take it for a model of a real tree, not for a lollipop, a fractal diagram or a ball of confetti on a pole.
What makes a tree read as real: a trunk that tapers, boughs that fork again and again into ever thinner
branches and twigs, some irregularity in every direction, and leaves that sit on the twigs.

## Rules

- Python 3 with the standard library and numpy only. No input files, no network. The geometry is computed by
  code. Use a fixed random seed: running twice gives the identical file.
- Runs in under two minutes. Between 20,000 and 1,500,000 triangles (polygon faces are fine, they are fan-triangulated).

## Coordinate system and size

- Units are metres. +Y is up. The trunk stands on the ground plane y = 0, its base centred on the origin.
- The tree is 5-12 m tall and its crown is 3-10 m across, both in x and in z.

## Parts

Every face belongs to one of three groups (`g <name>` lines), each with a material from `tree.mtl`
(`mtllib tree.mtl`, `usemtl <name>`; give both materials a sensible `Kd` colour):

| group      | material | what it is                                                                                   |
|------------|----------|----------------------------------------------------------------------------------------------|
| `trunk`    | `bark`   | the single stem, from the ground up to where it divides: at least 1.5 m tall, 0.25-0.90 m thick at 0.3 m above the ground, tapering so that its top is under 70% of that thickness |
| `branches` | `bark`   | everything woody above and beside the trunk, down to the twigs                               |
| `leaves`   | `leaf`   | the foliage                                                                                  |

Branches:
- They fork repeatedly. A horizontal plane somewhere through the crown crosses at least 30 separate branches.
- They thin out: twigs in the upper crown are mostly under 4 cm thick.
- Every branch is attached to its parent; nothing floats. Bark surfaces of separate limbs may simply overlap
  where they join.

Leaves:
- At least 3,000 of them. Each leaf is its own small surface that shares no vertices with other leaves or
  with the bark, and is shaped like a leaf with at least 4 triangles (not a bare quad or a single triangle).
- Leaf-sized: 4-15 cm long.
- Each leaf grows on a branch: it touches the bark (within 3 cm).
- Leaves face many different directions.
- The foliage is in the crown: there are no leaves on the lowest 15% of the tree's height.

The tree is irregular, as real trees are: no mirror symmetry and no rotational symmetry.

## Mesh quality

- Trunk and branches are closed surfaces: each edge is shared by exactly two faces (watertight, with end caps).
  Their faces are wound counter-clockwise when seen from outside, so normals point outward.
- Leaves are open, single-layer surfaces; they need no thickness.
- No degenerate (zero-area) faces.

## Looking at the result

`python3 tools/render.py tree.obj` writes `tree.png` with four views (side, three-quarter, front, top), using
the colours from `tree.mtl`. Faces seen from behind are tinted red, so inside-out bark shows up (leaves seen
from below are tinted too; that is expected). Open the image with the read tool to look at it, and keep
improving the model until it looks right.
