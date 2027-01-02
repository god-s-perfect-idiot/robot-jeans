// usage: rjrun [--trace] [--add HOSTFILE] [--then PROGRAM] VOLUME_DIR PROGRAM
// VOLUME_DIR holds the image's C: drive; PROGRAM is a name in its Windows\System32.
#include <cstdio>
#include <cstring>

#include "report.h"

int main(int argc, char** argv) {
    rj::Options options;
    int i = 1;
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (!std::strcmp(argv[i], "--trace")) options.trace = true;
        else if (!std::strcmp(argv[i], "--then") && i + 1 < argc) options.then = argv[++i];
        else if (!std::strcmp(argv[i], "--add") && i + 1 < argc) options.overlay = argv[++i];
        else if (!std::strcmp(argv[i], "--watch") && i + 1 < argc) options.watch = argv[++i];
    }
    if (argc - i != 2) {
        std::fprintf(stderr, "usage: %s [--trace] [--add HOSTFILE] [--watch PROGRAM] [--then PROGRAM] VOLUME_DIR PROGRAM\n", argv[0]);
        return 2;
    }
    options.root = argv[i];
    options.program = argv[i + 1];
    const auto print = [](const std::string& s) {
        std::puts(s.c_str());
        std::fflush(stdout);
    };
    return rj::RunAndReport(options, print) ? 0 : 1;
}
