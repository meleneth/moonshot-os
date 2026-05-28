#include "moonshot_abi.hpp"

extern "C" void _start(moonshot::Start* start) {
    start->probe(0x1234);
    return;
}
