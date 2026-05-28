#include "http.hpp"

#include "mm/paging.hpp"
#include "serial.hpp"

#include <stddef.h>
#include <stdint.h>

namespace {

struct Slice {
    const char* data;
    size_t size;
};

struct Request {
    Slice method;
    Slice scheme;
    Slice host;
    Slice path;
    Slice query;
    bool valid;
};

constexpr uint64_t ERROR = UINT64_MAX;

constexpr char REQUEST_LINE[] = "GET http://domain/page.html?foo=bar;baz=bam";
constexpr uint64_t USER_HTTP_REQUEST_PAGE = 0x0000000070001000ULL;
constexpr uint64_t USER_HTTP_REQUEST_PAGE_SIZE = 4096;

Request request{};
bool request_page_mapped = false;
bool invocation_accepted = false;
bool response_available = false;
bool response_started = false;
bool response_finished = false;
bool response_body_started = false;

size_t cstr_len(const char* s) {
    size_t n = 0;
    while (s[n] != '\0') ++n;
    return n;
}

bool slice_eq(Slice slice, const char* text) {
    const size_t len = cstr_len(text);
    if (slice.size != len) return false;
    for (size_t i = 0; i < len; ++i) {
        if (slice.data[i] != text[i]) return false;
    }
    return true;
}

const char* find_char(const char* begin, const char* end, char needle) {
    for (const char* p = begin; p < end; ++p) {
        if (*p == needle) return p;
    }
    return end;
}

bool starts_with(const char* begin, const char* end, const char* prefix) {
    for (size_t i = 0; prefix[i] != '\0'; ++i) {
        if (begin + i >= end || begin[i] != prefix[i]) return false;
    }
    return true;
}

bool printable(char c) {
    return c >= 0x20 && c <= 0x7e;
}

bool parse_request_line(const char* line) {
    const char* begin = line;
    const char* end = line + cstr_len(line);
    const char* method_end = find_char(begin, end, ' ');
    if (method_end == end) return false;

    request.method = Slice{begin, static_cast<size_t>(method_end - begin)};
    if (!slice_eq(request.method, "GET")) return false;

    const char* target = method_end + 1;
    if (!starts_with(target, end, "http://")) return false;

    request.scheme = Slice{target, 4};
    const char* host_begin = target + 7;
    const char* path_begin = find_char(host_begin, end, '/');
    if (path_begin == end || path_begin == host_begin) return false;

    request.host = Slice{host_begin, static_cast<size_t>(path_begin - host_begin)};

    const char* query_begin = find_char(path_begin, end, '?');
    if (query_begin == end) {
        request.path = Slice{path_begin, static_cast<size_t>(end - path_begin)};
        request.query = Slice{end, 0};
    } else {
        request.path = Slice{path_begin, static_cast<size_t>(query_begin - path_begin)};
        request.query = Slice{query_begin + 1, static_cast<size_t>(end - query_begin - 1)};
    }

    return request.path.size != 0;
}

bool read_user_bytes(uint64_t ptr, uint64_t size) {
    return mm::user_range_readable(ptr, size);
}

void reset_response_state() {
    response_available = false;
    response_started = false;
    response_finished = false;
    response_body_started = false;
}

bool enqueue_request_line(const char* line, uint64_t size) {
    request = Request{};
    invocation_accepted = false;
    reset_response_state();

    if (size + 1 > USER_HTTP_REQUEST_PAGE_SIZE) {
        return false;
    }

    if (!request_page_mapped) {
        mm::map_range(USER_HTTP_REQUEST_PAGE, USER_HTTP_REQUEST_PAGE_SIZE, mm::PageFlags::user_data());
        request_page_mapped = true;
    }

    mm::mark_writable(USER_HTTP_REQUEST_PAGE, size + 1);
    auto* user_request_line = reinterpret_cast<char*>(USER_HTTP_REQUEST_PAGE);
    for (uint64_t i = 0; i < size; ++i) {
        user_request_line[i] = line[i];
    }
    user_request_line[size] = '\0';
    mm::mark_readonly(USER_HTTP_REQUEST_PAGE, size + 1);

    request.valid = parse_request_line(user_request_line);
    return request.valid;
}

bool read_http_request_line(char* buffer, size_t capacity, size_t* out_size) {
    size_t size = 0;
    bool discarding = false;

    serial::write("waiting for HTTP request line\n");

    for (;;) {
        const char c = serial::read_char_blocking();

        if (c == '\r' || c == '\n') {
            if (c == '\n' && size == 0 && !discarding) {
                continue;
            }
            serial::write("\n");
            if (discarding) {
                serial::write("request line too long; returning to HTTP accept loop\n");
                discarding = false;
                size = 0;
                serial::write("waiting for HTTP request line\n");
                continue;
            }
            buffer[size] = '\0';
            *out_size = size;
            return true;
        }

        if (c == '\b' || c == 0x7f) {
            if (!discarding && size > 0) {
                --size;
                serial::write("\b \b");
            }
            continue;
        }

        if (!printable(c)) {
            continue;
        }

        if (discarding) {
            continue;
        }

        if (size + 1 >= capacity) {
            serial::write("\nrequest line too long; discarding until newline\n");
            discarding = true;
            size = 0;
            continue;
        }

        buffer[size++] = c;
        serial::write_char(c);
    }
}

void wait_for_queued_request() {
    constexpr size_t LINE_BUFFER_SIZE = 512;
    char line[LINE_BUFFER_SIZE]{};

    while (!request.valid) {
        size_t line_size = 0;
        read_http_request_line(line, sizeof(line), &line_size);

        serial::write("received line: ");
        serial::write(line, line_size);
        serial::write("\n");

        if (!enqueue_request_line(line, line_size)) {
            serial::write("parse failed\n");
            serial::write("HTTP request parse error\n");
            continue;
        }

        serial::write("parse succeeded; queued HTTP invocation\n");
    }
}

moonshot::HttpRequestView request_view() {
    return moonshot::HttpRequestView{
        .method = moonshot::ByteSpan::from(reinterpret_cast<const uint8_t*>(request.method.data), request.method.size),
        .scheme = moonshot::ByteSpan::from(reinterpret_cast<const uint8_t*>(request.scheme.data), request.scheme.size),
        .host = moonshot::ByteSpan::from(reinterpret_cast<const uint8_t*>(request.host.data), request.host.size),
        .path = moonshot::ByteSpan::from(reinterpret_cast<const uint8_t*>(request.path.data), request.path.size),
        .query = moonshot::ByteSpan::from(reinterpret_cast<const uint8_t*>(request.query.data), request.query.size),
    };
}

uint64_t handle_service(uint64_t selector, uint64_t arg0) {
    if (static_cast<moonshot::HttpServiceOp>(selector) != moonshot::HttpServiceOp::Accept) {
        return moonshot::ERR_INVALID;
    }
    wait_for_queued_request();
    if (invocation_accepted) {
        return moonshot::ERR_NO_MORE;
    }
    if (!mm::user_range_writable(arg0, sizeof(moonshot::HttpInvocation))) {
        return moonshot::ERR_INVALID;
    }

    auto* invocation = reinterpret_cast<moonshot::HttpInvocation*>(arg0);
    invocation->abi_version = moonshot::ABI_VERSION;
    invocation->request = request_view();
    invocation->response = moonshot::CAP_HTTP_RESPONSE;

    invocation_accepted = true;
    response_available = true;
    response_started = false;
    response_finished = false;
    response_body_started = false;

    serial::write("HTTP service accepted queued invocation\n");
    return moonshot::OK;
}

void write_status(uint64_t status) {
    serial::write("HTTP/1.1 ");
    if (status == 200) {
        serial::write("200 OK\n");
    } else {
        serial::write_hex(status);
        serial::write(" Unknown\n");
    }
}

bool checked_span_array_size(uint64_t count, uint64_t* size) {
    if (count > UINT64_MAX / sizeof(moonshot::ByteSpan)) {
        return false;
    }
    *size = count * sizeof(moonshot::ByteSpan);
    return true;
}

void start_response_body_if_needed() {
    if (!response_body_started) {
        serial::write("\n");
        response_body_started = true;
    }
}

uint64_t handle_response(uint64_t selector, uint64_t arg0, uint64_t arg1) {
    if (!response_available || response_finished) return moonshot::ERR_INVALID;

    switch (static_cast<moonshot::HttpResponseOp>(selector)) {
    case moonshot::HttpResponseOp::SetStatus:
        if (response_started) return moonshot::ERR_INVALID;
        response_started = true;
        response_body_started = false;
        write_status(arg0);
        return 0;
    case moonshot::HttpResponseOp::AddHeader: {
        if (!response_started) return moonshot::ERR_INVALID;
        if (!read_user_bytes(arg0, sizeof(moonshot::HeaderArgs))) return moonshot::ERR_INVALID;
        auto* args = reinterpret_cast<const moonshot::HeaderArgs*>(arg0);
        if (!read_user_bytes(reinterpret_cast<uint64_t>(args->name.data), args->name.size)) return moonshot::ERR_INVALID;
        if (!read_user_bytes(reinterpret_cast<uint64_t>(args->value.data), args->value.size)) return moonshot::ERR_INVALID;
        serial::write(reinterpret_cast<const char*>(args->name.data), args->name.size);
        serial::write(": ");
        serial::write(reinterpret_cast<const char*>(args->value.data), args->value.size);
        serial::write("\n");
        return 0;
    }
    case moonshot::HttpResponseOp::Write:
        if (!response_started) return moonshot::ERR_INVALID;
        if (!read_user_bytes(arg0, arg1)) return moonshot::ERR_INVALID;
        start_response_body_if_needed();
        serial::write(reinterpret_cast<const char*>(arg0), static_cast<size_t>(arg1));
        return arg1;
    case moonshot::HttpResponseOp::Writev: {
        if (!response_started) return moonshot::ERR_INVALID;

        uint64_t vector_size = 0;
        if (!checked_span_array_size(arg1, &vector_size)) return moonshot::ERR_INVALID;
        if (!read_user_bytes(arg0, vector_size)) return moonshot::ERR_INVALID;

        auto* spans = reinterpret_cast<const moonshot::ByteSpan*>(arg0);
        uint64_t total = 0;
        for (uint64_t i = 0; i < arg1; ++i) {
            const moonshot::ByteSpan span = spans[i];
            const uint64_t data = reinterpret_cast<uint64_t>(span.data);
            if (!read_user_bytes(data, span.size)) return moonshot::ERR_INVALID;
            if (span.size > UINT64_MAX - total) return moonshot::ERR_INVALID;
            total += span.size;
        }

        start_response_body_if_needed();
        for (uint64_t i = 0; i < arg1; ++i) {
            const moonshot::ByteSpan span = spans[i];
            serial::write(reinterpret_cast<const char*>(span.data), span.size);
        }
        return total;
    }
    case moonshot::HttpResponseOp::Finish:
        if (!response_started) return moonshot::ERR_INVALID;
        request = Request{};
        invocation_accepted = false;
        response_finished = true;
        response_available = false;
        return 0;
    }

    return moonshot::ERR_INVALID;
}

} // namespace

namespace http {

bool prepare_request_line(const char* line, uint64_t size) {
    return enqueue_request_line(line, size);
}

void init_synthetic_request() {
    const bool ok = prepare_request_line(REQUEST_LINE, sizeof(REQUEST_LINE) - 1);

    serial::write("synthetic HTTP request: ");
    serial::write(REQUEST_LINE);
    serial::write("\n");
    if (!ok) {
        serial::write("synthetic HTTP request failed to parse\n");
    }
}

uint64_t cap_invoke(
    moonshot::Capability capability,
    uint64_t selector,
    uint64_t arg0,
    uint64_t arg1,
    uint64_t
) {
    if (capability == moonshot::CAP_HTTP_SERVICE) {
        return handle_service(selector, arg0);
    }
    if (capability == moonshot::CAP_HTTP_RESPONSE) {
        return handle_response(selector, arg0, arg1);
    }
    if (capability == moonshot::CAP_LOG) {
        if (selector != 1 || !read_user_bytes(arg0, arg1)) return moonshot::ERR_INVALID;
        serial::write(reinterpret_cast<const char*>(arg0), static_cast<size_t>(arg1));
        return arg1;
    }

    return ERROR;
}

} // namespace http
