// The registry: an in-memory tree loaded from the image's hive files. Changes are not saved back.
#pragma once
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace rj {

// Windows names compare without regard to case. Only ASCII and Latin-1 are folded here.
std::u16string Fold(const std::u16string& name);

struct Value {
    std::u16string name;
    uint32_t type = 0;
    std::vector<uint8_t> data;
};

struct RegKey {
    std::u16string name;
    RegKey* parent = nullptr;
    std::map<std::u16string, std::unique_ptr<RegKey>> children;  // by folded name
    std::vector<Value> values;

    RegKey* Child(const std::u16string& child, bool create);
    Value* Find(const std::u16string& value);
};

// Adds the contents of a hive file under `into`. Returns false if the file is not a usable hive.
bool LoadHive(const std::vector<uint8_t>& file, RegKey& into);

}  // namespace rj
