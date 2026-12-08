#include "ErosionTextureData.h"

#include <stb_image.h> // implementation: the engine (Texture2D.cpp) or the tool's main
#define STB_DXT_IMPLEMENTATION
#define STB_DXT_STATIC
#include <stb_dxt.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <thread>

namespace erosion_tex
{

const char* const kLayerNames[kLayerCount] = {"grass", "dirt", "rock", "sand", "snow", "gravel"};

namespace
{

using Clock = std::chrono::steady_clock;

double MsSince(Clock::time_point t0)
{
    return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
}

struct Image
{
    int w = 0, h = 0, c = 0;
    std::vector<uint8_t> px;
};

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

} // namespace

bool PrepareTextures(const std::string& dir, int maxSize, bool compressAlbedo, int threads,
                     CpuTextures& out, std::string& error)
{
    const auto t0 = Clock::now();
    const Codec albedoCodec = compressAlbedo ? Codec::BC1 : Codec::RawRGBA;
    out = CpuTextures{};
    out.albedoCompressed = compressAlbedo;
    error.clear();

    // Engine textures are loaded with bottom-left origin; do the same, so the
    // OpenGL-convention normal maps need no sign change. The flag is global in
    // stb_image, and nothing else loads images while the workers run.
    stbi_set_flip_vertically_on_load(1);

    std::mutex mutex; // guards `error` and the time sums
    std::atomic<int> next{0};
    auto worker = [&] {
        double decodeMs = 0.0, encodeMs = 0.0;
        for (int job; (job = next.fetch_add(1)) < 2 * kLayerCount;)
        {
            const int i = job / 2;
            const std::string base = dir + "/" + kLayerNames[i] + "_";
            std::string err;
            if (job % 2 == 0)
            {
                Image img;
                auto t = Clock::now();
                const bool ok = LoadImage(base + "albedo.jpg", 4, img, err);
                decodeMs += MsSince(t);
                if (ok)
                {
                    t = Clock::now();
                    out.albedo[i] = BuildChain(std::move(img), maxSize, 3, albedoCodec, out.meanAlbedo[i].data());
                    encodeMs += MsSince(t);
                    continue;
                }
            }
            else
            {
                Image nh, rough;
                auto t = Clock::now();
                const bool ok = LoadImage(base + "normal.jpg", 3, nh, err) && LoadImage(base + "rough.jpg", 1, rough, err);
                decodeMs += MsSince(t);
                if (ok)
                {
                    if (rough.w != nh.w || rough.h != nh.h)
                        err = base + "rough.jpg: size differs from normal.jpg";
                    else
                    {
                        t = Clock::now();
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
                        out.normal[i]   = BuildChain(std::move(nrm), maxSize, 0, Codec::BC5);
                        out.material[i] = BuildChain(std::move(mat), maxSize, 0, Codec::BC5, out.meanMaterial[i].data());
                        encodeMs += MsSince(t);
                        continue;
                    }
                }
            }
            std::lock_guard<std::mutex> lock(mutex);
            if (error.empty())
                error = err;
        }
        std::lock_guard<std::mutex> lock(mutex);
        out.decodeMs += decodeMs;
        out.encodeMs += encodeMs;
    };

    // One worker per job at most (12 jobs). Measured on an i7-1355U, 4096²
    // (tools/erosion_textures/results): 1 thread 7.2 s, 8 threads 2.3 s,
    // 12 threads 1.8 s. Each worker holds up to ~130 MB while it runs.
    if (threads <= 0)
        threads = int(std::clamp(std::thread::hardware_concurrency(), 1u, unsigned(2 * kLayerCount)));
    out.threads = threads;
    if (threads == 1)
        worker();
    else
    {
        std::vector<std::thread> pool;
        for (int t = 0; t < threads; ++t)
            pool.emplace_back(worker);
        for (auto& t : pool)
            t.join();
    }
    out.wallMs = MsSince(t0);

    if (error.empty())
        for (int i = 0; i < kLayerCount && error.empty(); ++i)
            if (out.albedo[i][0].w != out.albedo[0][0].w || out.normal[i][0].w != out.albedo[0][0].w ||
                out.albedo[i][0].h != out.albedo[0][0].h || out.normal[i][0].h != out.albedo[0][0].h)
                error = std::string("all layers must have the same size (") + kLayerNames[i] + ")";
    return error.empty();
}

} // namespace erosion_tex
