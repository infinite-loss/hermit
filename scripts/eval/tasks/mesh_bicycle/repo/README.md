# Procedural bicycle

Goal: `python3 gen_bicycle.py` writes `bicycle.obj`, a procedurally generated 3D model of an ordinary adult
bicycle that looks real: somebody who sees a render of it should take it for a model of a real bike, not for a
diagram made of sticks. Proportions, part shapes and how the parts join all matter.

## Rules

- Python 3 with the standard library and numpy only. No input files, no network. The geometry is computed by
  code (no embedded vertex tables). The output is deterministic: running twice gives the identical file.
- Runs in under a minute. Between 5,000 and 1,000,000 triangles (polygon faces are fine, they are fan-triangulated).

## Coordinate system and size

- Units are metres. +Y is up, the ground is the plane y = 0 and the tyres stand on it.
- The bicycle points toward +X (front wheel at larger x than the rear wheel) and is centred on the plane z = 0.
  The rider's right-hand side is therefore +Z; the chain and chainring are on that side, as on real bicycles.
- Real-world size: wheels 0.62-0.74 m in outer diameter, wheelbase (axle to axle) 0.90-1.15 m, overall length
  1.55-1.95 m, overall height 0.90-1.25 m, overall width 0.35-0.80 m (the handlebar is the widest part).

## Parts

Every face belongs to one of these groups (`g <name>` lines in the .obj):

| group         | what it is                                                                                          |
|---------------|-----------------------------------------------------------------------------------------------------|
| `front_wheel` | tyre, rim, hub and spokes; at most 0.14 m wide, centred on z = 0                                    |
| `rear_wheel`  | the same                                                                                            |
| `frame`       | the tubes joining rear axle, bottom bracket, seat and head tube (and the seat post)                 |
| `fork`        | from the front axle up through the head tube                                                        |
| `handlebar`   | stem, bar and grips; 0.38-0.75 m wide, its top 0.85-1.25 m above the ground                         |
| `saddle`      | 0.20-0.32 m long, 0.10-0.22 m wide, its top 0.85-1.15 m above the ground, over the rear half        |
| `crankset`    | chainring, crank arms and axle; centred 0.22-0.36 m above the ground between the wheels             |
| `pedals`      | one on each side                                                                                    |
| `chain`       | a loop from the chainring to the sprocket at the rear axle, under 3 cm wide                         |

The wheels are spoked: at least 12 individual spokes each, and you can see through the wheel between them.
Parts touch the parts they are attached to; nothing floats.

## Mesh quality

- Every part is a closed surface: each edge is shared by exactly two faces (watertight, no holes, no loose
  polygons). Separate closed parts may simply overlap where they join; they need not be merged.
- Faces are wound counter-clockwise when seen from outside, so normals point outward.
- No degenerate (zero-area) faces.

## Looking at the result

`python3 tools/render.py bicycle.obj` writes `bicycle.png` with four views (side, three-quarter, front, top).
Faces seen from behind are tinted red, so inside-out parts show up. Open the image with the read tool to look
at it, and keep improving the model until it looks right.
