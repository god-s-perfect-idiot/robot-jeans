#include "runner.h"

#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

#include "bench.h"
#include "dynarmic/interface/A32/a32.h"

namespace {

constexpr uint32_t kImageBase = 0x10000;    // must match guest.ld
constexpr uint32_t kReturnStub = 0x100000;  // holds "svc #0"
constexpr uint32_t kStackTop = 0x400000;
constexpr uint32_t kStackBytes = 1u << 20;
constexpr uint32_t kScratch = 0x1000000;
constexpr uint32_t kGuestTop = kScratch + BENCH_SCRATCH_BYTES;
constexpr int kRepeats = 5;
const char* const kNames[BENCH_COUNT] = {"integer", "copy",  "chase", "float",
                                         "branch",  "calls", "sort"};

// Guest memory is one 4 GB reservation; only the parts the benchmark uses are accessible.
struct Env final : Dynarmic::A32::UserCallbacks {
    uint8_t* base = nullptr;
    Dynarmic::A32::Jit* jit = nullptr;
    bool failed = false;

    // Reached only if the translator cannot use the direct path.
    template <typename T> T Read(uint32_t a) {
        T v{};
        if (uint64_t{a} + sizeof(T) <= kGuestTop) std::memcpy(&v, base + a, sizeof(T));
        else Fail();
        return v;
    }
    template <typename T> void Write(uint32_t a, T v) {
        if (uint64_t{a} + sizeof(T) <= kGuestTop) std::memcpy(base + a, &v, sizeof(T));
        else Fail();
    }
    void Fail() {
        failed = true;
        jit->HaltExecution();
    }

    uint8_t MemoryRead8(uint32_t a) override { return Read<uint8_t>(a); }
    uint16_t MemoryRead16(uint32_t a) override { return Read<uint16_t>(a); }
    uint32_t MemoryRead32(uint32_t a) override { return Read<uint32_t>(a); }
    uint64_t MemoryRead64(uint32_t a) override { return Read<uint64_t>(a); }
    void MemoryWrite8(uint32_t a, uint8_t v) override { Write(a, v); }
    void MemoryWrite16(uint32_t a, uint16_t v) override { Write(a, v); }
    void MemoryWrite32(uint32_t a, uint32_t v) override { Write(a, v); }
    void MemoryWrite64(uint32_t a, uint64_t v) override { Write(a, v); }
    void InterpreterFallback(uint32_t, size_t) override { Fail(); }
    void CallSVC(uint32_t) override { jit->HaltExecution(); }
    void ExceptionRaised(uint32_t, Dynarmic::A32::Exception) override { Fail(); }
    void AddTicks(uint64_t) override {}
    uint64_t GetTicksRemaining() override { return 1; }
};

double Millis(const std::function<void()>& f) {
    auto t0 = std::chrono::steady_clock::now();
    f();
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

std::string Format(const char* fmt, ...) {
    char buf[256];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, args);
    va_end(args);
    return buf;
}

using PageTable = std::array<uint8_t*, Dynarmic::A32::UserConfig::NUM_PAGE_TABLE_ENTRIES>;

// page_table == nullptr selects "fastmem": guest address + base, with host faults as the guard.
// The page table is what a phone with 16 KB pages needs for Windows' 4 KB pages.
// relaxed_fp trades exact ARM NaN and rounding behaviour for speed.
std::unique_ptr<Dynarmic::A32::Jit> MakeJit(Env& env, PageTable* page_table, bool relaxed_fp) {
    Dynarmic::A32::UserConfig config;
    config.callbacks = &env;
    config.arch_version = Dynarmic::A32::ArchVersion::v7;
    config.enable_cycle_counting = false;
    config.always_little_endian = true;
    config.code_cache_size = 32 * 1024 * 1024;
    if (relaxed_fp) {
        config.unsafe_optimizations = true;
        config.optimizations |= Dynarmic::OptimizationFlag::Unsafe_InaccurateNaN |
                                Dynarmic::OptimizationFlag::Unsafe_ReducedErrorFP |
                                Dynarmic::OptimizationFlag::Unsafe_IgnoreStandardFPCRValue;
    }
    if (page_table) config.page_table = page_table;
    else config.fastmem_pointer = reinterpret_cast<uintptr_t>(env.base);
    auto jit = std::make_unique<Dynarmic::A32::Jit>(config);
    env.jit = jit.get();
    return jit;
}

uint32_t CallGuest(Env& env, Dynarmic::A32::Jit& jit, int kernel) {
    uint32_t entry;
    std::memcpy(&entry, env.base + kImageBase + 4 * kernel, 4);
    jit.Regs().fill(0);
    jit.Regs()[0] = kScratch;
    jit.Regs()[13] = kStackTop;
    jit.Regs()[14] = kReturnStub | 1;
    jit.Regs()[15] = entry & ~1u;
    jit.SetCpsr(0x30);  // user mode, Thumb
    jit.ClearHalt(Dynarmic::HaltReason::UserDefined1);
    jit.Run();
    return jit.Regs()[0];
}

}  // namespace

bool RunBenchmarks(const std::vector<unsigned char>& image,
                   const std::function<void(const std::string&)>& line) {
    const size_t reserve = (size_t{1} << 32) + (1u << 20);
    void* mem = mmap(nullptr, reserve, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (mem == MAP_FAILED) {
        line("ERROR: cannot reserve 4 GB of address space");
        return false;
    }
    Env env;
    env.base = static_cast<uint8_t*>(mem);

    // Each region is a multiple of 64 KB, so host page size (4 KB or 16 KB) does not matter.
    struct Region { uint32_t start, size; };
    const Region regions[] = {
        {kImageBase, 0x80000},
        {kReturnStub, 0x10000},
        {kStackTop - kStackBytes, kStackBytes},
        {kScratch, BENCH_SCRATCH_BYTES},
    };
    auto page_table = std::make_unique<PageTable>();
    page_table->fill(nullptr);
    for (const Region& r : regions) {
        if (mprotect(env.base + r.start, r.size, PROT_READ | PROT_WRITE) != 0) {
            line("ERROR: mprotect failed");
            munmap(mem, reserve);
            return false;
        }
        for (uint32_t a = r.start; a < r.start + r.size; a += 0x1000)
            (*page_table)[a >> 12] = env.base + a;
    }
    std::memcpy(env.base + kImageBase, image.data(), std::min<size_t>(image.size(), 0x80000));
    const uint16_t svc0 = 0xdf00;
    std::memcpy(env.base + kReturnStub, &svc0, 2);

    std::vector<uint8_t> native_scratch(BENCH_SCRATCH_BYTES);
    line(Format("host page size %ld bytes", sysconf(_SC_PAGESIZE)));
    line("times in ms, best of 5; x = slowdown against native arm64");
    line("kernel    native | fastmem   x  (first) | pagetable   x | relaxed-fp   x");

    bool ok = true;
    double log_mode[3] = {};
    for (int k = 0; k < BENCH_COUNT; k++) {
        uint32_t want = 0;
        double native = 1e30;
        for (int r = 0; r < kRepeats; r++)
            native = std::min(native, Millis([&] { want = bench_kernels[k](native_scratch.data()); }));

        double best[3] = {1e30, 1e30, 1e30}, first = 0;
        for (int mode = 0; mode < 3; mode++) {
            auto jit = MakeJit(env, mode == 1 ? page_table.get() : nullptr, mode == 2);
            for (int r = 0; r < kRepeats; r++) {
                uint32_t got = 0;
                double ms = Millis([&] { got = CallGuest(env, *jit, k); });
                if (mode == 0 && r == 0) first = ms;  // includes translation
                best[mode] = std::min(best[mode], ms);
                if (env.failed || got != want) {
                    line(Format("%s: WRONG result %08x, native %08x", kNames[k], got, want));
                    ok = false;
                    env.failed = false;
                }
            }
        }
        for (int mode = 0; mode < 3; mode++) log_mode[mode] += __builtin_log(best[mode] / native);
        line(Format("%-8s %7.1f | %7.1f %4.1f (%6.1f) | %9.1f %4.1f | %10.1f %4.1f", kNames[k],
                    native, best[0], best[0] / native, first, best[1], best[1] / native, best[2],
                    best[2] / native));
    }
    line(Format("geometric mean slowdown: fastmem %.2f, page table %.2f, relaxed fp %.2f",
                __builtin_exp(log_mode[0] / BENCH_COUNT), __builtin_exp(log_mode[1] / BENCH_COUNT),
                __builtin_exp(log_mode[2] / BENCH_COUNT)));
    line(ok ? "all checksums match" : "CHECKSUM FAILURES");
    munmap(mem, reserve);
    return ok;
}
