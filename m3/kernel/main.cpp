// usage: rjrun [--trace] SYSTEM32_DIR PROGRAM.EXE
#include <cstring>

#include "report.h"

int main(int argc, char** argv) {
    const bool trace = argc > 1 && !std::strcmp(argv[1], "--trace");
    if (argc != 3 + trace) {
        std::fprintf(stderr, "usage: %s [--trace] SYSTEM32_DIR PROGRAM.EXE\n", argv[0]);
        return 2;
    }
    const auto print = [](const std::string& s) {
        std::puts(s.c_str());
        std::fflush(stdout);
    };
    return rj::RunAndReport(argv[1 + trace], argv[2 + trace], print, trace) ? 0 : 1;
}
