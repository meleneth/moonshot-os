#include "elf64.hpp"
#include "moonshot_abi.hpp"
#include "panic.hpp"
#include "serial.hpp"

#include <cstddef>
#include <cstdint>

#include "limine.h"

#include "jump_to_user.hpp"

namespace {

__attribute__((used, section(".requests_start_marker")))
volatile uint64_t requests_start_marker[] = LIMINE_REQUESTS_START_MARKER;

__attribute__((used, section(".requests")))
volatile uint64_t base_revision[] = LIMINE_BASE_REVISION(3);

__attribute__((used, section(".requests_end_marker")))
volatile uint64_t requests_end_marker[] = LIMINE_REQUESTS_END_MARKER;

extern "C" const unsigned char _binary_build_hello_elf_start[];
extern "C" const unsigned char _binary_build_hello_elf_end[];

constexpr uint64_t SERIAL_WRITE_CAP = 0x6d73686f745f7330ULL;
constexpr auto SERIAL_WRITE_OP = moonshot::Op::serial_write();
constexpr uint64_t ERR_BAD_CAP = 1;
constexpr uint64_t ERR_BAD_OP = 2;

uint64_t moonshot_call(uint64_t cap, uint64_t op, uint64_t arg0, uint64_t arg1) {
    if (cap != SERIAL_WRITE_CAP) return ERR_BAD_CAP;
    if (op != SERIAL_WRITE_OP.kernel_value()) return ERR_BAD_OP;

    serial::write(reinterpret_cast<const char*>(arg0), static_cast<size_t>(arg1));
    return 0;
}

}

extern "C" void kmain() {
    serial::init();
    serial::write("moonshot kernel alive\n");

    if (base_revision[2] == 0) {
        panic("Limine base revision unsupported");
    }
    const void* hello_image = _binary_build_hello_elf_start;
    const size_t hello_size = static_cast<size_t>(_binary_build_hello_elf_end - _binary_build_hello_elf_start);

    serial::write("embedded hello.elf at ");
    serial::write_hex(reinterpret_cast<uint64_t>(hello_image));
    serial::write(" size ");
    serial::write_hex(hello_size);
    serial::write("\n");

    auto entry = elf64::load_executable(hello_image, hello_size);
    auto serial_cap = moonshot::Capability::from_slot(SERIAL_WRITE_CAP);
    auto start = moonshot::Start::make(moonshot_call, serial_cap);

    serial::write("jumping to user entry ");
    serial::write_hex(reinterpret_cast<uint64_t>(entry));
    serial::write("\n");

    alignas(16) static uint8_t hello_stack[16 * 1024];

    auto* stack_top = hello_stack + sizeof(hello_stack);

    serial::write("hello stack top ");
    serial::write_hex(reinterpret_cast<uint64_t>(stack_top));
    serial::write("\n");

    serial::write("entry bytes ");
    auto* code = reinterpret_cast<const uint8_t*>(entry);
    for (int i = 0; i < 8; ++i) {
        serial::write_hex(code[i]);
        serial::write(" ");
    }
    serial::write("\n");

    jump_to_user(entry, &start, stack_top);

    serial::write("kernel reached end of bringup path\n");

    for (;;) {
        asm volatile ("hlt");
    }
    panic("user executable returned");
}
