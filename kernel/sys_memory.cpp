// Virtual memory calls.
#include "kernel.h"

namespace rj {
namespace {

// The process a handle argument names; memory calls can target another process.
std::shared_ptr<Process> Target(Call& c, uint32_t handle) { return c.As<Process>(handle); }

uint32_t Allocate(Call& c, uint32_t base_ptr, uint32_t size_ptr, uint32_t type, uint32_t protect) {
    const auto target = Target(c, c.Arg(0));
    if (!target) return kInvalidHandle;
    AddressSpace& space = target->space;
    uint32_t base = c.Memory().Get<uint32_t>(base_ptr), size = c.Memory().Get<uint32_t>(size_ptr);
    if (!size) return kInvalidParameter;
    const uint32_t end = (base + size + kPage - 1) & ~(kPage - 1);
    base &= ~(kPage - 1);
    size = base ? end - base : (size + kPage - 1) & ~(kPage - 1);
    if ((type & kMemReserve) || (!base && (type & kMemCommit))) {
        base = space.Reserve(base, size, protect, kMemPrivate);
        if (!base) return kNoMemory;
    } else if (!base || base >= kUserTop || !space.page(base).allocation) {
        return kInvalidParameter;
    }
    if ((type & kMemCommit) && !space.Commit(base, size, protect)) return kNoMemory;
    return c.Out(base_ptr, base) && c.Out(size_ptr, size) ? kSuccess : kAccessViolation;
}

uint32_t Free(Call& c) {
    const auto target = Target(c, c.Arg(0));
    if (!target) return kInvalidHandle;
    AddressSpace& space = target->space;
    const uint32_t base_ptr = c.Arg(1), size_ptr = c.Arg(2), type = c.Arg(3);
    const uint32_t base = c.Memory().Get<uint32_t>(base_ptr) & ~(kPage - 1);
    uint32_t size = c.Memory().Get<uint32_t>(size_ptr);
    if (base >= kUserTop || !space.page(base).allocation) return kInvalidParameter;
    if (type != kMemRelease && type != kMemDecommit) return kInvalidParameter;
    if (!size) {  // everything from here: only valid at the start of a reservation
        if (base != space.page(base).allocation) return kInvalidParameter;
        size = space.SizeFrom(base);
    }
    size = (size + kPage - 1) & ~(kPage - 1);
    if (size > space.SizeFrom(base)) return kInvalidParameter;
    if (type == kMemRelease) space.Release(base, size);
    else space.Decommit(base, size);
    return c.Out(base_ptr, base) && c.Out(size_ptr, size) ? kSuccess : kAccessViolation;
}

uint32_t Query(Call& c) {
    const auto target = Target(c, c.Arg(0));
    if (!target) return kInvalidHandle;
    AddressSpace& space = target->space;
    const uint32_t address = c.Arg(1) & ~(kPage - 1), kind = c.Arg(2);
    if (address >= kUserTop) return kInvalidParameter;
    const auto first = space.page(address);
    if (kind == 3) {  // MemoryRegionInformation: the whole reservation around an address
        if (!first.allocation) return kInvalidParameter;
        const uint32_t size = space.SizeFrom(first.allocation);
        uint32_t committed = 0;
        for (uint32_t a = first.allocation; a < first.allocation + size; a += kPage)
            if (space.page(a).protect) committed += kPage;
        const uint32_t info[5] = {first.allocation, first.allocation_protect,
                                  first.type == kMemImage ? 4u : 1u, size, committed};
        const uint32_t length = c.Arg(4), n = std::min<uint32_t>(length, sizeof info);
        if (length < 16) return kInfoLengthMismatch;
        return c.Reply(c.Arg(3), n, c.Arg(5), info, n);
    }
    if (kind == 2) {  // the file an image or view came from, as a UNICODE_STRING
        std::u16string path;
        for (const auto& m : target->modules)
            if (m.base == first.allocation)
                path = u"\\Device\\HarddiskVolume1\\Windows\\System32\\" + Widen(m.name);
        if (path.empty()) return 0xC0000098;  // not a mapped file
        const uint32_t bytes = path.size() * 2, size = 8 + bytes + 2, buffer = c.Arg(3);
        c.Out(c.Arg(5), size);
        if (c.Arg(4) < size) return kBufferOverflow;
        c.Memory().Put<uint16_t>(buffer, bytes);
        c.Memory().Put<uint16_t>(buffer + 2, bytes + 2);
        c.Memory().Put<uint32_t>(buffer + 4, buffer + 8);
        c.Memory().Write(buffer + 8, path.c_str(), bytes + 2);
        return kSuccess;
    }
    if (kind != 0) return kInvalidInfoClass;
    uint32_t end = address + kPage;
    while (end < kUserTop) {
        const auto& p = space.page(end);
        if (p.allocation != first.allocation || p.protect != first.protect) break;
        end += kPage;
    }
    uint32_t info[7] = {address, first.allocation, first.allocation_protect, end - address, 0, 0, 0};
    info[4] = !first.allocation ? kMemFree : first.protect ? kMemCommit : kMemReserve;
    info[5] = first.allocation ? first.protect : 1;  // PAGE_NOACCESS when free
    info[6] = first.type;
    return c.Reply(c.Arg(3), c.Arg(4), c.Arg(5), info, sizeof info);
}

uint32_t Protect(Call& c) {
    const auto target = Target(c, c.Arg(0));
    if (!target) return kInvalidHandle;
    AddressSpace& space = target->space;
    const uint32_t base_ptr = c.Arg(1), size_ptr = c.Arg(2), protect = c.Arg(3);
    const uint32_t address = c.Memory().Get<uint32_t>(base_ptr);
    const uint32_t size = c.Memory().Get<uint32_t>(size_ptr);
    if (!space.Committed(address, size)) return kInvalidParameter;
    const uint32_t base = address & ~(kPage - 1);
    const uint32_t length = ((address + size + kPage - 1) & ~(kPage - 1)) - base;
    const uint32_t old = space.page(base).protect;
    if (!space.page(base).shared) space.Commit(base, length, protect);
    return c.Out(base_ptr, base) && c.Out(size_ptr, length) && c.Out(c.Arg(4), old)
               ? kSuccess : kAccessViolation;
}

uint32_t Copy(Call& c, bool write) {
    const auto target = Target(c, c.Arg(0));
    if (!target) return kInvalidHandle;
    const uint32_t remote = c.Arg(1), local = c.Arg(2), size = c.Arg(3);
    if (size > (64u << 20)) return kInvalidParameter;
    std::vector<uint8_t> data(size);
    const bool read = write ? c.Memory().Read(local, data.data(), size)
                            : target->space.Read(remote, data.data(), size);
    const bool done = read && (write ? target->space.Write(remote, data.data(), size)
                                     : c.Memory().Write(local, data.data(), size));
    if (!done) return kAccessViolation;
    c.Out(c.Arg(4), size);
    return kSuccess;
}

}  // namespace

void RegisterMemoryCalls(HandlerTable& t) {
    t["NtAllocateVirtualMemory"] = [](Call& c) {
        return Allocate(c, c.Arg(1), c.Arg(3), c.Arg(4), c.Arg(5));
    };
    t["NtFreeVirtualMemory"] = Free;
    // Guest memory is never paged out by us, so locking it changes nothing.
    t["NtLockVirtualMemory"] = [](Call&) { return kSuccess; };
    t["NtUnlockVirtualMemory"] = t["NtLockVirtualMemory"];
    t["NtQueryVirtualMemory"] = Query;
    t["NtProtectVirtualMemory"] = Protect;
    t["NtReadVirtualMemory"] = [](Call& c) { return Copy(c, false); };
    t["NtWriteVirtualMemory"] = [](Call& c) { return Copy(c, true); };
    t["NtFlushInstructionCache"] = [](Call& c) {
        if (const auto target = Target(c, c.Arg(0))) target->jit->ClearCache();
        return kSuccess;
    };
}

}  // namespace rj
