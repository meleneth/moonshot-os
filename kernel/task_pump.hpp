#pragma once

#include <stddef.h>
#include <stdint.h>

namespace task_pump {

using TaskId = uint16_t;

constexpr TaskId INVALID_TASK_ID = 0;
constexpr size_t MAX_TASKS = 4;
constexpr size_t MAX_EVENTS = 16;
constexpr size_t EVENT_KIND_COUNT = 5;

enum class TaskState : uint8_t {
    Runnable,
    Waiting,
    Finished,
    Failed,
};

enum class WaitReason : uint8_t {
    None,
    VirtioRx,
    VirtioTxComplete,
    HttpRequest,
    EventPortFinish,
    Timeout,
};

enum class EventKind : uint8_t {
    VirtioRx,
    VirtioTxComplete,
    HttpRequest,
    EventPortFinish,
    Timeout,
};

enum class EventDelivery : uint8_t {
    // State-changing semantic event. If no task is waiting, it must stay queued
    // until a matching task waits or the fixed durable queue is exhausted.
    Durable,
    // Edge notification. It is only useful to a task already waiting on this
    // reason, so no-waiter publication must not consume durable queue capacity.
    DropIfNoWaiter,
    // Future level-ish notification. No-waiter publications may be retained as
    // one latest value per event kind instead of as an unbounded edge backlog.
    CoalesceIfNoWaiter,
};

struct Event {
    EventKind kind;
    uint64_t arg0 = 0;
    uint64_t arg1 = 0;
};

struct TaskSnapshot {
    TaskId id;
    TaskState state;
    WaitReason wait_reason;
    bool has_event;
    Event event;
};

struct EventKindStats {
    uint64_t published_total;
    uint64_t dropped_no_waiter_total;
    uint64_t delivered_total;
};

struct StatsSnapshot {
    EventKindStats kinds[EVENT_KIND_COUNT];
    size_t durable_queue_depth;
    size_t durable_queue_high_water;
};

void reset();
TaskId create_task();
bool wait(TaskId id, WaitReason reason);
bool publish(Event event, EventDelivery delivery);
bool take_event(TaskId id, Event* event);
bool finish(TaskId id);
bool fail(TaskId id);
TaskState state(TaskId id);
WaitReason wait_reason(TaskId id);
bool runnable(TaskId id);
bool snapshot(TaskId id, TaskSnapshot* out);
StatsSnapshot stats();
bool durable_queue_empty();
void log_summary();

const char* task_state_name(TaskState state);
const char* wait_reason_name(WaitReason reason);
const char* event_kind_name(EventKind kind);
const char* event_delivery_name(EventDelivery delivery);

} // namespace task_pump
