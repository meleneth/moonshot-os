#pragma once

#include <stddef.h>
#include <stdint.h>

struct limine_memmap_response;

namespace mm {

using PhysAddr = uint64_t;
using VirtAddr = uint64_t;

void init_physical_allocator(const limine_memmap_response* memmap, uint64_t hhdm_offset);
PhysAddr allocator_region_start();
PhysAddr allocator_region_end();
uint64_t hhdm_offset();
PhysAddr alloc_page();
void* phys_to_virt(PhysAddr phys);
void zero_page(PhysAddr phys);

} // namespace mm
