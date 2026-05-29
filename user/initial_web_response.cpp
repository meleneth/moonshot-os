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

void respond_text(moonshot::Capability response, const char* body) {
    moonshot::http_response_set_status(response, 200);
    moonshot::http_response_add_header(response, "content-type", "text/plain");
    moonshot::http_response_write(response, body);
    moonshot::http_response_finish(response);
}

void handle_request(
    const moonshot::HttpInvocation& invocation,
    moonshot::Capability delay_service,
    moonshot::Capability event_port
) {
    const moonshot::Capability response = invocation.response;
    const auto& request = invocation.request_view;

    if (byte_span_equals(request.path, "/sleep")) {
        const uint64_t token = moonshot::delay_after(delay_service, 1000);
        if (token == moonshot::ERR_INVALID || token == moonshot::ERR_NO_MORE) {
            respond_text(response, "delay error\n");
            return;
        }

        moonshot::Event event{};
        const uint64_t waited = moonshot::wait_event(event_port, event);
        if (waited != moonshot::OK
            || event.kind != moonshot::EventKind::DelayComplete
            || event.token != token) {
            respond_text(response, "delay completion error\n");
            return;
        }

        respond_text(response, "slept\n");
        return;
    }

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

void run_lifecycle_negative_tests(moonshot::Capability service) {
    moonshot::serial_write("HTTP lifecycle negative tests begin\n");

    moonshot::HttpInvocation invocation{};
    const uint64_t accepted = moonshot::http_accept(service, invocation);
    if (accepted != moonshot::OK || invocation.abi_version != moonshot::ABI_VERSION) {
        moonshot::serial_write("HTTP lifecycle negative tests could not accept initial invocation\n");
        moonshot::exit(2);
    }

    moonshot::HttpInvocation second{};
    expect_rejected("accept twice without finishing", moonshot::http_accept(service, second));
    expect_rejected("accept using response capability", moonshot::http_accept(invocation.response, second));

    const moonshot::Capability response = invocation.response;
    if (moonshot::http_response_set_status(response, 200) != moonshot::OK) {
        moonshot::serial_write("HTTP lifecycle negative tests could not set status\n");
        moonshot::exit(3);
    }

    const moonshot::ByteSpan body[] = {
        moonshot::span("body"),
        moonshot::span("\n"),
    };
    if (moonshot::http_response_writev(response, body, sizeof(body) / sizeof(body[0])) != 5) {
        moonshot::serial_write("HTTP lifecycle negative tests could not writev body\n");
        moonshot::exit(4);
    }

    expect_rejected("add header after writev", moonshot::http_response_add_header(response, "x-test", "late"));
    expect_rejected(
        "oversized writev count",
        moonshot::http_response_writev(response, body, moonshot::HTTP_RESPONSE_MAX_WRITEV + 1)
    );

    if (moonshot::http_response_finish(response) != moonshot::OK) {
        moonshot::serial_write("HTTP lifecycle negative tests could not finish response\n");
        moonshot::exit(5);
    }

    expect_rejected("write after finish", moonshot::http_response_write(response, "late\n"));
    expect_rejected("writev after finish", moonshot::http_response_writev(response, body, sizeof(body) / sizeof(body[0])));
    expect_rejected("double finish", moonshot::http_response_finish(response));
    expect_rejected("request cap after finish", moonshot::cap_invoke(invocation.request, 0));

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
    run_lifecycle_negative_tests(start->http_service);
#endif

    for (;;) {
        moonshot::HttpInvocation invocation{};
        const uint64_t accepted = moonshot::http_accept(start->http_service, invocation);
        if (accepted != moonshot::OK || invocation.abi_version != moonshot::ABI_VERSION) {
            continue;
        }

        handle_request(invocation, start->delay_service, start->event_port);
    }
}
