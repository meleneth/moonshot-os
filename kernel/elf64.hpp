#pragma once
#include <stddef.h>
#include <stdint.h>

namespace elf64 {
using EntryPoint = void (*)(void*);

EntryPoint load_executable(const void* image, size_t size);

uint8_t* hello_stack_base();
uint8_t* hello_stack_top();
}
