// Shared code for the Erosion (PRS) scene shaders (erosion_terrain.frag and
// erosion_water.frag, both used with the stock terrain.vert).
//
// terrain.frag is included unchanged with its main() renamed, so the scene
// reuses its cascaded shadows, PBR helpers and uniforms instead of copying
// them, and keeps following any change made to the stock terrain shading.
//
// The soil, rock and water detail is procedural, built from two small tiling
// lookup textures that ErosionScene generates at start-up (no image files):
//   u_NoiseTex  smooth value noise: r = value, gb = its gradient, a = second
//               independent value noise; 64 noise cells per tile
//   u_CellTex   Voronoi cells: r = distance to the cell border, g = random
//               value per cell, b = distance to the cell centre; 32 cells per tile
// Reading noise from a texture instead of hashing per pixel keeps the shader
// cheap on integrated GPUs, and the mipmaps filter detail that is smaller
// than a pixel (no shimmering in the distance).

#define main TerrainMain
#include "terrain.frag"
#undef main

uniform sampler2D u_NoiseTex;
uniform sampler2D u_CellTex;

const float kNoiseCells = 64.0;
const float kCellCells  = 32.0;

// ─── Noise ───────────────────────────────────────────────────────────────────

float ErHash(vec2 p)
{
    return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453);
}

// Value noise in [0, 1] with its gradient: returns (value, d/dx, d/dy).
vec3 ErNoiseD(vec2 x)
{
    return texture(u_NoiseTex, x * (1.0 / kNoiseCells)).rgb;
}

float ErNoise(vec2 x)  { return texture(u_NoiseTex, x * (1.0 / kNoiseCells)).r; }
float ErNoise2(vec2 x) { return texture(u_NoiseTex, x * (1.0 / kNoiseCells)).a; }
vec4  ErNoise4(vec2 x) { return texture(u_NoiseTex, x * (1.0 / kNoiseCells)); } // both noises at once (r, a)

// World-space size of one pixel. Octaves much finer than a pixel are skipped
// (the mipmaps would average them out anyway).
float g_PixelFootprint = 1.0;

float ErOctaveFade(float freq)
{
    return 1.0 - smoothstep(0.35, 0.80, freq * g_PixelFootprint);
}

// fBm with gradient: returns (value in ~[-1, 1], gradient). Each octave is
// rotated and scaled by a non-integer factor so the texture tiles of the
// octaves never line up.
vec3 ErFbmD(vec2 p, float freq, int octaves)
{
    const mat2 rot = mat2(0.80, -0.60, 0.60, 0.80);
    vec3  sum = vec3(0.0);
    float amp = 0.5;
    mat2  m   = mat2(1.0);
    for (int i = 0; i < octaves; ++i)
    {
        float fade = ErOctaveFade(freq);
        if (fade <= 0.0) break;
        vec3 n = ErNoiseD(m * p * freq + vec2(float(i) * 17.31));
        // Gradient back to world space: d/dp = freq * m^T * dn.
        sum += amp * fade * vec3(n.x * 2.0 - 1.0, 2.0 * freq * (transpose(m) * n.yz));
        freq *= 2.03;
        amp  *= 0.5;
        m     = rot * m;
    }
    return sum;
}

float ErFbm(vec2 p, float freq, int octaves) { return ErFbmD(p, freq, octaves).x; }

// Voronoi cells at p (in cell units): r = distance to the border, g = random
// value of the cell, b = distance to the centre.
vec3 ErCells(vec2 p)
{
    return texture(u_CellTex, p * (1.0 / kCellCells)).rgb;
}

// ─── Triplanar helpers ───────────────────────────────────────────────────────

vec3 ErTriplanarWeights(vec3 N)
{
    vec3 w = pow(abs(N), vec3(4.0));
    return w / max(w.x + w.y + w.z, 1e-4);
}

// Bumps the normal with a height field projected along the three axes. Each
// projection's 2D gradient is mapped back to the two world axes it spans.
vec3 ErBumpNormal(vec3 N, vec3 w, vec2 gX, vec2 gY, vec2 gZ, float strength)
{
    vec3 g = w.x * vec3(0.0, gX.x, gX.y)   // X projection uses (y, z)
           + w.y * vec3(gY.x, 0.0, gY.y)   // Y projection uses (x, z)
           + w.z * vec3(gZ.x, gZ.y, 0.0);  // Z projection uses (x, y)
    g -= N * dot(g, N);                    // keep only the tangential part
    return normalize(N - strength * g);
}

// ─── Lighting (same model as terrain.frag's main) ────────────────────────────

vec3 ErosionLighting(vec3 P, vec3 N, vec3 V, vec3 albedo, float roughness, float metallic, float ao)
{
    // A detail normal can tilt away from the camera at grazing angles. Bend it
    // back so it stays visible; otherwise NdotV = 0 makes the Fresnel term 1
    // and the pixel loses all diffuse light (pure black specks).
    float nv = dot(N, V);
    if (nv < 0.08)
        N = normalize(N + V * (0.08 - nv));

    vec3 F0 = mix(vec3(0.04), albedo, metallic);

    float NdotV = max(dot(N, V), 0.0);
    vec3 kS_ibl = FresnelSchlickRoughness(NdotV, F0, roughness);
    vec3 kD_ibl = (vec3(1.0) - kS_ibl) * (1.0 - metallic);

    vec3 iblDiffuse  = vec3(0.0);
    vec3 iblSpecular = vec3(0.0);
    if (u_HasIBL && u_HasIrradianceMap)
        iblDiffuse = kD_ibl * texture(u_IrradianceMap, N).rgb * albedo * ao * max(u_IBLIntensity, 0.0);
    if (u_HasIBL && u_HasPrefilteredMap && u_HasBRDFLUT)
    {
        vec3 R       = reflect(-V, N);
        vec3 prefilt = textureLod(u_PrefilteredMap, R, roughness * max(u_PrefilteredMaxMip, 0.0)).rgb;
        vec2 brdf    = texture(u_BRDFLUT, vec2(NdotV, roughness)).rg;
        iblSpecular  = prefilt * (kS_ibl * brdf.x + brdf.y) * ao * max(u_IBLIntensity, 0.0);
    }

    // Roughness-aware Fresnel: rough ground does not turn mirror-like at grazing angles.
    vec3 kS_dir = FresnelSchlickRoughness(NdotV, F0, roughness);
    vec3 kD_dir = (vec3(1.0) - kS_dir) * (1.0 - metallic);

    // Hemisphere ambient: the sky lights upward faces more than overhangs.
    float sky = 0.65 + 0.35 * N.y;
    vec3 sceneAmbient = kD_dir * albedo * u_AmbientColor * u_AmbientIntensity * ao * sky;
    vec3 ambient = (u_HasIBL && (u_HasIrradianceMap || (u_HasPrefilteredMap && u_HasBRDFLUT)))
                 ? (iblDiffuse + iblSpecular)
                 : sceneAmbient;
    ambient = max(ambient, kD_dir * albedo * vec3(max(u_AmbientFloorStrength, 0.0)) * ao);

    vec3 Lo = vec3(0.0);
    if (u_HasDirectional != 0 && u_Directional.enabled != 0u)
    {
        vec3 L = normalize(-u_Directional.direction);
        Lo += CalculatePBRLight(N, V, L, u_Directional.color * u_Directional.intensity,
                                albedo, F0, roughness, metallic);
        if (u_ReceiveShadow != 0)
        {
            // Shadows use the smooth geometric normal for the bias, so the
            // detail normal does not make the shadow edge noisy.
            float shadow = CalculateShadow(P, normalize(v_Normal), L, v_ViewDepth);
            Lo *= (1.0 - min(shadow, clamp(u_MaxShadowOcclusion, 0.0, 1.0)));
        }
    }

    int ptCount = clamp(u_NumPointLights, 0, 16);
    for (int i = 0; i < ptCount; ++i)
    {
        GpuPointLight light = u_PointLights[i];
        if (light.enabled == 0u) continue;
        vec3  toL = light.position - P;
        float d   = length(toL);
        if (d <= 0.0001) continue;
        float atten = DistanceAttenuation(light.radius, light.attnConstant, light.attnLinear, light.attnQuadratic, d);
        if (atten <= 0.0) continue;
        Lo += CalculatePBRLight(N, V, toL / d, light.color * light.intensity * atten, albedo, F0, roughness, metallic);
    }

    int spotCount = clamp(u_NumSpotLights, 0, 8);
    for (int i = 0; i < spotCount; ++i)
    {
        GpuSpotLight light = u_SpotLights[i];
        if (light.enabled == 0u) continue;
        vec3  toL = light.position - P;
        float d   = length(toL);
        if (d <= 0.0001) continue;
        float atten = DistanceAttenuation(light.radius, light.attnConstant, light.attnLinear, light.attnQuadratic, d);
        if (atten <= 0.0) continue;
        float cosTheta = dot(normalize(light.direction), normalize(P - light.position));
        if (cosTheta <= light.outerCos) continue;
        float cone = smoothstep(light.outerCos, light.innerCos, cosTheta);
        Lo += CalculatePBRLight(N, V, toL / d, light.color * light.intensity * atten * cone,
                                albedo, F0, roughness, metallic);
    }

    return ambient + Lo;
}

vec3 ErosionFog(vec3 color, vec3 P)
{
    float fogFactor = clamp(1.0 - exp(-length(P - cameraPos) * u_FogDensity), 0.0, 1.0);
    return mix(color, u_FogColor, fogFactor);
}
