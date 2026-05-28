#include "mm/physical_allocator.hpp"

#include "limine.h"
#include "panic.hpp"
#include "serial.hpp"

namespace {

constexpr uint64_t PAGE_SIZE = 4096;

uint64_t align_up(uint64_t value, uint64_t alignment) {
    return (value + alignment - 1) & ~(alignment - 1);
}

struct BumpAllocator {
    uint64_t start = 0;
    uint64_t next = 0;
    uint64_t end = 0;
    uint64_t hhdm_offset = 0;
};

BumpAllocator allocator;

void memset_local(void* dest, int value, size_t n) {
    auto* d = static_cast<unsigned char*>(dest);
    while (n--) *d++ = static_cast<unsigned char>(value);
}

} // namespace

namespace mm {

void init_physical_allocator(const limine_memmap_response* memmap, uint64_t hhdm_offset) {
    if (memmap == nullptr) {
        panic("missing Limine memory map");
    }
    if (hhdm_offset == 0) {
        panic("missing Limine HHDM offset");
    }

    allocator.hhdm_offset = hhdm_offset;

    serial::write("hhdm offset ");
    serial::write_hex(hhdm_offset);
    serial::write("\n");

    for (uint64_t i = 0; i < memmap->entry_count; ++i) {
        const auto* entry = memmap->entries[i];
        if (entry->type != LIMINE_MEMMAP_USABLE) {
            continue;
        }

        uint64_t start = align_up(entry->base, PAGE_SIZE);
        if (start == 0) {
            start = PAGE_SIZE;
        }
        const uint64_t end = entry->base + entry->length;
        if (start + PAGE_SIZE > end) {
            continue;
        }

        allocator.start = start;
        allocator.next = start;
        allocator.end = end & ~(PAGE_SIZE - 1);

        serial::write("allocator usable region ");
        serial::write_hex(allocator.next);
        serial::write(" - ");
        serial::write_hex(allocator.end);
        serial::write("\n");
        return;
    }

    panic("no usable memory for allocator");
}

PhysAddr alloc_page() {
    if (allocator.next == 0 || allocator.next + PAGE_SIZE > allocator.end) {
        panic("out of physical pages");
    }

    const PhysAddr page = allocator.next;
    allocator.next += PAGE_SIZE;

    serial::write("allocated page ");
    serial::write_hex(page);
    serial::write("\n");

    return page;
}

PhysAddr allocator_region_start() {
    return allocator.start;
}

PhysAddr allocator_region_end() {
    return allocator.end;
}

uint64_t hhdm_offset() {
    return allocator.hhdm_offset;
}

void* phys_to_virt(PhysAddr phys) {
    return reinterpret_cast<void*>(phys + allocator.hhdm_offset);
}

void zero_page(PhysAddr phys) {
    memset_local(phys_to_virt(phys), 0, PAGE_SIZE);
}

} // namespace mm
