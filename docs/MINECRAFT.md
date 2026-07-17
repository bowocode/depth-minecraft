# Minecraft voxel export

`depth-minecraft` turns a single photo into a vanilla-loadable Minecraft **Java Edition structure file** (`.nbt`) — the same format a Structure Block saves and loads. No mods required.

```
photo.jpg ──▶ depth + camera pose ──▶ 3D point cloud ──▶ voxel grid ──▶ colored blocks ──▶ scene.nbt
```

## Quickstart

```sh
cmake -B build -DDA_BUILD_CLI=ON -DDA_GGML_METAL=ON   # or -DDA_GGML_CUDA=ON / no flag for CPU
cmake --build build -j

./build/examples/cli/dm-cli depth \
    --model models/depth-anything-small-f32.gguf \
    --input photo.jpg \
    --minecraft scene.nbt
```

Then load `scene.nbt` into a Minecraft world:

- **Structure Block** — place a Structure Block, set mode to *Load*, point it at `scene.nbt`
  (drop the file in `<world>/generated/<namespace>/structures/` or load via data pack), and load.
- **`/place`** — `/place structure <namespace>:<path>` after the file is in a data pack.

The structure is axis-aligned to ≤48 along its longest axis (the Structure Block's load limit).

## How it works

1. **Depth + pose.** The same native depth+pose pipeline that powers `--glb` runs first,
   producing the per-pixel metric depth, confidence, extrinsics/intrinsics, and the
   processed-resolution RGB.
2. **Back-projection.** Depth is back-projected into a world point cloud with per-point
   color (reusing `back_project`, the same routine the `.glb`/COLMAP writers use). The
   cloud is aligned to the first camera (glTF convention: +X right, +Y up, +Z toward
   viewer) and centered on the per-axis median — identical to `write_glb`.
3. **Voxelization.** The aligned cloud is quantized to an integer block grid. The longest
   axis gets `size` blocks (default 48); the other axes keep their aspect ratio, so a
   non-square photo stays non-square. Each cell accumulates the RGB of the source pixels
   that fall into it, then the average color is matched to the nearest block in a curated
   palette.
4. **Base fill.** By default each non-empty column is filled with `minecraft:stone` from
   its lowest surface block down to `y=0`, turning the sparse depth surface into a
   standing relief sculpture instead of floating colored dots.
5. **NBT.** The grid is serialized to a Minecraft Java structure NBT and gzip-compressed
   in place (big-endian NBT, RFC-1952 gzip with stored deflate blocks + CRC32 — no zlib
   dependency, matching the dependency-free ethos of the glb/COLMAP/PLY writers).

### Coordinate convention

The aligned point cloud's axes map to Minecraft blocks as:

| aligned axis | Minecraft axis | meaning |
|---|---|---|
| +X | X | image left–right |
| +Y | Y (up) | depth — how far the surface rises |
| +Z | Z | image top–bottom |

So the photo is laid flat on the ground plane (X/Z) and depth extrudes it upward (Y),
producing a relief sculpture you walk around in-world.

## Block palette

48 vanilla blocks, color-matched per voxel:

- **16 wool** colors (vivid, well-separated) — index 1–16
- **16 concrete** colors (slightly darker, more saturated) — index 17–32
- **16 neutrals/naturals** — stone, dirt, grass, sand, water, oak, smooth stone,
  cobblestone, stone bricks, terracotta, quartz, clay, deepslate, tuff, bedrock — index 33–48

`minecraft:air` is palette index 0 and is implied by absence (empty cells aren't written).
The base fill uses `minecraft:stone`.

All blocks are vanilla Minecraft Java — the `.nbt` loads with no mods.

## Options

`MinecraftOptions` (in `src/minecraft_export.hpp`) controls the export. The CLI currently
uses the defaults; exposing them as flags is a TODO:

| field | default | effect |
|---|---|---|
| `size` | 48 | blocks along the longest axis (Structure Block caps a loadable region at 48) |
| `conf_thresh` | 1.05 | adaptive confidence threshold floor (same semantics as `GlbOptions`) |
| `base_fill` | true | fill each column down to `y=0` with stone |
| `data_version` | 3578 | NBT DataVersion (1.20.4); the loader version-migrates |
| `max_blocks` | 0 | hard cap on block count (0 = no cap) |

The voxel grid is also hard-capped at 64 per axis; beyond that, use `/place` or split the scene.

## Verification

The exporter was validated end-to-end on the bundled `assets/samples/` photos:

```sh
# canonical NBT parse via nbtlib (pip install nbtlib)
python3 -c "import nbtlib; r=nbtlib.load('scene.nbt', gzipped=True); \
  print(list(r['size']), len(r['blocks']), len(r['palette']))"
```

- gzip stream is RFC-1952 valid (`gunzip -t`).
- Root compound has `DataVersion`, `size`, `palette`, `blocks`; NBT is fully consumed.
- All block positions are within `size`; every `state` indexes a valid palette entry.
- Structures come out ≤48 per axis, so they load via a Structure Block.

## License

MIT, same as upstream `depth-anything.cpp`. See [`NOTICES`](../NOTICES).
