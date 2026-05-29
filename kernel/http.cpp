#include "http.hpp"

#include "mm/paging.hpp"
#include "serial.hpp"
#include "virtio_net.hpp"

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

struct HttpRequestObject {
    uintptr_t user_mapping_base;
    uintptr_t physical_page;
    uint64_t mapping_size;
    moonshot::HttpRequestView view;
    bool active;
    bool mapped;
};

enum class ResponseState {
    Inactive,
    HeadersOpen,
    BodyOpen,
    Finished,
};

constexpr uint64_t ERROR = UINT64_MAX;

constexpr char REQUEST_LINE[] = "GET http://domain/page.html?foo=bar;baz=bam";
constexpr uint64_t USER_HTTP_REQUEST_PAGE = 0x0000000070001000ULL;
constexpr uint64_t USER_HTTP_REQUEST_PAGE_SIZE = 4096;

Request request{};
HttpRequestObject request_object{
    .user_mapping_base = USER_HTTP_REQUEST_PAGE,
    .physical_page = 0,
    .mapping_size = USER_HTTP_REQUEST_PAGE_SIZE,
    .view = {},
    .active = false,
    .mapped = false,
};
bool invocation_accepted = false;
ResponseState response_state = ResponseState::Inactive;
bool response_status_set = false;
bool line_discarding = false;
bool saw_carriage_return = false;
uint32_t last_reported_input_dropped = 0;
size_t line_size = 0;
constexpr size_t LINE_BUFFER_SIZE = 512;
char line_buffer[LINE_BUFFER_SIZE]{};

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

moonshot::HttpRequestView view_from_request(const Request& parsed) {
    return moonshot::HttpRequestView{
        .method = moonshot::ByteSpan::from(reinterpret_cast<const uint8_t*>(parsed.method.data), parsed.method.size),
        .scheme = moonshot::ByteSpan::from(reinterpret_cast<const uint8_t*>(parsed.scheme.data), parsed.scheme.size),
        .host = moonshot::ByteSpan::from(reinterpret_cast<const uint8_t*>(parsed.host.data), parsed.host.size),
        .path = moonshot::ByteSpan::from(reinterpret_cast<const uint8_t*>(parsed.path.data), parsed.path.size),
        .query = moonshot::ByteSpan::from(reinterpret_cast<const uint8_t*>(parsed.query.data), parsed.query.size),
    };
}

bool span_inside_request_storage(moonshot::ByteSpan span) {
    const uint64_t begin = reinterpret_cast<uint64_t>(span.data);
    const uint64_t base = request_object.user_mapping_base;
    if (span.size == 0) {
        return begin >= base && begin <= base + request_object.mapping_size;
    }
    if (begin < base) {
        return false;
    }
    if (span.size > UINT64_MAX - begin) {
        return false;
    }
    return begin + span.size <= base + request_object.mapping_size;
}

bool request_view_inside_storage(moonshot::HttpRequestView view) {
    return span_inside_request_storage(view.method)
        && span_inside_request_storage(view.scheme)
        && span_inside_request_storage(view.host)
        && span_inside_request_storage(view.path)
        && span_inside_request_storage(view.query);
}

void clear_request_object() {
    request = Request{};
    request_object.view = {};
    request_object.active = false;
}

bool ensure_request_mapping() {
    if (request_object.mapped) {
        return true;
    }

    request_object.physical_page = mm::alloc_page();
    mm::zero_page(request_object.physical_page);
    mm::map_page(
        request_object.user_mapping_base,
        request_object.physical_page,
        mm::PageFlags::user_data()
    );
    mm::mark_readonly(request_object.user_mapping_base, request_object.mapping_size);
    request_object.mapped = true;
    return true;
}

bool read_user_bytes(uint64_t ptr, uint64_t size) {
    return mm::user_range_readable(ptr, size);
}

void reset_response_state() {
    response_state = ResponseState::Inactive;
    response_status_set = false;
}

bool response_cap_valid() {
    return response_state == ResponseState::HeadersOpen || response_state == ResponseState::BodyOpen;
}

void log_lifecycle_violation(const char* message) {
    serial::write("HTTP lifecycle violation: ");
    serial::write(message);
    serial::write("\n");
}

void log_selector_violation(const char* capability, uint64_t selector) {
    serial::write("HTTP lifecycle violation: invalid ");
    serial::write(capability);
    serial::write(" selector ");
    serial::write_hex(selector);
    serial::write("\n");
}

bool enqueue_request_line(const char* line, uint64_t size) {
    if (request.valid) {
        serial::write("HTTP request queue full; dropping request line\n");
        return false;
    }

    clear_request_object();
    invocation_accepted = false;
    reset_response_state();

    if (size + 1 > request_object.mapping_size) {
        serial::write("HTTP request view storage overflow\n");
        return false;
    }

    if (!ensure_request_mapping()) {
        serial::write("HTTP request mapping setup failure\n");
        return false;
    }

    mm::mark_writable(request_object.user_mapping_base, request_object.mapping_size);
    auto* user_request_line = reinterpret_cast<char*>(request_object.user_mapping_base);
    for (uint64_t i = 0; i < size; ++i) {
        user_request_line[i] = line[i];
    }
    user_request_line[size] = '\0';
    mm::mark_readonly(request_object.user_mapping_base, request_object.mapping_size);

    request.valid = parse_request_line(user_request_line);
    if (!request.valid) {
        request_object.view = {};
        return false;
    }

    request_object.view = view_from_request(request);
    if (!request_view_inside_storage(request_object.view)) {
        serial::write("HTTP request object contains out-of-storage view\n");
        clear_request_object();
        return false;
    }
    request_object.active = true;
    return request.valid;
}

void report_serial_overflow_if_needed() {
    const uint32_t dropped = serial::dropped_input_bytes();
    if (dropped == last_reported_input_dropped) {
        return;
    }

    serial::write("serial input overflow; dropped bytes total ");
    serial::write_hex(dropped);
    serial::write("\n");
    last_reported_input_dropped = dropped;
}

void complete_line() {
    if (line_discarding) {
        serial::write("request line too long; discarded\n");
        line_discarding = false;
        line_size = 0;
        return;
    }
    if (line_size == 0) {
        return;
    }

    line_buffer[line_size] = '\0';
    serial::write("received HTTP request line: ");
    serial::write(line_buffer, line_size);
    serial::write("\n");

    if (!enqueue_request_line(line_buffer, line_size)) {
        serial::write("parse failed\n");
        serial::write("HTTP request parse error\n");
        line_size = 0;
        return;
    }

    serial::write("parse succeeded; queued HTTP invocation\n");
    line_size = 0;
}

void process_serial_byte(char c) {
    if (saw_carriage_return) {
        saw_carriage_return = false;
        if (c == '\n') {
            return;
        }
    }

    if (c == '\r' || c == '\n') {
        saw_carriage_return = c == '\r';
        complete_line();
        return;
    }

    if (c == '\b' || c == 0x7f) {
        if (!line_discarding && line_size > 0) {
            --line_size;
        }
        return;
    }

    if (!printable(c)) {
        return;
    }

    if (line_discarding) {
        return;
    }

    if (line_size + 1 >= LINE_BUFFER_SIZE) {
        serial::write("request line too long; discarding until newline\n");
        line_discarding = true;
        line_size = 0;
        return;
    }

    line_buffer[line_size++] = c;
}

void pump_serial_ingress() {
    report_serial_overflow_if_needed();

    char c = 0;
    while (!request.valid && serial::read_received_char(&c)) {
        process_serial_byte(c);
    }
}

void wait_for_queued_request() {
    serial::write("waiting for HTTP invocation\n");
    while (!request.valid) {
        virtio_net::poll_rx();
        pump_serial_ingress();
        if (!request.valid) {
            asm volatile("sti; pause" ::: "memory");
        }
    }
}

uint64_t handle_service(uint64_t selector, uint64_t arg0) {
    if (static_cast<moonshot::HttpServiceOp>(selector) != moonshot::HttpServiceOp::Accept) {
        log_selector_violation("service", selector);
        return moonshot::ERR_INVALID;
    }

    if (invocation_accepted) {
        log_lifecycle_violation("accept while previous invocation is active");
        return moonshot::ERR_NO_MORE;
    }

    wait_for_queued_request();

    if (!mm::user_range_writable(arg0, sizeof(moonshot::HttpInvocation))) {
        log_lifecycle_violation("accept with unwritable invocation pointer");
        return moonshot::ERR_INVALID;
    }

    auto* invocation = reinterpret_cast<moonshot::HttpInvocation*>(arg0);
    invocation->abi_version = moonshot::ABI_VERSION;
    if (!request_object.active) {
        log_lifecycle_violation("request object missing or inactive at accept");
        return moonshot::ERR_INVALID;
    }
    invocation->request = moonshot::CAP_HTTP_REQUEST;
    invocation->request_view = request_object.view;
    invocation->response = moonshot::CAP_HTTP_RESPONSE;

    invocation_accepted = true;
    response_state = ResponseState::HeadersOpen;
    response_status_set = false;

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
    if (response_state == ResponseState::HeadersOpen) {
        serial::write("\n");
        response_state = ResponseState::BodyOpen;
    }
}

uint64_t handle_response(uint64_t selector, uint64_t arg0, uint64_t arg1) {
    if (!response_cap_valid()) {
        if (response_state == ResponseState::Finished) {
            log_lifecycle_violation("response operation after finish");
        } else {
            log_lifecycle_violation("response operation without active invocation");
        }
        return moonshot::ERR_INVALID;
    }

    switch (static_cast<moonshot::HttpResponseOp>(selector)) {
    case moonshot::HttpResponseOp::SetStatus:
        if (response_state != ResponseState::HeadersOpen) {
            log_lifecycle_violation("set status after body write");
            return moonshot::ERR_INVALID;
        }
        if (response_status_set) {
            log_lifecycle_violation("set status more than once");
            return moonshot::ERR_INVALID;
        }
        response_status_set = true;
        write_status(arg0);
        return moonshot::OK;
    case moonshot::HttpResponseOp::AddHeader: {
        if (response_state != ResponseState::HeadersOpen) {
            log_lifecycle_violation("add header after body write");
            return moonshot::ERR_INVALID;
        }
        if (!response_status_set) {
            log_lifecycle_violation("add header before status");
            return moonshot::ERR_INVALID;
        }
        if (!read_user_bytes(arg0, sizeof(moonshot::HeaderArgs))) {
            log_lifecycle_violation("add header with unreadable header args");
            return moonshot::ERR_INVALID;
        }
        auto* args = reinterpret_cast<const moonshot::HeaderArgs*>(arg0);
        if (!read_user_bytes(reinterpret_cast<uint64_t>(args->name.data), args->name.size)) {
            log_lifecycle_violation("add header with unreadable name");
            return moonshot::ERR_INVALID;
        }
        if (!read_user_bytes(reinterpret_cast<uint64_t>(args->value.data), args->value.size)) {
            log_lifecycle_violation("add header with unreadable value");
            return moonshot::ERR_INVALID;
        }
        serial::write(reinterpret_cast<const char*>(args->name.data), args->name.size);
        serial::write(": ");
        serial::write(reinterpret_cast<const char*>(args->value.data), args->value.size);
        serial::write("\n");
        return moonshot::OK;
    }
    case moonshot::HttpResponseOp::Write:
        if (!response_status_set) {
            log_lifecycle_violation("write before status");
            return moonshot::ERR_INVALID;
        }
        if (!read_user_bytes(arg0, arg1)) {
            log_lifecycle_violation("write with unreadable body bytes");
            return moonshot::ERR_INVALID;
        }
        start_response_body_if_needed();
        serial::write(reinterpret_cast<const char*>(arg0), static_cast<size_t>(arg1));
        return arg1;
    case moonshot::HttpResponseOp::Writev: {
        if (!response_status_set) {
            log_lifecycle_violation("writev before status");
            return moonshot::ERR_INVALID;
        }

        if (arg1 == 0) {
            return moonshot::OK;
        }
        if (arg1 > moonshot::HTTP_RESPONSE_MAX_WRITEV) {
            log_lifecycle_violation("writev span count too large");
            return moonshot::ERR_INVALID;
        }

        uint64_t vector_size = 0;
        if (!checked_span_array_size(arg1, &vector_size)) {
            log_lifecycle_violation("writev span array size overflow");
            return moonshot::ERR_INVALID;
        }
        if (!read_user_bytes(arg0, vector_size)) {
            log_lifecycle_violation("writev with unreadable span array");
            return moonshot::ERR_INVALID;
        }

        auto* user_spans = reinterpret_cast<const moonshot::ByteSpan*>(arg0);
        moonshot::ByteSpan spans[moonshot::HTTP_RESPONSE_MAX_WRITEV]{};
        for (uint64_t i = 0; i < arg1; ++i) {
            spans[i] = user_spans[i];
        }

        uint64_t total = 0;
        for (uint64_t i = 0; i < arg1; ++i) {
            const moonshot::ByteSpan span = spans[i];
            const uint64_t data = reinterpret_cast<uint64_t>(span.data);
            if (!read_user_bytes(data, span.size)) {
                log_lifecycle_violation("writev with unreadable span bytes");
                return moonshot::ERR_INVALID;
            }
            if (span.size > UINT64_MAX - total) {
                log_lifecycle_violation("writev byte count overflow");
                return moonshot::ERR_INVALID;
            }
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
        if (!response_status_set) {
            log_lifecycle_violation("finish before status");
            return moonshot::ERR_INVALID;
        }
        clear_request_object();
        invocation_accepted = false;
        response_state = ResponseState::Finished;
        response_status_set = false;
        serial::write("HTTP response finished; returning to accept loop\n");
        return moonshot::OK;
    }

    log_selector_violation("response", selector);
    return moonshot::ERR_INVALID;
}

uint64_t handle_request(uint64_t selector) {
    if (!request_object.active || !invocation_accepted) {
        log_lifecycle_violation("stale or inactive request capability used");
        return moonshot::ERR_INVALID;
    }

    log_selector_violation("request", selector);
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
    if (capability == moonshot::CAP_HTTP_REQUEST) {
        return handle_request(selector);
    }
    if (capability == moonshot::CAP_LOG) {
        if (selector != 1 || !read_user_bytes(arg0, arg1)) return moonshot::ERR_INVALID;
        serial::write(reinterpret_cast<const char*>(arg0), static_cast<size_t>(arg1));
        return arg1;
    }

    serial::write("HTTP lifecycle violation: unknown capability ");
    serial::write_hex(capability);
    serial::write("\n");
    return ERROR;
}

} // namespace http
