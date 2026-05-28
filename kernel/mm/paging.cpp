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
constexpr uint64_t USER = 1ULL << 2;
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

uint64_t make_table_entry(mm::PhysAddr phys, bool user) {
    return (phys & ENTRY_ADDR_MASK) | PRESENT | WRITABLE | (user ? USER : 0);
}

uint64_t* ensure_child_table(uint64_t* table, uint16_t index, bool user) {
    uint64_t& entry = table[index];
    if ((entry & PRESENT) != 0) {
        if ((entry & PAGE_SIZE_ENTRY) != 0) {
            panic("large page blocks mapping");
        }
        if (user) {
            entry |= USER;
        }
        return table_from_phys(entry_phys(entry));
    }

    const auto child = mm::alloc_page();
    mm::zero_page(child);
    entry = make_table_entry(child, user);
    return table_from_phys(child);
}

bool canonical_user(uint64_t virt, uint64_t bytes) {
    constexpr uint64_t USER_TOP = 0x0000800000000000ULL;
    if (bytes == 0) return true;
    if (virt >= USER_TOP) return false;
    if (bytes - 1 > UINT64_MAX - virt) return false;
    return virt + bytes <= USER_TOP;
}

uint64_t lookup_page_entry(uint64_t virt) {
    const mm::PhysAddr pml4_phys = arch::x86_64::read_cr3() & ENTRY_ADDR_MASK;
    auto* pml4 = table_from_phys(pml4_phys);

    uint64_t entry = pml4[table_index(virt, 39)];
    if ((entry & PRESENT) == 0 || (entry & USER) == 0) return 0;

    auto* pdpt = table_from_phys(entry_phys(entry));
    entry = pdpt[table_index(virt, 30)];
    if ((entry & PRESENT) == 0 || (entry & USER) == 0 || (entry & PAGE_SIZE_ENTRY) != 0) return 0;

    auto* pd = table_from_phys(entry_phys(entry));
    entry = pd[table_index(virt, 21)];
    if ((entry & PRESENT) == 0 || (entry & USER) == 0 || (entry & PAGE_SIZE_ENTRY) != 0) return 0;

    auto* pt = table_from_phys(entry_phys(entry));
    entry = pt[table_index(virt, 12)];
    if ((entry & PRESENT) == 0 || (entry & USER) == 0) return 0;

    return entry;
}

void clear_user_for_page(uint64_t virt) {
    const mm::PhysAddr pml4_phys = arch::x86_64::read_cr3() & ENTRY_ADDR_MASK;
    auto* pml4 = table_from_phys(pml4_phys);

    uint64_t& pml4e = pml4[table_index(virt, 39)];
    if ((pml4e & PRESENT) == 0) return;
    pml4e &= ~USER;
    if ((pml4e & PAGE_SIZE_ENTRY) != 0) return;

    auto* pdpt = table_from_phys(entry_phys(pml4e));
    uint64_t& pdpte = pdpt[table_index(virt, 30)];
    if ((pdpte & PRESENT) == 0) return;
    pdpte &= ~USER;
    if ((pdpte & PAGE_SIZE_ENTRY) != 0) return;

    auto* pd = table_from_phys(entry_phys(pdpte));
    uint64_t& pde = pd[table_index(virt, 21)];
    if ((pde & PRESENT) == 0) return;
    pde &= ~USER;
    if ((pde & PAGE_SIZE_ENTRY) != 0) return;

    auto* pt = table_from_phys(entry_phys(pde));
    uint64_t& pte = pt[table_index(virt, 12)];
    if ((pte & PRESENT) == 0) return;
    pte &= ~USER;
}

void clear_writable_for_page(uint64_t virt) {
    const mm::PhysAddr pml4_phys = arch::x86_64::read_cr3() & ENTRY_ADDR_MASK;
    auto* pml4 = table_from_phys(pml4_phys);

    uint64_t entry = pml4[table_index(virt, 39)];
    if ((entry & PRESENT) == 0 || (entry & PAGE_SIZE_ENTRY) != 0) return;

    auto* pdpt = table_from_phys(entry_phys(entry));
    entry = pdpt[table_index(virt, 30)];
    if ((entry & PRESENT) == 0 || (entry & PAGE_SIZE_ENTRY) != 0) return;

    auto* pd = table_from_phys(entry_phys(entry));
    entry = pd[table_index(virt, 21)];
    if ((entry & PRESENT) == 0 || (entry & PAGE_SIZE_ENTRY) != 0) return;

    auto* pt = table_from_phys(entry_phys(entry));
    uint64_t& pte = pt[table_index(virt, 12)];
    if ((pte & PRESENT) == 0) return;
    pte &= ~WRITABLE;
}

void set_writable_for_page(uint64_t virt) {
    const mm::PhysAddr pml4_phys = arch::x86_64::read_cr3() & ENTRY_ADDR_MASK;
    auto* pml4 = table_from_phys(pml4_phys);

    uint64_t entry = pml4[table_index(virt, 39)];
    if ((entry & PRESENT) == 0 || (entry & PAGE_SIZE_ENTRY) != 0) return;

    auto* pdpt = table_from_phys(entry_phys(entry));
    entry = pdpt[table_index(virt, 30)];
    if ((entry & PRESENT) == 0 || (entry & PAGE_SIZE_ENTRY) != 0) return;

    auto* pd = table_from_phys(entry_phys(entry));
    entry = pd[table_index(virt, 21)];
    if ((entry & PRESENT) == 0 || (entry & PAGE_SIZE_ENTRY) != 0) return;

    auto* pt = table_from_phys(entry_phys(entry));
    uint64_t& pte = pt[table_index(virt, 12)];
    if ((pte & PRESENT) == 0) return;
    pte |= WRITABLE;
}

} // namespace

namespace mm {

void map_page(VirtAddr virt, PhysAddr phys, PageFlags flags) {
    if ((virt & PAGE_MASK) != 0 || (phys & PAGE_MASK) != 0) {
        panic("map_page requires aligned addresses");
    }

    const PhysAddr pml4_phys = arch::x86_64::read_cr3() & ENTRY_ADDR_MASK;
    auto* pml4 = table_from_phys(pml4_phys);
    const bool user = (flags.bits & USER) != 0;
    auto* pdpt = ensure_child_table(pml4, table_index(virt, 39), user);
    auto* pd = ensure_child_table(pdpt, table_index(virt, 30), user);
    auto* pt = ensure_child_table(pd, table_index(virt, 21), user);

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

void mark_supervisor_only(VirtAddr virt, uint64_t bytes) {
    if (bytes == 0) {
        return;
    }

    const VirtAddr start = align_down(virt);
    const VirtAddr end = align_up(virt + bytes);
    for (VirtAddr page = start; page < end; page += PAGE_SIZE) {
        clear_user_for_page(page);
        arch::x86_64::invlpg(reinterpret_cast<void*>(page));
    }
}

void mark_readonly(VirtAddr virt, uint64_t bytes) {
    if (bytes == 0) {
        return;
    }

    const VirtAddr start = align_down(virt);
    const VirtAddr end = align_up(virt + bytes);
    for (VirtAddr page = start; page < end; page += PAGE_SIZE) {
        clear_writable_for_page(page);
        arch::x86_64::invlpg(reinterpret_cast<void*>(page));
    }
}

void mark_writable(VirtAddr virt, uint64_t bytes) {
    if (bytes == 0) {
        return;
    }

    const VirtAddr start = align_down(virt);
    const VirtAddr end = align_up(virt + bytes);
    for (VirtAddr page = start; page < end; page += PAGE_SIZE) {
        set_writable_for_page(page);
        arch::x86_64::invlpg(reinterpret_cast<void*>(page));
    }
}

bool user_range_readable(VirtAddr virt, uint64_t bytes) {
    if (!canonical_user(virt, bytes)) {
        return false;
    }
    if (bytes == 0) {
        return true;
    }

    const VirtAddr start = align_down(virt);
    const VirtAddr end = align_up(virt + bytes);
    for (VirtAddr page = start; page < end; page += PAGE_SIZE) {
        if (lookup_page_entry(page) == 0) {
            return false;
        }
    }
    return true;
}

bool user_range_writable(VirtAddr virt, uint64_t bytes) {
    if (!canonical_user(virt, bytes)) {
        return false;
    }
    if (bytes == 0) {
        return true;
    }

    const VirtAddr start = align_down(virt);
    const VirtAddr end = align_up(virt + bytes);
    for (VirtAddr page = start; page < end; page += PAGE_SIZE) {
        const uint64_t entry = lookup_page_entry(page);
        if (entry == 0 || (entry & WRITABLE) == 0) {
            return false;
        }
    }
    return true;
}

} // namespace mm
