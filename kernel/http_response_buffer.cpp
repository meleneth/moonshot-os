#include "http_response_buffer.hpp"

namespace http_response_buffer {

namespace {

constexpr char CONTENT_LENGTH_NAME[] = "content-length";
constexpr uint64_t CONTENT_LENGTH_NAME_SIZE = sizeof(CONTENT_LENGTH_NAME) - 1;
constexpr char CONNECTION_NAME[] = "connection";
constexpr uint64_t CONNECTION_NAME_SIZE = sizeof(CONNECTION_NAME) - 1;
constexpr char HEADER_SEPARATOR[] = "\n";

char ascii_lower(char c) {
    if (c >= 'A' && c <= 'Z') {
        return static_cast<char>(c - 'A' + 'a');
    }
    return c;
}

uint64_t cstr_size(const char* text) {
    uint64_t size = 0;
    while (text[size] != '\0') {
        ++size;
    }
    return size;
}

bool insert_bytes(ResponseBuffer& buffer, uint64_t offset, const uint8_t* bytes, uint64_t size) {
    if (buffer.overflow) {
        return false;
    }
    if (offset > buffer.size || (bytes == nullptr && size != 0)) {
        buffer.overflow = true;
        return false;
    }
    if (buffer.size > buffer.capacity || size > buffer.capacity - buffer.size) {
        buffer.overflow = true;
        return false;
    }

    uint64_t i = buffer.size;
    while (i > offset) {
        --i;
        buffer.data[i + size] = buffer.data[i];
    }
    for (uint64_t j = 0; j < size; ++j) {
        buffer.data[offset + j] = bytes[j];
    }
    buffer.size += size;
    return true;
}

bool append_generated_content_length(ResponseBuffer& buffer) {
    char value[20]{};
    uint64_t value_size = 0;
    if (!write_decimal_u64(buffer.body_size, value, sizeof(value), &value_size)) {
        buffer.overflow = true;
        return false;
    }

    uint8_t line[CONTENT_LENGTH_NAME_SIZE + 2 + sizeof(value) + 1]{};
    uint64_t line_size = 0;
    for (uint64_t i = 0; i < CONTENT_LENGTH_NAME_SIZE; ++i) {
        line[line_size++] = static_cast<uint8_t>(CONTENT_LENGTH_NAME[i]);
    }
    line[line_size++] = static_cast<uint8_t>(':');
    line[line_size++] = static_cast<uint8_t>(' ');
    for (uint64_t i = 0; i < value_size; ++i) {
        line[line_size++] = static_cast<uint8_t>(value[i]);
    }
    line[line_size++] = static_cast<uint8_t>('\n');

    const uint64_t offset = buffer.separator_written ? buffer.header_end : buffer.size;
    const bool ok = insert_bytes(buffer, offset, line, line_size);
    if (ok && buffer.separator_written) {
        buffer.header_end += line_size;
        buffer.content_length_state = ContentLengthState::Generated;
    }
    if (ok && !buffer.separator_written) {
        buffer.content_length_state = ContentLengthState::Generated;
    }
    return ok;
}

bool insert_header_line(ResponseBuffer& buffer, const uint8_t* line, uint64_t line_size) {
    const uint64_t offset = buffer.separator_written ? buffer.header_end : buffer.size;
    const bool ok = insert_bytes(buffer, offset, line, line_size);
    if (ok && buffer.separator_written) {
        buffer.header_end += line_size;
    }
    return ok;
}

bool write_separator(ResponseBuffer& buffer) {
    if (buffer.separator_written) {
        return true;
    }
    buffer.header_end = buffer.size;
    if (!append_cstr(buffer, HEADER_SEPARATOR)) {
        return false;
    }
    buffer.separator_written = true;
    return true;
}

} // namespace

void reset(ResponseBuffer& buffer, uint8_t* data, uint64_t capacity) {
    buffer.data = data;
    buffer.capacity = capacity;
    buffer.size = 0;
    buffer.header_end = 0;
    buffer.body_size = 0;
    buffer.overflow = false;
    buffer.has_content_length = false;
    buffer.has_connection = false;
    buffer.separator_written = false;
    buffer.content_length_state = ContentLengthState::None;
}

bool append_bytes(ResponseBuffer& buffer, const uint8_t* bytes, uint64_t size) {
    if (buffer.overflow) {
        return false;
    }
    if (bytes == nullptr && size != 0) {
        buffer.overflow = true;
        return false;
    }
    if (buffer.size > buffer.capacity || size > buffer.capacity - buffer.size) {
        buffer.overflow = true;
        return false;
    }
    for (uint64_t i = 0; i < size; ++i) {
        buffer.data[buffer.size + i] = bytes[i];
    }
    buffer.size += size;
    return true;
}

bool append_cstr(ResponseBuffer& buffer, const char* text) {
    return append_bytes(buffer, reinterpret_cast<const uint8_t*>(text), cstr_size(text));
}

bool append_status(ResponseBuffer& buffer, uint64_t status) {
    if (!append_cstr(buffer, "HTTP/1.1 ")) {
        return false;
    }
    if (status == 200) {
        return append_cstr(buffer, "200 OK\n");
    }
    return append_cstr(buffer, "Unknown\n");
}

bool append_header(ResponseBuffer& buffer, moonshot::ByteSpan name, moonshot::ByteSpan value) {
    if (header_name_is_content_length(name)) {
        buffer.has_content_length = true;
        buffer.content_length_state = ContentLengthState::Preserved;
    } else if (header_name_is_connection(name)) {
        buffer.has_connection = true;
    }
    return append_bytes(buffer, name.data, name.size)
        && append_cstr(buffer, ": ")
        && append_bytes(buffer, value.data, value.size)
        && append_cstr(buffer, "\n");
}

bool append_connection_close(ResponseBuffer& buffer) {
    if (buffer.has_connection) {
        return true;
    }
    constexpr char line[] = "connection: close\n";
    const bool ok = insert_header_line(
        buffer,
        reinterpret_cast<const uint8_t*>(line),
        sizeof(line) - 1
    );
    if (ok) {
        buffer.has_connection = true;
    }
    return ok;
}

bool append_body(ResponseBuffer& buffer, const uint8_t* bytes, uint64_t size) {
    if (!write_separator(buffer)) {
        return false;
    }
    if (size > UINT64_MAX - buffer.body_size) {
        buffer.overflow = true;
        return false;
    }
    if (!append_bytes(buffer, bytes, size)) {
        return false;
    }
    buffer.body_size += size;
    return true;
}

bool finish(ResponseBuffer& buffer) {
    if (!buffer.has_content_length && !append_generated_content_length(buffer)) {
        return false;
    }
    return write_separator(buffer);
}

bool header_name_is_content_length(moonshot::ByteSpan name) {
    if (name.size != CONTENT_LENGTH_NAME_SIZE || name.data == nullptr) {
        return false;
    }
    for (uint64_t i = 0; i < CONTENT_LENGTH_NAME_SIZE; ++i) {
        const char got = ascii_lower(static_cast<char>(name.data[i]));
        if (got != CONTENT_LENGTH_NAME[i]) {
            return false;
        }
    }
    return true;
}

bool header_name_is_connection(moonshot::ByteSpan name) {
    if (name.size != CONNECTION_NAME_SIZE || name.data == nullptr) {
        return false;
    }
    for (uint64_t i = 0; i < CONNECTION_NAME_SIZE; ++i) {
        const char got = ascii_lower(static_cast<char>(name.data[i]));
        if (got != CONNECTION_NAME[i]) {
            return false;
        }
    }
    return true;
}

bool write_decimal_u64(uint64_t value, char* out, uint64_t capacity, uint64_t* size) {
    if (out == nullptr || size == nullptr || capacity == 0) {
        return false;
    }

    char reversed[20]{};
    uint64_t count = 0;
    do {
        reversed[count++] = static_cast<char>('0' + (value % 10));
        value /= 10;
    } while (value != 0);

    if (count > capacity) {
        return false;
    }
    for (uint64_t i = 0; i < count; ++i) {
        out[i] = reversed[count - i - 1];
    }
    *size = count;
    return true;
}

} // namespace http_response_buffer
