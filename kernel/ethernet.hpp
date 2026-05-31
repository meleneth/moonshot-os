#pragma once

#include <stdint.h>

namespace ethernet {

constexpr uint16_t ETHERTYPE_IPV4 = 0x0800;
constexpr uint16_t ETHERTYPE_ARP = 0x0806;
constexpr uint64_t ETHERNET_HEADER_SIZE = 14;

struct EthernetMac {
    uint8_t bytes[6];
};

constexpr EthernetMac ETHERNET_BROADCAST_MAC{{0xff, 0xff, 0xff, 0xff, 0xff, 0xff}};

enum class ParseResult {
    Ok,
    NullInput,
    NullOutput,
    TooShort,
};

struct EthernetFrameView {
    EthernetMac dst;
    EthernetMac src;
    uint16_t ethertype;
    const uint8_t* payload;
    uint64_t payload_length;
};

using EthernetParsedFrame = EthernetFrameView;

enum class BuildResult {
    Ok,
    NullOutput,
    InvalidPayload,
    BufferTooSmall,
};

struct BuildOutput {
    BuildResult result;
    uint64_t size;
};

bool mac_eq(EthernetMac left, EthernetMac right);

ParseResult parse_ethernet_frame(const uint8_t* bytes, uint64_t size, EthernetFrameView* out);

BuildOutput build_ethernet_frame(
    EthernetMac dst,
    EthernetMac src,
    uint16_t ethertype,
    const uint8_t* payload,
    uint64_t payload_size,
    uint8_t* output,
    uint64_t output_capacity
);

} // namespace ethernet
