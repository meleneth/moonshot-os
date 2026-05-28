#include "elf64.hpp"
#include "arch/x86_64.hpp"
#include "http.hpp"
#include "mm/paging.hpp"
#include "mm/physical_allocator.hpp"
#include "moonshot_abi.hpp"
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

constexpr uint64_t USER_HTTP_START_FRAME = 0x0000000070000000ULL;

const limine_file* find_module(const char* name) {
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

        if (cstr_contains(module->path, name) || cstr_contains(module->string, name)) {
            return module;
        }
    }

    return nullptr;
}

moonshot::ServiceStart* map_service_start_frame() {
    mm::map_range(USER_HTTP_START_FRAME, sizeof(moonshot::ServiceStart), mm::PageFlags::user_data());

    auto* start = reinterpret_cast<moonshot::ServiceStart*>(USER_HTTP_START_FRAME);
    start->abi_version = moonshot::ABI_VERSION;
    start->http_service = moonshot::CAP_HTTP_SERVICE;
    start->log = moonshot::CAP_LOG;
    serial::write("mapped ServiceStart with HTTP service capability\n");
    return start;
}

bool printable(char c) {
    return c >= 0x20 && c <= 0x7e;
}

bool read_http_request_line(char* buffer, size_t capacity, size_t* out_size) {
    size_t size = 0;
    bool discarding = false;

    serial::write("waiting for HTTP request line\n");

    for (;;) {
        const char c = serial::read_char_blocking();

        if (c == '\r' || c == '\n') {
            if (c == '\n' && size == 0 && !discarding) {
                continue;
            }
            serial::write("\n");
            if (discarding) {
                serial::write("request line too long; returning to serial loop\n");
                discarding = false;
                size = 0;
                serial::write("waiting for HTTP request line\n");
                continue;
            }
            buffer[size] = '\0';
            *out_size = size;
            return true;
        }

        if (c == '\b' || c == 0x7f) {
            if (!discarding && size > 0) {
                --size;
                serial::write("\b \b");
            }
            continue;
        }

        if (!printable(c)) {
            continue;
        }

        if (discarding) {
            continue;
        }

        if (size + 1 >= capacity) {
            serial::write("\nrequest line too long; discarding until newline\n");
            discarding = true;
            size = 0;
            continue;
        }

        buffer[size++] = c;
        serial::write_char(c);
    }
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

    const limine_file* user_module = find_module("initial_web_response.elf");
    if (user_module == nullptr) {
        panic("initial_web_response.elf unavailable");
    }

    const void* user_image = user_module->address;
    const size_t user_size = static_cast<size_t>(user_module->size);

    serial::write("using Limine userspace module ");
    serial::write(user_module->path != nullptr ? user_module->path : "(null)");
    serial::write(" at ");
    serial::write_hex(reinterpret_cast<uint64_t>(user_image));
    serial::write(" size ");
    serial::write_hex(user_size);
    serial::write("\n");

    auto entry = elf64::load_executable(user_image, user_size);
    auto stack_top = elf64::map_user_stack();
    uint64_t user_arg0 = reinterpret_cast<uint64_t>(map_service_start_frame());

    serial::write("user stack top ");
    serial::write_hex(stack_top);
    serial::write("\n");

    constexpr size_t LINE_BUFFER_SIZE = 512;
    char line[LINE_BUFFER_SIZE]{};

    for (;;) {
        size_t line_size = 0;
        read_http_request_line(line, sizeof(line), &line_size);

        serial::write("received line: ");
        serial::write(line, line_size);
        serial::write("\n");

        if (!http::prepare_request_line(line, line_size)) {
            serial::write("parse failed\n");
            serial::write("HTTP request parse error\n");
            serial::write("returning to serial loop\n");
            continue;
        }

        serial::write("parse succeeded\n");
        serial::write("invoking initial_web_response\n");
        serial::write("jumping to user entry ");
        serial::write_hex(reinterpret_cast<uint64_t>(entry));
        serial::write("\n");

        const uint64_t exit_code = jump_to_user(entry, stack_top, user_arg0);
        serial::write("userspace exited; code ");
        serial::write_hex(exit_code);
        serial::write("\n");
        serial::write("returning to serial loop\n");
    }
}
