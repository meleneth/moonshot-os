#include "task_pump.hpp"

#ifdef MOONSHOT_KERNEL_ABI
#include "serial.hpp"
#endif

namespace task_pump {
namespace {

#ifdef MOONSHOT_TASK_PUMP_EVENT_TRACE
constexpr bool TRACE_EDGE_EVENTS = true;
#else
constexpr bool TRACE_EDGE_EVENTS = false;
#endif
#ifdef MOONSHOT_TASK_PUMP_TASK_TRACE
constexpr bool TRACE_TASK_TRANSITIONS = true;
#else
constexpr bool TRACE_TASK_TRANSITIONS = false;
#endif

struct Task {
    TaskId id = INVALID_TASK_ID;
    TaskState state = TaskState::Finished;
    WaitReason wait_reason = WaitReason::None;
    bool has_event = false;
    Event event{};
};

Task tasks[MAX_TASKS]{};
Event events[MAX_EVENTS]{};
EventDelivery event_deliveries[MAX_EVENTS]{};
bool event_used[MAX_EVENTS]{};
TaskId next_task_id = 1;
StatsSnapshot pump_stats{};

size_t event_kind_index(EventKind kind) {
    const size_t index = static_cast<size_t>(kind);
    return index < EVENT_KIND_COUNT ? index : EVENT_KIND_COUNT;
}

EventKindStats* mutable_kind_stats(EventKind kind) {
    const size_t index = event_kind_index(kind);
    if (index >= EVENT_KIND_COUNT) {
        return nullptr;
    }
    return &pump_stats.kinds[index];
}

void increment_published(EventKind kind) {
    EventKindStats* kind_stats = mutable_kind_stats(kind);
    if (kind_stats != nullptr) {
        ++kind_stats->published_total;
    }
}

void increment_dropped_no_waiter(EventKind kind) {
    EventKindStats* kind_stats = mutable_kind_stats(kind);
    if (kind_stats != nullptr) {
        ++kind_stats->dropped_no_waiter_total;
    }
}

void increment_delivered(EventKind kind) {
    EventKindStats* kind_stats = mutable_kind_stats(kind);
    if (kind_stats != nullptr) {
        ++kind_stats->delivered_total;
    }
}

void observe_durable_depth() {
    if (pump_stats.durable_queue_depth > pump_stats.durable_queue_high_water) {
        pump_stats.durable_queue_high_water = pump_stats.durable_queue_depth;
    }
}

void log_transition(const char* action, TaskId id, WaitReason reason = WaitReason::None) {
#ifdef MOONSHOT_KERNEL_ABI
    const bool failed = action != nullptr && action[0] == 'f' && action[1] == 'a';
    if (!TRACE_TASK_TRANSITIONS && !failed) {
        return;
    }
    serial::write("task-pump task ");
    serial::write_hex(id);
    serial::write(" ");
    serial::write(action);
    if (reason != WaitReason::None) {
        serial::write(" reason ");
        serial::write(wait_reason_name(reason));
    }
    serial::write("\n");
#else
    (void)action;
    (void)id;
    (void)reason;
#endif
}

void log_event_publish(const Event& event, EventDelivery delivery) {
#ifdef MOONSHOT_KERNEL_ABI
    if (!TRACE_EDGE_EVENTS) {
        return;
    }
    serial::write("task-pump event published ");
    serial::write(event_kind_name(event.kind));
    serial::write(" delivery ");
    serial::write(event_delivery_name(delivery));
    serial::write(" arg0 ");
    serial::write_hex(event.arg0);
    serial::write(" arg1 ");
    serial::write_hex(event.arg1);
    serial::write("\n");
#else
    (void)event;
    (void)delivery;
#endif
}

bool event_matches_wait(const Event& event, WaitReason reason) {
    switch (reason) {
    case WaitReason::VirtioRx:
        return event.kind == EventKind::VirtioRx;
    case WaitReason::VirtioTxComplete:
        return event.kind == EventKind::VirtioTxComplete;
    case WaitReason::HttpRequest:
        return event.kind == EventKind::HttpRequest;
    case WaitReason::EventPortFinish:
        return event.kind == EventKind::EventPortFinish;
    case WaitReason::Timeout:
        return event.kind == EventKind::Timeout;
    case WaitReason::None:
        return false;
    }
    return false;
}

Task* find_task(TaskId id) {
    if (id == INVALID_TASK_ID) {
        return nullptr;
    }
    for (size_t i = 0; i < MAX_TASKS; ++i) {
        if (tasks[i].id == id) {
            return &tasks[i];
        }
    }
    return nullptr;
}

bool task_can_resume(const Task& task) {
    return task.state != TaskState::Finished && task.state != TaskState::Failed;
}

bool resume_task(Task& task, const Event& event) {
    if (!task_can_resume(task) || task.state != TaskState::Waiting ||
        !event_matches_wait(event, task.wait_reason)) {
        return false;
    }
    task.state = TaskState::Runnable;
    task.wait_reason = WaitReason::None;
    task.event = event;
    task.has_event = true;
    increment_delivered(event.kind);
    log_transition("woken", task.id);
    return true;
}

bool consume_queued_event(Task& task) {
    for (size_t i = 0; i < MAX_EVENTS; ++i) {
        if (!event_used[i] || !event_matches_wait(events[i], task.wait_reason)) {
            continue;
        }
        const Event event = events[i];
        const EventDelivery delivery = event_deliveries[i];
        event_used[i] = false;
        if (delivery == EventDelivery::Durable && pump_stats.durable_queue_depth > 0) {
            --pump_stats.durable_queue_depth;
        }
        return resume_task(task, event);
    }
    return false;
}

bool queue_event(const Event& event, EventDelivery delivery) {
    for (size_t i = 0; i < MAX_EVENTS; ++i) {
        if (event_used[i]) {
            continue;
        }
        events[i] = event;
        event_deliveries[i] = delivery;
        event_used[i] = true;
        if (delivery == EventDelivery::Durable) {
            ++pump_stats.durable_queue_depth;
            observe_durable_depth();
        }
        return true;
    }
    return false;
}

bool coalesce_event(const Event& event, EventDelivery delivery) {
    for (size_t i = 0; i < MAX_EVENTS; ++i) {
        if (event_used[i] && events[i].kind == event.kind && event_deliveries[i] == delivery) {
            events[i] = event;
            return true;
        }
    }
    return queue_event(event, delivery);
}

} // namespace

void reset() {
    for (size_t i = 0; i < MAX_TASKS; ++i) {
        tasks[i] = Task{};
    }
    for (size_t i = 0; i < MAX_EVENTS; ++i) {
        events[i] = Event{};
        event_deliveries[i] = EventDelivery::Durable;
        event_used[i] = false;
    }
    next_task_id = 1;
    pump_stats = StatsSnapshot{};
}

TaskId create_task() {
    for (size_t i = 0; i < MAX_TASKS; ++i) {
        if (tasks[i].id != INVALID_TASK_ID && tasks[i].state != TaskState::Finished &&
            tasks[i].state != TaskState::Failed) {
            continue;
        }
        const TaskId id = next_task_id++;
        if (next_task_id == INVALID_TASK_ID) {
            next_task_id = 1;
        }
        tasks[i] = Task{
            .id = id,
            .state = TaskState::Runnable,
            .wait_reason = WaitReason::None,
            .has_event = false,
            .event = {},
        };
        log_transition("created", id);
        return id;
    }
    return INVALID_TASK_ID;
}

bool wait(TaskId id, WaitReason reason) {
    Task* task = find_task(id);
    if (task == nullptr || !task_can_resume(*task) || reason == WaitReason::None) {
        return false;
    }
    task->state = TaskState::Waiting;
    task->wait_reason = reason;
    task->has_event = false;
    task->event = {};
    log_transition("waiting", id, reason);
    consume_queued_event(*task);
    return true;
}

bool publish(Event event, EventDelivery delivery) {
    increment_published(event.kind);
    log_event_publish(event, delivery);
    bool woke_task = false;
    for (size_t i = 0; i < MAX_TASKS; ++i) {
        if (resume_task(tasks[i], event)) {
            woke_task = true;
        }
    }
    if (woke_task) {
        return true;
    }
    if (delivery == EventDelivery::DropIfNoWaiter) {
        increment_dropped_no_waiter(event.kind);
#ifdef MOONSHOT_KERNEL_ABI
        if (TRACE_EDGE_EVENTS) {
            serial::write("task-pump event dropped no-waiter ");
            serial::write(event_kind_name(event.kind));
            serial::write(" delivery ");
            serial::write(event_delivery_name(delivery));
            serial::write("\n");
        }
#endif
        return true;
    }
#ifdef MOONSHOT_KERNEL_ABI
    if (TRACE_EDGE_EVENTS) {
        serial::write("task-pump event queued no-waiter ");
        serial::write(event_kind_name(event.kind));
        serial::write(" delivery ");
        serial::write(event_delivery_name(delivery));
        serial::write("\n");
    }
#endif
    const bool queued = delivery == EventDelivery::CoalesceIfNoWaiter
        ? coalesce_event(event, delivery)
        : queue_event(event, delivery);
#ifdef MOONSHOT_KERNEL_ABI
    if (!queued) {
        serial::write("task-pump event dropped queue-full ");
        serial::write(event_kind_name(event.kind));
        serial::write(" delivery ");
        serial::write(event_delivery_name(delivery));
        serial::write("\n");
    }
#endif
    return queued;
}

bool take_event(TaskId id, Event* event) {
    Task* task = find_task(id);
    if (task == nullptr || event == nullptr || !task->has_event) {
        return false;
    }
    *event = task->event;
    task->event = {};
    task->has_event = false;
    return true;
}

bool finish(TaskId id) {
    Task* task = find_task(id);
    if (task == nullptr || !task_can_resume(*task)) {
        return false;
    }
    task->state = TaskState::Finished;
    task->wait_reason = WaitReason::None;
    task->has_event = false;
    task->event = {};
    log_transition("finished", id);
    return true;
}

bool fail(TaskId id) {
    Task* task = find_task(id);
    if (task == nullptr || !task_can_resume(*task)) {
        return false;
    }
    task->state = TaskState::Failed;
    task->wait_reason = WaitReason::None;
    task->has_event = false;
    task->event = {};
    log_transition("failed", id);
    return true;
}

TaskState state(TaskId id) {
    const Task* task = find_task(id);
    return task == nullptr ? TaskState::Failed : task->state;
}

WaitReason wait_reason(TaskId id) {
    const Task* task = find_task(id);
    return task == nullptr ? WaitReason::None : task->wait_reason;
}

bool runnable(TaskId id) {
    return state(id) == TaskState::Runnable;
}

bool snapshot(TaskId id, TaskSnapshot* out) {
    const Task* task = find_task(id);
    if (task == nullptr || out == nullptr) {
        return false;
    }
    *out = TaskSnapshot{
        .id = task->id,
        .state = task->state,
        .wait_reason = task->wait_reason,
        .has_event = task->has_event,
        .event = task->event,
    };
    return true;
}

StatsSnapshot stats() {
    return pump_stats;
}

bool durable_queue_empty() {
    return pump_stats.durable_queue_depth == 0;
}

void log_summary() {
#ifdef MOONSHOT_KERNEL_ABI
    const StatsSnapshot current = stats();
    serial::write("task-pump summary durable_queue_depth ");
    serial::write_hex(current.durable_queue_depth);
    serial::write(" durable_queue_high_water ");
    serial::write_hex(current.durable_queue_high_water);
    serial::write("\n");
    for (size_t i = 0; i < EVENT_KIND_COUNT; ++i) {
        const auto kind = static_cast<EventKind>(i);
        const EventKindStats& kind_stats = current.kinds[i];
        serial::write("task-pump summary kind ");
        serial::write(event_kind_name(kind));
        serial::write(" published ");
        serial::write_hex(kind_stats.published_total);
        serial::write(" delivered ");
        serial::write_hex(kind_stats.delivered_total);
        serial::write(" dropped_no_waiter ");
        serial::write_hex(kind_stats.dropped_no_waiter_total);
        serial::write("\n");
    }
#endif
}

const char* task_state_name(TaskState state) {
    switch (state) {
    case TaskState::Runnable:
        return "Runnable";
    case TaskState::Waiting:
        return "Waiting";
    case TaskState::Finished:
        return "Finished";
    case TaskState::Failed:
        return "Failed";
    }
    return "Unknown";
}

const char* wait_reason_name(WaitReason reason) {
    switch (reason) {
    case WaitReason::None:
        return "None";
    case WaitReason::VirtioRx:
        return "VirtioRx";
    case WaitReason::VirtioTxComplete:
        return "VirtioTxComplete";
    case WaitReason::HttpRequest:
        return "HttpRequest";
    case WaitReason::EventPortFinish:
        return "EventPortFinish";
    case WaitReason::Timeout:
        return "Timeout";
    }
    return "Unknown";
}

const char* event_kind_name(EventKind kind) {
    switch (kind) {
    case EventKind::VirtioRx:
        return "VirtioRx";
    case EventKind::VirtioTxComplete:
        return "VirtioTxComplete";
    case EventKind::HttpRequest:
        return "HttpRequest";
    case EventKind::EventPortFinish:
        return "EventPortFinish";
    case EventKind::Timeout:
        return "Timeout";
    }
    return "Unknown";
}

const char* event_delivery_name(EventDelivery delivery) {
    switch (delivery) {
    case EventDelivery::Durable:
        return "Durable";
    case EventDelivery::DropIfNoWaiter:
        return "DropIfNoWaiter";
    case EventDelivery::CoalesceIfNoWaiter:
        return "CoalesceIfNoWaiter";
    }
    return "Unknown";
}

} // namespace task_pump
