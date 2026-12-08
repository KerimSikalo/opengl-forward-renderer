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

// ─── Photo textures ──────────────────────────────────────────────────────────
//
// Six CC0 ground scans (ErosionTextures.cpp, tools/erosion_textures), one
// layer each in three texture arrays:
//   u_TexAlbedo    rgb = colour
//   u_TexNormal    rg  = tangent-space normal x, y (OpenGL convention)
//   u_TexMaterial  r   = height (for the height blend), g = roughness
// The same simulation-driven weights as the procedural path decide where
// each layer shows; the textures replace the palette colours and noise.

uniform sampler2DArray u_TexAlbedo;
uniform sampler2DArray u_TexNormal;
uniform sampler2DArray u_TexMaterial;
uniform bool  u_UseTextures      = false;
uniform float u_TexScale         = 1.0; // multiplies every layer's tile size
uniform float u_TexNormalStrength = 1.0;
uniform float u_TexHeightBlend   = 1.0; // 0 = plain weights, 1 = layers mix by their height maps
// Average colour of each scan (linear, from the 1x1 mip level). The scans are
// rescaled so that their average matches the palette colour the simulation
// asks for (lush/dry grass, topsoil/subsoil, silt/sand ...): the photo gives
// the detail, the palette the colour. 0 = raw scan colours.
uniform vec3  u_TexMean[6];
uniform float u_TexColorMatch    = 1.0;

const int L_GRASS = 0, L_DIRT = 1, L_ROCK = 2, L_SAND = 3, L_SNOW = 4, L_GRAVEL = 5;
const int kLayers = 6;
// World units per texture repeat. The grass and sand scans are aerial (90 m
// and 15 m across), the others are close-ups of 1.3-3 m.
const float kTileSize[6] = float[6](40.0, 7.0, 6.0, 20.0, 10.0, 6.0);

struct TexSample
{
    vec3  albedo;
    vec2  n;      // tangent-space normal x, y
    float height;
    float rough;
};

TexSample TexFetch(int layer, vec2 uv, vec2 dx, vec2 dy)
{
    vec3 c = vec3(uv, float(layer));
    TexSample s;
    s.albedo = textureGrad(u_TexAlbedo, c, dx, dy).rgb;
    s.n      = (textureGrad(u_TexNormal, c, dx, dy).rg * 2.0 - 1.0) * u_TexNormalStrength;
    vec2 m   = textureGrad(u_TexMaterial, c, dx, dy).rg;
    s.height = m.r;
    s.rough  = m.g;
    return s;
}

TexSample TexLerp(TexSample a, TexSample b, float t)
{
    TexSample s;
    s.albedo = mix(a.albedo, b.albedo, t);
    s.n      = mix(a.n, b.n, t);
    s.height = mix(a.height, b.height, t);
    s.rough  = mix(a.rough, b.rough, t);
    return s;
}

// Top-down sample that does not look tiled (I. Quilez, "texture repetition",
// technique 3): a low-frequency noise picks one of 8 random offsets per area
// and neighbouring offsets are blended, so the same tile never lines up in a
// grid. Away from the transitions only one copy is fetched.
TexSample TexTop(int layer, vec2 xz, vec2 dxz, vec2 dyz)
{
    float inv = 1.0 / (kTileSize[layer] * u_TexScale);
    vec2  uv  = xz * inv;
    vec2  dx  = dxz * inv, dy = dyz * inv;
    float k   = ErNoise(uv * 0.45 + vec2(float(layer) * 13.7)) * 8.0;
    float i   = floor(k);
    float f   = fract(k);
    vec2  offA = sin(vec2(3.0, 7.0) * i);
    vec2  offB = sin(vec2(3.0, 7.0) * (i + 1.0));
    if (f < 0.15) return TexFetch(layer, uv + offA, dx, dy);
    if (f > 0.85) return TexFetch(layer, uv + offB, dx, dy);
    TexSample a = TexFetch(layer, uv + offA, dx, dy);
    TexSample b = TexFetch(layer, uv + offB, dx, dy);
    float t = smoothstep(0.2, 0.8, f - 0.1 * dot(a.albedo - b.albedo, vec3(1.0)));
    return TexLerp(a, b, t);
}

// Tangent-space normal of the top-down projection (u = +x, v = +z) to world
// space, whiteout blend with the geometric normal (B. Golus, triplanar normals).
vec3 TopNormal(vec2 n, vec3 Ng)
{
    float nz = sqrt(max(1.0 - dot(n, n), 0.0));
    return normalize(vec3(n.x + Ng.x, nz * Ng.y, n.y + Ng.z));
}

// Rock layer, triplanar (cliffs are steep, a top-down projection would stretch).
// Only the projections that matter are fetched (usually two).
TexSample RockTriplanar(vec3 P, vec3 Ng, vec3 dPdx, vec3 dPdy, out vec3 N)
{
    vec3  w   = ErTriplanarWeights(Ng);
    float inv = 1.0 / (kTileSize[L_ROCK] * u_TexScale);
    vec3  sg  = vec3(Ng.x >= 0.0 ? 1.0 : -1.0, Ng.y >= 0.0 ? 1.0 : -1.0, Ng.z >= 0.0 ? 1.0 : -1.0);

    TexSample acc = TexSample(vec3(0.0), vec2(0.0), 0.0, 0.0);
    vec3  nsum = vec3(0.0);
    float wsum = 0.0;
    if (w.x > 0.05)
    {
        vec2 uv = vec2(P.z * sg.x, P.y) * inv;
        TexSample s = TexFetch(L_ROCK, uv + vec2(0.37, 0.11), vec2(dPdx.z * sg.x, dPdx.y) * inv, vec2(dPdy.z * sg.x, dPdy.y) * inv);
        vec3 t = vec3(s.n.x * sg.x, s.n.y, 0.0);
        t = vec3(t.xy + Ng.zy, sqrt(max(1.0 - dot(s.n, s.n), 0.0)) * Ng.x);
        nsum += t.zyx * w.x;
        acc = TexLerp(acc, s, w.x / (wsum + w.x));
        wsum += w.x;
    }
    if (w.y > 0.05)
    {
        vec2 uv = vec2(P.x * sg.y, P.z) * inv;
        TexSample s = TexFetch(L_ROCK, uv, vec2(dPdx.x * sg.y, dPdx.z) * inv, vec2(dPdy.x * sg.y, dPdy.z) * inv);
        vec3 t = vec3(s.n.x * sg.y, s.n.y, 0.0);
        t = vec3(t.xy + Ng.xz, sqrt(max(1.0 - dot(s.n, s.n), 0.0)) * Ng.y);
        nsum += t.xzy * w.y;
        acc = TexLerp(acc, s, w.y / (wsum + w.y));
        wsum += w.y;
    }
    if (w.z > 0.05)
    {
        vec2 uv = vec2(-P.x * sg.z, P.y) * inv;
        TexSample s = TexFetch(L_ROCK, uv + vec2(0.71, 0.53), vec2(-dPdx.x * sg.z, dPdx.y) * inv, vec2(-dPdy.x * sg.z, dPdy.y) * inv);
        vec3 t = vec3(-s.n.x * sg.z, s.n.y, 0.0);
        t = vec3(t.xy + Ng.xy, sqrt(max(1.0 - dot(s.n, s.n), 0.0)) * Ng.z);
        nsum += t.xyz * w.z;
        acc = TexLerp(acc, s, w.z / (wsum + w.z));
        wsum += w.z;
    }
    N = wsum > 0.0 ? normalize(nsum) : Ng;
    return acc;
}

// Large-scale tone changes on top of the scans (the scans repeat every few
// metres; without this the terrain looks uniform from a distance).
float MacroTone(vec2 xz)
{
    return 0.86 + 0.28 * (0.5 + 0.5 * ErFbm(xz + vec2(91.0), 0.008, 3));
}

// Pushes layer weights like painting on top: `a` of `layer` covers the rest.
void Cover(inout float W[6], int layer, float a)
{
    for (int i = 0; i < kLayers; ++i) W[i] *= 1.0 - a;
    W[layer] += a;
}

Surface TexturedSurface(vec3 P, vec3 Ng, float h01, float slope, float dh, float wet,
                        float wRockEdge, float stones, vec3 dPdx, vec3 dPdy)
{
    vec2  xz     = P.xz;
    float patchN = ErFbm(xz, 0.012, 2);
    float tuft   = ErFbm(xz + 50.0, 0.09, 2);

    // ── Layer weights: the same rules as the procedural palette ──
    float W[6] = float[6](1.0, 0.0, 0.0, 0.0, 0.0, 0.0);

    float dryness = clamp(smoothstep(0.12, 0.60, h01) + smoothstep(0.08, 0.30, slope) * 0.45
                        + patchN * 0.35 + tuft * 0.15, 0.0, 1.0);
    Cover(W, L_DIRT, smoothstep(0.16, 0.46, slope + 0.10 * patchN) + 0.15 * smoothstep(0.55, 0.9, dryness));
    float wSnow = smoothstep(0.80, 0.90, h01 + 0.05 * patchN) * (1.0 - smoothstep(0.25, 0.45, slope));
    Cover(W, L_SNOW, wSnow);

    float tint    = clamp(u_ErosionTint, 0.0, 1.0);
    float eroded  = smoothstep(0.04, 0.60, -dh) * tint;
    float deposit = smoothstep(0.02, 0.40,  dh) * tint;
    Cover(W, L_DIRT, eroded);
    Cover(W, L_SAND, deposit);
    Cover(W, L_GRAVEL, stones);
    Cover(W, L_ROCK, wRockEdge);

    // ── Fetch the layers that show ──
    vec2 dxz = dPdx.xz, dyz = dPdy.xz;
    TexSample S[6];
    vec3  rockN = Ng;
    float score[6];
    float best  = -1.0;
    for (int i = 0; i < kLayers; ++i)
    {
        score[i] = -1.0;
        if (W[i] < 0.01) continue;
        S[i] = (i == L_ROCK) ? RockTriplanar(P, Ng, dPdx, dPdy, rockN) : TexTop(i, xz, dxz, dyz);
        // Height blend: where two layers meet, the higher texels of each win
        // (sand settles between stones, grass grows over dirt from its tufts).
        score[i] = W[i] + u_TexHeightBlend * 0.5 * S[i].height;
        best = max(best, score[i]);
    }

    // ── Colour: each scan rescaled to its palette colour ──
    vec3 target[6];
    target[L_GRASS]  = mix(kGrassLush, kGrassDry, dryness);        // lush low, dry high
    target[L_DIRT]   = mix(kTopsoil, kSubsoil, eroded);            // reddish where the water cut in
    // Rock: the procedural rock (jointed blocks with their own tones, layers
    // and rain streaks on steep faces, iron stains, lichen) is the target, so
    // the large-scale structure stays and the scan adds the grain.
    Surface procRock;
    if (score[L_ROCK] >= 0.0)
    {
        procRock = RockSurface(P, Ng, wet);
        target[L_ROCK] = procRock.albedo;
    }
    target[L_SAND]   = mix(kSilt, kSand, smoothstep(0.3, 1.5, dh)); // fine silt thin, sand thick
    target[L_SNOW]   = kSnow;
    target[L_GRAVEL] = mix(kRockMid, kTopsoil, 0.4);
    // The average moves to the palette colour. The scan's brightness detail
    // multiplies it; the scan's colour deviations from its average (orange
    // stones in the grass, moss on the rock) are added on top, scaled by the
    // brightness ratio and by how much of the scan's own colour the layer
    // keeps (rock: little, its colour comes from the procedural rock).
    const vec3  kLum = vec3(0.2126, 0.7152, 0.0722);
    const float kChroma[6] = float[6](1.0, 0.8, 0.25, 0.8, 0.5, 0.6);
    for (int i = 0; i < kLayers; ++i)
        if (score[i] >= 0.0)
        {
            vec3  m    = u_TexMean[i];
            float mL   = max(dot(m, kLum), 1e-4);
            float aL   = dot(S[i].albedo, kLum);
            vec3  chroma = (S[i].albedo - m) - vec3(aL - mL);
            float k    = dot(target[i], kLum) / mL;
            vec3  matched = max(target[i] * (aL / mL) + chroma * k * kChroma[i], vec3(0.0));
            S[i].albedo = mix(S[i].albedo, matched, u_TexColorMatch);
        }
    // The scans' roughness maps are made for close-ups (wet mud 0.5); seen from
    // metres away dry ground has no sheen, so only the top of the range is used.
    for (int i = 0; i < kLayers; ++i)
        if (score[i] >= 0.0 && i != L_SNOW)
            S[i].rough = mix(0.72, 1.0, S[i].rough);
    // Rills down the slope on eroded ground (axis-aligned blend, see SoilSurface).
    if (score[L_DIRT] >= 0.0 && eroded > 0.0)
    {
        float rillZ = ErNoise(vec2(xz.x * 0.45, xz.y * 0.08));
        float rillX = ErNoise(vec2(xz.y * 0.45, xz.x * 0.08));
        float rill  = mix(rillX, rillZ, DownhillAlongZ(Ng)) * 2.0 - 1.0;
        S[L_DIRT].albedo *= 1.0 + 0.14 * rill * eroded;
    }

    // ── Blend ──
    const float kDepth = 0.2;
    Surface s;
    s.albedo = vec3(0.0);
    s.roughness = 0.0;
    vec2  ntop  = vec2(0.0);
    float wTop  = 0.0, wRock = 0.0, wsum = 0.0;
    for (int i = 0; i < kLayers; ++i)
    {
        if (score[i] < 0.0) continue;
        float b = max(score[i] - (best - kDepth), 0.0);
        if (b <= 0.0) continue;
        s.albedo    += S[i].albedo * b;
        s.roughness += S[i].rough * b;
        if (i == L_ROCK) wRock += b;
        else { ntop += S[i].n * b; wTop += b; }
        wsum += b;
    }
    s.albedo    /= wsum;
    s.roughness /= wsum;
    vec3 Ntop = wTop > 0.0 ? TopNormal(ntop / wTop, Ng) : Ng;
    if (wRock > 0.0)
        rockN = normalize(rockN + 0.6 * (procRock.normal - Ng)); // keep the block facets
    s.normal  = normalize(mix(Ntop, rockN, wRock / wsum));

    // Snow keeps its own glossier sheen; the scans' roughness is for dry ground.
    s.roughness = clamp(mix(s.roughness, 0.55, W[L_SNOW] * 0.5), 0.3, 1.0);

    s.albedo *= MacroTone(xz);
    s.ao      = 1.0;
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
    // Derivatives here, in uniform control flow; the texture fetches below
    // happen inside branches and use them through textureGrad.
    vec3 dPdx = dFdx(P);
    vec3 dPdy = dFdy(P);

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
    if (u_UseTextures)
    {
        // Stones over thin soil become the gravel layer; bedrock and cliffs the
        // rock layer. The noise breaks up the grid steps of the per-vertex mask.
        float rockEdge = smoothstep(0.32, 0.68, max(bare, cliff) + 0.45 * (ErNoise(P.xz * 0.45) - 0.5));
        s = TexturedSurface(P, Ng, h01, slope, dh, wet, rockEdge, smoothstep(0.2, 0.8, stones), dPdx, dPdy);
        wRock = rockEdge;
    }
    else if (wRock < 0.999)
        s = SoilSurface(P, Ng, h01, slope, dh);
    else
        s = Surface(vec3(0.0), Ng, 0.9, 1.0);

    if (!u_UseTextures && wRock > 0.003)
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
