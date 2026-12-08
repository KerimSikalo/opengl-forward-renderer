# Ground textures for the Erosion (PRS) scene

`assets/textures/erosion/` holds six ground layers packed from CC0 photo
scans. This folder has the two tools that make them; the scene itself only
needs the packed files.

| Layer | Poly Haven asset | Scan size | Tile in the scene |
| :-- | :-- | :-- | :-- |
| grass  | [rocky_terrain_02](https://polyhaven.com/a/rocky_terrain_02) (Amal Kumar) | 90 m, aerial | 40 units |
| dirt   | [brown_mud_dry](https://polyhaven.com/a/brown_mud_dry) (Rob Tuytel) | 1.3 m | 7 units |
| rock   | [rock_wall_02](https://polyhaven.com/a/rock_wall_02) (Rob Tuytel) | 2 m | 6 units |
| sand   | [coast_sand_01](https://polyhaven.com/a/coast_sand_01) (Rob Tuytel) | 15 m, aerial | 20 units |
| snow   | [snow_02](https://polyhaven.com/a/snow_02) (Rob Tuytel) | 2 m | 10 units |
| gravel | [river_small_rocks](https://polyhaven.com/a/river_small_rocks) (Rob Tuytel, Rico Cilliers) | 2.9 m | 6 units |

All Poly Haven assets are [CC0](https://polyhaven.com/license): free for any
use, no attribution required (credited here anyway).

## Packed format (per layer, 4096², JPEG)

| File | Content |
| :-- | :-- |
| `<layer>_albedo.jpg` | colour (sRGB) with the scan's ambient occlusion folded in at half strength |
| `<layer>_normal.jpg` | R, G = tangent-space normal x, y (OpenGL convention); B = height, stretched to the full range |
| `<layer>_rough.jpg`  | roughness |

The normal's z is rebuilt in the shader, so normal + height share one file.
That file is written at quality 95, where stb_image_write keeps full-resolution
chroma (4:4:4), so the three channels do not bleed into each other. 18 files,
~120 MB (the raw Poly Haven maps, five per layer, are ~220 MB).

At start-up `ErosionTextureSet` (`test-app/src/ErosionTextures.cpp`) decodes
them on up to 12 threads (one per job), builds the mip chains (sRGB-correct for the colour),
block-compresses them (stb_dxt: BC1 for colour, BC5 for normal and
height/roughness) and uploads three texture arrays: ~320 MB of video memory
at 4K instead of ~1 GB uncompressed (RGBA8 + RG8 + RG8), loaded in 1.7-2.2 s on an i7-1355U (the CPU part takes 7.2 s on one thread; `ErosionTextureBench`, results in `results/`). The
*Resolution* setting in the scene loads 2K or 1K instead.

## Rebuilding the packed textures

```powershell
# 1. Download the 4K source maps (~220 MB) into build/erosion_texture_sources
powershell -ExecutionPolicy Bypass -File tools/erosion_textures/download_sources.ps1

# 2. Build and run the packer
cmake --build build --target ErosionTexturePack
build/test-app/ErosionTexturePack.exe build/erosion_texture_sources assets/textures/erosion
```

To use a different scan for a layer, change its asset id in
`download_sources.ps1` and its tile size in `kTileSize` in
`assets/shaders/erosion_terrain.frag`. The layer order (grass, dirt, rock,
sand, snow, gravel) is the same in the script, the packer, the loader and
the shader.

## Measuring the loading

`load_bench.cpp` times the CPU part of the loading (decode, mip-map,
compress; no window needed) for 4K/2K/1K and 1-12 threads, interleaved,
1-thread runs pinned to CPU 0:

```powershell
cmake --build build --target ErosionTextureBench
build/test-app/ErosionTextureBench.exe assets/textures/erosion --csv tools/erosion_textures/results/load_bench.csv
```

`results/load_bench.csv` (i7-1355U, charger, "Best performance", 5 rounds):
4K takes 7.2 s on one thread, 3.9 s on 2, 2.3 s on 8 and 1.8 s on 12
(4.0x). 2K and 1K are not much faster (1.1 s and 0.9 s on 12 threads),
because the 4K JPEGs are always decoded in full (~2.1 thread-s); a smaller
size saves compression and video memory.
