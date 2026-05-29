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

void handle_request(
    const moonshot::HttpRequestEvent& http_event
) {
    const moonshot::Capability response = http_event.response;
    const auto& request = http_event.request_view;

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

#ifdef MOONSHOT_HTTP_LIFECYCLE_TEST
void expect_rejected(const char* name, uint64_t result) {
    moonshot::serial_write(name);
    if (result == moonshot::OK) {
        moonshot::serial_write(": FAIL accepted\n");
    } else {
        moonshot::serial_write(": PASS rejected\n");
    }
}

void run_lifecycle_negative_tests(moonshot::Capability event_port) {
    moonshot::serial_write("HTTP lifecycle negative tests begin\n");

    moonshot::EventInvocation event{};
    const uint64_t waited = moonshot::event_wait(event_port, event);
    if (waited != moonshot::OK
        || event.abi_version != moonshot::ABI_VERSION
        || event.kind != moonshot::EventKind::HttpRequest) {
        moonshot::serial_write("HTTP lifecycle negative tests could not wait initial event\n");
        moonshot::exit(2);
    }

    moonshot::EventInvocation second{};
    expect_rejected("wait twice without finishing", moonshot::event_wait(event_port, second));

    moonshot::HttpRequestEvent http{};
    const uint64_t read = moonshot::http_event_read(event.event, http);
    if (read != moonshot::OK || http.abi_version != moonshot::ABI_VERSION) {
        moonshot::serial_write("HTTP lifecycle negative tests could not read HTTP event\n");
        moonshot::exit(3);
    }
    expect_rejected("wait using response capability", moonshot::event_wait(http.response, second));
    expect_rejected("event finish before response finish", moonshot::event_finish(event_port, event.event_id));

    const moonshot::Capability response = http.response;
    if (moonshot::http_response_set_status(response, 200) != moonshot::OK) {
        moonshot::serial_write("HTTP lifecycle negative tests could not set status\n");
        moonshot::exit(4);
    }

    const moonshot::ByteSpan body[] = {
        moonshot::span("body"),
        moonshot::span("\n"),
    };
    if (moonshot::http_response_writev(response, body, sizeof(body) / sizeof(body[0])) != 5) {
        moonshot::serial_write("HTTP lifecycle negative tests could not writev body\n");
        moonshot::exit(5);
    }

    expect_rejected("add header after writev", moonshot::http_response_add_header(response, "x-test", "late"));
    expect_rejected(
        "oversized writev count",
        moonshot::http_response_writev(response, body, moonshot::HTTP_RESPONSE_MAX_WRITEV + 1)
    );

    if (moonshot::http_response_finish(response) != moonshot::OK) {
        moonshot::serial_write("HTTP lifecycle negative tests could not finish response\n");
        moonshot::exit(6);
    }

    if (moonshot::event_finish(event_port, event.event_id) != moonshot::OK) {
        moonshot::serial_write("HTTP lifecycle negative tests could not finish event\n");
        moonshot::exit(7);
    }

    expect_rejected("write after finish", moonshot::http_response_write(response, "late\n"));
    expect_rejected("writev after finish", moonshot::http_response_writev(response, body, sizeof(body) / sizeof(body[0])));
    expect_rejected("double finish", moonshot::http_response_finish(response));
    expect_rejected("double event finish", moonshot::event_finish(event_port, event.event_id));
    expect_rejected("request cap after finish", moonshot::cap_invoke(http.request, 0));

    moonshot::serial_write("HTTP lifecycle negative tests done\n");
    moonshot::exit(0);
}
#endif

} // namespace

extern "C" void _start(moonshot::ServiceStart* start) {
    if (start == nullptr || start->abi_version != moonshot::ABI_VERSION) {
        moonshot::exit(1);
    }

#ifdef MOONSHOT_HTTP_LIFECYCLE_TEST
    run_lifecycle_negative_tests(start->event_port);
#endif

    for (;;) {
        moonshot::EventInvocation event{};
        const uint64_t waited = moonshot::event_wait(start->event_port, event);
        if (waited != moonshot::OK || event.abi_version != moonshot::ABI_VERSION) {
            continue;
        }

        if (event.kind == moonshot::EventKind::HttpRequest) {
            moonshot::HttpRequestEvent http{};
            const uint64_t read = moonshot::http_event_read(event.event, http);
            if (read == moonshot::OK && http.abi_version == moonshot::ABI_VERSION) {
                handle_request(http);
            }
        }

        moonshot::event_finish(start->event_port, event.event_id);
    }
}
