#pragma once

#include "ipv4_route.hpp"
#include "tcp_fsm.hpp"
#include "tcp_lifecycle.hpp"
#include "tcp_release_lifecycle.hpp"

#include <stddef.h>
#include <stdint.h>

namespace tcp_endpoint {

constexpr size_t MAX_TCP_CONNECTIONS = 4;
constexpr size_t MAX_TCP_OUTBOUND_INTENTS = tcp_fsm::MAX_TCP_ACTIONS;
constexpr size_t MAX_TCP_EVENT_INTENTS = tcp_fsm::MAX_TCP_ACTIONS;
constexpr uint16_t DEFAULT_TCP_WINDOW = 4096;
constexpr uint8_t IPV4_TCP_HEADER_SIZE = ipv4_route::IPV4_MIN_HEADER_SIZE + 20;

enum class ReceiveResultKind {
    Delivered,
    Drop,
    NoCapacity,
};

struct TcpOutboundIntent {
    tcp_fsm::TcpActionKind kind;
    size_t connection_index;
    ipv4_route::Ipv4Address local_ip;
    ipv4_route::Ipv4Address remote_ip;
    uint16_t local_port;
    uint16_t remote_port;
    tcp_fsm::TcpSeq seq;
    tcp_fsm::TcpSeq ack;
    tcp_fsm::TcpFlags flags;
    uint16_t window;
    const uint8_t* payload;
    uint64_t payload_length;
};

struct TcpEventIntent {
    tcp_fsm::TcpActionKind kind;
    tcp_fsm::TcpConnectionState from;
    tcp_fsm::TcpConnectionState to;
    size_t connection_index;
};

using TcpReleaseReason = tcp_lifecycle::ReleaseReason;

struct TcpEndpointResult {
    ReceiveResultKind kind;
    TcpOutboundIntent outbound[MAX_TCP_OUTBOUND_INTENTS];
    size_t outbound_count;
    TcpEventIntent events[MAX_TCP_EVENT_INTENTS];
    size_t event_count;
    size_t connection_index;
    bool allocated_connection;
    bool released_connection;
    TcpReleaseReason release_reason;
};

enum class PacketBuildResult {
    Ok,
    NullOutput,
    BufferTooSmall,
    InvalidPayload,
    PacketTooLarge,
};

struct PacketBuildOutput {
    PacketBuildResult result;
    uint64_t size;
};

struct TcpConnectionSlot {
    bool in_use = false;
    tcp_lifecycle::SlotLifecycle lifecycle;
    tcp_release_lifecycle::Lifecycle release_lifecycle;
    uint64_t age_ticks = 0;
    uint64_t last_activity_tick = 0;
    tcp_fsm::TcpActionKind last_event = tcp_fsm::TcpActionKind::Drop;
    ipv4_route::Ipv4Address local_ip;
    ipv4_route::Ipv4Address remote_ip;
    tcp_fsm::TcpConnection connection;
};

struct TcpEndpoint {
    ipv4_route::Ipv4Address local_ip;
    uint16_t listen_port;
    TcpConnectionSlot slots[MAX_TCP_CONNECTIONS];
};

TcpEndpoint make_endpoint(ipv4_route::Ipv4Address local_ip, uint16_t listen_port);

TcpEndpointResult tcp_endpoint_receive(
    TcpEndpoint& endpoint,
    const ipv4_route::Ipv4PacketView& packet,
    const tcp_fsm::TcpSegmentView& tcp
);

bool tcp_endpoint_release_connection(TcpEndpoint& endpoint, size_t connection_index);
bool tcp_endpoint_release_connection(TcpEndpoint& endpoint, size_t connection_index, TcpReleaseReason reason);
tcp_release_lifecycle::Transition tcp_endpoint_note_final_tx_queued(TcpConnectionSlot& slot);
tcp_release_lifecycle::Transition tcp_endpoint_note_final_tx_completed(TcpConnectionSlot& slot);
tcp_release_lifecycle::Transition tcp_endpoint_note_peer_fin_received(TcpConnectionSlot& slot);
tcp_release_lifecycle::Transition tcp_endpoint_note_peer_final_ack_received(TcpConnectionSlot& slot);
tcp_release_lifecycle::Transition tcp_endpoint_note_close_ack_queued(TcpConnectionSlot& slot);
tcp_release_lifecycle::Transition tcp_endpoint_note_close_ack_completed(TcpConnectionSlot& slot);
bool tcp_endpoint_slot_can_release(TcpConnectionSlot& slot);
bool tcp_endpoint_slot_can_queue_close_ack(const TcpConnectionSlot& slot);
bool tcp_endpoint_slot_close_ack_pending(const TcpConnectionSlot& slot);
size_t tcp_endpoint_active_connection_count(const TcpEndpoint& endpoint);
size_t tcp_endpoint_tick(TcpEndpoint& endpoint);
template <class Event>
tcp_lifecycle::Transition tcp_endpoint_apply_lifecycle_event(
    TcpEndpoint& endpoint,
    size_t connection_index,
    Event event
) {
    if (connection_index >= MAX_TCP_CONNECTIONS || !endpoint.slots[connection_index].in_use) {
        return tcp_lifecycle::Transition{
            .valid = false,
            .from = tcp_lifecycle::SlotState::Free,
            .to = tcp_lifecycle::SlotState::Free,
            .event = Event::id,
            .release_reason = TcpReleaseReason::ClosedInvariant,
        };
    }
    TcpConnectionSlot& slot = endpoint.slots[connection_index];
    const tcp_lifecycle::Transition transition = tcp_lifecycle::process(slot.lifecycle, event);
    if (transition.valid) {
        slot.connection.state = tcp_lifecycle::tcp_state_for(slot.lifecycle.state);
    }
    return transition;
}

PacketBuildOutput build_ipv4_tcp_packet(
    const TcpOutboundIntent& intent,
    uint8_t* dest,
    uint64_t capacity
);

} // namespace tcp_endpoint
