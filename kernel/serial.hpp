#pragma once
#include <stddef.h>

namespace serial {
void init();
bool input_ready();
char read_char_blocking();
void write_char(char c);
void write(const char* s);
void write(const char* s, size_t len);
void write_hex(unsigned long long v);
}
