#include "tcp_lifecycle.hpp"

#include "metrics.hpp"

namespace tcp_lifecycle {

namespace detail {

Transition invalid_transition(SlotLifecycle& lifecycle, SlotState from, SlotEvent event) {
    ++lifecycle.invalid_transition_count;
    metrics::increment(metrics::Counter::TcpLifecycleInvalidTransitionTotal);
    return Transition{
        .valid = false,
        .from = from,
        .to = from,
        .event = event,
        .release_reason = lifecycle.release_reason,
    };
}

void record_valid_transition(SlotLifecycle& lifecycle) {
    ++lifecycle.transition_count;
    metrics::increment(metrics::Counter::TcpLifecycleTransitionTotal);
}

void record_release(ReleaseReason release_reason) {
    metrics::increment(metrics::Counter::TcpReleaseTotal);
    if (release_reason == ReleaseReason::SynReceivedTimeout) {
        metrics::increment(metrics::Counter::TcpTimeoutReleaseTotal);
    }
}

} // namespace detail

tcp_fsm::TcpConnectionState tcp_state_for(SlotState state) {
    switch (state) {
    case SlotState::Free:
    case SlotState::Releasing:
        return tcp_fsm::TcpConnectionState::Closed;
    case SlotState::SynReceived:
        return tcp_fsm::TcpConnectionState::SynReceived;
    case SlotState::Established:
        return tcp_fsm::TcpConnectionState::Established;
    case SlotState::CloseWait:
        return tcp_fsm::TcpConnectionState::CloseWait;
    case SlotState::LastAck:
        return tcp_fsm::TcpConnectionState::LastAck;
    case SlotState::TimeWait:
        return tcp_fsm::TcpConnectionState::TimeWait;
    }
    return tcp_fsm::TcpConnectionState::Closed;
}

const char* slot_state_name(SlotState state) {
    switch (state) {
    case SlotState::Free:
        return "Free";
    case SlotState::SynReceived:
        return "SynReceived";
    case SlotState::Established:
        return "Established";
    case SlotState::CloseWait:
        return "CloseWait";
    case SlotState::LastAck:
        return "LastAck";
    case SlotState::TimeWait:
        return "TimeWait";
    case SlotState::Releasing:
        return "Releasing";
    }
    return "Unknown";
}

const char* slot_event_name(SlotEvent event) {
    switch (event) {
    case SlotEvent::AcceptSyn:
        return "AcceptSyn";
    case SlotEvent::HandshakeComplete:
        return "HandshakeComplete";
    case SlotEvent::HttpRequestDelivered:
        return "HttpRequestDelivered";
    case SlotEvent::PeerFinReceived:
        return "PeerFinReceived";
    case SlotEvent::PeerRstReceived:
        return "PeerRstReceived";
    case SlotEvent::FinalTxQueued:
        return "FinalTxQueued";
    case SlotEvent::FinalTxCompleted:
        return "FinalTxCompleted";
    case SlotEvent::FinalTxFailed:
        return "FinalTxFailed";
    case SlotEvent::TimeoutExpired:
        return "TimeoutExpired";
    case SlotEvent::ReleaseRequested:
        return "ReleaseRequested";
    case SlotEvent::ReleaseCompleted:
        return "ReleaseCompleted";
    }
    return "Unknown";
}

const char* release_reason_name(ReleaseReason reason) {
    switch (reason) {
    case ReleaseReason::FinalTxComplete:
        return "final-tx-complete";
    case ReleaseReason::ResetReceived:
        return "reset-received";
    case ReleaseReason::TxAbort:
        return "tx-abort";
    case ReleaseReason::SynReceivedTimeout:
        return "syn-received-timeout";
    case ReleaseReason::ClosedInvariant:
        return "closed-invariant";
    }
    return "unknown";
}

} // namespace tcp_lifecycle
