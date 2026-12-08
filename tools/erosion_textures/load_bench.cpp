// Times the CPU stage of the ground texture loading (ErosionTextureData.h:
// JPEG decoding, mip-mapping and BC1/BC5 compression of the six layers) for
// several texture sizes and thread counts. No window or GPU needed.
//
//   ErosionTextureBench <texture dir> [--csv out.csv] [--sizes 4096,2048,1024]
//                       [--threads 1,2,4,6,8,10,12] [--repeats 5]
//
// One warm-up run first (fills the OS file cache), then the configurations
// interleaved, `repeats` rounds. The 1-thread runs execute on the calling
// thread pinned to CPU 0 (a P-core on hybrid Intel CPUs), as in the
// PRS-Project benchmarks; multi-threaded runs are not pinned.

#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

#include "../../test-app/src/ErosionTextureData.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace
{

std::vector<int> ParseList(const std::string& s)
{
    std::vector<int> v;
    std::stringstream ss(s);
    for (std::string item; std::getline(ss, item, ',');)
        v.push_back(std::atoi(item.c_str()));
    return v;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        std::fprintf(stderr, "usage: %s <texture dir> [--csv file] [--sizes a,b] [--threads a,b] [--repeats n]\n", argv[0]);
        return 2;
    }
    const std::string dir = argv[1];
    std::string csvPath;
    std::vector<int> sizes   = {4096, 2048, 1024};
    std::vector<int> threads = {1, 2, 4, 6, 8, 10, 12};
    int repeats = 5;
    for (int i = 2; i + 1 < argc; ++i)
    {
        const std::string a = argv[i];
        if (a == "--csv")          csvPath = argv[++i];
        else if (a == "--sizes")   sizes   = ParseList(argv[++i]);
        else if (a == "--threads") threads = ParseList(argv[++i]);
        else if (a == "--repeats") repeats = std::atoi(argv[++i]);
    }

    FILE* csv = nullptr;
    if (!csvPath.empty())
    {
        csv = std::fopen(csvPath.c_str(), "w");
        if (!csv)
        {
            std::fprintf(stderr, "cannot write %s\n", csvPath.c_str());
            return 1;
        }
        std::fprintf(csv, "size,threads,repeat,wall_ms,decode_ms,encode_ms\n");
    }

    erosion_tex::CpuTextures out;
    std::string error;
    if (!erosion_tex::PrepareTextures(dir, sizes.front(), true, 0, out, error))
    {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 1;
    }
    std::printf("warm-up: %.0f ms (%d threads)\n", out.wallMs, out.threads);

    for (int r = 0; r < repeats; ++r)
        for (int size : sizes)
            for (int t : threads)
            {
#ifdef _WIN32
                const DWORD_PTR old = t == 1 ? SetThreadAffinityMask(GetCurrentThread(), 1) : 0;
#endif
                const bool ok = erosion_tex::PrepareTextures(dir, size, true, t, out, error);
#ifdef _WIN32
                if (old)
                    SetThreadAffinityMask(GetCurrentThread(), old);
#endif
                if (!ok)
                {
                    std::fprintf(stderr, "%s\n", error.c_str());
                    return 1;
                }
                std::printf("round %d  %4d  %2d threads  %8.1f ms  (decode %8.1f, encode %8.1f thread-ms)\n",
                            r, size, t, out.wallMs, out.decodeMs, out.encodeMs);
                if (csv)
                {
                    std::fprintf(csv, "%d,%d,%d,%.2f,%.2f,%.2f\n", size, t, r, out.wallMs, out.decodeMs, out.encodeMs);
                    std::fflush(csv);
                }
            }
    if (csv)
        std::fclose(csv);
    return 0;
}
