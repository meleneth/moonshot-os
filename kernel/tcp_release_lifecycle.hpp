#pragma once

#include <stdint.h>

namespace tcp_release_lifecycle {

// Ownership boundary:
// - TCP protocol state (Established, CloseWait, LastAck, TimeWait) lives in tcp_lifecycle/tcp_fsm.
// - Device TX occupancy and deferred frame replay live in virtio_net/tcp_tx_lifecycle.
// - This lifecycle owns only release sequencing: which semantic close events have happened,
//   what close event is still blocking slot release, and whether release is now allowed.
enum class State {
    Open,
    AwaitingFinalTx,
    FinalTxPending,
    FinalTxPendingAfterPeerFin,
    FinalTxPendingAfterCloseFin,
    FinalTxPendingAfterCloseAckQueued,
    FinalTxPendingPeerFinalAcked,
    AwaitingPeerFin,
    AwaitingPeerFinalAck,
    AwaitingCloseAckTx,
    CloseAckTxPending,
    Releasable,
    Failed,
};

enum class Event {
    FinalTxQueued,
    FinalTxCompleted,
    PeerFinReceived,
    PeerFinalAckReceived,
    CloseAckQueued,
    CloseAckCompleted,
    ReleaseRequested,
    ResetOrFailure,
    TimeoutExpired,
};

enum class BlockingReason {
    None,
    FinalTxQueued,
    FinalTxCompleted,
    PeerFinReceived,
    PeerFinalAckReceived,
    CloseAckCompleted,
    Failed,
};

struct Transition {
    bool valid;
    State from;
    State to;
    Event event;
    bool can_release;
    BlockingReason blocking_reason;
};

struct DebugSummary {
    State state;
    bool can_release;
    BlockingReason blocking_reason;
    uint64_t transition_count;
    uint64_t invalid_transition_count;
};

struct Lifecycle {
    State state = State::Open;
    uint64_t transition_count = 0;
    uint64_t invalid_transition_count = 0;
};

Transition on_final_tx_queued(Lifecycle& lifecycle);
Transition on_final_tx_completed(Lifecycle& lifecycle);
Transition on_peer_fin_received(Lifecycle& lifecycle);
Transition on_peer_final_ack_received(Lifecycle& lifecycle);
Transition on_close_ack_queued(Lifecycle& lifecycle);
Transition on_close_ack_completed(Lifecycle& lifecycle);
Transition on_release_requested(Lifecycle& lifecycle);
Transition on_reset_or_failure(Lifecycle& lifecycle);
Transition on_timeout_expired(Lifecycle& lifecycle);

bool can_release(const Lifecycle& lifecycle);
bool can_queue_close_ack(const Lifecycle& lifecycle);
bool close_ack_tx_pending(const Lifecycle& lifecycle);
BlockingReason blocking_reason(const Lifecycle& lifecycle);
DebugSummary debug_summary(const Lifecycle& lifecycle);

const char* state_name(State state);
const char* event_name(Event event);
const char* blocking_reason_name(BlockingReason reason);

} // namespace tcp_release_lifecycle
