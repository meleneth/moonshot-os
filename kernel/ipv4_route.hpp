#pragma once

#include <stdint.h>

namespace ipv4_route {

constexpr uint8_t IPV4_MIN_HEADER_SIZE = 20;
constexpr uint8_t IPV4_MAX_HEADER_SIZE = 60;
constexpr uint8_t IPV4_PROTOCOL_TCP = 6;
constexpr uint8_t IPV4_PROTOCOL_UDP = 17;

struct Ipv4Address {
    uint32_t value;
};

constexpr Ipv4Address ipv4_addr(uint8_t a, uint8_t b, uint8_t c, uint8_t d) {
    return Ipv4Address{
        .value = (static_cast<uint32_t>(a) << 24) |
                 (static_cast<uint32_t>(b) << 16) |
                 (static_cast<uint32_t>(c) << 8) |
                 static_cast<uint32_t>(d),
    };
}

constexpr bool addr_eq(Ipv4Address left, Ipv4Address right) {
    return left.value == right.value;
}

enum class ParseResult {
    Ok,
    NullOutput,
    NullInput,
    TooShort,
    NotIpv4,
    HeaderTooSmall,
    HeaderTooLarge,
    HeaderTruncated,
    TotalLengthTooSmall,
    TotalLengthTruncated,
};

struct Ipv4PacketView {
    Ipv4Address src;
    Ipv4Address dst;
    uint8_t protocol;
    uint8_t ttl;
    uint16_t identification;
    uint16_t fragment_offset;
    bool more_fragments;
    const uint8_t* payload;
    uint64_t payload_length;
    uint8_t header_length;
    uint16_t total_length;
};

ParseResult parse_packet(const uint8_t* bytes, uint64_t size, Ipv4PacketView* out);

enum class RouteActionKind {
    DeliverTcp,
    DeliverUdp,
    Drop,
};

enum class DropReason {
    None,
    ParseError,
    NotForLocalAddress,
    UnsupportedProtocol,
    Fragmented,
};

struct RouteConfig {
    Ipv4Address local_address;
    bool accept_limited_broadcast;
};

struct RouteResult {
    RouteActionKind action;
    DropReason drop_reason;
    ParseResult parse_result;
    Ipv4PacketView packet;
};

RouteResult route_packet(const RouteConfig& config, const uint8_t* bytes, uint64_t size);

} // namespace ipv4_route
