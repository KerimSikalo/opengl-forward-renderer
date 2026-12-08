// Erosion (PRS) scene: the observer figure that stands on the terrain.
//
// Drawn with the stock terrain.vert; ErosionScene packs the colour into the
// terrain data fields (erosion_observer::BuildFigure):
//   v_TerrainData.xyz  linear albedo
//   v_TerrainData.w    roughness
// Lit like the terrain (sun, cascaded shadows, ambient, fog) so it sits in
// the scene.

#include "erosion_common.glsl"

void main()
{
    vec3 P = v_WorldPos;
    vec3 N = normalize(v_Normal);
    vec3 V = normalize(cameraPos - P);

    vec3 color = ErosionLighting(P, N, V, v_TerrainData.xyz, clamp(v_TerrainData.w, 0.05, 1.0), 0.0, 1.0);
    FragColor  = vec4(ErosionFog(color, P), 1.0);
}
