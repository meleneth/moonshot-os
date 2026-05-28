#pragma once

#include <stdint.h>

extern "C" uint64_t jump_to_user(
    void (*entry)(),
    uint64_t stack_top,
    uint64_t arg0
);
