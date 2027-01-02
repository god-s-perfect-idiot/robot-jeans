// usage: rjrun [--trace] [--add HOSTFILE] [--then PROGRAM] [--screen FILE.ppm] VOLUME_DIR PROGRAM
// VOLUME_DIR holds the image's C: drive; PROGRAM is a name in its Windows\System32.
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <map>
#include <string>
#include <vector>

#include "report.h"

namespace {

// No GPU here: targets are ordinary memory, so that what the driver asks for can be checked.
struct SoftwareGraphics : rj::Graphics {
    struct Target {
        uint32_t width = 0, height = 0;
        std::vector<uint32_t> pixels;
    };
    std::map<uint32_t, Target> targets;
    std::function<void(const uint32_t*, uint32_t, uint32_t)> show;

    bool Create(uint32_t id, uint32_t width, uint32_t height) override {
        targets[id] = {width, height, std::vector<uint32_t>(size_t{width} * height)};
        return true;
    }
    void Clear(uint32_t id, const float rgba[4]) override {
        auto byte = [&](int i) { return uint32_t(std::clamp(rgba[i], 0.f, 1.f) * 255 + 0.5f); };
        auto& pixels = targets[id].pixels;
        std::fill(pixels.begin(), pixels.end(), byte(3) << 24 | byte(0) << 16 | byte(1) << 8 | byte(2));
    }
    void Draw(uint32_t id, const float* xy, uint32_t vertices, const float rgba[4]) override {
        auto found = targets.find(id);
        if (found == targets.end() || vertices < 3) return;
        Target& t = found->second;
        auto byte = [&](int i) { return uint32_t(std::clamp(rgba[i], 0.f, 1.f) * 255 + 0.5f); };
        const uint32_t colour = byte(3) << 24 | byte(0) << 16 | byte(1) << 8 | byte(2);
        auto edge = [](float ax, float ay, float bx, float by, float cx, float cy) {
            return (cx - ax) * (by - ay) - (cy - ay) * (bx - ax);
        };
        for (uint32_t v = 1; v + 1 < vertices; v++) {
            float x0 = (xy[0] * 0.5f + 0.5f) * t.width, y0 = (0.5f - xy[1] * 0.5f) * t.height;
            float x1 = (xy[v * 2] * 0.5f + 0.5f) * t.width, y1 = (0.5f - xy[v * 2 + 1] * 0.5f) * t.height;
            float x2 = (xy[v * 2 + 2] * 0.5f + 0.5f) * t.width, y2 = (0.5f - xy[v * 2 + 3] * 0.5f) * t.height;
            const float area = edge(x0, y0, x1, y1, x2, y2);
            if (area == 0) continue;
            for (uint32_t y = 0; y < t.height; y++) {
                for (uint32_t x = 0; x < t.width; x++) {
                    const float px = x + 0.5f, py = y + 0.5f;
                    const float w0 = edge(x1, y1, x2, y2, px, py);
                    const float w1 = edge(x2, y2, x0, y0, px, py);
                    const float w2 = edge(x0, y0, x1, y1, px, py);
                    if ((w0 >= 0 && w1 >= 0 && w2 >= 0) || (w0 <= 0 && w1 <= 0 && w2 <= 0))
                        t.pixels[size_t{y} * t.width + x] = colour;
                }
            }
        }
    }
    void Write(uint32_t id, const uint32_t* pixels) override {
        auto found = targets.find(id);
        if (found == targets.end() || !pixels) return;
        found->second.pixels.assign(pixels, pixels + found->second.pixels.size());
    }
    void Show(uint32_t id) override {
        const Target& t = targets[id];
        if (!t.pixels.empty() && show) show(t.pixels.data(), t.width, t.height);
    }
};

}  // namespace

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
    auto gpu = std::make_shared<SoftwareGraphics>();
    gpu->show = options.present;
    options.graphics = gpu;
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
