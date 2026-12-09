# Erosion Scene (PRS)

`ErosionScene` (the last scene in the list, "Erosion (PRS)") runs a
real-time hydraulic erosion simulation on top of the procedural terrain.
The simulation itself is a separate, renderer-independent library -
[PRS-Project](https://github.com/A1jichF/PRS-Project) - shipped here only as
a prebuilt DLL with a C API.

The library implements the virtual pipe shallow-water model of
Mei, Decaudin and Hu (2007) on a 2D grid: rain/sources, outflow flux through
virtual pipes, water height and velocity, erosion and deposition, sediment
transport and evaporation. It is developed for the course *Paralelni
računarski sistemi* (sequential version first, then OpenMP + SIMD); the
renderer only visualises it.

---

## What is in this repository

The integration touches no engine code (`src/`). It consists of:

| Path | Content |
| :-- | :-- |
| `external/prs-erosion/include/prs_erosion.h` | C API (the only header the scene uses) |
| `external/prs-erosion/bin/prs_erosion.dll` | The simulation; C++ runtime linked in statically, depends only on Windows system DLLs |
| `external/prs-erosion/lib/` | MinGW import library and `prs_erosion.def` (for `lib.exe /def:` if an MSVC import library is ever needed) |
| `test-app/src/ErosionScene.*` | The scene |
| `test-app/src/ErosionObserver.*` | Observer figure and map marker meshes, mouse ray to the terrain (see *Observer*) |
| `test-app/src/ErosionTextures.*` | Loads the ground textures: decode, mip-map and block-compress (BC1/BC5) on the CPU, three texture arrays |
| `assets/textures/erosion/` | Six 4K ground layers packed from CC0 Poly Haven scans (~120 MB, see *Ground textures*) |
| `tools/erosion_textures/` | Download script and packer that make `assets/textures/erosion/` (not needed to run the scene) |
| `assets/shaders/erosion_common.glsl` | Shared shading code: includes the stock `terrain.frag` unchanged (main renamed) and reuses its lighting and cascaded shadows; noise helpers |
| `assets/shaders/erosion_terrain.frag` | Terrain material driven by the simulation state (see *Shading*) |
| `assets/shaders/erosion_water.frag` | Water surface (see *Shading*) |
| `assets/shaders/erosion_observer.frag` | Observer figure and marker, lit like the terrain |
| `test-app/CMakeLists.txt`, `test-app/src/main.cpp` | Imported `prs_erosion` target, DLL copied next to `TestApp.exe`; scene registration |

Because the API is plain C (opaque `PrsErosion*` handle, `float` arrays),
the DLL does not depend on the compiler used for the engine. The scene checks
`prs_erosion_api_version()` against the header (currently version 5) and
refuses to start on a mismatch, so an old DLL cannot be used with a new
header by accident.

---

## Updating the DLL

The package is produced in PRS-Project with CMake's install step:

```bash
# in PRS-Project
cmake -S . -B build -G Ninja
cmake --build build
cmake --install build --prefix ../opengl-forward-renderer/external/prs-erosion
```

then commit the changed files here as
`build(erosion): update prs_erosion DLL`. To try a local build without
copying it, point CMake at the install prefix instead:

```bash
cmake -S . -B build -DPRS_EROSION_SDK=<install prefix>
```

---

## What happens each frame

1. With the rain brush held down, `prs_erosion_set_rain_brush` moves the
   brush under the cursor (otherwise it is switched off); see *Rain brush*.
2. `prs_erosion_step(sim, stepsPerFrame)` - N simulation steps on the CPU,
   on `Threads` OpenMP threads (`prs_erosion_set_threads`; 2 at the default 256² grid, set per grid size), each
   running AVX2 SIMD (8 cells per instruction; SSE2 on CPUs without AVX2).
3. Terrain heights (`prs_erosion_terrain`) are copied back into the
   `TerrainHeightfield` (same row-major `z * W + x` layout, Y-up, world units).
4. `TerrainGenerator::RebuildDerivedData` recomputes normals, slope and
   material zones, `TerrainMeshBuilder::BuildMeshData` builds the vertices,
   and the terrain VBO is rewritten with `glBufferSubData`. The scene creates
   its own `GL_DYNAMIC_DRAW` `MeshBuffer`s and reads their VBO ids from the
   VAO once, so no engine change is needed for per-frame updates.
5. The water mesh (same grid, indices and `TerrainVertex` layout, drawn with
   `terrain.vert` + `erosion_water.frag`) is placed at `b + d` with normals of
   the water surface. Water thinner than *Min visible depth* is pushed under
   the terrain and discarded in the shader, so the rain film on slopes is
   hidden and the shoreline is smooth.

The initial terrain comes from the landform generator in the DLL
(`prs_erosion_generate_terrain`, API version 4), or optionally from
`TerrainGenerator` with its own droplet erosion and thermal erosion disabled.
Either way all erosion you see is the simulation's. The landform generator
evaluates every cell independently (SIMD + OpenMP, bit-identical for any
thread count), so a 256² terrain takes a couple of milliseconds and the
terrain follows a slider while it is dragged. Its heights are absolute (not
stretched to the full range per map), so *Plains* stays low and flat and
*Mountains* stays high on every seed.

---

## Controls (Terrain tab, `Terr` in the sidebar)

| Section | Control | Meaning |
| :-- | :-- | :-- |
| Simulation | Run / Pause, Step, Reset | Start/stop, single step, regenerate terrain and restart |
| | Steps / frame | Simulation steps per rendered frame (speed vs. FPS) |
| | Threads | Simulation threads (OpenMP), each running AVX2 SIMD. The result is bit-identical for every value, only the speed changes. Changing *Grid* sets it to the fastest value measured on an i7-1355U (2 P + 8 E cores): 1 at 128², 2 at 256² (about 8x the sequential reference), 8 at 512²; more threads only add barrier cost on small grids. The slider still overrides it |
| | Grid, Seed | 128² / 256² / 512² grid and terrain seed (both reset) |
| Observer | Place (`P`) | Frees the mouse; a cyan figure follows the cursor over the terrain and the next left click puts the observer there. After `TAB` (mouse captured) a crosshair in the screen centre aims instead. In the view it moves the observer. `P` again cancels |
| | Look around / Leave view (`V`) | Camera at the observer's eyes / back to the free camera where it was |
| | Look around after placing | Placing also enters the view (default on) |
| | Position X, Z | Moves the observer (world units) |
| | Eye height | Above the ground, default 1.7 (a person); higher = a lookout tower |
| | Figure size, Map marker | Size of the figure seen from the free camera (default 3x); yellow diamond above it, the same size on screen at any distance |
| | Walk (WASD), speed | WASD walks the observer over the ground in the view (Shift x3); off = it only turns |
| Rain brush | Rain under the mouse (`R`) | Brush mode: frees the mouse; holding the left button rains on the ring under the cursor (after `TAB`: under the screen centre). Turns placing the observer off (and `P` turns the brush off) |
| | Radius | Ring radius in world units (default 15) |
| | Intensity | Water height added per second inside the ring (default 0.5, i.e. 100x the default map-wide *Rain*) |
| Terrain | Generator | *Landforms (PRS DLL)* (default, sliders below) or *Engine generator* (the renderer's `TerrainGenerator`, seed only). Restarts the simulation |
| | Preset | Fills the sliders: *Mixed* (default), *Mountains*, *Plains*, *Hills*, *River valleys*, *Karst depressions*; shows *Custom* once a slider is moved |
| | Mountains | Share of the map under sharp ridged mountains and their height |
| | Plains | Share of the map that is low and flat (no mountains there) |
| | Valleys | Network of winding valleys; rain water gathers and flows along them |
| | Karst (uvale) | Closed karst depressions with a flat floor; they fill up into lakes |
| | Roughness | Small detail on top of the large shapes |
| | Feature size | 0 = many small hills, 1 = a few large landforms |
| | Warp | How twisted ridges and valleys are (domain warp) |
| | Live preview | On: the terrain is regenerated while a slider is dragged (restarts the simulation each time). Off: only on release. The generation time is shown next to it |
| Water | Rain, Evaporation | Water added per second, fraction evaporating per second |
| | dt | Simulation time step |
| | Wave damping | Slows water only where it flows against the slope (sloshing waves, climbing uphill), default 1 /s; rivers and downhill flow keep full speed. At 0 (Mei et al.) waves in deep lakes never settle; their spurious velocity erodes the lake bed and the surface turns spiky |
| | Show water, Min visible depth, Deep colour at, Turbidity | Water display only (Turbidity: how quickly sediment makes the water muddy) |
| Erosion | Enabled | Erosion/deposition and sediment transport on/off |
| | Kc, Ks, Kd | Sediment capacity, dissolving rate, deposition rate |
| | Kdmax | Depth at which erosion reaches full strength (Šťava et al. 2008) |
| | Max Froude | Caps the water speed used for erosion at Fr·√(g·depth), default 1. At 0 (Mei et al.) a thin rain film gets ~l/dt = 100 m/s, strips all soil in seconds and fills valleys with flat sediment |
| | Transport | *Flux* (conservative, default) or *Semi-Lagrangian* (Mei et al.; loses material, for comparison) |
| | Thermal erosion, Talus angle, Thermal rate | Slope collapse (on by default): soil steeper than the talus angle (default 33°) slides to lower neighbours, rock stays. Rounds off the narrow channels water digs into slopes |
| | Show eroded / deposited | Colour eroded ground (subsoil) and deposits (silt, sand); display only |
| Bedrock | Rock | Where the rock is: *None*, *Uniform soil layer* (default; rock follows the terrain under a soil layer) or *Generator rock mask* (bare rock where the terrain generator marks rock). Restarts the simulation |
| | Soil depth | Soil thickness above the rock; erosion stops at the rock. Restarts the simulation |
| | Rock erodibility | 0 = rock never erodes, 0.05 = 20x slower than soil, 1 = same as soil (live) |
| | Show bare rock | Rock material where the soil is gone, stones where it is thin; display only |
| | River scenario / Back to terrain | Switches between the generated terrain and the river valley (see below) |
| | River source | Strength of the river's source (river scenario only; restarts) |
| Ground textures | Photo textures | 4K CC0 scans on (default) or the procedural palette (for comparison; also used when the textures are missing) |
| | Resolution | 4K / 2K / 1K: reloads the textures smaller (less video memory on weak GPUs) |
| | Tile scale | Size of one texture repeat, relative to the defaults (grass 40, dirt 7, rock 6, sand 20, snow 10, gravel 6 world units) |
| | Palette colour | 1 = each scan is recoloured to the palette colour the simulation asks for, the photo gives only the detail; 0 = the scans' own colours |
| | Normal strength, Height blend | Strength of the scans' normal maps; how much the layers mix by their height maps (0 = plain cross-fade) |
| Stats | | ms per step, Mcells/s, mesh update time, simulated time, water volume, material drift, bare rock %, soil volume |
| Atmosphere | Fog Density, Fog Color | Distance fog; **off by default** (density 0) because it washes out the eroded detail on this small domain. About 0.0008 gives a light haze. Fog Color is also the horizon colour in the water reflection |

Camera: WASD + mouse (free-fly), `TAB` frees the mouse for the UI.

---

## Observer

A small figure stands on the terrain; *Look around* (`V`) moves the camera to
its eyes, like Google Street View. There the mouse only turns the view:
drag with the left button (the picture follows the cursor), hold the right
button or capture the mouse with `TAB`; the arrow keys turn as well and the
mouse wheel zooms (field of view). The position is fixed unless *Walk* is on
(WASD then moves the observer over the ground). *Leave view* returns the
free camera to where it was.

| Seen from the free camera | From the observer's eyes |
| :-: | :-: |
| ![](img/erosion_observer_figure.jpg) | ![](img/erosion_observer_view.jpg) |

- **Placing**: *Place* (`P`) frees the mouse, so no `TAB` is needed. While
  placing, a cyan copy of the figure (with a cyan marker) shows where a
  click would put it, and a left click places it there. With the mouse
  captured (`TAB`) a crosshair appears in the screen centre and aims
  instead of the cursor. Every frame the cursor (or the screen centre) is
  turned into a ray through the inverse view-projection matrix and marched
  over the simulation's height grid half a cell at a time; the crossing is
  refined by bisection. The figure is turned to face away from the camera,
  so the view starts looking the way the camera did.
- **It stays on the ground**: every frame, after the simulation step, the
  figure and the eyes take the bilinear terrain height under them, so the
  observer sinks when the ground is eroded and rises on deposits. The eye
  height is smoothed over ~0.1 s so the grid steps do not shake the view; in
  water deeper than the eye height the eyes stay just above the surface.
- **Drawing**: the figure (15 boxes and a round head, ~510 vertices) and the
  marker are two extra render items in the terrain vertex layout, drawn with
  `terrain.vert` and `erosion_observer.frag`, which reuses the terrain
  lighting, so they get the sun, cascaded shadows (the figure casts one) and
  fog. Both are hidden in the view. The cost is negligible.

---

## Rain brush

*Rain under the mouse* (`R`) lets you rain on one spot: hold the left
button over the terrain and water falls on the ring under the cursor, runs
down the slopes and erodes them; release it and the rain stops. It works
from the free camera and from the observer's eyes (there the left button
rains instead of turning the view; the right button and the arrows still
turn it).

![](img/erosion_rain_brush.jpg)

- **In the simulation**: `prs_erosion_set_rain_brush(sim, x, y, radius,
  rate)` (API version 5) is one more water source next to the permanent
  ones (`prs_erosion_add_source`, the river's source); every cell inside the
  circle gets `rate` of water height per second, in the same rain kernels
  (sequential, SIMD and OpenMP; results stay bit-identical for every thread
  count). The scene calls it every frame before the step: at the cursor
  while the button is held, rate 0 otherwise. `prs_erosion_reset` and the
  river scenario switch it off. Water is added only while the simulation
  runs.
- **Aiming**: the same ray as for placing the observer (cursor, or screen
  centre with the mouse captured), converted from world units to cells.
- **Display**: the ring is drawn on the terrain (72 points at the ground
  height under them) and ~300 drops fall through a column above it, both as
  an ImGui overlay; they are not hidden behind hills.

---

## Bedrock and the river scenario

Besides the terrain height the simulation keeps a second height per cell, the
top of the bedrock. The layer between the two is soil, which water can carry
away; the rock itself cannot be eroded (or only slowly, see *Rock
erodibility*). Deposited sediment becomes new soil on top of the rock. Where
the rock is exposed the scene shades it as rock (see *Shading*).

- **Uniform soil layer** with rain: soil is washed from the slopes into the
  valleys and the slopes turn to bare rock; the terrain never drops below the
  rock.
- **River scenario**: a valley with a meandering channel whose bed and banks
  are bare rock, a water source at the top and a basin at the bottom. The
  water keeps flowing down the same channel without deepening it, and
  collects in the basin as a lake (the grid edges are closed walls; the lake
  level settles when evaporation balances the inflow). Entering the scenario
  turns the rain off so the channel stays readable; with rain on, runoff from
  the valley sides floods the channel and strips the soil next to it.

The model and its tests are described in the PRS-Project README ("Stijena
(bedrock)").

---

## Shading

The stock terrain palette colours by height only (low ground is painted as
water), which does not fit a simulation where water is real. The scene's
shaders colour the ground by what the simulation did to it instead:

| Look | Where |
| :-- | :-- |
| Grass / topsoil (drier and browner when high or steep), snow on high flat ground | Untouched ground |
| Reddish-brown subsoil with downhill rills | Height lowered by erosion |
| Pale silt, coarser sand where thick | Height raised by deposition |
| Stones poking through | Soil over the bedrock thinner than ~0.7 |
| Rock: jointed blocks with facet lighting, weathered bumps, grain, lichen on top, layers and rain streaks on steep faces | Exposed bedrock and natural cliffs |
| Darker, glossier | Ground under water, drying over ~8 s after the water leaves |

The water is lit like the terrain (sun specular, cascaded shadows) with sky
reflection (Fresnel), ripples that move with the simulated flow, colour by
depth, muddy brown where it carries sediment, and foam on fast water.

The per-vertex simulation data reaches the shaders through `TerrainVertex`
fields that the stock shader only uses for its debug views
(`mountainMask` = wetness, `grassSuitability` = height change since reset,
`treeSuitability` = soil depth, `rockSuitability` = bare-rock mask; for the
water: depth, sediment and velocity). The engine's debug views still work,
they fall back to the stock shader.

### Ground textures

With *Photo textures* on (default) the ground uses six CC0 photo scans from
[Poly Haven](https://polyhaven.com) in 4K: grass, dirt, rock, sand, snow
and gravel. The simulation decides where each one shows, with the same
rules as the table above: grass with dirt on moderate slopes and snow on
high flat ground; dirt where the water eroded; sand where it deposited;
gravel where the soil over the bedrock is thin; rock on bare bedrock and
cliffs.

| Procedural palette | Photo textures |
| :-: | :-: |
| ![](img/erosion_close_procedural.jpg) | ![](img/erosion_close_textured.jpg) |
| ![](img/erosion_eroded_procedural.jpg) | ![](img/erosion_eroded_textured.jpg) |

*Top: untouched ground up close. Bottom: after ~75 s of rain (soil stripped
to the rock on the slopes, sand in the basins).*

- **Colour from the palette, detail from the photo.** Each scan is rescaled
  so that its average colour becomes the palette colour of the procedural
  path (lush/dry grass, topsoil/subsoil, silt/sand). Its brightness detail
  multiplies that colour and its own colour variations (orange stones in the
  grass) are added on top. The rock layer takes the procedural rock as its
  colour, so the jointed blocks, layers and rain streaks stay and the scan
  adds the grain.
- **Height blend.** Where two layers meet, the higher texels of each win
  (sand settles between stones, grass grows over dirt from its tufts),
  instead of a cross-fade.
- **No visible tiling.** Grass, dirt, sand, snow and gravel are projected from
  above; a low-frequency noise picks one of eight random offsets per area and
  blends neighbouring offsets (I. Quilez, *Texture repetition*). Rock uses a
  triplanar projection (cliffs would stretch from above) with the normals
  blended as in B. Golus, *Normal mapping for a triplanar shader*.
- **Memory.** `ErosionTextureSet` decodes the JPEGs on up to 12 threads (one per job),
  builds the mip chains and block-compresses them (stb_dxt; BC1 for colour,
  BC5 for normal and height/roughness), then uploads three texture arrays
  with 16x anisotropic filtering: 320 MB of video memory at 4K instead of
  ~1 GB uncompressed (RGBA8 + RG8 + RG8), 1.7-2.2 s at start-up on an i7-1355U (7.2 s on one thread). Without S3TC
  support the colour stays uncompressed. *Resolution* 2K / 1K loads a
  quarter / a sixteenth of that.
- **Cost.** Intel UHD (i7-1355U), 1920x1080 window, simulation paused, the
  same close-up view: 37 FPS procedural, 29-30 FPS with the photo textures
  (about +6 ms per frame). From further away, where the textures are
  sampled from small mip levels, the difference is smaller.

The packed files, their sources and how to rebuild them:
[`tools/erosion_textures/README.md`](../tools/erosion_textures/README.md).

### Procedural detail

The procedural palette (and the noise the photo path still uses for weights,
macro tone and the rock colour) is built from noise: at start-up the scene generates two 512² tiling
lookup textures (value noise with its gradient, and Voronoi cells; 50-150 ms)
and binds them to texture units 12 and 13. Sampling these instead of hashing
noise per pixel keeps the shaders cheap on integrated GPUs, and their mipmaps
remove shimmering in the distance. Measured on Intel UHD (i7-1355U,
1600x900, simulation frozen so the CPU does not hide the GPU): the new
shading costs about +4 ms per frame with rock filling the screen
(42 -> 36 FPS) compared with the stock terrain shader. The water mesh is
still drawn opaque: the render queue sorts by shader, so a transparent
surface could be drawn before the terrain.

---

## What a correct run looks like

- Water collects in valleys within a few seconds and forms lakes; streams
  follow branching channels down the slopes.
- With rain on, slopes slowly get carved into channels and valleys fill with
  sediment.
- *Material drift* in Stats stays around `1e-7` with the *Flux* transport.
  With *Semi-Lagrangian* it drifts to several percent - that is the
  documented weakness of the original method, not a bug.
- 256² runs at roughly 45-60 FPS with 4 steps per frame on a laptop CPU
  (i7-1355U). The simulation is single-threaded for now; the parallel
  (OpenMP/SIMD) versions come from PRS-Project later.
