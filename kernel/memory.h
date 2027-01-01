// A guest process's 32-bit address space: one 4 GB host reservation, tracked in 4 KB pages.
#pragma once
#include <cstdint>
#include <cstring>
#include <vector>

namespace rj {

constexpr uint32_t kPage = 0x1000;
constexpr uint32_t kGranularity = 0x10000;  // Windows reserves address space in 64 KB units
constexpr uint32_t kUserTop = 0x7FFF0000;

class AddressSpace {
public:
    struct Page {
        uint32_t allocation = 0;  // base of the reservation this page belongs to, 0 if free
        uint32_t protect = 0;     // Windows PAGE_* value, 0 if reserved but not committed
        uint32_t allocation_protect = 0;
        uint32_t type = 0;        // MEM_PRIVATE, MEM_MAPPED or MEM_IMAGE
        bool shared = false;      // backed by a file shared with other processes
    };

    AddressSpace();
    ~AddressSpace();
    AddressSpace(const AddressSpace&) = delete;

    uint8_t* base() const { return base_; }
    const Page& page(uint32_t address) const { return pages_[address / kPage]; }

    // Reserves [address, address + size); address 0 picks a free range. Returns 0 on failure.
    uint32_t Reserve(uint32_t address, uint32_t size, uint32_t protect, uint32_t type);
    bool Commit(uint32_t address, uint32_t size, uint32_t protect);
    void Decommit(uint32_t address, uint32_t size);
    // Maps pages of a shared file (a Windows data section) over a reservation.
    bool MapShared(uint32_t address, uint32_t size, int fd, uint64_t offset, uint32_t protect);
    // Frees whole pages of one reservation; what remains above the gap becomes its own.
    void Release(uint32_t address, uint32_t size);

    bool Committed(uint32_t address, uint32_t size) const;
    // Bytes from address to the end of its reservation.
    uint32_t SizeFrom(uint32_t address) const;

    // Accessors for the kernel side. They return false rather than fault.
    bool Read(uint32_t address, void* out, uint32_t size) const;
    bool Write(uint32_t address, const void* in, uint32_t size);
    template <typename T> T Get(uint32_t address) const {
        T value{};
        Read(address, &value, sizeof value);
        return value;
    }
    template <typename T> bool Put(uint32_t address, T value) {
        return Write(address, &value, sizeof value);
    }

private:
    uint8_t* base_ = nullptr;
    size_t host_page_;
    std::vector<Page> pages_;
};

}  // namespace rj
