#include "ErosionTextures.h"

#include <stb_image.h> // implementation is in the engine (Texture2D.cpp)
#define STB_DXT_IMPLEMENTATION
#define STB_DXT_STATIC
#include <stb_dxt.h>

#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

// S3TC (BC1) is an extension in OpenGL; RGTC (BC5) is core since 3.0.
#ifndef GL_COMPRESSED_SRGB_S3TC_DXT1_EXT
#define GL_COMPRESSED_SRGB_S3TC_DXT1_EXT 0x8C4C
#endif

namespace
{

// Keep the order in sync with ErosionTextureSet::Layer, erosion_terrain.frag
// and tools/erosion_textures.
const char* const kLayerNames[ErosionTextureSet::kLayerCount] = {"grass", "dirt", "rock", "sand", "snow", "gravel"};

using Clock = std::chrono::steady_clock;

struct Image
{
    int w = 0, h = 0, c = 0;
    std::vector<uint8_t> px;
};

/// One mip level of one layer, ready for upload (compressed blocks or raw texels).
struct Level
{
    int w = 0, h = 0;
    std::vector<uint8_t> data;
};
using MipChain = std::vector<Level>;

// ─── sRGB-correct downsampling ───────────────────────────────────────────────

struct SrgbTables
{
    float   toLinear[256];
    uint8_t toSrgb[4096]; // indexed by linear value * 4095
    SrgbTables()
    {
        for (int i = 0; i < 256; ++i)
        {
            const float c = i / 255.0f;
            toLinear[i] = c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
        }
        for (int i = 0; i < 4096; ++i)
        {
            const float l = i / 4095.0f;
            const float s = l <= 0.0031308f ? l * 12.92f : 1.055f * std::pow(l, 1.0f / 2.4f) - 0.055f;
            toSrgb[i] = (uint8_t)std::lround(std::clamp(s, 0.0f, 1.0f) * 255.0f);
        }
    }
};
const SrgbTables& Srgb()
{
    static const SrgbTables t;
    return t;
}

/// 2x2 box filter. `srgbChannels`: how many leading channels are sRGB colour.
Image Half(const Image& in, int srgbChannels)
{
    Image out;
    out.w = std::max(1, in.w / 2);
    out.h = std::max(1, in.h / 2);
    out.c = in.c;
    out.px.resize(size_t(out.w) * out.h * out.c);
    const SrgbTables& t = Srgb();
    for (int y = 0; y < out.h; ++y)
    {
        const int y0 = std::min(2 * y, in.h - 1), y1 = std::min(2 * y + 1, in.h - 1);
        for (int x = 0; x < out.w; ++x)
        {
            const int x0 = std::min(2 * x, in.w - 1), x1 = std::min(2 * x + 1, in.w - 1);
            const uint8_t* p00 = &in.px[(size_t(y0) * in.w + x0) * in.c];
            const uint8_t* p10 = &in.px[(size_t(y0) * in.w + x1) * in.c];
            const uint8_t* p01 = &in.px[(size_t(y1) * in.w + x0) * in.c];
            const uint8_t* p11 = &in.px[(size_t(y1) * in.w + x1) * in.c];
            uint8_t* o = &out.px[(size_t(y) * out.w + x) * out.c];
            for (int k = 0; k < in.c; ++k)
            {
                if (k < srgbChannels)
                {
                    const float l = 0.25f * (t.toLinear[p00[k]] + t.toLinear[p10[k]] + t.toLinear[p01[k]] + t.toLinear[p11[k]]);
                    o[k] = t.toSrgb[int(l * 4095.0f + 0.5f)];
                }
                else
                    o[k] = uint8_t((p00[k] + p10[k] + p01[k] + p11[k] + 2) / 4);
            }
        }
    }
    return out;
}

// ─── Block compression ───────────────────────────────────────────────────────

enum class Codec { BC1, BC5, RawRGBA, RawRG };

/// Compresses (or copies) one level. Blocks at the right/bottom edge of levels
/// smaller than 4 texels repeat the last row/column.
Level Encode(const Image& img, Codec codec)
{
    Level lv;
    lv.w = img.w;
    lv.h = img.h;
    if (codec == Codec::RawRGBA || codec == Codec::RawRG)
    {
        lv.data = img.px;
        return lv;
    }
    const int bw = (img.w + 3) / 4, bh = (img.h + 3) / 4;
    const int blockBytes = codec == Codec::BC1 ? 8 : 16;
    lv.data.resize(size_t(bw) * bh * blockBytes);
    uint8_t block[64];
    for (int by = 0; by < bh; ++by)
        for (int bx = 0; bx < bw; ++bx)
        {
            for (int j = 0; j < 4; ++j)
                for (int i = 0; i < 4; ++i)
                {
                    const int x = std::min(bx * 4 + i, img.w - 1);
                    const int y = std::min(by * 4 + j, img.h - 1);
                    const uint8_t* p = &img.px[(size_t(y) * img.w + x) * img.c];
                    std::memcpy(&block[(j * 4 + i) * img.c], p, img.c);
                }
            uint8_t* dst = &lv.data[(size_t(by) * bw + bx) * blockBytes];
            if (codec == Codec::BC1)
                stb_compress_dxt_block(dst, block, 0, STB_DXT_HIGHQUAL);
            else
                stb_compress_bc5_block(dst, block);
        }
    return lv;
}

/// Level 0 = `img` halved down to maxSize, then the full mip chain to 1x1.
/// `mean` (optional): the 1x1 level before compression = the average texel
/// (colour channels converted to linear).
MipChain BuildChain(Image img, int maxSize, int srgbChannels, Codec codec, float* mean = nullptr)
{
    while (img.w > maxSize || img.h > maxSize)
        img = Half(img, srgbChannels);
    MipChain chain;
    for (;;)
    {
        chain.push_back(Encode(img, codec));
        if (img.w == 1 && img.h == 1)
            break;
        img = Half(img, srgbChannels);
    }
    if (mean)
        for (int k = 0; k < std::min(img.c, 3); ++k)
            mean[k] = k < srgbChannels ? Srgb().toLinear[img.px[k]] : img.px[k] / 255.0f;
    return chain;
}

bool LoadImage(const std::string& path, int channels, Image& img, std::string& error)
{
    int c = 0;
    uint8_t* data = stbi_load(path.c_str(), &img.w, &img.h, &c, channels);
    if (!data)
    {
        error = path + ": " + (stbi_failure_reason() ? stbi_failure_reason() : "cannot read");
        return false;
    }
    img.c = channels;
    img.px.assign(data, data + size_t(img.w) * img.h * channels);
    stbi_image_free(data);
    return true;
}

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

bool ErosionTextureSet::Load(const std::string& dir, int maxSize)
{
    const auto t0 = Clock::now();
    m_error.clear();

    // BC1 needs S3TC with sRGB; BC5 (RGTC) is core.
    const bool s3tc = HasExtension("GL_EXT_texture_compression_s3tc") &&
                      (HasExtension("GL_EXT_texture_sRGB") || HasExtension("GL_EXT_texture_compression_s3tc_srgb"));
    const Codec albedoCodec = s3tc ? Codec::BC1 : Codec::RawRGBA;

    // Engine textures are loaded with bottom-left origin; do the same, so the
    // OpenGL-convention normal maps need no sign change. The flag is global in
    // stb_image, and nothing else loads images while the workers run.
    stbi_set_flip_vertically_on_load(1);

    std::array<MipChain, kLayerCount> albedo, normal, material;
    std::array<std::array<float, 3>, kLayerCount> meanMat{};
    std::mutex errorMutex;
    std::string error;

    // Job 2i: albedo of layer i; job 2i+1: normal + material of layer i.
    std::atomic<int> next{0};
    auto worker = [&] {
        for (int job; (job = next.fetch_add(1)) < 2 * kLayerCount;)
        {
            const int i = job / 2;
            const std::string base = dir + "/" + kLayerNames[i] + "_";
            std::string err;
            if (job % 2 == 0)
            {
                Image img;
                if (LoadImage(base + "albedo.jpg", 4, img, err))
                {
                    albedo[i] = BuildChain(std::move(img), maxSize, 3, albedoCodec, m_meanAlbedo[i].data());
                    continue;
                }
            }
            else
            {
                Image nh, rough;
                if (LoadImage(base + "normal.jpg", 3, nh, err) && LoadImage(base + "rough.jpg", 1, rough, err))
                {
                    if (rough.w != nh.w || rough.h != nh.h)
                        err = base + "rough.jpg: size differs from normal.jpg";
                    else
                    {
                        const size_t n = size_t(nh.w) * nh.h;
                        Image nrm{nh.w, nh.h, 2, std::vector<uint8_t>(n * 2)};
                        Image mat{nh.w, nh.h, 2, std::vector<uint8_t>(n * 2)};
                        for (size_t p = 0; p < n; ++p)
                        {
                            nrm.px[p * 2 + 0] = nh.px[p * 3 + 0];
                            nrm.px[p * 2 + 1] = nh.px[p * 3 + 1];
                            mat.px[p * 2 + 0] = nh.px[p * 3 + 2]; // height
                            mat.px[p * 2 + 1] = rough.px[p];
                        }
                        nh.px.clear();
                        nh.px.shrink_to_fit();
                        normal[i]   = BuildChain(std::move(nrm), maxSize, 0, Codec::BC5);
                        material[i] = BuildChain(std::move(mat), maxSize, 0, Codec::BC5, meanMat[i].data());
                        continue;
                    }
                }
            }
            std::lock_guard<std::mutex> lock(errorMutex);
            if (error.empty())
                error = err;
        }
    };
    // Each worker holds up to ~130 MB at 4096², so not too many at once.
    const unsigned threads = std::clamp(std::thread::hardware_concurrency(), 1u, 8u);
    std::vector<std::thread> pool;
    for (unsigned t = 0; t < threads; ++t)
        pool.emplace_back(worker);
    for (auto& t : pool)
        t.join();
    const double cpuMs = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();

    if (error.empty())
        for (int i = 0; i < kLayerCount && error.empty(); ++i)
            if (albedo[i][0].w != albedo[0][0].w || normal[i][0].w != albedo[0][0].w ||
                albedo[i][0].h != albedo[0][0].h || normal[i][0].h != albedo[0][0].h)
                error = std::string("all layers must have the same size (") + kLayerNames[i] + ")";
    if (!error.empty())
    {
        m_error = error;
        spdlog::error("[ErosionTextures] {}", m_error);
        return false;
    }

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
    m_loadMs     = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
    spdlog::info("[ErosionTextures] {} layers {}x{} ({}) in {:.0f} ms (decode + compress {:.0f} ms, {} threads), "
                 "{:.0f} MB video memory, anisotropy {}",
                 kLayerCount, m_size, m_size, s3tc ? "BC1 + BC5" : "RGBA8 + BC5", m_loadMs, cpuMs, threads,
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
