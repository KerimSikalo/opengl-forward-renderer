# Erosion Scene (PRS)

`ErosionScene` (key **`1`**, "Erosion (PRS)") runs a real-time hydraulic
erosion simulation on top of the procedural terrain. The simulation itself
lives in a separate, renderer-independent library -
[PRS-Project](https://github.com/A1jichF/PRS-Project) - included as a git
submodule in `external/prs-erosion`.

The library implements the virtual pipe shallow-water model of
Mei, Decaudin and Hu (2007) on a 2D grid: rain/sources, outflow flux through
virtual pipes, water height and velocity, erosion and deposition, sediment
transport and evaporation. It is developed for the course *Paralelni
računarski sistemi* (sequential version first, then OpenMP + SIMD); the
renderer only visualises it.

---

## Getting the code

The submodule must be checked out, otherwise CMake stops with
`PRS erosion library not found`:

```bash
git clone --recursive https://github.com/KerimSikalo/opengl-forward-renderer.git ForwardRenderer
# or, in an existing clone:
git submodule update --init --recursive
```

To build against a local PRS-Project checkout instead (e.g. while changing
the simulation), point CMake at it:

```bash
cmake -S . -B build -DPRS_EROSION_DIR=../PRS-Project
```

Updating the simulation to the latest PRS-Project commit:

```bash
cd external/prs-erosion
git pull origin main
cd ../..
git add external/prs-erosion
git commit -m "build(erosion): update PRS-Project submodule"
```

---

## What happens each frame

1. `Simulation::run(stepsPerFrame)` - N simulation steps on the CPU.
2. Terrain heights `b` are copied back into the `TerrainHeightfield`
   (same row-major `z * W + x` layout, Y-up, world units).
3. `TerrainGenerator::RebuildDerivedData` recomputes normals, slope and
   material zones, `TerrainMeshBuilder::BuildMeshData` builds the vertices,
   and `MeshBuffer::UpdateVertices` rewrites the terrain VBO.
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
- 256² runs at roughly 45-50 FPS with 4 steps per frame on a laptop CPU
  (i7-1355U). The simulation is single-threaded for now; the parallel
  (OpenMP/SIMD) versions come from PRS-Project later.
