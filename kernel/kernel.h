// The user-mode NT kernel: objects, processes, threads and a scheduler. Guest processes all live
// in this one host process and their threads take turns on one host thread.
#pragma once
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "dynarmic/interface/A32/a32.h"
#include "dynarmic/interface/exclusive_monitor.h"
#include "memory.h"
#include "regf.h"

namespace rj {

// NTSTATUS values used.
constexpr uint32_t kSuccess = 0;
constexpr uint32_t kTimeout = 0x102;
constexpr uint32_t kPending = 0x103;
constexpr uint32_t kObjectNameExists = 0x40000000;
constexpr uint32_t kImageNotAtBase = 0x40000003;
constexpr uint32_t kBufferOverflow = 0x80000005;
constexpr uint32_t kNoMoreFiles = 0x80000006;
constexpr uint32_t kNoMoreEntries = 0x8000001A;
constexpr uint32_t kNotImplemented = 0xC0000002;
constexpr uint32_t kInvalidInfoClass = 0xC0000003;
constexpr uint32_t kInfoLengthMismatch = 0xC0000004;
constexpr uint32_t kAccessViolation = 0xC0000005;
constexpr uint32_t kInvalidHandle = 0xC0000008;
constexpr uint32_t kInvalidParameter = 0xC000000D;
constexpr uint32_t kNoSuchFile = 0xC000000F;
constexpr uint32_t kEndOfFile = 0xC0000011;
constexpr uint32_t kNoMemory = 0xC0000017;
constexpr uint32_t kAccessDenied = 0xC0000022;
constexpr uint32_t kBufferTooSmall = 0xC0000023;
constexpr uint32_t kObjectTypeMismatch = 0xC0000024;
constexpr uint32_t kNameNotFound = 0xC0000034;
constexpr uint32_t kNameCollision = 0xC0000035;
constexpr uint32_t kPathNotFound = 0xC000003A;
constexpr uint32_t kNoToken = 0xC000007C;
constexpr uint32_t kNotSupported = 0xC00000BB;

constexpr uint32_t kMemCommit = 0x1000, kMemReserve = 0x2000, kMemDecommit = 0x4000,
                   kMemRelease = 0x8000, kMemFree = 0x10000, kMemPrivate = 0x20000,
                   kMemMapped = 0x40000, kMemImage = 0x1000000;
constexpr uint32_t kReadWrite = 4, kExecuteRead = 0x20;
constexpr uint32_t kSharedData = 0x7FFE0000;  // KUSER_SHARED_DATA

using Log = std::function<void(const std::string&)>;
std::string Format(const char* format, ...);
std::string Narrow(const std::u16string& text);
std::u16string Widen(const std::string& text);
int64_t SystemTime();  // 100 ns units since 1601

// ---- objects --------------------------------------------------------------------------------

struct Object {
    virtual ~Object() = default;
    virtual const char* Type() const = 0;
    // Waitable objects report whether a wait would succeed now, and consume the signal.
    virtual bool Signaled() const { return false; }
    virtual void Consume(uint32_t /*thread_id*/) {}
    std::u16string name;  // full path, if named
};
using Ref = std::shared_ptr<Object>;

struct Directory : Object {
    const char* Type() const override { return "Directory"; }
    std::map<std::u16string, Ref> entries;  // by folded name
    std::map<std::u16string, std::u16string> spelling;
};
struct SymbolicLink : Object {
    const char* Type() const override { return "SymbolicLink"; }
    std::u16string target;
};
struct Event : Object {
    const char* Type() const override { return "Event"; }
    bool manual = true, set = false;
    bool Signaled() const override { return set; }
    void Consume(uint32_t) override { if (!manual) set = false; }
};
struct Mutant : Object {
    const char* Type() const override { return "Mutant"; }
    uint32_t owner = 0, count = 0;
    bool Signaled() const override { return !owner; }
    void Consume(uint32_t thread) override { owner = thread, count++; }
};
struct Semaphore : Object {
    const char* Type() const override { return "Semaphore"; }
    int32_t count = 0, limit = 1;
    bool Signaled() const override { return count > 0; }
    void Consume(uint32_t) override { count--; }
};
struct KeyObject : Object {
    const char* Type() const override { return "Key"; }
    RegKey* key = nullptr;
};
struct FileObject : Object {
    const char* Type() const override { return "File"; }
    std::string host;        // path on the host; empty for devices
    std::u16string path;     // path on the volume, starting with a backslash
    bool directory = false, pipe = false;
    uint64_t position = 0;
    size_t listed = 0;       // directory enumeration position
    std::vector<std::u16string> listing;
    bool Signaled() const override { return true; }
};
struct Section : Object {
    ~Section() override;
    const char* Type() const override { return "Section"; }
    uint64_t size = 0;
    uint32_t protect = kReadWrite;
    int fd = -1;                                        // data sections
    std::shared_ptr<const std::vector<uint8_t>> image;  // image sections: the file
    std::u16string image_path;
};
struct Completion {
    uint32_t key = 0, context = 0, status = 0, information = 0;
};
struct IoCompletion : Object {
    const char* Type() const override { return "IoCompletion"; }
    std::deque<Completion> queue;
    bool Signaled() const override { return !queue.empty(); }
};
struct Token : Object {
    const char* Type() const override { return "Token"; }
    struct Group {
        std::vector<uint8_t> sid;
        uint32_t attributes;
    };
    std::vector<Group> groups;  // empty: the kernel's own list
};
struct Timer : Object {
    const char* Type() const override { return "Timer"; }
    bool set = false;
    int64_t due = 0, period = 0;  // system time units
    bool Signaled() const override { return set || (due && SystemTime() >= due); }
    void Consume(uint32_t) override { due = period && due ? due + period : 0; }
};

class Kernel;
struct Process;

struct Context {
    std::array<uint32_t, 16> regs{};
    std::array<uint32_t, 64> ext{};
    uint32_t cpsr = 0x30, fpscr = 0;
};

struct Thread : Object {
    const char* Type() const override { return "Thread"; }
    uint32_t id = 0, teb = 0, suspend = 0, exit_status = 0;
    bool ended = false, alerted = false, impersonating = false;
    const int64_t created = SystemTime();
    Process* process = nullptr;
    Context context;
    // Set while a system call is waiting. Returns the status once the wait is over.
    std::function<std::optional<uint32_t>()> wait;
    std::string waiting_in;
    bool Signaled() const override { return ended; }
};

// ---- processes ------------------------------------------------------------------------------

struct Image {
    uint32_t base = 0, size = 0, entry = 0;
    uint16_t subsystem = 0;
    std::map<std::string, uint32_t> exports;  // name -> address, Thumb bit set for code
};

struct Process : Object, Dynarmic::A32::UserCallbacks {
    explicit Process(Kernel& kernel);
    ~Process() override;
    const char* Type() const override { return "Process"; }
    bool Signaled() const override { return ended; }

    Kernel& kernel;
    uint32_t id = 0, parent_id = 0, peb = 0, teb_register = 0, pcr_register = 0, session = 0;
    bool ended = false;
    uint32_t exit_status = 0;
    std::string image_name;
    std::u16string image_path;
    AddressSpace space;
    std::map<uint32_t, Ref> handles;
    uint32_t next_handle = 4;
    std::map<uint32_t, Ref> views;  // mapped section base -> section
    struct Module {
        uint32_t base, size;
        std::string name;
    };
    std::vector<Module> modules;
    std::vector<std::shared_ptr<Thread>> threads;

    uint32_t AddHandle(Ref object) {
        handles[next_handle] = std::move(object);
        next_handle += 4;
        return next_handle - 4;
    }
    uint32_t Allocate(uint32_t size, uint32_t protect = kReadWrite);
    std::string Describe(uint32_t address) const;

    std::unique_ptr<Dynarmic::A32::Jit> jit;
    Dynarmic::ExclusiveMonitor monitor{1};
    Thread* running = nullptr;
    uint64_t ticks = 0;
    uint32_t svc = 0;
    std::string fault;
    uint32_t counter_read = 0;  // address of a trapped cycle counter read, if one is pending

private:
    template <typename T> T Load(uint32_t a);
    template <typename T> void Store(uint32_t a, T v);
    void Fault(const std::string& why);
    uint8_t MemoryRead8(uint32_t a) override;
    uint16_t MemoryRead16(uint32_t a) override;
    uint32_t MemoryRead32(uint32_t a) override;
    uint64_t MemoryRead64(uint32_t a) override;
    std::optional<uint32_t> MemoryReadCode(uint32_t a) override;
    void MemoryWrite8(uint32_t a, uint8_t v) override;
    void MemoryWrite16(uint32_t a, uint16_t v) override;
    void MemoryWrite32(uint32_t a, uint32_t v) override;
    void MemoryWrite64(uint32_t a, uint64_t v) override;
    bool MemoryWriteExclusive8(uint32_t a, uint8_t v, uint8_t) override;
    bool MemoryWriteExclusive16(uint32_t a, uint16_t v, uint16_t) override;
    bool MemoryWriteExclusive32(uint32_t a, uint32_t v, uint32_t) override;
    bool MemoryWriteExclusive64(uint32_t a, uint64_t v, uint64_t) override;
    void InterpreterFallback(uint32_t pc, size_t) override;
    void CallSVC(uint32_t number) override;
    void ExceptionRaised(uint32_t pc, Dynarmic::A32::Exception e) override;
    void AddTicks(uint64_t n) override;
    uint64_t GetTicksRemaining() override;
};

// ---- a system call in progress --------------------------------------------------------------

struct Call {
    Kernel& kernel;
    Process& process;
    Thread& thread;
    std::array<uint32_t, 4> first;  // r0-r3 as the caller passed them
    uint32_t sp;

    uint32_t Arg(int i) const {
        return i < 4 ? first[i] : process.space.Get<uint32_t>(sp + 4 * (i - 4));
    }
    AddressSpace& Memory() const { return process.space; }
    bool Out(uint32_t address, uint32_t value) const {
        return !address || process.space.Put(address, value);
    }
    std::u16string Text(uint32_t unicode_string) const;
    // The full object path an OBJECT_ATTRIBUTES names, relative to its root handle if it has one.
    std::u16string Path(uint32_t attributes) const;
    // Copies a fixed-size answer and reports its length.
    uint32_t Reply(uint32_t buffer, uint32_t length, uint32_t returned, const void* data,
                   uint32_t size) const;
    // Looks up a handle. The pseudo-handles for the current process and thread work too.
    Ref Handle(uint32_t handle) const;
    template <typename T> std::shared_ptr<T> As(uint32_t handle) const {
        return std::dynamic_pointer_cast<T>(Handle(handle));
    }
    bool Return(uint32_t handle_pointer, Ref object) const {
        return Out(handle_pointer, process.AddHandle(std::move(object)));
    }
    // Suspends the caller until poll() gives a status.
    uint32_t Wait(std::function<std::optional<uint32_t>()> poll) const;
};

using Handler = std::function<uint32_t(Call&)>;
using HandlerTable = std::map<std::string, Handler>;

void RegisterMemoryCalls(HandlerTable&);
void RegisterObjectCalls(HandlerTable&);
void RegisterRegistryCalls(HandlerTable&);
void RegisterFileCalls(HandlerTable&);
void RegisterProcessCalls(HandlerTable&);
void RegisterPortCalls(HandlerTable&);
void RegisterWindowCalls(HandlerTable&);
Ref MakeKernelPort();
// Names and addresses of an image's exports, from its export directory at `e`.
std::map<std::string, uint32_t> Exports(AddressSpace& space, uint32_t base, uint32_t e);
class NtosHost;  // ntoskrnl.cpp
int AnonymousFile();  // for memory shared between guest processes
// CompClient opens compositor events and the per-client State map after ClientCreate.
void PublishCompositorNamed(Kernel& kernel, const std::u16string& path);

// ---- the kernel -----------------------------------------------------------------------------

// The host's GPU, for our graphics driver. A target is a 2D image it can clear and show.
struct Graphics {
    virtual ~Graphics() = default;
    virtual bool Create(uint32_t target, uint32_t width, uint32_t height) = 0;
    virtual void Clear(uint32_t target, const float rgba[4]) = 0;
    // Clip-space x,y pairs. The triangle is filled in the given colour.
    virtual void Draw(uint32_t target, const float* xy, uint32_t vertices, const float rgba[4]) = 0;
    // A full frame of packed pixels, red in bits 16-23, as the software target stores them.
    virtual void Write(uint32_t target, const uint32_t* pixels) = 0;
    virtual void Show(uint32_t target) = 0;
};

struct Options {
    std::shared_ptr<Graphics> graphics;
    std::string root;      // directory holding the image's C: volume
    std::string program;   // image path under C:, with backslashes
    std::string then;      // a debugging aid: a program to start once the boot has settled
    std::vector<std::string> overlays;  // host files to appear in system32: our own programs
    bool trace = false;
    // "process[:module[:value]]": single-step that process and log each return into the module
    // (the program itself by default), or only returns of the given hex value.
    std::string watch;
    // Shows a finished frame: rows of 32-bit pixels, blue in the low byte.
    std::function<void(const uint32_t* pixels, uint32_t width, uint32_t height)> present;
};

struct RunResult {
    bool ok = false;
    std::string summary;
};

class Kernel {
public:
    Kernel(const Options& options, const Log& log);
    ~Kernel();
    RunResult Run();

    const Options options;
    const Log log;

    // Object namespace. Lookup follows symbolic links. If the walk reaches a file system or the
    // registry, `rest` receives the remaining path.
    std::shared_ptr<Directory> root;
    Ref Lookup(const std::u16string& path, std::u16string* rest, bool follow_last = true);
    uint32_t Insert(const std::u16string& path, Ref object, Ref* existing);
    void Remove(const std::u16string& path);

    RegKey registry;  // the \Registry key
    RegKey* FindKey(const std::u16string& path, bool create, uint32_t* created = nullptr);

    // Files of the C: volume.
    std::string HostPath(const std::u16string& volume_path) const;  // empty if absent
    std::shared_ptr<const std::vector<uint8_t>> Contents(const std::string& host_path);

    // Processes and threads.
    std::vector<std::shared_ptr<Process>> processes;
    std::shared_ptr<Process> CreateProcess(const std::u16string& image_nt_path, uint32_t parent,
                                           uint32_t* status);
    void InitParameters(Process& process, const std::u16string& command_line);
    static uint32_t EntryPoint(const Process& process);
    std::shared_ptr<Thread> CreateThread(Process& process, uint32_t start, uint32_t argument,
                                         uint32_t stack_size, bool suspended);
    void EndThread(Thread& thread, uint32_t status);
    void EndProcess(Process& process, uint32_t status);
    uint32_t MapImage(Process& process, const std::vector<uint8_t>& file, const std::string& name,
                      uint32_t* base);  // kSuccess or kImageNotAtBase
    const Image& Ntdll() const { return ntdll_; }
    // Asks the image's own kernel code about system policy (ntoskrnl.cpp).
    uint32_t PolicyQuery(const std::vector<uint8_t>& in, uint32_t capacity, std::vector<uint8_t>* out);

    void Stop(const std::string& why);
    std::map<std::string, int> calls;
    mutable std::u16string last_path;  // named by the current call, for the trace
    // Run between time slices; one that returns false is dropped.
    std::vector<std::function<bool()>> pumps;
    std::vector<std::string> events;  // process creations and the like, for the summary

private:
    void LoadSystem();
    void BuildNamespace();
    void Schedule();
    void RunSlice(Thread& thread);
    void SystemCall(Process& process, Thread& thread);
    Dynarmic::HaltReason WatchedStep(Process& process);
    std::string watch_process_, watch_module_;
    std::optional<uint32_t> watch_value_;
    bool then_started_ = false;
public:
    // Drawing surfaces by handle, and the frames shown so far (sys_window.cpp).
    struct Surface {
        uint32_t process = 0, memory = 0, width = 0, height = 0;
    };
    std::map<uint32_t, Surface> surfaces;
    uint32_t cleared_target = 0;  // last GPU target the driver cleared; shown when the compositor presents
    // One published compositor State mapping. CompClient presents by setting map+0x58 and
    // waiting until the compositor clears it and offers the next buffer at map+0x10.
    struct CompositorState {
        std::shared_ptr<Section> section;
        uint32_t front = 0, next = 0, other = 0;
    };
    std::vector<CompositorState> compositor_states;
    // Shared GPU synchronisation objects. CompClient's State map stores one as hGpuSync.
    uint32_t next_sync = 1;
    std::map<uint32_t, uint32_t> sync_objects;  // local or shared handle -> shared handle
    std::map<std::u16string, uint16_t> atoms;  // sys_object.cpp
    std::set<std::u16string> pipes;            // named pipes servers have made, by folded path
    std::vector<uint32_t> frame;
    uint32_t frames = 0;
    int64_t first_frame = 0, last_frame = 0, showing = 0;  // 100 ns units
    // Runs the showing of one frame and keeps the figures about it.
    void ShowFrame(const std::function<void()>& show);
private:
    std::map<uint32_t, bool> watch_inside_;  // by thread id
    void UpdateClock();

    std::shared_ptr<NtosHost> ntos_;
    std::map<uint32_t, std::string> call_names_;
    HandlerTable handlers_;
    Image ntdll_;
    std::shared_ptr<const std::vector<uint8_t>> ntdll_file_;
    std::map<std::string, std::shared_ptr<const std::vector<uint8_t>>> file_cache_;
    mutable std::map<std::string, std::map<std::u16string, std::string>> directory_cache_;
    uint32_t next_id_ = 4;
    std::string stop_;
};

std::vector<uint8_t> ReadHostFile(const std::string& path);

}  // namespace rj
