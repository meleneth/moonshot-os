#pragma once

#include "mm/physical_allocator.hpp"

#include <stdint.h>

namespace mm {

struct PageFlags {
    uint64_t bits;

    static constexpr PageFlags kernel_data() {
        return PageFlags{0x3};
    }
};

void map_page(VirtAddr virt, PhysAddr phys, PageFlags flags);
void map_range(VirtAddr virt, uint64_t bytes, PageFlags flags);

} // namespace mm
