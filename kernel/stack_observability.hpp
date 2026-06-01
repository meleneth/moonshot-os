#pragma once

#include <stddef.h>
#include <stdint.h>

namespace stack_observability {

constexpr uint8_t STACK_WATERMARK_PATTERN = 0xa5;
constexpr size_t LOW_STACK_WARNING_BYTES = 8 * 1024;

struct StackReport {
    uintptr_t base;
    uintptr_t top;
    uintptr_t current_sp;
    size_t size;
    size_t current_used;
    size_t current_free;
    size_t watermark_used;
    size_t watermark_free;
    bool current_sp_within_stack;
    bool low_stack;
};

inline void fill_watermark(uint8_t* base, size_t size, uint8_t pattern = STACK_WATERMARK_PATTERN) {
    if (base == nullptr) return;
    for (size_t i = 0; i < size; ++i) {
        base[i] = pattern;
    }
}

inline size_t measure_watermark_free(
    const uint8_t* base,
    size_t size,
    uint8_t pattern = STACK_WATERMARK_PATTERN
) {
    if (base == nullptr) return 0;
    size_t free_bytes = 0;
    while (free_bytes < size && base[free_bytes] == pattern) {
        ++free_bytes;
    }
    return free_bytes;
}

inline StackReport make_stack_report(
    uintptr_t base,
    size_t size,
    uintptr_t current_sp,
    size_t warning_threshold = LOW_STACK_WARNING_BYTES,
    size_t watermark_free = static_cast<size_t>(-1)
) {
    const uintptr_t top = base + size;
    const bool within = size != 0 && current_sp >= base && current_sp <= top;
    const size_t current_free = within ? static_cast<size_t>(current_sp - base) : size;
    const size_t current_used = within ? static_cast<size_t>(top - current_sp) : 0;
    const size_t observed_watermark_free = watermark_free == static_cast<size_t>(-1) ? size : watermark_free;
    const size_t observed_watermark_used = size >= observed_watermark_free ? size - observed_watermark_free : 0;

    return StackReport{
        .base = base,
        .top = top,
        .current_sp = current_sp,
        .size = size,
        .current_used = current_used,
        .current_free = current_free,
        .watermark_used = observed_watermark_used,
        .watermark_free = observed_watermark_free,
        .current_sp_within_stack = within,
        .low_stack = within ? current_free < warning_threshold : observed_watermark_free < warning_threshold,
    };
}

void init(uint8_t* base, size_t size, size_t warning_threshold = LOW_STACK_WARNING_BYTES);
StackReport report();
void log_report(const char* label);

} // namespace stack_observability
