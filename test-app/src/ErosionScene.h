#pragma once

#include "scene/Scene.h"
#include "terrain/TerrainData.h"
#include "core/Material.h"
#include "core/Primitives.h"

#include "prs_erosion.h"

#include <glad/glad.h>

#include <cstdint>
#include <memory>
#include <vector>

class MeshBuffer;
class ShaderProgram;

/// Real-time hydraulic erosion on top of the procedural terrain.
///
/// The initial heightfield comes from TerrainGenerator (with its own droplet
/// erosion disabled). The simulation itself is prs_erosion.dll from PRS-Project
/// (C API in prs_erosion.h): virtual pipe shallow-water model (Mei et al. 2007)
/// with erosion, deposition, sediment transport and evaporation. Every frame the
/// scene runs a few simulation steps, copies terrain heights back into the
/// heightfield, rebuilds normals/material zones and rewrites the terrain and
/// water VBOs.
///
/// Bedrock: the simulation can keep a rock layer under the terrain that water
/// cannot erode. The scene chooses where the rock is (nowhere, under a uniform
/// soil layer, or following the generator's rock mask), offers a "river"
/// scenario with a bare-rock channel, and tints exposed rock grey through
/// erosion_terrain.frag (a thin wrapper around the stock terrain shader).
///
/// The scene uses only the existing renderer API (no engine changes): the
/// vertex buffers are rewritten with glBufferSubData on the VBO ids read from
/// each MeshBuffer's VAO.
class ErosionScene : public Scene
{
public:
    bool Setup();
    void OnUpdate(float deltaTime, IInputProvider& input) override;
    bool HasTerrainTab() const override { return true; }
    void OnTerrainTabUI() override;

private:
    void ResetSimulation();
    void ApplyBedrock();
    void SyncHeightfieldFromSimulation();
    void RebuildMeshes(bool recreateBuffers);
    void UpdateTerrainVertices();
    void UpdateWaterVertices();
    void ApplyMaterialUniforms() const;

    // ── Terrain generation (initial state) ───────────────────────────────────
    TerrainGenerationSettings     m_genSettings;
    TerrainClassificationSettings m_classSettings;
    TerrainHeightfield            m_heightfield;
    TerrainMeshData               m_meshData;
    int                           m_gridSize = 256;
    int                           m_seed     = 42;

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

    // ── Bedrock and scenario ─────────────────────────────────────────────────
    enum BedrockMode { BedrockNone = 0, BedrockUniformSoil, BedrockRockMask };
    int              m_bedrockMode  = BedrockNone;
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
    std::vector<VertexPC>             m_waterVertices;
    size_t                            m_terrainIndex = 0;
    size_t                            m_waterIndex   = 0;
    bool                              m_objectsAdded = false;

    // ── Display ──────────────────────────────────────────────────────────────
    bool  m_showWater      = true;
    bool  m_showBareRock   = true;  ///< Tint exposed bedrock grey
    bool  m_hasRockShader  = false; ///< erosion_terrain.frag loaded (else stock terrain.frag)
    float m_minWaterDepth  = 0.2f;  ///< Thinner water (rain film) is hidden under the terrain
    float m_deepWaterDepth = 3.0f;  ///< Depth at which the water colour is darkest
    float m_fogDensity     = 0.0015f;
    glm::vec3 m_fogColor   {0.58f, 0.65f, 0.78f};

    // ── Camera ───────────────────────────────────────────────────────────────
    glm::vec3 m_playerPos{0.0f, 0.0f, 0.0f};
    glm::vec3 m_moveDirXZ{0.0f, 0.0f, 0.0f};

    // ── Stats (last frame) ───────────────────────────────────────────────────
    double m_simMsPerStep = 0.0;
    double m_meshMs       = 0.0;
};
