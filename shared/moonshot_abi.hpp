#pragma once

#include <stddef.h>
#include <stdint.h>

namespace moonshot {

constexpr uint64_t ABI_SERIAL_WRITE = 1;
constexpr uint64_t ABI_EXIT = 2;

struct ByteSpan {
    const uint8_t* data;
    size_t size;

    static ByteSpan from(const char* data, size_t size) {
        return {reinterpret_cast<const uint8_t*>(data), size};
    }

    static constexpr ByteSpan from(const uint8_t* data, size_t size) {
        return {data, size};
    }
};

} // namespace moonshot
