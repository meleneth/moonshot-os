#include "ipv4_route.hpp"

namespace ipv4_route {

namespace {

constexpr uint8_t VERSION_IPV4 = 4;
constexpr uint16_t FLAG_MORE_FRAGMENTS = 0x2000;
constexpr uint16_t FRAGMENT_OFFSET_MASK = 0x1fff;
constexpr Ipv4Address LIMITED_BROADCAST = ipv4_addr(255, 255, 255, 255);

uint16_t read_be16(const uint8_t* bytes) {
    return static_cast<uint16_t>((static_cast<uint16_t>(bytes[0]) << 8) | bytes[1]);
}

uint32_t read_be32(const uint8_t* bytes) {
    return (static_cast<uint32_t>(bytes[0]) << 24) |
           (static_cast<uint32_t>(bytes[1]) << 16) |
           (static_cast<uint32_t>(bytes[2]) << 8) |
           static_cast<uint32_t>(bytes[3]);
}

bool destined_for_local(const RouteConfig& config, Ipv4Address dst) {
    if (addr_eq(dst, config.local_address)) {
        return true;
    }
    return config.accept_limited_broadcast && addr_eq(dst, LIMITED_BROADCAST);
}

RouteResult drop(ParseResult parse_result, DropReason reason) {
    return RouteResult{
        .action = RouteActionKind::Drop,
        .drop_reason = reason,
        .parse_result = parse_result,
        .packet = {},
    };
}

} // namespace

ParseResult parse_packet(const uint8_t* bytes, uint64_t size, Ipv4PacketView* out) {
    if (out == nullptr) return ParseResult::NullOutput;
    if (bytes == nullptr) return ParseResult::NullInput;
    if (size < IPV4_MIN_HEADER_SIZE) return ParseResult::TooShort;

    const uint8_t version = static_cast<uint8_t>(bytes[0] >> 4);
    if (version != VERSION_IPV4) return ParseResult::NotIpv4;

    const uint8_t header_length = static_cast<uint8_t>((bytes[0] & 0x0f) * 4);
    if (header_length < IPV4_MIN_HEADER_SIZE) return ParseResult::HeaderTooSmall;
    if (header_length > IPV4_MAX_HEADER_SIZE) return ParseResult::HeaderTooLarge;
    if (size < header_length) return ParseResult::HeaderTruncated;

    const uint16_t total_length = read_be16(bytes + 2);
    if (total_length < header_length) return ParseResult::TotalLengthTooSmall;
    if (size < total_length) return ParseResult::TotalLengthTruncated;

    const uint16_t fragment = read_be16(bytes + 6);
    const uint64_t payload_length = total_length - header_length;
    *out = Ipv4PacketView{
        .src = Ipv4Address{.value = read_be32(bytes + 12)},
        .dst = Ipv4Address{.value = read_be32(bytes + 16)},
        .protocol = bytes[9],
        .ttl = bytes[8],
        .identification = read_be16(bytes + 4),
        .fragment_offset = static_cast<uint16_t>(fragment & FRAGMENT_OFFSET_MASK),
        .more_fragments = (fragment & FLAG_MORE_FRAGMENTS) != 0,
        .payload = payload_length == 0 ? nullptr : bytes + header_length,
        .payload_length = payload_length,
        .header_length = header_length,
        .total_length = total_length,
    };
    return ParseResult::Ok;
}

RouteResult route_packet(const RouteConfig& config, const uint8_t* bytes, uint64_t size) {
    // Deliberately not implemented yet: forwarding tables, ARP/neighbor
    // resolution, IPv4 header checksum validation, options handling policy,
    // reassembly, ICMP errors, and TTL decrement/forwarding.
    Ipv4PacketView packet{};
    const ParseResult parsed = parse_packet(bytes, size, &packet);
    if (parsed != ParseResult::Ok) {
        return drop(parsed, DropReason::ParseError);
    }
    if (!destined_for_local(config, packet.dst)) {
        return RouteResult{
            .action = RouteActionKind::Drop,
            .drop_reason = DropReason::NotForLocalAddress,
            .parse_result = parsed,
            .packet = packet,
        };
    }
    if (packet.more_fragments || packet.fragment_offset != 0) {
        return RouteResult{
            .action = RouteActionKind::Drop,
            .drop_reason = DropReason::Fragmented,
            .parse_result = parsed,
            .packet = packet,
        };
    }
    if (packet.protocol == IPV4_PROTOCOL_TCP) {
        return RouteResult{
            .action = RouteActionKind::DeliverTcp,
            .drop_reason = DropReason::None,
            .parse_result = parsed,
            .packet = packet,
        };
    }
    if (packet.protocol == IPV4_PROTOCOL_UDP) {
        return RouteResult{
            .action = RouteActionKind::DeliverUdp,
            .drop_reason = DropReason::None,
            .parse_result = parsed,
            .packet = packet,
        };
    }

    return RouteResult{
        .action = RouteActionKind::Drop,
        .drop_reason = DropReason::UnsupportedProtocol,
        .parse_result = parsed,
        .packet = packet,
    };
}

} // namespace ipv4_route
