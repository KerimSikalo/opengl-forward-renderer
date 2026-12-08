#include "ErosionObserver.h"

#include <algorithm>
#include <cmath>

namespace erosion_observer {
namespace {

struct Paint
{
    glm::vec3 albedo; // linear
    float     roughness;
};

// Bright jacket and cap so the figure stands out against the ground.
constexpr Paint kJacket   {{0.50f, 0.045f, 0.030f}, 0.70f};
constexpr Paint kJeans    {{0.045f, 0.075f, 0.190f}, 0.85f};
constexpr Paint kShoes    {{0.040f, 0.028f, 0.020f}, 0.60f};
constexpr Paint kSkin     {{0.560f, 0.340f, 0.240f}, 0.55f};
constexpr Paint kCap      {{0.850f, 0.480f, 0.030f}, 0.60f};
constexpr Paint kBackpack {{0.070f, 0.130f, 0.045f}, 0.80f};
constexpr Paint kEyes     {{0.020f, 0.020f, 0.020f}, 0.30f};

TerrainVertex MakeVertex(glm::vec3 p, glm::vec3 n, const Paint& paint)
{
    TerrainVertex v;
    v.position         = p;
    v.normal           = n;
    v.uv               = {0.0f, 0.0f};
    v.tangent          = {1.0f, 0.0f, 0.0f, 1.0f};
    v.materialZone     = paint.albedo.r;
    v.mountainMask     = paint.albedo.g;
    v.grassSuitability = paint.albedo.b;
    v.treeSuitability  = paint.roughness;
    v.rockSuitability  = 0.0f;
    return v;
}

// Axis-aligned box: four vertices per face so every face is flat-shaded,
// counter-clockwise seen from outside.
void AddBox(std::vector<TerrainVertex>& vs, std::vector<uint32_t>& is,
            glm::vec3 lo, glm::vec3 hi, const Paint& paint)
{
    const glm::vec3 c  = 0.5f * (lo + hi);
    const glm::vec3 he = 0.5f * (hi - lo);
    const glm::vec3 normals[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    for (const glm::vec3& n : normals)
    {
        // u perpendicular to n, v = n x u, so u x v = n (counter-clockwise).
        const glm::vec3 u = std::abs(n.y) > 0.5f ? glm::vec3(1, 0, 0) : glm::vec3(0, 1, 0);
        const glm::vec3 v = glm::cross(n, u);
        const glm::vec3 a = glm::abs(n), au = glm::abs(u), av = glm::abs(v);
        const glm::vec3 fc = c + n * glm::dot(a, he);
        const glm::vec3 du = u * glm::dot(au, he);
        const glm::vec3 dv = v * glm::dot(av, he);

        const auto base = static_cast<uint32_t>(vs.size());
        vs.push_back(MakeVertex(fc - du - dv, n, paint));
        vs.push_back(MakeVertex(fc + du - dv, n, paint));
        vs.push_back(MakeVertex(fc + du + dv, n, paint));
        vs.push_back(MakeVertex(fc - du + dv, n, paint));
        is.insert(is.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
    }
}

// UV sphere with smooth normals.
void AddSphere(std::vector<TerrainVertex>& vs, std::vector<uint32_t>& is,
               glm::vec3 centre, float radius, int stacks, int slices, const Paint& paint)
{
    constexpr float kPi = 3.14159265f;
    const auto base = static_cast<uint32_t>(vs.size());
    for (int i = 0; i <= stacks; ++i)
    {
        const float theta = kPi * static_cast<float>(i) / static_cast<float>(stacks);
        for (int j = 0; j <= slices; ++j)
        {
            const float     phi = 2.0f * kPi * static_cast<float>(j) / static_cast<float>(slices);
            const glm::vec3 n(std::sin(theta) * std::cos(phi), std::cos(theta), std::sin(theta) * std::sin(phi));
            vs.push_back(MakeVertex(centre + radius * n, n, paint));
        }
    }
    const auto row = static_cast<uint32_t>(slices + 1);
    for (int i = 0; i < stacks; ++i)
        for (int j = 0; j < slices; ++j)
        {
            const uint32_t a = base + static_cast<uint32_t>(i) * row + static_cast<uint32_t>(j);
            const uint32_t b = a + row; // one stack lower
            const uint32_t c = b + 1;
            const uint32_t d = a + 1;
            is.insert(is.end(), {a, c, b, a, d, c});
        }
}

} // namespace

void BuildFigure(std::vector<TerrainVertex>& vs, std::vector<uint32_t>& is)
{
    vs.clear();
    is.clear();
    for (const float side : {-1.0f, 1.0f})
    {
        // Shoes stick out forward (+Z), so the facing direction reads from afar.
        auto mirror = [side](float a, float b) { return side < 0 ? glm::vec2(-b, -a) : glm::vec2(a, b); };
        const glm::vec2 shoe = mirror(0.03f, 0.17f);
        const glm::vec2 leg  = mirror(0.04f, 0.16f);
        const glm::vec2 arm  = mirror(0.21f, 0.31f);
        const glm::vec2 hand = mirror(0.22f, 0.30f);
        const glm::vec2 eye  = mirror(0.03f, 0.07f);
        AddBox(vs, is, {shoe.x, 0.00f, -0.08f}, {shoe.y, 0.08f, 0.15f}, kShoes);
        AddBox(vs, is, {leg.x,  0.08f, -0.07f}, {leg.y,  0.86f, 0.07f}, kJeans);
        AddBox(vs, is, {arm.x,  0.80f, -0.06f}, {arm.y,  1.40f, 0.06f}, kJacket);
        AddBox(vs, is, {hand.x, 0.70f, -0.04f}, {hand.y, 0.80f, 0.04f}, kSkin);
        AddBox(vs, is, {eye.x,  1.61f,  0.100f}, {eye.y, 1.64f, 0.128f}, kEyes);
    }
    AddBox(vs, is, {-0.21f, 0.82f, -0.12f}, {0.21f, 1.42f, 0.12f}, kJacket);     // torso
    AddBox(vs, is, {-0.16f, 0.95f, -0.25f}, {0.16f, 1.38f, -0.12f}, kBackpack); // backpack
    AddBox(vs, is, {-0.05f, 1.42f, -0.05f}, {0.05f, 1.49f, 0.05f}, kSkin);      // neck
    AddSphere(vs, is, {0.0f, 1.60f, 0.0f}, 0.13f, 8, 16, kSkin);                // head
    AddBox(vs, is, {-0.135f, 1.66f, -0.135f}, {0.135f, 1.78f, 0.135f}, kCap);   // cap
    AddBox(vs, is, {-0.12f, 1.66f, 0.135f}, {0.12f, 1.685f, 0.29f}, kCap);      // cap peak (front)
}

void BuildMarker(std::vector<TerrainVertex>& vs, std::vector<uint32_t>& is)
{
    vs.clear();
    is.clear();
    constexpr Paint kMarker{{0.95f, 0.62f, 0.04f}, 0.45f};
    const glm::vec3 top(0.0f, 0.5f, 0.0f), bottom(0.0f, -0.5f, 0.0f);
    const glm::vec3 ring[4] = {{0.3f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.3f}, {-0.3f, 0.0f, 0.0f}, {0.0f, 0.0f, -0.3f}};
    auto tri = [&](glm::vec3 a, glm::vec3 b, glm::vec3 c) {
        const glm::vec3 n    = glm::normalize(glm::cross(b - a, c - a));
        const auto      base = static_cast<uint32_t>(vs.size());
        vs.push_back(MakeVertex(a, n, kMarker));
        vs.push_back(MakeVertex(b, n, kMarker));
        vs.push_back(MakeVertex(c, n, kMarker));
        is.insert(is.end(), {base, base + 1, base + 2});
    };
    for (int i = 0; i < 4; ++i)
    {
        const glm::vec3 a = ring[i], b = ring[(i + 1) % 4];
        tri(top, b, a);    // counter-clockwise seen from outside
        tri(bottom, a, b);
    }
}

void Recolor(std::vector<TerrainVertex>& vs, glm::vec3 albedo, float roughness)
{
    for (TerrainVertex& v : vs)
    {
        v.materialZone     = albedo.r;
        v.mountainMask     = albedo.g;
        v.grassSuitability = albedo.b;
        v.treeSuitability  = roughness;
    }
}

float Grid::Sample(float x, float z) const
{
    const float gx = std::clamp((x / width + 0.5f) * static_cast<float>(w - 1), 0.0f, static_cast<float>(w - 1));
    const float gz = std::clamp((z / depth + 0.5f) * static_cast<float>(h - 1), 0.0f, static_cast<float>(h - 1));
    const int   x0 = std::min(static_cast<int>(gx), w - 2);
    const int   z0 = std::min(static_cast<int>(gz), h - 2);
    const float fx = gx - static_cast<float>(x0);
    const float fz = gz - static_cast<float>(z0);
    const float* r0 = values + static_cast<std::size_t>(z0) * w + x0;
    const float* r1 = r0 + w;
    return (1.0f - fz) * ((1.0f - fx) * r0[0] + fx * r0[1]) + fz * ((1.0f - fx) * r1[0] + fx * r1[1]);
}

bool RayHitTerrain(const Grid& terrain, glm::vec3 origin, glm::vec3 dir, float maxDistance, glm::vec3& hit)
{
    if (!terrain.values || terrain.w < 2 || terrain.h < 2)
        return false;
    dir = glm::normalize(dir);

    // Clip the ray to the grid's rectangle in x and z.
    float t0 = 0.0f, t1 = maxDistance;
    const float lo[2] = {-0.5f * terrain.width, -0.5f * terrain.depth};
    const float hi[2] = { 0.5f * terrain.width,  0.5f * terrain.depth};
    const float o[2]  = {origin.x, origin.z};
    const float d[2]  = {dir.x, dir.z};
    for (int a = 0; a < 2; ++a)
    {
        if (std::abs(d[a]) < 1e-8f)
        {
            if (o[a] < lo[a] || o[a] > hi[a])
                return false;
            continue;
        }
        float ta = (lo[a] - o[a]) / d[a];
        float tb = (hi[a] - o[a]) / d[a];
        if (ta > tb)
            std::swap(ta, tb);
        t0 = std::max(t0, ta);
        t1 = std::min(t1, tb);
    }
    if (t0 > t1)
        return false;

    auto above = [&](float t) {
        const glm::vec3 p = origin + t * dir;
        return p.y - terrain.Sample(p.x, p.z);
    };
    const float cell = std::min(terrain.width / static_cast<float>(terrain.w - 1),
                                terrain.depth / static_cast<float>(terrain.h - 1));
    const float step = 0.5f * cell;

    float tPrev = t0;
    if (above(tPrev) <= 0.0f)
        return false; // starts under the ground
    for (float t = t0 + step; t <= t1 + step; t += step)
    {
        const float tc = std::min(t, t1);
        if (above(tc) <= 0.0f)
        {
            float a = tPrev, b = tc;
            for (int i = 0; i < 16; ++i)
            {
                const float m = 0.5f * (a + b);
                (above(m) > 0.0f ? a : b) = m;
            }
            hit = origin + b * dir;
            return true;
        }
        tPrev = tc;
    }
    return false;
}

void ScreenRay(const glm::mat4& inverseViewProj, glm::vec2 ndc, glm::vec3& origin, glm::vec3& dir)
{
    glm::vec4 nearP = inverseViewProj * glm::vec4(ndc, -1.0f, 1.0f);
    glm::vec4 farP  = inverseViewProj * glm::vec4(ndc,  1.0f, 1.0f);
    nearP /= nearP.w;
    farP  /= farP.w;
    origin = glm::vec3(nearP);
    dir    = glm::normalize(glm::vec3(farP - nearP));
}

} // namespace erosion_observer
