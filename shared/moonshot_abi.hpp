#pragma once

#include <stddef.h>
#include <stdint.h>

namespace moonshot {

constexpr uint64_t ABI_SERIAL_WRITE = 1;
constexpr uint64_t ABI_EXIT = 2;
constexpr uint64_t ABI_CAP_INVOKE = 3;

using Capability = uint64_t;

constexpr uint64_t ABI_VERSION = 1;
constexpr uint64_t OK = 0;
constexpr uint64_t SUSPENDED = UINT64_MAX - 4;
constexpr uint64_t ERR_INVALID = UINT64_MAX - 1;
constexpr uint64_t ERR_NO_MORE = UINT64_MAX - 2;

constexpr Capability CAP_HTTP_SERVICE = 1;
constexpr Capability CAP_HTTP_RESPONSE = 2;
constexpr Capability CAP_LOG = 3;
constexpr Capability CAP_HTTP_REQUEST = 4;
constexpr Capability CAP_DELAY_SERVICE = 5;
constexpr Capability CAP_EVENT_PORT = 6;

constexpr uint64_t HTTP_RESPONSE_MAX_WRITEV = 64;

enum class HttpServiceOp : uint64_t {
    Accept = 1,
};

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
};

enum class EventKind : uint64_t {
    None = 0,
    DelayComplete = 1,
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
    Capability http_service;
    Capability log;
    Capability delay_service;
    Capability event_port;
};

struct HttpInvocation {
    uint64_t abi_version;
    Capability request;
    HttpRequestView request_view;
    Capability response;
};

struct HeaderArgs {
    ByteSpan name;
    ByteSpan value;
};

struct Event {
    EventKind kind;
    uint64_t token;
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
// HTTP service Accept uses rdx=pointer to HttpInvocation.
// HTTP invocation request data is immutable memory backed by the request capability object.
// HTTP response SetStatus uses rdx=status.
// AddHeader uses rdx=pointer to HeaderArgs.
// Write uses rdx=bytes, rcx=byte count.
// Writev uses rdx=pointer to ByteSpan array, rcx=span count.
// Writev accepts at most HTTP_RESPONSE_MAX_WRITEV spans.
// Finish takes no extra arguments.
// DelayService After uses rdx=milliseconds and returns a DelayToken.
// EventPort Wait uses rdx=pointer to Event.

} // namespace moonshot
