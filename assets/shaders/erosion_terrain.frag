// Erosion (PRS) scene: the stock terrain shader plus a bare-rock tint.
//
// terrain.frag is included unchanged with its main() renamed, so this file
// automatically follows any change made to the terrain shading. The scene
// stores the simulation's bare-rock mask (0 = soil, 1 = exposed bedrock) in the
// per-vertex rockSuitability attribute, which terrain.frag only reads in its
// rock-mask debug view.

#define main TerrainMain
#include "terrain.frag"
#undef main

uniform float u_BareRockStrength = 1.0; // 0 disables the tint

void main()
{
    TerrainMain();

    if (u_DebugView != DEBUG_OFF)
        return;
    float bare = clamp(v_RockSuitability, 0.0, 1.0) * clamp(u_BareRockStrength, 0.0, 1.0);
    if (bare <= 0.0)
        return;

    // Keep the lighting and shadows of the stock result (its luminance), but
    // replace the hue with a warm grey and add a little grain.
    float lum   = dot(FragColor.rgb, vec3(0.2126, 0.7152, 0.0722));
    float grain = 0.82 + 0.36 * valueNoise(v_WorldPos.xz * 0.45);
    vec3  rock  = lum * vec3(1.13, 0.98, 0.86) * grain;

    // The stock colour already contains fog; leave the fogged part untouched.
    float fogDist   = length(v_WorldPos - cameraPos);
    float fogFactor = clamp(1.0 - exp(-fogDist * u_FogDensity), 0.0, 1.0);

    FragColor.rgb = mix(FragColor.rgb, rock, bare * (1.0 - fogFactor));
}
