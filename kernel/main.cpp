// usage: rjrun [--trace] [--add HOSTFILE] [--then PROGRAM] [--screen FILE.ppm] VOLUME_DIR PROGRAM
// VOLUME_DIR holds the image's C: drive; PROGRAM is a name in its Windows\System32.
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "report.h"

int main(int argc, char** argv) {
    rj::Options options;
    int i = 1;
    std::string screen;  // where to save the last frame shown
    std::vector<uint32_t> shown;
    uint32_t width = 0, height = 0;
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (!std::strcmp(argv[i], "--trace")) options.trace = true;
        else if (!std::strcmp(argv[i], "--screen") && i + 1 < argc) screen = argv[++i];
        else if (!std::strcmp(argv[i], "--then") && i + 1 < argc) options.then = argv[++i];
        else if (!std::strcmp(argv[i], "--add") && i + 1 < argc) options.overlays.push_back(argv[++i]);
        else if (!std::strcmp(argv[i], "--watch") && i + 1 < argc) options.watch = argv[++i];
    }
    if (argc - i != 2) {
        std::fprintf(stderr, "usage: %s [--trace] [--add HOSTFILE] [--watch PROGRAM] [--then PROGRAM] [--screen FILE] VOLUME_DIR PROGRAM\n", argv[0]);
        return 2;
    }
    options.root = argv[i];
    options.program = argv[i + 1];
    const auto print = [](const std::string& s) {
        std::puts(s.c_str());
        std::fflush(stdout);
    };
    options.present = [&](const uint32_t* pixels, uint32_t w, uint32_t h) {
        if (screen.empty()) return;
        shown.assign(pixels, pixels + size_t{w} * h);
        width = w;
        height = h;
    };
    const bool ok = rj::RunAndReport(options, print);
    if (!shown.empty()) {
        if (std::FILE* file = std::fopen(screen.c_str(), "wb")) {
            std::fprintf(file, "P6\n%u %u\n255\n", width, height);
            for (const uint32_t p : shown) {
                const uint8_t rgb[] = {uint8_t(p >> 16), uint8_t(p >> 8), uint8_t(p)};
                std::fwrite(rgb, 1, 3, file);
            }
            std::fclose(file);
        }
    }
    return ok ? 0 : 1;
}
