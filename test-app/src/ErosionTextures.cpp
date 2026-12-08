#include "ErosionTextures.h"
#include "ErosionTextureData.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>

// S3TC (BC1) is an extension in OpenGL; RGTC (BC5) is core since 3.0.
#ifndef GL_COMPRESSED_SRGB_S3TC_DXT1_EXT
#define GL_COMPRESSED_SRGB_S3TC_DXT1_EXT 0x8C4C
#endif

namespace
{

using erosion_tex::kLayerNames;
using erosion_tex::Level;
using erosion_tex::MipChain;

// ─── GL helpers ──────────────────────────────────────────────────────────────

bool HasExtension(const char* name)
{
    GLint n = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &n);
    for (GLint i = 0; i < n; ++i)
    {
        const char* ext = reinterpret_cast<const char*>(glGetStringi(GL_EXTENSIONS, GLuint(i)));
        if (ext && std::strcmp(ext, name) == 0)
            return true;
    }
    return false;
}

float MaxAnisotropy()
{
    const bool core = GLVersion.major > 4 || (GLVersion.major == 4 && GLVersion.minor >= 6);
    if (!core && !HasExtension("GL_ARB_texture_filter_anisotropic") && !HasExtension("GL_EXT_texture_filter_anisotropic"))
        return 0.0f;
    GLfloat maxA = 0.0f;
    glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY, &maxA);
    return std::min(16.0f, maxA);
}

struct GlFormat
{
    GLenum internal;
    GLenum format; // raw upload only
    bool   compressed;
};

/// Uploads one array (all layers, all levels). Returns the bytes used.
double UploadArray(GLuint tex, const std::array<MipChain, ErosionTextureSet::kLayerCount>& layers,
                   GlFormat fmt, float anisotropy)
{
    const int levels = int(layers[0].size());
    const int n      = ErosionTextureSet::kLayerCount;
    double bytes = 0.0;
    glBindTexture(GL_TEXTURE_2D_ARRAY, tex);
    if (glTexStorage3D)
        glTexStorage3D(GL_TEXTURE_2D_ARRAY, levels, fmt.internal, layers[0][0].w, layers[0][0].h, n);
    for (int l = 0; l < levels; ++l)
    {
        const Level& lv  = layers[0][l];
        const GLsizei sz = GLsizei(lv.data.size());
        if (!glTexStorage3D)
        {
            if (fmt.compressed)
                glCompressedTexImage3D(GL_TEXTURE_2D_ARRAY, l, fmt.internal, lv.w, lv.h, n, 0, sz * n, nullptr);
            else
                glTexImage3D(GL_TEXTURE_2D_ARRAY, l, GLint(fmt.internal), lv.w, lv.h, n, 0, fmt.format, GL_UNSIGNED_BYTE, nullptr);
        }
        for (int i = 0; i < n; ++i)
        {
            const Level& li = layers[i][l];
            if (fmt.compressed)
                glCompressedTexSubImage3D(GL_TEXTURE_2D_ARRAY, l, 0, 0, i, li.w, li.h, 1, fmt.internal,
                                          GLsizei(li.data.size()), li.data.data());
            else
                glTexSubImage3D(GL_TEXTURE_2D_ARRAY, l, 0, 0, i, li.w, li.h, 1, fmt.format, GL_UNSIGNED_BYTE,
                                li.data.data());
            bytes += double(li.data.size());
        }
    }
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_BASE_LEVEL, 0);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAX_LEVEL, levels - 1);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_REPEAT);
    if (anisotropy > 1.0f)
        glTexParameterf(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAX_ANISOTROPY, anisotropy);
    glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
    return bytes;
}

} // namespace

ErosionTextureSet::~ErosionTextureSet()
{
    Release();
}

void ErosionTextureSet::Release()
{
    GLuint ids[3] = {m_albedo, m_normal, m_material};
    if (m_albedo)
        glDeleteTextures(3, ids);
    m_albedo = m_normal = m_material = 0;
    m_size     = 0;
    m_gpuBytes = 0.0;
}

bool ErosionTextureSet::Load(const std::string& dir, int maxSize, int threads)
{
    using namespace erosion_tex;
    const auto t0 = std::chrono::steady_clock::now();
    m_error.clear();

    // BC1 needs S3TC with sRGB; BC5 (RGTC) is core.
    const bool s3tc = HasExtension("GL_EXT_texture_compression_s3tc") &&
                      (HasExtension("GL_EXT_texture_sRGB") || HasExtension("GL_EXT_texture_compression_s3tc_srgb"));

    CpuTextures cpu;
    std::string error;
    if (!PrepareTextures(dir, maxSize, s3tc, threads, cpu, error))
    {
        m_error = error;
        spdlog::error("[ErosionTextures] {}", m_error);
        return false;
    }
    const auto& albedo   = cpu.albedo;
    const auto& normal   = cpu.normal;
    const auto& material = cpu.material;
    const auto& meanMat  = cpu.meanMaterial;
    m_meanAlbedo = cpu.meanAlbedo;
    const double cpuMs   = cpu.wallMs;
    const int    nThreads = cpu.threads;

    Release();
    const float aniso = MaxAnisotropy();
    GLuint ids[3];
    glGenTextures(3, ids);
    m_albedo   = ids[0];
    m_normal   = ids[1];
    m_material = ids[2];
    GLint align = 4;
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &align);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    m_gpuBytes  = UploadArray(m_albedo, albedo,
                              s3tc ? GlFormat{GL_COMPRESSED_SRGB_S3TC_DXT1_EXT, 0, true}
                                   : GlFormat{GL_SRGB8_ALPHA8, GL_RGBA, false}, aniso);
    m_gpuBytes += UploadArray(m_normal,   normal,   GlFormat{GL_COMPRESSED_RG_RGTC2, 0, true}, aniso);
    m_gpuBytes += UploadArray(m_material, material, GlFormat{GL_COMPRESSED_RG_RGTC2, 0, true}, aniso);
    glPixelStorei(GL_UNPACK_ALIGNMENT, align);

    m_size       = albedo[0][0].w;
    m_compressed = s3tc;
    m_loadMs     = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    spdlog::info("[ErosionTextures] {} layers {}x{} ({}) in {:.0f} ms (decode + compress {:.0f} ms, {} threads), "
                 "{:.0f} MB video memory, anisotropy {}",
                 kLayerCount, m_size, m_size, s3tc ? "BC1 + BC5" : "RGBA8 + BC5", m_loadMs, cpuMs, nThreads,
                 GpuMB(), aniso);
    for (int i = 0; i < kLayerCount; ++i)
        spdlog::info("[ErosionTextures]   {:<7} mean albedo (linear) {:.3f} {:.3f} {:.3f}, height {:.2f}, roughness {:.2f}",
                     kLayerNames[i], m_meanAlbedo[i][0], m_meanAlbedo[i][1], m_meanAlbedo[i][2],
                     meanMat[i][0], meanMat[i][1]);
    return true;
}

void ErosionTextureSet::Bind(int unit) const
{
    const GLuint ids[3] = {m_albedo, m_normal, m_material};
    for (int i = 0; i < 3; ++i)
    {
        glActiveTexture(GL_TEXTURE0 + unit + i);
        glBindTexture(GL_TEXTURE_2D_ARRAY, ids[i]);
    }
    glActiveTexture(GL_TEXTURE0);
}
