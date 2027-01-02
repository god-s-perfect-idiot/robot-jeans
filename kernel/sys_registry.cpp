// Registry calls, over the tree loaded from the image's hives.
#include <algorithm>

#include "kernel.h"

namespace rj {
namespace {

std::u16string KeyPath(const RegKey* key) {
    std::u16string path;
    for (; key; key = key->parent) path = u"\\" + key->name + path;
    return path;
}

uint32_t Give(Call& c, RegKey* key) {
    auto object = std::make_shared<KeyObject>();
    object->key = key;
    object->name = KeyPath(key);
    return c.Return(c.Arg(0), object) ? kSuccess : kAccessViolation;
}

uint32_t OpenKey(Call& c) {
    RegKey* key = c.kernel.FindKey(c.Path(c.Arg(2)), false);
    return key ? Give(c, key) : kNameNotFound;
}

uint32_t CreateKey(Call& c) {
    uint32_t created = 0;
    RegKey* key = c.kernel.FindKey(c.Path(c.Arg(2)), true, &created);
    if (!key) return kNameNotFound;
    c.Out(c.Arg(6), created ? 1 : 2);  // disposition: created or opened
    return Give(c, key);
}

struct Bytes : std::vector<uint8_t> {
    void Add(uint32_t v) { Add(&v, 4); }
    void Add(const void* p, size_t n) {
        const auto* b = static_cast<const uint8_t*>(p);
        insert(end(), b, b + n);
    }
    void Add(const std::u16string& s) { Add(s.data(), s.size() * 2); }
};

// The registry's rule for a short buffer: give what fits if the fixed part does.
uint32_t Answer(Call& c, uint32_t buffer, uint32_t length, uint32_t returned, const Bytes& data,
                uint32_t fixed) {
    c.Out(returned, data.size());
    if (length < fixed) return kBufferTooSmall;
    const uint32_t n = std::min<uint32_t>(length, data.size());
    if (!c.Memory().Write(buffer, data.data(), n)) return kAccessViolation;
    return n < data.size() ? kBufferOverflow : kSuccess;
}

uint32_t ValueAnswer(Call& c, const Value& v, uint32_t kind, uint32_t buffer, uint32_t length,
                     uint32_t returned) {
    Bytes out;
    uint32_t fixed;
    switch (kind) {
    case 0:  // basic
        out.Add(0u), out.Add(v.type), out.Add(v.name.size() * 2), out.Add(v.name);
        fixed = 12;
        break;
    case 1: case 3: {  // full
        const uint32_t data_at = (20 + v.name.size() * 2 + 7) & ~7u;
        out.Add(0u), out.Add(v.type), out.Add(data_at), out.Add(v.data.size());
        out.Add(v.name.size() * 2), out.Add(v.name);
        out.resize(data_at);
        out.Add(v.data.data(), v.data.size());
        fixed = 20;
        break;
    }
    case 2:  // partial
        out.Add(0u), out.Add(v.type), out.Add(v.data.size()), out.Add(v.data.data(), v.data.size());
        fixed = 12;
        break;
    case 4:  // partial, aligned
        out.Add(v.type), out.Add(v.data.size()), out.Add(v.data.data(), v.data.size());
        fixed = 8;
        break;
    default:
        return kInvalidParameter;
    }
    return Answer(c, buffer, length, returned, out, fixed);
}

uint32_t KeyAnswer(Call& c, const RegKey& key, uint32_t kind, uint32_t buffer, uint32_t length,
                   uint32_t returned) {
    uint32_t max_child = 0, max_value = 0, max_data = 0;
    for (const auto& [n, child] : key.children)
        max_child = std::max<uint32_t>(max_child, child->name.size() * 2);
    for (const Value& v : key.values) {
        max_value = std::max<uint32_t>(max_value, v.name.size() * 2);
        max_data = std::max<uint32_t>(max_data, v.data.size());
    }
    Bytes out;
    uint32_t fixed;
    const int64_t time = 0;
    switch (kind) {
    case 0:  // basic
        out.Add(&time, 8), out.Add(0u), out.Add(key.name.size() * 2), out.Add(key.name);
        fixed = 16;
        break;
    case 1:  // node
        out.Add(&time, 8), out.Add(0u), out.Add(~0u), out.Add(0u);
        out.Add(key.name.size() * 2), out.Add(key.name);
        fixed = 24;
        break;
    case 2:  // full
        out.Add(&time, 8), out.Add(0u), out.Add(~0u), out.Add(0u), out.Add(key.children.size());
        out.Add(max_child), out.Add(0u), out.Add(key.values.size()), out.Add(max_value);
        out.Add(max_data);
        fixed = 44;
        break;
    case 3: {  // name
        const std::u16string path = KeyPath(&key);
        out.Add(path.size() * 2), out.Add(path);
        fixed = 4;
        break;
    }
    case 4:  // cached
        out.Add(&time, 8), out.Add(0u), out.Add(key.children.size()), out.Add(max_child);
        out.Add(key.values.size()), out.Add(max_value), out.Add(max_data);
        out.Add(key.name.size() * 2);
        fixed = 36;
        break;
    default:
        return kInvalidParameter;
    }
    return Answer(c, buffer, length, returned, out, fixed);
}

}  // namespace

// (name, type*, data, size, needed*): a value of the licensing policy, which the image keeps in one
// registry value. That is a 20-byte header, then records of {u16 size, u16 name bytes, u16 type,
// u16 data bytes, u32 flags, u32, name, data}.
uint32_t QueryLicenseValue(Call& c) {
    const RegKey* options = c.kernel.FindKey(
        u"\\Registry\\Machine\\SYSTEM\\ControlSet001\\Control\\ProductOptions", false);
    const Value* policy = options ? const_cast<RegKey*>(options)->Find(u"ProductPolicy") : nullptr;
    if (!policy) return kNameNotFound;
    const std::u16string wanted = Fold(c.Text(c.Arg(0)));
    const std::vector<uint8_t>& blob = policy->data;
    auto half = [&](size_t at) { return uint16_t(blob[at] | blob[at + 1] << 8); };
    for (size_t at = 20; at + 16 <= blob.size();) {
        const size_t size = half(at), name = half(at + 2), type = half(at + 4), data = half(at + 6);
        if (size < 16 || at + size > blob.size() || 16 + name + data > size) break;
        std::u16string text(name / 2, 0);
        std::memcpy(text.data(), &blob[at + 16], text.size() * 2);
        if (Fold(text) == wanted) {
            c.Out(c.Arg(1), type);
            c.Out(c.Arg(4), data);
            if (c.Arg(3) < data) return kBufferTooSmall;
            return !data || c.Memory().Write(c.Arg(2), &blob[at + 16 + name], data) ? kSuccess
                                                                                    : kAccessViolation;
        }
        at += size;
    }
    return kNameNotFound;
}

void RegisterRegistryCalls(HandlerTable& t) {
    t["NtOpenKey"] = OpenKey;
    t["NtOpenKeyEx"] = OpenKey;
    t["NtCreateKey"] = CreateKey;
    t["NtQueryValueKey"] = [](Call& c) -> uint32_t {
        const auto key = c.As<KeyObject>(c.Arg(0));
        if (!key) return kInvalidHandle;
        c.kernel.last_path = KeyPath(key->key) + u"\\" + c.Text(c.Arg(1));
        const Value* value = key->key->Find(c.Text(c.Arg(1)));
        if (!value) return kNameNotFound;
        return ValueAnswer(c, *value, c.Arg(2), c.Arg(3), c.Arg(4), c.Arg(5));
    };
    t["NtEnumerateValueKey"] = [](Call& c) -> uint32_t {
        const auto key = c.As<KeyObject>(c.Arg(0));
        if (!key) return kInvalidHandle;
        if (c.Arg(1) >= key->key->values.size()) return kNoMoreEntries;
        return ValueAnswer(c, key->key->values[c.Arg(1)], c.Arg(2), c.Arg(3), c.Arg(4), c.Arg(5));
    };
    t["NtEnumerateKey"] = [](Call& c) -> uint32_t {
        const auto key = c.As<KeyObject>(c.Arg(0));
        if (!key) return kInvalidHandle;
        if (c.Arg(1) >= key->key->children.size()) return kNoMoreEntries;
        auto child = std::next(key->key->children.begin(), c.Arg(1));
        return KeyAnswer(c, *child->second, c.Arg(2), c.Arg(3), c.Arg(4), c.Arg(5));
    };
    t["NtQueryKey"] = [](Call& c) -> uint32_t {
        const auto key = c.As<KeyObject>(c.Arg(0));
        if (!key) return kInvalidHandle;
        return KeyAnswer(c, *key->key, c.Arg(1), c.Arg(2), c.Arg(3), c.Arg(4));
    };
    t["NtSetValueKey"] = [](Call& c) -> uint32_t {
        const auto key = c.As<KeyObject>(c.Arg(0));
        if (!key) return kInvalidHandle;
        Value value;
        value.name = c.Text(c.Arg(1));
        value.type = c.Arg(3);
        if (c.Arg(5) > (16u << 20)) return kInvalidParameter;
        value.data.resize(c.Arg(5));
        if (!c.Memory().Read(c.Arg(4), value.data.data(), value.data.size()))
            return kAccessViolation;
        if (Value* old = key->key->Find(value.name)) *old = value;
        else key->key->values.push_back(value);
        return kSuccess;
    };
    t["NtDeleteValueKey"] = [](Call& c) -> uint32_t {
        const auto key = c.As<KeyObject>(c.Arg(0));
        if (!key) return kInvalidHandle;
        Value* value = key->key->Find(c.Text(c.Arg(1)));
        if (!value) return kNameNotFound;
        key->key->values.erase(key->key->values.begin() + (value - key->key->values.data()));
        return kSuccess;
    };
    // A deleted key stays in memory, because handles may still point at it; it is only hidden
    // by emptying it.
    t["NtDeleteKey"] = [](Call& c) -> uint32_t {
        const auto key = c.As<KeyObject>(c.Arg(0));
        if (!key) return kInvalidHandle;
        key->key->values.clear();
        return kSuccess;
    };
    // Changes are not watched: the request stays pending.
    t["NtNotifyChangeKey"] = [](Call&) { return kPending; };
    t["NtNotifyChangeMultipleKeys"] = t["NtNotifyChangeKey"];
    // (key, entries {name*, length, offset, type}, count, buffer, buffer length*, needed*)
    t["NtQueryMultipleValueKey"] = [](Call& c) -> uint32_t {
        const auto key = c.As<KeyObject>(c.Arg(0));
        if (!key) return kInvalidHandle;
        const uint32_t entries = c.Arg(1), count = c.Arg(2), buffer = c.Arg(3);
        const uint32_t room = c.Memory().Get<uint32_t>(c.Arg(4));
        uint32_t used = 0;
        for (uint32_t i = 0; i < count && i < 256; i++) {
            const uint32_t e = entries + 16 * i;
            const Value* v = key->key->Find(c.Text(c.Memory().Get<uint32_t>(e)));
            if (!v) return kNameNotFound;
            used = (used + 3) & ~3u;
            const uint32_t words[3] = {uint32_t(v->data.size()), used, v->type};
            c.Memory().Write(e + 4, words, sizeof words);
            if (used + v->data.size() <= room)
                c.Memory().Write(buffer + used, v->data.data(), v->data.size());
            used += v->data.size();
        }
        c.Out(c.Arg(4), std::min(used, room));
        c.Out(c.Arg(5), used);
        return used <= room ? kSuccess : kBufferOverflow;
    };
    // No licensing policy is loaded, so every value is absent.
    t["NtQueryLicenseValue"] = QueryLicenseValue;
    t["NtFlushKey"] = [](Call&) { return kSuccess; };
    t["NtSetInformationKey"] = [](Call&) { return kSuccess; };
}

}  // namespace rj
