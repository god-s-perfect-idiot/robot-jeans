// Files on the C: volume (read only) and sections.
#include <dirent.h>
#include <sys/mman.h>
#include <sys/stat.h>
#ifdef __linux__
#include <sys/syscall.h>
#endif
#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <random>

#include "kernel.h"

namespace rj {
namespace {


// IO_STATUS_BLOCK: status, information.
uint32_t Done(Call& c, uint32_t block, uint32_t status, uint32_t information) {
    c.Out(block, status);
    if (block) c.Out(block + 4, information);
    return status;
}

// Resolves a path to a file or device. Returns null with a status if there is nothing there.
std::shared_ptr<FileObject> Find(Call& c, const std::u16string& path, uint32_t* status) {
    std::u16string rest;
    const auto device = std::dynamic_pointer_cast<FileObject>(c.kernel.Lookup(path, &rest));
    *status = kNameNotFound;
    if (!device) return nullptr;
    auto file = std::make_shared<FileObject>(*device);
    file->name = path;
    file->position = 0;
    if (device->host.empty()) return file;  // a device such as \Device\Null
    file->path = rest.empty() ? u"\\" : rest;
    file->host = c.kernel.HostPath(rest);
    struct stat info;
    if (file->host.empty() || stat(file->host.c_str(), &info) != 0) return nullptr;
    file->directory = S_ISDIR(info.st_mode);
    return file;
}

uint32_t OpenCommon(Call& c, uint32_t handle_out, uint32_t attributes, uint32_t block,
                    uint32_t disposition) {
    uint32_t status;
    const std::u16string path = c.Path(attributes);
    // A named pipe nobody has made does not exist. The bare device still opens.
    std::u16string rest;
    const auto device = std::dynamic_pointer_cast<FileObject>(c.kernel.Lookup(path, &rest));
    if (device && device->name == u"\\Device\\NamedPipe" && rest.size() > 1) {
        if (disposition != 1 /* open */) c.kernel.pipes.insert(Fold(rest));  // a directory of pipes
        else if (!c.kernel.pipes.count(Fold(rest))) return Done(c, block, kNameNotFound, 0);
    }
    const auto file = Find(c, path, &status);
    if (!file) {
        // The volume cannot be written yet.
        return Done(c, block, disposition == 1 /* open */ ? status : kAccessDenied, 0);
    }
    if (disposition == 2 /* create */ && !file->host.empty()) return Done(c, block, kNameCollision, 0);
    if (!c.Return(handle_out, file)) return kAccessViolation;
    return Done(c, block, kSuccess, 1 /* opened */);
}

struct Info {
    int64_t time = 0;
    uint64_t size = 0;
    uint32_t attributes = 0;
};
Info Stat(const std::string& host) {
    Info info;
    struct stat s;
    if (!host.empty() && stat(host.c_str(), &s) == 0) {
        info.time = s.st_mtime * 10000000LL + 116444736000000000LL;
        info.size = S_ISDIR(s.st_mode) ? 0 : s.st_size;
        info.attributes = S_ISDIR(s.st_mode) ? 0x10 : 0x80;
    }
    return info;
}

uint32_t QueryFile(Call& c) {
    const auto file = c.As<FileObject>(c.Arg(0));
    if (!file) return kInvalidHandle;
    const uint32_t block = c.Arg(1), buffer = c.Arg(2), length = c.Arg(3), kind = c.Arg(4);
    const Info s = Stat(file->host);
    std::vector<uint8_t> out;
    auto add = [&](const auto& v) {
        const auto* p = reinterpret_cast<const uint8_t*>(&v);
        out.insert(out.end(), p, p + sizeof v);
    };
    const uint64_t allocated = (s.size + 4095) & ~4095ull;
    switch (kind) {
    case 4:  // basic
        for (int i = 0; i < 4; i++) add(s.time);
        add(uint64_t{s.attributes});
        break;
    case 5:  // standard
        add(allocated), add(s.size), add(uint32_t{1});
        add(uint32_t{file->directory ? 0x100u : 0u});
        break;
    case 14:  // position
        add(file->position);
        break;
    default:
        c.kernel.log(Format("  (file information class %u not provided)", kind));
        return Done(c, block, kInvalidInfoClass, 0);
    }
    if (length < out.size()) return Done(c, block, kInfoLengthMismatch, 0);
    c.Memory().Write(buffer, out.data(), out.size());
    return Done(c, block, kSuccess, out.size());
}

uint32_t SetFile(Call& c) {
    const auto file = c.As<FileObject>(c.Arg(0));
    if (!file) return kInvalidHandle;
    if (c.Arg(4) == 14) file->position = c.Memory().Get<uint64_t>(c.Arg(2));
    return Done(c, c.Arg(1), kSuccess, 0);
}

uint32_t Read(Call& c) {
    const auto file = c.As<FileObject>(c.Arg(0));
    if (!file) return kInvalidHandle;
    const uint32_t event = c.Arg(1), block = c.Arg(4), buffer = c.Arg(5), length = c.Arg(6),
                   offset = c.Arg(7);
    if (offset) {
        const int64_t at = c.Memory().Get<int64_t>(offset);
        if (at >= 0) file->position = at;
    }
    if (file->host.empty() || file->directory) return Done(c, block, kEndOfFile, 0);
    const auto data = c.kernel.Contents(file->host);
    if (file->position >= data->size()) return Done(c, block, kEndOfFile, 0);
    const uint32_t n = std::min<uint64_t>(length, data->size() - file->position);
    if (!c.Memory().Write(buffer, data->data() + file->position, n)) return kAccessViolation;
    file->position += n;
    if (const auto e = c.As<Event>(event)) e->set = true;
    return Done(c, block, kSuccess, n);
}

// Answers "which provider implements this algorithm" for the crypto libraries with the built-in
// one: a CRYPT_PROVIDER_REFS structure (public, from the SDK) written into the caller's buffer.
// Pointers are offsets from the start of the buffer, which bcrypt.dll rebases; ~0 means null.
// Request words: magic, 0x20000, context offset, interface (0: any), algorithm name offset (~0:
// the interface's default), provider offset, mode, flags.
uint32_t ResolveProvider(Call& c) {
    const uint32_t input = c.Arg(6), input_length = c.Arg(7), output = c.Arg(8), room = c.Arg(9);
    const uint32_t name_at = c.Memory().Get<uint32_t>(input + 16);
    uint32_t interface = c.Memory().Get<uint32_t>(input + 12);
    std::u16string algorithm;
    for (uint32_t a = name_at; name_at != ~0u && a + 1 < input_length && algorithm.size() < 64;
         a += 2) {
        const char16_t ch = c.Memory().Get<uint16_t>(input + a);
        if (!ch) break;
        algorithm += ch;
    }
    // Interfaces: cipher, hash, asymmetric, secret agreement, signature, random numbers.
    static const char16_t* const defaults[] = {u"AES", u"SHA256", u"RSA", u"DH", u"RSA_SIGN", u"RNG"};
    if (algorithm.empty() && interface >= 1 && interface <= 6) algorithm = defaults[interface - 1];
    if (!interface) {
        const std::u16string name = Fold(algorithm);
        interface = name.find(u"SHA") == 0 || name.find(u"MD") == 0 ? 2
                    : name.find(u"DSA") != std::u16string::npos || name.find(u"SIGN") != std::u16string::npos ? 5
                    : name == u"RSA" ? 3
                    : name.find(u"DH") != std::u16string::npos ? 4
                    : name == u"RNG" ? 6 : 1;
    }
    std::vector<uint8_t> out(48);
    auto word = [&](size_t at, uint32_t v) { std::memcpy(&out[at], &v, 4); };
    auto text = [&](const std::u16string& value) {
        const uint32_t at = out.size();
        const auto* bytes = reinterpret_cast<const uint8_t*>(value.c_str());
        out.insert(out.end(), bytes, bytes + value.size() * 2 + 2);
        out.resize((out.size() + 3) & ~size_t{3});
        return at;
    };
    word(0, 1);            // one provider
    word(4, 8);             // the array of pointers to providers
    word(8, 12);           // its one entry
    word(12, interface);
    word(16, text(algorithm));
    word(20, text(u"Microsoft Primitive Provider"));
    word(28, ~0u);          // no properties
    word(36, ~0u);          // no kernel-mode image
    word(32, 40);            // user-mode image: name, flags
    word(40, text(u"bcryptprimitives.dll"));
    if (room < out.size()) {
        const uint32_t needed[2] = {kBufferTooSmall, uint32_t(out.size())};
        c.Memory().Write(output, needed, sizeof needed);
        return Done(c, c.Arg(4), kBufferOverflow, sizeof needed);
    }
    if (!c.Memory().Write(output, out.data(), out.size())) return kAccessViolation;
    return Done(c, c.Arg(4), kSuccess, out.size());
}

// Matches the * and ? wildcards directory queries use.
bool Matches(const char16_t* pattern, const char16_t* name) {
    if (!*pattern) return !*name;
    if (*pattern == u'*' || *pattern == u'<')
        return Matches(pattern + 1, name) || (*name && Matches(pattern, name + 1));
    return *name && (*pattern == u'?' || *pattern == u'>' || *pattern == *name) &&
           Matches(pattern + 1, name + 1);
}

uint32_t QueryDirectory(Call& c) {
    const auto file = c.As<FileObject>(c.Arg(0));
    if (!file || !file->directory) return kInvalidHandle;
    const uint32_t block = c.Arg(4), buffer = c.Arg(5), length = c.Arg(6), kind = c.Arg(7),
                   single = c.Arg(8) & 0xFF, pattern = c.Arg(9), restart = c.Arg(10) & 0xFF;
    // Offsets of the name length and name in each FILE_*_DIRECTORY_INFORMATION layout.
    uint32_t name_at, length_at = 60;
    if (kind == 1) name_at = 64;
    else if (kind == 2) name_at = 68;
    else if (kind == 3) name_at = 94;
    else if (kind == 12) name_at = 12, length_at = 8;
    else return Done(c, block, kInvalidInfoClass, 0);
    if (restart || file->listing.empty()) {
        std::u16string wanted = pattern ? Fold(c.Text(pattern)) : u"*";
        if (wanted.empty() || wanted == u"*.*") wanted = u"*";
        file->listing.clear();
        file->listed = 0;
        if (DIR* dir = opendir(file->host.c_str())) {
            while (const dirent* e = readdir(dir)) {
                const std::u16string name = Widen(e->d_name);
                if (e->d_name[0] != '.' && Matches(wanted.c_str(), Fold(name).c_str()))
                    file->listing.push_back(name);
            }
            closedir(dir);
        }
        std::sort(file->listing.begin(), file->listing.end(),
                  [](const auto& a, const auto& b) { return Fold(a) < Fold(b); });
        if (file->listing.empty()) return Done(c, block, kNoSuchFile, 0);
    }
    if (file->listed >= file->listing.size()) return Done(c, block, kNoMoreFiles, 0);
    uint32_t used = 0, previous = 0;
    while (file->listed < file->listing.size()) {
        const std::u16string& name = file->listing[file->listed];
        const uint32_t at = (used + 7) & ~7u, size = name_at + name.size() * 2;
        if (at + size > length) break;
        std::vector<uint8_t> record(size);
        const Info s = Stat(file->host + "/" + Narrow(name));
        auto put = [&](uint32_t offset, auto v) { std::memcpy(&record[offset], &v, sizeof v); };
        if (kind != 12) {
            for (int i = 0; i < 4; i++) put(8 + 8 * i, s.time);
            put(40, s.size);
            put(48, uint64_t{(s.size + 4095) & ~4095ull});
            put(56, s.attributes);
        }
        put(length_at, uint32_t(name.size() * 2));
        std::memcpy(&record[name_at], name.data(), name.size() * 2);
        c.Memory().Write(buffer + at, record.data(), record.size());
        if (used) c.Memory().Put<uint32_t>(buffer + previous, at - previous);
        previous = at;
        used = at + size;
        file->listed++;
        if (single) break;
    }
    if (!used) return Done(c, block, kBufferTooSmall, 0);
    return Done(c, block, kSuccess, used);
}

uint32_t QueryVolume(Call& c) {
    const auto file = c.As<FileObject>(c.Arg(0));
    if (!file) return kInvalidHandle;
    const uint32_t block = c.Arg(1), buffer = c.Arg(2), length = c.Arg(3), kind = c.Arg(4);
    uint32_t out[8] = {};
    uint32_t size;
    if (kind == 4) {  // device: a fixed disk
        out[0] = 7, out[1] = 0x20000, size = 8;
    } else if (kind == 3) {  // size: 8 GB total, 4 GB free, 4 KB clusters
        out[0] = 0x200000, out[2] = 0x100000, out[4] = 8, out[5] = 512, size = 24;
    } else {
        c.kernel.log(Format("  (volume information class %u not provided)", kind));
        return Done(c, block, kInvalidInfoClass, 0);
    }
    if (length < size) return Done(c, block, kInfoLengthMismatch, 0);
    c.Memory().Write(buffer, out, size);
    return Done(c, block, kSuccess, size);
}

// ---- sections -------------------------------------------------------------------------------

uint32_t PeField(const std::vector<uint8_t>& file, uint32_t offset, int bytes = 4) {
    uint32_t v = 0;
    if (file.size() > 0x40) {
        uint32_t pe;
        std::memcpy(&pe, &file[0x3C], 4);
        if (size_t{pe} + offset + bytes <= file.size()) std::memcpy(&v, &file[pe + offset], bytes);
    }
    return v;
}

uint32_t CreateSection(Call& c) {
    const uint32_t handle_out = c.Arg(0), attributes = c.Arg(2), size_ptr = c.Arg(3),
                   protect = c.Arg(4), flags = c.Arg(5), file_handle = c.Arg(6);
    auto section = std::make_shared<Section>();
    section->protect = protect;
    const uint64_t asked = size_ptr ? c.Memory().Get<uint64_t>(size_ptr) : 0;
    const auto file = file_handle ? c.As<FileObject>(file_handle) : nullptr;
    if (file_handle && (!file || file->host.empty())) return kInvalidHandle;
    if (flags & 0x1000000) {  // SEC_IMAGE
        if (!file) return kInvalidParameter;
        section->image = c.kernel.Contents(file->host);
        if (PeField(*section->image, 0) != 0x4550) return 0xC000007B;  // invalid image format
        section->size = PeField(*section->image, 24 + 56);
        section->image_path = file->name;
    } else {
        std::shared_ptr<const std::vector<uint8_t>> data;
        if (file) data = c.kernel.Contents(file->host);
        section->size = asked ? asked : data ? data->size() : 0;
        if (!section->size || section->size > (256u << 20)) return kInvalidParameter;
        section->fd = AnonymousFile();
        if (section->fd < 0) return kNoMemory;
        const uint64_t rounded = (section->size + 0xFFFF) & ~0xFFFFull;
        if (ftruncate(section->fd, rounded) != 0) return kNoMemory;
        if (data && pwrite(section->fd, data->data(), std::min<uint64_t>(data->size(), rounded), 0) < 0)
            return kNoMemory;
    }
    const std::u16string path = c.Path(attributes);
    if (!path.empty()) {
        Ref existing;
        const uint32_t status = c.kernel.Insert(path, section, &existing);
        if (status == kNameCollision && (c.Memory().Get<uint32_t>(attributes + 12) & 0x80))
            return c.Return(handle_out, existing) ? kObjectNameExists : kAccessViolation;
        if (status != kSuccess) return status;
    }
    return c.Return(handle_out, section) ? kSuccess : kAccessViolation;
}

uint32_t OpenSection(Call& c) {
    const std::u16string path = c.Path(c.Arg(2));
    PublishCompositorNamed(c.kernel, path);
    std::u16string rest;
    const auto section = std::dynamic_pointer_cast<Section>(c.kernel.Lookup(path, &rest));
    if (!section || !rest.empty()) return kNameNotFound;
    return c.Return(c.Arg(0), section) ? kSuccess : kAccessViolation;
}

uint32_t MapView(Call& c) {
    const auto section = c.As<Section>(c.Arg(0));
    const auto target = c.As<Process>(c.Arg(1));
    if (!section || !target) return kInvalidHandle;
    const uint32_t base_ptr = c.Arg(2), offset_ptr = c.Arg(5), size_ptr = c.Arg(6),
                   protect = c.Arg(9);
    uint32_t base = c.Memory().Get<uint32_t>(base_ptr);
    uint32_t size = c.Memory().Get<uint32_t>(size_ptr);
    uint32_t status = kSuccess;
    if (section->image) {
        const std::string path = Narrow(section->image_path);
        status = c.kernel.MapImage(*target, *section->image,
                                   path.substr(path.find_last_of('\\') + 1), &base);
        if (status != kSuccess && status != kImageNotAtBase) return status;
        size = static_cast<uint32_t>(section->size + kPage - 1) & ~(kPage - 1);
    } else {
        const uint64_t offset = offset_ptr ? c.Memory().Get<uint64_t>(offset_ptr) : 0;
        if (offset >= section->size) return kInvalidParameter;
        if (!size) size = section->size - offset;
        size = (size + kPage - 1) & ~(kPage - 1);
        base = target->space.Reserve(base, size, protect, kMemMapped);
        if (!base) return kNoMemory;
        if (!target->space.MapShared(base, size, section->fd, offset, protect)) {
            target->space.Release(base, size);
            return kNoMemory;
        }
    }
    target->views[base] = section;
    return c.Out(base_ptr, base) && c.Out(size_ptr, size) ? status : kAccessViolation;
}

uint32_t UnmapView(Call& c) {
    const auto target = c.As<Process>(c.Arg(0));
    if (!target) return kInvalidHandle;
    const uint32_t address = c.Arg(1);
    if (address >= kUserTop) return kInvalidParameter;
    const uint32_t base = target->space.page(address).allocation;
    if (!base || !target->views.erase(base)) return kInvalidParameter;
    target->space.Release(base, target->space.SizeFrom(base));
    std::erase_if(target->modules, [&](const Process::Module& m) { return m.base == base; });
    return kSuccess;
}

uint32_t QuerySection(Call& c) {
    const auto section = c.As<Section>(c.Arg(0));
    if (!section) return kInvalidHandle;
    const uint32_t kind = c.Arg(1);
    if (kind == 0) {  // basic: base address, attributes, size
        const uint32_t info[4] = {0, section->image ? 0x1000000u : 0x8000000u,
                                  uint32_t(section->size), uint32_t(section->size >> 32)};
        return c.Reply(c.Arg(2), c.Arg(3), c.Arg(4), info, sizeof info);
    }
    if (kind == 2 && section->image) {  // how far the view is from its preferred address
        uint32_t delta = 0;
        for (const auto& [base, viewed] : c.process.views)
            if (viewed == section) delta = base - PeField(*section->image, 24 + 28);
        return c.Reply(c.Arg(2), c.Arg(3), c.Arg(4), &delta, sizeof delta);
    }
    if (kind != 1 || !section->image) return kInvalidInfoClass;
    const auto& f = *section->image;
    const uint32_t opt = 24;
    uint32_t info[12] = {};
    info[0] = PeField(f, opt + 28) + PeField(f, opt + 16);  // entry point
    info[2] = PeField(f, opt + 72);                         // stack reserve, commit
    info[3] = PeField(f, opt + 76);
    info[4] = PeField(f, opt + 68, 2);                      // subsystem and its version
    info[5] = PeField(f, opt + 50, 2) | PeField(f, opt + 48, 2) << 16;
    info[6] = PeField(f, opt + 40, 2) << 16 | PeField(f, opt + 42, 2);
    info[7] = PeField(f, 22, 2) | PeField(f, opt + 70, 2) << 16;
    info[8] = PeField(f, 4, 2) | 1u << 16;                  // machine; contains code
    info[10] = f.size();
    info[11] = PeField(f, opt + 64);
    return c.Reply(c.Arg(2), c.Arg(3), c.Arg(4), info, sizeof info);
}

}  // namespace

// A file with no name, to be mapped into several guest processes at once.
int AnonymousFile() {
#ifdef __linux__
    return syscall(SYS_memfd_create, "rj-section", 0);
#else
    const char* tmp = std::getenv("TMPDIR");
    std::string path = std::string(tmp ? tmp : "/tmp") + "/rj-section-XXXXXX";
    const int fd = mkstemp(path.data());
    if (fd >= 0) unlink(path.c_str());
    return fd;
#endif
}

namespace {
}  // namespace

void RegisterFileCalls(HandlerTable& t) {
    t["NtOpenFile"] = [](Call& c) { return OpenCommon(c, c.Arg(0), c.Arg(2), c.Arg(3), 1); };
    t["NtCreateFile"] = [](Call& c) {
        return OpenCommon(c, c.Arg(0), c.Arg(2), c.Arg(3), c.Arg(7));
    };
    t["NtQueryAttributesFile"] = [](Call& c) -> uint32_t {
        uint32_t status;
        const auto file = Find(c, c.Path(c.Arg(0)), &status);
        if (!file) return status;
        const Info s = Stat(file->host);
        const int64_t basic[5] = {s.time, s.time, s.time, s.time, s.attributes};
        return c.Memory().Write(c.Arg(1), basic, sizeof basic) ? kSuccess : kAccessViolation;
    };
    t["NtQueryInformationFile"] = QueryFile;
    t["NtSetInformationFile"] = SetFile;
    t["NtReadFile"] = Read;
    t["NtWriteFile"] = [](Call& c) {  // accepted and discarded
        return Done(c, c.Arg(4), kSuccess, c.Arg(6));
    };
    t["NtFlushBuffersFile"] = [](Call& c) { return Done(c, c.Arg(1), kSuccess, 0); };
    t["NtDeleteFile"] = [](Call&) { return kNameNotFound; };
    t["NtQueryDirectoryFile"] = QueryDirectory;
    t["NtQueryVolumeInformationFile"] = QueryVolume;
    // (file, event, apc, context, status block, code, input, length, output, length)
    t["NtDeviceIoControlFile"] = [](Call& c) {
        const auto file = c.As<FileObject>(c.Arg(0));
        // The kernel's random number generator, which the crypto libraries seed from.
        if (file && (file->name == u"\\Device\\KsecDD" || file->name == u"\\Device\\CNG") &&
            (c.Arg(5) == 0x390004 || c.Arg(5) == 0x390008)) {
            static std::random_device random;
            std::vector<uint8_t> bytes(std::min(c.Arg(9), 4096u));
            for (uint8_t& b : bytes) b = random();
            c.Memory().Write(c.Arg(8), bytes.data(), bytes.size());
            return Done(c, c.Arg(4), kSuccess, bytes.size());
        }
        // 0x390402 carries several requests, told apart by the second word. 0x10500 asks to be
        // told when the crypto configuration changes, which it never does. 0x20000 looks up the
        // provider of an algorithm.
        // 0x398000 registers the security authority with the crypto driver.
        const uint32_t request = c.Arg(5) == 0x390402 ? c.Memory().Get<uint32_t>(c.Arg(6) + 4) : 0;
        if (request == 0x20000) return ResolveProvider(c);
        // Registers for notices of devices arriving and leaving. None ever do.
        if (file && file->name == u"\\Device\\DeviceApi\\CMNotify" && c.Arg(5) == 0x470800) {
            const std::vector<uint8_t> zero(std::min(c.Arg(9), 4096u));
            c.Memory().Write(c.Arg(8), zero.data(), zero.size());
            return Done(c, c.Arg(4), kSuccess, zero.size());
        }
        // The device manager's list of interfaces: {size, status, bytes, pad, names}. There are no
        // devices, so the list is the one null character that ends it.
        if (file && file->name == u"\\Device\\DeviceApi\\CMApi" && c.Arg(5) == 0x470807 && c.Arg(9) >= 16) {
            std::vector<uint8_t> reply(std::min(c.Arg(9), 4096u));
            const uint32_t header[3] = {16, kSuccess, 2};
            std::memcpy(reply.data(), header, sizeof header);
            c.Memory().Write(c.Arg(8), reply.data(), reply.size());
            return Done(c, c.Arg(4), kSuccess, reply.size());
        }
        if (request == 0x10500 || c.Arg(5) == 0x398000) {
            const std::vector<uint8_t> zero(std::min(c.Arg(9), 64u));
            c.Memory().Write(c.Arg(8), zero.data(), zero.size());
            return Done(c, c.Arg(4), kSuccess, zero.size());
        }
        c.kernel.log(Format("  (device control %x on %s not provided)", c.Arg(5),
                            file ? Narrow(file->name).c_str() : "?"));
        return Done(c, c.Arg(4), kNotSupported, 0);
    };
    // A server's named pipe can be created and listened on; no client can connect yet, so the
    // listen stays pending.
    t["NtCreateNamedPipeFile"] = [](Call& c) -> uint32_t {
        auto pipe = std::make_shared<FileObject>();
        pipe->pipe = true;
        pipe->name = c.Path(c.Arg(2));
        std::u16string rest;
        if (c.kernel.Lookup(pipe->name, &rest) && rest.size() > 1) c.kernel.pipes.insert(Fold(rest));
        if (!c.Return(c.Arg(0), pipe)) return kAccessViolation;
        return Done(c, c.Arg(3), kSuccess, 2 /* created */);
    };
    t["NtFsControlFile"] = [](Call& c) {  // same argument layout
        const auto file = c.As<FileObject>(c.Arg(0));
        if (file && file->pipe) return kPending;
        return Done(c, c.Arg(4), kNotSupported, 0);
    };
    // Maps locale.nls: (base address*, default locale id*, size*).
    t["NtInitializeNlsFiles"] = [](Call& c) -> uint32_t {
        const std::string host = c.kernel.HostPath(u"\\Windows\\System32\\locale.nls");
        if (host.empty()) return kNameNotFound;
        const auto data = c.kernel.Contents(host);
        const uint32_t at = c.process.Allocate(data->size());
        c.Memory().Write(at, data->data(), data->size());
        c.Out(c.Arg(0), at);
        c.Out(c.Arg(1), 0x409);
        if (c.Arg(2)) c.Memory().Put<uint64_t>(c.Arg(2), data->size());
        return kSuccess;
    };
    t["NtCreateSection"] = CreateSection;
    t["NtOpenSection"] = OpenSection;
    t["NtMapViewOfSection"] = MapView;
    t["NtUnmapViewOfSection"] = UnmapView;
    t["NtUnmapViewOfSectionEx"] = UnmapView;  // same first two arguments
    t["NtQuerySection"] = QuerySection;
}

}  // namespace rj
