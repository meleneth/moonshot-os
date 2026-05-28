#include "serial.hpp"
#include <stdint.h>

namespace {
constexpr uint16_t COM1 = 0x3F8;

inline void outb(uint16_t port, uint8_t value) {
    asm volatile ("outb %0, %1" : : "a"(value), "Nd"(port));
}

inline uint8_t inb(uint16_t port) {
    uint8_t ret;
    asm volatile ("inb %1, %0" : "=a"(ret) : "Nd"(port));
    return ret;
}

int transmit_empty() {
    return inb(COM1 + 5) & 0x20;
}
}

namespace serial {
void init() {
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x80);
    outb(COM1 + 0, 0x03);
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x03);
    outb(COM1 + 2, 0xC7);
    outb(COM1 + 4, 0x0B);
}

void write_char(char c) {
    while (!transmit_empty()) {}
    outb(COM1, static_cast<uint8_t>(c));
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
