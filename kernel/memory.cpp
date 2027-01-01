#include "memory.h"

#include <sys/mman.h>
#include <unistd.h>

#include <stdexcept>

namespace rj {

static constexpr size_t kReservation = (size_t{1} << 32) + (1u << 20);

AddressSpace::AddressSpace() : host_page_(sysconf(_SC_PAGESIZE)), pages_(kUserTop / kPage) {
    void* mem = mmap(nullptr, kReservation, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (mem == MAP_FAILED) throw std::runtime_error("cannot reserve the guest address space");
    base_ = static_cast<uint8_t*>(mem);
}

AddressSpace::~AddressSpace() { munmap(base_, kReservation); }

static uint64_t RoundUp(uint64_t value, uint64_t to) { return (value + to - 1) / to * to; }

uint32_t AddressSpace::Reserve(uint32_t address, uint32_t size, uint32_t protect, uint32_t type) {
    const uint64_t length = RoundUp(size, kPage);
    if (!length || length >= kUserTop) return 0;
    auto free = [&](uint64_t start) {
        if (start < kGranularity || start + length > kUserTop) return false;
        for (uint64_t a = start; a < start + length; a += kPage)
            if (pages_[a / kPage].allocation) return false;
        return true;
    };
    if (address) {
        address &= ~(kGranularity - 1);
        if (!free(address)) return 0;
    } else {
        for (uint64_t a = 0x1000000; a + length <= kUserTop; a += kGranularity)
            if (free(a)) {
                address = static_cast<uint32_t>(a);
                break;
            }
        if (!address) return 0;
    }
    for (uint64_t a = address; a < address + length; a += kPage)
        pages_[a / kPage] = {address, 0, protect, type};
    return address;
}

// Page protections are recorded for queries but not yet enforced: committed memory is
// read-write on the host.
bool AddressSpace::Commit(uint32_t address, uint32_t size, uint32_t protect) {
    const uint64_t start = address & ~(kPage - 1), end = RoundUp(uint64_t{address} + size, kPage);
    if (end > kUserTop) return false;
    for (uint64_t a = start; a < end; a += kPage)
        if (!pages_[a / kPage].allocation) return false;
    const uint64_t lo = start & ~(uint64_t{host_page_} - 1), hi = RoundUp(end, host_page_);
    if (mprotect(base_ + lo, hi - lo, PROT_READ | PROT_WRITE) != 0) return false;
    for (uint64_t a = start; a < end; a += kPage) pages_[a / kPage].protect = protect;
    return true;
}

void AddressSpace::Decommit(uint32_t address, uint32_t size) {
    for (uint64_t a = address & ~(kPage - 1); a < uint64_t{address} + size && a < kUserTop; a += kPage) {
        Page& p = pages_[a / kPage];
        if (p.shared) continue;  // a view's pages stay until the view is unmapped
        if (p.protect) std::memset(base_ + a, 0, kPage);  // recommit reads zero
        p.protect = 0;
    }
}

bool AddressSpace::MapShared(uint32_t address, uint32_t size, int fd, uint64_t offset,
                             uint32_t protect) {
    const uint64_t length = RoundUp(size, host_page_);
    if (address % host_page_ || offset % host_page_) return false;
    if (mmap(base_ + address, length, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd,
             offset) == MAP_FAILED)
        return false;
    for (uint64_t a = address; a < uint64_t{address} + size; a += kPage) {
        pages_[a / kPage].protect = protect;
        pages_[a / kPage].shared = true;
    }
    return true;
}

void AddressSpace::Release(uint32_t address, uint32_t size) {
    const uint32_t allocation = pages_[address / kPage].allocation;
    uint64_t a = address;
    for (; a < uint64_t{address} + size && a < kUserTop && pages_[a / kPage].allocation == allocation;
         a += kPage) {
        if (pages_[a / kPage].shared) {
            if (a % host_page_ == 0)
                mmap(base_ + a, host_page_, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
        } else {
            Decommit(static_cast<uint32_t>(a), kPage);
        }
        pages_[a / kPage] = {};
    }
    for (const uint32_t rest = static_cast<uint32_t>(a);
         a < kUserTop && pages_[a / kPage].allocation == allocation; a += kPage)
        pages_[a / kPage].allocation = rest;
}

uint32_t AddressSpace::SizeFrom(uint32_t address) const {
    const uint32_t allocation = pages_[address / kPage].allocation;
    uint64_t a = address;
    while (a < kUserTop && allocation && pages_[a / kPage].allocation == allocation) a += kPage;
    return static_cast<uint32_t>(a - address);
}

bool AddressSpace::Committed(uint32_t address, uint32_t size) const {
    const uint64_t end = uint64_t{address} + size;
    if (end > kUserTop) return false;
    for (uint64_t a = address & ~(kPage - 1); a < end; a += kPage)
        if (!pages_[a / kPage].protect) return false;
    return true;
}

bool AddressSpace::Read(uint32_t address, void* out, uint32_t size) const {
    if (!Committed(address, size)) return false;
    std::memcpy(out, base_ + address, size);
    return true;
}

bool AddressSpace::Write(uint32_t address, const void* in, uint32_t size) {
    if (!Committed(address, size)) return false;
    std::memcpy(base_ + address, in, size);
    return true;
}

}  // namespace rj
