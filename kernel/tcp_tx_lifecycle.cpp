#include "tcp_tx_lifecycle.hpp"

#include "metrics.hpp"

#include <boost/sml.hpp>

namespace tcp_tx_lifecycle {
namespace {

namespace sml = boost::sml;

struct Idle {};
struct Queued {};
struct Submitted {};
struct Deferred {};
struct Completed {};
struct Failed {};

struct QueueFrame {};
struct SubmitAttempted {};
struct SubmitSucceeded {};
struct SubmitDeferred {};
struct SubmitFailed {};
struct TxCompleted {};
struct TxFailed {};
struct ReplayDeferred {};
struct Clear {};

template <class Initial>
struct TxMachine {
    auto operator()() const {
        using namespace sml;
        return make_transition_table(
            *state<Initial> + event<QueueFrame> = state<Queued>,
             state<Idle> + event<SubmitAttempted> = state<Queued>,
             state<Queued> + event<SubmitSucceeded> = state<Submitted>,
             state<Queued> + event<SubmitDeferred> = state<Deferred>,
             state<Queued> + event<SubmitFailed> = state<Failed>,
             state<Submitted> + event<TxCompleted> = state<Completed>,
             state<Submitted> + event<TxFailed> = state<Failed>,
             state<Deferred> + event<ReplayDeferred> = state<Queued>,
             state<Queued> + event<Clear> = state<Idle>,
             state<Completed> + event<Clear> = state<Idle>,
             state<Failed> + event<Clear> = state<Idle>
        );
    }
};

template <class Machine>
State current_state(const Machine& machine) {
    if (machine.is(sml::state<Idle>)) return State::Idle;
    if (machine.is(sml::state<Queued>)) return State::Queued;
    if (machine.is(sml::state<Submitted>)) return State::Submitted;
    if (machine.is(sml::state<Deferred>)) return State::Deferred;
    if (machine.is(sml::state<Completed>)) return State::Completed;
    return State::Failed;
}

template <class Initial, class EventType>
Transition process_typed(Lifecycle& lifecycle, Event event) {
    sml::sm<TxMachine<Initial>> machine{};
    const bool valid = machine.process_event(EventType{});
    if (!valid) {
        ++lifecycle.invalid_transition_count;
        metrics::increment(metrics::Counter::TcpTxLifecycleInvalidTransitionTotal);
        return Transition{.valid = false, .from = lifecycle.state, .to = lifecycle.state, .event = event};
    }

    const State from = lifecycle.state;
    const State to = current_state(machine);
    lifecycle.state = to;
    ++lifecycle.transition_count;
    metrics::increment(metrics::Counter::TcpTxLifecycleTransitionTotal);
    if (to == State::Failed) {
        metrics::increment(metrics::Counter::TcpTxFailureTotal);
    }
    return Transition{.valid = true, .from = from, .to = to, .event = event};
}

template <class Initial>
Transition process_event_for_initial(Lifecycle& lifecycle, Event event) {
    switch (event) {
    case Event::QueueFrame:
        return process_typed<Initial, QueueFrame>(lifecycle, event);
    case Event::SubmitAttempted:
        return process_typed<Initial, SubmitAttempted>(lifecycle, event);
    case Event::SubmitSucceeded:
        return process_typed<Initial, SubmitSucceeded>(lifecycle, event);
    case Event::SubmitDeferred:
        return process_typed<Initial, SubmitDeferred>(lifecycle, event);
    case Event::SubmitFailed:
        return process_typed<Initial, SubmitFailed>(lifecycle, event);
    case Event::TxCompleted:
        return process_typed<Initial, TxCompleted>(lifecycle, event);
    case Event::TxFailed:
        return process_typed<Initial, TxFailed>(lifecycle, event);
    case Event::ReplayDeferred:
        return process_typed<Initial, ReplayDeferred>(lifecycle, event);
    case Event::Clear:
        return process_typed<Initial, Clear>(lifecycle, event);
    }
    return process_typed<Initial, Clear>(lifecycle, event);
}

} // namespace

Transition process(Lifecycle& lifecycle, Event event) {
    switch (lifecycle.state) {
    case State::Idle:
        return process_event_for_initial<Idle>(lifecycle, event);
    case State::Queued:
        return process_event_for_initial<Queued>(lifecycle, event);
    case State::Submitted:
        return process_event_for_initial<Submitted>(lifecycle, event);
    case State::Deferred:
        return process_event_for_initial<Deferred>(lifecycle, event);
    case State::Completed:
        return process_event_for_initial<Completed>(lifecycle, event);
    case State::Failed:
        return process_event_for_initial<Failed>(lifecycle, event);
    }
    return process_event_for_initial<Idle>(lifecycle, event);
}

const char* state_name(State state) {
    switch (state) {
    case State::Idle:
        return "Idle";
    case State::Queued:
        return "Queued";
    case State::Submitted:
        return "Submitted";
    case State::Deferred:
        return "Deferred";
    case State::Completed:
        return "Completed";
    case State::Failed:
        return "Failed";
    }
    return "Unknown";
}

const char* event_name(Event event) {
    switch (event) {
    case Event::QueueFrame:
        return "QueueFrame";
    case Event::SubmitAttempted:
        return "SubmitAttempted";
    case Event::SubmitSucceeded:
        return "SubmitSucceeded";
    case Event::SubmitDeferred:
        return "SubmitDeferred";
    case Event::SubmitFailed:
        return "SubmitFailed";
    case Event::TxCompleted:
        return "TxCompleted";
    case Event::TxFailed:
        return "TxFailed";
    case Event::ReplayDeferred:
        return "ReplayDeferred";
    case Event::Clear:
        return "Clear";
    }
    return "Unknown";
}

} // namespace tcp_tx_lifecycle
