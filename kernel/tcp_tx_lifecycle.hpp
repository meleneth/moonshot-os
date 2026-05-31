#pragma once

#include <stdint.h>

namespace tcp_tx_lifecycle {

enum class State {
    Idle,
    Queued,
    Submitted,
    Deferred,
    Completed,
    Failed,
};

enum class Event {
    QueueFrame,
    SubmitAttempted,
    SubmitSucceeded,
    SubmitDeferred,
    SubmitFailed,
    TxCompleted,
    TxFailed,
    ReplayDeferred,
    Clear,
};

struct Lifecycle {
    State state = State::Idle;
    uint64_t transition_count = 0;
    uint64_t invalid_transition_count = 0;
};

struct Transition {
    bool valid;
    State from;
    State to;
    Event event;
};

Transition process(Lifecycle& lifecycle, Event event);
const char* state_name(State state);
const char* event_name(Event event);

} // namespace tcp_tx_lifecycle
