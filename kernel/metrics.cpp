#include "metrics.hpp"

namespace metrics {
namespace {

uint64_t counters[MAX_ENTRIES]{};

uint16_t index_for(Counter counter) {
    return static_cast<uint16_t>(static_cast<uint16_t>(counter) - 1);
}

void write_le16(uint8_t* dest, uint16_t value) {
    dest[0] = static_cast<uint8_t>(value & 0xff);
    dest[1] = static_cast<uint8_t>((value >> 8) & 0xff);
}

void write_le32(uint8_t* dest, uint32_t value) {
    for (uint8_t i = 0; i < 4; ++i) {
        dest[i] = static_cast<uint8_t>((value >> (i * 8)) & 0xff);
    }
}

void write_le64(uint8_t* dest, uint64_t value) {
    for (uint8_t i = 0; i < 8; ++i) {
        dest[i] = static_cast<uint8_t>((value >> (i * 8)) & 0xff);
    }
}

} // namespace

void increment(Counter counter) {
    const uint16_t index = index_for(counter);
    if (index < MAX_ENTRIES) {
        ++counters[index];
    }
}

uint64_t value(Counter counter) {
    const uint16_t index = index_for(counter);
    if (index >= MAX_ENTRIES) {
        return 0;
    }
    return counters[index];
}

uint16_t snapshot(Entry* entries, uint16_t capacity) {
    if (entries == nullptr || capacity == 0) {
        return 0;
    }

    uint16_t count = 0;
    for (uint16_t i = 0; i < MAX_ENTRIES && count < capacity; ++i) {
        entries[count++] = Entry{
            .counter = static_cast<Counter>(i + 1),
            .value = counters[i],
        };
    }
    return count;
}

size_t write_frame_payload(uint8_t* dest, size_t capacity) {
    constexpr size_t HEADER_SIZE = 8;
    constexpr size_t ENTRY_SIZE = 12;
    constexpr size_t REQUIRED_SIZE = HEADER_SIZE + MAX_ENTRIES * ENTRY_SIZE;
    if (dest == nullptr || capacity < REQUIRED_SIZE) {
        return 0;
    }

    Entry entries[MAX_ENTRIES]{};
    const uint16_t count = snapshot(entries, MAX_ENTRIES);

    write_le32(dest, MAGIC);
    write_le16(dest + 4, VERSION);
    write_le16(dest + 6, count);

    size_t offset = HEADER_SIZE;
    for (uint16_t i = 0; i < count; ++i) {
        write_le16(dest + offset, static_cast<uint16_t>(entries[i].counter));
        write_le16(dest + offset + 2, 0);
        write_le64(dest + offset + 4, entries[i].value);
        offset += ENTRY_SIZE;
    }
    return offset;
}

} // namespace metrics
