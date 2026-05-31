#pragma once

#include <stddef.h>
#include <stdint.h>

namespace metrics {

constexpr uint32_t MAGIC = 0x544d534d; // "MSMT", little-endian on the wire.
constexpr uint16_t VERSION = 1;
constexpr uint16_t MAX_ENTRIES = 24;

enum class Counter : uint16_t {
    VirtioRxFramesTotal = 1,
    VirtioTxFramesTotal = 2,
    CustomEthertypeFramesTotal = 3,
    HttpIngressAcceptedTotal = 4,
    HttpParseFailedTotal = 5,
    InvocationsAcceptedTotal = 6,
    ResponsesFinishedTotal = 7,
    LifecycleRejectsTotal = 8,
    WritevCallsTotal = 9,
    RequestStorageRejectsTotal = 10,
    InvocationsSuspendedTotal = 11,
    InvocationsResumedTotal = 12,
    DelayRequestsTotal = 13,
    EventWaitTotal = 14,
    EventsDeliveredTotal = 15,
    HttpEventsDeliveredTotal = 16,
    EventLifecycleRejectsTotal = 17,
    TcpLifecycleTransitionTotal = 18,
    TcpLifecycleInvalidTransitionTotal = 19,
    TcpReleaseTotal = 20,
    TcpTxLifecycleTransitionTotal = 21,
    TcpTxLifecycleInvalidTransitionTotal = 22,
    TcpTxFailureTotal = 23,
    TcpTimeoutReleaseTotal = 24,
};

struct Entry {
    Counter counter;
    uint64_t value;
};

void increment(Counter counter);
uint64_t value(Counter counter);
uint16_t snapshot(Entry* entries, uint16_t capacity);

// Writes MoonshotMetricsFrame payload bytes:
// uint32 magic, uint16 version, uint16 count, then count entries of
// uint16 id, uint16 reserved, uint64 value. All multi-byte fields are little-endian.
size_t write_frame_payload(uint8_t* dest, size_t capacity);

} // namespace metrics
