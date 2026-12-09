#pragma once

#include "scene/Scene.h"
#include "terrain/TerrainData.h"
#include "core/Material.h"
#include "core/Primitives.h"

#include "prs_erosion.h"
#include "ErosionTextures.h"

#include <glad/glad.h>

#include <cstdint>
#include <memory>
#include <vector>

class MeshBuffer;
class ShaderProgram;

/// Real-time hydraulic erosion on top of the procedural terrain.
///
/// The initial heightfield comes from the landform generator in prs_erosion.dll
/// (prs_erosion_generate_terrain: sliders for mountains, plains, valleys, karst
/// depressions, roughness, feature size and warp, plus presets; SIMD + OpenMP,
/// a few ms, so the terrain follows a slider while it is dragged), or from the
/// engine's TerrainGenerator (its own droplet erosion disabled) for comparison.
/// The simulation itself is prs_erosion.dll from PRS-Project
/// (C API in prs_erosion.h): virtual pipe shallow-water model (Mei et al. 2007)
/// with erosion, deposition, sediment transport and evaporation. Every frame the
/// scene runs a few simulation steps, copies terrain heights back into the
/// heightfield, rebuilds normals/material zones and rewrites the terrain and
/// water VBOs.
///
/// Bedrock: the simulation can keep a rock layer under the terrain that water
/// cannot erode. The scene chooses where the rock is (nowhere, under a uniform
/// soil layer, or following the generator's rock mask), offers a "river"
/// scenario with a bare-rock channel.
///
/// Shading (assets/shaders/erosion_*.frag, built on the stock terrain.frag):
/// the terrain colour comes from the simulation state (eroded subsoil,
/// deposited silt/sand, stones over thin soil, rock on exposed bedrock,
/// darker wet ground), drawn with six 4K CC0 photo textures
/// (ErosionTextures.h) or a procedural palette, and the water is lit with flow-following
/// ripples, sky reflection, depth colour, sediment turbidity and foam. The
/// per-vertex simulation data is packed into TerrainVertex fields the stock
/// shader only uses for debug views (see UpdateTerrainVertices).
///
/// The scene uses only the existing renderer API (no engine changes): the
/// vertex buffers are rewritten with glBufferSubData on the VBO ids read from
/// each MeshBuffer's VAO.
class ErosionScene : public Scene
{
public:
    ErosionScene() = default;
    ~ErosionScene() override;
    ErosionScene(const ErosionScene&)            = delete;
    ErosionScene& operator=(const ErosionScene&) = delete;

    bool Setup();
    void OnUpdate(float deltaTime, IInputProvider& input) override;
    bool HasTerrainTab() const override { return true; }
    void OnTerrainTabUI() override;
    void OnImGuiRender() override;

private:
    void ResetSimulation();
    /// Landform heights for the current grid into `out` (m_landform + m_seed).
    void GenerateLandformHeights(std::vector<float>& out);
    /// New landform terrain into the existing simulation (same grid): cheaper
    /// than ResetSimulation, used while a terrain slider is dragged. Falls back
    /// to ResetSimulation when the grid, scenario or source does not allow it.
    void RegenerateTerrain();
    void ApplyBedrock();
    void SyncHeightfieldFromSimulation();
    void RebuildMeshes(bool recreateBuffers);
    void PackTerrainShadingData(float deltaTime);
    void UpdateTerrainVertices(float deltaTime);
    void UpdateWaterVertices();
    void ApplyMaterialUniforms() const;
    void CreateNoiseTextures();
    void BindNoiseTextures() const;
    void CreateObserver();
    void UpdateObserver(float deltaTime, IInputProvider& input);
    void SetObserverView(bool on);
    /// Moves the figure to a world point on the ground (clamped to the domain).
    void PlaceObserver(glm::vec3 point);
    /// Rain brush: where the cursor (or the crosshair) hits the terrain;
    /// sets prs_erosion_set_rain_brush before the simulation step.
    void UpdateRainBrush(float deltaTime, IInputProvider& input);
    /// Ring on the terrain and falling drops (ImGui overlay).
    void DrawRainBrushOverlay();

    // ── Terrain generation (initial state) ───────────────────────────────────
    TerrainGenerationSettings     m_genSettings;
    TerrainClassificationSettings m_classSettings;
    TerrainHeightfield            m_heightfield;
    TerrainMeshData               m_meshData;
    int                           m_gridSize = 256;
    int                           m_seed     = 42;
    /// Where the initial terrain comes from: our landform generator in
    /// prs_erosion.dll (default) or the engine's TerrainGenerator.
    enum TerrainSource { TerrainLandform = 0, TerrainEngine };
    int                           m_terrainSource  = TerrainLandform;
    PrsTerrainSettings            m_landform{};          ///< Slider values (seed comes from m_seed)
    int                           m_landformPreset = 0;  ///< Last chosen preset (UI only)
    bool                          m_liveTerrain    = true; ///< Regenerate while a slider is dragged
    double                        m_genMs          = 0.0;  ///< Last terrain generation time [ms]

    // ── Simulation (prs_erosion.dll) ─────────────────────────────────────────
    struct SimDeleter
    {
        void operator()(PrsErosion* sim) const { prs_erosion_destroy(sim); }
    };
    std::unique_ptr<PrsErosion, SimDeleter> m_sim;
    PrsErosionParams                        m_params{};
    bool                                    m_running       = true;
    int                                     m_stepsPerFrame = 4;
    double                                  m_material0     = 0.0;
    /// Simulation threads (prs_erosion_set_threads): 1 = one thread, > 1 =
    /// OpenMP; every thread runs AVX2 (SSE2 without AVX2). Results are identical
    /// for every value, only the speed changes. Reset to the fastest value for
    /// the grid whenever the grid changes (DefaultThreadsForGrid in the .cpp:
    /// 1 / 2 / 8 for 128 / 256 / 512); 2 matches the default 256 grid.
    int                                     m_threads       = 2;

    // ── Bedrock and scenario ─────────────────────────────────────────────────
    enum BedrockMode { BedrockNone = 0, BedrockUniformSoil, BedrockRockMask };
    int              m_bedrockMode  = BedrockUniformSoil; ///< Default: soil layer of m_soilDepth over rock
    float            m_soilDepth    = 1.0f;  ///< Soil thickness above the rock (world units)
    bool             m_riverMode    = false; ///< River scenario replaces the generated terrain
    PrsRiverSettings m_river{};
    float            m_rainBeforeRiver = 0.0f;

    // ── GPU objects ──────────────────────────────────────────────────────────
    std::shared_ptr<ShaderProgram>    m_terrainShader;
    std::shared_ptr<ShaderProgram>    m_waterShader;
    std::shared_ptr<Material>         m_terrainMaterial;
    std::unique_ptr<MaterialInstance> m_terrainInstance;
    std::unique_ptr<MeshBuffer>       m_terrainBuffer;
    std::unique_ptr<MeshBuffer>       m_waterBuffer;
    GLuint                            m_terrainVbo = 0; ///< VBO ids for per-frame glBufferSubData
    GLuint                            m_waterVbo   = 0;
    std::vector<TerrainVertex>        m_waterVertices;  ///< Same layout as the terrain (terrain.vert)
    /// Tiling lookup textures for the procedural shading (see erosion_common.glsl).
    /// Units 12/13: the engine uses 0-6 for materials, 7 for shadows, 8-11 for IBL.
    static constexpr int              kNoiseTexUnit = 12;
    static constexpr int              kCellTexUnit  = 13;
    GLuint                            m_noiseTex = 0;
    GLuint                            m_cellTex  = 0;
    /// Photo textures (ErosionTextures.h): three texture arrays on units 14-16.
    static constexpr int              kGroundTexUnit = 14;
    ErosionTextureSet                 m_groundTextures;
    size_t                            m_terrainIndex = 0;
    size_t                            m_waterIndex   = 0;
    bool                              m_objectsAdded = false;

    // ── Display ──────────────────────────────────────────────────────────────
    bool  m_showWater      = true;
    bool  m_showBareRock   = true;  ///< Shade exposed bedrock as rock (and stones over thin soil)
    bool  m_hasRockShader  = false; ///< erosion_terrain.frag loaded (else stock terrain.frag)
    bool  m_showErosionTint = true; ///< Colour eroded ground (subsoil) and deposits (silt/sand)
    float m_minWaterDepth  = 0.2f;  ///< Thinner water (rain film) is hidden under the terrain
    float m_deepWaterDepth = 3.0f;  ///< Depth at which the water colour is darkest
    float m_turbidity      = 3.0f;  ///< How quickly suspended sediment makes the water muddy
    float m_time           = 0.0f;  ///< Animation time for the water ripples [s]

    // ── Ground textures ──────────────────────────────────────────────────────
    bool  m_useGroundTextures = true;  ///< Photo textures; off = procedural palette
    int   m_groundTexSize     = 4096;  ///< Loaded resolution (4096 / 2048 / 1024)
    float m_groundTexScale    = 1.0f;  ///< Multiplies every layer's tile size
    float m_groundNormal      = 1.0f;  ///< Normal map strength
    float m_groundHeightBlend = 1.0f;  ///< 0 = plain weights, 1 = blend by height maps
    float m_groundColorMatch  = 1.0f;  ///< 1 = scans recoloured to the palette, 0 = own colours

    // ── Per-cell shading data ────────────────────────────────────────────────
    std::vector<float> m_initialTerrain; ///< b at reset, for the eroded/deposited colouring
    std::vector<float> m_wetness;        ///< 0..1, follows the water and dries out slowly
    /// Off by default: the domain is small and fog only washes out the eroded
    /// detail. "Fog Density" in the Atmosphere section turns it back on
    /// (0.0008 was the old default). m_fogColor is still the horizon colour in
    /// the water reflection.
    float m_fogDensity     = 0.0f;
    glm::vec3 m_fogColor   {0.58f, 0.65f, 0.78f};

    // ── Camera ───────────────────────────────────────────────────────────────
    glm::vec3 m_playerPos{0.0f, 0.0f, 0.0f};
    glm::vec3 m_moveDirXZ{0.0f, 0.0f, 0.0f};

    // ── Observer ("Street View") ─────────────────────────────────────────────
    // A figure stands on the terrain (ErosionObserver.h); "Look around" puts
    // the camera at its eyes, where the mouse only turns the view. Its height
    // follows the terrain as the simulation erodes or buries the ground.
    std::shared_ptr<ShaderProgram> m_observerShader;   ///< terrain.vert + erosion_observer.frag
    std::unique_ptr<MeshBuffer>    m_observerBuffer;
    std::unique_ptr<MeshBuffer>    m_markerBuffer;    ///< Diamond above the figure
    std::unique_ptr<MeshBuffer>    m_previewBuffer;   ///< Cyan figure: where a click would place it
    std::unique_ptr<MeshBuffer>    m_previewMarkerBuffer;
    size_t    m_observerIndex      = 0;
    size_t    m_markerIndex        = 0;
    size_t    m_previewIndex       = 0;
    size_t    m_previewMarkerIndex = 0;
    bool      m_pickingBefore      = false;       ///< m_observerPicking last frame (frees the mouse once)
    bool      m_pickHitValid       = false;       ///< The pick ray hits the terrain this frame
    glm::vec3 m_pickHit            {0.0f};
    float     m_pickFacing         = 0.0f;        ///< Facing the figure would get there
    bool      m_mouseCaptured      = false;       ///< For the crosshair (OnImGuiRender)
    bool      m_showMarker         = true;        ///< Same size on screen at any distance
    bool      m_observerAdded      = false;
    glm::vec2 m_observerXZ         {0.0f, 0.0f};  ///< World position on the ground
    float     m_observerFacing     = -90.0f;      ///< Yaw [deg], same convention as the camera
    bool      m_observerView       = false;       ///< Camera at the observer's eyes
    bool      m_observerPicking    = false;       ///< Next left click on the terrain places it
    bool      m_observerViewOnPlace = true;       ///< Placing also enters the view
    bool      m_observerWalk       = true;        ///< WASD walks in the view
    float     m_observerWalkSpeed  = 5.0f;        ///< [world units / s], Shift = x3
    float     m_observerEyeHeight  = 1.7f;        ///< Eye height above the ground
    float     m_observerScale      = 3.0f;        ///< Figure size (scale 1 = 1.78 units)
    float     m_observerEyeY       = 0.0f;        ///< Smoothed camera height in the view
    bool      m_observerSnapEye    = true;        ///< Next frame jumps to the eye height
    float     m_observerGround     = 0.0f;        ///< Last ground height under the figure
    float     m_observerWater      = 0.0f;        ///< Last water depth there
    // Free-fly camera saved on entering the view, restored on leaving it.
    glm::vec3 m_flyPos{0.0f};
    float     m_flyYaw = 0.0f, m_flyPitch = 0.0f, m_flyFov = 60.0f;

    // ── Rain brush ───────────────────────────────────────────────────────────
    // Holding the left button rains on a disc of the terrain under the cursor
    // (prs_erosion_set_rain_brush, API v5); with the mouse captured the
    // crosshair in the screen centre aims.
    bool      m_brushOn        = false;   ///< Brush mode (R)
    bool      m_brushOnBefore  = false;   ///< Last frame (frees the mouse once)
    float     m_brushRadius    = 15.0f;   ///< [world units]
    float     m_brushRate      = 0.5f;    ///< Water height per second on the disc
    bool      m_brushHitValid  = false;
    glm::vec3 m_brushHit       {0.0f};
    bool      m_brushRaining   = false;   ///< Button held over the terrain this frame
    std::vector<glm::vec3> m_drops;       ///< Falling drops (world), only drawn
    uint32_t  m_dropSeed       = 12345u;

    // ── Stats (last frame) ───────────────────────────────────────────────────
    double m_simMsPerStep = 0.0;
    double m_meshMs       = 0.0;
};
