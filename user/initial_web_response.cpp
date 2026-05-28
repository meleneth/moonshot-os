#include "moonshot_abi.hpp"
#include "moonshot_runtime.hpp"

namespace {

bool byte_span_equals(moonshot::ByteSpan bytes, const char* text) {
    const uint64_t text_size = moonshot::cstr_len(text);
    if (bytes.size != text_size) return false;
    for (uint64_t i = 0; i < text_size; ++i) {
        if (bytes.data[i] != static_cast<uint8_t>(text[i])) return false;
    }
    return true;
}

moonshot::ByteSpan query_param(moonshot::ByteSpan query, const char* name) {
    uint64_t p = 0;

    while (p < query.size) {
        uint64_t part_end = p;
        while (part_end < query.size && query.data[part_end] != '&' && query.data[part_end] != ';') {
            ++part_end;
        }

        uint64_t equals = p;
        while (equals < part_end && query.data[equals] != '=') {
            ++equals;
        }

        if (equals != p && equals < part_end) {
            moonshot::ByteSpan candidate{
                .data = query.data + p,
                .size = equals - p,
            };
            if (byte_span_equals(candidate, name)) {
                return moonshot::ByteSpan{
                    .data = query.data + equals + 1,
                    .size = part_end - equals - 1,
                };
            }
        }

        p = part_end;
        if (p < query.size) ++p;
    }

    return moonshot::ByteSpan{.data = query.data + query.size, .size = 0};
}

void handle_request(const moonshot::HttpInvocation& invocation) {
    const moonshot::Capability response = invocation.response;
    const moonshot::HttpRequestView request = invocation.request;

    const moonshot::ByteSpan foo = query_param(request.query, "foo");
    const moonshot::ByteSpan baz = query_param(request.query, "baz");

    moonshot::http_response_set_status(response, 200);
    moonshot::http_response_add_header(response, "content-type", "text/plain");

    const moonshot::ByteSpan body[] = {
        moonshot::span("method="), request.method, moonshot::span("\n"),
        moonshot::span("scheme="), request.scheme, moonshot::span("\n"),
        moonshot::span("host="), request.host, moonshot::span("\n"),
        moonshot::span("path="), request.path, moonshot::span("\n"),
        moonshot::span("query="), request.query, moonshot::span("\n"),
        moonshot::span("foo="), foo, moonshot::span("\n"),
        moonshot::span("baz="), baz, moonshot::span("\n"),
    };
    moonshot::http_response_writev(response, body, sizeof(body) / sizeof(body[0]));

    moonshot::http_response_finish(response);
}

} // namespace

extern "C" void _start(moonshot::ServiceStart* start) {
    if (start == nullptr || start->abi_version != moonshot::ABI_VERSION) {
        moonshot::exit(1);
    }

    for (;;) {
        moonshot::HttpInvocation invocation{};
        const uint64_t accepted = moonshot::http_accept(start->http_service, invocation);
        if (accepted != moonshot::OK || invocation.abi_version != moonshot::ABI_VERSION) {
            continue;
        }

        handle_request(invocation);
    }
}
