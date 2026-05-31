#include "tcp_segment.hpp"

namespace tcp_segment {

namespace {

constexpr uint8_t FLAG_FIN = 0x01;
constexpr uint8_t FLAG_SYN = 0x02;
constexpr uint8_t FLAG_RST = 0x04;
constexpr uint8_t FLAG_PSH = 0x08;
constexpr uint8_t FLAG_ACK = 0x10;
constexpr uint8_t FLAG_URG = 0x20;

uint16_t read_be16(const uint8_t* bytes) {
    return static_cast<uint16_t>((static_cast<uint16_t>(bytes[0]) << 8) | bytes[1]);
}

uint32_t read_be32(const uint8_t* bytes) {
    return (static_cast<uint32_t>(bytes[0]) << 24) |
           (static_cast<uint32_t>(bytes[1]) << 16) |
           (static_cast<uint32_t>(bytes[2]) << 8) |
           static_cast<uint32_t>(bytes[3]);
}

void write_be16(uint8_t* dest, uint16_t value) {
    dest[0] = static_cast<uint8_t>(value >> 8);
    dest[1] = static_cast<uint8_t>(value);
}

void write_be32(uint8_t* dest, uint32_t value) {
    dest[0] = static_cast<uint8_t>(value >> 24);
    dest[1] = static_cast<uint8_t>(value >> 16);
    dest[2] = static_cast<uint8_t>(value >> 8);
    dest[3] = static_cast<uint8_t>(value);
}

tcp_fsm::TcpFlags parse_flags(uint8_t bits) {
    return tcp_fsm::TcpFlags{
        .fin = (bits & FLAG_FIN) != 0,
        .syn = (bits & FLAG_SYN) != 0,
        .rst = (bits & FLAG_RST) != 0,
        .psh = (bits & FLAG_PSH) != 0,
        .ack = (bits & FLAG_ACK) != 0,
        .urg = (bits & FLAG_URG) != 0,
    };
}

uint8_t encode_flags(tcp_fsm::TcpFlags flags) {
    uint8_t bits = 0;
    if (flags.fin) bits |= FLAG_FIN;
    if (flags.syn) bits |= FLAG_SYN;
    if (flags.rst) bits |= FLAG_RST;
    if (flags.psh) bits |= FLAG_PSH;
    if (flags.ack) bits |= FLAG_ACK;
    if (flags.urg) bits |= FLAG_URG;
    return bits;
}

bool copy_bytes(uint8_t* dest, const uint8_t* src, uint64_t size) {
    if (size != 0 && src == nullptr) {
        return false;
    }
    for (uint64_t i = 0; i < size; ++i) {
        dest[i] = src[i];
    }
    return true;
}

} // namespace

ParseResult parse_segment(const uint8_t* bytes, uint64_t size, ParsedSegment* out) {
    if (out == nullptr) return ParseResult::NullOutput;
    if (bytes == nullptr) return ParseResult::NullInput;
    if (size < TCP_MIN_HEADER_SIZE) return ParseResult::TooShort;

    const uint8_t data_offset_words = static_cast<uint8_t>(bytes[12] >> 4);
    const uint8_t header_length = static_cast<uint8_t>(data_offset_words * 4);
    if (header_length < TCP_MIN_HEADER_SIZE) return ParseResult::HeaderTooSmall;
    if (header_length > TCP_MAX_HEADER_SIZE) return ParseResult::HeaderTooLarge;
    if (size < header_length) return ParseResult::HeaderTruncated;

    const uint64_t payload_length = size - header_length;
    ParsedSegment parsed{
        .view = tcp_fsm::TcpSegmentView{
            .src_port = read_be16(bytes),
            .dst_port = read_be16(bytes + 2),
            .seq = tcp_fsm::TcpSeq{.value = read_be32(bytes + 4)},
            .ack = tcp_fsm::TcpSeq{.value = read_be32(bytes + 8)},
            .flags = parse_flags(bytes[13]),
            .window = read_be16(bytes + 14),
            .payload = payload_length == 0 ? nullptr : bytes + header_length,
            .payload_length = payload_length,
        },
        .header_length = header_length,
        .options = header_length == TCP_MIN_HEADER_SIZE ? nullptr : bytes + TCP_MIN_HEADER_SIZE,
        .options_length = static_cast<uint8_t>(header_length - TCP_MIN_HEADER_SIZE),
        .checksum = read_be16(bytes + 16),
        .urgent_pointer = read_be16(bytes + 18),
    };

    *out = parsed;
    return ParseResult::Ok;
}

BuildOutput build_segment(const BuildRequest& request, uint8_t* dest, uint64_t capacity) {
    if (dest == nullptr) {
        return BuildOutput{.result = BuildResult::NullOutput, .size = 0};
    }
    if (request.options_length > TCP_MAX_OPTIONS_SIZE || (request.options_length % 4) != 0) {
        return BuildOutput{.result = BuildResult::InvalidOptionsLength, .size = 0};
    }
    if (request.payload_length != 0 && request.payload == nullptr) {
        return BuildOutput{.result = BuildResult::InvalidPayload, .size = 0};
    }
    if (request.options_length != 0 && request.options == nullptr) {
        return BuildOutput{.result = BuildResult::InvalidOptionsLength, .size = 0};
    }

    const uint8_t header_length = static_cast<uint8_t>(TCP_MIN_HEADER_SIZE + request.options_length);
    const uint64_t total_size = static_cast<uint64_t>(header_length) + request.payload_length;
    if (capacity < total_size) {
        return BuildOutput{.result = BuildResult::BufferTooSmall, .size = total_size};
    }

    write_be16(dest, request.src_port);
    write_be16(dest + 2, request.dst_port);
    write_be32(dest + 4, request.seq.value);
    write_be32(dest + 8, request.ack.value);
    dest[12] = static_cast<uint8_t>((header_length / 4) << 4);
    dest[13] = encode_flags(request.flags);
    write_be16(dest + 14, request.window);
    write_be16(dest + 16, request.checksum);
    write_be16(dest + 18, request.urgent_pointer);

    if (!copy_bytes(dest + TCP_MIN_HEADER_SIZE, request.options, request.options_length)) {
        return BuildOutput{.result = BuildResult::InvalidOptionsLength, .size = 0};
    }
    if (!copy_bytes(dest + header_length, request.payload, request.payload_length)) {
        return BuildOutput{.result = BuildResult::InvalidPayload, .size = 0};
    }

    return BuildOutput{.result = BuildResult::Ok, .size = total_size};
}

} // namespace tcp_segment
