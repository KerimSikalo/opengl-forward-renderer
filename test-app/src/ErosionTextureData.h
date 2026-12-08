#pragma once

// CPU half of the ground texture loading (ErosionTextures.h): decode the
// packed JPEGs, build the mip chains and block-compress them, on several
// threads. No OpenGL here, so tools/erosion_textures/load_bench.cpp can time
// it without a window.

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace erosion_tex
{

constexpr int kLayerCount = 6;
/// Layer order of the texture arrays; same in erosion_terrain.frag and tools/erosion_textures.
extern const char* const kLayerNames[kLayerCount];

/// One mip level of one layer, ready for upload (compressed blocks or raw texels).
struct Level
{
    int w = 0, h = 0;
    std::vector<uint8_t> data;
};
using MipChain = std::vector<Level>;

struct CpuTextures
{
    std::array<MipChain, kLayerCount> albedo;   ///< BC1 sRGB (or raw RGBA8 without S3TC)
    std::array<MipChain, kLayerCount> normal;   ///< BC5: normal x, y
    std::array<MipChain, kLayerCount> material; ///< BC5: height, roughness
    std::array<std::array<float, 3>, kLayerCount> meanAlbedo{};   ///< linear RGB
    std::array<std::array<float, 3>, kLayerCount> meanMaterial{}; ///< height, roughness
    bool   albedoCompressed = true;
    int    threads  = 0;
    double wallMs   = 0.0; ///< Whole CPU stage
    double decodeMs = 0.0; ///< JPEG decoding, summed over the threads
    double encodeMs = 0.0; ///< Repacking, mip-mapping and block compression, summed over the threads
};

/// Loads <dir>/<layer>_{albedo,normal,rough}.jpg into `out`. Textures larger
/// than maxSize are halved until they fit. The work is split into 12 jobs
/// (colour, and normal + height/roughness, per layer) shared by `threads`
/// workers; threads <= 0 = min(hardware threads, 12), 1 = on the calling thread.
bool PrepareTextures(const std::string& dir, int maxSize, bool compressAlbedo, int threads,
                     CpuTextures& out, std::string& error);

} // namespace erosion_tex
