#pragma once
#include <stddef.h>

namespace serial {
void init();
void write_char(char c);
void write(const char* s);
void write_hex(unsigned long long v);
}
