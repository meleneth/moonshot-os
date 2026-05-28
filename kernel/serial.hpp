#pragma once
#include <stddef.h>

namespace serial {
void init();
void write_char(char c);
void write(const char* s);
void write(const char* s, size_t len);
void write_hex(unsigned long long v);
}
