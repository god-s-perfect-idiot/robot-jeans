// Shared by the command-line and app front ends.
#pragma once
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>

#include "process.h"

namespace rj {

inline std::vector<uint8_t> ReadFile(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}

// system32 is a directory holding ntdll.dll and the three .nls files, in lower or upper case.
inline bool RunAndReport(const std::string& system32, const std::string& program_path,
                         const Log& log, bool trace) {
    auto load = [&](std::string name) {
        auto data = ReadFile(system32 + "/" + name);
        if (data.empty()) {
            for (char& c : name) c = std::toupper(static_cast<unsigned char>(c));
            data = ReadFile(system32 + "/" + name);
        }
        if (data.empty()) log("missing file: " + system32 + "/" + name);
        return data;
    };
    const SystemFiles system{load("ntdll.dll"), load("c_1252.nls"), load("c_437.nls"),
                             load("l_intl.nls")};
    const auto program = ReadFile(program_path);
    if (system.ntdll.empty() || system.ansi_code_page.empty() || system.oem_code_page.empty() ||
        system.case_table.empty() || program.empty())
        return false;
    const auto start = std::chrono::steady_clock::now();
    const std::string name = program_path.substr(program_path.find_last_of('/') + 1);
    const RunResult r = RunProcess(system, program, name, log, trace);
    const double ms = std::chrono::duration<double, std::milli>(
                          std::chrono::steady_clock::now() - start).count();
    int total = 0;
    for (const auto& [call, count] : r.calls) total += count;
    char line[160];
    std::snprintf(line, sizeof line, "%d system calls (%zu different), %.0f ms", total,
                  r.calls.size(), ms);
    log(line);
    if (r.exited) {
        std::snprintf(line, sizeof line, "process exited with status 0x%08x", r.status);
        log(line);
    } else {
        log("STOPPED: " + r.reason);
    }
    return r.exited && r.status == 0;
}

}  // namespace rj
