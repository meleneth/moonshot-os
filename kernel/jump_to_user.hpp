#pragma once

#include <stdint.h>

extern "C" void jump_to_user(
    void (*entry)(),
    uint64_t stack_top,
    uint64_t arg0
);
