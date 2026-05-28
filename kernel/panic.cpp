#include "panic.hpp"
#include "serial.hpp"

[[noreturn]] void panic(const char* message) {
    serial::write("\n*** KERNEL PANIC ***\n");
    serial::write(message);
    serial::write("\n");
    for (;;) asm volatile ("hlt");
}
