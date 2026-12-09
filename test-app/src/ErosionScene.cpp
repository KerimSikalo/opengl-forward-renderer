#include "ErosionScene.h"
#include "ErosionObserver.h"

#include "assets/AssetImporter.h"
#include "core/Camera.h"
#include "core/IInputProvider.h"
#include "core/MeshBuffer.h"
#include "core/ShaderProgram.h"
#include "scene/LightBuilder.h"
#include "scene/RenderItem.h"
#include "terrain/TerrainGenerator.h"
#include "terrain/TerrainMeshBuilder.h"
#include "ui/UITheme.h"

#include <GLFW/glfw3.h>
#include <imgui.h>
#include <spdlog/spdlog.h>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <string>

// GLFW pulls in windows.h which defines GetObject as GetObjectA/W.
#undef GetObject

namespace {

using Clock = std::chrono::steady_clock;

double MsSince(Clock::time_point t0)
{
    return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
}

// Landform presets: starting points for the terrain sliders. Each one leans on
// one layer of the generator (prs_erosion_generate_terrain).
struct LandformPreset
{
    const char* name;
    float featureSize, mountains, plains, valleys, karst, roughness, warp;
};
constexpr LandformPreset kLandformPresets[] = {
    // name              size   mount  plain  vall   karst  rough  warp
    {"Mixed",            0.50f, 0.50f, 0.30f, 0.40f, 0.00f, 0.50f, 0.50f},
    {"Mountains",        0.60f, 0.90f, 0.00f, 0.50f, 0.00f, 0.60f, 0.50f},
    {"Plains",           0.70f, 0.10f, 0.85f, 0.35f, 0.00f, 0.40f, 0.50f},
    {"Hills",            0.30f, 0.20f, 0.10f, 0.40f, 0.00f, 0.50f, 0.50f},
    {"River valleys",    0.50f, 0.50f, 0.20f, 1.00f, 0.00f, 0.50f, 0.50f},
    {"Karst depressions",0.50f, 0.30f, 0.10f, 0.15f, 0.90f, 0.60f, 0.50f},
};

// Same zone roughness/metallic table as TerrainScene (terrain.frag needs them).
constexpr float kZoneRoughness[7] = {0.20f, 0.35f, 0.80f, 0.90f, 0.92f, 0.85f, 0.55f};
constexpr float kZoneMetallic[7]  = {0.05f, 0.02f, 0.00f, 0.00f, 0.00f, 0.00f, 0.00f};

// The whole simulation domain is inside these bounds even after heavy
// deposition, so frustum culling never drops the dynamic meshes.
AABB DynamicBounds(const TerrainGenerationSettings& s)
{
    AABB b;
    b.min = {-0.5f * s.worldWidth, -s.heightScale, -0.5f * s.worldHeight};
    b.max = { 0.5f * s.worldWidth, 2.0f * s.heightScale, 0.5f * s.worldHeight};
    return b;
}

// TerrainVertex layout, same as TerrainMeshBuilder::UploadMeshData (which only
// creates GL_STATIC_DRAW buffers, so the scene creates its own dynamic one).
VertexLayout TerrainVertexLayout()
{
    return VertexLayout({
        { 0, 3, GL_FLOAT, GL_FALSE }, // position
        { 1, 3, GL_FLOAT, GL_FALSE }, // normal
        { 2, 2, GL_FLOAT, GL_FALSE }, // uv
        { 3, 4, GL_FLOAT, GL_FALSE }, // tangent
        { 4, 4, GL_FLOAT, GL_FALSE }, // materialZone, mountainMask, grassSuitable, treeSuitable
        { 5, 1, GL_FLOAT, GL_FALSE }, // rockSuitable
    });
}

// MeshBuffer has no public way to rewrite its vertices. Its VBO is the source
// of vertex attribute 0 in the mesh's VAO, so the id can be read from there
// once and then updated with glBufferSubData every frame.
GLuint VertexBufferId(const MeshBuffer& mesh)
{
    mesh.Bind();
    GLint vbo = 0;
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &vbo);
    mesh.Unbind();
    return static_cast<GLuint>(vbo);
}

void UploadVertices(GLuint vbo, const void* data, GLsizeiptr size)
{
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferSubData(GL_ARRAY_BUFFER, 0, size, data);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
}

// ── Lookup textures for the procedural shading ───────────────────────────────

uint32_t HashCell(int x, int y, uint32_t seed)
{
    uint32_t h = static_cast<uint32_t>(x) * 1597334677u ^ static_cast<uint32_t>(y) * 3812015801u ^ seed * 2654435761u;
    h = h * 747796405u + 2891336453u;
    h = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
    return (h >> 22u) ^ h;
}

float Hash01(int x, int y, uint32_t seed)
{
    return static_cast<float>(HashCell(x, y, seed) >> 8) * (1.0f / 16777216.0f);
}

// Tiling value noise with quintic interpolation and its analytic gradient
// (gradient per noise cell, so the shader can use it without rescaling).
// r = value, g/b = gradient, a = second independent value noise.
std::vector<float> MakeNoiseTexels(int size, int cells)
{
    std::vector<float> texels(static_cast<std::size_t>(size) * size * 4);
    const float texPerCell = static_cast<float>(size) / static_cast<float>(cells);
    auto lattice = [cells](int x, int y, uint32_t seed) {
        return Hash01(((x % cells) + cells) % cells, ((y % cells) + cells) % cells, seed);
    };
    for (int y = 0; y < size; ++y)
    {
        for (int x = 0; x < size; ++x)
        {
            const float px = (static_cast<float>(x) + 0.5f) / texPerCell;
            const float py = (static_cast<float>(y) + 0.5f) / texPerCell;
            const int   ix = static_cast<int>(std::floor(px));
            const int   iy = static_cast<int>(std::floor(py));
            const float fx = px - static_cast<float>(ix);
            const float fy = py - static_cast<float>(iy);
            const float ux = fx * fx * fx * (fx * (fx * 6.0f - 15.0f) + 10.0f);
            const float uy = fy * fy * fy * (fy * (fy * 6.0f - 15.0f) + 10.0f);
            const float dux = 30.0f * fx * fx * (fx * (fx - 2.0f) + 1.0f);
            const float duy = 30.0f * fy * fy * (fy * (fy - 2.0f) + 1.0f);

            float* t = &texels[(static_cast<std::size_t>(y) * size + x) * 4];
            for (int layer = 0; layer < 2; ++layer)
            {
                const uint32_t seed = 11u + static_cast<uint32_t>(layer) * 7919u;
                const float a = lattice(ix, iy, seed);
                const float b = lattice(ix + 1, iy, seed);
                const float c = lattice(ix, iy + 1, seed);
                const float d = lattice(ix + 1, iy + 1, seed);
                const float k = a - b - c + d;
                const float v = a + (b - a) * ux + (c - a) * uy + k * ux * uy;
                if (layer == 0)
                {
                    t[0] = v;
                    t[1] = dux * ((b - a) + k * uy);
                    t[2] = duy * ((c - a) + k * ux);
                }
                else
                {
                    t[3] = v;
                }
            }
        }
    }
    return texels;
}

// Tiling Voronoi cells (one jittered feature point per cell).
// r = distance to the nearest cell border, g = random value of the nearest
// cell, b = distance to its feature point, a = second random value.
std::vector<float> MakeCellTexels(int size, int cells)
{
    std::vector<float> texels(static_cast<std::size_t>(size) * size * 4);
    const float texPerCell = static_cast<float>(size) / static_cast<float>(cells);
    auto wrap    = [cells](int i) { return ((i % cells) + cells) % cells; };
    auto feature = [&](int cx, int cy) {
        return glm::vec2(static_cast<float>(cx) + 0.1f + 0.8f * Hash01(wrap(cx), wrap(cy), 101u),
                         static_cast<float>(cy) + 0.1f + 0.8f * Hash01(wrap(cx), wrap(cy), 202u));
    };
    for (int y = 0; y < size; ++y)
    {
        for (int x = 0; x < size; ++x)
        {
            const glm::vec2 p((static_cast<float>(x) + 0.5f) / texPerCell,
                              (static_cast<float>(y) + 0.5f) / texPerCell);
            const int cx = static_cast<int>(std::floor(p.x));
            const int cy = static_cast<int>(std::floor(p.y));

            // Nearest feature point
            glm::vec2 nearest(0.0f);
            int       nx = cx, ny = cy;
            float     best = 1e9f;
            for (int j = -1; j <= 1; ++j)
                for (int i = -1; i <= 1; ++i)
                {
                    const glm::vec2 f = feature(cx + i, cy + j);
                    const float     d = glm::dot(f - p, f - p);
                    if (d < best) { best = d; nearest = f; nx = cx + i; ny = cy + j; }
                }
            // Distance to the closest bisector with any other feature point
            float edge = 1e9f;
            for (int j = -2; j <= 2; ++j)
                for (int i = -2; i <= 2; ++i)
                {
                    const glm::vec2 f = feature(nx + i, ny + j);
                    if (i == 0 && j == 0) continue;
                    const glm::vec2 mid = 0.5f * (nearest + f);
                    const glm::vec2 dir = glm::normalize(f - nearest);
                    edge = std::min(edge, glm::dot(mid - p, dir));
                }

            float* t = &texels[(static_cast<std::size_t>(y) * size + x) * 4];
            t[0] = edge;
            t[1] = Hash01(wrap(nx), wrap(ny), 303u);
            t[2] = std::sqrt(best);
            t[3] = Hash01(wrap(nx), wrap(ny), 404u);
        }
    }
    return texels;
}

GLuint UploadLookupTexture(const std::vector<float>& texels, int size)
{
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, size, size, 0, GL_RGBA, GL_FLOAT, texels.data());
    glGenerateMipmap(GL_TEXTURE_2D);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    // Anisotropic filtering keeps the detail sharp at grazing angles (core in GL 4.6).
    GLfloat maxAniso = 0.0f;
    glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY, &maxAniso);
    if (glGetError() == GL_NO_ERROR && maxAniso > 1.0f)
        glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY, std::min(maxAniso, 8.0f));
    glBindTexture(GL_TEXTURE_2D, 0);
    return tex;
}

/// Fastest simulation thread count for a grid size (AVX2 DLL, i7-1355U).
/// The smaller the grid, the shorter a step, and the more the OpenMP barriers
/// (8-48 us each) cost compared to the work:
///   128: 1 thread  0.06 ms/step (2 threads 0.10, 8 threads 0.24)
///   256: 2 threads 0.19 ms/step (8 threads 0.29)
///   512: 8 threads 0.60 ms/step (2 threads 0.73)
/// PRS-Project bench/results/simd_summary.csv; 128 measured separately.
int DefaultThreadsForGrid(int gridSize)
{
    if (gridSize <= 128)
        return 1;
    if (gridSize <= 256)
        return 2;
    return 8;
}

} // namespace

ErosionScene::~ErosionScene()
{
    if (m_noiseTex) glDeleteTextures(1, &m_noiseTex);
    if (m_cellTex)  glDeleteTextures(1, &m_cellTex);
}

void ErosionScene::CreateNoiseTextures()
{
    // Sizes must match kNoiseCells / kCellCells in erosion_common.glsl.
    constexpr int kSize       = 512;
    constexpr int kNoiseCells = 64;
    constexpr int kCellCells  = 32;
    const auto t0 = Clock::now();
    m_noiseTex = UploadLookupTexture(MakeNoiseTexels(kSize, kNoiseCells), kSize);
    m_cellTex  = UploadLookupTexture(MakeCellTexels(kSize, kCellCells), kSize);
    spdlog::info("[ErosionScene] Noise textures generated in {:.1f} ms", MsSince(t0));
}

void ErosionScene::BindNoiseTextures() const
{
    glActiveTexture(GL_TEXTURE0 + kNoiseTexUnit);
    glBindTexture(GL_TEXTURE_2D, m_noiseTex);
    glActiveTexture(GL_TEXTURE0 + kCellTexUnit);
    glBindTexture(GL_TEXTURE_2D, m_cellTex);
    glActiveTexture(GL_TEXTURE0);
}

bool ErosionScene::Setup()
{
    spdlog::info("[ErosionScene] Setting up");
    SetSceneName("Erosion (PRS)");

    // Simulation-driven terrain material (erosion_terrain.frag, built on the
    // stock terrain shader); falls back to the stock shader if it does not compile.
    m_terrainShader = AssetImporter::LoadShader("assets/shaders/terrain.vert", "assets/shaders/erosion_terrain.frag");
    m_hasRockShader = m_terrainShader && m_terrainShader->IsValid();
    if (!m_hasRockShader)
    {
        spdlog::warn("[ErosionScene] erosion_terrain.frag failed to load - using the stock terrain shader");
        m_terrainShader = AssetImporter::LoadShader("assets/shaders/terrain.vert", "assets/shaders/terrain.frag");
    }
    // The water mesh uses the terrain vertex layout, so it shares terrain.vert.
    m_waterShader   = AssetImporter::LoadShader("assets/shaders/terrain.vert", "assets/shaders/erosion_water.frag");
    if (!m_terrainShader || !m_terrainShader->IsValid() || !m_waterShader || !m_waterShader->IsValid())
    {
        spdlog::error("[ErosionScene] Failed to load shaders");
        return false;
    }
    // The observer figure is lit like the terrain (needs erosion_common.glsl).
    if (m_hasRockShader)
    {
        m_observerShader = AssetImporter::LoadShader("assets/shaders/terrain.vert", "assets/shaders/erosion_observer.frag");
        if (!m_observerShader || !m_observerShader->IsValid())
        {
            spdlog::warn("[ErosionScene] erosion_observer.frag failed to load - the observer figure is hidden");
            m_observerShader.reset();
        }
    }
    CreateNoiseTextures();
    if (m_hasRockShader && !m_groundTextures.Load("assets/textures/erosion", m_groundTexSize))
    {
        spdlog::warn("[ErosionScene] Ground textures not loaded - using the procedural palette");
        m_useGroundTextures = false;
    }
    m_terrainMaterial = std::make_shared<Material>(m_terrainShader);
    m_terrainInstance = std::make_unique<MaterialInstance>(m_terrainMaterial);

    Camera cam;
    cam.SetPosition({0.0f, 160.0f, 260.0f});
    cam.SetOrientation(-90.0f, -32.0f);
    SetCamera(cam);
    m_cameraFreeFlySpeed = 40.0f;

    SetClearColor({0.45f, 0.65f, 0.88f, 1.0f});
    SetSkyboxVisible(false);
    SetAmbientLight({0.45f, 0.52f, 0.62f}, 0.25f);
    GetLights().SetDirectionalLight(
        DirectionalLightBuilder()
            .Direction({-0.5f, -1.0f, -0.4f})
            .Color({1.0f, 0.97f, 0.88f})
            .Intensity(4.0f)
            .CastShadow(true)
            .ShadowResolution(2048, 2048)
            .Name("Sun")
            .Build());

    if (prs_erosion_api_version() != PRS_EROSION_API_VERSION)
    {
        spdlog::error("[ErosionScene] prs_erosion.dll API version {} does not match header version {}",
                      prs_erosion_api_version(), PRS_EROSION_API_VERSION);
        return false;
    }

    // Landform sliders start from the library defaults ("Mixed" preset); the
    // height range matches the engine generator so the palette bands fit.
    prs_erosion_default_terrain_settings(&m_landform);
    m_landform.heightScale = m_genSettings.heightScale;

    // Simulation defaults for the demo: light steady rain, everything else from
    // the library defaults. Rain/evaporation equilibrium on flat ground is rain / Ke
    // (0.005 / 0.015 = 0.33 m), so the terrain does not flood.
    prs_erosion_default_params(&m_params);
    m_params.rainRate = 0.005f;
    // Thermal erosion (slope collapse) rounds off the narrow, grid-aligned
    // channels that water alone digs into slopes.
    m_params.thermalEnabled = 1;
    // Wave damping slows water only where it flows against the slope (waves
    // sloshing, water climbing uphill); downhill flow keeps its full speed.
    // Without it (Mei et al.) waves in deep lakes never die out and their
    // spurious velocity erodes the lake bed: a spiky, jumping water surface.
    m_params.fluxDamping = 1.0f;
    // Velocity limit |v| <= Fr * sqrt(g d) for erosion: a thin rain film
    // otherwise gets ~l/dt = 100 m/s, strips all soil in a second and fills
    // the valleys with flat sediment "beaches".
    m_params.maxFroude = 1.0f;

    // River scenario: lift the valley so its floor is above the palette's
    // water/sand height bands (those are meant for a sea-level water plane).
    prs_erosion_default_river_settings(&m_river);
    m_river.baseHeight = 0.14f * m_genSettings.heightScale;

    ResetSimulation();
    CreateObserver();
    spdlog::info("[ErosionScene] Setup complete");
    return true;
}

void ErosionScene::GenerateLandformHeights(std::vector<float>& out)
{
    m_landform.seed        = static_cast<uint32_t>(m_seed);
    m_landform.heightScale = m_genSettings.heightScale;
    out.resize(static_cast<std::size_t>(m_gridSize) * m_gridSize);
    // All threads: the cells are independent, so generation scales well
    // (256^2 in ~1-2 ms), independent of the simulation thread setting.
    const auto t0 = Clock::now();
    if (!prs_erosion_generate_terrain(&m_landform, m_gridSize, m_gridSize, 0, out.data()))
        spdlog::error("[ErosionScene] prs_erosion_generate_terrain failed: {}", prs_erosion_last_error());
    m_genMs = MsSince(t0);
}

void ErosionScene::RegenerateTerrain()
{
    if (!m_sim || m_riverMode || m_terrainSource != TerrainLandform ||
        prs_erosion_width(m_sim.get()) != m_gridSize)
    {
        ResetSimulation();
        return;
    }
    std::vector<float> terrain;
    GenerateLandformHeights(terrain);
    // Same grid, same handle: reset keeps the parameters and threads but
    // rebuilds the grid, so the bedrock is applied again.
    for (std::size_t i = 0; i < terrain.size(); ++i)
    {
        m_heightfield.samples[i].height           = terrain[i];
        m_heightfield.samples[i].normalizedHeight = terrain[i] / m_genSettings.heightScale;
    }
    TerrainGenerator::RebuildDerivedData(m_heightfield, m_classSettings); // rockMask for ApplyBedrock
    if (!prs_erosion_reset(m_sim.get(), terrain.data()))
    {
        spdlog::error("[ErosionScene] prs_erosion_reset failed: {}", prs_erosion_last_error());
        return;
    }
    ApplyBedrock();

    PrsErosionStats stats{};
    prs_erosion_get_stats(m_sim.get(), &stats);
    m_material0 = stats.totalMaterial;
    const float* b0 = prs_erosion_terrain(m_sim.get());
    m_initialTerrain.assign(b0, b0 + terrain.size());
    m_wetness.assign(terrain.size(), 0.0f);
    // The mesh follows in OnUpdate (it rewrites the vertices every frame).
}

void ErosionScene::ResetSimulation()
{
    m_genSettings.gridWidth  = static_cast<uint32_t>(m_gridSize);
    m_genSettings.gridHeight = static_cast<uint32_t>(m_gridSize);
    m_genSettings.seed       = static_cast<uint32_t>(m_seed);

    std::vector<float> terrain;
    if (m_terrainSource == TerrainLandform && !m_riverMode)
    {
        // ── Initial terrain from the landform generator in prs_erosion.dll ──
        GenerateLandformHeights(terrain);
        // Heightfield container for the mesh builder; normals, zones and the
        // rock mask are derived from the heights.
        m_heightfield          = TerrainHeightfield{};
        m_heightfield.width    = static_cast<uint32_t>(m_gridSize);
        m_heightfield.height   = static_cast<uint32_t>(m_gridSize);
        m_heightfield.settings = m_genSettings;
        m_heightfield.samples.assign(terrain.size(), TerrainSample{});
        for (std::size_t i = 0; i < terrain.size(); ++i)
        {
            m_heightfield.samples[i].height           = terrain[i];
            m_heightfield.samples[i].normalizedHeight = terrain[i] / m_genSettings.heightScale;
        }
        m_heightfield.minHeight = 0.0f;
        m_heightfield.maxHeight = m_genSettings.heightScale;
        TerrainGenerator::RebuildDerivedData(m_heightfield, m_classSettings);
    }
    else
    {
        // ── Initial terrain from the renderer's generator (its own erosion off) ──
        // (The river scenario replaces the heights anyway.)
        m_genSettings.erosionEnabled        = false;
        m_genSettings.thermalErosionEnabled = false;
        m_genSettings.useHeightmap          = false;
        const auto t0 = Clock::now();
        m_heightfield = TerrainGenerator::GenerateHeightfield(m_genSettings, m_classSettings);
        m_genMs = MsSince(t0);
        terrain.resize(m_heightfield.samples.size());
        for (std::size_t i = 0; i < terrain.size(); ++i)
            terrain[i] = m_heightfield.samples[i].height;
    }

    // ── Heights into the simulation grid (same row-major z * W + x layout) ──
    const int   W        = static_cast<int>(m_heightfield.width);
    const int   H        = static_cast<int>(m_heightfield.height);
    const float cellSize = m_genSettings.worldWidth / static_cast<float>(W - 1); // matches TerrainMeshBuilder

    m_sim.reset(prs_erosion_create(W, H, cellSize, terrain.data(), &m_params));
    if (!m_sim)
    {
        spdlog::error("[ErosionScene] prs_erosion_create failed: {}", prs_erosion_last_error());
        return;
    }
    m_threads = std::clamp(m_threads, 1, std::max(1, prs_erosion_max_threads()));
    prs_erosion_set_threads(m_sim.get(), m_threads);
    if (m_riverMode)
    {
        // The scenario brings its own terrain, bedrock (bare channel) and source.
        m_river.soilDepth = m_soilDepth;
        if (!prs_erosion_setup_river(m_sim.get(), &m_river))
            spdlog::error("[ErosionScene] prs_erosion_setup_river failed: {}", prs_erosion_last_error());
    }
    else
    {
        ApplyBedrock();
    }

    PrsErosionStats stats{};
    prs_erosion_get_stats(m_sim.get(), &stats);
    m_material0 = stats.totalMaterial;

    // Reference for the eroded/deposited colouring (after the scenario setup,
    // which may replace the terrain).
    const float* b0 = prs_erosion_terrain(m_sim.get());
    m_initialTerrain.assign(b0, b0 + terrain.size());
    m_wetness.assign(terrain.size(), 0.0f);

    SyncHeightfieldFromSimulation();
    RebuildMeshes(/*recreateBuffers=*/true);
}

void ErosionScene::ApplyBedrock()
{
    switch (m_bedrockMode)
    {
    case BedrockUniformSoil:
        prs_erosion_set_uniform_soil(m_sim.get(), m_soilDepth);
        break;
    case BedrockRockMask:
    {
        // Follow the generator's rock mask: no soil where it marks rock,
        // the full soil depth where it marks none.
        std::vector<float> depth(m_heightfield.samples.size());
        for (std::size_t i = 0; i < depth.size(); ++i)
        {
            const float rock = glm::smoothstep(0.25f, 0.60f, m_heightfield.samples[i].rockMask);
            depth[i] = m_soilDepth * (1.0f - rock);
        }
        prs_erosion_set_soil_depth(m_sim.get(), depth.data());
        break;
    }
    default:
        prs_erosion_set_bedrock(m_sim.get(), nullptr);
        break;
    }
}

void ErosionScene::SyncHeightfieldFromSimulation()
{
    // Simulation heights -> heightfield -> normals, slope, material zones.
    const float* b  = prs_erosion_terrain(m_sim.get());
    const float* r  = prs_erosion_bedrock(m_sim.get());
    const float  hs = m_genSettings.heightScale;
    for (std::size_t i = 0; i < m_heightfield.samples.size(); ++i)
    {
        m_heightfield.samples[i].height           = b[i];
        m_heightfield.samples[i].normalizedHeight = b[i] / hs;
    }
    TerrainGenerator::RebuildDerivedData(m_heightfield, m_classSettings);

    // Bare-rock mask for erosion_terrain.frag, carried in rockSuitability:
    // 1 where the soil is gone, fading to 0 over the first 0.25 units of soil.
    for (std::size_t i = 0; i < m_heightfield.samples.size(); ++i)
    {
        float bare = 0.0f;
        if (m_showBareRock && r[i] > PRS_EROSION_NO_BEDROCK)
            bare = 1.0f - glm::smoothstep(0.02f, 0.25f, b[i] - r[i]);
        m_heightfield.samples[i].rockSuitability = bare;
    }
}

void ErosionScene::PackTerrainShadingData(float deltaTime)
{
    // erosion_terrain.frag reads the simulation state from vertex fields that
    // the stock terrain shader only uses for its debug views:
    //   mountainMask     -> wetness 0..1
    //   grassSuitability -> height change since reset (+ deposit, - erosion)
    //   treeSuitability  -> soil depth above the bedrock (large if no rock)
    // (rockSuitability already holds the bare-rock mask.)
    const float* b  = prs_erosion_terrain(m_sim.get());
    const float* d  = prs_erosion_water(m_sim.get());
    const float* r  = prs_erosion_bedrock(m_sim.get());
    const std::size_t n = std::min(m_meshData.vertices.size(), m_initialTerrain.size());

    // Ground gets wet under water deeper than the rain film and dries out
    // over a few seconds after the water is gone.
    constexpr float kDrySeconds = 8.0f;
    const float     dry         = deltaTime / kDrySeconds;

    for (std::size_t i = 0; i < n; ++i)
    {
        const float wetNow = glm::smoothstep(0.30f, 1.0f, d[i]);
        m_wetness[i] = std::max(wetNow, m_wetness[i] - dry);

        TerrainVertex& v   = m_meshData.vertices[i];
        v.mountainMask     = m_wetness[i];
        v.grassSuitability = b[i] - m_initialTerrain[i];
        v.treeSuitability  = r[i] > PRS_EROSION_NO_BEDROCK ? std::min(b[i] - r[i], 1000.0f) : 1000.0f;
    }
}

void ErosionScene::RebuildMeshes(bool recreateBuffers)
{
    m_meshData = TerrainMeshBuilder::BuildMeshData(m_heightfield);
    PackTerrainShadingData(0.0f);

    if (recreateBuffers)
    {
        m_terrainBuffer = std::make_unique<MeshBuffer>(
            m_meshData.vertices.data(),
            static_cast<GLsizeiptr>(m_meshData.vertices.size() * sizeof(TerrainVertex)),
            static_cast<GLsizei>(m_meshData.vertices.size()),
            m_meshData.indices.data(),
            static_cast<GLsizei>(m_meshData.indices.size()),
            TerrainVertexLayout(),
            GL_DYNAMIC_DRAW);
        m_terrainBuffer->SetLocalBounds(DynamicBounds(m_genSettings));
        m_terrainVbo = VertexBufferId(*m_terrainBuffer);

        // Water uses the same grid topology (indices) and vertex layout.
        m_waterVertices.assign(m_meshData.vertices.size(), TerrainVertex{});
        UpdateWaterVertices();
        m_waterBuffer = std::make_unique<MeshBuffer>(
            m_waterVertices.data(),
            static_cast<GLsizeiptr>(m_waterVertices.size() * sizeof(TerrainVertex)),
            static_cast<GLsizei>(m_waterVertices.size()),
            m_meshData.indices.data(),
            static_cast<GLsizei>(m_meshData.indices.size()),
            TerrainVertexLayout(),
            GL_DYNAMIC_DRAW);
        m_waterBuffer->SetLocalBounds(DynamicBounds(m_genSettings));
        m_waterVbo = VertexBufferId(*m_waterBuffer);

        RenderItem terrain;
        terrain.mesh                = m_terrainBuffer.get();
        terrain.material            = m_terrainInstance.get();
        terrain.flags.castShadow    = true;
        terrain.flags.receiveShadow = true;

        RenderItem water;
        water.mesh                = m_waterBuffer.get();
        water.shader              = m_waterShader.get();
        water.flags.castShadow    = false;
        water.flags.receiveShadow = true;
        water.flags.visible       = m_showWater;

        if (!m_objectsAdded)
        {
            m_terrainIndex = AddObject(terrain);
            m_waterIndex   = AddObject(water);
            m_objectsAdded = true;
        }
        else
        {
            GetObject(m_terrainIndex) = terrain;
            GetObject(m_waterIndex)   = water;
        }
    }
}

void ErosionScene::UpdateTerrainVertices(float deltaTime)
{
    SyncHeightfieldFromSimulation();
    m_meshData = TerrainMeshBuilder::BuildMeshData(m_heightfield);
    PackTerrainShadingData(deltaTime);
    UploadVertices(m_terrainVbo, m_meshData.vertices.data(),
        static_cast<GLsizeiptr>(m_meshData.vertices.size() * sizeof(TerrainVertex)));
}

void ErosionScene::UpdateWaterVertices()
{
    const float* b  = prs_erosion_terrain(m_sim.get());
    const float* dw = prs_erosion_water(m_sim.get());
    const float* s  = prs_erosion_sediment(m_sim.get());
    const float* vu = prs_erosion_velocity_x(m_sim.get());
    const float* vv = prs_erosion_velocity_y(m_sim.get());
    const int    W  = prs_erosion_width(m_sim.get());
    const int    H  = prs_erosion_height(m_sim.get());
    const float  ww = m_genSettings.worldWidth;
    const float  wh = m_genSettings.worldHeight;
    const float  dx = ww / static_cast<float>(W - 1);
    const float  dz = wh / static_cast<float>(H - 1);

    // Water surface height; dry neighbours use the centre cell's height so the
    // shoreline normals stay level instead of tilting down into the terrain.
    auto surface = [&](int x, int z, float fallback) {
        x = std::clamp(x, 0, W - 1);
        z = std::clamp(z, 0, H - 1);
        const std::size_t j = static_cast<std::size_t>(z) * W + x;
        return dw[j] > m_minWaterDepth ? b[j] + dw[j] : fallback;
    };

    for (int z = 0; z < H; ++z)
    {
        for (int x = 0; x < W; ++x)
        {
            const std::size_t i = static_cast<std::size_t>(z) * W + x;
            const float       d = dw[i];
            const bool        wet = d > m_minWaterDepth;
            const float       h   = b[i] + d;
            TerrainVertex&    v   = m_waterVertices[i];

            v.position.x = (static_cast<float>(x) / static_cast<float>(W - 1) - 0.5f) * ww;
            v.position.z = (static_cast<float>(z) / static_cast<float>(H - 1) - 0.5f) * wh;
            // Dry (or almost dry) cells sink below the terrain so they are
            // hidden; erosion_water.frag also discards fragments thinner than
            // the minimum depth, which gives a smooth shoreline. A dry cell on
            // a high bank must also stay below the neighbouring water level,
            // or the triangles between them would climb the bank.
            float y = b[i] - 0.5f;
            if (!wet)
            {
                for (int nz = std::max(z - 1, 0); nz <= std::min(z + 1, H - 1); ++nz)
                    for (int nx = std::max(x - 1, 0); nx <= std::min(x + 1, W - 1); ++nx)
                    {
                        const std::size_t j = static_cast<std::size_t>(nz) * W + nx;
                        if (dw[j] > m_minWaterDepth)
                            y = std::min(y, b[j] + dw[j] - 0.05f);
                    }
            }
            v.position.y = wet ? h : y;

            const float hc = wet ? h : b[i];
            const float sx = surface(x + 1, z, hc) - surface(x - 1, z, hc);
            const float sz = surface(x, z + 1, hc) - surface(x, z - 1, hc);
            v.normal  = glm::normalize(glm::vec3(-sx / (2.0f * dx), 1.0f, -sz / (2.0f * dz)));
            v.uv      = {static_cast<float>(x) / static_cast<float>(W - 1),
                         static_cast<float>(z) / static_cast<float>(H - 1)};
            v.tangent = {1.0f, 0.0f, 0.0f, 1.0f};

            // erosion_water.frag: depth, suspended sediment, flow velocity (x, z).
            v.materialZone     = d;
            v.mountainMask     = s[i];
            v.grassSuitability = vu[i];
            v.treeSuitability  = vv[i];
            v.rockSuitability  = 0.0f;
        }
    }
}

void ErosionScene::ApplyMaterialUniforms() const
{
    m_terrainShader->Bind();
    for (int i = 0; i < 7; ++i)
    {
        m_terrainShader->SetUniform("u_ZoneRoughness[" + std::to_string(i) + "]", kZoneRoughness[i]);
        m_terrainShader->SetUniform("u_ZoneMetallic[" + std::to_string(i) + "]",  kZoneMetallic[i]);
    }
    m_terrainShader->SetUniform("u_DebugView",   0);
    m_terrainShader->SetUniform("u_HeightScale", m_genSettings.heightScale);
    m_terrainShader->SetUniform("u_FogDensity",  m_fogDensity);
    m_terrainShader->SetUniform("u_FogColor",    m_fogColor);
    if (m_hasRockShader)
    {
        m_terrainShader->SetUniform("u_BareRockStrength", m_showBareRock ? 1.0f : 0.0f);
        m_terrainShader->SetUniform("u_ErosionTint",      m_showErosionTint ? 1.0f : 0.0f);
        m_terrainShader->SetUniform("u_NoiseTex",         kNoiseTexUnit);
        m_terrainShader->SetUniform("u_CellTex",          kCellTexUnit);
        const bool textured = m_useGroundTextures && m_groundTextures.IsLoaded();
        m_terrainShader->SetUniform("u_UseTextures",       textured);
        m_terrainShader->SetUniform("u_TexAlbedo",         kGroundTexUnit);
        m_terrainShader->SetUniform("u_TexNormal",         kGroundTexUnit + 1);
        m_terrainShader->SetUniform("u_TexMaterial",       kGroundTexUnit + 2);
        m_terrainShader->SetUniform("u_TexScale",          m_groundTexScale);
        m_terrainShader->SetUniform("u_TexNormalStrength", m_groundNormal);
        m_terrainShader->SetUniform("u_TexHeightBlend",    m_groundHeightBlend);
        m_terrainShader->SetUniform("u_TexColorMatch",     m_groundColorMatch);
        for (int i = 0; i < ErosionTextureSet::kLayerCount; ++i)
        {
            const auto& m = m_groundTextures.MeanAlbedo(i);
            m_terrainShader->SetUniform("u_TexMean[" + std::to_string(i) + "]", glm::vec3(m[0], m[1], m[2]));
        }
    }

    // Rebound every frame: other scenes may have used these units.
    BindNoiseTextures();
    if (m_groundTextures.IsLoaded())
        m_groundTextures.Bind(kGroundTexUnit);

    m_waterShader->Bind();
    m_waterShader->SetUniform("u_NoiseTex",       kNoiseTexUnit);
    m_waterShader->SetUniform("u_Time",           m_time);
    m_waterShader->SetUniform("u_MinWaterDepth",  m_minWaterDepth);
    m_waterShader->SetUniform("u_DeepWaterDepth", m_deepWaterDepth);
    m_waterShader->SetUniform("u_Turbidity",      m_turbidity);
    m_waterShader->SetUniform("u_FogDensity",     m_fogDensity);
    m_waterShader->SetUniform("u_FogColor",       m_fogColor);

    if (m_observerShader)
    {
        m_observerShader->Bind();
        m_observerShader->SetUniform("u_FogDensity", m_fogDensity);
        m_observerShader->SetUniform("u_FogColor",   m_fogColor);
    }
    ShaderProgram::Unbind();
}

void ErosionScene::OnUpdate(float deltaTime, IInputProvider& input)
{
    UpdateStandardCameraAndPlayer(deltaTime, input, m_playerPos, m_moveDirXZ);
    // Wrap the animation clock so float precision does not degrade the ripples.
    m_time = std::fmod(m_time + deltaTime, 3600.0f);
    ApplyMaterialUniforms();

    if (!m_sim || !m_terrainBuffer)
        return;

    // Before the step, so the water lands in this frame's step.
    UpdateRainBrush(deltaTime, input);

    if (m_running)
    {
        prs_erosion_set_params(m_sim.get(), &m_params);
        const auto t0 = Clock::now();
        prs_erosion_step(m_sim.get(), m_stepsPerFrame);
        m_simMsPerStep = MsSince(t0) / std::max(1, m_stepsPerFrame);
    }

    const auto t1 = Clock::now();
    UpdateTerrainVertices(deltaTime);
    if (m_showWater)
    {
        UpdateWaterVertices();
        UploadVertices(m_waterVbo, m_waterVertices.data(),
            static_cast<GLsizeiptr>(m_waterVertices.size() * sizeof(TerrainVertex)));
    }
    m_meshMs = MsSince(t1);

    GetObject(m_waterIndex).flags.visible = m_showWater;
    // After the simulation step, so the observer stands on this frame's ground.
    UpdateObserver(deltaTime, input);
}

// ── Observer ─────────────────────────────────────────────────────────────────

void ErosionScene::CreateObserver()
{
    std::vector<TerrainVertex> vertices;
    std::vector<uint32_t>      indices;
    erosion_observer::BuildFigure(vertices, indices);
    m_observerBuffer = std::make_unique<MeshBuffer>(
        vertices.data(),
        static_cast<GLsizeiptr>(vertices.size() * sizeof(TerrainVertex)),
        static_cast<GLsizei>(vertices.size()),
        indices.data(),
        static_cast<GLsizei>(indices.size()),
        TerrainVertexLayout(),
        GL_STATIC_DRAW);

    RenderItem figure;
    figure.mesh                = m_observerBuffer.get();
    figure.shader              = m_observerShader.get();
    figure.flags.castShadow    = true;
    figure.flags.receiveShadow = true;
    figure.flags.visible       = m_observerShader != nullptr;
    m_observerIndex = AddObject(figure);

    erosion_observer::BuildMarker(vertices, indices);
    m_markerBuffer = std::make_unique<MeshBuffer>(
        vertices.data(),
        static_cast<GLsizeiptr>(vertices.size() * sizeof(TerrainVertex)),
        static_cast<GLsizei>(vertices.size()),
        indices.data(),
        static_cast<GLsizei>(indices.size()),
        TerrainVertexLayout(),
        GL_STATIC_DRAW);
    RenderItem marker;
    marker.mesh                = m_markerBuffer.get();
    marker.shader              = m_observerShader.get();
    marker.flags.castShadow    = false;
    marker.flags.receiveShadow = false;
    marker.flags.visible       = false;
    m_markerIndex   = AddObject(marker);

    // Preview while placing: the same figure and marker, all cyan.
    auto makeBuffer = [&](std::unique_ptr<MeshBuffer>& buffer) {
        buffer = std::make_unique<MeshBuffer>(
            vertices.data(),
            static_cast<GLsizeiptr>(vertices.size() * sizeof(TerrainVertex)),
            static_cast<GLsizei>(vertices.size()),
            indices.data(),
            static_cast<GLsizei>(indices.size()),
            TerrainVertexLayout(),
            GL_STATIC_DRAW);
    };
    const glm::vec3 kPreviewColor(0.05f, 0.55f, 0.85f);
    erosion_observer::Recolor(vertices, kPreviewColor, 0.4f);
    makeBuffer(m_previewMarkerBuffer);
    erosion_observer::BuildFigure(vertices, indices);
    erosion_observer::Recolor(vertices, kPreviewColor, 0.4f);
    makeBuffer(m_previewBuffer);
    RenderItem preview = marker;
    preview.mesh         = m_previewBuffer.get();
    m_previewIndex       = AddObject(preview);
    preview.mesh         = m_previewMarkerBuffer.get();
    m_previewMarkerIndex = AddObject(preview);
    m_observerAdded = true;
}

void ErosionScene::PlaceObserver(glm::vec3 point)
{
    const float hx = 0.5f * m_genSettings.worldWidth - 1.0f;
    const float hz = 0.5f * m_genSettings.worldHeight - 1.0f;
    m_observerXZ      = {std::clamp(point.x, -hx, hx), std::clamp(point.z, -hz, hz)};
    m_observerSnapEye = true;
}

void ErosionScene::SetObserverView(bool on)
{
    if (on == m_observerView)
        return;
    Camera& cam = GetCamera();
    if (on)
    {
        m_flyPos   = cam.GetPosition();
        m_flyYaw   = cam.GetYaw();
        m_flyPitch = cam.GetPitch();
        m_flyFov   = cam.GetFOV();
        cam.SetMode(CameraMode::FreeFly);
        cam.SetOrientation(m_observerFacing, 0.0f);
        m_observerSnapEye = true;
    }
    else
    {
        cam.SetPosition(m_flyPos);
        cam.SetOrientation(m_flyYaw, m_flyPitch);
        cam.SetFOV(m_flyFov);
    }
    m_observerView = on;
}

void ErosionScene::UpdateObserver(float deltaTime, IInputProvider& input)
{
    Camera&       cam = GetCamera();
    const ImGuiIO& io = ImGui::GetIO();
    const int      W  = prs_erosion_width(m_sim.get());
    const int      H  = prs_erosion_height(m_sim.get());
    const erosion_observer::Grid ground{prs_erosion_terrain(m_sim.get()), W, H,
                                        m_genSettings.worldWidth, m_genSettings.worldHeight};
    const erosion_observer::Grid water{prs_erosion_water(m_sim.get()), W, H,
                                       m_genSettings.worldWidth, m_genSettings.worldHeight};

    // Keys (InputManager ignores them while an ImGui text field has focus).
    if (input.IsKeyPressed(GLFW_KEY_P))
        m_observerPicking = !m_observerPicking;
    if (input.IsKeyPressed(GLFW_KEY_V))
        SetObserverView(!m_observerView);

    // Turning placing on frees the mouse, so the cursor shows at once
    // (TAB captures it again; then the screen centre is used, see below).
    if (m_observerPicking && !m_pickingBefore)
    {
        input.SetMouseCaptured(false);
        m_brushOn = m_brushOnBefore = false; // the left button places now
    }
    m_pickingBefore = m_observerPicking;
    m_mouseCaptured = input.IsMouseCaptured();

    // Placing: a ray through the cursor, or through the screen centre (the
    // crosshair) while the mouse is captured, is tested against the terrain
    // every frame for the preview; the next left click places the figure
    // there (InputManager drops clicks on the UI).
    m_pickHitValid = false;
    if (m_observerPicking && (m_mouseCaptured || !io.WantCaptureMouse))
    {
        glm::vec2 ndc(0.0f);
        if (!m_mouseCaptured && io.DisplaySize.x > 0.0f && io.DisplaySize.y > 0.0f)
            ndc = {2.0f * io.MousePos.x / io.DisplaySize.x - 1.0f, 1.0f - 2.0f * io.MousePos.y / io.DisplaySize.y};
        glm::vec3 origin, dir;
        erosion_observer::ScreenRay(glm::inverse(cam.GetViewProjection()), ndc, origin, dir);
        m_pickHitValid = erosion_observer::RayHitTerrain(ground, origin, dir, 4000.0f, m_pickHit);
        // From the free-fly camera the figure faces away from it, so the view
        // starts looking the same way the camera did; in the view it keeps
        // the direction it looks in.
        m_pickFacing = m_observerFacing;
        const glm::vec2 away(m_pickHit.x - origin.x, m_pickHit.z - origin.z);
        if (!m_observerView && glm::length(away) > 1e-3f)
            m_pickFacing = glm::degrees(std::atan2(away.y, away.x));
    }
    if (m_pickHitValid && input.IsMouseButtonPressed(GLFW_MOUSE_BUTTON_LEFT))
    {
        m_observerFacing = m_pickFacing;
        PlaceObserver(m_pickHit);
        m_observerPicking = m_pickingBefore = false;
        m_pickHitValid    = false;
        if (m_observerViewOnPlace)
            SetObserverView(true);
    }

    if (m_observerView)
    {
        // The standard controller still runs (mouse look with TAB or the right
        // button, wheel zoom); only the position is taken over here.
        if (cam.GetMode() != CameraMode::FreeFly)
            cam.SetMode(CameraMode::FreeFly);

        // Street-View drag: the left button grabs the picture, so the view
        // turns the opposite way, by the angle the cursor moved over.
        if (!m_observerPicking && !m_brushOn && !input.IsMouseCaptured() && !io.WantCaptureMouse && io.MouseDown[0] &&
            io.DisplaySize.y > 0.0f)
        {
            const float degPerPixel = cam.GetFOV() / io.DisplaySize.y;
            cam.Rotate(-io.MouseDelta.x * degPerPixel, io.MouseDelta.y * degPerPixel);
        }
        // Arrow keys turn as well.
        const float turn = 70.0f * deltaTime;
        float dYaw = 0.0f, dPitch = 0.0f;
        if (input.IsKeyDown(GLFW_KEY_LEFT))  dYaw   -= turn;
        if (input.IsKeyDown(GLFW_KEY_RIGHT)) dYaw   += turn;
        if (input.IsKeyDown(GLFW_KEY_UP))    dPitch += turn;
        if (input.IsKeyDown(GLFW_KEY_DOWN))  dPitch -= turn;
        if (dYaw != 0.0f || dPitch != 0.0f)
            cam.Rotate(dYaw, dPitch);

        if (m_observerWalk)
        {
            const glm::vec3 f = cam.GetForward();
            glm::vec2 fwd(f.x, f.z);
            fwd = glm::length(fwd) > 1e-4f ? glm::normalize(fwd) : glm::vec2(0.0f, -1.0f);
            const glm::vec2 right(-fwd.y, fwd.x);
            glm::vec2 move(0.0f);
            if (input.IsKeyDown(GLFW_KEY_W)) move += fwd;
            if (input.IsKeyDown(GLFW_KEY_S)) move -= fwd;
            if (input.IsKeyDown(GLFW_KEY_D)) move += right;
            if (input.IsKeyDown(GLFW_KEY_A)) move -= right;
            if (glm::length(move) > 0.0f)
            {
                const bool  sprint = input.IsKeyDown(GLFW_KEY_LEFT_SHIFT) || input.IsKeyDown(GLFW_KEY_RIGHT_SHIFT);
                const float speed  = m_observerWalkSpeed * (sprint ? 3.0f : 1.0f);
                const glm::vec2 p  = m_observerXZ + glm::normalize(move) * speed * deltaTime;
                const float hx = 0.5f * m_genSettings.worldWidth - 1.0f;
                const float hz = 0.5f * m_genSettings.worldHeight - 1.0f;
                m_observerXZ = {std::clamp(p.x, -hx, hx), std::clamp(p.y, -hz, hz)};
            }
        }
        m_observerFacing = cam.GetYaw();
    }

    m_observerGround = ground.Sample(m_observerXZ.x, m_observerXZ.y);
    m_observerWater  = water.Sample(m_observerXZ.x, m_observerXZ.y);

    if (m_observerView)
    {
        // Eyes above the ground; in deep water they stay just above the surface.
        float eye = m_observerGround + m_observerEyeHeight;
        if (m_observerWater > m_minWaterDepth)
            eye = std::max(eye, m_observerGround + m_observerWater + 0.3f);
        // Smoothed, so the grid steps and the moving water do not shake the view.
        m_observerEyeY    = m_observerSnapEye ? eye : glm::mix(m_observerEyeY, eye, 1.0f - std::exp(-12.0f * deltaTime));
        m_observerSnapEye = false;
        cam.SetPosition({m_observerXZ.x, m_observerEyeY, m_observerXZ.y});
    }

    if (m_observerAdded)
    {
        RenderItem& figure   = GetObject(m_observerIndex);
        figure.flags.visible = m_observerShader && !m_observerView;
        // Sunk a little, so on a slope the lower foot does not float.
        figure.transform.SetTranslation({m_observerXZ.x, m_observerGround - 0.05f * m_observerScale, m_observerXZ.y});
        // The figure faces +Z; yaw y looks along (cos y, 0, sin y).
        figure.transform.SetRotation(glm::angleAxis(glm::radians(90.0f - m_observerFacing), glm::vec3(0.0f, 1.0f, 0.0f)));
        figure.transform.SetScale(glm::vec3(m_observerScale));

        // Map marker: a slowly turning diamond above the head, scaled with the
        // distance so it stays the same size on screen.
        const glm::vec3 head(m_observerXZ.x, m_observerGround + erosion_observer::kFigureHeight * m_observerScale,
                             m_observerXZ.y);
        const float size     = std::max(1.0f, 0.03f * glm::length(cam.GetPosition() - head));
        RenderItem& marker   = GetObject(m_markerIndex);
        marker.flags.visible = m_observerShader && m_showMarker && !m_observerView;
        marker.transform.SetTranslation(head + glm::vec3(0.0f, 0.9f * size, 0.0f));
        marker.transform.SetRotation(glm::angleAxis(glm::radians(60.0f * m_time), glm::vec3(0.0f, 1.0f, 0.0f)));
        marker.transform.SetScale(glm::vec3(size));

        // Preview of the spot under the cursor / crosshair.
        const glm::vec3 previewHead = m_pickHit + glm::vec3(0.0f, erosion_observer::kFigureHeight * m_observerScale, 0.0f);
        const float     previewSize = std::max(1.0f, 0.03f * glm::length(cam.GetPosition() - previewHead));
        RenderItem& preview  = GetObject(m_previewIndex);
        preview.flags.visible = m_observerShader && m_pickHitValid;
        preview.transform.SetTranslation(m_pickHit - glm::vec3(0.0f, 0.05f * m_observerScale, 0.0f));
        preview.transform.SetRotation(glm::angleAxis(glm::radians(90.0f - m_pickFacing), glm::vec3(0.0f, 1.0f, 0.0f)));
        preview.transform.SetScale(glm::vec3(m_observerScale));
        RenderItem& previewMarker  = GetObject(m_previewMarkerIndex);
        previewMarker.flags.visible = m_observerShader && m_pickHitValid;
        previewMarker.transform.SetTranslation(previewHead + glm::vec3(0.0f, 0.9f * previewSize, 0.0f));
        previewMarker.transform.SetRotation(marker.transform.GetRotation());
        previewMarker.transform.SetScale(glm::vec3(previewSize));
    }
}

void ErosionScene::UpdateRainBrush(float deltaTime, IInputProvider& input)
{
    Camera&        cam = GetCamera();
    const ImGuiIO& io  = ImGui::GetIO();
    const int      W   = prs_erosion_width(m_sim.get());
    const int      H   = prs_erosion_height(m_sim.get());
    const float    ww  = m_genSettings.worldWidth;
    const float    wh  = m_genSettings.worldHeight;
    const erosion_observer::Grid ground{prs_erosion_terrain(m_sim.get()), W, H, ww, wh};

    if (input.IsKeyPressed(GLFW_KEY_R))
        m_brushOn = !m_brushOn;
    // Turning the brush on frees the mouse (like placing the observer) and
    // stops placing, so the left button only rains.
    if (m_brushOn && !m_brushOnBefore)
    {
        input.SetMouseCaptured(false);
        m_observerPicking = m_pickingBefore = false;
    }
    m_brushOnBefore = m_brushOn;
    m_mouseCaptured = input.IsMouseCaptured();

    m_brushHitValid = false;
    if (m_brushOn && (m_mouseCaptured || !io.WantCaptureMouse))
    {
        glm::vec2 ndc(0.0f);
        if (!m_mouseCaptured && io.DisplaySize.x > 0.0f && io.DisplaySize.y > 0.0f)
            ndc = {2.0f * io.MousePos.x / io.DisplaySize.x - 1.0f, 1.0f - 2.0f * io.MousePos.y / io.DisplaySize.y};
        glm::vec3 origin, dir;
        erosion_observer::ScreenRay(glm::inverse(cam.GetViewProjection()), ndc, origin, dir);
        m_brushHitValid = erosion_observer::RayHitTerrain(ground, origin, dir, 4000.0f, m_brushHit);
    }
    // InputManager reports no button over the UI (and passes it when captured).
    m_brushRaining = m_brushHitValid && input.IsMouseButtonDown(GLFW_MOUSE_BUTTON_LEFT);

    // World -> cell coordinates (grid points span the whole domain).
    const float cellX = ww / static_cast<float>(W - 1);
    const float cellZ = wh / static_cast<float>(H - 1);
    if (m_brushRaining)
        prs_erosion_set_rain_brush(m_sim.get(), (m_brushHit.x / ww + 0.5f) * static_cast<float>(W - 1),
                                   (m_brushHit.z / wh + 0.5f) * static_cast<float>(H - 1),
                                   m_brushRadius / std::min(cellX, cellZ), m_brushRate);
    else
        prs_erosion_set_rain_brush(m_sim.get(), 0.0f, 0.0f, 0.0f, 0.0f);

    // Drops (display only): fall through a cylinder above the disc and start
    // again at the top when they reach the ground.
    auto random01 = [this] {
        m_dropSeed = m_dropSeed * 1664525u + 1013904223u;
        return static_cast<float>(m_dropSeed >> 8) * (1.0f / 16777216.0f);
    };
    const float top = std::max(15.0f, m_brushRadius);
    auto respawn = [&](glm::vec3& p, bool anyHeight) {
        const float a = 6.2831853f * random01();
        const float r = m_brushRadius * std::sqrt(random01());
        p.x = m_brushHit.x + r * std::cos(a);
        p.z = m_brushHit.z + r * std::sin(a);
        p.y = ground.Sample(p.x, p.z) + top * (anyHeight ? random01() : 1.0f);
    };
    constexpr int   kDrops    = 300;
    constexpr float kDropFall = 45.0f; // [world units / s]
    if (!m_brushRaining)
        m_drops.clear();
    else if (m_drops.size() != kDrops)
    {
        m_drops.resize(kDrops);
        for (glm::vec3& p : m_drops)
            respawn(p, true);
    }
    else
    {
        for (glm::vec3& p : m_drops)
        {
            p.y -= kDropFall * deltaTime;
            // A drop outside the moved disc, or on the ground, starts again.
            const glm::vec2 off(p.x - m_brushHit.x, p.z - m_brushHit.z);
            if (p.y < ground.Sample(p.x, p.z) || glm::dot(off, off) > m_brushRadius * m_brushRadius)
                respawn(p, glm::dot(off, off) > m_brushRadius * m_brushRadius);
        }
    }
}

void ErosionScene::DrawRainBrushOverlay()
{
    if (!m_brushOn || !m_brushHitValid || !m_sim)
        return;
    const Camera&  cam = GetCamera();
    const ImGuiIO& io  = ImGui::GetIO();
    const glm::mat4 vp = cam.GetViewProjection();
    ImDrawList*    draw = ImGui::GetForegroundDrawList();
    const erosion_observer::Grid ground{prs_erosion_terrain(m_sim.get()), prs_erosion_width(m_sim.get()),
                                        prs_erosion_height(m_sim.get()), m_genSettings.worldWidth,
                                        m_genSettings.worldHeight};
    // World -> screen pixels; false behind the camera.
    auto toScreen = [&](glm::vec3 p, ImVec2& out) {
        const glm::vec4 c = vp * glm::vec4(p, 1.0f);
        if (c.w <= 1e-3f)
            return false;
        out = {(c.x / c.w * 0.5f + 0.5f) * io.DisplaySize.x, (0.5f - c.y / c.w * 0.5f) * io.DisplaySize.y};
        return true;
    };

    // Ring lying on the terrain (it follows the ground under it).
    const ImU32 ink  = m_brushRaining ? IM_COL32(120, 200, 255, 255) : IM_COL32(230, 240, 255, 220);
    const ImU32 halo = IM_COL32(0, 0, 0, 160);
    constexpr int kSegments = 72;
    ImVec2 pts[kSegments];
    int    n = 0;
    for (int i = 0; i < kSegments; ++i)
    {
        const float a = 6.2831853f * static_cast<float>(i) / kSegments;
        glm::vec3   p(m_brushHit.x + m_brushRadius * std::cos(a), 0.0f, m_brushHit.z + m_brushRadius * std::sin(a));
        p.y = ground.Sample(p.x, p.z) + 0.3f;
        if (toScreen(p, pts[n]))
            ++n;
    }
    if (n == kSegments)
    {
        draw->AddPolyline(pts, n, halo, ImDrawFlags_Closed, 4.0f);
        draw->AddPolyline(pts, n, ink, ImDrawFlags_Closed, 2.0f);
    }
    ImVec2 centre;
    if (toScreen(m_brushHit + glm::vec3(0.0f, 0.3f, 0.0f), centre))
        draw->AddCircleFilled(centre, 3.0f, ink);

    // Falling drops as short streaks.
    const float streak = 0.1f * std::max(15.0f, m_brushRadius);
    for (const glm::vec3& p : m_drops)
    {
        ImVec2 a, b;
        if (toScreen(p, a) && toScreen(p + glm::vec3(0.0f, streak, 0.0f), b))
            draw->AddLine(a, b, IM_COL32(170, 210, 255, 150), 1.5f);
    }

    if (!m_mouseCaptured)
    {
        const char* hint = m_brushRaining ? "Raining" : "Hold the left button to rain";
        const ImVec2 m   = io.MousePos;
        draw->AddText({m.x + 17.0f, m.y + 13.0f}, halo, hint);
        draw->AddText({m.x + 16.0f, m.y + 12.0f}, ink, hint);
    }
}

void ErosionScene::OnImGuiRender()
{
    DrawRainBrushOverlay();
    // Crosshair for the brush with the mouse captured (same as for placing).
    if (m_brushOn && m_mouseCaptured)
    {
        ImDrawList*  draw = ImGui::GetForegroundDrawList();
        const ImVec2 c(0.5f * ImGui::GetIO().DisplaySize.x, 0.5f * ImGui::GetIO().DisplaySize.y);
        draw->AddCircle(c, 6.0f, IM_COL32(0, 0, 0, 200), 16, 4.0f);
        draw->AddCircle(c, 6.0f, IM_COL32(120, 200, 255, 255), 16, 2.0f);
    }
    if (!m_observerPicking)
        return;
    ImDrawList*  draw = ImGui::GetForegroundDrawList();
    const ImU32  ink  = IM_COL32(40, 170, 240, 255);
    const ImU32  halo = IM_COL32(0, 0, 0, 200);
    if (m_mouseCaptured)
    {
        // Crosshair: the mouse is captured, so the screen centre is aimed at.
        const ImVec2 c(0.5f * ImGui::GetIO().DisplaySize.x, 0.5f * ImGui::GetIO().DisplaySize.y);
        for (int pass = 0; pass < 2; ++pass)
        {
            const ImU32 col = pass == 0 ? halo : ink;
            const float w   = pass == 0 ? 4.0f : 2.0f;
            draw->AddCircle(c, 14.0f, col, 32, w);
            draw->AddLine({c.x - 24.0f, c.y}, {c.x - 8.0f, c.y}, col, w);
            draw->AddLine({c.x + 8.0f, c.y}, {c.x + 24.0f, c.y}, col, w);
            draw->AddLine({c.x, c.y - 24.0f}, {c.x, c.y - 8.0f}, col, w);
            draw->AddLine({c.x, c.y + 8.0f}, {c.x, c.y + 24.0f}, col, w);
        }
        const char* hint = m_pickHitValid ? "Click to place" : "Aim at the terrain";
        draw->AddText({c.x + 21.0f, c.y + 19.0f}, halo, hint);
        draw->AddText({c.x + 20.0f, c.y + 18.0f}, ink, hint);
    }
    else if (m_pickHitValid)
    {
        const ImVec2 m = ImGui::GetIO().MousePos;
        draw->AddText({m.x + 17.0f, m.y + 13.0f}, halo, "Click to place");
        draw->AddText({m.x + 16.0f, m.y + 12.0f}, ink, "Click to place");
    }
}

void ErosionScene::OnTerrainTabUI()
{
    auto Row = [](const char* label, const char* fmt, auto... args) {
        ImGui::PushStyleColor(ImGuiCol_Text, Pal::TextDim);
        ImGui::TextUnformatted(label);
        ImGui::PopStyleColor();
        ImGui::SameLine(130);
        ImGui::Text(fmt, args...);
    };

    // ── Simulation control ───────────────────────────────────────────────────
    if (SectionHeader("Simulation"))
    {
        if (ImGui::Button(m_running ? "Pause##sim" : "Run##sim", ImVec2(80, 0)))
            m_running = !m_running;
        ImGui::SameLine();
        if (ImGui::Button("Step##sim", ImVec2(60, 0)) && m_sim)
            prs_erosion_step(m_sim.get(), 1);
        ImGui::SameLine();
        if (ImGui::Button("Reset##sim", ImVec2(-1, 0)))
            ResetSimulation();

        ImGui::SliderInt("Steps / frame##sim", &m_stepsPerFrame, 1, 64);

        const int maxThreads = std::max(1, prs_erosion_max_threads());
        if (ImGui::SliderInt("Threads##sim", &m_threads, 1, maxThreads) && m_sim)
            prs_erosion_set_threads(m_sim.get(), m_threads);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Simulation threads (OpenMP); each thread runs AVX2 SIMD.\n"
                              "The result is identical for every value; only the speed changes.\n"
                              "Set automatically when the grid changes: 1 at 128x128,\n"
                              "2 at 256x256, 8 at 512x512 (fastest on the i7-1355U).");

        static const char* kSizes[] = {"128", "256", "512"};
        int sizeIdx = m_gridSize == 128 ? 0 : (m_gridSize == 512 ? 2 : 1);
        if (ImGui::Combo("Grid##sim", &sizeIdx, kSizes, IM_ARRAYSIZE(kSizes)))
        {
            m_gridSize = sizeIdx == 0 ? 128 : (sizeIdx == 2 ? 512 : 256);
            // Threads follow the grid (fastest measured value); the slider can
            // still override it until the next grid change.
            m_threads = DefaultThreadsForGrid(m_gridSize);
            ResetSimulation(); // clamps m_threads and applies it
        }
        if (ImGui::InputInt("Seed##sim", &m_seed))
            ResetSimulation();
        ImGui::Spacing();
    }

    // ── Observer (Street View) ───────────────────────────────────────────────
    if (SectionHeader("Observer"))
    {
        if (m_observerPicking)
            ImGui::PushStyleColor(ImGuiCol_Button, Pal::Accent);
        if (ImGui::Button(m_observerPicking ? "Click the terrain...##obs" : "Place (P)##obs", ImVec2(150, 0)))
            m_observerPicking = !m_observerPicking;
        if (m_observerPicking)
            ImGui::PopStyleColor();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Frees the mouse; then left-click a spot on the terrain\n"
                              "(the cyan figure shows where). After TAB (mouse captured)\n"
                              "aim with the crosshair in the screen centre and click.\n"
                              "In the view, placing again moves the observer there.");
        ImGui::SameLine();
        if (ImGui::Button(m_observerView ? "Leave view (V)##obs" : "Look around (V)##obs", ImVec2(-1, 0)))
            SetObserverView(!m_observerView);

        ImGui::Checkbox("Look around after placing##obs", &m_observerViewOnPlace);
        float xz[2] = {m_observerXZ.x, m_observerXZ.y};
        const float hx = 0.5f * m_genSettings.worldWidth - 1.0f;
        if (ImGui::SliderFloat2("Position X, Z##obs", xz, -hx, hx, "%.0f"))
            PlaceObserver({xz[0], 0.0f, xz[1]});
        ImGui::SliderFloat("Eye height##obs", &m_observerEyeHeight, 0.5f, 30.0f, "%.1f");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Above the ground in world units (the domain is %.0f across).\n"
                              "1.7 = a person; higher = a lookout tower.",
                              m_genSettings.worldWidth);
        ImGui::SliderFloat("Figure size##obs", &m_observerScale, 1.0f, 10.0f, "%.1fx");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Only the figure seen from the free camera; 1 = person size (%.2f units).",
                              erosion_observer::kFigureHeight);
        ImGui::Checkbox("Map marker##obs", &m_showMarker);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Yellow diamond above the figure, the same size on screen at any distance.");
        ImGui::Checkbox("Walk (WASD)##obs", &m_observerWalk);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-1);
        ImGui::SliderFloat("##obswalk", &m_observerWalkSpeed, 1.0f, 30.0f, "%.0f u/s");

        ImGui::PushStyleColor(ImGuiCol_Text, Pal::TextDim);
        ImGui::Text("Ground %.2f, water %.2f", m_observerGround, m_observerWater);
        ImGui::TextWrapped("In the view: drag with the left button, hold the right button or press TAB "
                           "to look around; arrow keys turn, the mouse wheel zooms.");
        ImGui::PopStyleColor();
        ImGui::Spacing();
    }

    // ── Rain brush ───────────────────────────────────────────────────────────
    if (SectionHeader("Rain brush"))
    {
        ImGui::Checkbox("Rain under the mouse (R)##rb", &m_brushOn);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Frees the mouse; hold the left button over the terrain to rain on the\n"
                              "ring under the cursor. After TAB (mouse captured) the screen centre aims.\n"
                              "Water is added only while the simulation runs.");
        ImGui::SliderFloat("Radius##rb", &m_brushRadius, 2.0f, 80.0f, "%.0f");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("World units (the domain is %.0f across).", m_genSettings.worldWidth);
        ImGui::SliderFloat("Intensity##rb", &m_brushRate, 0.05f, 5.0f, "%.2f /s", ImGuiSliderFlags_Logarithmic);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Water height added per second on the disc (Rain in the Water\n"
                              "section is the same quantity over the whole map, default 0.005).");
        ImGui::PushStyleColor(ImGuiCol_Text, Pal::TextDim);
        if (!m_brushOn)
            ImGui::TextUnformatted("Off");
        else if (m_brushRaining)
            ImGui::Text("Raining at %.0f, %.0f%s", m_brushHit.x, m_brushHit.z, m_running ? "" : " (paused: no water)");
        else
            ImGui::TextUnformatted(m_brushHitValid ? "Hold the left button" : "Point at the terrain");
        ImGui::PopStyleColor();
        ImGui::Spacing();
    }

    // ── Terrain generation ───────────────────────────────────────────────────
    if (SectionHeader("Terrain"))
    {
        ImGui::BeginDisabled(m_riverMode);
        static const char* kSources[] = {"Landforms (PRS DLL)", "Engine generator"};
        if (ImGui::Combo("Generator##t", &m_terrainSource, kSources, IM_ARRAYSIZE(kSources)))
            ResetSimulation();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Landforms: our generator in prs_erosion.dll, controlled by the sliders\n"
                              "below (SIMD + OpenMP, regenerates while you drag).\n"
                              "Engine generator: the renderer's TerrainGenerator (seed only).\n"
                              "(The river scenario brings its own terrain.)");

        if (m_terrainSource == TerrainLandform)
        {
            // Presets fill the sliders; the sliders can then be tuned further
            // (the combo then shows "Custom").
            const LandformPreset& cur = kLandformPresets[m_landformPreset];
            const bool matches = cur.featureSize == m_landform.featureSize &&
                                 cur.mountains == m_landform.mountains && cur.plains == m_landform.plains &&
                                 cur.valleys == m_landform.valleys && cur.karst == m_landform.karst &&
                                 cur.roughness == m_landform.roughness && cur.warp == m_landform.warp;
            const char* presetName = matches ? cur.name : "Custom";
            if (ImGui::BeginCombo("Preset##t", presetName))
            {
                for (int i = 0; i < IM_ARRAYSIZE(kLandformPresets); ++i)
                {
                    if (ImGui::Selectable(kLandformPresets[i].name, i == m_landformPreset))
                    {
                        const LandformPreset& p = kLandformPresets[i];
                        m_landformPreset       = i;
                        m_landform.featureSize = p.featureSize;
                        m_landform.mountains   = p.mountains;
                        m_landform.plains      = p.plains;
                        m_landform.valleys     = p.valleys;
                        m_landform.karst       = p.karst;
                        m_landform.roughness   = p.roughness;
                        m_landform.warp        = p.warp;
                        RegenerateTerrain();
                    }
                }
                ImGui::EndCombo();
            }

            // Each slider regenerates the terrain: live while dragging, or
            // once on release when "Live preview" is off (large grids).
            bool changed = false;
            auto TerrainSlider = [&](const char* label, float* v, const char* tip) {
                const bool moved = ImGui::SliderFloat(label, v, 0.0f, 1.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", tip);
                if ((moved && m_liveTerrain) || (!m_liveTerrain && ImGui::IsItemDeactivatedAfterEdit()))
                    changed = true;
            };
            TerrainSlider("Mountains##t",    &m_landform.mountains,
                          "How much of the map is covered by sharp ridged mountains, and how high they are.");
            TerrainSlider("Plains##t",       &m_landform.plains,
                          "How much of the map is low, flat plain (mountains do not grow there).");
            TerrainSlider("Valleys##t",      &m_landform.valleys,
                          "Network of winding valleys; rain water collects and flows along them.");
            TerrainSlider("Karst (uvale)##t", &m_landform.karst,
                          "Closed karst depressions with a flat floor; they fill up into lakes.");
            TerrainSlider("Roughness##t",    &m_landform.roughness,
                          "Amount of small detail on top of the large shapes.");
            TerrainSlider("Feature size##t", &m_landform.featureSize,
                          "0 = many small hills, 1 = a few large landforms.");
            TerrainSlider("Warp##t",         &m_landform.warp,
                          "How twisted the ridges and valleys are (domain warp).");
            if (changed)
                RegenerateTerrain();

            ImGui::Checkbox("Live preview##t", &m_liveTerrain);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Regenerate while a slider is dragged (restarts the simulation).\n"
                                  "Off: only when the slider is released.");
            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Text, Pal::TextDim);
            ImGui::Text("generated in %.1f ms", m_genMs);
            ImGui::PopStyleColor();
        }
        ImGui::EndDisabled();
        ImGui::Spacing();
    }

    // ── Water ────────────────────────────────────────────────────────────────
    if (SectionHeader("Water"))
    {
        ImGui::SliderFloat("Rain##w",        &m_params.rainRate,        0.0f, 0.2f, "%.3f");
        ImGui::SliderFloat("Evaporation##w", &m_params.evaporationRate, 0.0f, 0.2f, "%.3f");
        ImGui::SliderFloat("dt##w",          &m_params.dt,              0.002f, 0.05f, "%.3f");
        ImGui::SliderFloat("Wave damping##w", &m_params.fluxDamping,    0.0f, 5.0f, "%.1f /s");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Slows water only where it flows against the slope (sloshing waves,\n"
                              "climbing uphill); rivers and downhill flow keep full speed.\n"
                              "0 = none (Mei et al.): deep lakes never settle and turn spiky.");
        ImGui::Checkbox("Show water##w", &m_showWater);
        ImGui::SliderFloat("Min visible depth##w", &m_minWaterDepth, 0.0f, 2.0f, "%.2f");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Thinner water (e.g. the rain film on slopes) is not drawn.");
        ImGui::SliderFloat("Deep colour at##w", &m_deepWaterDepth, 0.5f, 20.0f, "%.1f");
        ImGui::SliderFloat("Turbidity##w", &m_turbidity, 0.0f, 50.0f, "%.1f");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("How quickly water carrying sediment turns muddy brown (0 = always clear).");
        ImGui::Spacing();
    }

    // ── Erosion ──────────────────────────────────────────────────────────────
    if (SectionHeader("Erosion"))
    {
        bool erosionEnabled = m_params.erosionEnabled != 0;
        if (ImGui::Checkbox("Enabled##e", &erosionEnabled))
            m_params.erosionEnabled = erosionEnabled ? 1 : 0;
        ImGui::SliderFloat("Kc capacity##e",   &m_params.sedimentCapacity, 0.0f, 2.0f, "%.2f");
        ImGui::SliderFloat("Ks dissolve##e",   &m_params.dissolvingRate,   0.0f, 2.0f, "%.2f");
        ImGui::SliderFloat("Kd deposit##e",    &m_params.depositionRate,   0.0f, 2.0f, "%.2f");
        ImGui::SliderFloat("Kdmax depth##e",   &m_params.maxErosionDepth,  0.0f, 2.0f, "%.2f");
        ImGui::SliderFloat("Max Froude##e",    &m_params.maxFroude,        0.0f, 3.0f, "%.1f");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Caps the water speed used for erosion at Fr * sqrt(g * depth).\n"
                              "0 = no cap (Mei et al.): a thin rain film gets ~100 m/s, strips all\n"
                              "soil in seconds and fills the valleys with flat sediment.");
        int transport = m_params.sedimentTransport == PRS_TRANSPORT_FLUX ? 0 : 1;
        static const char* kTransport[] = {"Flux (conservative)", "Semi-Lagrangian (Mei)"};
        if (ImGui::Combo("Transport##e", &transport, kTransport, IM_ARRAYSIZE(kTransport)))
            m_params.sedimentTransport = transport == 0 ? PRS_TRANSPORT_FLUX
                                                        : PRS_TRANSPORT_SEMI_LAGRANGIAN;
        bool thermal = m_params.thermalEnabled != 0;
        if (ImGui::Checkbox("Thermal erosion##e", &thermal))
            m_params.thermalEnabled = thermal ? 1 : 0;
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Slope collapse: soil steeper than the talus angle slides to lower\n"
                              "neighbours (rock stays). Smooths the narrow channels the water digs.");
        ImGui::BeginDisabled(!thermal);
        ImGui::SliderFloat("Talus angle##e",  &m_params.talusAngleDeg, 15.0f, 60.0f, "%.0f deg");
        ImGui::SliderFloat("Thermal rate##e", &m_params.thermalRate,   0.0f, 10.0f, "%.1f /s");
        ImGui::EndDisabled();
        ImGui::Checkbox("Show eroded / deposited##e", &m_showErosionTint);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Eroded ground shows reddish subsoil, deposits show silt and sand.");
        ImGui::Spacing();
    }

    // ── Bedrock ──────────────────────────────────────────────────────────────
    if (SectionHeader("Bedrock"))
    {
        // Where the rock is. Changing it restarts the simulation, because the
        // rock is defined relative to the initial terrain.
        ImGui::BeginDisabled(m_riverMode);
        static const char* kModes[] = {"None", "Uniform soil layer", "Generator rock mask"};
        if (ImGui::Combo("Rock##b", &m_bedrockMode, kModes, IM_ARRAYSIZE(kModes)))
            ResetSimulation();
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("None: everything can erode.\n"
                              "Uniform soil layer: rock follows the terrain under a soil layer.\n"
                              "Generator rock mask: bare rock where the terrain generator marks rock.\n"
                              "(The river scenario defines its own rock.)");

        ImGui::SliderFloat("Soil depth##b", &m_soilDepth, 0.0f, 5.0f, "%.2f");
        if (ImGui::IsItemDeactivatedAfterEdit() && (m_riverMode || m_bedrockMode != BedrockNone))
            ResetSimulation();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Soil thickness above the rock. Erosion stops when it reaches the rock.");

        ImGui::SliderFloat("Rock erodibility##b", &m_params.rockErodibility, 0.0f, 1.0f, "%.3f",
                           ImGuiSliderFlags_Logarithmic);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("0 = rock never erodes; 0.05 = 20x slower than soil; 1 = same as soil.");

        ImGui::Checkbox("Show bare rock##b", &m_showBareRock);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Shade exposed bedrock as rock, with stones where the soil is thin.");

        ImGui::Spacing();
        if (ImGui::Button(m_riverMode ? "Back to terrain##b" : "River scenario##b", ImVec2(-1, 0)))
        {
            m_riverMode = !m_riverMode;
            if (m_riverMode)
            {
                // The river is fed by its source only, so the channel stays readable.
                m_rainBeforeRiver = m_params.rainRate;
                m_params.rainRate = 0.0f;
            }
            else
            {
                m_params.rainRate = m_rainBeforeRiver;
            }
            ResetSimulation();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Valley with a meandering bare-rock channel, a source at the top\n"
                              "and a basin at the bottom where the water collects.");
        if (m_riverMode)
        {
            ImGui::SliderFloat("River source##b", &m_river.sourceRate, 0.1f, 2.0f, "%.2f");
            if (ImGui::IsItemDeactivatedAfterEdit())
                ResetSimulation();
        }
        ImGui::Spacing();
    }

    // ── Ground textures ──────────────────────────────────────────────────────
    if (m_hasRockShader && SectionHeader("Ground textures"))
    {
        ImGui::BeginDisabled(!m_groundTextures.IsLoaded());
        ImGui::Checkbox("Photo textures##t", &m_useGroundTextures);
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("CC0 ground scans (Poly Haven): grass, dirt, rock, sand, snow, gravel,\n"
                              "placed by the simulation (eroded ground = dirt, deposits = sand,\n"
                              "thin soil = gravel, bedrock and cliffs = rock).\n"
                              "Off: the procedural palette.");
        static const int   kSizes[]     = {4096, 2048, 1024};
        static const char* kSizeNames[] = {"4K (4096)", "2K (2048)", "1K (1024)"};
        int sizeIdx = m_groundTexSize >= 4096 ? 0 : (m_groundTexSize >= 2048 ? 1 : 2);
        if (ImGui::Combo("Resolution##t", &sizeIdx, kSizeNames, IM_ARRAYSIZE(kSizeNames)) &&
            kSizes[sizeIdx] != m_groundTexSize)
        {
            m_groundTexSize = kSizes[sizeIdx];
            if (!m_groundTextures.Load("assets/textures/erosion", m_groundTexSize))
                m_useGroundTextures = false;
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Lower resolutions use less video memory (for weaker GPUs).");
        ImGui::BeginDisabled(!m_useGroundTextures || !m_groundTextures.IsLoaded());
        ImGui::SliderFloat("Tile scale##t",   &m_groundTexScale,    0.25f, 4.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Size of one texture repeat (1 = grass 40, dirt 7, rock 6, sand 20,\n"
                              "snow 10, gravel 6 world units).");
        ImGui::SliderFloat("Palette colour##t", &m_groundColorMatch, 0.0f, 1.0f, "%.2f");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("1 = each scan is recoloured to the simulation palette (lush/dry grass,\n"
                              "topsoil/subsoil, silt/sand); the photo only gives the detail.\n"
                              "0 = the scans' own colours.");
        ImGui::SliderFloat("Normal strength##t", &m_groundNormal, 0.0f, 2.0f, "%.2f");
        ImGui::SliderFloat("Height blend##t",    &m_groundHeightBlend, 0.0f, 2.0f, "%.2f");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Where two layers meet, the higher texels of each win\n"
                              "(sand between stones, grass tufts over dirt). 0 = plain cross-fade.");
        ImGui::EndDisabled();
        ImGui::PushStyleColor(ImGuiCol_Text, Pal::TextMid);
        if (m_groundTextures.IsLoaded())
        {
            Row("Loaded",       "%d x %d, %s", m_groundTextures.Size(), m_groundTextures.Size(),
                m_groundTextures.Compressed() ? "BC1/BC5" : "RGBA8/BC5");
            Row("Video memory", "%.0f MB", m_groundTextures.GpuMB());
            Row("Load time",    "%.0f ms", m_groundTextures.LoadMs());
        }
        else
            Row("Not loaded", "%s", m_groundTextures.Error().c_str());
        ImGui::PopStyleColor();
        ImGui::Spacing();
    }

    // ── Stats ────────────────────────────────────────────────────────────────
    if (SectionHeader("Stats") && m_sim)
    {
        PrsErosionStats st{};
        prs_erosion_get_stats(m_sim.get(), &st);
        const int    W        = prs_erosion_width(m_sim.get());
        const int    H        = prs_erosion_height(m_sim.get());
        const double cells    = static_cast<double>(W) * H;
        const double material = st.totalMaterial;
        ImGui::PushStyleColor(ImGuiCol_Text, Pal::TextMid);
        Row("Grid",         "%d x %d", W, H);
        Row("Sim step",     "%.3f ms", m_simMsPerStep);
        Row("Sim threads",  "%d", prs_erosion_get_threads(m_sim.get()));
        Row("Throughput",   "%.1f Mcells/s", m_simMsPerStep > 0.0 ? cells / (m_simMsPerStep * 1e3) : 0.0);
        Row("Mesh update",  "%.2f ms", m_meshMs);
        Row("Steps",        "%lld", st.steps);
        Row("Sim time",     "%.1f s", st.simTime);
        Row("Water volume", "%.3e", st.totalWater);
        Row("Material drift", "%+.2e", m_material0 > 0.0 ? (material - m_material0) / m_material0 : 0.0);
        if (st.rockCells > 0)
        {
            Row("Bare rock",   "%.1f %%", 100.0 * static_cast<double>(st.bareRockCells) / cells);
            Row("Soil volume", "%.3e", st.soilVolume);
        }
        ImGui::PopStyleColor();
        ImGui::Spacing();
    }

    // ── Atmosphere ───────────────────────────────────────────────────────────
    if (SectionHeader("Atmosphere", false))
    {
        ImGui::DragFloat("Fog Density##atm", &m_fogDensity, 0.0001f, 0.0f, 0.02f, "%.4f");
        ImGui::ColorEdit3("Fog Color##atm", &m_fogColor.x);
    }
}
