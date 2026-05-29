#include "arch/x86_64.hpp"
#include "ring_buffer.hpp"
#include "serial.hpp"
#include <stdint.h>

namespace {
constexpr uint16_t COM1 = 0x3F8;
constexpr size_t INPUT_RING_SIZE = 1024;

volatile uint32_t input_dropped = 0;
kernel::RingBuffer<char, INPUT_RING_SIZE> input_ring{};

int transmit_empty() {
    return arch::x86_64::inb(COM1 + 5) & 0x20;
}

int receive_ready() {
    return arch::x86_64::inb(COM1 + 5) & 0x01;
}

void push_received_char(char c) {
    if (!input_ring.push(c)) {
        input_dropped = input_dropped + 1;
    }
}
}

namespace serial {
void init() {
    arch::x86_64::outb(COM1 + 1, 0x00);
    arch::x86_64::outb(COM1 + 3, 0x80);
    arch::x86_64::outb(COM1 + 0, 0x03);
    arch::x86_64::outb(COM1 + 1, 0x00);
    arch::x86_64::outb(COM1 + 3, 0x03);
    arch::x86_64::outb(COM1 + 2, 0xC7);
    arch::x86_64::outb(COM1 + 4, 0x0B);
}

void enable_receive_interrupts() {
    while (receive_ready()) {
        (void)arch::x86_64::inb(COM1);
    }
    arch::x86_64::outb(COM1 + 1, 0x01);
    write("serial COM1 receive IRQ enabled\n");
}

void handle_receive_interrupt() {
    for (;;) {
        const uint8_t iir = arch::x86_64::inb(COM1 + 2);
        if ((iir & 0x01) != 0) {
            break;
        }

        while (receive_ready()) {
            push_received_char(static_cast<char>(arch::x86_64::inb(COM1)));
        }
    }
}

bool read_received_char(char* out) {
    return input_ring.pop(out);
}

uint32_t dropped_input_bytes() {
    return input_dropped;
}

bool input_ready() {
    return receive_ready() != 0;
}

char read_char_blocking() {
    while (!input_ready()) {}
    return static_cast<char>(arch::x86_64::inb(COM1));
}

void write_char(char c) {
    while (!transmit_empty()) {}
    arch::x86_64::outb(COM1, static_cast<uint8_t>(c));
}

void write(const char* s) {
    while (*s) {
        if (*s == '\n') write_char('\r');
        write_char(*s++);
    }
}

void write(const char* s, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        if (s[i] == '\n') write_char('\r');
        write_char(s[i]);
    }
}

void write_hex(unsigned long long v) {
    constexpr char digits[] = "0123456789abcdef";
    write("0x");
    for (int i = 60; i >= 0; i -= 4) {
        write_char(digits[(v >> i) & 0xf]);
    }
}
}
