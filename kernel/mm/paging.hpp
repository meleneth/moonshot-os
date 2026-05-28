#pragma once

#include "mm/physical_allocator.hpp"

#include <stdint.h>

namespace mm {

struct PageFlags {
    uint64_t bits;

    static constexpr PageFlags kernel_data() {
        return PageFlags{0x3};
    }

    static constexpr PageFlags user_data() {
        return PageFlags{0x7};
    }
};

void map_page(VirtAddr virt, PhysAddr phys, PageFlags flags);
void map_range(VirtAddr virt, uint64_t bytes, PageFlags flags);
void mark_supervisor_only(VirtAddr virt, uint64_t bytes);
void mark_readonly(VirtAddr virt, uint64_t bytes);
void mark_writable(VirtAddr virt, uint64_t bytes);
bool user_range_readable(VirtAddr virt, uint64_t bytes);
bool user_range_writable(VirtAddr virt, uint64_t bytes);

} // namespace mm
