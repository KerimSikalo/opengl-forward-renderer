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
| `test-app/CMakeLists.txt`, `test-app/src/main.cpp` | Imported `prs_erosion` target, DLL copied next to `TestApp.exe`; scene registration |

Because the API is plain C (opaque `PrsErosion*` handle, `float` arrays),
the DLL does not depend on the compiler used for the engine.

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

1. `prs_erosion_step(sim, stepsPerFrame)` - N simulation steps on the CPU.
2. Terrain heights (`prs_erosion_terrain`) are copied back into the
   `TerrainHeightfield` (same row-major `z * W + x` layout, Y-up, world units).
3. `TerrainGenerator::RebuildDerivedData` recomputes normals, slope and
   material zones, `TerrainMeshBuilder::BuildMeshData` builds the vertices,
   and the terrain VBO is rewritten with `glBufferSubData`. The scene creates
   its own `GL_DYNAMIC_DRAW` `MeshBuffer`s and reads their VBO ids from the
   VAO once, so no engine change is needed for per-frame updates.
4. The water mesh (same grid and indices, `VertexPC`, `basic` shader) is
   placed at `b + d` and shaded by depth. Water thinner than *Min visible
   depth* is pushed under the terrain so the rain film on slopes is hidden.

The initial terrain comes from `TerrainGenerator` with its own droplet
erosion and thermal erosion disabled, so all erosion you see is the
simulation's.

---

## Controls (Terrain tab, `Terr` in the sidebar)

| Section | Control | Meaning |
| :-- | :-- | :-- |
| Simulation | Run / Pause, Step, Reset | Start/stop, single step, regenerate terrain and restart |
| | Steps / frame | Simulation steps per rendered frame (speed vs. FPS) |
| | Grid, Seed | 128² / 256² / 512² grid and terrain seed (both reset) |
| Water | Rain, Evaporation | Water added per second, fraction evaporating per second |
| | dt | Simulation time step |
| | Show water, Min visible depth, Deep colour at | Water display only |
| Erosion | Enabled | Erosion/deposition and sediment transport on/off |
| | Kc, Ks, Kd | Sediment capacity, dissolving rate, deposition rate |
| | Kdmax | Depth at which erosion reaches full strength (Šťava et al. 2008) |
| | Transport | *Flux* (conservative, default) or *Semi-Lagrangian* (Mei et al.; loses material, for comparison) |
| Stats | | ms per step, Mcells/s, mesh update time, simulated time, water volume, material drift |

Camera: WASD + mouse (free-fly), `TAB` frees the mouse for the UI.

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
