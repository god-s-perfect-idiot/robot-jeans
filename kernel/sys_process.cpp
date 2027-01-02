// Processes and threads: what exists before a program's first instruction, and the calls that
// create, query and end them.
#include <algorithm>
#include <stdexcept>

#include "kernel.h"

namespace rj {
namespace {

template <typename T> T At(const std::vector<uint8_t>& d, size_t offset) {
    if (offset + sizeof(T) > d.size()) throw std::runtime_error("damaged program file");
    T value;
    std::memcpy(&value, d.data() + offset, sizeof value);
    return value;
}

// ntdll keeps a table of every image's unwind data. The real kernel fills in the first entry, for
// ntdll itself. The table is not exported; on disk it reads {count 1, capacity 512, 0, 0} followed
// by the empty entry.
void RegisterUnwindTable(AddressSpace& space, const Image& ntdll, uint32_t table, uint32_t size) {
    const uint32_t shape[8] = {1, 512, 0, 0, 0, 0, 0, 0};
    uint32_t found = 0;
    for (uint32_t a = ntdll.base; a + sizeof shape <= ntdll.base + ntdll.size; a += 4) {
        uint32_t words[8];
        if (!space.Read(a, words, sizeof words) || std::memcmp(words, shape, sizeof words)) continue;
        if (found) throw std::runtime_error("ntdll's unwind table is ambiguous");
        found = a;
    }
    if (!found) throw std::runtime_error("ntdll's unwind table was not found");
    const uint32_t entry[4] = {table, ntdll.base, ntdll.size, size};
    space.Write(found + 16, entry, sizeof entry);
}

}  // namespace

std::map<std::string, uint32_t> Exports(AddressSpace& space, uint32_t base, uint32_t e) {
    std::map<std::string, uint32_t> out;
    const uint32_t names = space.Get<uint32_t>(e + 24);
    for (uint32_t i = 0; i < names; i++) {
        const uint32_t text = base + space.Get<uint32_t>(base + space.Get<uint32_t>(e + 32) + 4 * i);
        const uint16_t index = space.Get<uint16_t>(base + space.Get<uint32_t>(e + 36) + 2 * i);
        std::string name;
        for (uint32_t a = text; char ch = space.Get<char>(a); a++) name += ch;
        out[name] = base + space.Get<uint32_t>(base + space.Get<uint32_t>(e + 28) + 4 * index);
    }
    return out;
}

// Maps a PE image. If its preferred address is taken it goes elsewhere and the caller is told;
// ntdll's loader then applies the relocations itself.
uint32_t Kernel::MapImage(Process& process, const std::vector<uint8_t>& file,
                          const std::string& name, uint32_t* base) {
    const uint32_t pe = At<uint32_t>(file, 0x3C);
    if (At<uint32_t>(file, pe) != 0x4550) throw std::runtime_error("not a program: " + name);
    const uint32_t opt = pe + 24, preferred = At<uint32_t>(file, opt + 28),
                   size = At<uint32_t>(file, opt + 56), headers = At<uint32_t>(file, opt + 60);
    AddressSpace& space = process.space;
    uint32_t at = space.Reserve(*base ? *base : preferred, size, kExecuteRead, kMemImage);
    if (!at) at = space.Reserve(0, size, kExecuteRead, kMemImage);
    if (!at || !space.Commit(at, size, kExecuteRead)) return kNoMemory;
    if (headers > file.size() || !space.Write(at, file.data(), headers))
        throw std::runtime_error("damaged program file: " + name);
    const uint32_t sections = At<uint16_t>(file, pe + 6);
    uint32_t section = opt + At<uint16_t>(file, pe + 20);
    for (uint32_t i = 0; i < sections; i++, section += 40) {
        const uint32_t virtual_size = At<uint32_t>(file, section + 8);
        const uint32_t rva = At<uint32_t>(file, section + 12);
        uint32_t bytes = At<uint32_t>(file, section + 16);
        const uint32_t raw = At<uint32_t>(file, section + 20);
        if (virtual_size && bytes > virtual_size) bytes = virtual_size;
        if (uint64_t{raw} + bytes > file.size() ||
            (bytes && !space.Write(at + rva, file.data() + raw, bytes)))
            throw std::runtime_error("damaged section in " + name);
    }
    process.modules.push_back({at, size, name});
    *base = at;
    return at == preferred ? kSuccess : kImageNotAtBase;
}

std::shared_ptr<Process> Kernel::CreateProcess(const std::u16string& image_path, uint32_t parent,
                                               uint32_t* status) {
    std::u16string rest;
    const auto volume = std::dynamic_pointer_cast<FileObject>(Lookup(image_path, &rest));
    const std::string host = volume && !volume->host.empty() ? HostPath(rest) : std::string();
    *status = kNameNotFound;
    if (host.empty()) return nullptr;
    const auto file = Contents(host);

    auto p = std::make_shared<Process>(*this);
    p->id = next_id_ += 4;
    p->parent_id = parent;
    p->image_path = u"\\Device\\HarddiskVolume1" + rest;
    const std::string full = Narrow(rest);
    p->image_name = full.substr(full.find_last_of('\\') + 1);

    AddressSpace& space = p->space;
    if (!space.Reserve(kSharedData, kPage, 2, kMemPrivate) || !space.Commit(kSharedData, kPage, 2))
        throw std::runtime_error("cannot map shared user data");
    auto wide = [&](uint32_t at, const std::u16string& text) {
        space.Write(at, text.c_str(), (text.size() + 1) * 2);
    };
    wide(kSharedData + 0x30, u"C:\\Windows");
    space.Put<uint32_t>(kSharedData + 0x264, 1);  // product type: workstation
    space.Put<uint32_t>(kSharedData + 0x26C, 6);
    space.Put<uint32_t>(kSharedData + 0x270, 3);
    space.Put<int64_t>(kSharedData + 0x300, 10000000);     // performance counter ticks per second
    space.Put<uint32_t>(kSharedData + 0x330, 0x5A17C0DE);  // pointer-obfuscation cookie

    uint32_t ntdll_base = 0, image_base = 0;
    MapImage(*p, *ntdll_file_, "ntdll.dll", &ntdll_base);
    *status = MapImage(*p, *file, p->image_name, &image_base);
    if (*status != kSuccess && *status != kImageNotAtBase) return nullptr;
    auto directory = [&](const std::vector<uint8_t>& image, int index, uint32_t base) {
        const uint32_t pe = At<uint32_t>(image, 0x3C);
        const uint32_t rva = At<uint32_t>(image, pe + 24 + 96 + 8 * index);
        return std::pair{rva ? base + rva : 0, At<uint32_t>(image, pe + 24 + 96 + 8 * index + 4)};
    };
    const uint32_t pe = At<uint32_t>(*ntdll_file_, 0x3C);
    ntdll_.base = ntdll_base;
    ntdll_.size = At<uint32_t>(*ntdll_file_, pe + 24 + 56);
    if (ntdll_.exports.empty())
        ntdll_.exports = Exports(space, ntdll_base, directory(*ntdll_file_, 0, ntdll_base).first);
    const auto unwind = directory(*ntdll_file_, 3, ntdll_base);
    RegisterUnwindTable(space, ntdll_, unwind.first, unwind.second);

    p->peb = p->Allocate(kPage);
    space.Put<uint32_t>(p->peb + 0x08, image_base);
    space.Put<uint32_t>(p->peb + 0x64, 1);  // processors
    space.Put<int64_t>(p->peb + 0x70, -25920000000000LL);  // critical section timeout
    space.Put<uint32_t>(p->peb + 0x78, 0x100000);  // heap reserve and commit
    space.Put<uint32_t>(p->peb + 0x7C, 0x2000);
    space.Put<uint32_t>(p->peb + 0x80, 0x10000);   // heap decommit thresholds
    space.Put<uint32_t>(p->peb + 0x84, 0x1000);
    space.Put<uint32_t>(p->peb + 0x8C, 16);        // maximum heaps
    space.Put<uint32_t>(p->peb + 0x90, p->peb + 0x800);
    space.Put<uint32_t>(p->peb + 0xA4, 6);
    space.Put<uint32_t>(p->peb + 0xA8, 3);
    space.Put<uint16_t>(p->peb + 0xAC, 9651);
    space.Put<uint32_t>(p->peb + 0xB0, 2);
    const uint32_t file_pe = At<uint32_t>(*file, 0x3C);
    space.Put<uint32_t>(p->peb + 0xB4, At<uint16_t>(*file, file_pe + 24 + 68));
    // Character set tables, which the real kernel maps into every process.
    const char16_t* tables[] = {u"c_1252.nls", u"c_437.nls", u"l_intl.nls"};
    for (int i = 0; i < 3; i++) {
        const auto data = Contents(HostPath(std::u16string(u"\\Windows\\System32\\") + tables[i]));
        if (data->empty()) throw std::runtime_error("a code page table is missing");
        const uint32_t at = p->Allocate(data->size());
        space.Write(at, data->data(), data->size());
        space.Put<uint32_t>(p->peb + 0x58 + 4 * i, at);
    }
    // The API set map, which turns names like api-ms-win-core-... into real DLLs. It is the
    // ".apiset" section of apisetschema.dll.
    const auto schema = Contents(HostPath(u"\\Windows\\System32\\apisetschema.dll"));
    if (schema->empty()) throw std::runtime_error("apisetschema.dll is missing");
    const uint32_t schema_pe = At<uint32_t>(*schema, 0x3C);
    uint32_t section = schema_pe + 24 + At<uint16_t>(*schema, schema_pe + 20);
    for (uint32_t i = 0; i < At<uint16_t>(*schema, schema_pe + 6); i++, section += 40) {
        if (std::memcmp(&schema->at(section), ".apiset", 8)) continue;
        const uint32_t size = At<uint32_t>(*schema, section + 8);
        const uint32_t raw = At<uint32_t>(*schema, section + 20);
        if (uint64_t{raw} + size > schema->size()) throw std::runtime_error("damaged API set map");
        const uint32_t at = p->Allocate(size);
        space.Write(at, schema->data() + raw, size);
        space.Put<uint32_t>(p->peb + 0x38, at);
    }
    processes.push_back(p);
    events.push_back(Format("process %u: %s", p->id, p->image_name.c_str()));
    log(events.back());
    return p;
}

uint32_t Kernel::EntryPoint(const Process& p) {
    const uint32_t base = p.space.Get<uint32_t>(p.peb + 8);
    const uint32_t pe = base + p.space.Get<uint32_t>(base + 0x3C);
    return base + p.space.Get<uint32_t>(pe + 24 + 16);
}

// Process parameters for the first process, which nothing else creates.
void Kernel::InitParameters(Process& p, const std::u16string& command_line) {
    AddressSpace& space = p.space;
    const uint32_t params = p.Allocate(kGranularity);
    uint32_t text = params + 0x400;
    auto string = [&](uint32_t offset, const std::u16string& value) {
        const uint32_t bytes = value.size() * 2;
        space.Write(text, value.c_str(), bytes + 2);
        space.Put<uint16_t>(params + offset, bytes);
        space.Put<uint16_t>(params + offset + 2, bytes + 2);
        space.Put<uint32_t>(params + offset + 4, text);
        text += bytes + 2;
    };
    // The first process is named in the native form, as the real kernel does.
    const std::u16string path = u"\\SystemRoot\\System32\\" + Widen(p.image_name);
    space.Put<uint32_t>(params + 0x08, 1);  // pointers are already absolute
    string(0x24, u"C:\\Windows\\");
    string(0x30, u"C:\\Windows\\System32");
    string(0x38, path);
    string(0x40, command_line.empty() ? path : command_line);
    // The block must cover its strings: ntdll copies it whole and moves the pointers.
    const uint32_t used = (text - params + 7) & ~7u;
    space.Put<uint32_t>(params + 0x00, used);
    space.Put<uint32_t>(params + 0x04, used);
    const std::u16string environment(
        u"Path=C:\\Windows\\System32\0SystemDrive=C:\0SystemRoot=C:\\Windows\0", 66);
    const uint32_t env = params + 0x8000;
    space.Write(env, environment.data(), environment.size() * 2);
    space.Put<uint32_t>(params + 0x48, env);
    space.Put<uint32_t>(params + 0x290, environment.size() * 2 + 2);
    space.Put<uint32_t>(p.peb + 0x10, params);
}

// A new thread starts in LdrInitializeThunk, which finishes by "continuing" into a context that
// calls RtlUserThreadStart(start, argument).
std::shared_ptr<Thread> Kernel::CreateThread(Process& p, uint32_t start, uint32_t argument,
                                             uint32_t stack_size, bool suspended) {
    auto t = std::make_shared<Thread>();
    t->process = &p;
    t->id = next_id_ += 4;
    t->suspend = suspended;
    AddressSpace& space = p.space;
    const uint32_t size = (std::max(stack_size, 1u << 20) + 0xFFFF) & ~0xFFFFu;
    const uint32_t stack = p.Allocate(size), top = stack + size;
    t->teb = p.Allocate(2 * kPage);
    space.Put<uint32_t>(t->teb + 0x00, 0xFFFFFFFF);  // end of exception chain
    space.Put<uint32_t>(t->teb + 0x04, top);
    space.Put<uint32_t>(t->teb + 0x08, stack);
    space.Put<uint32_t>(t->teb + 0x18, t->teb);
    space.Put<uint32_t>(t->teb + 0x20, p.id);
    space.Put<uint32_t>(t->teb + 0x24, t->id);
    space.Put<uint32_t>(t->teb + 0x30, p.peb);
    space.Put<uint32_t>(t->teb + 0xE0C, stack);

    const uint32_t context = (top - 0x400) & ~15u;
    space.Put<uint32_t>(context + 0x00, 0x200007);  // CONTEXT_ARM: control, integer, floating
    space.Put<uint32_t>(context + 0x04, start);
    space.Put<uint32_t>(context + 0x08, argument);
    space.Put<uint32_t>(context + 0x38, top - 16);
    space.Put<uint32_t>(context + 0x40, ntdll_.exports.at("RtlUserThreadStart") & ~1u);
    space.Put<uint32_t>(context + 0x44, 0x30);

    // ntdll is at the same address in every process here.
    t->context.regs[0] = context;
    t->context.regs[1] = ntdll_.base;
    t->context.regs[13] = context - 16;
    t->context.regs[15] = ntdll_.exports.at("LdrInitializeThunk") & ~1u;
    p.threads.push_back(t);
    return t;
}

void Kernel::EndThread(Thread& t, uint32_t status) {
    t.ended = true;
    t.exit_status = status;
    t.wait = nullptr;
    Process& p = *t.process;
    for (const auto& other : p.threads)
        if (!other->ended) return;
    EndProcess(p, status);
}

void Kernel::EndProcess(Process& p, uint32_t status) {
    if (p.ended) return;
    p.ended = true;
    p.exit_status = status;
    for (const auto& t : p.threads) t->ended = true, t->wait = nullptr;
    p.handles.clear();
    events.push_back(Format("process %u: %s exited with %08x", p.id, p.image_name.c_str(), status));
    log(events.back());
}

namespace {

// NtCreateUserProcess(process*, thread*, access, access, attributes, attributes, process flags,
// thread flags, parameters, create info, attribute list)
uint32_t CreateUserProcess(Call& c) {
    const uint32_t thread_flags = c.Arg(7), source = c.Arg(8), list = c.Arg(10);
    AddressSpace& mine = c.Memory();
    std::u16string path;
    const uint32_t count = list ? (mine.Get<uint32_t>(list) - 4) / 16 : 0;
    for (uint32_t i = 0; i < count && i < 32; i++) {
        const uint32_t a = list + 4 + 16 * i;
        if (mine.Get<uint32_t>(a) == 0x20005) {  // image name
            path.resize(mine.Get<uint32_t>(a + 4) / 2);
            mine.Read(mine.Get<uint32_t>(a + 8), path.data(), path.size() * 2);
        }
    }
    uint32_t status;
    c.kernel.last_path = path;  // for the trace
    auto p = c.kernel.CreateProcess(path, c.process.id, &status);
    if (!p) return status;
    p->session = c.process.session;
    // "Inherit handles": the child gets the same handles at the same values. Which ones were
    // marked inheritable is not tracked, so it gets all of them.
    if (c.Arg(6) & 4) {
        p->handles = c.process.handles;
        p->next_handle = c.process.next_handle;
    }

    // Copy the caller's parameter block, moving its pointers, then the environment.
    const uint32_t length = mine.Get<uint32_t>(source + 4);
    if (length < 0x298 || length > (1u << 20)) return kInvalidParameter;
    std::vector<uint8_t> block(length);
    if (!mine.Read(source, block.data(), length)) return kAccessViolation;
    const uint32_t params = p->Allocate(length);
    p->space.Write(params, block.data(), length);
    const bool absolute = mine.Get<uint32_t>(source + 8) & 1;
    // UNICODE_STRING buffers: current directory, DLL path, image path, command line, titles.
    for (uint32_t offset : {0x28u, 0x34u, 0x3Cu, 0x44u, 0x74u, 0x7Cu, 0x84u, 0x8Cu}) {
        const uint32_t value = p->space.Get<uint32_t>(params + offset);
        const uint32_t relative = absolute ? value - source : value;
        if (value && relative < length) p->space.Put<uint32_t>(params + offset, params + relative);
    }
    p->space.Put<uint32_t>(params + 8, 1);
    const uint32_t environment = mine.Get<uint32_t>(source + 0x48);
    const uint32_t env_size = mine.Get<uint32_t>(source + 0x290);
    if (environment && env_size < (1u << 20)) {
        std::vector<uint8_t> env(env_size + 4);
        mine.Read(environment, env.data(), env_size);
        const uint32_t at = p->Allocate(env.size());
        p->space.Write(at, env.data(), env.size());
        p->space.Put<uint32_t>(params + 0x48, at);
    }
    p->space.Put<uint32_t>(p->peb + 0x10, params);
    std::u16string command(p->space.Get<uint16_t>(params + 0x40) / 2, 0);
    p->space.Read(p->space.Get<uint32_t>(params + 0x44), command.data(), command.size() * 2);
    c.kernel.events.push_back("  command line: " + Narrow(command));
    c.kernel.log(c.kernel.events.back());

    const uint32_t entry = Kernel::EntryPoint(*p);
    auto t = c.kernel.CreateThread(*p, entry, p->peb, 0, thread_flags & 1);

    for (uint32_t i = 0; i < count && i < 32; i++) {
        const uint32_t a = list + 4 + 16 * i, kind = mine.Get<uint32_t>(a),
                       size = mine.Get<uint32_t>(a + 4), value = mine.Get<uint32_t>(a + 8);
        if (kind == 0x10003) {  // client id
            mine.Put<uint32_t>(value, p->id);
            mine.Put<uint32_t>(value + 4, t->id);
        } else if (kind == 0x10004) {  // TEB address
            mine.Put<uint32_t>(value, t->teb);
        } else if (kind == 6 && size >= 0x30) {  // image information
            uint32_t info[12] = {entry, 0, 1u << 20, 0x1000,
                                 p->space.Get<uint32_t>(p->peb + 0xB4), 6u << 16 | 3};
            info[8] = 0x1C4 | 1u << 16;
            mine.Write(value, info, sizeof info);
        }
    }
    // PS_CREATE_INFO: on success the kernel reports flags, handles to the image's file and
    // section, and where the parameters and PEB landed. Callers read it all back.
    if (const uint32_t info = c.Arg(9); info && mine.Get<uint32_t>(info) >= 0x44) {
        auto file = std::make_shared<FileObject>();
        std::u16string rest;
        if (const auto volume = std::dynamic_pointer_cast<FileObject>(c.kernel.Lookup(path, &rest)))
            file->host = c.kernel.HostPath(rest);
        file->name = p->image_path;
        auto section = std::make_shared<Section>();
        section->image = c.kernel.Contents(file->host);
        section->image_path = p->image_path;
        section->size = p->modules.size() > 1 ? p->modules[1].size : 0;
        uint32_t success[15] = {};
        success[1] = c.process.AddHandle(file);
        success[2] = c.process.AddHandle(section);
        success[4] = p->space.Get<uint32_t>(p->peb + 0x10);  // parameters
        success[7] = p->space.Get<uint32_t>(params + 8);     // their flags
        success[8] = p->peb;
        mine.Put<uint32_t>(info + 4, 6);  // PsCreateSuccess
        mine.Write(info + 8, success, 0x44 - 8);
    }
    c.Return(c.Arg(0), p);
    c.Return(c.Arg(1), t);
    return kSuccess;
}

// NtCreateThreadEx(thread*, access, attributes, process, start, argument, flags, zero bits,
// stack commit, stack reserve, attribute list)
uint32_t CreateThreadEx(Call& c) {
    const auto p = c.As<Process>(c.Arg(3));
    if (!p) return kInvalidHandle;
    auto t = c.kernel.CreateThread(*p, c.Arg(4), c.Arg(5), c.Arg(9), c.Arg(6) & 1);
    const uint32_t list = c.Arg(10);
    const uint32_t count = list ? (c.Memory().Get<uint32_t>(list) - 4) / 16 : 0;
    for (uint32_t i = 0; i < count && i < 32; i++) {
        const uint32_t a = list + 4 + 16 * i, kind = c.Memory().Get<uint32_t>(a),
                       value = c.Memory().Get<uint32_t>(a + 8);
        if (kind == 0x10003) {
            c.Memory().Put<uint32_t>(value, p->id);
            c.Memory().Put<uint32_t>(value + 4, t->id);
        } else if (kind == 0x10004) {
            c.Memory().Put<uint32_t>(value, t->teb);
        }
    }
    return c.Return(c.Arg(0), t) ? kSuccess : kAccessViolation;
}

uint32_t QueryProcess(Call& c) {
    const auto p = c.As<Process>(c.Arg(0));
    if (!p) return kInvalidHandle;
    const uint32_t kind = c.Arg(1), buffer = c.Arg(2), length = c.Arg(3), returned = c.Arg(4);
    uint32_t value = 0;
    auto word = [&] { return c.Reply(buffer, length, returned, &value, sizeof value); };
    switch (kind) {
    case 0: {  // basic
        const uint32_t info[6] = {p->ended ? p->exit_status : kPending, p->peb, 1, 8, p->id,
                                  p->parent_id};
        if (length == 32) {  // the extended form: size, the same six words, flags
            uint32_t extended[8] = {32, info[0], info[1], info[2], info[3], info[4], info[5], 0};
            return c.Reply(buffer, length, returned, extended, sizeof extended);
        }
        return c.Reply(buffer, length, returned, info, sizeof info);
    }
    case 1: {  // quota limits: pools, working set, page file, time
        const uint32_t info[8] = {0x100000, 0x100000, 0x32000, 0x159000, ~0u, 0, ~0u, 0x7FFFFFFF};
        return c.Reply(buffer, length, returned, info, sizeof info);
    }
    case 2: {  // I/O counters: six 64-bit counts
        const uint64_t info[6] = {};
        return c.Reply(buffer, length, returned, info, sizeof info);
    }
    case 3: {  // memory counters
        uint32_t info[11] = {};
        info[0] = info[1] = 64u << 20;  // peak and current address space
        info[3] = info[4] = 8u << 20;   // peak and current working set
        return c.Reply(buffer, length, returned, info, std::min<uint32_t>(length, sizeof info));
    }
    case 52: {  // mitigation policy: the input names the policy; none is on
        const uint32_t info[2] = {c.Memory().Get<uint32_t>(buffer), 0};
        return c.Reply(buffer, length, returned, info, sizeof info);
    }
    case 4: {  // times: created, exited, kernel, user
        const int64_t times[4] = {p->threads.empty() ? SystemTime() : p->threads[0]->created, 0, 0, 0};
        return c.Reply(buffer, length, returned, times, sizeof times);
    }
    case 7: case 26: case 30: case 31:  // debugger, WoW64, debug object, debug flags
        value = kind == 31;
        return word();
    case 12:  // default hard error mode
        value = 1;
        return word();
    case 23: {  // device map: C: is a fixed disk
        uint8_t info[36] = {};
        info[0] = 4;
        info[4 + 2] = 3;
        return c.Reply(buffer, length, returned, info, sizeof info);
    }
    case 49:  // owner: the creating process, which is who may register it with csrss
        value = p->parent_id;
        return word();
    case 28:  // per-user device maps: off
        return word();
    case 24:  // session
        value = p->session;
        return word();
    case 27: case 43: {  // image file name, as a UNICODE_STRING followed by its text
        const uint32_t bytes = p->image_path.size() * 2, size = 8 + bytes + 2;
        c.Out(returned, size);
        if (length < size) return kInfoLengthMismatch;
        c.Memory().Put<uint16_t>(buffer, bytes);
        c.Memory().Put<uint16_t>(buffer + 2, bytes + 2);
        c.Memory().Put<uint32_t>(buffer + 4, buffer + 8);
        c.Memory().Write(buffer + 8, p->image_path.c_str(), bytes + 2);
        return kSuccess;
    }
    case 36:  // cookie
        value = 0x2B992DDF;
        return word();
    case 37: {  // image information
        uint32_t info[12] = {};
        info[4] = p->space.Get<uint32_t>(p->peb + 0xB4);
        info[8] = 0x1C4 | 1u << 16;
        return c.Reply(buffer, length, returned, info, sizeof info);
    }
    default:
        c.kernel.log(Format("  (process information class %u not provided)", kind));
        return kInvalidInfoClass;
    }
}

uint32_t QueryThread(Call& c) {
    const auto t = c.As<Thread>(c.Arg(0));
    if (!t) return kInvalidHandle;
    const uint32_t kind = c.Arg(1), buffer = c.Arg(2), length = c.Arg(3), returned = c.Arg(4);
    uint32_t value = 0;
    if (kind == 0) {  // basic: status, TEB, client id, affinity, priorities
        const uint32_t info[7] = {t->ended ? t->exit_status : kPending, t->teb, t->process->id,
                                  t->id, 1, 8, 0};
        return c.Reply(buffer, length, returned, info, sizeof info);
    }
    if (kind == 1) {  // times: created, exited, kernel, user
        const int64_t times[4] = {t->created, 0, 0, 0};
        return c.Reply(buffer, length, returned, times, sizeof times);
    }
    if (kind == 20) {  // has it terminated
        value = t->ended;
        return c.Reply(buffer, length, returned, &value, sizeof value);
    }
    if (kind == 12 || kind == 16 || kind == 17) {  // last thread, I/O pending, hidden
        if (kind == 12) {
            const auto& all = t->process->threads;
            value = std::count_if(all.begin(), all.end(), [](const auto& x) { return !x->ended; }) == 1;
        }
        return c.Reply(buffer, length, returned, &value, sizeof value);
    }
    c.kernel.log(Format("  (thread information class %u not provided)", kind));
    return kInvalidInfoClass;
}

uint32_t Continue(Call& c) {
    const uint32_t at = c.Arg(0);
    if (!c.Memory().Committed(at, 0x48)) return kAccessViolation;
    auto& regs = c.thread.context.regs;
    for (int i = 0; i < 13; i++) regs[i] = c.Memory().Get<uint32_t>(at + 4 + 4 * i);
    for (int i = 0; i < 3; i++) regs[13 + i] = c.Memory().Get<uint32_t>(at + 0x38 + 4 * i);
    c.thread.context.cpsr = c.Memory().Get<uint32_t>(at + 0x44) | 0x30;
    regs[15] &= ~1u;
    return kSuccess;
}

// A new token, carrying over the groups of the one it is made from.
uint32_t OpenToken(Call& c, uint32_t handle_out, const std::shared_ptr<Token>& source = nullptr) {
    auto token = std::make_shared<Token>();
    if (source) token->groups = source->groups;
    return c.Return(handle_out, token) ? kSuccess : kAccessViolation;
}

// NtCreateToken and NtCreateTokenEx(handle*, access, attributes, type, logon id*, expiry*, user,
// groups, ...): the security authority builds tokens, and their groups matter to its callers.
uint32_t CreateToken(Call& c) {
    auto token = std::make_shared<Token>();
    const uint32_t list = c.Arg(7);
    const uint32_t count = list ? std::min(c.Memory().Get<uint32_t>(list), 256u) : 0;
    for (uint32_t i = 0; i < count; i++) {
        const uint32_t sid = c.Memory().Get<uint32_t>(list + 4 + 8 * i);
        const uint32_t parts = c.Memory().Get<uint8_t>(sid + 1);
        Token::Group group{std::vector<uint8_t>(8 + 4 * std::min(parts, 15u)),
                           c.Memory().Get<uint32_t>(list + 8 + 8 * i)};
        if (!c.Memory().Read(sid, group.sid.data(), group.sid.size())) return kAccessViolation;
        token->groups.push_back(std::move(group));
    }
    return c.Return(c.Arg(0), token) ? kSuccess : kAccessViolation;
}

std::vector<Token::Group> Groups(const std::shared_ptr<Token>& token) {
    // Everyone, Administrators and a logon session identifier.
    const Token::Group logon = {{1, 3, 0, 0, 0, 0, 0, 5, 5, 0, 0, 0, 0, 0, 0, 0, 0xE7, 3, 0, 0}, 0xC0000007};
    if (!token || token->groups.empty())
        return {{{1, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0}, 7},
                {{1, 2, 0, 0, 0, 0, 0, 5, 32, 0, 0, 0, 0x20, 2, 0, 0}, 15},
                logon};
    std::vector<Token::Group> list = token->groups;
    if (std::none_of(list.begin(), list.end(),
                     [](const auto& g) { return (g.attributes & 0xC0000000) == 0xC0000000; }))
        list.push_back(logon);
    return list;
}

// A token that says: the local system account, not elevated-limited, session 0.
uint32_t QueryToken(Call& c) {
    // -4, -5 and -6 stand for the process, thread and effective tokens.
    if (!(c.Arg(0) >= 0xFFFFFFFA && c.Arg(0) <= 0xFFFFFFFC) && !c.As<Token>(c.Arg(0)))
        return kInvalidHandle;
    const uint32_t kind = c.Arg(1), buffer = c.Arg(2), length = c.Arg(3), returned = c.Arg(4);
    const uint8_t system_sid[12] = {1, 1, 0, 0, 0, 0, 0, 5, 18, 0, 0, 0};
    if (kind == 1 || kind == 4 || kind == 5) {  // user, owner, primary group
        const uint32_t header = kind == 1 ? 8 : 4, size = header + sizeof system_sid;
        c.Out(returned, size);
        if (length < size) return kBufferTooSmall;
        c.Memory().Put<uint32_t>(buffer, buffer + header);
        if (kind == 1) c.Memory().Put<uint32_t>(buffer + 4, 0);
        c.Memory().Write(buffer + header, system_sid, sizeof system_sid);
        return kSuccess;
    }
    if (kind == 10) {  // statistics
        uint32_t info[14] = {};
        info[2] = 999;  // authentication id of the system logon
        info[6] = 1;    // primary token
        return c.Reply(buffer, length, returned, info, sizeof info);
    }
    if (kind == 3) {  // privileges: a count, then {identifier, attributes}
        std::vector<uint32_t> list = {0};
        for (uint32_t privilege = 2; privilege <= 34; privilege++, list[0]++)
            list.insert(list.end(), {privilege, 0, 3});  // enabled by default
        const uint32_t size = list.size() * 4;
        c.Out(returned, size);
        if (length < size) return kBufferTooSmall;
        return c.Memory().Write(buffer, list.data(), size) ? kSuccess : kAccessViolation;
    }
    if (kind == 2) {  // groups: a count, {identifier*, attributes} for each, then the identifiers
        const auto groups = Groups(c.As<Token>(c.Arg(0)));
        uint32_t size = 4 + 8 * groups.size(), at = size;
        for (const auto& g : groups) size += g.sid.size();
        c.Out(returned, size);
        if (length < size) return kBufferTooSmall;
        c.Memory().Put<uint32_t>(buffer, groups.size());
        for (size_t i = 0; i < groups.size(); at += groups[i++].sid.size()) {
            c.Memory().Put<uint32_t>(buffer + 4 + 8 * i, buffer + at);
            c.Memory().Put<uint32_t>(buffer + 8 + 8 * i, groups[i].attributes);
            c.Memory().Write(buffer + at, groups[i].sid.data(), groups[i].sid.size());
        }
        return kSuccess;
    }
    if (kind == 11 || kind == 30) {  // restricting groups, capabilities: none
        const uint32_t count = 0;
        return c.Reply(buffer, length, returned, &count, sizeof count);
    }
    if (kind == 6) {  // default access list: a pointer to an empty one
        const uint32_t size = 4 + 8;
        c.Out(returned, size);
        if (length < size) return kBufferTooSmall;
        const uint8_t acl[8] = {2, 0, 8, 0, 0, 0, 0, 0};
        c.Memory().Put<uint32_t>(buffer, buffer + 4);
        c.Memory().Write(buffer + 4, acl, sizeof acl);
        return kSuccess;
    }
    if (kind == 25) {  // integrity level: system
        const uint8_t sid[12] = {1, 1, 0, 0, 0, 0, 0, 16, 0, 0x40, 0, 0};
        c.Out(returned, 8 + sizeof sid);
        if (length < 8 + sizeof sid) return kBufferTooSmall;
        c.Memory().Put<uint32_t>(buffer, buffer + 8);
        c.Memory().Put<uint32_t>(buffer + 4, 0x60);
        c.Memory().Write(buffer + 8, sid, sizeof sid);
        return kSuccess;
    }
    if (kind == 39) {  // security attributes: version 1, none
        const uint32_t info[3] = {1, 0, 0};
        return c.Reply(buffer, length, returned, info, sizeof info);
    }
    if (kind == 31 || kind == 41) {  // sandbox and trust level: none, as a null pointer
        const uint32_t none = 0;
        return c.Reply(buffer, length, returned, &none, sizeof none);
    }
    uint32_t value = kind == 8 ? 1 : 0;
    if (kind == 8 || kind == 12 || kind == 18 || kind == 20 || kind == 26 || kind == 29)
        return c.Reply(buffer, length, returned, &value, sizeof value);
    c.kernel.log(Format("  (token information class %u not provided)", kind));
    return kInvalidInfoClass;
}

}  // namespace

void RegisterProcessCalls(HandlerTable& t) {
    t["NtCreateUserProcess"] = CreateUserProcess;
    t["NtCreateThreadEx"] = CreateThreadEx;
    t["NtResumeThread"] = [](Call& c) -> uint32_t {
        const auto thread = c.As<Thread>(c.Arg(0));
        if (!thread) return kInvalidHandle;
        c.Out(c.Arg(1), thread->suspend);
        if (thread->suspend) thread->suspend--;
        return kSuccess;
    };
    t["NtSuspendThread"] = [](Call& c) -> uint32_t {
        const auto thread = c.As<Thread>(c.Arg(0));
        if (!thread) return kInvalidHandle;
        c.Out(c.Arg(1), thread->suspend++);
        return kSuccess;
    };
    t["NtTerminateThread"] = [](Call& c) -> uint32_t {
        const auto thread = c.Arg(0) ? c.As<Thread>(c.Arg(0)) : c.As<Thread>(0xFFFFFFFE);
        if (!thread) return kInvalidHandle;
        c.kernel.EndThread(*thread, c.Arg(1));
        return kSuccess;
    };
    t["NtTerminateProcess"] = [](Call& c) -> uint32_t {
        if (!c.Arg(0)) {  // every other thread of this process
            for (const auto& other : c.process.threads)
                if (other.get() != &c.thread) other->ended = true, other->wait = nullptr;
            return kSuccess;
        }
        const auto process = c.As<Process>(c.Arg(0));
        if (!process) return kInvalidHandle;
        c.kernel.EndProcess(*process, c.Arg(1));
        return kSuccess;
    };
    t["NtQueryInformationProcess"] = QueryProcess;
    t["NtQueryInformationThread"] = QueryThread;
    t["NtSetInformationProcess"] = [](Call&) { return kSuccess; };
    t["NtSetInformationThread"] = [](Call& c) {
        if (c.Arg(1) == 5)  // impersonation token: a null handle ends impersonation
            if (const auto thread = c.As<Thread>(c.Arg(0)))
                thread->impersonating = c.Memory().Get<uint32_t>(c.Arg(2)) != 0;
        return kSuccess;
    };
    t["NtContinue"] = Continue;
    t["NtOpenProcessToken"] = [](Call& c) { return OpenToken(c, c.Arg(2)); };
    t["NtOpenProcessTokenEx"] = [](Call& c) { return OpenToken(c, c.Arg(3)); };
    // A thread has a token of its own only while it impersonates a caller.
    t["NtOpenThreadToken"] = [](Call& c) {
        const auto thread = c.As<Thread>(c.Arg(0));
        return thread && thread->impersonating ? OpenToken(c, c.Arg(3)) : kNoToken;
    };
    t["NtOpenThreadTokenEx"] = [](Call& c) {
        const auto thread = c.As<Thread>(c.Arg(0));
        return thread && thread->impersonating ? OpenToken(c, c.Arg(4)) : kNoToken;
    };
    // Tokens carry no identity here: every one reads back as the system account.
    t["NtCreateToken"] = CreateToken;
    t["NtCreateTokenEx"] = CreateToken;
    t["NtCreateLowBoxToken"] = [](Call& c) { return OpenToken(c, c.Arg(0)); };
    t["NtFilterToken"] = [](Call& c) { return OpenToken(c, c.Arg(5), c.As<Token>(c.Arg(0))); };
    t["NtCompareTokens"] = [](Call& c) -> uint32_t {
        return c.Memory().Put<uint8_t>(c.Arg(2), 1) ? kSuccess : kAccessViolation;
    };
    t["NtDuplicateToken"] = [](Call& c) { return OpenToken(c, c.Arg(5), c.As<Token>(c.Arg(0))); };
    t["NtQueryInformationToken"] = QueryToken;
    // (token, names, count, buffer, length, returned*): no token carries any security attribute.
    t["NtQuerySecurityAttributesToken"] = [](Call& c) -> uint32_t {
        const uint32_t none[3] = {1, 0, 0};  // version 1, no attributes, no array
        return c.Reply(c.Arg(3), c.Arg(4), c.Arg(5), none, sizeof none);
    };
    // (handle*, port, message, flags, access, attributes): the client id is in the message.
    t["NtAlpcOpenSenderProcess"] = [](Call& c) -> uint32_t {
        const uint32_t id = c.Memory().Get<uint32_t>(c.Arg(2) + 8);
        for (const auto& p : c.kernel.processes)
            if (p->id == id) return c.Return(c.Arg(0), p) ? kSuccess : kAccessViolation;
        return kInvalidParameter;
    };
    t["NtAlpcOpenSenderThread"] = [](Call& c) -> uint32_t {
        const uint32_t id = c.Memory().Get<uint32_t>(c.Arg(2) + 12);
        for (const auto& p : c.kernel.processes)
            for (const auto& thread : p->threads)
                if (thread->id == id)
                    return c.Return(c.Arg(0), thread) ? kSuccess : kAccessViolation;
        return kInvalidParameter;
    };
    t["NtOpenProcess"] = [](Call& c) -> uint32_t {  // (handle*, access, attributes, client id*)
        const uint32_t id = c.Memory().Get<uint32_t>(c.Arg(3));
        for (const auto& p : c.kernel.processes)
            if (p->id == id) return c.Return(c.Arg(0), p) ? kSuccess : kAccessViolation;
        return kInvalidParameter;
    };
    t["NtOpenThread"] = [](Call& c) -> uint32_t {  // (handle*, access, attributes, client id*)
        const uint32_t id = c.Memory().Get<uint32_t>(c.Arg(3) + 4);
        for (const auto& p : c.kernel.processes)
            for (const auto& thread : p->threads)
                if (thread->id == id)
                    return c.Return(c.Arg(0), thread) ? kSuccess : kAccessViolation;
        return kInvalidParameter;
    };
    t["NtAlpcImpersonateClientOfPort"] = [](Call& c) {
        c.thread.impersonating = true;
        return kSuccess;
    };
    t["NtImpersonateThread"] = t["NtAlpcImpersonateClientOfPort"];
    // (coarsest*, finest*, current*), in 100 ns units.
    t["NtQueryTimerResolution"] = [](Call& c) {
        c.Out(c.Arg(0), 156250);
        c.Out(c.Arg(1), 5000);
        c.Out(c.Arg(2), 156250);
        return kSuccess;
    };
    t["NtImpersonateAnonymousToken"] = t["NtAlpcImpersonateClientOfPort"];
}

}  // namespace rj
