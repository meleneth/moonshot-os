#pragma once

#include <stdint.h>

namespace arch::x86_64 {

uint64_t read_cr3();
void invlpg(void* addr);
uint8_t inb(uint16_t port);
void outb(uint16_t port, uint8_t value);
void call_on_stack(void (*entry)(void*), void* start, void* stack_top);
[[noreturn]] void halt_forever();

} // namespace arch::x86_64
