#include "tcp_lifecycle.hpp"

#include "metrics.hpp"

#include <boost/sml.hpp>

namespace tcp_lifecycle {
namespace {

namespace sml = boost::sml;

struct Free {};
struct SynReceived {};
struct Established {};
struct CloseWait {};
struct LastAck {};
struct TimeWait {};
struct Releasing {};

struct AcceptSyn {};
struct HandshakeComplete {};
struct HttpRequestDelivered {};
struct PeerFinReceived {};
struct PeerRstReceived {};
struct FinalTxQueued {};
struct FinalTxCompleted {};
struct FinalTxFailed {};
struct TimeoutExpired {};
struct ReleaseRequested {};
struct ReleaseCompleted {};

template <class Initial>
struct SlotMachine {
    auto operator()() const {
        using namespace sml;
        return make_transition_table(
            *state<Initial> + event<AcceptSyn> = state<SynReceived>,
             state<SynReceived> + event<HandshakeComplete> = state<Established>,
             state<Established> + event<HttpRequestDelivered> = state<Established>,
             state<CloseWait> + event<HttpRequestDelivered> = state<CloseWait>,
             state<Established> + event<PeerFinReceived> = state<CloseWait>,
             state<SynReceived> + event<PeerRstReceived> = state<Releasing>,
             state<Established> + event<PeerRstReceived> = state<Releasing>,
             state<CloseWait> + event<PeerRstReceived> = state<Releasing>,
             state<LastAck> + event<PeerRstReceived> = state<Releasing>,
             state<TimeWait> + event<PeerRstReceived> = state<Releasing>,
             state<Established> + event<FinalTxQueued> = state<TimeWait>,
             state<CloseWait> + event<FinalTxQueued> = state<LastAck>,
             state<LastAck> + event<FinalTxCompleted> = state<Releasing>,
             state<TimeWait> + event<FinalTxCompleted> = state<Releasing>,
             state<LastAck> + event<FinalTxFailed> = state<Releasing>,
             state<TimeWait> + event<FinalTxFailed> = state<Releasing>,
             state<SynReceived> + event<TimeoutExpired> = state<Releasing>,
             state<SynReceived> + event<ReleaseRequested> = state<Releasing>,
             state<Established> + event<ReleaseRequested> = state<Releasing>,
             state<CloseWait> + event<ReleaseRequested> = state<Releasing>,
             state<LastAck> + event<ReleaseRequested> = state<Releasing>,
             state<TimeWait> + event<ReleaseRequested> = state<Releasing>,
             state<Releasing> + event<ReleaseCompleted> = state<Free>
        );
    }
};

template <class Machine>
SlotState current_state(const Machine& machine) {
    if (machine.is(sml::state<Free>)) return SlotState::Free;
    if (machine.is(sml::state<SynReceived>)) return SlotState::SynReceived;
    if (machine.is(sml::state<Established>)) return SlotState::Established;
    if (machine.is(sml::state<CloseWait>)) return SlotState::CloseWait;
    if (machine.is(sml::state<LastAck>)) return SlotState::LastAck;
    if (machine.is(sml::state<TimeWait>)) return SlotState::TimeWait;
    return SlotState::Releasing;
}

template <class Initial, class Event>
Transition process_typed(SlotLifecycle& lifecycle, SlotEvent event, ReleaseReason release_reason) {
    sml::sm<SlotMachine<Initial>> machine{};
    const bool valid = machine.process_event(Event{});
    if (!valid) {
        ++lifecycle.invalid_transition_count;
        metrics::increment(metrics::Counter::TcpLifecycleInvalidTransitionTotal);
        return Transition{
            .valid = false,
            .from = lifecycle.state,
            .to = lifecycle.state,
            .event = event,
            .release_reason = lifecycle.release_reason,
        };
    }

    const SlotState from = lifecycle.state;
    const SlotState to = current_state(machine);
    lifecycle.state = to;
    if (to == SlotState::Releasing) {
        lifecycle.release_reason = release_reason;
    }
    ++lifecycle.transition_count;
    metrics::increment(metrics::Counter::TcpLifecycleTransitionTotal);
    if (to == SlotState::Releasing) {
        metrics::increment(metrics::Counter::TcpReleaseTotal);
        if (release_reason == ReleaseReason::SynReceivedTimeout) {
            metrics::increment(metrics::Counter::TcpTimeoutReleaseTotal);
        }
    }
    return Transition{
        .valid = true,
        .from = from,
        .to = to,
        .event = event,
        .release_reason = lifecycle.release_reason,
    };
}

template <class Initial>
Transition process_event_for_initial(SlotLifecycle& lifecycle, SlotEvent event, ReleaseReason reason) {
    switch (event) {
    case SlotEvent::AcceptSyn:
        return process_typed<Initial, AcceptSyn>(lifecycle, event, reason);
    case SlotEvent::HandshakeComplete:
        return process_typed<Initial, HandshakeComplete>(lifecycle, event, reason);
    case SlotEvent::HttpRequestDelivered:
        return process_typed<Initial, HttpRequestDelivered>(lifecycle, event, reason);
    case SlotEvent::PeerFinReceived:
        return process_typed<Initial, PeerFinReceived>(lifecycle, event, reason);
    case SlotEvent::PeerRstReceived:
        return process_typed<Initial, PeerRstReceived>(lifecycle, event, reason);
    case SlotEvent::FinalTxQueued:
        return process_typed<Initial, FinalTxQueued>(lifecycle, event, reason);
    case SlotEvent::FinalTxCompleted:
        return process_typed<Initial, FinalTxCompleted>(lifecycle, event, reason);
    case SlotEvent::FinalTxFailed:
        return process_typed<Initial, FinalTxFailed>(lifecycle, event, reason);
    case SlotEvent::TimeoutExpired:
        return process_typed<Initial, TimeoutExpired>(lifecycle, event, reason);
    case SlotEvent::ReleaseRequested:
        return process_typed<Initial, ReleaseRequested>(lifecycle, event, reason);
    case SlotEvent::ReleaseCompleted:
        return process_typed<Initial, ReleaseCompleted>(lifecycle, event, reason);
    }
    return process_typed<Initial, ReleaseRequested>(lifecycle, event, reason);
}

} // namespace

Transition process(SlotLifecycle& lifecycle, SlotEvent event, ReleaseReason release_reason) {
    switch (lifecycle.state) {
    case SlotState::Free:
        return process_event_for_initial<Free>(lifecycle, event, release_reason);
    case SlotState::SynReceived:
        return process_event_for_initial<SynReceived>(lifecycle, event, release_reason);
    case SlotState::Established:
        return process_event_for_initial<Established>(lifecycle, event, release_reason);
    case SlotState::CloseWait:
        return process_event_for_initial<CloseWait>(lifecycle, event, release_reason);
    case SlotState::LastAck:
        return process_event_for_initial<LastAck>(lifecycle, event, release_reason);
    case SlotState::TimeWait:
        return process_event_for_initial<TimeWait>(lifecycle, event, release_reason);
    case SlotState::Releasing:
        return process_event_for_initial<Releasing>(lifecycle, event, release_reason);
    }
    return process_event_for_initial<Free>(lifecycle, event, release_reason);
}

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
