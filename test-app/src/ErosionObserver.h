#pragma once

#include "terrain/TerrainData.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <vector>

/// Helpers for the Erosion scene's observer: a small figure that stands on the
/// terrain and whose eyes the camera can take (a Street-View-style look around).
namespace erosion_observer {

/// Height of the figure at scale 1, from the soles to the top of the cap [world units].
constexpr float kFigureHeight = 1.78f;

/// Builds the figure in the TerrainVertex layout (drawn with terrain.vert and
/// erosion_observer.frag): feet at the origin, facing +Z, flat-shaded boxes
/// and a round head. The linear albedo is stored in materialZone,
/// mountainMask, grassSuitability and the roughness in treeSuitability.
void BuildFigure(std::vector<TerrainVertex>& vertices, std::vector<uint32_t>& indices);

/// Builds the map marker shown above the figure: a flat-shaded yellow
/// diamond (octahedron), 1 unit tall, centred at the origin.
void BuildMarker(std::vector<TerrainVertex>& vertices, std::vector<uint32_t>& indices);

/// Paints every vertex one colour (the preview that shows where a click would
/// put the figure).
void Recolor(std::vector<TerrainVertex>& vertices, glm::vec3 albedo, float roughness);

/// A row-major W x H grid of values over the world rectangle
/// [-width/2, width/2] x [-depth/2, depth/2] (x along the rows, z down the
/// columns), as the simulation stores terrain height and water depth.
struct Grid
{
    const float* values = nullptr;
    int          w      = 0;
    int          h      = 0;
    float        width  = 0.0f;
    float        depth  = 0.0f;

    /// Bilinear sample at a world position (clamped to the grid).
    [[nodiscard]] float Sample(float x, float z) const;
};

/// First point where the ray origin + t * dir (t > 0) reaches the height
/// grid, within maxDistance. Marches half a cell at a time and refines the
/// crossing by bisection.
bool RayHitTerrain(const Grid& terrain, glm::vec3 origin, glm::vec3 dir, float maxDistance, glm::vec3& hit);

/// World-space ray through a point given in normalised device coordinates
/// (x, y in [-1, 1], y up) for the inverse of a view-projection matrix.
void ScreenRay(const glm::mat4& inverseViewProj, glm::vec2 ndc, glm::vec3& origin, glm::vec3& dir);

} // namespace erosion_observer
