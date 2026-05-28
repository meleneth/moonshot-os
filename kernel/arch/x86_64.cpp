#include "arch/x86_64.hpp"

namespace arch::x86_64 {

uint64_t read_cr3() {
    uint64_t value;
    asm volatile("mov %%cr3, %0" : "=r"(value));
    return value;
}

void invlpg(void* addr) {
    asm volatile("invlpg (%0)" : : "r"(addr) : "memory");
}

uint8_t inb(uint16_t port) {
    uint8_t value;
    asm volatile("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

void outb(uint16_t port, uint8_t value) {
    asm volatile("outb %0, %1" : : "a"(value), "Nd"(port));
}

void call_on_stack(void (*entry)(void*), void* start, void* stack_top) {
    asm volatile(
        "mov %%rsp, %%r11\n"
        "mov %%rbp, %%r10\n"
        "mov %[stack_top], %%rsp\n"
        "and $-16, %%rsp\n"
        "push %%r10\n"
        "push %%r11\n"
        "xor %%rbp, %%rbp\n"
        "mov %[start], %%rdi\n"
        "call *%[entry]\n"
        "pop %%r11\n"
        "pop %%r10\n"
        "mov %%r10, %%rbp\n"
        "mov %%r11, %%rsp\n"
        :
        : [entry] "r"(entry),
          [start] "r"(start),
          [stack_top] "r"(stack_top)
        : "r10", "r11", "rdi", "memory"
    );
}

[[noreturn]] void halt_forever() {
    for (;;) {
        asm volatile("hlt");
    }
}

} // namespace arch::x86_64
