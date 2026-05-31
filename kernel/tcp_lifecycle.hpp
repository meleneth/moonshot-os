#pragma once

#include "tcp_fsm.hpp"

#include <boost/sml.hpp>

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

namespace events {

struct AcceptSyn {
    static constexpr SlotEvent id = SlotEvent::AcceptSyn;
};

struct HandshakeComplete {
    static constexpr SlotEvent id = SlotEvent::HandshakeComplete;
};

struct HttpRequestDelivered {
    static constexpr SlotEvent id = SlotEvent::HttpRequestDelivered;
};

struct PeerFinReceived {
    static constexpr SlotEvent id = SlotEvent::PeerFinReceived;
};

struct PeerRstReceived {
    static constexpr SlotEvent id = SlotEvent::PeerRstReceived;
    static constexpr ReleaseReason release_reason = ReleaseReason::ResetReceived;
};

struct FinalTxQueued {
    static constexpr SlotEvent id = SlotEvent::FinalTxQueued;
};

struct FinalTxCompleted {
    static constexpr SlotEvent id = SlotEvent::FinalTxCompleted;
    static constexpr ReleaseReason release_reason = ReleaseReason::FinalTxComplete;
};

struct FinalTxFailed {
    static constexpr SlotEvent id = SlotEvent::FinalTxFailed;
    static constexpr ReleaseReason release_reason = ReleaseReason::TxAbort;
};

struct TimeoutExpired {
    static constexpr SlotEvent id = SlotEvent::TimeoutExpired;
    static constexpr ReleaseReason release_reason = ReleaseReason::SynReceivedTimeout;
};

struct ReleaseRequested {
    static constexpr SlotEvent id = SlotEvent::ReleaseRequested;
    ReleaseReason release_reason = ReleaseReason::ClosedInvariant;
};

struct ReleaseCompleted {
    static constexpr SlotEvent id = SlotEvent::ReleaseCompleted;
};

} // namespace events

namespace detail {

namespace sml = boost::sml;

struct Free {};
struct SynReceived {};
struct Established {};
struct CloseWait {};
struct LastAck {};
struct TimeWait {};
struct Releasing {};

template <class Event>
constexpr bool has_release_reason_v = requires(Event event) {
    event.release_reason;
};

template <class Initial>
struct SlotMachine {
    auto operator()() const {
        using namespace sml;
        return make_transition_table(
            *state<Initial> + event<events::AcceptSyn> = state<SynReceived>,
             state<SynReceived> + event<events::HandshakeComplete> = state<Established>,
             state<Established> + event<events::HttpRequestDelivered> = state<Established>,
             state<CloseWait> + event<events::HttpRequestDelivered> = state<CloseWait>,
             state<Established> + event<events::PeerFinReceived> = state<CloseWait>,
             state<SynReceived> + event<events::PeerRstReceived> = state<Releasing>,
             state<Established> + event<events::PeerRstReceived> = state<Releasing>,
             state<CloseWait> + event<events::PeerRstReceived> = state<Releasing>,
             state<LastAck> + event<events::PeerRstReceived> = state<Releasing>,
             state<TimeWait> + event<events::PeerRstReceived> = state<Releasing>,
             state<Established> + event<events::FinalTxQueued> = state<TimeWait>,
             state<CloseWait> + event<events::FinalTxQueued> = state<LastAck>,
             state<LastAck> + event<events::FinalTxCompleted> = state<Releasing>,
             state<TimeWait> + event<events::FinalTxCompleted> = state<Releasing>,
             state<LastAck> + event<events::FinalTxFailed> = state<Releasing>,
             state<TimeWait> + event<events::FinalTxFailed> = state<Releasing>,
             state<SynReceived> + event<events::TimeoutExpired> = state<Releasing>,
             state<SynReceived> + event<events::ReleaseRequested> = state<Releasing>,
             state<Established> + event<events::ReleaseRequested> = state<Releasing>,
             state<CloseWait> + event<events::ReleaseRequested> = state<Releasing>,
             state<LastAck> + event<events::ReleaseRequested> = state<Releasing>,
             state<TimeWait> + event<events::ReleaseRequested> = state<Releasing>,
             state<Releasing> + event<events::ReleaseCompleted> = state<Free>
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

Transition invalid_transition(SlotLifecycle& lifecycle, SlotState from, SlotEvent event);
void record_valid_transition(SlotLifecycle& lifecycle);
void record_release(ReleaseReason release_reason);

template <class Event>
void apply_release_reason(SlotLifecycle& lifecycle, Event event) {
    if constexpr (has_release_reason_v<Event>) {
        lifecycle.release_reason = event.release_reason;
    }
}

template <class Initial, class Event>
Transition process_from(SlotLifecycle& lifecycle, Event event, SlotState from) {
    sml::sm<SlotMachine<Initial>> machine{};
    const bool valid = machine.process_event(event);
    if (!valid) {
        return invalid_transition(lifecycle, from, Event::id);
    }

    const SlotState to = current_state(machine);
    lifecycle.state = to;
    if (to == SlotState::Releasing) {
        apply_release_reason(lifecycle, event);
    }
    record_valid_transition(lifecycle);
    if (to == SlotState::Releasing) {
        record_release(lifecycle.release_reason);
    }
    return Transition{
        .valid = true,
        .from = from,
        .to = to,
        .event = Event::id,
        .release_reason = lifecycle.release_reason,
    };
}

} // namespace detail

template <class Event>
Transition process(SlotLifecycle& lifecycle, Event event) {
    const SlotState from = lifecycle.state;
    switch (from) {
    case SlotState::Free:
        return detail::process_from<detail::Free>(lifecycle, event, from);
    case SlotState::SynReceived:
        return detail::process_from<detail::SynReceived>(lifecycle, event, from);
    case SlotState::Established:
        return detail::process_from<detail::Established>(lifecycle, event, from);
    case SlotState::CloseWait:
        return detail::process_from<detail::CloseWait>(lifecycle, event, from);
    case SlotState::LastAck:
        return detail::process_from<detail::LastAck>(lifecycle, event, from);
    case SlotState::TimeWait:
        return detail::process_from<detail::TimeWait>(lifecycle, event, from);
    case SlotState::Releasing:
        return detail::process_from<detail::Releasing>(lifecycle, event, from);
    }
    return detail::process_from<detail::Free>(lifecycle, event, from);
}

tcp_fsm::TcpConnectionState tcp_state_for(SlotState state);
const char* slot_state_name(SlotState state);
const char* slot_event_name(SlotEvent event);
const char* release_reason_name(ReleaseReason reason);

} // namespace tcp_lifecycle
