#pragma once

#include "moonshot_abi.hpp"

namespace moonshot {

inline uint64_t abi_call(
    uint64_t number,
    uint64_t arg0 = 0,
    uint64_t arg1 = 0,
    uint64_t arg2 = 0,
    uint64_t arg3 = 0,
    uint64_t arg4 = 0
) {
    uint64_t result;
    register uint64_t r8 asm("r8") = arg4;
    asm volatile(
        "int $0x80"
        : "=a"(result)
        : "a"(number),
          "D"(arg0),
          "S"(arg1),
          "d"(arg2),
          "c"(arg3),
          "r"(r8)
        : "memory"
    );
    return result;
}

inline uint64_t cap_invoke(
    Capability capability,
    uint64_t selector,
    uint64_t arg0 = 0,
    uint64_t arg1 = 0,
    uint64_t arg2 = 0
) {
    return abi_call(ABI_CAP_INVOKE, capability, selector, arg0, arg1, arg2);
}

[[noreturn]] inline void exit(uint64_t code) {
    abi_call(ABI_EXIT, code);
    for (;;) {
        asm volatile("hlt");
    }
}

inline uint64_t cstr_len(const char* s) {
    uint64_t n = 0;
    while (s[n] != '\0') ++n;
    return n;
}

inline ByteSpan span(const char* s) {
    return ByteSpan::from(s, cstr_len(s));
}

inline void serial_write(ByteSpan bytes) {
    abi_call(
        ABI_SERIAL_WRITE,
        reinterpret_cast<uint64_t>(bytes.data),
        bytes.size
    );
}

inline void serial_write(const char* s) {
    serial_write(span(s));
}

inline uint64_t event_wait(Capability event_port, EventInvocation* invocation) {
    return cap_invoke(
        event_port,
        static_cast<uint64_t>(EventPortOp::Wait),
        reinterpret_cast<uint64_t>(invocation)
    );
}

inline uint64_t event_wait(Capability event_port, EventInvocation& invocation) {
    return event_wait(event_port, &invocation);
}

inline uint64_t event_finish(Capability event_port, EventId event_id) {
    return cap_invoke(
        event_port,
        static_cast<uint64_t>(EventPortOp::Finish),
        event_id
    );
}

inline uint64_t http_event_read(Capability event, HttpRequestEvent* request_event) {
    return cap_invoke(
        event,
        static_cast<uint64_t>(HttpEventOp::Read),
        reinterpret_cast<uint64_t>(request_event)
    );
}

inline uint64_t http_event_read(Capability event, HttpRequestEvent& request_event) {
    return http_event_read(event, &request_event);
}

inline uint64_t http_response_set_status(Capability response, uint64_t status) {
    return cap_invoke(
        response,
        static_cast<uint64_t>(HttpResponseOp::SetStatus),
        status
    );
}

inline uint64_t http_response_add_header(Capability response, const char* name, const char* value) {
    HeaderArgs args{
        .name = span(name),
        .value = span(value),
    };
    return cap_invoke(
        response,
        static_cast<uint64_t>(HttpResponseOp::AddHeader),
        reinterpret_cast<uint64_t>(&args)
    );
}

inline uint64_t http_response_write(Capability response, ByteSpan data) {
    return cap_invoke(
        response,
        static_cast<uint64_t>(HttpResponseOp::Write),
        reinterpret_cast<uint64_t>(data.data),
        data.size
    );
}

inline uint64_t http_response_write(Capability response, const char* data) {
    return http_response_write(response, span(data));
}

inline uint64_t http_response_writev(Capability response, const ByteSpan* spans, uint64_t count) {
    return cap_invoke(
        response,
        static_cast<uint64_t>(HttpResponseOp::Writev),
        reinterpret_cast<uint64_t>(spans),
        count
    );
}

inline uint64_t http_response_finish(Capability response) {
    return cap_invoke(response, static_cast<uint64_t>(HttpResponseOp::Finish));
}

inline uint64_t delay_after(Capability delay_service, uint64_t milliseconds) {
    return cap_invoke(
        delay_service,
        static_cast<uint64_t>(DelayServiceOp::After),
        milliseconds
    );
}

} // namespace moonshot
