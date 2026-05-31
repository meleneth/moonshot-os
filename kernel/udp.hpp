#pragma once

#include "ipv4_route.hpp"

#include <stdint.h>

namespace udp {

constexpr uint8_t UDP_HEADER_SIZE = 8;
constexpr uint16_t UDP_MAX_DATAGRAM_SIZE = 65535;

struct UdpDatagramView {
    uint16_t src_port;
    uint16_t dst_port;
    uint16_t length;
    uint16_t checksum;
    const uint8_t* payload;
    uint32_t payload_length;
};

enum class UdpParseStatus {
    Ok,
    NullInput,
    TooShort,
    LengthTooSmall,
    PayloadLengthMismatch,
};

struct UdpParseResult {
    UdpParseStatus status;
    UdpDatagramView datagram;
};

enum class UdpBuildStatus {
    Ok,
    NullOutput,
    InvalidPayload,
    PacketTooLarge,
    BufferTooSmall,
};

struct UdpBuildResult {
    UdpBuildStatus status;
    uint32_t size;
};

UdpParseResult parse_udp_datagram(const uint8_t* bytes, uint32_t size);

UdpBuildResult build_udp_datagram(
    ipv4_route::Ipv4Address src_ip,
    ipv4_route::Ipv4Address dst_ip,
    uint16_t src_port,
    uint16_t dst_port,
    const uint8_t* payload,
    uint32_t payload_size,
    uint8_t* output_buffer,
    uint32_t output_buffer_size
);

} // namespace udp
