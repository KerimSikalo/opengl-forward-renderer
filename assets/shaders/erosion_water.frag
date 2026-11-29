// Erosion (PRS) scene: water surface.
//
// Drawn opaque (the render queue orders items by shader, so a transparent
// surface could be drawn before the terrain). Depth and transparency are
// suggested by colour instead: shallow water is light and greenish, deep water
// dark, and water carrying sediment turns muddy brown.
//
// Per-vertex inputs written by ErosionScene (terrain.vert passes them through):
//   v_TerrainData.x  water depth d
//   v_TerrainData.y  suspended sediment s
//   v_TerrainData.zw flow velocity (u, v) along world x and z

#include "erosion_common.glsl"

uniform float u_Time           = 0.0;
uniform float u_MinWaterDepth  = 0.2;  // thinner water is not drawn
uniform float u_DeepWaterDepth = 3.0;  // depth at which the colour is (almost) fully deep
uniform float u_Turbidity      = 3.0;  // how quickly sediment makes the water muddy

const vec3 kWaterShallow = vec3(0.070, 0.190, 0.170);
const vec3 kWaterDeep    = vec3(0.008, 0.040, 0.070);
const vec3 kWaterMud     = vec3(0.210, 0.150, 0.085);
const vec3 kFoam         = vec3(0.780, 0.800, 0.800);
const vec3 kSkyZenith    = vec3(0.250, 0.420, 0.750);

// Ripple height gradient advected along the flow. Two copies of the pattern
// restart half a period apart and are cross-faded, so the ripples can follow
// the flow forever without stretching (standard flow-map technique).
vec2 FlowRipples(vec2 xz, vec2 flow, float time)
{
    const float period = 2.0;
    float ph0 = fract(time / period);
    float ph1 = fract(time / period + 0.5);
    float w   = abs(ph0 - 0.5) * 2.0; // 1 when copy 0 restarts, 0 at its middle

    vec2 g0 = ErFbmD(xz - flow * ph0 * period + vec2(0.0, 0.0), 0.45, 3).yz;
    vec2 g1 = ErFbmD(xz - flow * ph1 * period + vec2(13.7, 7.1), 0.45, 3).yz;
    return mix(g0, g1, w);
}

// Foam noise advected along the flow with the same two-phase restart as the
// ripples. It used to be sampled at xz - flow * time: that offset grows
// without bound, so after a few minutes a tiny velocity difference between
// neighbouring pixels shifted the noise by whole periods and the foam broke
// up into thin white contour lines that followed the velocity field.
float FlowFoamNoise(vec2 xz, vec2 flow, float time)
{
    const float period = 2.0;
    float ph0 = fract(time / period);
    float ph1 = fract(time / period + 0.5);
    float w   = abs(ph0 - 0.5) * 2.0;

    float n0 = ErFbm(xz - flow * (ph0 * period * 0.6), 1.0, 2);
    float n1 = ErFbm(xz - flow * (ph1 * period * 0.6) + vec2(5.3, 9.1), 1.0, 2);
    return mix(n0, n1, w);
}

void main()
{
    float depth = v_TerrainData.x;
    if (depth < u_MinWaterDepth)
        discard;

    vec3  P  = v_WorldPos;
    vec3  Ng = normalize(v_Normal);
    vec3  V  = normalize(cameraPos - P);
    g_PixelFootprint = max(length(fwidth(P)), 1e-4);

    float sediment = max(v_TerrainData.y, 0.0);
    // Cells with only a thin film have unphysically high velocities in the
    // pipe model (they drain in one step), so the flow effects fade out there.
    float trust    = smoothstep(u_MinWaterDepth, u_MinWaterDepth * 4.0, depth);
    vec2  vel      = v_TerrainData.zw * trust;
    float speed    = length(vel);

    // ── Surface normal: flow ripples + slow wind ripples on still water ──────
    vec2 flow = vel * (min(speed, 4.0) / max(speed, 1e-4));
    vec2 gFlow = FlowRipples(P.xz, flow, u_Time);
    vec2 gWind = ErFbmD(P.xz * vec2(1.0, 1.3) + vec2(u_Time * 0.35, u_Time * 0.22), 0.30, 2).yz;
    float rough = smoothstep(2.0, 10.0, speed);
    vec2  g     = gFlow * mix(0.025, 0.08, rough) + gWind * 0.02;
    vec3  N     = normalize(Ng - vec3(g.x, 0.0, g.y));

    // ── Body colour: depth absorption and suspended sediment ─────────────────
    float deep  = 1.0 - exp(-2.5 * depth / max(u_DeepWaterDepth, 0.01));
    vec3  body  = mix(kWaterShallow, kWaterDeep, deep);
    float conc  = sediment / max(depth, 0.05);
    float mud   = 1.0 - exp(-conc * max(u_Turbidity, 0.0));
    body        = mix(body, kWaterMud * mix(1.0, 0.65, deep), mud);

    // ── Foam: fast or turbulent water, and the thin edge along the shore ─────
    float foamN    = FlowFoamNoise(P.xz * 0.9, flow, u_Time) * 0.5 + 0.5;
    float fastFoam = smoothstep(8.0, 20.0, speed) * smoothstep(0.50, 0.80, foamN);
    float edgeFoam = (1.0 - smoothstep(u_MinWaterDepth, u_MinWaterDepth * 1.6, depth))
                   * smoothstep(0.55, 0.85, foamN) * 0.30;
    float foam     = clamp(fastFoam + edgeFoam, 0.0, 1.0);

    vec3  albedo    = mix(body, kFoam, foam);
    float roughness = mix(0.12, 0.75, foam);
    vec3  lit       = ErosionLighting(P, N, V, albedo, roughness, 0.0, 1.0);

    // ── Sky reflection (Fresnel); the scene has no environment map ───────────
    float NdotV   = max(dot(N, V), 0.0);
    float fresnel = 0.02 + 0.98 * pow(1.0 - NdotV, 5.0);
    vec3  R       = reflect(-V, N);
    vec3  sky     = mix(u_FogColor, kSkyZenith, smoothstep(0.0, 0.7, R.y)) * 1.1;
    vec3  color   = mix(lit, sky, fresnel * (1.0 - foam));

    FragColor = vec4(ErosionFog(color, P), 1.0);
}
