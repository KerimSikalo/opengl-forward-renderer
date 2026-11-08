#include "ErosionScene.h"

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

#include "erosion/Diagnostics.h"
#include "erosion/Grid.h"

#include <imgui.h>
#include <spdlog/spdlog.h>
#include <glm/glm.hpp>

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

} // namespace

bool ErosionScene::Setup()
{
    spdlog::info("[ErosionScene] Setting up");
    SetSceneName("Erosion (PRS)");

    m_terrainShader = AssetImporter::LoadShader("assets/shaders/terrain.vert", "assets/shaders/terrain.frag");
    m_waterShader   = AssetImporter::LoadShader("assets/shaders/basic.vert", "assets/shaders/basic.frag");
    if (!m_terrainShader || !m_terrainShader->IsValid() || !m_waterShader || !m_waterShader->IsValid())
    {
        spdlog::error("[ErosionScene] Failed to load shaders");
        return false;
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

    // Simulation defaults for the demo: light steady rain, everything else from
    // erosion::Params. Rain/evaporation equilibrium on flat ground is rain / Ke
    // (0.005 / 0.015 = 0.33 m), so the terrain does not flood.
    m_params.rainRate = 0.005f;

    ResetSimulation();
    spdlog::info("[ErosionScene] Setup complete");
    return true;
}

void ErosionScene::ResetSimulation()
{
    // ── Initial terrain from the renderer's generator (its own erosion off) ──
    m_genSettings.gridWidth             = static_cast<uint32_t>(m_gridSize);
    m_genSettings.gridHeight            = static_cast<uint32_t>(m_gridSize);
    m_genSettings.seed                  = static_cast<uint32_t>(m_seed);
    m_genSettings.erosionEnabled        = false;
    m_genSettings.thermalErosionEnabled = false;
    m_genSettings.useHeightmap          = false;
    m_heightfield = TerrainGenerator::GenerateHeightfield(m_genSettings, m_classSettings);

    // ── Copy heights into the simulation grid (same row-major z * W + x layout) ──
    const int   W        = static_cast<int>(m_heightfield.width);
    const int   H        = static_cast<int>(m_heightfield.height);
    const float cellSize = m_genSettings.worldWidth / static_cast<float>(W - 1); // matches TerrainMeshBuilder
    erosion::Grid grid(W, H, cellSize);
    for (std::size_t i = 0; i < grid.cellCount(); ++i)
        grid.b[i] = m_heightfield.samples[i].height;

    m_sim       = std::make_unique<erosion::Simulation>(std::move(grid), m_params);
    m_material0 = erosion::totalMaterial(m_sim->grid());

    RebuildMeshes(/*recreateBuffers=*/true);
}

void ErosionScene::RebuildMeshes(bool recreateBuffers)
{
    m_meshData = TerrainMeshBuilder::BuildMeshData(m_heightfield);

    if (recreateBuffers)
    {
        m_terrainBuffer = TerrainMeshBuilder::UploadMeshData(m_meshData, GL_DYNAMIC_DRAW);
        if (!m_terrainBuffer)
        {
            spdlog::error("[ErosionScene] Failed to upload terrain mesh");
            return;
        }
        m_terrainBuffer->SetLocalBounds(DynamicBounds(m_genSettings));

        // Water uses the same grid topology (indices) with VertexPC vertices.
        m_waterVertices.assign(m_meshData.vertices.size(), VertexPC{});
        UpdateWaterVertices();
        m_waterBuffer = std::make_unique<MeshBuffer>(
            m_waterVertices.data(),
            static_cast<GLsizeiptr>(m_waterVertices.size() * sizeof(VertexPC)),
            static_cast<GLsizei>(m_waterVertices.size()),
            m_meshData.indices.data(),
            static_cast<GLsizei>(m_meshData.indices.size()),
            PrimitiveMeshData::CreateLayout(),
            GL_DYNAMIC_DRAW);
        m_waterBuffer->SetLocalBounds(DynamicBounds(m_genSettings));

        RenderItem terrain;
        terrain.mesh                = m_terrainBuffer.get();
        terrain.material            = m_terrainInstance.get();
        terrain.flags.castShadow    = true;
        terrain.flags.receiveShadow = true;

        RenderItem water;
        water.mesh                = m_waterBuffer.get();
        water.shader              = m_waterShader.get();
        water.flags.castShadow    = false;
        water.flags.receiveShadow = false;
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

void ErosionScene::UpdateTerrainVertices()
{
    // Simulation heights -> heightfield -> normals, slope, material zones -> mesh.
    const erosion::Grid& g  = m_sim->grid();
    const float          hs = m_genSettings.heightScale;
    for (std::size_t i = 0; i < g.cellCount(); ++i)
    {
        m_heightfield.samples[i].height           = g.b[i];
        m_heightfield.samples[i].normalizedHeight = g.b[i] / hs;
    }
    TerrainGenerator::RebuildDerivedData(m_heightfield, m_classSettings);
    m_meshData = TerrainMeshBuilder::BuildMeshData(m_heightfield);
    m_terrainBuffer->UpdateVertices(m_meshData.vertices.data(),
        static_cast<GLsizeiptr>(m_meshData.vertices.size() * sizeof(TerrainVertex)));
}

void ErosionScene::UpdateWaterVertices()
{
    const erosion::Grid& g  = m_sim->grid();
    const int            W  = g.width;
    const int            H  = g.height;
    const float          ww = m_genSettings.worldWidth;
    const float          wh = m_genSettings.worldHeight;

    const glm::vec3 shallow{0.35f, 0.66f, 0.86f};
    const glm::vec3 deep   {0.03f, 0.16f, 0.36f};

    for (int z = 0; z < H; ++z)
    {
        for (int x = 0; x < W; ++x)
        {
            const std::size_t i = g.idx(x, z);
            const float       d = g.d[i];
            VertexPC&         v = m_waterVertices[i];
            v.position.x = (static_cast<float>(x) / static_cast<float>(W - 1) - 0.5f) * ww;
            v.position.z = (static_cast<float>(z) / static_cast<float>(H - 1) - 0.5f) * wh;
            // Dry (or almost dry) cells sink below the terrain so they are hidden.
            v.position.y = d > m_minWaterDepth ? g.b[i] + d : g.b[i] - 1.0f;
            const float t = std::clamp(d / m_deepWaterDepth, 0.0f, 1.0f);
            v.color = glm::mix(shallow, deep, std::sqrt(t));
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
    ShaderProgram::Unbind();
}

void ErosionScene::OnUpdate(float deltaTime, IInputProvider& input)
{
    UpdateStandardCameraAndPlayer(deltaTime, input, m_playerPos, m_moveDirXZ);
    ApplyMaterialUniforms();

    if (!m_sim || !m_terrainBuffer)
        return;

    if (m_running)
    {
        m_sim->params() = m_params;
        const auto t0 = Clock::now();
        m_sim->run(m_stepsPerFrame);
        m_simMsPerStep = MsSince(t0) / std::max(1, m_stepsPerFrame);
    }

    const auto t1 = Clock::now();
    UpdateTerrainVertices();
    if (m_showWater)
    {
        UpdateWaterVertices();
        m_waterBuffer->UpdateVertices(m_waterVertices.data(),
            static_cast<GLsizeiptr>(m_waterVertices.size() * sizeof(VertexPC)));
    }
    m_meshMs = MsSince(t1);

    GetObject(m_waterIndex).flags.visible = m_showWater;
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
            m_sim->run(1);
        ImGui::SameLine();
        if (ImGui::Button("Reset##sim", ImVec2(-1, 0)))
            ResetSimulation();

        ImGui::SliderInt("Steps / frame##sim", &m_stepsPerFrame, 1, 64);

        static const char* kSizes[] = {"128", "256", "512"};
        int sizeIdx = m_gridSize == 128 ? 0 : (m_gridSize == 512 ? 2 : 1);
        if (ImGui::Combo("Grid##sim", &sizeIdx, kSizes, IM_ARRAYSIZE(kSizes)))
        {
            m_gridSize = sizeIdx == 0 ? 128 : (sizeIdx == 2 ? 512 : 256);
            ResetSimulation();
        }
        if (ImGui::InputInt("Seed##sim", &m_seed))
            ResetSimulation();
        ImGui::Spacing();
    }

    // ── Water ────────────────────────────────────────────────────────────────
    if (SectionHeader("Water"))
    {
        ImGui::SliderFloat("Rain##w",        &m_params.rainRate,        0.0f, 0.2f, "%.3f");
        ImGui::SliderFloat("Evaporation##w", &m_params.evaporationRate, 0.0f, 0.2f, "%.3f");
        ImGui::SliderFloat("dt##w",          &m_params.dt,              0.002f, 0.05f, "%.3f");
        ImGui::Checkbox("Show water##w", &m_showWater);
        ImGui::SliderFloat("Min visible depth##w", &m_minWaterDepth, 0.0f, 2.0f, "%.2f");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Thinner water (e.g. the rain film on slopes) is not drawn.");
        ImGui::SliderFloat("Deep colour at##w", &m_deepWaterDepth, 0.5f, 20.0f, "%.1f");
        ImGui::Spacing();
    }

    // ── Erosion ──────────────────────────────────────────────────────────────
    if (SectionHeader("Erosion"))
    {
        ImGui::Checkbox("Enabled##e", &m_params.erosionEnabled);
        ImGui::SliderFloat("Kc capacity##e",   &m_params.sedimentCapacity, 0.0f, 2.0f, "%.2f");
        ImGui::SliderFloat("Ks dissolve##e",   &m_params.dissolvingRate,   0.0f, 2.0f, "%.2f");
        ImGui::SliderFloat("Kd deposit##e",    &m_params.depositionRate,   0.0f, 2.0f, "%.2f");
        ImGui::SliderFloat("Kdmax depth##e",   &m_params.maxErosionDepth,  0.0f, 2.0f, "%.2f");
        int transport = m_params.sedimentTransport == erosion::SedimentTransport::Flux ? 0 : 1;
        static const char* kTransport[] = {"Flux (conservative)", "Semi-Lagrangian (Mei)"};
        if (ImGui::Combo("Transport##e", &transport, kTransport, IM_ARRAYSIZE(kTransport)))
            m_params.sedimentTransport = transport == 0 ? erosion::SedimentTransport::Flux
                                                        : erosion::SedimentTransport::SemiLagrangian;
        ImGui::Spacing();
    }

    // ── Stats ────────────────────────────────────────────────────────────────
    if (SectionHeader("Stats") && m_sim)
    {
        const erosion::Grid& g = m_sim->grid();
        const double cells     = static_cast<double>(g.cellCount());
        const double material  = erosion::totalMaterial(g);
        ImGui::PushStyleColor(ImGuiCol_Text, Pal::TextMid);
        Row("Grid",         "%d x %d", g.width, g.height);
        Row("Sim step",     "%.3f ms", m_simMsPerStep);
        Row("Throughput",   "%.1f Mcells/s", m_simMsPerStep > 0.0 ? cells / (m_simMsPerStep * 1e3) : 0.0);
        Row("Mesh update",  "%.2f ms", m_meshMs);
        Row("Steps",        "%ld", m_sim->stepCount());
        Row("Sim time",     "%.1f s", m_sim->time());
        Row("Water volume", "%.3e", erosion::totalWater(g));
        Row("Material drift", "%+.2e", m_material0 > 0.0 ? (material - m_material0) / m_material0 : 0.0);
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
