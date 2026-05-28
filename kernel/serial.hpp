#pragma once
#include <stddef.h>
#include <stdint.h>

namespace serial {
void init();
void enable_receive_interrupts();
void handle_receive_interrupt();
bool read_received_char(char* out);
uint32_t dropped_input_bytes();
bool input_ready();
char read_char_blocking();
void write_char(char c);
void write(const char* s);
void write(const char* s, size_t len);
void write_hex(unsigned long long v);
}
