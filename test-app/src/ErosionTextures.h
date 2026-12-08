#pragma once

#include <glad/glad.h>

#include <array>
#include <string>

/// Photo textures for the Erosion (PRS) terrain: six ground layers
/// (grass, dirt, rock, sand, snow, gravel; CC0 scans from Poly Haven, packed by
/// tools/erosion_textures) in three 2D texture arrays, one layer per material:
///
///   albedo    BC1 sRGB  colour
///   normal    BC5       tangent-space normal x, y (z is rebuilt in the shader)
///   material  BC5       r = height (for height-based blending), g = roughness
///
/// The JPEG files are decoded, mip-mapped and block-compressed on the CPU on
/// all cores (stb_image + stb_dxt), so a 4096² set takes ~0.3 GB of video
/// memory instead of ~1 GB uncompressed (RGBA8 + RG8 + RG8). Without S3TC support the textures
/// stay uncompressed.
class ErosionTextureSet
{
public:
    static constexpr int kLayerCount = 6;
    /// Layer index in the arrays; same order as in erosion_terrain.frag.
    enum Layer { Grass = 0, Dirt, Rock, Sand, Snow, Gravel };

    ErosionTextureSet() = default;
    ~ErosionTextureSet();
    ErosionTextureSet(const ErosionTextureSet&)            = delete;
    ErosionTextureSet& operator=(const ErosionTextureSet&) = delete;

    /// Loads <dir>/<layer>_{albedo,normal,rough}.jpg. Textures larger than
    /// maxSize are halved until they fit (4096 / 2048 / 1024 ...). Replaces a
    /// previously loaded set. Blocking; returns false (and keeps the previous
    /// set) on error. threads: CPU workers for decoding and compression
    /// (ErosionTextureData.h; <= 0 = min(hardware threads, 12)).
    bool Load(const std::string& dir, int maxSize, int threads = 0);
    void Release();

    /// Binds the three arrays to texture units unit, unit + 1, unit + 2.
    void Bind(int unit) const;

    [[nodiscard]] bool   IsLoaded()   const { return m_albedo != 0; }
    [[nodiscard]] int    Size()       const { return m_size; }
    [[nodiscard]] double LoadMs()     const { return m_loadMs; }
    [[nodiscard]] double GpuMB()      const { return m_gpuBytes / (1024.0 * 1024.0); }
    [[nodiscard]] bool   Compressed() const { return m_compressed; }
    [[nodiscard]] const std::string& Error() const { return m_error; }
    /// Average colour of a layer (linear RGB), for matching the scans to a palette.
    [[nodiscard]] const std::array<float, 3>& MeanAlbedo(int layer) const { return m_meanAlbedo[layer]; }

private:
    GLuint      m_albedo   = 0;
    GLuint      m_normal   = 0;
    GLuint      m_material = 0;
    int         m_size     = 0;
    double      m_loadMs   = 0.0;
    double      m_gpuBytes = 0.0;
    bool        m_compressed = false;
    std::string m_error;
    std::array<std::array<float, 3>, kLayerCount> m_meanAlbedo{};
};
