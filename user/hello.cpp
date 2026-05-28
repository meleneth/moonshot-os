#include "moonshot_abi.hpp"

extern "C" void _start(moonshot::Start* start) {
    const char msg[] = "hello from hello.elf\n";
    start->write(start->serial(), moonshot::ByteSpan::from(msg, sizeof(msg) - 1));

    for (;;) {
        asm volatile ("hlt");
    }
}
