#include "elf64.hpp"
#include "arch/x86_64.hpp"
#include "mm/paging.hpp"
#include "mm/physical_allocator.hpp"
#include "panic.hpp"
#include "serial.hpp"

#include <cstddef>
#include <cstdint>

#include "limine.h"

#include "jump_to_user.hpp"

extern "C" char __kernel_start[];
extern "C" char __kernel_end[];

namespace {

__attribute__((used, section(".limine_requests_start")))
volatile uint64_t requests_start_marker[] = LIMINE_REQUESTS_START_MARKER;

__attribute__((used, section(".limine_requests")))
volatile uint64_t base_revision[] = LIMINE_BASE_REVISION(3);

__attribute__((used, section(".limine_requests")))
volatile limine_memmap_request memmap_request = {
    .id = LIMINE_MEMMAP_REQUEST_ID,
    .revision = 0,
    .response = nullptr,
};

__attribute__((used, section(".limine_requests")))
volatile limine_hhdm_request hhdm_request = {
    .id = LIMINE_HHDM_REQUEST_ID,
    .revision = 0,
    .response = nullptr,
};

__attribute__((used, section(".limine_requests")))
volatile limine_module_request module_request = {
    .id = LIMINE_MODULE_REQUEST_ID,
    .revision = 0,
    .response = nullptr,
    .internal_module_count = 0,
    .internal_modules = nullptr,
};

__attribute__((used, section(".limine_requests_end")))
volatile uint64_t requests_end_marker[] = LIMINE_REQUESTS_END_MARKER;

bool cstr_contains(const char* haystack, const char* needle) {
    if (haystack == nullptr || needle == nullptr) return false;

    for (const char* h = haystack; *h != '\0'; ++h) {
        const char* hp = h;
        const char* np = needle;
        while (*hp != '\0' && *np != '\0' && *hp == *np) {
            ++hp;
            ++np;
        }
        if (*np == '\0') return true;
    }

    return false;
}

const limine_file* find_hello_module() {
    auto* response = module_request.response;
    if (response == nullptr) {
        serial::write("Limine module response unavailable\n");
        return nullptr;
    }

    serial::write("Limine module count ");
    serial::write_hex(response->module_count);
    serial::write("\n");

    for (uint64_t i = 0; i < response->module_count; ++i) {
        const limine_file* module = response->modules[i];
        if (module == nullptr) continue;

        serial::write("Limine module ");
        serial::write_hex(i);
        serial::write(" path ");
        serial::write(module->path != nullptr ? module->path : "(null)");
        serial::write(" cmdline ");
        serial::write(module->string != nullptr ? module->string : "(null)");
        serial::write(" addr ");
        serial::write_hex(reinterpret_cast<uint64_t>(module->address));
        serial::write(" size ");
        serial::write_hex(module->size);
        serial::write("\n");

        if (cstr_contains(module->path, "hello.elf") || cstr_contains(module->string, "hello.elf")) {
            return module;
        }
    }

    return nullptr;
}

}

extern "C" void kmain() {
    serial::init();
    serial::write("moonshot kernel alive\n");

    if (!LIMINE_BASE_REVISION_SUPPORTED(base_revision)) {
        panic("Limine base revision unsupported");
    }
    if (memmap_request.response == nullptr) {
        panic("Limine memory map unavailable");
    }
    if (hhdm_request.response == nullptr) {
        panic("Limine HHDM unavailable");
    }

    mm::init_physical_allocator(memmap_request.response, hhdm_request.response->offset);
    mm::mark_supervisor_only(
        reinterpret_cast<mm::VirtAddr>(__kernel_start),
        static_cast<uint64_t>(__kernel_end - __kernel_start)
    );
    mm::mark_supervisor_only(
        mm::hhdm_offset() + mm::allocator_region_start(),
        mm::allocator_region_end() - mm::allocator_region_start()
    );
    arch::x86_64::init_cpu_tables();

    const limine_file* hello_module = find_hello_module();
    if (hello_module == nullptr) {
        panic("Limine hello.elf module unavailable");
    }

    const void* hello_image = hello_module->address;
    const size_t hello_size = static_cast<size_t>(hello_module->size);

    serial::write("using Limine module hello.elf at ");
    serial::write_hex(reinterpret_cast<uint64_t>(hello_image));
    serial::write(" size ");
    serial::write_hex(hello_size);
    serial::write("\n");

    auto entry = elf64::load_executable(hello_image, hello_size);
    auto stack_top = elf64::map_user_stack();

    serial::write("hello user stack top ");
    serial::write_hex(stack_top);
    serial::write("\n");

    serial::write("jumping to user entry ");
    serial::write_hex(reinterpret_cast<uint64_t>(entry));
    serial::write("\n");

    jump_to_user(entry, stack_top);

    serial::write("kernel reached end of bringup path\n");

    arch::x86_64::halt_forever();
    panic("user executable returned");
}
