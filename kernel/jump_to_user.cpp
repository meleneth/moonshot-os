// kernel/jump_to_user.cpp
#include "arch/x86_64.hpp"
#include "serial.hpp"

extern "C" uint64_t jump_to_user(
    void (*entry)(),
    uint64_t stack_top,
    uint64_t arg0
) {

    serial::write("jump_to_user entry ");
    serial::write_hex(reinterpret_cast<uint64_t>(entry));
    serial::write(" stack_top ");
    serial::write_hex(stack_top);
    serial::write(" arg0 ");
    serial::write_hex(arg0);
    serial::write("\n");
    return arch::x86_64::enter_user(entry, stack_top, arg0);
}
