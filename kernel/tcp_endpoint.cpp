#include "tcp_endpoint.hpp"

namespace tcp_endpoint {

namespace {

constexpr size_t NO_CONNECTION_INDEX = static_cast<size_t>(-1);

bool tuple_matches(
    const TcpConnectionSlot& slot,
    ipv4_route::Ipv4Address local_ip,
    uint16_t local_port,
    ipv4_route::Ipv4Address remote_ip,
    uint16_t remote_port
) {
    return slot.in_use &&
           ipv4_route::addr_eq(slot.local_ip, local_ip) &&
           ipv4_route::addr_eq(slot.remote_ip, remote_ip) &&
           slot.connection.local_port == local_port &&
           slot.connection.remote_port == remote_port;
}

size_t find_connection(
    const TcpEndpoint& endpoint,
    ipv4_route::Ipv4Address local_ip,
    uint16_t local_port,
    ipv4_route::Ipv4Address remote_ip,
    uint16_t remote_port
) {
    for (size_t i = 0; i < MAX_TCP_CONNECTIONS; ++i) {
        if (tuple_matches(endpoint.slots[i], local_ip, local_port, remote_ip, remote_port)) {
            return i;
        }
    }
    return NO_CONNECTION_INDEX;
}

size_t find_free_slot(const TcpEndpoint& endpoint) {
    for (size_t i = 0; i < MAX_TCP_CONNECTIONS; ++i) {
        if (!endpoint.slots[i].in_use) {
            return i;
        }
    }
    return NO_CONNECTION_INDEX;
}

void emit_outbound(TcpEndpointResult& result, const TcpOutboundIntent& intent) {
    if (result.outbound_count >= MAX_TCP_OUTBOUND_INTENTS) {
        return;
    }
    result.outbound[result.outbound_count] = intent;
    ++result.outbound_count;
}

void emit_event(TcpEndpointResult& result, const tcp_fsm::TcpAction& action, size_t connection_index) {
    if (result.event_count >= MAX_TCP_EVENT_INTENTS) {
        return;
    }
    result.events[result.event_count] = TcpEventIntent{
        .kind = action.kind,
        .from = action.from,
        .to = action.to,
        .connection_index = connection_index,
    };
    ++result.event_count;
}

tcp_fsm::TcpFlags outbound_flags_for(tcp_fsm::TcpActionKind kind) {
    switch (kind) {
    case tcp_fsm::TcpActionKind::SendSynAck:
        return tcp_fsm::TcpFlags{.fin = false, .syn = true, .rst = false, .psh = false, .ack = true, .urg = false};
    case tcp_fsm::TcpActionKind::SendAck:
        return tcp_fsm::TcpFlags{.fin = false, .syn = false, .rst = false, .psh = false, .ack = true, .urg = false};
    case tcp_fsm::TcpActionKind::Reset:
        return tcp_fsm::TcpFlags{.fin = false, .syn = false, .rst = true, .psh = false, .ack = false, .urg = false};
    case tcp_fsm::TcpActionKind::PublishAccepted:
    case tcp_fsm::TcpActionKind::PublishReadable:
    case tcp_fsm::TcpActionKind::PublishClosedByPeer:
    case tcp_fsm::TcpActionKind::CloseConnection:
    case tcp_fsm::TcpActionKind::Drop:
    case tcp_fsm::TcpActionKind::ObserveTransition:
        break;
    }
    return tcp_fsm::TcpFlags{.fin = false, .syn = false, .rst = false, .psh = false, .ack = false, .urg = false};
}

bool is_outbound_action(tcp_fsm::TcpActionKind kind) {
    return kind == tcp_fsm::TcpActionKind::SendSynAck ||
           kind == tcp_fsm::TcpActionKind::SendAck ||
           kind == tcp_fsm::TcpActionKind::Reset;
}

bool is_event_action(tcp_fsm::TcpActionKind kind) {
    return kind == tcp_fsm::TcpActionKind::PublishAccepted ||
           kind == tcp_fsm::TcpActionKind::PublishReadable ||
           kind == tcp_fsm::TcpActionKind::PublishClosedByPeer ||
           kind == tcp_fsm::TcpActionKind::CloseConnection ||
           kind == tcp_fsm::TcpActionKind::ObserveTransition;
}

TcpOutboundIntent make_outbound_intent(
    const TcpConnectionSlot& slot,
    tcp_fsm::TcpActionKind kind
) {
    tcp_fsm::TcpSeq seq = slot.connection.local_seq;
    if (kind == tcp_fsm::TcpActionKind::SendSynAck) {
        seq = tcp_fsm::TcpSeq{.value = slot.connection.local_seq.value - 1};
    }

    return TcpOutboundIntent{
        .local_ip = slot.local_ip,
        .remote_ip = slot.remote_ip,
        .local_port = slot.connection.local_port,
        .remote_port = slot.connection.remote_port,
        .seq = seq,
        .ack = slot.connection.remote_seq_next,
        .flags = outbound_flags_for(kind),
        .window = DEFAULT_TCP_WINDOW,
        .payload = nullptr,
        .payload_length = 0,
    };
}

void translate_actions(
    TcpEndpointResult& result,
    const TcpConnectionSlot& slot,
    const tcp_fsm::TcpStepResult& step,
    size_t connection_index
) {
    for (size_t i = 0; i < step.action_count; ++i) {
        const tcp_fsm::TcpAction& action = step.actions[i];
        if (is_outbound_action(action.kind)) {
            emit_outbound(result, make_outbound_intent(slot, action.kind));
        }
        if (is_event_action(action.kind)) {
            emit_event(result, action, connection_index);
        }
    }
}

TcpEndpointResult drop_result(ReceiveResultKind kind) {
    return TcpEndpointResult{
        .kind = kind,
        .outbound = {},
        .outbound_count = 0,
        .events = {},
        .event_count = 0,
        .connection_index = NO_CONNECTION_INDEX,
    };
}

} // namespace

TcpEndpoint make_endpoint(ipv4_route::Ipv4Address local_ip, uint16_t listen_port) {
    return TcpEndpoint{
        .local_ip = local_ip,
        .listen_port = listen_port,
        .slots = {},
    };
}

TcpEndpointResult tcp_endpoint_receive(
    TcpEndpoint& endpoint,
    const ipv4_route::Ipv4PacketView& packet,
    const tcp_fsm::TcpSegmentView& tcp
) {
    if (!ipv4_route::addr_eq(packet.dst, endpoint.local_ip)) {
        return drop_result(ReceiveResultKind::Drop);
    }

    const size_t existing = find_connection(endpoint, packet.dst, tcp.dst_port, packet.src, tcp.src_port);
    if (existing != NO_CONNECTION_INDEX) {
        TcpEndpointResult result = drop_result(ReceiveResultKind::Delivered);
        result.connection_index = existing;
        const tcp_fsm::TcpStepResult step = tcp_fsm::tcp_step(endpoint.slots[existing].connection, tcp);
        translate_actions(result, endpoint.slots[existing], step, existing);
        return result;
    }

    if (tcp.dst_port != endpoint.listen_port || !tcp.flags.syn) {
        return drop_result(ReceiveResultKind::Drop);
    }

    const size_t slot_index = find_free_slot(endpoint);
    if (slot_index == NO_CONNECTION_INDEX) {
        return drop_result(ReceiveResultKind::NoCapacity);
    }

    endpoint.slots[slot_index] = TcpConnectionSlot{
        .in_use = true,
        .local_ip = packet.dst,
        .remote_ip = packet.src,
        .connection = tcp_fsm::TcpConnection{
            .state = tcp_fsm::TcpConnectionState::Listen,
            .local_port = tcp.dst_port,
            .remote_port = tcp.src_port,
            .local_seq = tcp_fsm::TcpSeq{.value = 0},
            .remote_seq_next = tcp_fsm::TcpSeq{.value = 0},
            .trace_id = static_cast<uint64_t>(slot_index + 1),
        },
    };

    TcpEndpointResult result = drop_result(ReceiveResultKind::Delivered);
    result.connection_index = slot_index;
    const tcp_fsm::TcpStepResult step = tcp_fsm::tcp_step(endpoint.slots[slot_index].connection, tcp);
    translate_actions(result, endpoint.slots[slot_index], step, slot_index);
    return result;
}

} // namespace tcp_endpoint
