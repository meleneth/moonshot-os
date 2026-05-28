#include "mm/paging.hpp"

#include "arch/x86_64.hpp"
#include "panic.hpp"
#include "serial.hpp"

namespace {

constexpr uint64_t PAGE_SIZE = 4096;
constexpr uint64_t PAGE_MASK = PAGE_SIZE - 1;
constexpr uint64_t ENTRY_ADDR_MASK = 0x000ffffffffff000ULL;
constexpr uint64_t PRESENT = 1ULL << 0;
constexpr uint64_t WRITABLE = 1ULL << 1;
constexpr uint64_t PAGE_SIZE_ENTRY = 1ULL << 7;

uint64_t align_down(uint64_t value) {
    return value & ~PAGE_MASK;
}

uint64_t align_up(uint64_t value) {
    return (value + PAGE_MASK) & ~PAGE_MASK;
}

uint16_t table_index(uint64_t virt, unsigned shift) {
    return static_cast<uint16_t>((virt >> shift) & 0x1ff);
}

uint64_t* table_from_phys(mm::PhysAddr phys) {
    return static_cast<uint64_t*>(mm::phys_to_virt(phys));
}

mm::PhysAddr entry_phys(uint64_t entry) {
    return entry & ENTRY_ADDR_MASK;
}

uint64_t make_table_entry(mm::PhysAddr phys) {
    return (phys & ENTRY_ADDR_MASK) | PRESENT | WRITABLE;
}

uint64_t* ensure_child_table(uint64_t* table, uint16_t index) {
    uint64_t& entry = table[index];
    if ((entry & PRESENT) != 0) {
        if ((entry & PAGE_SIZE_ENTRY) != 0) {
            panic("large page blocks mapping");
        }
        return table_from_phys(entry_phys(entry));
    }

    const auto child = mm::alloc_page();
    mm::zero_page(child);
    entry = make_table_entry(child);
    return table_from_phys(child);
}

} // namespace

namespace mm {

void map_page(VirtAddr virt, PhysAddr phys, PageFlags flags) {
    if ((virt & PAGE_MASK) != 0 || (phys & PAGE_MASK) != 0) {
        panic("map_page requires aligned addresses");
    }

    const PhysAddr pml4_phys = arch::x86_64::read_cr3() & ENTRY_ADDR_MASK;
    auto* pml4 = table_from_phys(pml4_phys);
    auto* pdpt = ensure_child_table(pml4, table_index(virt, 39));
    auto* pd = ensure_child_table(pdpt, table_index(virt, 30));
    auto* pt = ensure_child_table(pd, table_index(virt, 21));

    const auto index = table_index(virt, 12);
    if ((pt[index] & PRESENT) != 0) {
        panic("virtual page already mapped");
    }

    pt[index] = (phys & ENTRY_ADDR_MASK) | flags.bits | PRESENT;
    arch::x86_64::invlpg(reinterpret_cast<void*>(virt));

    serial::write("mapped page virt ");
    serial::write_hex(virt);
    serial::write(" phys ");
    serial::write_hex(phys);
    serial::write("\n");
}

void map_range(VirtAddr virt, uint64_t bytes, PageFlags flags) {
    if (bytes == 0) {
        return;
    }

    const VirtAddr start = align_down(virt);
    const VirtAddr end = align_up(virt + bytes);
    for (VirtAddr page = start; page < end; page += PAGE_SIZE) {
        const PhysAddr phys = alloc_page();
        zero_page(phys);
        map_page(page, phys, flags);
    }
}

} // namespace mm
