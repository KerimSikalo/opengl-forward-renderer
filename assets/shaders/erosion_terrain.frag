// Erosion (PRS) scene: terrain material driven by the simulation.
//
// The stock terrain palette colours by height only (low ground is painted as
// water). Here the colour comes from what the simulation did to each cell, so
// the result can be read directly:
//
//   vegetation / topsoil   untouched ground, drier and browner when high or steep
//   reddish subsoil        ground the water has eroded (height lowered)
//   pale silt and sand     ground where sediment was deposited (height raised)
//   stones                 soil thinning out over the bedrock
//   rock                   exposed bedrock (and naturally steep cliffs)
//   darker, glossier       ground that is (or recently was) under water
//
// Per-vertex inputs written by ErosionScene (terrain.vert passes them through):
//   v_TerrainData.x  material zone (only used by the stock debug views)
//   v_TerrainData.y  wetness 0..1 (water depth with a slow drying memory)
//   v_TerrainData.z  height change since the start [world units], + = deposit
//   v_TerrainData.w  soil depth above the bedrock [world units] (large = no rock)
//   v_RockSuitability bare-rock mask 0..1 (0 when rock shading is switched off)
//
// Debug views (u_DebugView != 0) fall back to the stock shader unchanged.

#include "erosion_common.glsl"

uniform float u_BareRockStrength = 1.0; // 0 = exposed bedrock shaded like soil
uniform float u_ErosionTint      = 1.0; // 0 = hide the eroded / deposited colouring

// ─── Palette (linear albedo) ─────────────────────────────────────────────────

const vec3 kGrassLush  = vec3(0.040, 0.090, 0.024);
const vec3 kGrassDry   = vec3(0.120, 0.112, 0.045);
const vec3 kTopsoil    = vec3(0.115, 0.080, 0.052);
const vec3 kSubsoil    = vec3(0.160, 0.105, 0.068);
const vec3 kSilt       = vec3(0.215, 0.188, 0.140);
const vec3 kSand       = vec3(0.280, 0.240, 0.168);
const vec3 kSnow       = vec3(0.700, 0.730, 0.780);

const vec3 kRockDark   = vec3(0.050, 0.048, 0.046);
const vec3 kRockMid    = vec3(0.135, 0.128, 0.118);
const vec3 kRockLight  = vec3(0.230, 0.218, 0.198);
const vec3 kRockWarm   = vec3(0.165, 0.135, 0.105); // sandstone-like strata
const vec3 kRockIron   = vec3(0.170, 0.100, 0.055); // iron staining
const vec3 kLichen     = vec3(0.120, 0.128, 0.060);
const vec3 kJointDirt  = vec3(0.040, 0.030, 0.022);

// ─── Rock ────────────────────────────────────────────────────────────────────

struct Surface
{
    vec3  albedo;
    vec3  normal;
    float roughness;
    float ao;
};

// Rock is built from blocks (Voronoi cells): each block gets its own tone and
// a slightly different tilt, so the light breaks on facets the way it does on
// real jointed rock. On top of that: weathered bumps, fine grain, dirt in the
// joints, lichen on upward faces, iron stains and layering on steep faces.
// Weight in [0, 1] for blending axis-aligned patterns along the slope:
// 1 when downhill (the horizontal part of the normal) runs along z, 0 along x,
// 0.5 on (nearly) flat ground where downhill is undefined. Changes smoothly
// with the normal, so a small change of the normal never jumps the pattern.
float DownhillAlongZ(vec3 Ng)
{
    vec2  d2 = Ng.xz * Ng.xz;
    float s  = d2.x + d2.y;                 // sin^2 of the slope angle
    float w  = smoothstep(0.2, 0.8, d2.y / max(s, 1e-8));
    return mix(0.5, w, smoothstep(0.0004, 0.01, s));
}

Surface RockSurface(vec3 P, vec3 Ng, float wet)
{
    vec3 w = ErTriplanarWeights(Ng);

    // Projection used for the blocks: the dominant axis.
    bool  top = w.y >= w.x && w.y >= w.z;
    vec2  cp  = top ? P.xz : (w.x >= w.z ? P.yz : P.xy);

    // Weathered surface: fBm with gradient on the projections that matter.
    const float kFreq = 0.30;
    vec3 fx = w.x > 0.15 ? ErFbmD(P.yz,               kFreq, 3) : vec3(0.0);
    vec3 fy = w.y > 0.15 ? ErFbmD(P.xz + vec2(31.7),  kFreq, 3) : vec3(0.0);
    vec3 fz = w.z > 0.15 ? ErFbmD(P.xy + vec2(-17.3), kFreq, 3) : vec3(0.0);
    float wsum = (w.x > 0.15 ? w.x : 0.0) + (w.y > 0.15 ? w.y : 0.0) + (w.z > 0.15 ? w.z : 0.0);
    float h = (w.x * fx.x + w.y * fy.x + w.z * fz.x) / max(wsum, 1e-3); // ~[-1, 1]

    // Blocks: strongly warped Voronoi cells, ~12 world units across. The
    // fractures between them are broken up by a mask, so they read as
    // scattered cracks rather than a paving pattern.
    const float kBlockFreq = 0.085;
    vec4  wn    = ErNoise4(cp * 0.035);
    vec2  warp  = wn.ra * 2.0 - 1.0;
    vec3  cell  = ErCells(cp * kBlockFreq + warp * 1.1 + 0.25 * vec2(h));
    float id    = cell.g;
    float fade  = ErOctaveFade(kBlockFreq * 6.0);
    float width = 0.03 + 0.6 * kBlockFreq * g_PixelFootprint;
    float crackMask = smoothstep(0.40, 0.62, ErNoise(cp * 0.06 + vec2(id * 3.0)));
    float joint = (1.0 - smoothstep(0.0, width, cell.r)) * fade * crackMask;

    // Facet tilt per block, in the plane of the dominant projection.
    float ang  = id * 6.2831853;
    vec2  tilt = vec2(cos(ang), sin(ang)) * (0.10 + 0.22 * fract(id * 7.13)) * fade;

    // Fine mineral grain (fades out quickly with distance).
    float grain = 0.0;
    float grainFade = ErOctaveFade(2.3);
    if (grainFade > 0.0)
    {
        vec4 gn = ErNoise4(cp * 2.3);
        grain = ((gn.a - 0.5) + (gn.r - 0.5) * 0.5) * grainFade;
    }

    // Steep faces: thick, slightly different layers and dark rain streaks.
    float steep   = smoothstep(0.35, 0.75, 1.0 - abs(Ng.y));
    float band    = 0.0, seam = 0.0, streaks = 0.0;
    if (steep > 0.0)
    {
        float layerY = P.y * 0.30 + 0.8 * h + 1.5 * ErNoise(P.xz * 0.02);
        band    = ErHash(vec2(floor(layerY), 7.0));
        seam    = smoothstep(0.42, 0.49, abs(fract(layerY) - 0.5)) * ErOctaveFade(0.3 * 8.0);
        // Vertical rain streaks; blended axis-aligned noises for the same
        // reason as the soil rills (no frame rotated about the world origin).
        float sx = ErNoise(vec2(P.x * 0.7, P.y * 0.04)); // face runs along x
        float sz = ErNoise(vec2(P.z * 0.7, P.y * 0.04)); // face runs along z
        streaks = smoothstep(0.55, 0.85, mix(sz, sx, DownhillAlongZ(Ng)));
    }

    // ── Colour ──
    vec3 col = mix(kRockMid, kRockLight, smoothstep(-0.2, 0.8, h) * 0.65);
    col = mix(col, kRockDark, smoothstep(-0.25, -0.85, h) * 0.55);       // weathered hollows
    col *= 0.90 + 0.20 * id;                                             // per-block tone
    col = mix(col, mix(kRockMid, kRockWarm, band), steep * 0.45);
    col *= 1.0 - steep * (0.12 * seam + 0.30 * streaks);
    float iron = smoothstep(0.62, 0.85, ErNoise(P.xz * 0.04 + P.y * 0.03));
    col = mix(col, kRockIron, iron * 0.35);
    float lichen = 0.0;
    if (Ng.y > 0.65 && wet < 1.0)
        lichen = smoothstep(0.68, 0.80, ErNoise2(cp * 0.40 + 3.1))
               * smoothstep(0.65, 0.92, Ng.y) * (1.0 - wet);
    col = mix(col, kLichen, lichen * 0.50);
    col *= 1.0 + 0.35 * grain;
    col = mix(col, kJointDirt, joint * 0.75);

    // ── Normal: weathered bumps + per-block facet tilt ──
    vec3 N = ErBumpNormal(Ng, w, fx.yz, fy.yz, fz.yz, 0.75);
    vec3 facet = top ? vec3(tilt.x, 0.0, tilt.y)
                     : (w.x >= w.z ? vec3(0.0, tilt.x, tilt.y) : vec3(tilt.x, tilt.y, 0.0));
    N = normalize(N + facet - N * dot(facet, N));

    Surface s;
    s.albedo    = col;
    s.normal    = N;
    s.roughness = clamp(0.78 + 0.12 * h, 0.6, 0.95);
    s.ao        = clamp(0.80 + 0.25 * h, 0.5, 1.0) * (1.0 - 0.45 * joint);
    return s;
}

// ─── Soil (vegetation, topsoil, erosion and deposits) ────────────────────────

Surface SoilSurface(vec3 P, vec3 Ng, float h01, float slope, float dh)
{
    vec2  xz     = P.xz;
    float patchN = ErFbm(xz, 0.012, 2);  // large meadow patches
    float tuft   = ErFbm(xz + 50.0, 0.09, 2); // mid-size tufts and bare spots
    vec3  fine   = ErFbmD(xz, 0.70, 3);  // grass clumps / soil grain
    float grain  = (0.82 + 0.36 * (0.5 + 0.5 * fine.x)) * (0.85 + 0.30 * (0.5 + 0.5 * tuft));

    // Vegetation: lush in sheltered low ground, dry and sparse up high.
    float dryness = clamp(smoothstep(0.12, 0.60, h01)
                        + smoothstep(0.08, 0.30, slope) * 0.45
                        + patchN * 0.35 + tuft * 0.15, 0.0, 1.0);
    vec3 col = mix(kGrassLush, kGrassDry, dryness) * grain;

    // Bare topsoil on moderate slopes where grass does not hold.
    float wDirt = smoothstep(0.20, 0.42, slope + 0.10 * patchN);
    col = mix(col, kTopsoil * (0.85 + 0.30 * fine.x), wDirt);

    // Snow on high, not too steep ground.
    float wSnow = smoothstep(0.80, 0.90, h01 + 0.05 * patchN) * (1.0 - smoothstep(0.25, 0.45, slope));
    col = mix(col, kSnow * (0.93 + 0.07 * fine.x), wSnow);

    float roughness = mix(0.92, 0.55, wSnow);

    // Simulation history: eroded ground shows subsoil, deposits show silt/sand.
    float tint    = clamp(u_ErosionTint, 0.0, 1.0);
    float eroded  = smoothstep(0.04, 0.60, -dh) * tint;
    float deposit = smoothstep(0.02, 0.40,  dh) * tint;

    // Rills: eroded ground is streaked along the downhill direction.
    // Two axis-aligned stretched noises blended by the downhill direction,
    // NOT one noise in a frame rotated with the normal: rotating about the
    // world origin made tiny normal changes (at every triangle edge and every
    // simulation step) shift the pattern by whole streaks, which showed up as
    // zig-zag contour lines crawling over the eroded ground.
    float rillZ = ErNoise(vec2(xz.x * 0.45, xz.y * 0.08)); // streaks running along z
    float rillX = ErNoise(vec2(xz.y * 0.45, xz.x * 0.08)); // streaks running along x
    float rill  = mix(rillX, rillZ, DownhillAlongZ(Ng)) * 2.0 - 1.0;
    vec3  subsoil  = kSubsoil * (0.88 + 0.14 * rill + 0.15 * fine.x);
    col = mix(col, subsoil, eroded);

    // Fresh deposits: fine silt, coarser sand where the deposit is thick.
    float coarse = smoothstep(0.3, 1.5, dh) * (0.6 + 0.4 * ErNoise2(xz * 0.35));
    vec3  alluv  = mix(kSilt, kSand, coarse) * (0.90 + 0.18 * fine.x);
    col = mix(col, alluv, deposit);
    roughness = mix(roughness, 0.85, deposit);

    Surface s;
    s.albedo    = col;
    // Subtle grain in the lighting (top-down projection only).
    s.normal    = ErBumpNormal(Ng, vec3(0.0, 1.0, 0.0), vec2(0.0), fine.yz, vec2(0.0), mix(0.10, 0.05, deposit));
    s.roughness = roughness;
    s.ao        = 0.90 + 0.10 * fine.x;
    return s;
}

// ─── Main ────────────────────────────────────────────────────────────────────

void main()
{
    if (u_DebugView != DEBUG_OFF)
    {
        TerrainMain();
        return;
    }

    vec3  P     = v_WorldPos;
    vec3  Ng    = normalize(v_Normal);
    vec3  V     = normalize(cameraPos - P);
    float slope = clamp(1.0 - Ng.y, 0.0, 1.0);
    float h01   = clamp(P.y / max(u_HeightScale, 0.0001), 0.0, 1.0);

    g_PixelFootprint = max(length(fwidth(P)), 1e-4);

    float wet  = clamp(v_TerrainData.y, 0.0, 1.0);
    float dh   = v_TerrainData.z;
    float soil = v_TerrainData.w;
    float bare = clamp(v_RockSuitability, 0.0, 1.0) * clamp(u_BareRockStrength, 0.0, 1.0);

    // How much rock shows: exposed bedrock, stones where the soil over the
    // bedrock is thin, and natural cliffs on steep slopes.
    float cliff  = smoothstep(0.45, 0.68, slope + 0.16 * (ErNoise(P.xz * 0.03) - 0.5));
    float stones = 0.0;
    if (bare < 0.999 && u_BareRockStrength > 0.0)
    {
        float thin = 1.0 - smoothstep(0.04, 0.70, soil);
        if (thin > 0.0)
            stones = smoothstep(0.0, 0.18, thin * 1.25 - 0.55 + 0.6 * ErFbm(P.xz, 0.32, 2)) * thin;
    }
    float wRock = max(max(bare, stones), cliff);

    Surface s;
    if (wRock < 0.999)
        s = SoilSurface(P, Ng, h01, slope, dh);
    else
        s = Surface(vec3(0.0), Ng, 0.9, 1.0);

    if (wRock > 0.003)
    {
        Surface r = RockSurface(P, Ng, wet);
        // Rock pokes through the soil from its high points first, and the
        // noise breaks up the grid steps of the per-vertex rock mask.
        float t    = wRock + 0.45 * (ErNoise(P.xz * 0.45) - 0.5) + 0.30 * (r.ao - 0.8);
        float edge = smoothstep(0.32, 0.68, t);
        s.albedo    = mix(s.albedo, r.albedo, edge);
        s.normal    = normalize(mix(s.normal, r.normal, edge));
        s.roughness = mix(s.roughness, r.roughness, edge);
        s.ao        = mix(s.ao, r.ao, edge);
    }

    // Wet ground: darker (water fills the pores) and glossier. Rock darkens
    // less than soil.
    float porosity = mix(1.0, 0.55, wRock);
    s.albedo    *= mix(1.0, 0.48, wet * porosity);
    s.roughness  = mix(s.roughness, 0.22, wet * 0.85);

    vec3 color = ErosionLighting(P, s.normal, V, s.albedo, s.roughness, 0.0, s.ao);
    FragColor  = vec4(ErosionFog(color, P), 1.0);
}
