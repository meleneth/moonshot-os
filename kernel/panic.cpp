#include "arch/x86_64.hpp"
#include "panic.hpp"
#include "serial.hpp"

[[noreturn]] void panic(const char* message) {
    serial::write("\n*** KERNEL PANIC ***\n");
    serial::write(message);
    serial::write("\n");
    arch::x86_64::halt_forever();
}
