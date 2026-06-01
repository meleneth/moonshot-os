#include "tcp_release_lifecycle.hpp"

#ifdef MOONSHOT_KERNEL_ABI
#include "serial.hpp"
#endif

#include <boost/sml.hpp>

namespace tcp_release_lifecycle {
namespace {

namespace sml = boost::sml;

struct Open {};
struct AwaitingFinalTx {};
struct FinalTxPending {};
struct FinalTxPendingAfterPeerFin {};
struct FinalTxPendingAfterCloseFin {};
struct FinalTxPendingAfterCloseAckQueued {};
struct FinalTxPendingPeerFinalAcked {};
struct AwaitingPeerFin {};
struct AwaitingPeerFinalAck {};
struct AwaitingCloseAckTx {};
struct CloseAckTxPending {};
struct Releasable {};
struct Failed {};

struct FinalTxQueued {};
struct FinalTxCompleted {};
struct PeerFinReceived {};
struct PeerFinalAckReceived {};
struct CloseAckQueued {};
struct CloseAckCompleted {};
struct ReleaseRequested {};
struct ResetOrFailure {};
struct TimeoutExpired {};
struct Start {};

template <class Initial>
struct ReleaseMachine {
    auto operator()() const {
        using namespace sml;
        return make_transition_table(
            *state<Initial> + event<Start> = state<Initial>,
             state<Open> + event<FinalTxQueued> = state<FinalTxPending>,
             state<Open> + event<PeerFinReceived> = state<AwaitingFinalTx>,
             state<Open> + event<ReleaseRequested> = state<Releasable>,
             state<Open> + event<ResetOrFailure> = state<Failed>,
             state<Open> + event<TimeoutExpired> = state<Failed>,

             state<AwaitingFinalTx> + event<FinalTxQueued> = state<FinalTxPendingAfterPeerFin>,
             state<AwaitingFinalTx> + event<PeerFinReceived> = state<AwaitingFinalTx>,
             state<AwaitingFinalTx> + event<ReleaseRequested> = state<Releasable>,
             state<AwaitingFinalTx> + event<ResetOrFailure> = state<Failed>,
             state<AwaitingFinalTx> + event<TimeoutExpired> = state<Failed>,

             state<FinalTxPending> + event<FinalTxCompleted> = state<AwaitingPeerFin>,
             state<FinalTxPending> + event<PeerFinReceived> = state<FinalTxPendingAfterCloseFin>,
             state<FinalTxPending> + event<ReleaseRequested> = state<Releasable>,
             state<FinalTxPending> + event<ResetOrFailure> = state<Failed>,
             state<FinalTxPending> + event<TimeoutExpired> = state<Failed>,

             state<FinalTxPendingAfterPeerFin> + event<FinalTxCompleted> = state<AwaitingPeerFinalAck>,
             state<FinalTxPendingAfterPeerFin> + event<PeerFinReceived> = state<FinalTxPendingAfterPeerFin>,
             state<FinalTxPendingAfterPeerFin> + event<PeerFinalAckReceived> = state<FinalTxPendingPeerFinalAcked>,
             state<FinalTxPendingAfterPeerFin> + event<ReleaseRequested> = state<Releasable>,
             state<FinalTxPendingAfterPeerFin> + event<ResetOrFailure> = state<Failed>,
             state<FinalTxPendingAfterPeerFin> + event<TimeoutExpired> = state<Failed>,

             state<FinalTxPendingAfterCloseFin> + event<FinalTxCompleted> = state<AwaitingCloseAckTx>,
             state<FinalTxPendingAfterCloseFin> + event<PeerFinReceived> = state<FinalTxPendingAfterCloseFin>,
             state<FinalTxPendingAfterCloseFin> + event<CloseAckQueued> = state<FinalTxPendingAfterCloseAckQueued>,
             state<FinalTxPendingAfterCloseFin> + event<ReleaseRequested> = state<Releasable>,
             state<FinalTxPendingAfterCloseFin> + event<ResetOrFailure> = state<Failed>,
             state<FinalTxPendingAfterCloseFin> + event<TimeoutExpired> = state<Failed>,

             state<FinalTxPendingAfterCloseAckQueued> + event<FinalTxCompleted> = state<CloseAckTxPending>,
             state<FinalTxPendingAfterCloseAckQueued> + event<PeerFinReceived> = state<FinalTxPendingAfterCloseAckQueued>,
             state<FinalTxPendingAfterCloseAckQueued> + event<CloseAckQueued> = state<FinalTxPendingAfterCloseAckQueued>,
             state<FinalTxPendingAfterCloseAckQueued> + event<ReleaseRequested> = state<Releasable>,
             state<FinalTxPendingAfterCloseAckQueued> + event<ResetOrFailure> = state<Failed>,
             state<FinalTxPendingAfterCloseAckQueued> + event<TimeoutExpired> = state<Failed>,

             state<FinalTxPendingPeerFinalAcked> + event<FinalTxCompleted> = state<Releasable>,
             state<FinalTxPendingPeerFinalAcked> + event<PeerFinalAckReceived> = state<FinalTxPendingPeerFinalAcked>,
             state<FinalTxPendingPeerFinalAcked> + event<ReleaseRequested> = state<Releasable>,
             state<FinalTxPendingPeerFinalAcked> + event<ResetOrFailure> = state<Failed>,
             state<FinalTxPendingPeerFinalAcked> + event<TimeoutExpired> = state<Failed>,

             state<AwaitingPeerFin> + event<PeerFinReceived> = state<AwaitingCloseAckTx>,
             state<AwaitingPeerFin> + event<FinalTxCompleted> = state<AwaitingPeerFin>,
             state<AwaitingPeerFin> + event<ReleaseRequested> = state<Releasable>,
             state<AwaitingPeerFin> + event<ResetOrFailure> = state<Failed>,
             state<AwaitingPeerFin> + event<TimeoutExpired> = state<Failed>,

             state<AwaitingPeerFinalAck> + event<PeerFinalAckReceived> = state<Releasable>,
             state<AwaitingPeerFinalAck> + event<FinalTxCompleted> = state<AwaitingPeerFinalAck>,
             state<AwaitingPeerFinalAck> + event<ReleaseRequested> = state<Releasable>,
             state<AwaitingPeerFinalAck> + event<ResetOrFailure> = state<Failed>,
             state<AwaitingPeerFinalAck> + event<TimeoutExpired> = state<Failed>,

             state<AwaitingCloseAckTx> + event<CloseAckQueued> = state<CloseAckTxPending>,
             state<AwaitingCloseAckTx> + event<PeerFinReceived> = state<AwaitingCloseAckTx>,
             state<AwaitingCloseAckTx> + event<FinalTxCompleted> = state<AwaitingCloseAckTx>,
             state<AwaitingCloseAckTx> + event<ReleaseRequested> = state<Releasable>,
             state<AwaitingCloseAckTx> + event<ResetOrFailure> = state<Failed>,
             state<AwaitingCloseAckTx> + event<TimeoutExpired> = state<Failed>,

             state<CloseAckTxPending> + event<CloseAckQueued> = state<CloseAckTxPending>,
             state<CloseAckTxPending> + event<CloseAckCompleted> = state<Releasable>,
             state<CloseAckTxPending> + event<PeerFinReceived> = state<CloseAckTxPending>,
             state<CloseAckTxPending> + event<FinalTxCompleted> = state<CloseAckTxPending>,
             state<CloseAckTxPending> + event<ReleaseRequested> = state<Releasable>,
             state<CloseAckTxPending> + event<ResetOrFailure> = state<Failed>,
             state<CloseAckTxPending> + event<TimeoutExpired> = state<Failed>,

             state<Releasable> + event<ReleaseRequested> = state<Releasable>,
             state<Releasable> + event<FinalTxCompleted> = state<Releasable>,
             state<Releasable> + event<PeerFinReceived> = state<Releasable>,
             state<Releasable> + event<PeerFinalAckReceived> = state<Releasable>,
             state<Releasable> + event<CloseAckCompleted> = state<Releasable>,
             state<Releasable> + event<ResetOrFailure> = state<Failed>,
             state<Releasable> + event<TimeoutExpired> = state<Failed>,

             state<Failed> + event<ReleaseRequested> = state<Failed>,
             state<Failed> + event<ResetOrFailure> = state<Failed>,
             state<Failed> + event<TimeoutExpired> = state<Failed>
        );
    }
};

template <class Machine>
State current_state(const Machine& machine) {
    if (machine.is(sml::state<Open>)) return State::Open;
    if (machine.is(sml::state<AwaitingFinalTx>)) return State::AwaitingFinalTx;
    if (machine.is(sml::state<FinalTxPending>)) return State::FinalTxPending;
    if (machine.is(sml::state<FinalTxPendingAfterPeerFin>)) return State::FinalTxPendingAfterPeerFin;
    if (machine.is(sml::state<FinalTxPendingAfterCloseFin>)) return State::FinalTxPendingAfterCloseFin;
    if (machine.is(sml::state<FinalTxPendingAfterCloseAckQueued>)) return State::FinalTxPendingAfterCloseAckQueued;
    if (machine.is(sml::state<FinalTxPendingPeerFinalAcked>)) return State::FinalTxPendingPeerFinalAcked;
    if (machine.is(sml::state<AwaitingPeerFin>)) return State::AwaitingPeerFin;
    if (machine.is(sml::state<AwaitingPeerFinalAck>)) return State::AwaitingPeerFinalAck;
    if (machine.is(sml::state<AwaitingCloseAckTx>)) return State::AwaitingCloseAckTx;
    if (machine.is(sml::state<CloseAckTxPending>)) return State::CloseAckTxPending;
    if (machine.is(sml::state<Releasable>)) return State::Releasable;
    return State::Failed;
}

#ifdef MOONSHOT_KERNEL_ABI
void log_transition(const Transition& transition) {
    serial::write("tcp-release ");
    serial::write(state_name(transition.from));
    serial::write(" --");
    serial::write(event_name(transition.event));
    serial::write("--> ");
    serial::write(state_name(transition.to));
    serial::write(" can_release ");
    serial::write_hex(transition.can_release ? 1 : 0);
    serial::write(" blocking ");
    serial::write(blocking_reason_name(transition.blocking_reason));
    if (!transition.valid) {
        serial::write(" invalid");
    }
    serial::write("\n");
}
#else
void log_transition(const Transition&) {}
#endif

Transition invalid_transition(Lifecycle& lifecycle, Event event) {
    ++lifecycle.invalid_transition_count;
    const Transition transition{
        .valid = false,
        .from = lifecycle.state,
        .to = lifecycle.state,
        .event = event,
        .can_release = can_release(lifecycle),
        .blocking_reason = blocking_reason(lifecycle),
    };
    log_transition(transition);
    return transition;
}

template <class Initial, class EventType>
Transition process_typed(Lifecycle& lifecycle, Event event) {
    sml::sm<ReleaseMachine<Initial>> machine{};
    const State from = lifecycle.state;
    const bool valid = machine.process_event(EventType{});
    if (!valid) {
        return invalid_transition(lifecycle, event);
    }
    lifecycle.state = current_state(machine);
    ++lifecycle.transition_count;
    const Transition transition{
        .valid = true,
        .from = from,
        .to = lifecycle.state,
        .event = event,
        .can_release = can_release(lifecycle),
        .blocking_reason = blocking_reason(lifecycle),
    };
    log_transition(transition);
    return transition;
}

template <class Initial>
Transition process_for_initial(Lifecycle& lifecycle, Event event) {
    switch (event) {
    case Event::FinalTxQueued:
        return process_typed<Initial, FinalTxQueued>(lifecycle, event);
    case Event::FinalTxCompleted:
        return process_typed<Initial, FinalTxCompleted>(lifecycle, event);
    case Event::PeerFinReceived:
        return process_typed<Initial, PeerFinReceived>(lifecycle, event);
    case Event::PeerFinalAckReceived:
        return process_typed<Initial, PeerFinalAckReceived>(lifecycle, event);
    case Event::CloseAckQueued:
        return process_typed<Initial, CloseAckQueued>(lifecycle, event);
    case Event::CloseAckCompleted:
        return process_typed<Initial, CloseAckCompleted>(lifecycle, event);
    case Event::ReleaseRequested:
        return process_typed<Initial, ReleaseRequested>(lifecycle, event);
    case Event::ResetOrFailure:
        return process_typed<Initial, ResetOrFailure>(lifecycle, event);
    case Event::TimeoutExpired:
        return process_typed<Initial, TimeoutExpired>(lifecycle, event);
    }
    return process_typed<Initial, ResetOrFailure>(lifecycle, event);
}

Transition process(Lifecycle& lifecycle, Event event) {
    switch (lifecycle.state) {
    case State::Open:
        return process_for_initial<Open>(lifecycle, event);
    case State::AwaitingFinalTx:
        return process_for_initial<AwaitingFinalTx>(lifecycle, event);
    case State::FinalTxPending:
        return process_for_initial<FinalTxPending>(lifecycle, event);
    case State::FinalTxPendingAfterPeerFin:
        return process_for_initial<FinalTxPendingAfterPeerFin>(lifecycle, event);
    case State::FinalTxPendingAfterCloseFin:
        return process_for_initial<FinalTxPendingAfterCloseFin>(lifecycle, event);
    case State::FinalTxPendingAfterCloseAckQueued:
        return process_for_initial<FinalTxPendingAfterCloseAckQueued>(lifecycle, event);
    case State::FinalTxPendingPeerFinalAcked:
        return process_for_initial<FinalTxPendingPeerFinalAcked>(lifecycle, event);
    case State::AwaitingPeerFin:
        return process_for_initial<AwaitingPeerFin>(lifecycle, event);
    case State::AwaitingPeerFinalAck:
        return process_for_initial<AwaitingPeerFinalAck>(lifecycle, event);
    case State::AwaitingCloseAckTx:
        return process_for_initial<AwaitingCloseAckTx>(lifecycle, event);
    case State::CloseAckTxPending:
        return process_for_initial<CloseAckTxPending>(lifecycle, event);
    case State::Releasable:
        return process_for_initial<Releasable>(lifecycle, event);
    case State::Failed:
        return process_for_initial<Failed>(lifecycle, event);
    }
    return process_for_initial<Open>(lifecycle, event);
}

} // namespace

Transition on_final_tx_queued(Lifecycle& lifecycle) {
    return process(lifecycle, Event::FinalTxQueued);
}

Transition on_final_tx_completed(Lifecycle& lifecycle) {
    return process(lifecycle, Event::FinalTxCompleted);
}

Transition on_peer_fin_received(Lifecycle& lifecycle) {
    return process(lifecycle, Event::PeerFinReceived);
}

Transition on_peer_final_ack_received(Lifecycle& lifecycle) {
    return process(lifecycle, Event::PeerFinalAckReceived);
}

Transition on_close_ack_queued(Lifecycle& lifecycle) {
    return process(lifecycle, Event::CloseAckQueued);
}

Transition on_close_ack_completed(Lifecycle& lifecycle) {
    return process(lifecycle, Event::CloseAckCompleted);
}

Transition on_release_requested(Lifecycle& lifecycle) {
    return process(lifecycle, Event::ReleaseRequested);
}

Transition on_reset_or_failure(Lifecycle& lifecycle) {
    return process(lifecycle, Event::ResetOrFailure);
}

Transition on_timeout_expired(Lifecycle& lifecycle) {
    return process(lifecycle, Event::TimeoutExpired);
}

bool can_release(const Lifecycle& lifecycle) {
    return lifecycle.state == State::Releasable || lifecycle.state == State::Failed;
}

bool can_queue_close_ack(const Lifecycle& lifecycle) {
    return lifecycle.state == State::FinalTxPendingAfterCloseFin ||
           lifecycle.state == State::FinalTxPendingAfterCloseAckQueued ||
           lifecycle.state == State::AwaitingCloseAckTx ||
           lifecycle.state == State::CloseAckTxPending;
}

bool close_ack_tx_pending(const Lifecycle& lifecycle) {
    return lifecycle.state == State::FinalTxPendingAfterCloseAckQueued ||
           lifecycle.state == State::CloseAckTxPending;
}

BlockingReason blocking_reason(const Lifecycle& lifecycle) {
    switch (lifecycle.state) {
    case State::Open:
        return BlockingReason::FinalTxQueued;
    case State::AwaitingFinalTx:
        return BlockingReason::FinalTxQueued;
    case State::FinalTxPending:
    case State::FinalTxPendingAfterPeerFin:
    case State::FinalTxPendingAfterCloseFin:
    case State::FinalTxPendingAfterCloseAckQueued:
    case State::FinalTxPendingPeerFinalAcked:
        return BlockingReason::FinalTxCompleted;
    case State::AwaitingPeerFin:
        return BlockingReason::PeerFinReceived;
    case State::AwaitingPeerFinalAck:
        return BlockingReason::PeerFinalAckReceived;
    case State::AwaitingCloseAckTx:
    case State::CloseAckTxPending:
        return BlockingReason::CloseAckCompleted;
    case State::Releasable:
        return BlockingReason::None;
    case State::Failed:
        return BlockingReason::Failed;
    }
    return BlockingReason::Failed;
}

DebugSummary debug_summary(const Lifecycle& lifecycle) {
    return DebugSummary{
        .state = lifecycle.state,
        .can_release = can_release(lifecycle),
        .blocking_reason = blocking_reason(lifecycle),
        .transition_count = lifecycle.transition_count,
        .invalid_transition_count = lifecycle.invalid_transition_count,
    };
}

const char* state_name(State state) {
    switch (state) {
    case State::Open:
        return "Open";
    case State::AwaitingFinalTx:
        return "AwaitingFinalTx";
    case State::FinalTxPending:
        return "FinalTxPending";
    case State::FinalTxPendingAfterPeerFin:
        return "FinalTxPendingAfterPeerFin";
    case State::FinalTxPendingAfterCloseFin:
        return "FinalTxPendingAfterCloseFin";
    case State::FinalTxPendingAfterCloseAckQueued:
        return "FinalTxPendingAfterCloseAckQueued";
    case State::FinalTxPendingPeerFinalAcked:
        return "FinalTxPendingPeerFinalAcked";
    case State::AwaitingPeerFin:
        return "AwaitingPeerFin";
    case State::AwaitingPeerFinalAck:
        return "AwaitingPeerFinalAck";
    case State::AwaitingCloseAckTx:
        return "AwaitingCloseAckTx";
    case State::CloseAckTxPending:
        return "CloseAckTxPending";
    case State::Releasable:
        return "Releasable";
    case State::Failed:
        return "Failed";
    }
    return "Unknown";
}

const char* event_name(Event event) {
    switch (event) {
    case Event::FinalTxQueued:
        return "FinalTxQueued";
    case Event::FinalTxCompleted:
        return "FinalTxCompleted";
    case Event::PeerFinReceived:
        return "PeerFinReceived";
    case Event::PeerFinalAckReceived:
        return "PeerFinalAckReceived";
    case Event::CloseAckQueued:
        return "CloseAckQueued";
    case Event::CloseAckCompleted:
        return "CloseAckCompleted";
    case Event::ReleaseRequested:
        return "ReleaseRequested";
    case Event::ResetOrFailure:
        return "ResetOrFailure";
    case Event::TimeoutExpired:
        return "TimeoutExpired";
    }
    return "Unknown";
}

const char* blocking_reason_name(BlockingReason reason) {
    switch (reason) {
    case BlockingReason::None:
        return "none";
    case BlockingReason::FinalTxQueued:
        return "final-tx-queued";
    case BlockingReason::FinalTxCompleted:
        return "final-tx-completed";
    case BlockingReason::PeerFinReceived:
        return "peer-fin-received";
    case BlockingReason::PeerFinalAckReceived:
        return "peer-final-ack-received";
    case BlockingReason::CloseAckCompleted:
        return "close-ack-completed";
    case BlockingReason::Failed:
        return "failed";
    }
    return "unknown";
}

} // namespace tcp_release_lifecycle
