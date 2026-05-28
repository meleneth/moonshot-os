#include "elf64.hpp"
#include "panic.hpp"
#include "serial.hpp"

#include <cstddef>
#include <cstdint>

#include "limine.h"

namespace {

__attribute__((used, section(".requests_start_marker")))
volatile uint64_t requests_start_marker[] = LIMINE_REQUESTS_START_MARKER;

__attribute__((used, section(".requests")))
volatile uint64_t base_revision[] = LIMINE_BASE_REVISION(3);

limine_internal_module hello_module = {
    .path = "boot:///boot/hello.elf",
    .flags = 0,
};

limine_internal_module* internal_modules[] = {
    &hello_module,
};

__attribute__((used, section(".requests")))
volatile limine_module_request module_request = {
    .id = LIMINE_MODULE_REQUEST_ID,
    .revision = 0,
    .response = nullptr,
    .internal_module_count = 1,
    .internal_modules = internal_modules,
};


__attribute__((used, section(".requests_end_marker")))
volatile uint64_t requests_end_marker[] = LIMINE_REQUESTS_END_MARKER;

limine_file* find_user_module() {
    auto* response = module_request.response;
    if (response == nullptr || response->module_count == 0) {
        panic("no Limine modules found; expected hello.elf");
    }

    for (uint64_t i = 0; i < response->module_count; ++i) {
        limine_file* file = response->modules[i];

        serial::write("module: ");
        serial::write(file->path ? file->path : "<no path>");
        serial::write("\n");

        return file;
    }
    panic("module loop ended unexpectedly");
}

}

extern "C" void kmain() {
    serial::init();
    serial::write("moonshot kernel alive\n");

    if (base_revision[2] == 0) {
        panic("Limine base revision unsupported");
    }
/*
    auto* module = find_user_module();

    serial::write("found module: ");
    serial::write(module->path ? module->path : "<unnamed>");
    serial::write(" at ");
    serial::write_hex(reinterpret_cast<uint64_t>(module->address));
    serial::write(" size ");
    serial::write_hex(module->size);
    serial::write("\n");

    auto entry = elf64::load_executable(module->address, static_cast<size_t>(module->size));

    serial::write("jumping to user entry ");
    serial::write_hex(reinterpret_cast<uint64_t>(entry));
    serial::write("\n");

    entry();
*/
    serial::write("kernel reached end of bringup path\n");

    for (;;) {
        asm volatile ("hlt");
    }
    panic("user executable returned");
}
