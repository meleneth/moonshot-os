#include "net_dispatch.hpp"

#include "tcp_segment.hpp"
#include "udp.hpp"

namespace net_dispatch {

namespace {

bool emit_action(NetDispatchResult& result, NetAction action) {
    if (result.action_count >= MAX_NET_ACTIONS) {
        return false;
    }
    result.actions[result.action_count] = action;
    ++result.action_count;
    return true;
}

void emit_drop(NetDispatchResult& result) {
    ++result.rx.drops;
    emit_action(
        result,
        NetAction{
            .kind = NetActionKind::Drop,
            .frame_index = NET_NO_FRAME_INDEX,
            .frame_size = 0,
            .tcp_kind = tcp_fsm::TcpActionKind::Drop,
            .from = tcp_fsm::TcpConnectionState::Closed,
            .to = tcp_fsm::TcpConnectionState::Closed,
            .connection_index = static_cast<size_t>(-1),
            .listener_index = static_cast<size_t>(-1),
            .payload = nullptr,
            .payload_length = 0,
            .release_reason = tcp_endpoint::TcpReleaseReason::FinalTxComplete,
        }
    );
}

void emit_tcp_lifecycle_action(
    NetDispatchResult& result,
    NetActionKind kind,
    tcp_fsm::TcpActionKind tcp_kind,
    tcp_fsm::TcpConnectionState from,
    tcp_fsm::TcpConnectionState to,
    size_t connection_index,
    tcp_endpoint::TcpReleaseReason release_reason = tcp_endpoint::TcpReleaseReason::FinalTxComplete
) {
    emit_action(
        result,
        NetAction{
            .kind = kind,
            .frame_index = NET_NO_FRAME_INDEX,
            .frame_size = 0,
            .tcp_kind = tcp_kind,
            .from = from,
            .to = to,
            .connection_index = connection_index,
            .listener_index = static_cast<size_t>(-1),
            .payload = nullptr,
            .payload_length = 0,
            .release_reason = release_reason,
        }
    );
}

uint8_t* reserve_frame(NetDispatchResult& result, size_t* frame_index) {
    if (frame_index == nullptr || result.frame_count >= MAX_NET_FRAMES) {
        return nullptr;
    }

    *frame_index = result.frame_count;
    result.frames[result.frame_count].size = 0;
    ++result.frame_count;
    return result.frames[*frame_index].bytes;
}

void publish_frame(
    NetDispatchResult& result,
    size_t frame_index,
    uint32_t frame_size,
    tcp_fsm::TcpActionKind tcp_kind,
    size_t connection_index,
    uint64_t tcp_payload_length
) {
    if (frame_index >= result.frame_count) {
        return;
    }
    result.frames[frame_index].size = frame_size;
    emit_action(
        result,
        NetAction{
            .kind = NetActionKind::TransmitFrame,
            .frame_index = frame_index,
            .frame_size = frame_size,
            .tcp_kind = tcp_kind,
            .from = tcp_fsm::TcpConnectionState::Closed,
            .to = tcp_fsm::TcpConnectionState::Closed,
            .connection_index = connection_index,
            .listener_index = static_cast<size_t>(-1),
            .payload = nullptr,
            .payload_length = tcp_payload_length,
            .release_reason = tcp_endpoint::TcpReleaseReason::FinalTxComplete,
        }
    );
}

bool append_ipv4_frame(
    NetDispatchResult& result,
    const NetStack& stack,
    ethernet::EthernetMac destination_mac,
    const uint8_t* packet,
    uint64_t packet_size,
    tcp_fsm::TcpActionKind tcp_kind,
    size_t connection_index,
    uint64_t tcp_payload_length
) {
    size_t frame_index = NET_NO_FRAME_INDEX;
    uint8_t* frame = reserve_frame(result, &frame_index);
    if (frame == nullptr) {
        emit_drop(result);
        return false;
    }

    const arp::OutboundEthernetOutput built = arp::build_ipv4_ethernet_frame(
        stack.local_mac,
        destination_mac,
        packet,
        packet_size,
        frame,
        NET_FRAME_BUFFER_SIZE
    );
    if (built.result != arp::OutboundEthernetResult::Ok) {
        emit_drop(result);
        return false;
    }

    publish_frame(
        result,
        frame_index,
        static_cast<uint32_t>(built.size),
        tcp_kind,
        connection_index,
        tcp_payload_length
    );
    return true;
}

void translate_tcp_event(
    NetDispatchResult& result,
    const tcp_endpoint::TcpEventIntent& event,
    const tcp_fsm::TcpSegmentView& tcp
) {
    NetActionKind kind = NetActionKind::Drop;
    if (event.kind == tcp_fsm::TcpActionKind::PublishAccepted) {
        kind = NetActionKind::PublishTcpAccepted;
    } else if (event.kind == tcp_fsm::TcpActionKind::PublishReadable) {
        kind = NetActionKind::PublishTcpReadable;
    } else if (event.kind == tcp_fsm::TcpActionKind::PublishClosedByPeer) {
        kind = NetActionKind::PublishTcpClosedByPeer;
    } else if (event.kind == tcp_fsm::TcpActionKind::ObserveTransition) {
        kind = NetActionKind::ObserveTransition;
    }

    emit_action(
        result,
        NetAction{
            .kind = kind,
            .frame_index = NET_NO_FRAME_INDEX,
            .frame_size = 0,
            .tcp_kind = event.kind,
            .from = event.from,
            .to = event.to,
            .connection_index = event.connection_index,
            .listener_index = static_cast<size_t>(-1),
            .payload = event.kind == tcp_fsm::TcpActionKind::PublishReadable ? tcp.payload : nullptr,
            .payload_length = event.kind == tcp_fsm::TcpActionKind::PublishReadable ? tcp.payload_length : 0,
            .release_reason = tcp_endpoint::TcpReleaseReason::FinalTxComplete,
        }
    );
}

void emit_udp_event(
    NetDispatchResult& result,
    const udp_endpoint::UdpEventIntent& event
) {
    if (event.kind != udp_endpoint::UdpEventKind::UdpReadable) {
        emit_drop(result);
        return;
    }

    emit_action(
        result,
        NetAction{
            .kind = NetActionKind::PublishUdpReadable,
            .frame_index = NET_NO_FRAME_INDEX,
            .frame_size = 0,
            .tcp_kind = tcp_fsm::TcpActionKind::Drop,
            .from = tcp_fsm::TcpConnectionState::Closed,
            .to = tcp_fsm::TcpConnectionState::Closed,
            .connection_index = static_cast<size_t>(-1),
            .listener_index = event.listener_index,
            .payload = nullptr,
            .payload_length = 0,
            .release_reason = tcp_endpoint::TcpReleaseReason::FinalTxComplete,
        }
    );
}

void emit_arp_request_frame(
    NetDispatchResult& result,
    const NetStack& stack,
    ipv4_route::Ipv4Address target_ip
) {
    size_t frame_index = NET_NO_FRAME_INDEX;
    uint8_t* frame = reserve_frame(result, &frame_index);
    if (frame == nullptr) {
        emit_drop(result);
        return;
    }

    const arp::OutboundEthernetOutput built = arp::build_arp_request_ethernet_frame(
        stack.local_mac,
        stack.local_ip,
        target_ip,
        frame,
        NET_FRAME_BUFFER_SIZE
    );
    if (built.result != arp::OutboundEthernetResult::Ok) {
        emit_drop(result);
        return;
    }

    publish_frame(
        result,
        frame_index,
        static_cast<uint32_t>(built.size),
        tcp_fsm::TcpActionKind::Drop,
        static_cast<size_t>(-1),
        0
    );
}

void emit_tcp_outbound(
    NetDispatchResult& result,
    NetStack& stack,
    const tcp_endpoint::TcpOutboundIntent& intent
) {
    uint8_t ipv4_packet[tcp_endpoint::IPV4_TCP_HEADER_SIZE]{};
    const tcp_endpoint::PacketBuildOutput packet =
        tcp_endpoint::build_ipv4_tcp_packet(intent, ipv4_packet, sizeof(ipv4_packet));
    if (packet.result != tcp_endpoint::PacketBuildResult::Ok) {
        emit_drop(result);
        return;
    }

    const arp::ArpResolutionResult resolved =
        arp::arp_cache_resolve_ipv4(stack.arp_cache, stack.local_mac, stack.local_ip, intent.remote_ip);
    if (resolved.kind == arp::ArpResolutionKind::Resolved) {
        append_ipv4_frame(
            result,
            stack,
            resolved.destination_mac,
            ipv4_packet,
            packet.size,
            intent.kind,
            intent.connection_index,
            0
        );
        return;
    }
    if (resolved.kind == arp::ArpResolutionKind::ArpRequest) {
        emit_arp_request_frame(result, stack, intent.remote_ip);
        return;
    }
    if (resolved.kind == arp::ArpResolutionKind::Pending) {
        return;
    }

    emit_drop(result);
}

void dispatch_arp(NetDispatchResult& result, NetStack& stack, const ethernet::EthernetFrameView& frame) {
    arp::ArpIpv4Packet packet{};
    const arp::ParseResult parsed = arp::parse_arp_ipv4_packet(frame.payload, frame.payload_length, &packet);
    if (parsed != arp::ParseResult::Ok) {
        emit_drop(result);
        return;
    }

    const arp::ArpReceiveResult received =
        arp::arp_cache_receive_packet(stack.arp_cache, packet, stack.local_mac, stack.local_ip);
    if (received.kind != arp::ArpReceiveKind::Reply) {
        return;
    }

    size_t frame_index = NET_NO_FRAME_INDEX;
    uint8_t* frame_bytes = reserve_frame(result, &frame_index);
    if (frame_bytes == nullptr) {
        emit_drop(result);
        return;
    }

    const arp::OutboundEthernetOutput built = arp::build_arp_reply_ethernet_frame(
        stack.local_mac,
        stack.local_ip,
        packet.sender_mac,
        packet.sender_ip,
        frame_bytes,
        NET_FRAME_BUFFER_SIZE
    );
    if (built.result != arp::OutboundEthernetResult::Ok) {
        emit_drop(result);
        return;
    }

    publish_frame(
        result,
        frame_index,
        static_cast<uint32_t>(built.size),
        tcp_fsm::TcpActionKind::Drop,
        static_cast<size_t>(-1),
        0
    );
}

void dispatch_tcp(
    NetDispatchResult& result,
    NetStack& stack,
    const ipv4_route::Ipv4PacketView& packet
) {
    tcp_segment::ParsedSegment tcp{};
    const tcp_segment::ParseResult parsed =
        tcp_segment::parse_segment(packet.payload, packet.payload_length, &tcp);
    if (parsed != tcp_segment::ParseResult::Ok) {
        ++result.rx.tcp_parse_failures;
        emit_drop(result);
        return;
    }

    ++result.rx.tcp_segments;
    const bool syn_segment = tcp.view.flags.syn && !tcp.view.flags.ack;
    if (syn_segment) {
        ++result.rx.tcp_syn_segments;
        ++result.rx.tcp_syn_delivered;
    } else {
        ++result.rx.tcp_non_syn_segments;
    }

    const tcp_endpoint::TcpEndpointResult endpoint_result =
        tcp_endpoint::tcp_endpoint_receive(stack.tcp_endpoint, packet, tcp.view);
    if (endpoint_result.kind == tcp_endpoint::ReceiveResultKind::NoCapacity) {
        emit_tcp_lifecycle_action(
            result,
            NetActionKind::TcpNoCapacity,
            tcp_fsm::TcpActionKind::Drop,
            tcp_fsm::TcpConnectionState::Closed,
            tcp_fsm::TcpConnectionState::Closed,
            static_cast<size_t>(-1)
        );
    }
    if (endpoint_result.allocated_connection) {
        emit_tcp_lifecycle_action(
            result,
            NetActionKind::TcpConnectionAllocated,
            tcp_fsm::TcpActionKind::Drop,
            tcp_fsm::TcpConnectionState::Closed,
            tcp_fsm::TcpConnectionState::Listen,
            endpoint_result.connection_index
        );
    }
    for (size_t i = 0; i < endpoint_result.outbound_count; ++i) {
        emit_tcp_outbound(result, stack, endpoint_result.outbound[i]);
    }
    for (size_t i = 0; i < endpoint_result.event_count; ++i) {
        translate_tcp_event(result, endpoint_result.events[i], tcp.view);
    }
    if (endpoint_result.released_connection) {
        emit_tcp_lifecycle_action(
            result,
            NetActionKind::TcpConnectionReleased,
            tcp_fsm::TcpActionKind::CloseConnection,
            tcp_fsm::TcpConnectionState::Closed,
            tcp_fsm::TcpConnectionState::Closed,
            endpoint_result.connection_index,
            endpoint_result.release_reason
        );
    }
}

void dispatch_udp(
    NetDispatchResult& result,
    NetStack& stack,
    const ipv4_route::Ipv4PacketView& packet
) {
    if (packet.payload_length > UINT32_MAX) {
        emit_drop(result);
        return;
    }

    const udp::UdpParseResult parsed =
        udp::parse_udp_datagram(packet.payload, static_cast<uint32_t>(packet.payload_length));
    if (parsed.status != udp::UdpParseStatus::Ok) {
        emit_drop(result);
        return;
    }

    const udp_endpoint::UdpEndpointResult endpoint_result =
        udp_endpoint::udp_endpoint_receive(stack.udp_endpoint, packet, parsed.datagram);
    for (size_t i = 0; i < endpoint_result.event_count; ++i) {
        emit_udp_event(result, endpoint_result.events[i]);
    }
}

void dispatch_ipv4(NetDispatchResult& result, NetStack& stack, const ethernet::EthernetFrameView& frame) {
    const ipv4_route::RouteConfig config{
        .local_address = stack.local_ip,
        .accept_limited_broadcast = true,
    };
    const ipv4_route::RouteResult route = ipv4_route::route_packet(config, frame.payload, frame.payload_length);
    if (route.parse_result == ipv4_route::ParseResult::Ok) {
        ++result.rx.ipv4_packets;
        arp::arp_cache_learn_ipv4(stack.arp_cache, route.packet.src, frame.src);
    } else {
        ++result.rx.ipv4_parse_failures;
    }
    if (route.action == ipv4_route::RouteActionKind::DeliverTcp) {
        dispatch_tcp(result, stack, route.packet);
        return;
    }
    if (route.action == ipv4_route::RouteActionKind::DeliverUdp) {
        dispatch_udp(result, stack, route.packet);
        return;
    }

    emit_drop(result);
}

} // namespace

NetStack make_stack(
    ethernet::EthernetMac local_mac,
    ipv4_route::Ipv4Address local_ip,
    uint16_t tcp_listen_port
) {
    return NetStack{
        .local_mac = local_mac,
        .local_ip = local_ip,
        .arp_cache = {},
        .tcp_endpoint = tcp_endpoint::make_endpoint(local_ip, tcp_listen_port),
        .udp_endpoint = udp_endpoint::make_endpoint(local_ip),
    };
}

NetDispatchResult net_receive_ethernet_frame(
    NetStack& stack,
    const uint8_t* frame,
    uint32_t frame_size
) {
    NetDispatchResult result{};
    net_receive_ethernet_frame_into(stack, frame, frame_size, result);
    return result;
}

void net_receive_ethernet_frame_into(
    NetStack& stack,
    const uint8_t* frame,
    uint32_t frame_size,
    NetDispatchResult& result
) {
    result = NetDispatchResult{};
    result.rx.ethernet_frames = 1;
    ethernet::EthernetFrameView parsed{};
    const ethernet::ParseResult ethernet_parsed =
        ethernet::parse_ethernet_frame(frame, frame_size, &parsed);
    if (ethernet_parsed != ethernet::ParseResult::Ok) {
        ++result.rx.ethernet_parse_failures;
        emit_drop(result);
        return;
    }

    if (parsed.ethertype == ethernet::ETHERTYPE_ARP) {
        dispatch_arp(result, stack, parsed);
        return;
    }
    if (parsed.ethertype == ethernet::ETHERTYPE_IPV4) {
        dispatch_ipv4(result, stack, parsed);
        return;
    }

    emit_drop(result);
}

namespace {

bool can_send_tcp_payload(const tcp_endpoint::TcpConnectionSlot& slot, bool close_after_send) {
    if (!slot.in_use) {
        return false;
    }
    if (slot.connection.state == tcp_fsm::TcpConnectionState::Established) {
        return true;
    }
    return close_after_send && slot.connection.state == tcp_fsm::TcpConnectionState::CloseWait;
}

void emit_tcp_close_step_actions(
    NetDispatchResult& result,
    const tcp_fsm::TcpStepResult& step,
    size_t connection_index
) {
    for (size_t i = 0; i < step.action_count; ++i) {
        const tcp_fsm::TcpAction& action = step.actions[i];
        if (action.kind == tcp_fsm::TcpActionKind::ObserveTransition) {
            emit_tcp_lifecycle_action(
                result,
                NetActionKind::ObserveTransition,
                action.kind,
                action.from,
                action.to,
                connection_index
            );
        } else if (action.kind == tcp_fsm::TcpActionKind::Drop) {
            emit_drop(result);
        }
    }
}

bool has_action(const tcp_fsm::TcpStepResult& step, tcp_fsm::TcpActionKind kind) {
    for (size_t i = 0; i < step.action_count; ++i) {
        if (step.actions[i].kind == kind) {
            return true;
        }
    }
    return false;
}

NetDispatchResult send_tcp_payload(
    NetStack& stack,
    size_t connection_index,
    const uint8_t* payload,
    uint32_t payload_length,
    bool close_after_send
) {
    NetDispatchResult result{};
    constexpr uint32_t MAX_IPV4_PACKET_SIZE =
        NET_FRAME_BUFFER_SIZE - ethernet::ETHERNET_HEADER_SIZE;
    constexpr uint32_t MAX_TCP_PAYLOAD_SIZE =
        MAX_IPV4_PACKET_SIZE - tcp_endpoint::IPV4_TCP_HEADER_SIZE;

    if (payload_length != 0 && payload == nullptr) {
        emit_drop(result);
        return result;
    }
    if (payload_length > MAX_TCP_PAYLOAD_SIZE) {
        emit_drop(result);
        return result;
    }
    if (connection_index >= tcp_endpoint::MAX_TCP_CONNECTIONS) {
        emit_drop(result);
        return result;
    }

    tcp_endpoint::TcpConnectionSlot& slot = stack.tcp_endpoint.slots[connection_index];
    if (!can_send_tcp_payload(slot, close_after_send)) {
        emit_drop(result);
        return result;
    }

    const tcp_endpoint::TcpOutboundIntent intent{
        .kind = close_after_send ? tcp_fsm::TcpActionKind::CloseConnection : tcp_fsm::TcpActionKind::Drop,
        .connection_index = connection_index,
        .local_ip = slot.local_ip,
        .remote_ip = slot.remote_ip,
        .local_port = slot.connection.local_port,
        .remote_port = slot.connection.remote_port,
        .seq = slot.connection.local_seq,
        .ack = slot.connection.remote_seq_next,
        .flags = tcp_fsm::TcpFlags{
            .fin = false,
            .syn = false,
            .rst = false,
            .psh = payload_length != 0,
            .ack = true,
            .urg = false,
        },
        .window = tcp_endpoint::DEFAULT_TCP_WINDOW,
        .payload = payload,
        .payload_length = payload_length,
    };
    tcp_endpoint::TcpOutboundIntent send_intent = intent;
    if (close_after_send) {
        send_intent.flags.fin = true;
    }

    uint8_t ipv4_packet[MAX_IPV4_PACKET_SIZE]{};
    const tcp_endpoint::PacketBuildOutput packet =
        tcp_endpoint::build_ipv4_tcp_packet(send_intent, ipv4_packet, sizeof(ipv4_packet));
    if (packet.result != tcp_endpoint::PacketBuildResult::Ok) {
        emit_drop(result);
        return result;
    }

    const arp::ArpResolutionResult resolved =
        arp::arp_cache_resolve_ipv4(stack.arp_cache, stack.local_mac, stack.local_ip, slot.remote_ip);
    if (resolved.kind == arp::ArpResolutionKind::Resolved) {
        const tcp_fsm::TcpActionKind tx_kind =
            close_after_send ? tcp_fsm::TcpActionKind::CloseConnection : tcp_fsm::TcpActionKind::Drop;
        if (append_ipv4_frame(
                result,
                stack,
                resolved.destination_mac,
                ipv4_packet,
                packet.size,
                tx_kind,
                close_after_send ? connection_index : static_cast<size_t>(-1),
                close_after_send ? payload_length : 0
            )) {
            if (!close_after_send) {
                slot.connection.local_seq = tcp_fsm::seq_add(slot.connection.local_seq, payload_length);
            }
        }
        return result;
    }
    if (resolved.kind == arp::ArpResolutionKind::ArpRequest) {
        emit_arp_request_frame(result, stack, slot.remote_ip);
        return result;
    }
    if (resolved.kind == arp::ArpResolutionKind::Pending) {
        emit_drop(result);
        return result;
    }

    emit_drop(result);
    return result;
}

} // namespace

NetDispatchResult net_send_tcp_payload(
    NetStack& stack,
    size_t connection_index,
    const uint8_t* payload,
    uint32_t payload_length
) {
    return send_tcp_payload(stack, connection_index, payload, payload_length, false);
}

NetDispatchResult net_send_tcp_payload_and_close(
    NetStack& stack,
    size_t connection_index,
    const uint8_t* payload,
    uint32_t payload_length
) {
    return send_tcp_payload(stack, connection_index, payload, payload_length, true);
}

NetDispatchResult net_tcp_final_tx_submitted(
    NetStack& stack,
    size_t connection_index,
    uint32_t payload_length
) {
    NetDispatchResult result{};
    if (connection_index >= tcp_endpoint::MAX_TCP_CONNECTIONS || payload_length == UINT32_MAX) {
        emit_drop(result);
        return result;
    }

    tcp_endpoint::TcpConnectionSlot& slot = stack.tcp_endpoint.slots[connection_index];
    if (!slot.in_use ||
        slot.lifecycle.state == tcp_lifecycle::SlotState::LastAck ||
        slot.lifecycle.state == tcp_lifecycle::SlotState::TimeWait ||
        slot.lifecycle.state == tcp_lifecycle::SlotState::Releasing) {
        emit_drop(result);
        return result;
    }

    const tcp_fsm::TcpStepResult close = tcp_fsm::tcp_close_after_send(slot.connection);
    emit_tcp_close_step_actions(result, close, connection_index);
    if (has_action(close, tcp_fsm::TcpActionKind::Drop)) {
        return result;
    }
    const tcp_release_lifecycle::Transition release_queued =
        tcp_endpoint::tcp_endpoint_note_final_tx_queued(slot);
    if (!release_queued.valid) {
        emit_drop(result);
        return result;
    }
    const tcp_lifecycle::Transition queued = tcp_endpoint::tcp_endpoint_apply_lifecycle_event(
        stack.tcp_endpoint,
        connection_index,
        tcp_lifecycle::events::FinalTxQueued{}
    );
    if (!queued.valid) {
        emit_drop(result);
        return result;
    }

    slot.connection.local_seq = tcp_fsm::seq_add(slot.connection.local_seq, payload_length);
    slot.connection.local_seq = tcp_fsm::seq_add(slot.connection.local_seq, 1);
    return result;
}

NetDispatchResult net_tcp_final_tx_completed(NetStack& stack, size_t connection_index) {
    NetDispatchResult result{};
    if (connection_index >= tcp_endpoint::MAX_TCP_CONNECTIONS) {
        emit_drop(result);
        return result;
    }

    tcp_endpoint::TcpConnectionSlot& slot = stack.tcp_endpoint.slots[connection_index];
    if (!slot.in_use ||
        (slot.lifecycle.state != tcp_lifecycle::SlotState::LastAck &&
         slot.lifecycle.state != tcp_lifecycle::SlotState::TimeWait)) {
        emit_drop(result);
        return result;
    }

    tcp_endpoint::tcp_endpoint_note_final_tx_completed(slot);
    emit_tcp_lifecycle_action(
        result,
        NetActionKind::ObserveTransition,
        tcp_fsm::TcpActionKind::ObserveTransition,
        slot.connection.state,
        slot.connection.state,
        connection_index
    );
    if (tcp_endpoint::tcp_endpoint_slot_can_release(slot) &&
        tcp_endpoint::tcp_endpoint_release_connection(
            stack.tcp_endpoint,
            connection_index,
            tcp_endpoint::TcpReleaseReason::FinalTxComplete
        )) {
        emit_tcp_lifecycle_action(
            result,
            NetActionKind::TcpConnectionReleased,
            tcp_fsm::TcpActionKind::CloseConnection,
            tcp_fsm::TcpConnectionState::Closed,
            tcp_fsm::TcpConnectionState::Closed,
            connection_index,
            tcp_endpoint::TcpReleaseReason::FinalTxComplete
        );
    }
    return result;
}

NetDispatchResult net_tcp_close_ack_submitted(NetStack& stack, size_t connection_index) {
    NetDispatchResult result{};
    if (connection_index >= tcp_endpoint::MAX_TCP_CONNECTIONS) {
        emit_drop(result);
        return result;
    }

    tcp_endpoint::TcpConnectionSlot& slot = stack.tcp_endpoint.slots[connection_index];
    if (!slot.in_use ||
        slot.lifecycle.state != tcp_lifecycle::SlotState::TimeWait ||
        !tcp_endpoint::tcp_endpoint_slot_can_queue_close_ack(slot)) {
        emit_drop(result);
        return result;
    }

    tcp_endpoint::tcp_endpoint_note_close_ack_queued(slot);
    emit_tcp_lifecycle_action(
        result,
        NetActionKind::ObserveTransition,
        tcp_fsm::TcpActionKind::ObserveTransition,
        slot.connection.state,
        slot.connection.state,
        connection_index
    );
    return result;
}

NetDispatchResult net_tcp_close_ack_completed(NetStack& stack, size_t connection_index) {
    NetDispatchResult result{};
    if (connection_index >= tcp_endpoint::MAX_TCP_CONNECTIONS) {
        emit_drop(result);
        return result;
    }

    tcp_endpoint::TcpConnectionSlot& slot = stack.tcp_endpoint.slots[connection_index];
    if (!slot.in_use ||
        slot.lifecycle.state != tcp_lifecycle::SlotState::TimeWait ||
        !tcp_endpoint::tcp_endpoint_slot_close_ack_pending(slot)) {
        emit_drop(result);
        return result;
    }

    tcp_endpoint::tcp_endpoint_note_close_ack_completed(slot);
    emit_tcp_lifecycle_action(
        result,
        NetActionKind::ObserveTransition,
        tcp_fsm::TcpActionKind::ObserveTransition,
        slot.connection.state,
        slot.connection.state,
        connection_index
    );
    if (tcp_endpoint::tcp_endpoint_slot_can_release(slot) &&
        tcp_endpoint::tcp_endpoint_release_connection(
            stack.tcp_endpoint,
            connection_index,
            tcp_endpoint::TcpReleaseReason::FinalTxComplete
        )) {
        emit_tcp_lifecycle_action(
            result,
            NetActionKind::TcpConnectionReleased,
            tcp_fsm::TcpActionKind::CloseConnection,
            tcp_fsm::TcpConnectionState::Closed,
            tcp_fsm::TcpConnectionState::Closed,
            connection_index,
            tcp_endpoint::TcpReleaseReason::FinalTxComplete
        );
    }
    return result;
}

NetDispatchResult net_tcp_abort_connection(
    NetStack& stack,
    size_t connection_index,
    tcp_endpoint::TcpReleaseReason reason
) {
    NetDispatchResult result{};
    if (connection_index >= tcp_endpoint::MAX_TCP_CONNECTIONS) {
        emit_drop(result);
        return result;
    }

    if (tcp_endpoint::tcp_endpoint_release_connection(stack.tcp_endpoint, connection_index, reason)) {
        emit_tcp_lifecycle_action(
            result,
            NetActionKind::TcpConnectionReleased,
            tcp_fsm::TcpActionKind::CloseConnection,
            tcp_fsm::TcpConnectionState::Closed,
            tcp_fsm::TcpConnectionState::Closed,
            connection_index,
            reason
        );
        return result;
    }

    emit_drop(result);
    return result;
}

NetDispatchResult net_tcp_tick(NetStack& stack) {
    NetDispatchResult result{};
    for (size_t i = 0; i < tcp_endpoint::MAX_TCP_CONNECTIONS; ++i) {
        tcp_endpoint::TcpConnectionSlot& slot = stack.tcp_endpoint.slots[i];
        if (!slot.in_use) {
            continue;
        }
        if (slot.lifecycle.state == tcp_lifecycle::SlotState::Free) {
            // Invariant repair only: this slot is already protocol-Free. Normal
            // close readiness must flow through tcp_release_lifecycle before this.
            stack.tcp_endpoint.slots[i] = tcp_endpoint::TcpConnectionSlot{};
            emit_tcp_lifecycle_action(
                result,
                NetActionKind::TcpConnectionReleased,
                tcp_fsm::TcpActionKind::CloseConnection,
                tcp_fsm::TcpConnectionState::Closed,
                tcp_fsm::TcpConnectionState::Closed,
                i,
                tcp_endpoint::TcpReleaseReason::ClosedInvariant
            );
            continue;
        }
        ++slot.age_ticks;
        if (slot.lifecycle.state == tcp_lifecycle::SlotState::SynReceived &&
            slot.age_ticks - slot.last_activity_tick >= 200) {
            if (tcp_endpoint::tcp_endpoint_release_connection(
                    stack.tcp_endpoint,
                    i,
                    tcp_endpoint::TcpReleaseReason::SynReceivedTimeout
                )) {
                emit_tcp_lifecycle_action(
                    result,
                    NetActionKind::TcpConnectionReleased,
                    tcp_fsm::TcpActionKind::CloseConnection,
                    tcp_fsm::TcpConnectionState::SynReceived,
                    tcp_fsm::TcpConnectionState::Closed,
                    i,
                    tcp_endpoint::TcpReleaseReason::SynReceivedTimeout
                );
            }
        }
    }
    return result;
}

} // namespace net_dispatch
