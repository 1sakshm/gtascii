# gtascii: technical note

*A software 3D engine and authoritative multiplayer simulation that draws into a terminal.*
All numbers below were measured on an AMD Ryzen 7 5800HS laptop (Windows 11, GCC 14, CMake Release build with `-O3`,
one thread for rendering), with the tools in this repository. Rerun them with `gtascii-bench` and
`gtascii --autopilot`.

## 1. Rendering pipeline

Each frame goes through five stages, all on the CPU, with no dependencies (`engine/Graphics/Renderer.cpp`).

1. **Transform.** Every mesh is an indexed triangle list with one material per triangle. Vertices go from
   model to world to clip space with one 4×4 matrix; normals go through the matching normal matrix.
2. **Cull and clip.** Meshes whose bounding box misses the view frustum are skipped. Back faces are
   culled in world space. Triangles that cross the frustum are clipped in homogeneous coordinates against
   all six planes, so geometry passing through the camera is handled exactly.
3. **Rasterise.** Triangles are scan-converted with edge functions into a **sub-sampled G-buffer**: 2×2
   samples per terminal cell, each storing view depth, normal, world position and material. Interpolation is
   perspective-correct, and a z-buffer resolves overlaps. A terminal cell is about twice as tall as it is
   wide, so the projection uses a cell aspect of 2.
4. **Shade and resolve.** Each sample is lit once (sun and sky light set by the time of day, up to 16 nearest point lights,
   a fill light from the viewer, fog). The four samples of a cell are averaged; the brightness picks a glyph
   from the material's character ramp (`" .:-=+*#%@"` by default), and the colour sets the glyph's 24-bit
   foreground and background. Silhouette edges are darkened from the depth buffer. Empty cells show a sky
   gradient with clouds.
5. **Present.** `AnsiPresenter` compares the frame with the previous one and writes escape codes only for
   cells that changed: cursor moves, colour changes and UTF-8 glyphs, wrapped in synchronized-output
   markers so the terminal never shows a half-drawn frame.

### Frame time against triangle count

`gtascii-bench render`: a 6×6 grid of spheres on a floor, with sphere detail raised step by step, at three
terminal sizes. Median of 90 frames. *Draw* is stages 1–3, *resolve* is stage 4, *encode* is stage 5.

| Triangles submitted | Rasterised | 120×36: draw / total | 160×48: draw / total | 240×67: draw / total |
|---:|---:|---:|---:|---:|
| 1,740 | 822 | 0.5 / 2.1 ms | 1.1 / 4.6 ms | 1.4 / 7.6 ms |
| 8,076 | 3,779 | 1.1 / 2.6 ms | 1.5 / 4.5 ms | 2.2 / 8.1 ms |
| 34,572 | 16,199 | 2.9 / 4.5 ms | 4.3 / 7.8 ms | 4.5 / 10.4 ms |
| 142,860 | 66,969 | 9.6 / 11.2 ms | 11.2 / 14.2 ms | 11.7 / 17.5 ms |
| 580,620 | 272,567 | 34.3 / 35.9 ms | 46.0 / 49.5 ms | 41.1 / 47.2 ms |
| 1,726,572 | 810,771 | 100.4 / 102.0 ms | 129.3 / 133.1 ms | 103.9 / 109.7 ms |

- **Draw time is linear in triangles**: about 0.06 ms per 1,000 submitted, roughly 15 million triangles
  submitted and 7 million rasterised per second on one core. At a 60 fps budget (16.7 ms) that allows about
  150,000 triangles at 160×48.
- **Resolve and encode depend only on the number of cells**: about 1.4 ms at 120×36 (4,320 cells), 3.0 ms at
  160×48 (7,680) and 5.0 ms at 240×67 (16,080), whatever the triangle count. Shading is deferred, so each
  sample is lit once no matter how many triangles overlap it.
- **Terminal output is about 10 bytes per changed cell**: 42 KB, 73 KB and 140 KB per frame here, because
  the camera moves and nearly every cell changes. At 60 fps that is 2.5–8.4 MB/s into the terminal, which is
  why terminal speed, not the renderer, usually sets the frame rate (see the README's tips).

**The real city** (`gtascii --autopilot --frames 300 --size 160x48`): 300 frames in 5.0 s at 59.8 fps,
11.3 ms of work per frame (simulation, rendering and presenting), **about 14,000 triangles per frame**,
92.8 KB of terminal output per frame.

## 2. Netcode

The server is authoritative and simulates everything at **30 Hz**: players, cars, pedestrians, police,
projectiles and missions (an entity-component-system registry in `server/`). Single player runs the same
server inside the client.

- **Two channels.** TCP carries reliable messages (join, chat, events, status). UDP carries the high-rate
  traffic: client inputs and server snapshots.
- **Inputs.** The client samples input every 1/60 s and sends one packet per sample. Each packet repeats the
  last 4 input frames, so a lost packet costs nothing.
- **Snapshots.** 20 times a second each client gets a snapshot: its own state plus the **60 nearest
  entities**, sorted by distance (projectiles count double so they are never dropped first).
- **Prediction and reconciliation.** The client runs the player with the same code as the server
  (`shared/PlayerSim`). When a snapshot acknowledges input *N*, it resets to the server's state at *N* and
  replays the newer inputs. Other entities are drawn 100 ms in the past, interpolated between snapshots.

### Bandwidth per player

`gtascii-bench net`: the real `ServerWorld` with traffic and pedestrians, *n* players running in circles,
20 simulated seconds; every snapshot is encoded with the real protocol encoder. Rates include 28 bytes of
IPv4 + UDP headers per datagram.

| Players | Snapshot size (avg / max) | Entities per snapshot | Down per player | Up per player | Server upload, total |
|---:|---:|---:|---:|---:|---:|
| 1 | 1,191 / 1,199 B | 59.5 | 195 kbit/s | 41 kbit/s | 0.2 Mbit/s |
| 2 | 1,193 / 1,200 B | 59.9 | 195 kbit/s | 41 kbit/s | 0.4 Mbit/s |
| 4 | 1,194 / 1,199 B | 60.0 | 196 kbit/s | 41 kbit/s | 0.8 Mbit/s |
| 8 | 1,189 / 1,199 B | 60.0 | 195 kbit/s | 41 kbit/s | 1.6 Mbit/s |
| 16 | 1,185 / 1,193 B | 60.0 | 194 kbit/s | 41 kbit/s | 3.1 Mbit/s |

- **Per-player bandwidth is flat, about 24 KB/s down**, because the 60-entity cap is reached even with one
  player (the city fills itself with traffic and pedestrians). The server's upload grows linearly with players.
- **Upstream is about 5 KB/s**: 57-byte input packets 60 times a second; the 4-frame redundancy is most of it.
- In a real single-player session the client received 100 KB and sent 16 KB in 5 seconds, including the
  start-up, consistent with these rates.
- **What would cut it further:** snapshots send full state for every entity. Delta encoding against the last
  acknowledged snapshot, and quantising positions and angles, would shrink them several times over.

## 3. Meshes: storage and validation

- **Storage.** `Mesh` (`engine/Graphics/Mesh.h`) is an indexed triangle list: a vertex array (position and
  normal), a `uint32` index array with 3 indices per triangle (counter-clockwise is the front), one
  `MaterialId` per triangle, and a bounding box. One mesh can mix materials, so a whole city chunk is one
  draw call. Flat-shaded primitives get their own vertices per face; smooth ones share vertices.
- **Sources.** Procedural builders (`MeshBuilder`: boxes, ellipsoids, cylinders, capsules, tori, with
  transforms applied to normals correctly) and a Wavefront OBJ loader (`ObjLoader`: `v`, `vn`, `f` with all
  index forms, negative indices, polygon fans, `usemtl`).
- **Validation.**
  - The OBJ loader rejects out-of-range and zero indices, faces with fewer than three vertices, and
    non-numeric or short vertices, with the line number in the error.
  - `validateMesh()` checks the structure: index count a multiple of 3, one material per triangle,
    indices in range, finite positions and normals, and bounds that cover every vertex. It also counts
    zero-area triangles and unused vertices, which are legal.
  - Zero-area triangles get a zero normal, not NaN, and the rasteriser skips any triangle whose screen
    area is below 1e-9.
- **Tests** (`tests/TestMeshDegenerate.cpp`, 6 cases): collinear and single-point triangles; malformed OBJ
  files; each structural error `validateMesh()` reports; and rendering of empty meshes, 10⁷-unit quads,
  triangles behind or through the camera, and vertices set to NaN and infinity. In every case the framebuffer
  stays finite and in bounds. The full suite is 124 tests.
