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

} // namespace

bool ErosionScene::Setup()
{
    spdlog::info("[ErosionScene] Setting up");
    SetSceneName("Erosion (PRS)");

    // Stock terrain shading plus a bare-rock tint; falls back to the stock
    // shader (no tint) if the wrapper does not compile.
    m_terrainShader = AssetImporter::LoadShader("assets/shaders/terrain.vert", "assets/shaders/erosion_terrain.frag");
    m_hasRockShader = m_terrainShader && m_terrainShader->IsValid();
    if (!m_hasRockShader)
    {
        spdlog::warn("[ErosionScene] erosion_terrain.frag failed to load - bare rock will not be tinted");
        m_terrainShader = AssetImporter::LoadShader("assets/shaders/terrain.vert", "assets/shaders/terrain.frag");
    }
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

    if (prs_erosion_api_version() != PRS_EROSION_API_VERSION)
    {
        spdlog::error("[ErosionScene] prs_erosion.dll API version {} does not match header version {}",
                      prs_erosion_api_version(), PRS_EROSION_API_VERSION);
        return false;
    }

    // Simulation defaults for the demo: light steady rain, everything else from
    // the library defaults. Rain/evaporation equilibrium on flat ground is rain / Ke
    // (0.005 / 0.015 = 0.33 m), so the terrain does not flood.
    prs_erosion_default_params(&m_params);
    m_params.rainRate = 0.005f;

    // River scenario: lift the valley so its floor is above the palette's
    // water/sand height bands (those are meant for a sea-level water plane).
    prs_erosion_default_river_settings(&m_river);
    m_river.baseHeight = 0.14f * m_genSettings.heightScale;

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
    std::vector<float> terrain(static_cast<std::size_t>(W) * H);
    for (std::size_t i = 0; i < terrain.size(); ++i)
        terrain[i] = m_heightfield.samples[i].height;

    m_sim.reset(prs_erosion_create(W, H, cellSize, terrain.data(), &m_params));
    if (!m_sim)
    {
        spdlog::error("[ErosionScene] prs_erosion_create failed: {}", prs_erosion_last_error());
        return;
    }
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

void ErosionScene::RebuildMeshes(bool recreateBuffers)
{
    m_meshData = TerrainMeshBuilder::BuildMeshData(m_heightfield);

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
    SyncHeightfieldFromSimulation();
    m_meshData = TerrainMeshBuilder::BuildMeshData(m_heightfield);
    UploadVertices(m_terrainVbo, m_meshData.vertices.data(),
        static_cast<GLsizeiptr>(m_meshData.vertices.size() * sizeof(TerrainVertex)));
}

void ErosionScene::UpdateWaterVertices()
{
    const float*         b  = prs_erosion_terrain(m_sim.get());
    const float*         dw = prs_erosion_water(m_sim.get());
    const int            W  = prs_erosion_width(m_sim.get());
    const int            H  = prs_erosion_height(m_sim.get());
    const float          ww = m_genSettings.worldWidth;
    const float          wh = m_genSettings.worldHeight;

    const glm::vec3 shallow{0.35f, 0.66f, 0.86f};
    const glm::vec3 deep   {0.03f, 0.16f, 0.36f};

    for (int z = 0; z < H; ++z)
    {
        for (int x = 0; x < W; ++x)
        {
            const std::size_t i = static_cast<std::size_t>(z) * W + x;
            const float       d = dw[i];
            VertexPC&         v = m_waterVertices[i];
            v.position.x = (static_cast<float>(x) / static_cast<float>(W - 1) - 0.5f) * ww;
            v.position.z = (static_cast<float>(z) / static_cast<float>(H - 1) - 0.5f) * wh;
            // Dry (or almost dry) cells sink below the terrain so they are hidden.
            v.position.y = d > m_minWaterDepth ? b[i] + d : b[i] - 1.0f;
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
    if (m_hasRockShader)
        m_terrainShader->SetUniform("u_BareRockStrength", m_showBareRock ? 1.0f : 0.0f);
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
        prs_erosion_set_params(m_sim.get(), &m_params);
        const auto t0 = Clock::now();
        prs_erosion_step(m_sim.get(), m_stepsPerFrame);
        m_simMsPerStep = MsSince(t0) / std::max(1, m_stepsPerFrame);
    }

    const auto t1 = Clock::now();
    UpdateTerrainVertices();
    if (m_showWater)
    {
        UpdateWaterVertices();
        UploadVertices(m_waterVbo, m_waterVertices.data(),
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
            prs_erosion_step(m_sim.get(), 1);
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
        bool erosionEnabled = m_params.erosionEnabled != 0;
        if (ImGui::Checkbox("Enabled##e", &erosionEnabled))
            m_params.erosionEnabled = erosionEnabled ? 1 : 0;
        ImGui::SliderFloat("Kc capacity##e",   &m_params.sedimentCapacity, 0.0f, 2.0f, "%.2f");
        ImGui::SliderFloat("Ks dissolve##e",   &m_params.dissolvingRate,   0.0f, 2.0f, "%.2f");
        ImGui::SliderFloat("Kd deposit##e",    &m_params.depositionRate,   0.0f, 2.0f, "%.2f");
        ImGui::SliderFloat("Kdmax depth##e",   &m_params.maxErosionDepth,  0.0f, 2.0f, "%.2f");
        int transport = m_params.sedimentTransport == PRS_TRANSPORT_FLUX ? 0 : 1;
        static const char* kTransport[] = {"Flux (conservative)", "Semi-Lagrangian (Mei)"};
        if (ImGui::Combo("Transport##e", &transport, kTransport, IM_ARRAYSIZE(kTransport)))
            m_params.sedimentTransport = transport == 0 ? PRS_TRANSPORT_FLUX
                                                        : PRS_TRANSPORT_SEMI_LAGRANGIAN;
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

        ImGui::Checkbox("Highlight bare rock##b", &m_showBareRock);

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
