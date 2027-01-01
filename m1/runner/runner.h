#pragma once
#include <functional>
#include <string>
#include <vector>

// Runs every kernel natively and through the translator, reporting one line at a time.
// Returns false if any translated checksum differs from the native one.
bool RunBenchmarks(const std::vector<unsigned char>& guest_image,
                   const std::function<void(const std::string&)>& line);
