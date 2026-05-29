#pragma once

#include <stddef.h>
#include <stdint.h>

namespace moonshot {

constexpr uint64_t ABI_SERIAL_WRITE = 1;
constexpr uint64_t ABI_EXIT = 2;
constexpr uint64_t ABI_CAP_INVOKE = 3;

using Capability = uint64_t;
using EventId = uint64_t;

constexpr uint64_t ABI_VERSION = 1;
constexpr uint64_t OK = 0;
constexpr uint64_t SUSPENDED = UINT64_MAX - 4;
constexpr uint64_t ERR_INVALID = UINT64_MAX - 1;
constexpr uint64_t ERR_NO_MORE = UINT64_MAX - 2;

constexpr Capability CAP_HTTP_EVENT = 1;
constexpr Capability CAP_HTTP_RESPONSE = 2;
constexpr Capability CAP_LOG = 3;
constexpr Capability CAP_HTTP_REQUEST = 4;
constexpr Capability CAP_DELAY_SERVICE = 5;
constexpr Capability CAP_EVENT_PORT = 6;

constexpr uint64_t HTTP_RESPONSE_MAX_WRITEV = 64;

enum class HttpResponseOp : uint64_t {
    SetStatus = 0x100,
    AddHeader = 0x101,
    Write = 0x102,
    Finish = 0x103,
    Writev = 0x104,
};

enum class DelayServiceOp : uint64_t {
    After = 1,
};

enum class EventPortOp : uint64_t {
    Wait = 1,
    Finish = 2,
};

enum class HttpEventOp : uint64_t {
    Read = 1,
};

enum class EventKind : uint64_t {
    None = 0,
    HttpRequest = 1,
};

struct ByteSpan {
    const uint8_t* data;
    size_t size;

    static ByteSpan from(const char* data, size_t size) {
        return {reinterpret_cast<const uint8_t*>(data), size};
    }

    static constexpr ByteSpan from(const uint8_t* data, size_t size) {
        return {data, size};
    }
};

struct HttpRequestView {
    ByteSpan method;
    ByteSpan scheme;
    ByteSpan host;
    ByteSpan path;
    ByteSpan query;
};

struct ServiceStart {
    uint64_t abi_version;
    Capability event_port;
    Capability log;
};

struct EventInvocation {
    uint64_t abi_version;
    EventId event_id;
    EventKind kind;
    Capability event;
};

struct HttpRequestEvent {
    uint64_t abi_version;
    Capability request;
    HttpRequestView request_view;
    Capability response;
};

struct HeaderArgs {
    ByteSpan name;
    ByteSpan value;
};

// int $0x80 ABI register convention:
// rax: ABI number
// rdi: capability handle for ABI_CAP_INVOKE, or arg0 for legacy calls
// rsi: selector/op for ABI_CAP_INVOKE, or arg1 for legacy calls
// rdx: arg0
// rcx: arg1
// r8:  arg2
// rax: return value
//
// EventPort Wait uses rdx=pointer to EventInvocation.
// EventPort Finish uses rdx=EventId and succeeds only after the event's
// effectful lifecycle has completed. For HTTP request events, response Finish
// ends the response capability and EventPort Finish clears event bookkeeping.
// HTTP event Read uses rdx=pointer to HttpRequestEvent.
// HTTP invocation request data is immutable memory backed by the request capability object.
// HTTP response SetStatus uses rdx=status.
// AddHeader uses rdx=pointer to HeaderArgs.
// Write uses rdx=bytes, rcx=byte count.
// Writev uses rdx=pointer to ByteSpan array, rcx=span count.
// Writev accepts at most HTTP_RESPONSE_MAX_WRITEV spans.
// Finish takes no extra arguments.
// DelayService After uses rdx=milliseconds and returns a DelayToken.

} // namespace moonshot
