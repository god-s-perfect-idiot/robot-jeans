// Command-line front end, used to check the runner on a development machine.
#include <cstdio>
#include <fstream>
#include <iterator>

#include "runner.h"

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s guest.bin\n", argv[0]);
        return 2;
    }
    std::ifstream file(argv[1], std::ios::binary);
    std::vector<unsigned char> image{std::istreambuf_iterator<char>(file), {}};
    if (image.empty()) return 2;
    return RunBenchmarks(image, [](const std::string& s) {
        std::puts(s.c_str());
        std::fflush(stdout);
    }) ? 0 : 1;
}
