#include "process.h"

#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <memory>
#include <stdexcept>

#include "dynarmic/interface/A32/a32.h"
#include "dynarmic/interface/A32/coprocessor.h"
#include "dynarmic/interface/exclusive_monitor.h"
#include "memory.h"

namespace rj {
namespace {

// NTSTATUS values.
constexpr uint32_t kSuccess = 0;
constexpr uint32_t kBufferTooSmall = 0xC0000023;
constexpr uint32_t kInfoLengthMismatch = 0xC0000004;
constexpr uint32_t kAccessViolation = 0xC0000005;
constexpr uint32_t kInvalidInfoClass = 0xC0000003;
constexpr uint32_t kInvalidParameter = 0xC000000D;
constexpr uint32_t kNoMemory = 0xC0000017;
constexpr uint32_t kNameNotFound = 0xC0000034;

constexpr uint32_t kMemCommit = 0x1000, kMemReserve = 0x2000, kMemDecommit = 0x4000,
                   kMemRelease = 0x8000, kMemFree = 0x10000, kMemPrivate = 0x20000,
                   kMemImage = 0x1000000;
constexpr uint32_t kReadWrite = 4, kExecuteRead = 0x20;
constexpr uint32_t kSharedData = 0x7FFE0000;  // KUSER_SHARED_DATA

std::string Format(const char* format, ...) {
    char buffer[512];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof buffer, format, args);
    va_end(args);
    return buffer;
}

template <typename T> T At(const std::vector<uint8_t>& d, size_t offset) {
    if (offset + sizeof(T) > d.size()) throw std::runtime_error("damaged program file");
    T value;
    std::memcpy(&value, d.data() + offset, sizeof value);
    return value;
}

struct Image {
    uint32_t base = 0, size = 0, entry = 0;
    uint16_t subsystem = 0;
    std::map<std::string, uint32_t> exports;  // name -> address, Thumb bit set for code
    uint32_t unwind_table = 0, unwind_size = 0;  // the exception directory (.pdata)
};

// Maps a PE32 image at its preferred address. Relocation is not needed yet.
Image LoadImage(AddressSpace& space, const std::vector<uint8_t>& file) {
    const uint32_t pe = At<uint32_t>(file, 0x3C);
    if (At<uint32_t>(file, pe) != 0x4550 || At<uint16_t>(file, pe + 4) != 0x1C4)
        throw std::runtime_error("not an ARM32 program");
    const uint32_t opt = pe + 24;
    Image image;
    image.base = At<uint32_t>(file, opt + 28);
    image.size = At<uint32_t>(file, opt + 56);
    image.entry = image.base + At<uint32_t>(file, opt + 16);
    image.subsystem = At<uint16_t>(file, opt + 68);
    const uint32_t headers = At<uint32_t>(file, opt + 60);
    if (space.Reserve(image.base, image.size, kExecuteRead, kMemImage) != image.base ||
        !space.Commit(image.base, image.size, kExecuteRead))
        throw std::runtime_error("cannot map the image at its preferred address");
    if (headers > file.size() || !space.Write(image.base, file.data(), headers))
        throw std::runtime_error("damaged program file");
    const uint32_t sections = At<uint16_t>(file, pe + 6);
    uint32_t at = opt + At<uint16_t>(file, pe + 20);
    for (uint32_t i = 0; i < sections; i++, at += 40) {
        const uint32_t virtual_size = At<uint32_t>(file, at + 8), rva = At<uint32_t>(file, at + 12);
        uint32_t size = At<uint32_t>(file, at + 16);
        const uint32_t raw = At<uint32_t>(file, at + 20);
        if (virtual_size && size > virtual_size) size = virtual_size;
        if (uint64_t{raw} + size > file.size() ||
            (size && !space.Write(image.base + rva, file.data() + raw, size)))
            throw std::runtime_error("damaged section");
    }
    if (const uint32_t rva = At<uint32_t>(file, opt + 96 + 8 * 3)) {
        image.unwind_table = image.base + rva;
        image.unwind_size = At<uint32_t>(file, opt + 96 + 8 * 3 + 4);
    }
    const uint32_t directory = At<uint32_t>(file, opt + 96);
    if (directory) {
        const uint32_t e = image.base + directory;
        const uint32_t names = space.Get<uint32_t>(e + 24);
        for (uint32_t i = 0; i < names; i++) {
            const uint32_t text = image.base + space.Get<uint32_t>(
                image.base + space.Get<uint32_t>(e + 32) + 4 * i);
            const uint16_t index =
                space.Get<uint16_t>(image.base + space.Get<uint32_t>(e + 36) + 2 * i);
            std::string name;
            for (uint32_t a = text; char c = space.Get<char>(a); a++) name += c;
            image.exports[name] =
                image.base + space.Get<uint32_t>(image.base + space.Get<uint32_t>(e + 28) + 4 * index);
        }
    }
    return image;
}

class Process final : public Dynarmic::A32::UserCallbacks, public Dynarmic::A32::Coprocessor {
public:
    Process(const Log& log, bool trace) : log_(log), trace_(trace) {}
    RunResult Run(const SystemFiles& system, const std::vector<uint8_t>& program,
                  const std::string& name);

private:
    // ---- guest memory as seen by translated code (used when the direct path faults) ----
    template <typename T> T Load(uint32_t a) {
        T v{};
        if (!space_.Read(a, &v, sizeof v)) Stop(Format("read of unmapped address %08x", a));
        return v;
    }
    template <typename T> void Store(uint32_t a, T v) {
        if (!space_.Write(a, &v, sizeof v)) Stop(Format("write to unmapped address %08x", a));
    }
    uint8_t MemoryRead8(uint32_t a) override { return Load<uint8_t>(a); }
    uint16_t MemoryRead16(uint32_t a) override { return Load<uint16_t>(a); }
    uint32_t MemoryRead32(uint32_t a) override { return Load<uint32_t>(a); }
    uint64_t MemoryRead64(uint32_t a) override { return Load<uint64_t>(a); }
    std::optional<uint32_t> MemoryReadCode(uint32_t a) override {
        uint32_t v;
        if (!space_.Read(a, &v, 4)) return std::nullopt;
        return v;
    }
    void MemoryWrite8(uint32_t a, uint8_t v) override { Store(a, v); }
    void MemoryWrite16(uint32_t a, uint16_t v) override { Store(a, v); }
    void MemoryWrite32(uint32_t a, uint32_t v) override { Store(a, v); }
    void MemoryWrite64(uint32_t a, uint64_t v) override { Store(a, v); }
    // Exclusive stores. With one guest thread there is nothing to race against.
    bool MemoryWriteExclusive8(uint32_t a, uint8_t v, uint8_t) override { Store(a, v); return true; }
    bool MemoryWriteExclusive16(uint32_t a, uint16_t v, uint16_t) override { Store(a, v); return true; }
    bool MemoryWriteExclusive32(uint32_t a, uint32_t v, uint32_t) override { Store(a, v); return true; }
    bool MemoryWriteExclusive64(uint32_t a, uint64_t v, uint64_t) override { Store(a, v); return true; }

    void InterpreterFallback(uint32_t pc, size_t) override {
        Stop(Format("untranslatable instruction at %08x", pc));
    }
    void CallSVC(uint32_t number) override {
        svc_ = number;
        jit_->HaltExecution(Dynarmic::HaltReason::UserDefined2);
    }
    void ExceptionRaised(uint32_t pc, Dynarmic::A32::Exception e) override {
        Stop(Format("CPU exception %d at %08x (r0=%08x)", static_cast<int>(e), pc, jit_->Regs()[0]));
    }
    void AddTicks(uint64_t) override {}
    uint64_t GetTicksRemaining() override { return 1; }

    // ---- coprocessor 15: Windows keeps the thread block pointer in TPIDRURW ----
    using CoprocReg = Dynarmic::A32::CoprocReg;
    CallbackOrAccessOneWord CompileGetOneWord(bool, unsigned opc1, CoprocReg n, CoprocReg m,
                                              unsigned opc2) override {
        if (opc1 == 0 && n == CoprocReg::C13 && m == CoprocReg::C0 && opc2 == 2) return &teb_;
        if (opc1 == 0 && n == CoprocReg::C13 && m == CoprocReg::C0 && opc2 == 3) return &teb_;
        return std::monostate{};
    }
    CallbackOrAccessOneWord CompileSendOneWord(bool, unsigned, CoprocReg, CoprocReg, unsigned) override {
        return std::monostate{};
    }
    std::optional<Callback> CompileInternalOperation(bool, unsigned, CoprocReg, CoprocReg, CoprocReg,
                                                     unsigned) override { return std::nullopt; }
    CallbackOrAccessTwoWords CompileSendTwoWords(bool, unsigned, CoprocReg) override {
        return std::monostate{};
    }
    CallbackOrAccessTwoWords CompileGetTwoWords(bool, unsigned, CoprocReg) override {
        return std::monostate{};
    }
    std::optional<Callback> CompileLoadWords(bool, bool, CoprocReg, std::optional<uint8_t>) override {
        return std::nullopt;
    }
    std::optional<Callback> CompileStoreWords(bool, bool, CoprocReg, std::optional<uint8_t>) override {
        return std::nullopt;
    }

    void Stop(const std::string& why) {
        if (result_.reason.empty()) result_.reason = why;
        jit_->HaltExecution(Dynarmic::HaltReason::UserDefined1);
    }

    void Setup(const Image& ntdll, const Image& program, const std::string& name);
    void RegisterUnwindTable(const Image& ntdll);
    uint32_t Allocate(uint32_t size);
    void SystemCall();
    uint32_t Dispatch(const std::string& name);
    uint32_t Arg(int i) {
        return i < 4 ? jit_->Regs()[i] : space_.Get<uint32_t>(jit_->Regs()[13] + 4 * (i - 4));
    }
    bool Out(uint32_t address, uint32_t value) { return !address || space_.Put(address, value); }
    uint32_t Reply(uint32_t buffer, uint32_t length, uint32_t returned, const void* data,
                   uint32_t size);
    std::string WideString(uint32_t unicode_string);

    uint32_t AllocateVirtualMemory();
    uint32_t FreeVirtualMemory();
    uint32_t QueryVirtualMemory();
    uint32_t ProtectVirtualMemory();
    uint32_t QuerySystemInformation(bool extended);
    uint32_t QueryInformationProcess();
    uint32_t Continue();

    const Log& log_;
    const bool trace_;
    AddressSpace space_;
    Dynarmic::ExclusiveMonitor monitor_{1};
    std::unique_ptr<Dynarmic::A32::Jit> jit_;
    std::map<uint32_t, std::string> call_names_;
    RunResult result_;
    uint32_t teb_ = 0, peb_ = 0, svc_ = 0;
    uint32_t next_handle_ = 0x100;
    bool done_ = false;
};

uint32_t Process::Allocate(uint32_t size) {
    const uint32_t at = space_.Reserve(0, size, kReadWrite, kMemPrivate);
    if (!at || !space_.Commit(at, size, kReadWrite)) throw std::runtime_error("out of guest memory");
    return at;
}

// ntdll keeps a table of every image's unwind data. The real kernel fills in the first entry, for
// ntdll itself. The table is not exported; on disk it reads {count 1, capacity 512, 0, 0} followed
// by the empty entry.
void Process::RegisterUnwindTable(const Image& ntdll) {
    const uint32_t shape[8] = {1, 512, 0, 0, 0, 0, 0, 0};
    uint32_t found = 0;
    for (uint32_t a = ntdll.base; a + sizeof shape <= ntdll.base + ntdll.size; a += 4) {
        uint32_t words[8];
        if (!space_.Read(a, words, sizeof words) || std::memcmp(words, shape, sizeof words)) continue;
        if (found) throw std::runtime_error("ntdll's unwind table is ambiguous");
        found = a;
    }
    if (!found) throw std::runtime_error("ntdll's unwind table was not found");
    const uint32_t entry[4] = {ntdll.unwind_table, ntdll.base, ntdll.size, ntdll.unwind_size};
    space_.Write(found + 16, entry, sizeof entry);
}

// Builds what the real kernel has in place before a process's first instruction.
void Process::Setup(const Image& ntdll, const Image& program, const std::string& name) {
    // Shared user data: version, system directory, and a clock that does not advance yet.
    if (!space_.Reserve(kSharedData, kPage, 2, kMemPrivate) || !space_.Commit(kSharedData, kPage, 2))
        throw std::runtime_error("cannot map shared user data");
    auto wide = [&](uint32_t at, const std::string& text) {
        for (size_t i = 0; i <= text.size(); i++)
            space_.Put<uint16_t>(at + 2 * i, i < text.size() ? text[i] : 0);
        return static_cast<uint32_t>(text.size() * 2);
    };
    wide(kSharedData + 0x30, "C:\\Windows");
    space_.Put<uint32_t>(kSharedData + 0x264, 1);  // product type: workstation
    space_.Put<uint32_t>(kSharedData + 0x26C, 6);
    space_.Put<uint32_t>(kSharedData + 0x270, 3);
    space_.Put<uint32_t>(kSharedData + 0x330, 0x5A17C0DE);  // pointer-obfuscation cookie

    peb_ = Allocate(kPage);
    teb_ = Allocate(2 * kPage);
    const uint32_t stack = Allocate(1u << 20), top = stack + (1u << 20);
    const uint32_t params = Allocate(kGranularity);

    // Process parameters: a header of UNICODE_STRINGs, with their text after it.
    uint32_t text = params + 0x400;
    auto string = [&](uint32_t offset, const std::string& value) {
        const uint32_t bytes = wide(text, value);
        space_.Put<uint16_t>(params + offset, bytes);
        space_.Put<uint16_t>(params + offset + 2, bytes + 2);
        space_.Put<uint32_t>(params + offset + 4, text);
        text += bytes + 2;
    };
    const std::string path = "C:\\Windows\\system32\\" + name;
    space_.Put<uint32_t>(params + 0x00, 0x1000);  // maximum length
    space_.Put<uint32_t>(params + 0x04, 0x400);   // length
    space_.Put<uint32_t>(params + 0x08, 1);       // pointers are already absolute
    string(0x24, "C:\\Windows\\system32\\");      // current directory
    string(0x30, "C:\\Windows\\system32");        // DLL path
    string(0x38, path);
    string(0x40, path);                           // command line
    space_.Put<uint32_t>(params + 0x48, params + 0x8000);  // empty environment block

    space_.Put<uint32_t>(peb_ + 0x08, program.base);
    space_.Put<uint32_t>(peb_ + 0x10, params);
    space_.Put<uint32_t>(peb_ + 0x64, 1);          // processors
    space_.Put<int64_t>(peb_ + 0x70, -25920000000000LL);  // critical section timeout
    space_.Put<uint32_t>(peb_ + 0x78, 0x100000);   // heap reserve and commit
    space_.Put<uint32_t>(peb_ + 0x7C, 0x2000);
    space_.Put<uint32_t>(peb_ + 0x80, 0x10000);    // heap decommit thresholds
    space_.Put<uint32_t>(peb_ + 0x84, 0x1000);
    space_.Put<uint32_t>(peb_ + 0x8C, 16);         // maximum heaps
    space_.Put<uint32_t>(peb_ + 0x90, peb_ + 0x800);
    space_.Put<uint32_t>(peb_ + 0xA4, 6);
    space_.Put<uint32_t>(peb_ + 0xA8, 3);
    space_.Put<uint16_t>(peb_ + 0xAC, 9651);
    space_.Put<uint32_t>(peb_ + 0xB0, 2);
    space_.Put<uint32_t>(peb_ + 0xB4, program.subsystem);

    space_.Put<uint32_t>(teb_ + 0x00, 0xFFFFFFFF);  // end of exception chain
    space_.Put<uint32_t>(teb_ + 0x04, top);
    space_.Put<uint32_t>(teb_ + 0x08, stack);
    space_.Put<uint32_t>(teb_ + 0x18, teb_);
    space_.Put<uint32_t>(teb_ + 0x20, 4);           // process and thread ids
    space_.Put<uint32_t>(teb_ + 0x24, 8);
    space_.Put<uint32_t>(teb_ + 0x30, peb_);
    space_.Put<uint32_t>(teb_ + 0xE0C, stack);

    // The first thread starts in LdrInitializeThunk, which finishes by "continuing" into a
    // context that calls RtlUserThreadStart(entry point, PEB).
    const uint32_t context = (top - 0x400) & ~15u;
    const uint32_t start = ntdll.exports.at("RtlUserThreadStart");
    space_.Put<uint32_t>(context + 0x00, 0x200007);  // CONTEXT_ARM: control, integer, floating
    space_.Put<uint32_t>(context + 0x04, program.entry);
    space_.Put<uint32_t>(context + 0x08, peb_);
    space_.Put<uint32_t>(context + 0x38, top - 16);
    space_.Put<uint32_t>(context + 0x40, start & ~1u);
    space_.Put<uint32_t>(context + 0x44, 0x30);

    const uint32_t thunk = ntdll.exports.at("LdrInitializeThunk");
    jit_->Regs()[0] = context;
    jit_->Regs()[1] = ntdll.base;
    jit_->Regs()[13] = context - 16;
    jit_->Regs()[15] = thunk & ~1u;
    jit_->SetCpsr(0x30);
}

std::string Process::WideString(uint32_t s) {
    const uint16_t bytes = space_.Get<uint16_t>(s);
    const uint32_t buffer = space_.Get<uint32_t>(s + 4);
    std::string out;
    for (uint32_t i = 0; i < bytes / 2u; i++) {
        const uint16_t c = space_.Get<uint16_t>(buffer + 2 * i);
        out += c < 128 ? static_cast<char>(c) : '?';
    }
    return out;
}

// The usual shape of a query: copy a fixed-size answer and report its length.
uint32_t Process::Reply(uint32_t buffer, uint32_t length, uint32_t returned, const void* data,
                        uint32_t size) {
    if (!Out(returned, size)) return kAccessViolation;
    if (length < size) return kInfoLengthMismatch;
    return space_.Write(buffer, data, size) ? kSuccess : kAccessViolation;
}

uint32_t Process::AllocateVirtualMemory() {
    const uint32_t base_ptr = Arg(1), size_ptr = Arg(3), type = Arg(4), protect = Arg(5);
    uint32_t base = space_.Get<uint32_t>(base_ptr), size = space_.Get<uint32_t>(size_ptr);
    if (!size) return kInvalidParameter;
    const uint32_t end = (base + size + kPage - 1) & ~(kPage - 1);
    base &= ~(kPage - 1);
    size = base ? end - base : (size + kPage - 1) & ~(kPage - 1);
    const bool existing = base && space_.page(base).allocation;
    if ((type & kMemReserve) || (!base && (type & kMemCommit))) {
        base = space_.Reserve(base, size, protect, kMemPrivate);
        if (!base) return kNoMemory;
    } else if (!existing) {
        return kInvalidParameter;
    }
    if ((type & kMemCommit) && !space_.Commit(base, size, protect)) return kNoMemory;
    return Out(base_ptr, base) && Out(size_ptr, size) ? kSuccess : kAccessViolation;
}

uint32_t Process::FreeVirtualMemory() {
    const uint32_t base_ptr = Arg(1), size_ptr = Arg(2), type = Arg(3);
    const uint32_t base = space_.Get<uint32_t>(base_ptr) & ~(kPage - 1);
    uint32_t size = space_.Get<uint32_t>(size_ptr);
    if (base >= kUserTop || !space_.page(base).allocation) return kInvalidParameter;
    if (type != kMemRelease && type != kMemDecommit) return kInvalidParameter;
    if (!size) {  // everything from here: only valid at the start of a reservation
        if (base != space_.page(base).allocation) return kInvalidParameter;
        size = space_.SizeFrom(base);
    }
    size = (size + kPage - 1) & ~(kPage - 1);
    if (size > space_.SizeFrom(base)) return kInvalidParameter;
    if (type == kMemRelease) space_.Release(base, size);
    else space_.Decommit(base, size);
    return Out(base_ptr, base) && Out(size_ptr, size) ? kSuccess : kAccessViolation;
}

uint32_t Process::QueryVirtualMemory() {
    const uint32_t address = Arg(1) & ~(kPage - 1), kind = Arg(2);
    if (address >= kUserTop) return kInvalidParameter;
    if (kind == 3) {  // MemoryRegionInformation: the whole reservation around an address
        const uint32_t allocation = space_.page(address).allocation;
        if (!allocation) return kInvalidParameter;
        const uint32_t size = space_.SizeFrom(allocation);
        uint32_t committed = 0;
        for (uint32_t a = allocation; a < allocation + size; a += kPage)
            if (space_.page(a).protect) committed += kPage;
        const auto& p = space_.page(address);
        const uint32_t info[5] = {allocation, p.allocation_protect,
                                  p.type == kMemImage ? 4u : 1u, size, committed};
        const uint32_t length = Arg(4);
        const uint32_t n = length < sizeof info ? length : sizeof info;
        if (length < 16) return kInfoLengthMismatch;
        return Reply(Arg(3), n, Arg(5), info, n);
    }
    if (kind != 0) return kInvalidInfoClass;  // MemoryBasicInformation
    const auto first = space_.page(address);
    uint32_t end = address + kPage;
    while (end < kUserTop) {
        const auto& p = space_.page(end);
        if (p.allocation != first.allocation || p.protect != first.protect) break;
        end += kPage;
    }
    uint32_t info[7] = {address, first.allocation, first.allocation_protect, end - address, 0, 0, 0};
    info[4] = !first.allocation ? kMemFree : first.protect ? kMemCommit : kMemReserve;
    info[5] = first.allocation ? first.protect : 1;  // PAGE_NOACCESS when free
    info[6] = first.type;
    return Reply(Arg(3), Arg(4), Arg(5), info, sizeof info);
}

uint32_t Process::ProtectVirtualMemory() {
    const uint32_t base_ptr = Arg(1), size_ptr = Arg(2), protect = Arg(3), old_ptr = Arg(4);
    const uint32_t address = space_.Get<uint32_t>(base_ptr), size = space_.Get<uint32_t>(size_ptr);
    if (!space_.Committed(address, size)) return kInvalidParameter;
    const uint32_t base = address & ~(kPage - 1);
    const uint32_t length = ((address + size + kPage - 1) & ~(kPage - 1)) - base;
    const uint32_t old = space_.page(base).protect;
    space_.Commit(base, length, protect);
    return Out(base_ptr, base) && Out(size_ptr, length) && Out(old_ptr, old) ? kSuccess
                                                                          : kAccessViolation;
}

uint32_t Process::QuerySystemInformation(bool extended) {
    const uint32_t kind = Arg(0);
    const int first = extended ? 3 : 1;  // the extended form has two input arguments first
    const uint32_t buffer = Arg(first), length = Arg(first + 1), returned = Arg(first + 2);
    // SystemBasicInformation and SystemEmulationBasicInformation.
    if (kind == 0 || kind == 62) {
        const uint32_t info[11] = {0, 156250, kPage, 0x40000, 1, 0x40000, kGranularity,
                                   kGranularity, kUserTop - 1, 1, 1};
        return Reply(buffer, length, returned, info, sizeof info);
    }
    if (kind == 1) {  // SystemProcessorInformation: ARM, ARMv7
        const uint16_t info[6] = {5, 7, 0, 1, 0, 0};
        return Reply(buffer, length, returned, info, sizeof info);
    }
    if (kind == 50) {  // SystemRangeStartInformation
        const uint32_t start = 0x80000000;
        return Reply(buffer, length, returned, &start, sizeof start);
    }
    if (kind == 55) {  // SystemNumaProcessorMap: one node holding the one processor
        uint32_t info[66] = {0, 0, 1};
        return Reply(buffer, length, returned, info, sizeof info);
    }
    log_(Format("  (system information class %u not provided)", kind));
    return kInvalidInfoClass;
}

uint32_t Process::QueryInformationProcess() {
    const uint32_t kind = Arg(1), buffer = Arg(2), length = Arg(3), returned = Arg(4);
    uint32_t value = 0;
    switch (kind) {
    case 0: {  // ProcessBasicInformation
        const uint32_t info[6] = {0x103, peb_, 1, 8, 4, 0};
        return Reply(buffer, length, returned, info, sizeof info);
    }
    case 7:   // debug port
    case 26:  // WoW64 information
        return Reply(buffer, length, returned, &value, sizeof value);
    case 36:  // cookie
        value = 0x2B992DDF;
        return Reply(buffer, length, returned, &value, sizeof value);
    default:
        log_(Format("  (process information class %u not provided)", kind));
        return kInvalidInfoClass;
    }
}

uint32_t Process::Continue() {
    const uint32_t context = Arg(0);
    if (!space_.Committed(context, 0x48)) return kAccessViolation;
    for (int i = 0; i < 13; i++) jit_->Regs()[i] = space_.Get<uint32_t>(context + 4 + 4 * i);
    for (int i = 0; i < 3; i++) jit_->Regs()[13 + i] = space_.Get<uint32_t>(context + 0x38 + 4 * i);
    jit_->SetCpsr(space_.Get<uint32_t>(context + 0x44) | 0x30);
    jit_->Regs()[15] &= ~1u;
    return jit_->Regs()[0];  // registers are already as the caller wants them
}

// Only what the test program needs is here. Anything else stops the run and names itself.
uint32_t Process::Dispatch(const std::string& name) {
    if (name == "NtAllocateVirtualMemory") return AllocateVirtualMemory();
    if (name == "NtFreeVirtualMemory") return FreeVirtualMemory();
    if (name == "NtQueryVirtualMemory") return QueryVirtualMemory();
    if (name == "NtProtectVirtualMemory") return ProtectVirtualMemory();
    if (name == "NtQuerySystemInformation") return QuerySystemInformation(false);
    if (name == "NtQuerySystemInformationEx") return QuerySystemInformation(true);
    if (name == "NtQueryInformationProcess") return QueryInformationProcess();
    if (name == "NtContinue") return Continue();

    // No registry, object directory or other files yet: the loader copes with their absence.
    if (name == "NtOpenKey" || name == "NtOpenKeyEx" || name == "NtOpenDirectoryObject" ||
        name == "NtOpenSection" || name == "NtOpenSymbolicLinkObject" || name == "NtOpenFile" ||
        name == "NtQueryAttributesFile" || name == "NtOpenEvent")
        return kNameNotFound;
    if (name == "NtCreateEvent" || name == "NtCreateSemaphore" || name == "NtCreateMutant")
        return Out(Arg(0), next_handle_ += 4) ? kSuccess : kAccessViolation;
    if (name == "NtClose" || name == "NtSetEvent" || name == "NtTestAlert" ||
        name == "NtSetInformationProcess" || name == "NtSetInformationThread" ||
        name == "NtTraceEvent" || name == "NtApphelpCacheControl")
        return kSuccess;
    if (name == "NtQueryPerformanceCounter") {
        const int64_t now = std::chrono::steady_clock::now().time_since_epoch().count() / 100;
        const int64_t frequency = 10000000;
        if (!space_.Put(Arg(0), now)) return kAccessViolation;
        if (Arg(1)) space_.Put(Arg(1), frequency);
        return kSuccess;
    }
    if (name == "NtDisplayString") {
        std::string text = WideString(Arg(0));
        while (!text.empty() && text.back() == '\n') text.pop_back();
        log_("[guest] " + text);
        return kSuccess;
    }
    if (name == "NtTerminateProcess") {
        if (Arg(0) == 0) return kSuccess;  // "terminate other threads": there are none
        result_.exited = true;
        result_.status = Arg(1);
        done_ = true;
        return kSuccess;
    }
    if (name == "NtRaiseException" || name == "NtRaiseHardError") {
        const uint32_t code = name == "NtRaiseException" ? space_.Get<uint32_t>(Arg(0)) : Arg(0);
        Stop(Format("%s, code %08x", name.c_str(), code));
        return kSuccess;
    }
    Stop("system call not implemented: " + name);
    return kSuccess;
}

void Process::SystemCall() {
    const uint32_t number = jit_->Regs()[12];
    const auto found = call_names_.find(number);
    const std::string name = found == call_names_.end() ? Format("#0x%x", number) : found->second;
    if (svc_ != 1) {
        Stop(Format("unexpected svc #%u", svc_));
        return;
    }
    result_.calls[name]++;
    const uint32_t a0 = Arg(0), a1 = Arg(1), a2 = Arg(2), a3 = Arg(3);
    const uint32_t status = Dispatch(name);
    if (trace_)
        log_(Format("  %s(%x, %x, %x, %x) = %08x", name.c_str(), a0, a1, a2, a3, status));
    jit_->Regs()[0] = status;
}

RunResult Process::Run(const SystemFiles& system, const std::vector<uint8_t>& program_file,
                       const std::string& name) {
    const Image ntdll = LoadImage(space_, system.ntdll);
    const Image program = LoadImage(space_, program_file);

    // Learn the call numbers from ntdll's own stubs: mov r12, #n ; svc #1 ; bx lr.
    for (const auto& [symbol, address] : ntdll.exports) {
        if (symbol.rfind("Nt", 0) != 0) continue;
        const uint32_t at = address & ~1u;
        const uint16_t first = space_.Get<uint16_t>(at), second = space_.Get<uint16_t>(at + 2);
        if (space_.Get<uint32_t>(at + 4) != 0x4770DF01 || ((second >> 8) & 15) != 12) continue;
        const uint32_t i = (first >> 10) & 1, imm3 = (second >> 12) & 7, imm8 = second & 0xFF;
        uint32_t number;
        if ((first & 0xFBF0) == 0xF240) {  // MOVW
            number = (first & 15u) << 12 | i << 11 | imm3 << 8 | imm8;
        } else if ((first & 0xFBFF) == 0xF04F && !(i << 3 | imm3)) {
            number = imm8;  // MOV.W with a plain byte
        } else if ((first & 0xFBFF) == 0xF04F && (i << 4 | imm3 << 1 | imm8 >> 7) >= 8) {
            const uint32_t rotate = i << 4 | imm3 << 1 | imm8 >> 7, value = 0x80 | (imm8 & 0x7F);
            number = value >> rotate | value << (32 - rotate);
        } else {
            continue;
        }
        call_names_[number] = symbol;
    }

    Dynarmic::A32::UserConfig config;
    config.callbacks = this;
    config.global_monitor = &monitor_;
    config.arch_version = Dynarmic::A32::ArchVersion::v7;
    config.enable_cycle_counting = false;
    config.always_little_endian = true;
    config.check_halt_on_memory_access = true;
    config.fastmem_pointer = reinterpret_cast<uintptr_t>(space_.base());
    config.code_cache_size = 32 * 1024 * 1024;
    config.coprocessors[15] =
        std::shared_ptr<Dynarmic::A32::Coprocessor>(std::shared_ptr<void>(), this);
    jit_ = std::make_unique<Dynarmic::A32::Jit>(config);
    Setup(ntdll, program, name);
    RegisterUnwindTable(ntdll);
    // Character set tables, which the real kernel maps into every process.
    const std::vector<uint8_t>* tables[] = {&system.ansi_code_page, &system.oem_code_page,
                                            &system.case_table};
    for (int i = 0; i < 3; i++) {
        const uint32_t at = Allocate(static_cast<uint32_t>(tables[i]->size()));
        space_.Write(at, tables[i]->data(), static_cast<uint32_t>(tables[i]->size()));
        space_.Put<uint32_t>(peb_ + 0x58 + 4 * i, at);
    }

    while (!done_ && result_.reason.empty()) {
        const auto why = jit_->Run();
        jit_->ClearHalt(Dynarmic::HaltReason::UserDefined2);
        if (!result_.reason.empty()) break;
        if (Dynarmic::Has(why, Dynarmic::HaltReason::UserDefined2)) SystemCall();
    }
    if (!result_.reason.empty()) {
        result_.reason += Format(" [pc=%08x lr=%08x]", jit_->Regs()[15], jit_->Regs()[14]);
        if (trace_) {
            std::string regs = "  registers:";
            for (int i = 0; i < 14; i++) regs += Format(" r%d=%x", i, jit_->Regs()[i]);
            log_(regs);
        }
        for (const Image* image : {&ntdll, &program})
            for (uint32_t address : {jit_->Regs()[15], jit_->Regs()[14]})
                if (address - image->base < image->size) {
                    std::string best;
                    uint32_t at = 0;
                    for (const auto& [symbol, a] : image->exports)
                        if (a <= address && a > at) at = a, best = symbol;
                    if (!best.empty())
                        result_.reason += Format(" %08x is after %s", address, best.c_str());
                }
    }
    return result_;
}

}  // namespace

RunResult RunProcess(const SystemFiles& system, const std::vector<uint8_t>& program,
                     const std::string& program_name, const Log& log, bool trace) {
    try {
        Process process(log, trace);
        return process.Run(system, program, program_name);
    } catch (const std::exception& e) {
        RunResult failed;
        failed.reason = e.what();
        return failed;
    }
}

}  // namespace rj
