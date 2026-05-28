#pragma once
#include <stddef.h>
#include <stdint.h>

namespace elf64 {
using EntryPoint = void (*)();

EntryPoint load_executable(const void* image, size_t size);

uint64_t map_user_stack();
}
