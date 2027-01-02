#include "kernel.h"

#include <dirent.h>
#include <unistd.h>

#include <cstdarg>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <thread>

#include "dynarmic/interface/A32/coprocessor.h"

namespace rj {

std::string Format(const char* format, ...) {
    char buffer[768];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof buffer, format, args);
    va_end(args);
    return buffer;
}

std::string Narrow(const std::u16string& text) {
    std::string out;
    for (char16_t c : text) out += c < 128 ? static_cast<char>(c) : '?';
    return out;
}

std::u16string Widen(const std::string& text) {
    return {text.begin(), text.end()};
}

int64_t SystemTime() {
    const auto since = std::chrono::system_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::microseconds>(since).count() * 10 +
           116444736000000000LL;
}

static int64_t Uptime() {
    static const auto start = std::chrono::steady_clock::now();
    return std::chrono::duration_cast<std::chrono::microseconds>(
               std::chrono::steady_clock::now() - start).count() * 10;
}

std::vector<uint8_t> ReadHostFile(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}

Section::~Section() {
    if (fd >= 0) close(fd);
}

namespace {

// Coprocessor 15: Windows keeps the thread block pointer in TPIDRURW and TPIDRURO.
class SystemControl final : public Dynarmic::A32::Coprocessor {
public:
    explicit SystemControl(uint32_t* teb, uint32_t* pcr) : teb_(teb), pcr_(pcr) {}

private:
    using Reg = Dynarmic::A32::CoprocReg;
    CallbackOrAccessOneWord CompileGetOneWord(bool, unsigned opc1, Reg n, Reg m,
                                              unsigned opc2) override {
        if (opc1 == 0 && n == Reg::C13 && m == Reg::C0 && (opc2 == 2 || opc2 == 3)) return teb_;
        if (opc1 == 0 && n == Reg::C13 && m == Reg::C0 && opc2 == 4) return pcr_;  // kernel code only
        return std::monostate{};
    }
    CallbackOrAccessOneWord CompileSendOneWord(bool, unsigned, Reg, Reg, unsigned) override {
        return std::monostate{};
    }
    std::optional<Callback> CompileInternalOperation(bool, unsigned, Reg, Reg, Reg, unsigned) override {
        return std::nullopt;
    }
    CallbackOrAccessTwoWords CompileSendTwoWords(bool, unsigned, Reg) override {
        return std::monostate{};
    }
    CallbackOrAccessTwoWords CompileGetTwoWords(bool, unsigned, Reg) override {
        return std::monostate{};
    }
    std::optional<Callback> CompileLoadWords(bool, bool, Reg, std::optional<uint8_t>) override {
        return std::nullopt;
    }
    std::optional<Callback> CompileStoreWords(bool, bool, Reg, std::optional<uint8_t>) override {
        return std::nullopt;
    }
    uint32_t *teb_, *pcr_;
};

}  // namespace

// ---- Process: guest memory as seen by translated code ----------------------------------------

Process::Process(Kernel& k) : kernel(k) {
    Dynarmic::A32::UserConfig config;
    config.callbacks = this;
    config.global_monitor = &monitor;
    config.arch_version = Dynarmic::A32::ArchVersion::v7;
    config.always_little_endian = true;
    config.check_halt_on_memory_access = true;
    config.fastmem_pointer = reinterpret_cast<uintptr_t>(space.base());
    config.code_cache_size = 32 * 1024 * 1024;
    config.coprocessors[15] = std::make_shared<SystemControl>(&teb_register, &pcr_register);
    jit = std::make_unique<Dynarmic::A32::Jit>(config);
}

Process::~Process() = default;

void Process::Fault(const std::string& why) {
    if (fault.empty()) fault = why;
    jit->HaltExecution(Dynarmic::HaltReason::UserDefined1);
}

template <typename T> T Process::Load(uint32_t a) {
    T v{};
    if (!space.Read(a, &v, sizeof v)) Fault(Format("read of unmapped address %08x", a));
    return v;
}
template <typename T> void Process::Store(uint32_t a, T v) {
    if (!space.Write(a, &v, sizeof v)) Fault(Format("write to unmapped address %08x", a));
}
uint8_t Process::MemoryRead8(uint32_t a) { return Load<uint8_t>(a); }
uint16_t Process::MemoryRead16(uint32_t a) { return Load<uint16_t>(a); }
uint32_t Process::MemoryRead32(uint32_t a) { return Load<uint32_t>(a); }
uint64_t Process::MemoryRead64(uint32_t a) { return Load<uint64_t>(a); }
std::optional<uint32_t> Process::MemoryReadCode(uint32_t a) {
    uint32_t v;
    if (!space.Read(a, &v, 4)) return std::nullopt;
    return v;
}
void Process::MemoryWrite8(uint32_t a, uint8_t v) { Store(a, v); }
void Process::MemoryWrite16(uint32_t a, uint16_t v) { Store(a, v); }
void Process::MemoryWrite32(uint32_t a, uint32_t v) { Store(a, v); }
void Process::MemoryWrite64(uint32_t a, uint64_t v) { Store(a, v); }
// Only one guest thread runs at a time, and the monitor is cleared when they swap.
bool Process::MemoryWriteExclusive8(uint32_t a, uint8_t v, uint8_t) { Store(a, v); return true; }
bool Process::MemoryWriteExclusive16(uint32_t a, uint16_t v, uint16_t) { Store(a, v); return true; }
bool Process::MemoryWriteExclusive32(uint32_t a, uint32_t v, uint32_t) { Store(a, v); return true; }
bool Process::MemoryWriteExclusive64(uint32_t a, uint64_t v, uint64_t) { Store(a, v); return true; }

void Process::InterpreterFallback(uint32_t pc, size_t) {
    Fault(Format("untranslatable instruction at %08x", pc));
}
void Process::CallSVC(uint32_t number) {
    svc = number;
    jit->HaltExecution(Dynarmic::HaltReason::UserDefined2);
}
void Process::ExceptionRaised(uint32_t pc, Dynarmic::A32::Exception e) {
    // "udf #0xfa" is how Windows on ARM reads the cycle counter: the kernel supplies it.
    uint16_t instruction = 0;
    if (space.Read(pc & ~1u, &instruction, 2) && instruction == 0xDEFA) {
        counter_read = pc & ~1u;
        jit->HaltExecution(Dynarmic::HaltReason::UserDefined1);
        return;
    }
    if (instruction == 0xDEFB) {  // __fastfail: the program gives up, with a reason in r0
        Fault(Format("fast fail %u", jit->Regs()[0]));
        return;
    }
    Fault(Format("CPU exception %d at %08x", static_cast<int>(e), pc));
}
void Process::AddTicks(uint64_t n) { ticks = n > ticks ? 0 : ticks - n; }
uint64_t Process::GetTicksRemaining() { return ticks; }

uint32_t Process::Allocate(uint32_t size, uint32_t protect) {
    const uint32_t at = space.Reserve(0, size, protect, kMemPrivate);
    if (!at || !space.Commit(at, size, protect)) throw std::runtime_error("out of guest memory");
    return at;
}

std::string Process::Describe(uint32_t address) const {
    for (const Module& m : modules)
        if (address - m.base < m.size)
            return Format("%08x (%s+0x%x)", address, m.name.c_str(), address - m.base);
    return Format("%08x", address);
}

// ---- Call -----------------------------------------------------------------------------------

std::u16string Call::Text(uint32_t s) const {
    std::u16string out;
    if (!s) return out;
    const uint16_t bytes = Memory().Get<uint16_t>(s);
    out.resize(bytes / 2);
    if (!Memory().Read(Memory().Get<uint32_t>(s + 4), out.data(), out.size() * 2)) out.clear();
    return out;
}

std::u16string Call::Path(uint32_t attributes) const {
    if (!attributes) return {};
    const uint32_t root = Memory().Get<uint32_t>(attributes + 4);
    std::u16string name = Text(Memory().Get<uint32_t>(attributes + 8));
    if (root) {
        const Ref base = Handle(root);
        if (!base) return {};
        name = name.empty() ? base->name : base->name + u"\\" + name;
    }
    return kernel.last_path = name;
}

uint32_t Call::Reply(uint32_t buffer, uint32_t length, uint32_t returned, const void* data,
                     uint32_t size) const {
    if (!Out(returned, size)) return kAccessViolation;
    if (length < size) return kInfoLengthMismatch;
    return Memory().Write(buffer, data, size) ? kSuccess : kAccessViolation;
}

Ref Call::Handle(uint32_t handle) const {
    if (handle == 0xFFFFFFFF)
        for (const auto& p : kernel.processes)
            if (p.get() == &process) return p;
    if (handle == 0xFFFFFFFE)
        for (const auto& t : process.threads)
            if (t.get() == &thread) return t;
    const auto found = process.handles.find(handle & ~3u);  // the low bits are the caller's
    return found == process.handles.end() ? nullptr : found->second;
}

uint32_t Call::Wait(std::function<std::optional<uint32_t>()> poll) const {
    if (const auto done = poll()) return *done;
    thread.wait = std::move(poll);
    return kPending;  // the scheduler supplies the real status later
}

// ---- Kernel ---------------------------------------------------------------------------------

Kernel::Kernel(const Options& o, const Log& l) : options(o), log(l) {
    const size_t first = o.watch.find(':'), second = o.watch.find(':', first + 1);
    watch_process_ = o.watch.substr(0, first);
    watch_module_ = first == std::string::npos ? watch_process_
                                               : o.watch.substr(first + 1, second - first - 1);
    if (second != std::string::npos)
        watch_value_ = static_cast<uint32_t>(std::stoul(o.watch.substr(second + 1), nullptr, 16));
    RegisterMemoryCalls(handlers_);
    RegisterObjectCalls(handlers_);
    RegisterRegistryCalls(handlers_);
    RegisterFileCalls(handlers_);
    RegisterProcessCalls(handlers_);
    RegisterPortCalls(handlers_);
    RegisterWindowCalls(handlers_);
    call_names_[0x1f00] = "RjGraphics";
    call_names_[0x1011] = "NtGdiOpenDCW";
    call_names_[0x1098] = "NtGdiDdDDIQueryAdapterInfo";
    call_names_[0x1087] = "NtGdiDdDDIOpenAdapterFromLuid";
    call_names_[0x105b] = "NtGdiDdDDICloseAdapter";
    call_names_[0x10e9] = "NtUserDisplayConfigGetDeviceInfo";
    call_names_[0x106e] = "NtGdiDdDDIEnumAdapters";
    call_names_[0x1060] = "NtGdiDdDDICreateDevice";
    call_names_[0x105d] = "NtGdiDdDDICreateAllocation";
    call_names_[0x1066] = "NtGdiDdDDIDestroyAllocation";
    call_names_[0x1069] = "NtGdiDdDDIDestroyDevice";
    call_names_[0x1096] = "NtGdiDdDDIPresent";
    call_names_[0x1065] = "NtGdiDdDDICreateSynchronizationObject2";
    call_names_[0x106d] = "NtGdiDdDDIDestroySynchronizationObject";
    call_names_[0x108e] = "NtGdiDdDDIOpenSynchronizationObject";
    call_names_[0x109b] = "NtGdiDdDDIQueryResourceInfo";
    call_names_[0x108b] = "NtGdiDdDDIOpenResource2";
    call_names_[0x1062] = "NtGdiDdDDICreateKeyedMutex2";
    call_names_[0x1089] = "NtGdiDdDDIOpenKeyedMutex2";
    call_names_[0x106a] = "NtGdiDdDDIDestroyKeyedMutex";
    call_names_[0x1053] = "NtGdiDdDDIAcquireKeyedMutex2";
    call_names_[0x10a0] = "NtGdiDdDDIReleaseKeyedMutex2";
    call_names_[0x10b1] = "NtGdiDdDDISignalSynchronizationObject2";
    call_names_[0x10b6] = "NtGdiDdDDIWaitForSynchronizationObject2";
    call_names_[0x1074] = "NtGdiDdDDIGetDeviceState";
    call_names_[0x1045] = "NtDCompositionSetChannelState";
    call_names_[0x1022] = "NtDCompositionCreateChannel";
    call_names_[0x10c3] = "NtGdiInit";
    call_names_[0x10c9] = "NtUserProcessConnect";
    call_names_[0x10f1] = "NtUserSetProcessDpiAwareness";
    call_names_[0x10cb] = "NtUserRegisterSessionProcess";
    call_names_[0x10c8] = "NtUserRegisterSessionWorkerThread";
    call_names_[0x10ce] = "NtUserSetNavigationServiceSid";
    call_names_[0x10a9] = "NtGdiDdDDISetProcessSchedulingPriorityClass";
    call_names_[0x10ef] = "NtUserRegisterSessionPort";
    call_names_[0x1014] = "NtUserEnumDisplaySettings";
    call_names_[0x1021] = "NtDCompositionCreateConnection";
    root = std::make_shared<Directory>();
}

Kernel::~Kernel() = default;

void Kernel::Stop(const std::string& why) {
    if (stop_.empty()) stop_ = why;
}

// Host path of a file named relative to the volume root, matching each part without regard
// to case.
std::string Kernel::HostPath(const std::u16string& path) const {
    std::string host = options.root;
    size_t at = 0;
    const std::u16string overlay_dir = u"\\WINDOWS\\SYSTEM32\\";
    for (const std::string& overlay : options.overlays) {
        const std::string name = overlay.substr(overlay.find_last_of('/') + 1);
        if (Fold(path) == overlay_dir + Fold(Widen(name))) return overlay;
    }
    while (at < path.size()) {
        size_t end = path.find(u'\\', at);
        if (end == std::u16string::npos) end = path.size();
        const std::u16string part = path.substr(at, end - at);
        at = end + 1;
        if (part.empty()) continue;
        if (part == u"." || part == u"..") return {};
        auto& listing = directory_cache_[host];
        if (listing.empty()) {
            if (DIR* dir = opendir(host.c_str())) {
                while (const dirent* entry = readdir(dir))
                    if (entry->d_name[0] != '.') listing[Fold(Widen(entry->d_name))] = entry->d_name;
                closedir(dir);
            }
        }
        const auto found = listing.find(Fold(part));
        if (found == listing.end()) return {};
        host += "/" + found->second;
    }
    return host;
}

std::shared_ptr<const std::vector<uint8_t>> Kernel::Contents(const std::string& host) {
    auto& slot = file_cache_[host];
    if (!slot) slot = std::make_shared<const std::vector<uint8_t>>(ReadHostFile(host));
    return slot;
}

// ---- object namespace -----------------------------------------------------------------------

Ref Kernel::Lookup(const std::u16string& path, std::u16string* rest, bool follow_last) {
    std::u16string remaining = path;
    for (int links = 0; links < 32; links++) {
        if (remaining.empty() || remaining[0] != u'\\') return nullptr;
        Ref node = root;
        size_t at = 1;
        bool restarted = false;
        while (at < remaining.size()) {
            auto directory = std::dynamic_pointer_cast<Directory>(node);
            if (!directory) break;
            size_t end = remaining.find(u'\\', at);
            if (end == std::u16string::npos) end = remaining.size();
            const auto found = directory->entries.find(Fold(remaining.substr(at, end - at)));
            if (found == directory->entries.end()) return nullptr;
            node = found->second;
            at = end + 1;
            if (auto link = std::dynamic_pointer_cast<SymbolicLink>(node)) {
                if (at >= remaining.size() && !follow_last) return node;
                remaining = link->target + (at < remaining.size() ? u"\\" + remaining.substr(at) : u"");
                restarted = true;
                break;
            }
        }
        if (restarted) continue;
        if (rest) {
            *rest = at < remaining.size() ? remaining.substr(at - 1) : u"";
        } else if (at < remaining.size()) {
            return nullptr;
        }
        return node;
    }
    return nullptr;
}

uint32_t Kernel::Insert(const std::u16string& path, Ref object, Ref* existing) {
    const size_t cut = path.find_last_of(u'\\');
    if (cut == std::u16string::npos || cut + 1 >= path.size()) return kInvalidParameter;
    std::u16string rest;
    const Ref parent = cut ? Lookup(path.substr(0, cut), &rest) : root;
    const auto directory = std::dynamic_pointer_cast<Directory>(parent);
    if (!directory || !rest.empty()) return kPathNotFound;
    const std::u16string leaf = path.substr(cut + 1), folded = Fold(leaf);
    const auto found = directory->entries.find(folded);
    if (found != directory->entries.end()) {
        if (existing) *existing = found->second;
        return kNameCollision;
    }
    object->name = path;
    directory->entries[folded] = std::move(object);
    directory->spelling[folded] = leaf;
    return kSuccess;
}

void Kernel::Remove(const std::u16string& path) {
    const size_t cut = path.find_last_of(u'\\');
    if (cut == std::u16string::npos) return;
    std::u16string rest;
    auto directory = std::dynamic_pointer_cast<Directory>(cut ? Lookup(path.substr(0, cut), &rest)
                                                              : Ref(root));
    if (directory) directory->entries.erase(Fold(path.substr(cut + 1)));
}

RegKey* Kernel::FindKey(const std::u16string& path, bool create, uint32_t* created) {
    // path starts with \Registry
    RegKey* key = &registry;
    size_t at = 1;
    bool first = true;
    while (at <= path.size()) {
        size_t end = path.find(u'\\', at);
        if (end == std::u16string::npos) end = path.size();
        std::u16string part = path.substr(at, end - at);
        at = end + 1;
        if (part.empty()) continue;
        if (first) {
            if (Fold(part) != u"REGISTRY") return nullptr;
            first = false;
            continue;
        }
        if (Fold(part) == u"CURRENTCONTROLSET" && Fold(key->name) == u"SYSTEM") part = u"ControlSet001";
        RegKey* next = key->Child(part, false);
        if (!next) {
            // Only the last component may be created.
            if (!create || at <= path.size()) return nullptr;
            next = key->Child(part, true);
            if (created) *created = 1;
        }
        key = next;
    }
    return first ? nullptr : key;
}

void Kernel::BuildNamespace() {
    auto directory = [&](const char16_t* path) {
        Insert(path, std::make_shared<Directory>(), nullptr);
    };
    auto link = [&](const char16_t* path, const char16_t* target) {
        auto object = std::make_shared<SymbolicLink>();
        object->target = target;
        Insert(path, object, nullptr);
    };
    for (const char16_t* path : {u"\\Device", u"\\??", u"\\BaseNamedObjects", u"\\Sessions",
                                 u"\\RPC Control", u"\\Windows", u"\\KernelObjects", u"\\Security",
                                 u"\\Callback", u"\\ObjectTypes", u"\\FileSystem", u"\\Driver"})
        directory(path);
    auto device = [&](const char16_t* path) {
        auto file = std::make_shared<FileObject>();
        Insert(path, file, nullptr);
    };
    auto volume = std::make_shared<FileObject>();
    volume->host = options.root;
    volume->directory = true;
    Insert(u"\\Device\\HarddiskVolume1", volume, nullptr);
    device(u"\\Device\\Null");
    device(u"\\Device\\NamedPipe");  // opens succeed; pipes are not implemented
    device(u"\\Device\\Mup");
    device(u"\\Device\\Mailslot");
    link(u"\\??\\PIPE", u"\\Device\\NamedPipe");
    device(u"\\Device\\KsecDD");
    device(u"\\Device\\CNG");
    Insert(u"\\Device\\DeviceApi", std::make_shared<Directory>(), nullptr);
    device(u"\\Device\\DeviceApi\\CMApi");  // the device manager's query interface
    device(u"\\Device\\DeviceApi\\CMNotify");  // and its notices of devices coming and going
    Insert(u"\\SeRmCommandPort", MakeKernelPort(), nullptr);  // security monitor
    Insert(u"\\PowerPort", MakeKernelPort(), nullptr);        // power manager
    link(u"\\SystemRoot", u"\\Device\\HarddiskVolume1\\Windows");
    link(u"\\??\\C:", u"\\Device\\HarddiskVolume1");
    link(u"\\??\\NUL", u"\\Device\\Null");
    link(u"\\??\\GLOBALROOT", u"");
    link(u"\\??\\Global", u"\\??");
    link(u"\\DosDevices", u"\\??");
    for (const char16_t* name : {u"\\KernelObjects\\LowMemoryCondition",
                                 u"\\KernelObjects\\HighMemoryCondition",
                                 u"\\KernelObjects\\MaximumCommitCondition",
                                 u"\\KernelObjects\\MemoryErrors",
                                 u"\\Security\\LSA_AUTHENTICATION_INITIALIZED"})
        Insert(name, std::make_shared<Event>(), nullptr);
}

void Kernel::LoadSystem() {
    ntdll_file_ = Contents(HostPath(u"\\Windows\\System32\\ntdll.dll"));
    if (ntdll_file_->empty()) throw std::runtime_error("no ntdll.dll under " + options.root);
    const struct { const char16_t* file; const char16_t* mount; } hives[] = {
        {u"SYSTEM", u"MACHINE\\SYSTEM"},   {u"SOFTWARE", u"MACHINE\\SOFTWARE"},
        {u"SAM", u"MACHINE\\SAM"},         {u"SECURITY", u"MACHINE\\SECURITY"},
        {u"DEFAULT", u"USER\\.DEFAULT"},
    };
    registry.name = u"REGISTRY";
    for (const auto& hive : hives) {
        RegKey* key = &registry;
        std::u16string mount = hive.mount;
        const size_t cut = mount.find(u'\\');
        key = key->Child(mount.substr(0, cut), true)->Child(mount.substr(cut + 1), true);
        const std::string host = HostPath(u"\\Windows\\System32\\config\\" + std::u16string(hive.file));
        if (host.empty() || !LoadHive(*Contents(host), *key))
            log("warning: could not load hive " + Narrow(hive.file));
        file_cache_.erase(host);
    }
    // Logging a service account on does not work yet, and nothing here checks security, so a service
    // with an account of its own (".\\name") runs as the system like everything else.
    if (RegKey* services = FindKey(u"\\Registry\\Machine\\SYSTEM\\ControlSet001\\Services", false)) {
        const char16_t system_account[] = u"LocalSystem";
        const auto* bytes = reinterpret_cast<const uint8_t*>(system_account);
        for (auto& [name, service] : services->children)
            if (Value* account = service->Find(u"ObjectName"))
                if (account->data.size() > 4 && account->data[0] == '.' && account->data[2] == '\\')
                    account->data.assign(bytes, bytes + sizeof system_account);
    }
    // The HARDWARE hive exists only in memory: the real kernel builds it at every boot.
    RegKey* processor = &registry;
    for (const char16_t* part : {u"MACHINE", u"HARDWARE", u"DESCRIPTION", u"System",
                                 u"CentralProcessor", u"0"})
        processor = processor->Child(part, true);
    auto text = [&](const char16_t* name, const std::u16string& value) {
        const auto* bytes = reinterpret_cast<const uint8_t*>(value.c_str());
        processor->values.push_back({name, 1 /* REG_SZ */, {bytes, bytes + value.size() * 2 + 2}});
    };
    text(u"Identifier", u"ARM Family 7 Model D04 Revision 0");
    text(u"ProcessorNameString", u"Qualcomm Snapdragon 400");
    text(u"VendorIdentifier", u"Qualcomm Technologies Inc");
    processor->values.push_back({u"~MHz", 4 /* REG_DWORD */, {0xB0, 4, 0, 0}});
    // The factory image has no user profile, so DefApps has no UserAccountSid. CompClient asks
    // the security runtime for MobileUI's named-object prefix, and that lookup needs the SID.
    // ProfileList on this image only has the service accounts; our processes run as SYSTEM.
    if (RegKey* defapps = FindKey(
            u"\\Registry\\Machine\\Software\\Microsoft\\SecurityManager\\ApplicationAccounts\\DefApps",
            false)) {
        if (!defapps->Find(u"UserAccountSid")) {
            const uint8_t system_sid[12] = {1, 1, 0, 0, 0, 0, 0, 5, 18, 0, 0, 0};
            defapps->values.push_back({u"UserAccountSid", 3 /* REG_BINARY */,
                                       {system_sid, system_sid + sizeof system_sid}});
        }
    }
}

// MobileUI would create these. CompClient opens them by name after the compositor ClientCreate reply.
void PublishCompositorNamed(Kernel& kernel, const std::u16string& path) {
    const std::u16string folded = Fold(path);
    if (folded.find(u"COMPOSITOR{") == std::u16string::npos) return;
    std::u16string rest;
    if (kernel.Lookup(path, &rest) && rest.empty()) return;
    const bool state = folded.size() >= 6 && folded.compare(folded.size() - 6, 6, u".STATE") == 0;
    const bool event = folded.size() >= 5 && folded.compare(folded.size() - 5, 5, u"EVENT") == 0;
    if (!state && !event) return;
    size_t at = 1;
    while (at < path.size()) {
        const size_t cut = path.find(u'\\', at);
        if (cut == std::u16string::npos) break;
        const std::u16string prefix = path.substr(0, cut);
        if (!kernel.Lookup(prefix, &rest) || !rest.empty())
            kernel.Insert(prefix, std::make_shared<Directory>(), nullptr);
        at = cut + 1;
    }
    if (state) {
        auto section = std::make_shared<Section>();
        section->size = 0x10000;
        section->fd = AnonymousFile();
        if (section->fd < 0 || ftruncate(section->fd, section->size) != 0) return;
        // CompClient::Validate requires a non-zero hGpuSync at map offset 8.
        const uint32_t shared = 0xC0000000 + 4 * kernel.next_sync++;
        kernel.sync_objects[shared] = shared;
        if (pwrite(section->fd, &shared, 4, 8) != 4) return;
        // CreateSharedState returns map+4 as the buffer already on screen. ClaimNextBuffer
        // takes a different handle from map+0x10; DXGI treats a claim of the current handle
        // as occluded, and Present then refuses the frame.
        auto publish_surface = [&] {
            const uint32_t handle = 0x80000000 + 4 * (kernel.surfaces.size() + 1);
            kernel.surfaces[handle] = Kernel::Surface{0, 0, 720, 1280};
            return handle;
        };
        const uint32_t front = publish_surface(), next = publish_surface(), other = publish_surface();
        const uint32_t none = 0xFFFFFFFF;
        if (pwrite(section->fd, &front, 4, 4) != 4) return;
        if (pwrite(section->fd, &next, 4, 0x10) != 4) return;
        if (pwrite(section->fd, &none, 4, 0xBA0) != 4) return;
        if (pwrite(section->fd, &none, 4, 0xDA4) != 4) return;
        const bool first = kernel.compositor_states.empty();
        kernel.compositor_states.push_back({section, front, next, other});
        kernel.Insert(path, section, nullptr);
        if (first) {
            Kernel* self = &kernel;
            kernel.pumps.push_back([self] {
                for (Kernel::CompositorState& state : self->compositor_states) {
                    if (!state.section || state.section->fd < 0) continue;
                    uint32_t pending = 0;
                    if (pread(state.section->fd, &pending, 4, 0x58) != 4 || !pending) continue;
                    // The claimed buffer becomes the one on screen. DXGI keeps the handle it
                    // read at creation and treats a later claim of that handle as occluded, so
                    // the two buffers claimed after startup are the ones offered again.
                    const uint32_t presented = state.next;
                    state.front = presented;
                    state.next = state.other;
                    state.other = presented;
                    const uint32_t clear = 0;
                    if (pwrite(state.section->fd, &state.front, 4, 4) != 4) continue;
                    if (pwrite(state.section->fd, &state.next, 4, 0x10) != 4) continue;
                    // CompClient writes the current plane, then treats the present as finished
                    // only when map+0x5c names the other plane. Leaving the index unchanged
                    // makes PresentBufferEx return E_PENDING, and DXGI reports occluded.
                    uint32_t plane = 0;
                    if (pread(state.section->fd, &plane, 4, 0x5c) != 4) continue;
                    plane = plane ? 0 : 1;
                    if (pwrite(state.section->fd, &plane, 4, 0x5c) != 4) continue;
                    if (pwrite(state.section->fd, &clear, 4, 0x58) != 4) continue;
                    if (self->cleared_target && self->options.graphics) {
                        const uint32_t target = self->cleared_target;
                        self->ShowFrame([&] { self->options.graphics->Show(target); });
                    }
                    if (self->options.trace)
                        self->log(Format("compositor present front %x next %x", state.front, state.next));
                }
                return true;
            });
        }
    } else {
        auto object = std::make_shared<Event>();
        object->manual = true;
        object->set = true;
        kernel.Insert(path, object, nullptr);
    }
}

void Kernel::UpdateClock() {
    const int64_t up = Uptime(), now = SystemTime();
    for (const auto& p : processes) {
        if (p->ended) continue;
        auto time = [&](uint32_t offset, int64_t value) {  // KSYSTEM_TIME: low, high, high again
            const uint32_t words[3] = {static_cast<uint32_t>(value),
                                       static_cast<uint32_t>(value >> 32),
                                       static_cast<uint32_t>(value >> 32)};
            p->space.Write(kSharedData + offset, words, sizeof words);
        };
        time(0x08, up);
        time(0x14, now);
        time(0x320, up / 10000);  // tick count, in milliseconds
    }
}

// ---- scheduling -----------------------------------------------------------------------------

void Kernel::RunSlice(Thread& t) {
    Process& p = *t.process;
    auto& jit = *p.jit;
    jit.Regs() = t.context.regs;
    jit.ExtRegs() = t.context.ext;
    jit.SetCpsr(t.context.cpsr);
    jit.SetFpscr(t.context.fpscr);
    jit.ClearExclusiveState();
    p.running = &t;
    p.teb_register = t.teb;
    p.ticks = 200000;
    auto save = [&] {
        t.context.regs = jit.Regs();
        t.context.ext = jit.ExtRegs();
        t.context.cpsr = jit.Cpsr();
        t.context.fpscr = jit.Fpscr();
    };
    while (stop_.empty() && !t.ended && !p.ended && !t.wait && !t.suspend && p.ticks) {
        Dynarmic::HaltReason why{};
        if (p.image_name == watch_process_)
            why = WatchedStep(p);
        else
            why = jit.Run();
        jit.ClearHalt(Dynarmic::HaltReason::UserDefined1);
        jit.ClearHalt(Dynarmic::HaltReason::UserDefined2);
        if (p.counter_read) {
            const uint64_t cycles = std::chrono::steady_clock::now().time_since_epoch().count();
            jit.Regs()[0] = static_cast<uint32_t>(cycles);
            jit.Regs()[1] = static_cast<uint32_t>(cycles >> 32);
            jit.Regs()[15] = p.counter_read + 2;
            p.counter_read = 0;
            continue;
        }
        if (!p.fault.empty()) {
            // There is no exception dispatch yet, so a fault ends its process and no other.
            std::string regs;
            for (int i = 0; i < 15; i++) regs += Format(" r%d=%x", i, jit.Regs()[i]);
            events.push_back(Format("%s thread %u: %s at pc %s lr %s;%s", p.image_name.c_str(), t.id,
                                    p.fault.c_str(), p.Describe(jit.Regs()[15]).c_str(),
                                    p.Describe(jit.Regs()[14]).c_str(), regs.c_str()));
            log(events.back());
            const bool aborted = p.fault.rfind("fast fail", 0) == 0;
            p.fault.clear();
            EndProcess(p, aborted ? 0xC0000409 : kAccessViolation);
        } else if (Dynarmic::Has(why, Dynarmic::HaltReason::UserDefined2)) {
            save();
            SystemCall(p, t);
            // The call may have rewritten the context (NtContinue, a new wait).
            jit.Regs() = t.context.regs;
            jit.ExtRegs() = t.context.ext;
            jit.SetCpsr(t.context.cpsr);
        }
    }
    save();
    p.running = nullptr;
}

// Runs one instruction of the watched thread. Each time control comes back into the program's own
// image from somewhere else, logs the call site it returned to and the value it got.
Dynarmic::HaltReason Kernel::WatchedStep(Process& p) {
    auto& jit = *p.jit;
    const uint32_t from = jit.Regs()[15];
    const auto why = jit.Step();
    jit.ClearHalt(Dynarmic::HaltReason::Step);
    const uint32_t pc = jit.Regs()[15];
    const Process::Module* image = nullptr;
    for (const auto& m : p.modules)
        if (Fold(Widen(m.name)) == Fold(Widen(watch_module_))) image = &m;
    const bool inside = image && pc - image->base < image->size;
    bool& was_inside = watch_inside_[p.running->id];
    if (inside && !was_inside && (!watch_value_ || jit.Regs()[0] == *watch_value_))
        log(Format("WATCH %u returned to %s+0x%x with %x from %s", p.running->id, image->name.c_str(),
                   pc - image->base, jit.Regs()[0], p.Describe(from).c_str()));
    was_inside = inside;
    return why;
}

void Kernel::SystemCall(Process& p, Thread& t) {
    const uint32_t number = t.context.regs[12];
    const auto found = call_names_.find(number);
    const std::string name = found == call_names_.end() ? Format("#0x%x", number) : found->second;
    if (p.svc != 1) {
        Stop(Format("%s: svc #%u at %s", p.image_name.c_str(), p.svc,
                    p.Describe(t.context.regs[15]).c_str()));
        return;
    }
    calls[name]++;
    Call call{*this, p, t,
              {t.context.regs[0], t.context.regs[1], t.context.regs[2], t.context.regs[3]},
              t.context.regs[13]};
    const auto handler = handlers_.find(name);
    if (handler == handlers_.end()) {
        std::string args;
        for (int i = 0; i < 8; i++) args += Format(" %x", call.Arg(i));
        Stop(Format("%s: system call not implemented: %s (%s ) from %s", p.image_name.c_str(),
                    name.c_str(), args.c_str(), p.Describe(t.context.regs[14]).c_str()));
        return;
    }
    last_path.clear();
    const uint32_t status = handler->second(call);
    if (options.trace)
        log(Format("%s:%u %s(%x, %x, %x, %x, %x, %x, %x) = %s", p.image_name.c_str(), t.id,
                   name.c_str(), call.first[0], call.first[1], call.first[2], call.first[3],
                   call.Arg(4), call.Arg(5), call.Arg(6),
                   t.wait ? "wait" : Format("%08x", status).c_str()) +
            (last_path.empty() ? "" : "  " + Narrow(last_path)));
    if (options.trace) {  // the thread's last Win32 error and last converted status, when they change
        static std::map<uint32_t, std::pair<uint32_t, uint32_t>> seen;
        const std::pair now{p.space.Get<uint32_t>(t.teb + 0x34), p.space.Get<uint32_t>(t.teb + 0xBF4)};
        if (seen[t.id] != now) {
            seen[t.id] = now;
            log(Format("%s:%u   last error %x, last status %08x", p.image_name.c_str(), t.id,
                       now.first, now.second));
        }
    }
    if (t.wait) t.waiting_in = name;
    // NtContinue replaces the registers, including r0.
    else if (name != "NtContinue") t.context.regs[0] = status;
}

void Kernel::Schedule() {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(600);
    int64_t idle_since = 0;
    while (stop_.empty()) {
        bool ran = false, alive = false;
        UpdateClock();
        for (size_t i = 0; i < pumps.size(); i++) {
            const auto pump = pumps[i];  // it may add more
            if (!pump()) pumps.erase(pumps.begin() + i--);
        }
        for (size_t i = 0; i < processes.size() && stop_.empty(); i++) {
            const std::shared_ptr<Process> p = processes[i];
            for (size_t j = 0; j < p->threads.size() && stop_.empty(); j++) {
                const std::shared_ptr<Thread> t = p->threads[j];
                if (t->ended || p->ended) continue;
                alive = true;
                if (t->wait) {
                    const auto status = t->wait();
                    if (!status) continue;
                    t->wait = nullptr;
                    t->context.regs[0] = *status;
                }
                if (t->suspend) continue;
                RunSlice(*t);
                ran = true;
            }
        }
        if (!alive) return Stop("every thread has ended");
        if (std::chrono::steady_clock::now() > deadline) return Stop("ran for 600 seconds");
        if (ran) {
            idle_since = 0;
            continue;
        }
        // Everything is waiting. Timeouts may still fire; after two seconds call it settled.
        if (!idle_since) idle_since = Uptime();
        if (Uptime() - idle_since > 20000000) {
            if (then_started_ || options.then.empty()) return Stop("all threads are waiting");
            then_started_ = true;
            uint32_t status = 0;
            const auto extra = CreateProcess(u"\\SystemRoot\\System32\\" + Widen(options.then), 0, &status);
            if (!extra) return Stop(Format("cannot start %s: %08x", options.then.c_str(), status));
            InitParameters(*extra, u"");
            CreateThread(*extra, EntryPoint(*extra), extra->peb, 0, false);
            idle_since = 0;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

RunResult Kernel::Run() {
    LoadSystem();
    BuildNamespace();

    uint32_t status = 0;
    const std::u16string image = u"\\SystemRoot\\System32\\" + Widen(options.program);
    auto first = CreateProcess(image, 0, &status);
    if (!first) return {false, Format("cannot start %s: %08x", options.program.c_str(), status)};
    // Learn the call numbers from ntdll's own stubs: mov r12, #n ; svc #1 ; bx lr.
    for (const auto& [symbol, address] : ntdll_.exports) {
        if (symbol.rfind("Nt", 0) != 0) continue;
        const uint32_t at = address & ~1u;
        const uint16_t a = first->space.Get<uint16_t>(at), b = first->space.Get<uint16_t>(at + 2);
        if (first->space.Get<uint32_t>(at + 4) != 0x4770DF01 || ((b >> 8) & 15) != 12) continue;
        const uint32_t i = (a >> 10) & 1, imm3 = (b >> 12) & 7, imm8 = b & 0xFF;
        const uint32_t code = i << 11 | imm3 << 8 | imm8;
        uint32_t number;
        if ((a & 0xFBF0) == 0xF240) {  // MOVW
            number = (a & 15u) << 12 | code;
        } else if ((a & 0xFBFF) == 0xF04F && code < 0x100) {
            number = imm8;
        } else if ((a & 0xFBFF) == 0xF04F && code >= 0x400) {  // rotated byte
            const uint32_t rotate = code >> 7, value = 0x80 | (code & 0x7F);
            number = value >> rotate | value << (32 - rotate);
        } else {
            continue;
        }
        call_names_[number] = symbol;
    }
    InitParameters(*first, u"");
    CreateThread(*first, EntryPoint(*first), first->peb, 0, false);

    Schedule();

    std::string summary;
    for (const std::string& e : events) summary += e + "\n";
    int total = 0;
    for (const auto& [name, count] : calls) total += count;
    summary += Format("%d system calls (%zu different)\n", total, calls.size());
    if (frames > 1)
        summary += Format("%u frames shown, %.1f a second (%.1f without the time spent showing them)\n",
                          frames, (frames - 1) * 1e7 / (last_frame - first_frame + 1),
                          (frames - 1) * 1e7 / (last_frame - first_frame - showing + 1));
    summary += "ended: " + stop_;
    bool ok = first->ended && !first->exit_status;
    for (const auto& p : processes) {
        if (p->ended) {
            summary += Format("\n  %s (id %u) exited with status %08x", p->image_name.c_str(), p->id,
                              p->exit_status);
            continue;
        }
        summary += Format("\n  %s (id %u) is running", p->image_name.c_str(), p->id);
        for (const auto& t : p->threads)
            if (!t->ended && t->wait)
                summary += Format("\n    thread %u waits in %s", t->id, t->waiting_in.c_str());
    }
    return {ok, summary};
}

}  // namespace rj
