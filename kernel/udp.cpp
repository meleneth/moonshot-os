#include "udp.hpp"

namespace udp {

namespace {

void write_be16(uint8_t* dest, uint16_t value) {
    dest[0] = static_cast<uint8_t>(value >> 8);
    dest[1] = static_cast<uint8_t>(value);
}

uint16_t read_be16(const uint8_t* bytes) {
    return static_cast<uint16_t>((static_cast<uint16_t>(bytes[0]) << 8) | bytes[1]);
}

uint32_t fold_checksum_word(uint32_t sum, uint16_t word) {
    sum += word;
    return (sum & 0xffffu) + (sum >> 16);
}

uint32_t checksum_bytes_sum(uint32_t sum, const uint8_t* bytes, uint32_t size) {
    uint32_t i = 0;
    while (i + 1 < size) {
        sum = fold_checksum_word(sum, static_cast<uint16_t>((static_cast<uint16_t>(bytes[i]) << 8) | bytes[i + 1]));
        i += 2;
    }
    if (i < size) {
        sum = fold_checksum_word(sum, static_cast<uint16_t>(static_cast<uint16_t>(bytes[i]) << 8));
    }
    return sum;
}

uint16_t finish_checksum(uint32_t sum) {
    while ((sum >> 16) != 0) {
        sum = (sum & 0xffffu) + (sum >> 16);
    }
    return static_cast<uint16_t>(~sum);
}

uint16_t udp_checksum(
    ipv4_route::Ipv4Address src_ip,
    ipv4_route::Ipv4Address dst_ip,
    const uint8_t* udp_bytes,
    uint16_t udp_length
) {
    uint32_t sum = 0;
    sum = fold_checksum_word(sum, static_cast<uint16_t>(src_ip.value >> 16));
    sum = fold_checksum_word(sum, static_cast<uint16_t>(src_ip.value));
    sum = fold_checksum_word(sum, static_cast<uint16_t>(dst_ip.value >> 16));
    sum = fold_checksum_word(sum, static_cast<uint16_t>(dst_ip.value));
    sum = fold_checksum_word(sum, ipv4_route::IPV4_PROTOCOL_UDP);
    sum = fold_checksum_word(sum, udp_length);
    sum = checksum_bytes_sum(sum, udp_bytes, udp_length);
    return finish_checksum(sum);
}

} // namespace

UdpParseResult parse_udp_datagram(const uint8_t* bytes, uint32_t size) {
    if (bytes == nullptr) {
        return UdpParseResult{.status = UdpParseStatus::NullInput, .datagram = {}};
    }
    if (size < UDP_HEADER_SIZE) {
        return UdpParseResult{.status = UdpParseStatus::TooShort, .datagram = {}};
    }

    const uint16_t length = read_be16(bytes + 4);
    if (length < UDP_HEADER_SIZE) {
        return UdpParseResult{.status = UdpParseStatus::LengthTooSmall, .datagram = {}};
    }
    if (size < length) {
        return UdpParseResult{.status = UdpParseStatus::PayloadLengthMismatch, .datagram = {}};
    }

    const uint32_t payload_length = static_cast<uint32_t>(length - UDP_HEADER_SIZE);
    return UdpParseResult{
        .status = UdpParseStatus::Ok,
        .datagram = UdpDatagramView{
            .src_port = read_be16(bytes),
            .dst_port = read_be16(bytes + 2),
            .length = length,
            .checksum = read_be16(bytes + 6),
            .payload = payload_length == 0 ? nullptr : bytes + UDP_HEADER_SIZE,
            .payload_length = payload_length,
        },
    };
}

UdpBuildResult build_udp_datagram(
    ipv4_route::Ipv4Address src_ip,
    ipv4_route::Ipv4Address dst_ip,
    uint16_t src_port,
    uint16_t dst_port,
    const uint8_t* payload,
    uint32_t payload_size,
    uint8_t* output_buffer,
    uint32_t output_buffer_size
) {
    if (output_buffer == nullptr) {
        return UdpBuildResult{.status = UdpBuildStatus::NullOutput, .size = 0};
    }
    if (payload_size != 0 && payload == nullptr) {
        return UdpBuildResult{.status = UdpBuildStatus::InvalidPayload, .size = 0};
    }
    if (payload_size > UDP_MAX_DATAGRAM_SIZE - UDP_HEADER_SIZE) {
        return UdpBuildResult{.status = UdpBuildStatus::PacketTooLarge, .size = 0};
    }

    const uint16_t udp_length = static_cast<uint16_t>(UDP_HEADER_SIZE + payload_size);
    if (output_buffer_size < udp_length) {
        return UdpBuildResult{.status = UdpBuildStatus::BufferTooSmall, .size = udp_length};
    }

    write_be16(output_buffer, src_port);
    write_be16(output_buffer + 2, dst_port);
    write_be16(output_buffer + 4, udp_length);
    write_be16(output_buffer + 6, 0);
    for (uint32_t i = 0; i < payload_size; ++i) {
        output_buffer[UDP_HEADER_SIZE + i] = payload[i];
    }

    write_be16(output_buffer + 6, udp_checksum(src_ip, dst_ip, output_buffer, udp_length));
    return UdpBuildResult{.status = UdpBuildStatus::Ok, .size = udp_length};
}

} // namespace udp
