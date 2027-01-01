// Shared by the command-line and app front ends.
#pragma once
#include <chrono>

#include "kernel.h"

namespace rj {

inline bool RunAndReport(const Options& options, const Log& log) {
    const auto start = std::chrono::steady_clock::now();
    RunResult result;
    try {
        Kernel kernel(options, log);
        result = kernel.Run();
    } catch (const std::exception& e) {
        result.summary = std::string("ended: ") + e.what();
    }
    const double ms = std::chrono::duration<double, std::milli>(
                          std::chrono::steady_clock::now() - start).count();
    size_t at = 0;  // log line by line: Android truncates long messages
    while (at < result.summary.size()) {
        const size_t end = result.summary.find('\n', at);
        log(result.summary.substr(at, end - at));
        if (end == std::string::npos) break;
        at = end + 1;
    }
    log(Format("%.0f ms", ms));
    return result.ok;
}

}  // namespace rj
