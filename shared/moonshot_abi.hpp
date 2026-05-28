#pragma once

#include <stddef.h>
#include <stdint.h>

namespace moonshot {

class Capability {
public:
    Capability(const Capability&) = default;
    Capability& operator=(const Capability&) = default;

#ifdef MOONSHOT_KERNEL_ABI
    static constexpr Capability from_slot(uint64_t slot) {
        return Capability(slot);
    }

    constexpr uint64_t kernel_slot() const {
        return slot_;
    }
#endif

private:
    constexpr explicit Capability(uint64_t slot) : slot_(slot) {}

    uint64_t slot_;

    friend class Start;
};

class Op {
public:
    static constexpr Op serial_write() {
        return Op(1);
    }

#ifdef MOONSHOT_KERNEL_ABI
    constexpr uint64_t kernel_value() const {
        return value_;
    }
#endif

private:
    constexpr explicit Op(uint64_t value) : value_(value) {}

    uint64_t value_;

    friend class Start;
};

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

class Start {
public:
    constexpr Capability serial() const {
        return serial_cap_;
    }

    uint64_t invoke(Capability cap, Op op, ByteSpan bytes) const {
        return call_(cap.slot_, op.value_, reinterpret_cast<uint64_t>(bytes.data), bytes.size);
    }

    uint64_t write(Capability cap, ByteSpan bytes) const {
        return invoke(cap, Op::serial_write(), bytes);
    }

    uint64_t probe(uint64_t value) const {
        return probe_(value);
    }

#ifdef MOONSHOT_KERNEL_ABI
    static constexpr Start make(
        uint64_t (*call)(uint64_t cap, uint64_t op, uint64_t arg0, uint64_t arg1),
        Capability serial_cap,
        uint64_t (*probe)(uint64_t)
    ) {
        return Start(call, serial_cap, probe);
    }
#endif

private:
    using Call = uint64_t (*)(uint64_t cap, uint64_t op, uint64_t arg0, uint64_t arg1);
    using Probe = uint64_t (*)(uint64_t value);

    constexpr Start(Call call, Capability serial_cap, Probe probe)
        : call_(call), serial_cap_(serial_cap), probe_(probe) {}

    Call call_;
    Capability serial_cap_;
    Probe probe_;
};

} // namespace moonshot
