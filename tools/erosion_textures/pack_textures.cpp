// Packs the Poly Haven source maps (download_sources.ps1) into the three
// files per layer that ErosionScene loads from assets/textures/erosion:
//
//   <layer>_albedo.jpg  colour (sRGB), ambient occlusion folded in at half strength
//   <layer>_normal.jpg  R, G = tangent-space normal x, y (OpenGL convention),
//                       B = height (displacement stretched to the full 0..255 range)
//   <layer>_rough.jpg   roughness (grey)
//
// The normal's z is rebuilt in the shader, so normal + height fit in one file.
// Normal/height is written at JPEG quality 95, where stb_image_write keeps
// full-resolution chroma (4:4:4), so the channels do not bleed into each other.
//
//   ErosionTexturePack <source dir> <output dir> [--size N]
//
// --size N (power of two, default 4096) halves the maps until they are N wide.

#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

namespace
{

// Keep the order in sync with download_sources.ps1 and ErosionTextures.cpp.
const char* const kLayers[] = {"grass", "dirt", "rock", "sand", "snow", "gravel"};

struct Image
{
    int w = 0, h = 0, c = 0;
    std::vector<unsigned char> px;
};

bool Load(const std::string& path, int channels, Image& img)
{
    int c = 0;
    unsigned char* data = stbi_load(path.c_str(), &img.w, &img.h, &c, channels);
    if (!data)
    {
        std::fprintf(stderr, "cannot read %s: %s\n", path.c_str(), stbi_failure_reason());
        return false;
    }
    img.c = channels;
    img.px.assign(data, data + size_t(img.w) * img.h * channels);
    stbi_image_free(data);
    return true;
}

float SrgbToLinear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
float LinearToSrgb(float c) { return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f; }

/// Halves the image (2x2 box filter). `srgb`: average colour channels in linear space.
Image Half(const Image& in, bool srgb)
{
    Image out;
    out.w = std::max(1, in.w / 2);
    out.h = std::max(1, in.h / 2);
    out.c = in.c;
    out.px.resize(size_t(out.w) * out.h * out.c);
    static float lut[256];
    static bool  lutReady = false;
    if (!lutReady)
    {
        for (int i = 0; i < 256; ++i) lut[i] = SrgbToLinear(i / 255.0f);
        lutReady = true;
    }
    for (int y = 0; y < out.h; ++y)
        for (int x = 0; x < out.w; ++x)
            for (int k = 0; k < out.c; ++k)
            {
                auto at = [&](int dx, int dy) { return in.px[(size_t(2 * y + dy) * in.w + (2 * x + dx)) * in.c + k]; };
                float v;
                if (srgb)
                    v = LinearToSrgb(0.25f * (lut[at(0, 0)] + lut[at(1, 0)] + lut[at(0, 1)] + lut[at(1, 1)]));
                else
                    v = 0.25f * (at(0, 0) + at(1, 0) + at(0, 1) + at(1, 1)) / 255.0f;
                out.px[(size_t(y) * out.w + x) * out.c + k] = (unsigned char)std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f);
            }
    return out;
}

void Shrink(Image& img, int size, bool srgb)
{
    while (img.w > size)
        img = Half(img, srgb);
}

bool PackLayer(const std::string& src, const std::string& dst, const char* layer, int size)
{
    const std::string base = src + "/" + layer + "_";
    Image diff, ao, nor, disp, rough;
    if (!Load(base + "diff.jpg", 3, diff) || !Load(base + "ao.jpg", 1, ao) ||
        !Load(base + "nor.jpg", 3, nor) || !Load(base + "disp.jpg", 1, disp) ||
        !Load(base + "rough.jpg", 1, rough))
        return false;
    for (const Image* m : {&ao, &nor, &disp, &rough})
        if (m->w != diff.w || m->h != diff.h)
        {
            std::fprintf(stderr, "%s: maps differ in size\n", layer);
            return false;
        }
    Shrink(diff, size, true);
    Shrink(ao, size, false);
    Shrink(nor, size, false);
    Shrink(disp, size, false);
    Shrink(rough, size, false);
    const size_t n = size_t(diff.w) * diff.h;

    // Albedo with half-strength AO (the terrain has no other small-scale occlusion).
    std::vector<unsigned char> albedo(n * 3);
    for (size_t i = 0; i < n; ++i)
    {
        const float occl = 1.0f - 0.5f * (1.0f - ao.px[i] / 255.0f);
        for (int k = 0; k < 3; ++k)
        {
            const float lin = SrgbToLinear(diff.px[i * 3 + k] / 255.0f) * occl;
            albedo[i * 3 + k] = (unsigned char)std::lround(LinearToSrgb(lin) * 255.0f);
        }
    }

    // Height stretched between its 0.5 % and 99.5 % percentiles, so every layer
    // uses the full range in the shader's height blend.
    std::vector<int> hist(256, 0);
    for (size_t i = 0; i < n; ++i) ++hist[disp.px[i]];
    int lo = 0, hi = 255;
    for (size_t acc = 0; lo < 255 && (acc += hist[lo]) < n / 200; ++lo) {}
    for (size_t acc = 0; hi > 0 && (acc += hist[hi]) < n / 200; --hi) {}
    if (hi <= lo) { lo = 0; hi = 255; }

    std::vector<unsigned char> nh(n * 3);
    for (size_t i = 0; i < n; ++i)
    {
        nh[i * 3 + 0] = nor.px[i * 3 + 0];
        nh[i * 3 + 1] = nor.px[i * 3 + 1];
        const float hgt = (disp.px[i] - lo) / float(hi - lo);
        nh[i * 3 + 2] = (unsigned char)std::lround(std::clamp(hgt, 0.0f, 1.0f) * 255.0f);
    }

    const std::string out = dst + "/" + layer + "_";
    const bool ok = stbi_write_jpg((out + "albedo.jpg").c_str(), diff.w, diff.h, 3, albedo.data(), 90) &&
                    stbi_write_jpg((out + "normal.jpg").c_str(), diff.w, diff.h, 3, nh.data(), 95) &&
                    stbi_write_jpg((out + "rough.jpg").c_str(), diff.w, diff.h, 1, rough.px.data(), 90);
    std::printf("%-7s %dx%d  height range %d..%d  %s\n", layer, diff.w, diff.h, lo, hi, ok ? "ok" : "WRITE FAILED");
    return ok;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 3)
    {
        std::fprintf(stderr, "usage: %s <source dir> <output dir> [--size N]\n", argv[0]);
        return 2;
    }
    const std::string src = argv[1], dst = argv[2];
    int size = 4096;
    for (int i = 3; i + 1 < argc; ++i)
        if (std::string(argv[i]) == "--size")
            size = std::atoi(argv[++i]);
    std::filesystem::create_directories(dst);

    std::vector<std::thread> workers;
    std::vector<char> ok(std::size(kLayers), 0);
    for (size_t i = 0; i < std::size(kLayers); ++i)
        workers.emplace_back([&, i] { ok[i] = PackLayer(src, dst, kLayers[i], size); });
    for (auto& t : workers) t.join();
    return std::all_of(ok.begin(), ok.end(), [](char v) { return v != 0; }) ? 0 : 1;
}
