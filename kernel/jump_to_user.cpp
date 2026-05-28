// kernel/jump_to_user.cpp
#include "arch/x86_64.hpp"
#include "moonshot_abi.hpp"
#include "serial.hpp"

extern "C" void jump_to_user(
    void (*entry)(void*),
    void* start,
    void* stack_top
) {

    serial::write("jump_to_user entry ");
    serial::write_hex(reinterpret_cast<uint64_t>(entry));
    serial::write(" start ");
    serial::write_hex(reinterpret_cast<uint64_t>(start));
    serial::write(" stack_top ");
    serial::write_hex(reinterpret_cast<uint64_t>(stack_top));
    serial::write("\n");
    arch::x86_64::call_on_stack(entry, start, stack_top);

    serial::write("returned from user entry\n");
    arch::x86_64::halt_forever();
}
