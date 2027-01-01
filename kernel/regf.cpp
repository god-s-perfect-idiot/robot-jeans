#include "regf.h"

#include <cstring>

namespace rj {

std::u16string Fold(const std::u16string& name) {
    std::u16string out = name;
    for (char16_t& c : out)
        if ((c >= u'a' && c <= u'z') || (c >= 0xE0 && c <= 0xFE && c != 0xF7)) c -= 32;
    return out;
}

RegKey* RegKey::Child(const std::u16string& child, bool create) {
    const std::u16string folded = Fold(child);
    auto found = children.find(folded);
    if (found != children.end()) return found->second.get();
    if (!create) return nullptr;
    auto key = std::make_unique<RegKey>();
    key->name = child;
    key->parent = this;
    return (children[folded] = std::move(key)).get();
}

Value* RegKey::Find(const std::u16string& value) {
    const std::u16string folded = Fold(value);
    for (Value& v : values)
        if (Fold(v.name) == folded) return &v;
    return nullptr;
}

namespace {

// Hive cells are addressed relative to the first bin, 4 KB into the file.
class Hive {
public:
    explicit Hive(const std::vector<uint8_t>& file) : file_(file) {}
    uint32_t Number(size_t at, int bytes) const {
        uint32_t v = 0;
        if (at + bytes <= file_.size()) std::memcpy(&v, file_.data() + at, bytes);
        return v;
    }
    size_t Cell(uint32_t offset) const { return size_t{offset} + 0x1000 + 4; }  // past its size

    std::u16string Name(size_t at, uint32_t bytes, bool ascii) const {
        std::u16string out;
        if (at + bytes > file_.size()) return out;
        for (uint32_t i = 0; i < bytes; i += ascii ? 1 : 2)
            out += static_cast<char16_t>(ascii ? file_[at + i] : Number(at + i, 2));
        return out;
    }

    void Key(uint32_t offset, RegKey& key, int depth) const {
        const size_t nk = Cell(offset);
        if (depth > 64 || Number(nk, 2) != 0x6B6E) return;  // "nk"
        const uint32_t count = Number(nk + 0x24, 4), list = Number(nk + 0x28, 4);
        for (uint32_t i = 0; count < 0x10000 && i < count; i++)
            ReadValue(Number(Cell(list) + 4 * i, 4), key);
        if (Number(nk + 0x14, 4)) Subkeys(Number(nk + 0x1C, 4), key, depth);
    }

private:
    void Subkeys(uint32_t offset, RegKey& parent, int depth) const {
        const size_t at = Cell(offset);
        const uint32_t kind = Number(at, 2), count = Number(at + 2, 2);
        for (uint32_t i = 0; i < count; i++) {
            if (kind == 0x666C || kind == 0x686C) {  // "lf", "lh": offset and hash
                Subkey(Number(at + 4 + 8 * i, 4), parent, depth);
            } else if (kind == 0x696C) {  // "li"
                Subkey(Number(at + 4 + 4 * i, 4), parent, depth);
            } else if (kind == 0x6972 && depth < 64) {  // "ri": a list of lists
                Subkeys(Number(at + 4 + 4 * i, 4), parent, depth + 1);
            }
        }
    }
    void Subkey(uint32_t offset, RegKey& parent, int depth) const {
        const size_t nk = Cell(offset);
        const std::u16string name =
            Name(nk + 0x4C, Number(nk + 0x48, 2), Number(nk + 2, 2) & 0x20);
        if (!name.empty()) Key(offset, *parent.Child(name, true), depth + 1);
    }
    void ReadValue(uint32_t offset, RegKey& key) const {
        const size_t vk = Cell(offset);
        if (Number(vk, 2) != 0x6B76) return;  // "vk"
        Value value;
        value.name = Name(vk + 0x14, Number(vk + 2, 2), Number(vk + 0x10, 2) & 1);
        value.type = Number(vk + 0x0C, 4);
        uint32_t size = Number(vk + 4, 4);
        if (size & 0x80000000u) {  // small data lives in the offset field
            size = std::min(size & 0x7FFFFFFFu, 4u);
            Append(value.data, vk + 8, size);
        } else if (size > 16344 && Number(Cell(Number(vk + 8, 4)), 2) == 0x6264) {  // "db"
            const size_t db = Cell(Number(vk + 8, 4));
            const size_t segments = Cell(Number(db + 4, 4));
            for (uint32_t i = 0; i < Number(db + 2, 2) && value.data.size() < size; i++)
                Append(value.data, Cell(Number(segments + 4 * i, 4)),
                       std::min<uint32_t>(16344, size - value.data.size()));
        } else {
            Append(value.data, Cell(Number(vk + 8, 4)), size);
        }
        key.values.push_back(std::move(value));
    }
    void Append(std::vector<uint8_t>& out, size_t at, uint32_t size) const {
        if (at + size <= file_.size()) out.insert(out.end(), &file_[at], &file_[at] + size);
    }
    const std::vector<uint8_t>& file_;
};

}  // namespace

bool LoadHive(const std::vector<uint8_t>& file, RegKey& into) {
    if (file.size() < 0x1020 || std::memcmp(file.data(), "regf", 4)) return false;
    const Hive hive(file);
    hive.Key(hive.Number(0x24, 4), into, 0);
    return true;
}

}  // namespace rj
