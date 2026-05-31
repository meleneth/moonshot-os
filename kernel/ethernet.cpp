#include "ethernet.hpp"

namespace ethernet {

namespace {

uint16_t read_be16(const uint8_t* bytes) {
    return static_cast<uint16_t>((static_cast<uint16_t>(bytes[0]) << 8) | bytes[1]);
}

void write_be16(uint8_t* bytes, uint16_t value) {
    bytes[0] = static_cast<uint8_t>((value >> 8) & 0xff);
    bytes[1] = static_cast<uint8_t>(value & 0xff);
}

void copy_mac(uint8_t* dest, EthernetMac src) {
    for (uint8_t i = 0; i < 6; ++i) {
        dest[i] = src.bytes[i];
    }
}

} // namespace

bool mac_eq(EthernetMac left, EthernetMac right) {
    for (uint8_t i = 0; i < 6; ++i) {
        if (left.bytes[i] != right.bytes[i]) return false;
    }
    return true;
}

ParseResult parse_ethernet_frame(const uint8_t* bytes, uint64_t size, EthernetFrameView* out) {
    if (out == nullptr) return ParseResult::NullOutput;
    if (bytes == nullptr) return ParseResult::NullInput;
    if (size < ETHERNET_HEADER_SIZE) return ParseResult::TooShort;

    EthernetMac dst{};
    EthernetMac src{};
    for (uint8_t i = 0; i < 6; ++i) {
        dst.bytes[i] = bytes[i];
        src.bytes[i] = bytes[6 + i];
    }

    *out = EthernetFrameView{
        .dst = dst,
        .src = src,
        .ethertype = read_be16(bytes + 12),
        .payload = bytes + ETHERNET_HEADER_SIZE,
        .payload_length = size - ETHERNET_HEADER_SIZE,
    };
    return ParseResult::Ok;
}

BuildOutput build_ethernet_frame(
    EthernetMac dst,
    EthernetMac src,
    uint16_t ethertype,
    const uint8_t* payload,
    uint64_t payload_size,
    uint8_t* output,
    uint64_t output_capacity
) {
    if (output == nullptr) return BuildOutput{.result = BuildResult::NullOutput, .size = 0};
    if (payload == nullptr && payload_size != 0) {
        return BuildOutput{.result = BuildResult::InvalidPayload, .size = 0};
    }
    if (payload_size > UINT64_MAX - ETHERNET_HEADER_SIZE) {
        return BuildOutput{.result = BuildResult::BufferTooSmall, .size = 0};
    }

    const uint64_t frame_size = ETHERNET_HEADER_SIZE + payload_size;
    if (output_capacity < frame_size) {
        return BuildOutput{.result = BuildResult::BufferTooSmall, .size = 0};
    }

    copy_mac(output, dst);
    copy_mac(output + 6, src);
    write_be16(output + 12, ethertype);
    for (uint64_t i = 0; i < payload_size; ++i) {
        output[ETHERNET_HEADER_SIZE + i] = payload[i];
    }

    return BuildOutput{.result = BuildResult::Ok, .size = frame_size};
}

} // namespace ethernet
