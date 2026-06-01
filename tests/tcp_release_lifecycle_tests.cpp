#include "tcp_release_lifecycle.hpp"

#include <catch2/catch_test_macros.hpp>

namespace {

using tcp_release_lifecycle::BlockingReason;
using tcp_release_lifecycle::State;

} // namespace

// Valid release orderings covered here:
// - active close: FinalTxQueued, FinalTxCompleted, PeerFinReceived, CloseAckQueued, CloseAckCompleted
// - active close with early FIN: FinalTxQueued, PeerFinReceived, FinalTxCompleted, CloseAckQueued, CloseAckCompleted
// - passive close: PeerFinReceived, FinalTxQueued, FinalTxCompleted, PeerFinalAckReceived
// - forced cleanup: ResetOrFailure or TimeoutExpired moves to Failed, which is releasable for cleanup
TEST_CASE("TCP release lifecycle waits for final TX, peer FIN, and close ACK completion") {
    tcp_release_lifecycle::Lifecycle lifecycle{};

    CHECK(tcp_release_lifecycle::on_final_tx_queued(lifecycle).valid);
    CHECK(lifecycle.state == State::FinalTxPending);
    CHECK_FALSE(tcp_release_lifecycle::can_release(lifecycle));

    CHECK(tcp_release_lifecycle::on_final_tx_completed(lifecycle).valid);
    CHECK(lifecycle.state == State::AwaitingPeerFin);
    CHECK(tcp_release_lifecycle::blocking_reason(lifecycle) == BlockingReason::PeerFinReceived);
    CHECK_FALSE(tcp_release_lifecycle::can_release(lifecycle));

    CHECK(tcp_release_lifecycle::on_peer_fin_received(lifecycle).valid);
    CHECK(lifecycle.state == State::AwaitingCloseAckTx);
    CHECK_FALSE(tcp_release_lifecycle::can_release(lifecycle));

    CHECK(tcp_release_lifecycle::on_close_ack_queued(lifecycle).valid);
    CHECK(lifecycle.state == State::CloseAckTxPending);
    CHECK_FALSE(tcp_release_lifecycle::can_release(lifecycle));

    CHECK(tcp_release_lifecycle::on_close_ack_completed(lifecycle).valid);
    CHECK(lifecycle.state == State::Releasable);
    CHECK(tcp_release_lifecycle::can_release(lifecycle));
}

TEST_CASE("TCP release lifecycle handles peer FIN before final TX completion") {
    tcp_release_lifecycle::Lifecycle lifecycle{};

    CHECK(tcp_release_lifecycle::on_final_tx_queued(lifecycle).valid);
    CHECK(tcp_release_lifecycle::on_peer_fin_received(lifecycle).valid);
    CHECK(lifecycle.state == State::FinalTxPendingAfterCloseFin);
    CHECK_FALSE(tcp_release_lifecycle::can_release(lifecycle));

    CHECK(tcp_release_lifecycle::on_final_tx_completed(lifecycle).valid);
    CHECK(lifecycle.state == State::AwaitingCloseAckTx);
    CHECK_FALSE(tcp_release_lifecycle::can_release(lifecycle));

    CHECK(tcp_release_lifecycle::on_close_ack_queued(lifecycle).valid);
    CHECK(lifecycle.state == State::CloseAckTxPending);
    CHECK(tcp_release_lifecycle::on_close_ack_completed(lifecycle).valid);
    CHECK(lifecycle.state == State::Releasable);
    CHECK(tcp_release_lifecycle::can_release(lifecycle));
}

TEST_CASE("TCP passive close waits for final TX and peer final ACK") {
    tcp_release_lifecycle::Lifecycle lifecycle{};

    CHECK(tcp_release_lifecycle::on_peer_fin_received(lifecycle).valid);
    CHECK(lifecycle.state == State::AwaitingFinalTx);
    CHECK_FALSE(tcp_release_lifecycle::can_release(lifecycle));

    CHECK(tcp_release_lifecycle::on_final_tx_queued(lifecycle).valid);
    CHECK(lifecycle.state == State::FinalTxPendingAfterPeerFin);
    CHECK_FALSE(tcp_release_lifecycle::can_release(lifecycle));

    CHECK(tcp_release_lifecycle::on_final_tx_completed(lifecycle).valid);
    CHECK(lifecycle.state == State::AwaitingPeerFinalAck);
    CHECK(tcp_release_lifecycle::blocking_reason(lifecycle) == BlockingReason::PeerFinalAckReceived);
    CHECK_FALSE(tcp_release_lifecycle::can_release(lifecycle));

    CHECK(tcp_release_lifecycle::on_peer_final_ack_received(lifecycle).valid);
    CHECK(lifecycle.state == State::Releasable);
    CHECK(tcp_release_lifecycle::can_release(lifecycle));
}

TEST_CASE("TCP release lifecycle does not release on EventPortFinish before final TX completion") {
    tcp_release_lifecycle::Lifecycle lifecycle{};

    CHECK(tcp_release_lifecycle::on_final_tx_queued(lifecycle).valid);
    CHECK(tcp_release_lifecycle::on_peer_fin_received(lifecycle).valid);
    CHECK(tcp_release_lifecycle::on_close_ack_completed(lifecycle).valid == false);
    CHECK_FALSE(tcp_release_lifecycle::can_release(lifecycle));

    CHECK(tcp_release_lifecycle::on_final_tx_completed(lifecycle).valid);
    CHECK_FALSE(tcp_release_lifecycle::can_release(lifecycle));
}

TEST_CASE("TCP release lifecycle rejects release request before state is releasable") {
    tcp_release_lifecycle::Lifecycle lifecycle{};

    REQUIRE(tcp_release_lifecycle::on_final_tx_queued(lifecycle).valid);
    const tcp_release_lifecycle::Transition release =
        tcp_release_lifecycle::on_release_requested(lifecycle);

    CHECK_FALSE(release.valid);
    CHECK(lifecycle.state == State::FinalTxPending);
    CHECK_FALSE(tcp_release_lifecycle::can_release(lifecycle));
    CHECK(lifecycle.invalid_transition_count == 1);
}

TEST_CASE("TCP release lifecycle reset failure and timeout become releasable failures") {
    tcp_release_lifecycle::Lifecycle reset{};
    CHECK(tcp_release_lifecycle::on_reset_or_failure(reset).valid);
    CHECK(reset.state == State::Failed);
    CHECK(tcp_release_lifecycle::can_release(reset));
    CHECK(tcp_release_lifecycle::blocking_reason(reset) == BlockingReason::Failed);

    tcp_release_lifecycle::Lifecycle timeout{};
    CHECK(tcp_release_lifecycle::on_timeout_expired(timeout).valid);
    CHECK(timeout.state == State::Failed);
    CHECK(tcp_release_lifecycle::can_release(timeout));
}

TEST_CASE("TCP release lifecycle duplicate close events are harmless where current TCP can replay them") {
    tcp_release_lifecycle::Lifecycle lifecycle{};

    REQUIRE(tcp_release_lifecycle::on_final_tx_queued(lifecycle).valid);
    REQUIRE(tcp_release_lifecycle::on_final_tx_completed(lifecycle).valid);
    REQUIRE(tcp_release_lifecycle::on_peer_fin_received(lifecycle).valid);
    REQUIRE(tcp_release_lifecycle::on_close_ack_queued(lifecycle).valid);
    REQUIRE(tcp_release_lifecycle::on_close_ack_completed(lifecycle).valid);

    const uint64_t transitions = lifecycle.transition_count;
    CHECK(tcp_release_lifecycle::on_close_ack_completed(lifecycle).valid);
    CHECK(tcp_release_lifecycle::on_peer_fin_received(lifecycle).valid);
    CHECK(lifecycle.state == State::Releasable);
    CHECK(tcp_release_lifecycle::can_release(lifecycle));
    CHECK(lifecycle.transition_count == transitions + 2);
}
