// One guest process: loads ntdll.dll and a program, runs its first thread, answers system calls.
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace rj {

struct RunResult {
    bool exited = false;   // the program called NtTerminateProcess on itself
    uint32_t status = 0;   // its exit status
    std::string reason;    // otherwise, why execution stopped
    std::map<std::string, int> calls;  // system calls made, by name
};

using Log = std::function<void(const std::string&)>;

// Files from the user's Windows image that the kernel needs before a process can start.
struct SystemFiles {
    std::vector<uint8_t> ntdll;
    std::vector<uint8_t> ansi_code_page, oem_code_page, case_table;  // .nls files
};

RunResult RunProcess(const SystemFiles& system, const std::vector<uint8_t>& program,
                     const std::string& program_name, const Log& log, bool trace);

}  // namespace rj
