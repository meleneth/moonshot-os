#pragma once

#include "moonshot_abi.hpp"

#include <stdint.h>

namespace http_response_buffer {

enum class ContentLengthState : uint8_t {
    None,
    Generated,
    Preserved,
};

struct ResponseBuffer {
    uint8_t* data;
    uint64_t capacity;
    uint64_t size;
    uint64_t header_end;
    uint64_t body_size;
    bool overflow;
    bool has_content_length;
    bool has_connection;
    bool separator_written;
    ContentLengthState content_length_state;
};

void reset(ResponseBuffer& buffer, uint8_t* data, uint64_t capacity);
bool append_bytes(ResponseBuffer& buffer, const uint8_t* bytes, uint64_t size);
bool append_cstr(ResponseBuffer& buffer, const char* text);
bool append_status(ResponseBuffer& buffer, uint64_t status);
bool append_header(ResponseBuffer& buffer, moonshot::ByteSpan name, moonshot::ByteSpan value);
bool append_connection_close(ResponseBuffer& buffer);
bool append_body(ResponseBuffer& buffer, const uint8_t* bytes, uint64_t size);
bool finish(ResponseBuffer& buffer);
bool header_name_is_content_length(moonshot::ByteSpan name);
bool header_name_is_connection(moonshot::ByteSpan name);
bool write_decimal_u64(uint64_t value, char* out, uint64_t capacity, uint64_t* size);

} // namespace http_response_buffer
