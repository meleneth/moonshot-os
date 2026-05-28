#include "moonshot_abi.hpp"

extern "C" void _start(moonshot::Start* start) {
    start->probe(0x1234);
    const char msg[] = "hello from hello.elf\n";
    start->write(start->serial(), moonshot::ByteSpan::from(msg, sizeof(msg) - 1));
    return;
}
