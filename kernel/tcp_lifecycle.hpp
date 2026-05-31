#pragma once

#include "tcp_fsm.hpp"

#include <stddef.h>
#include <stdint.h>

namespace tcp_lifecycle {

enum class SlotState {
    Free,
    SynReceived,
    Established,
    CloseWait,
    LastAck,
    TimeWait,
    Releasing,
};

enum class SlotEvent {
    AcceptSyn,
    HandshakeComplete,
    HttpRequestDelivered,
    PeerFinReceived,
    PeerRstReceived,
    FinalTxQueued,
    FinalTxCompleted,
    FinalTxFailed,
    TimeoutExpired,
    ReleaseRequested,
    ReleaseCompleted,
};

enum class ReleaseReason {
    FinalTxComplete,
    ResetReceived,
    TxAbort,
    SynReceivedTimeout,
    ClosedInvariant,
};

struct Transition {
    bool valid;
    SlotState from;
    SlotState to;
    SlotEvent event;
    ReleaseReason release_reason;
};

struct SlotLifecycle {
    SlotState state = SlotState::Free;
    ReleaseReason release_reason = ReleaseReason::FinalTxComplete;
    uint64_t transition_count = 0;
    uint64_t invalid_transition_count = 0;
};

Transition process(
    SlotLifecycle& lifecycle,
    SlotEvent event,
    ReleaseReason release_reason = ReleaseReason::FinalTxComplete
);

tcp_fsm::TcpConnectionState tcp_state_for(SlotState state);
const char* slot_state_name(SlotState state);
const char* slot_event_name(SlotEvent event);
const char* release_reason_name(ReleaseReason reason);

} // namespace tcp_lifecycle
