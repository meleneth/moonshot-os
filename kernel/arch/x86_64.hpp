#pragma once

#include <stdint.h>
#include <stddef.h>

namespace arch::x86_64 {

uint64_t read_cr3();
uint64_t read_cr2();
void invlpg(void* addr);
uint8_t inb(uint16_t port);
uint16_t inw(uint16_t port);
uint32_t inl(uint16_t port);
void outb(uint16_t port, uint8_t value);
void outw(uint16_t port, uint16_t value);
void outl(uint16_t port, uint32_t value);
uint8_t* kernel_stack_base();
size_t kernel_stack_size();
void init_cpu_tables();
void enable_irq(uint8_t irq);
uint64_t enter_user(void (*entry)(), uint64_t stack_top, uint64_t arg0);
[[noreturn]] void halt_forever();

} // namespace arch::x86_64
