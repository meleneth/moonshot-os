#include <cstddef>
#include <cstdint>

extern "C" void* memset(void* dest, int value, size_t count) {
    auto* out = static_cast<uint8_t*>(dest);
    const uint8_t byte = static_cast<uint8_t>(value);
    for (size_t i = 0; i < count; ++i) {
        out[i] = byte;
    }
    return dest;
}

extern "C" void* memcpy(void* dest, const void* src, size_t count) {
    auto* out = static_cast<uint8_t*>(dest);
    const auto* in = static_cast<const uint8_t*>(src);
    for (size_t i = 0; i < count; ++i) {
        out[i] = in[i];
    }
    return dest;
}
