#pragma once

#include "tcp_fsm.hpp"

#include <stdint.h>

namespace tcp_segment {

constexpr uint8_t TCP_MIN_HEADER_SIZE = 20;
constexpr uint8_t TCP_MAX_HEADER_SIZE = 60;
constexpr uint8_t TCP_MAX_OPTIONS_SIZE = TCP_MAX_HEADER_SIZE - TCP_MIN_HEADER_SIZE;

enum class ParseResult {
    Ok,
    NullOutput,
    NullInput,
    TooShort,
    HeaderTooSmall,
    HeaderTooLarge,
    HeaderTruncated,
};

struct ParsedSegment {
    tcp_fsm::TcpSegmentView view;
    uint8_t header_length;
    const uint8_t* options;
    uint8_t options_length;
    uint16_t checksum;
    uint16_t urgent_pointer;
};

ParseResult parse_segment(const uint8_t* bytes, uint64_t size, ParsedSegment* out);

enum class BuildResult {
    Ok,
    NullOutput,
    BufferTooSmall,
    InvalidOptionsLength,
    InvalidPayload,
};

struct BuildRequest {
    uint16_t src_port;
    uint16_t dst_port;
    tcp_fsm::TcpSeq seq;
    tcp_fsm::TcpSeq ack;
    tcp_fsm::TcpFlags flags;
    uint16_t window;
    uint16_t checksum;
    uint16_t urgent_pointer;
    const uint8_t* options;
    uint8_t options_length;
    const uint8_t* payload;
    uint64_t payload_length;
};

struct BuildOutput {
    BuildResult result;
    uint64_t size;
};

BuildOutput build_segment(const BuildRequest& request, uint8_t* dest, uint64_t capacity);

} // namespace tcp_segment
