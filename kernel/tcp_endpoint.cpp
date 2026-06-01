#include "tcp_endpoint.hpp"

namespace tcp_endpoint {

namespace {

constexpr size_t NO_CONNECTION_INDEX = static_cast<size_t>(-1);
constexpr uint64_t TCP_SYN_RECEIVED_TIMEOUT_TICKS = 200;
constexpr uint8_t IPV4_VERSION_IHL = 0x45;
constexpr uint8_t IPV4_DEFAULT_TTL = 64;
constexpr uint8_t TCP_HEADER_SIZE = 20;
constexpr uint16_t IPV4_MAX_TOTAL_LENGTH = 65535;

void write_be16(uint8_t* dest, uint16_t value) {
    dest[0] = static_cast<uint8_t>(value >> 8);
    dest[1] = static_cast<uint8_t>(value);
}

void write_be32(uint8_t* dest, uint32_t value) {
    dest[0] = static_cast<uint8_t>(value >> 24);
    dest[1] = static_cast<uint8_t>(value >> 16);
    dest[2] = static_cast<uint8_t>(value >> 8);
    dest[3] = static_cast<uint8_t>(value);
}

uint8_t encode_tcp_flags(tcp_fsm::TcpFlags flags) {
    uint8_t bits = 0;
    if (flags.fin) bits |= 0x01;
    if (flags.syn) bits |= 0x02;
    if (flags.rst) bits |= 0x04;
    if (flags.psh) bits |= 0x08;
    if (flags.ack) bits |= 0x10;
    if (flags.urg) bits |= 0x20;
    return bits;
}

uint32_t fold_checksum_word(uint32_t sum, uint16_t word) {
    sum += word;
    return (sum & 0xffffu) + (sum >> 16);
}

uint32_t checksum_bytes_sum(uint32_t sum, const uint8_t* bytes, uint64_t size) {
    uint64_t i = 0;
    while (i + 1 < size) {
        sum = fold_checksum_word(sum, static_cast<uint16_t>((static_cast<uint16_t>(bytes[i]) << 8) | bytes[i + 1]));
        i += 2;
    }
    if (i < size) {
        sum = fold_checksum_word(sum, static_cast<uint16_t>(static_cast<uint16_t>(bytes[i]) << 8));
    }
    return sum;
}

uint16_t finish_checksum(uint32_t sum) {
    while ((sum >> 16) != 0) {
        sum = (sum & 0xffffu) + (sum >> 16);
    }
    return static_cast<uint16_t>(~sum);
}

uint16_t ipv4_header_checksum(const uint8_t* header) {
    return finish_checksum(checksum_bytes_sum(0, header, ipv4_route::IPV4_MIN_HEADER_SIZE));
}

uint16_t tcp_checksum(const TcpOutboundIntent& intent, const uint8_t* tcp_bytes, uint16_t tcp_length) {
    uint32_t sum = 0;
    sum = fold_checksum_word(sum, static_cast<uint16_t>(intent.local_ip.value >> 16));
    sum = fold_checksum_word(sum, static_cast<uint16_t>(intent.local_ip.value));
    sum = fold_checksum_word(sum, static_cast<uint16_t>(intent.remote_ip.value >> 16));
    sum = fold_checksum_word(sum, static_cast<uint16_t>(intent.remote_ip.value));
    sum = fold_checksum_word(sum, ipv4_route::IPV4_PROTOCOL_TCP);
    sum = fold_checksum_word(sum, tcp_length);
    sum = checksum_bytes_sum(sum, tcp_bytes, tcp_length);
    return finish_checksum(sum);
}

bool tuple_matches(
    const TcpConnectionSlot& slot,
    ipv4_route::Ipv4Address local_ip,
    uint16_t local_port,
    ipv4_route::Ipv4Address remote_ip,
    uint16_t remote_port
) {
    return slot.in_use &&
           slot.lifecycle.state != tcp_lifecycle::SlotState::Free &&
           slot.lifecycle.state != tcp_lifecycle::SlotState::Releasing &&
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
        const TcpConnectionSlot& slot = endpoint.slots[i];
        if (!slot.in_use && slot.lifecycle.state == tcp_lifecycle::SlotState::Free) {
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
    case tcp_fsm::TcpActionKind::SendCloseAck:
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
           kind == tcp_fsm::TcpActionKind::SendCloseAck ||
           kind == tcp_fsm::TcpActionKind::Reset;
}

bool is_event_action(tcp_fsm::TcpActionKind kind) {
    return kind == tcp_fsm::TcpActionKind::PublishAccepted ||
           kind == tcp_fsm::TcpActionKind::PublishReadable ||
           kind == tcp_fsm::TcpActionKind::PublishClosedByPeer ||
           kind == tcp_fsm::TcpActionKind::CloseConnection ||
           kind == tcp_fsm::TcpActionKind::ObserveTransition;
}

bool has_action(const tcp_fsm::TcpStepResult& step, tcp_fsm::TcpActionKind kind) {
    for (size_t i = 0; i < step.action_count; ++i) {
        if (step.actions[i].kind == kind) {
            return true;
        }
    }
    return false;
}

uint32_t segment_sequence_length(const tcp_fsm::TcpSegmentView& tcp) {
    uint32_t length = 0;
    if (tcp.payload_length <= UINT32_MAX) {
        length = static_cast<uint32_t>(tcp.payload_length);
    }
    if (tcp.flags.syn) {
        ++length;
    }
    if (tcp.flags.fin) {
        ++length;
    }
    return length;
}

void emit_unmatched_reset(
    TcpEndpointResult& result,
    const ipv4_route::Ipv4PacketView& packet,
    const tcp_fsm::TcpSegmentView& tcp
) {
    if (tcp.flags.rst) {
        return;
    }

    tcp_fsm::TcpFlags flags{.fin = false, .syn = false, .rst = true, .psh = false, .ack = false, .urg = false};
    tcp_fsm::TcpSeq seq{.value = 0};
    tcp_fsm::TcpSeq ack{.value = 0};
    if (tcp.flags.ack) {
        seq = tcp.ack;
    } else {
        flags.ack = true;
        ack = tcp_fsm::seq_add(tcp.seq, segment_sequence_length(tcp));
    }

    emit_outbound(
        result,
        TcpOutboundIntent{
            .kind = tcp_fsm::TcpActionKind::Reset,
            .connection_index = NO_CONNECTION_INDEX,
            .local_ip = packet.dst,
            .remote_ip = packet.src,
            .local_port = tcp.dst_port,
            .remote_port = tcp.src_port,
            .seq = seq,
            .ack = ack,
            .flags = flags,
            .window = 0,
            .payload = nullptr,
            .payload_length = 0,
        }
    );
}

template <class Event>
void apply_lifecycle_event(TcpConnectionSlot& slot, Event event) {
    const tcp_lifecycle::Transition transition = tcp_lifecycle::process(
        slot.lifecycle,
        event
    );
    if (transition.valid) {
        slot.connection.state = tcp_lifecycle::tcp_state_for(slot.lifecycle.state);
    }
}

void apply_lifecycle_transition(TcpConnectionSlot& slot, const tcp_fsm::TcpAction& action) {
    if (action.kind == tcp_fsm::TcpActionKind::CloseConnection) {
        return;
    }
    if (action.kind != tcp_fsm::TcpActionKind::ObserveTransition) {
        return;
    }
    if (action.from == tcp_fsm::TcpConnectionState::Listen &&
        action.to == tcp_fsm::TcpConnectionState::SynReceived) {
        apply_lifecycle_event(slot, tcp_lifecycle::events::AcceptSyn{});
        return;
    }
    if (action.from == tcp_fsm::TcpConnectionState::SynReceived &&
        action.to == tcp_fsm::TcpConnectionState::Established) {
        apply_lifecycle_event(slot, tcp_lifecycle::events::HandshakeComplete{});
        return;
    }
    if (action.from == tcp_fsm::TcpConnectionState::Established &&
        action.to == tcp_fsm::TcpConnectionState::CloseWait) {
        apply_lifecycle_event(slot, tcp_lifecycle::events::PeerFinReceived{});
        tcp_endpoint_note_peer_fin_received(slot);
        return;
    }
    if ((action.from == tcp_fsm::TcpConnectionState::Established &&
         action.to == tcp_fsm::TcpConnectionState::TimeWait) ||
        (action.from == tcp_fsm::TcpConnectionState::CloseWait &&
         action.to == tcp_fsm::TcpConnectionState::LastAck)) {
        apply_lifecycle_event(slot, tcp_lifecycle::events::FinalTxQueued{});
        return;
    }
    apply_lifecycle_event(slot, tcp_lifecycle::events::ReleaseRequested{});
}

TcpOutboundIntent make_outbound_intent(
    const TcpConnectionSlot& slot,
    tcp_fsm::TcpActionKind kind,
    size_t connection_index
) {
    tcp_fsm::TcpSeq seq = slot.connection.local_seq;
    if (kind == tcp_fsm::TcpActionKind::SendSynAck) {
        seq = tcp_fsm::TcpSeq{.value = slot.connection.local_seq.value - 1};
    }

    return TcpOutboundIntent{
        .kind = kind,
        .connection_index = connection_index,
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
    TcpConnectionSlot& slot,
    const tcp_fsm::TcpStepResult& step,
    size_t connection_index
) {
    for (size_t i = 0; i < step.action_count; ++i) {
        const tcp_fsm::TcpAction& action = step.actions[i];
        slot.last_event = action.kind;
        apply_lifecycle_transition(slot, action);
        if (is_outbound_action(action.kind)) {
            emit_outbound(result, make_outbound_intent(slot, action.kind, connection_index));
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
        .allocated_connection = false,
        .released_connection = false,
        .release_reason = tcp_lifecycle::ReleaseReason::FinalTxComplete,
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

tcp_release_lifecycle::Transition tcp_endpoint_note_final_tx_queued(TcpConnectionSlot& slot) {
    return tcp_release_lifecycle::on_final_tx_queued(slot.release_lifecycle);
}

tcp_release_lifecycle::Transition tcp_endpoint_note_final_tx_completed(TcpConnectionSlot& slot) {
    return tcp_release_lifecycle::on_final_tx_completed(slot.release_lifecycle);
}

tcp_release_lifecycle::Transition tcp_endpoint_note_peer_fin_received(TcpConnectionSlot& slot) {
    return tcp_release_lifecycle::on_peer_fin_received(slot.release_lifecycle);
}

tcp_release_lifecycle::Transition tcp_endpoint_note_peer_final_ack_received(TcpConnectionSlot& slot) {
    return tcp_release_lifecycle::on_peer_final_ack_received(slot.release_lifecycle);
}

tcp_release_lifecycle::Transition tcp_endpoint_note_close_ack_queued(TcpConnectionSlot& slot) {
    return tcp_release_lifecycle::on_close_ack_queued(slot.release_lifecycle);
}

tcp_release_lifecycle::Transition tcp_endpoint_note_close_ack_completed(TcpConnectionSlot& slot) {
    return tcp_release_lifecycle::on_close_ack_completed(slot.release_lifecycle);
}

bool tcp_endpoint_slot_can_release(TcpConnectionSlot& slot) {
    return tcp_release_lifecycle::can_release(slot.release_lifecycle);
}

bool tcp_endpoint_slot_can_queue_close_ack(const TcpConnectionSlot& slot) {
    return tcp_release_lifecycle::can_queue_close_ack(slot.release_lifecycle);
}

bool tcp_endpoint_slot_close_ack_pending(const TcpConnectionSlot& slot) {
    return tcp_release_lifecycle::close_ack_tx_pending(slot.release_lifecycle);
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
        TcpConnectionSlot& slot = endpoint.slots[existing];
        slot.last_activity_tick = slot.age_ticks;
        const bool closing_state =
            slot.connection.state == tcp_fsm::TcpConnectionState::LastAck ||
            slot.connection.state == tcp_fsm::TcpConnectionState::TimeWait;
        const bool peer_acked_our_fin =
            closing_state && tcp.flags.ack && tcp_fsm::seq_eq(tcp.ack, slot.connection.local_seq);
        const tcp_fsm::TcpStepResult step = tcp_fsm::tcp_step(slot.connection, tcp);
        translate_actions(result, slot, step, existing);
        if (has_action(step, tcp_fsm::TcpActionKind::Reset)) {
            if (tcp_endpoint_release_connection(endpoint, existing, TcpReleaseReason::ResetReceived)) {
                result.released_connection = true;
                result.release_reason = TcpReleaseReason::ResetReceived;
            }
        }
        if (peer_acked_our_fin) {
            if (slot.lifecycle.state == tcp_lifecycle::SlotState::LastAck) {
                tcp_endpoint_note_peer_final_ack_received(slot);
            }
        }
        if (has_action(step, tcp_fsm::TcpActionKind::SendCloseAck)) {
            tcp_endpoint_note_peer_fin_received(slot);
        }
        if (has_action(step, tcp_fsm::TcpActionKind::CloseConnection) &&
            tcp_endpoint_slot_can_release(slot)) {
            if (tcp_endpoint_release_connection(endpoint, existing, TcpReleaseReason::FinalTxComplete)) {
                result.released_connection = true;
                result.release_reason = TcpReleaseReason::FinalTxComplete;
            }
        }
        return result;
    }

    if (tcp.dst_port != endpoint.listen_port || !tcp.flags.syn) {
        TcpEndpointResult result = drop_result(ReceiveResultKind::Drop);
        if (tcp.dst_port == endpoint.listen_port) {
            emit_unmatched_reset(result, packet, tcp);
        }
        return result;
    }

    const size_t slot_index = find_free_slot(endpoint);
    if (slot_index == NO_CONNECTION_INDEX) {
        return drop_result(ReceiveResultKind::NoCapacity);
    }

    endpoint.slots[slot_index] = TcpConnectionSlot{
        .in_use = true,
        .lifecycle = {},
        .release_lifecycle = {},
        .age_ticks = 0,
        .last_activity_tick = 0,
        .last_event = tcp_fsm::TcpActionKind::Drop,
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
    result.allocated_connection = true;
    const tcp_fsm::TcpStepResult step = tcp_fsm::tcp_step(endpoint.slots[slot_index].connection, tcp);
    translate_actions(result, endpoint.slots[slot_index], step, slot_index);
    return result;
}

bool tcp_endpoint_release_connection(TcpEndpoint& endpoint, size_t connection_index) {
    return tcp_endpoint_release_connection(endpoint, connection_index, TcpReleaseReason::FinalTxComplete);
}

bool tcp_endpoint_release_connection(TcpEndpoint& endpoint, size_t connection_index, TcpReleaseReason reason) {
    if (connection_index >= MAX_TCP_CONNECTIONS || !endpoint.slots[connection_index].in_use) {
        return false;
    }
    TcpConnectionSlot& slot = endpoint.slots[connection_index];
    if (reason == TcpReleaseReason::ResetReceived || reason == TcpReleaseReason::TxAbort) {
        tcp_release_lifecycle::on_reset_or_failure(slot.release_lifecycle);
    } else if (reason == TcpReleaseReason::SynReceivedTimeout) {
        tcp_release_lifecycle::on_timeout_expired(slot.release_lifecycle);
    } else if (reason == TcpReleaseReason::FinalTxComplete) {
        if (!tcp_endpoint_slot_can_release(slot)) {
            return false;
        }
        tcp_release_lifecycle::on_release_requested(slot.release_lifecycle);
    } else {
        return false;
    }
    if (!tcp_release_lifecycle::can_release(slot.release_lifecycle)) {
        return false;
    }
    if (slot.lifecycle.state != tcp_lifecycle::SlotState::Releasing) {
        tcp_lifecycle::Transition transition{};
        if (reason == TcpReleaseReason::ResetReceived) {
            transition = tcp_lifecycle::process(slot.lifecycle, tcp_lifecycle::events::PeerRstReceived{});
        } else if (reason == TcpReleaseReason::SynReceivedTimeout) {
            transition = tcp_lifecycle::process(slot.lifecycle, tcp_lifecycle::events::TimeoutExpired{});
        } else if (reason == TcpReleaseReason::TxAbort) {
            transition = tcp_lifecycle::process(slot.lifecycle, tcp_lifecycle::events::FinalTxFailed{});
        } else {
            transition = tcp_lifecycle::process(
                slot.lifecycle,
                tcp_lifecycle::events::ReleaseRequested{.release_reason = reason}
            );
        }
        if (!transition.valid || slot.lifecycle.state != tcp_lifecycle::SlotState::Releasing) {
            return false;
        }
    }
    const tcp_lifecycle::Transition released =
        tcp_lifecycle::process(slot.lifecycle, tcp_lifecycle::events::ReleaseCompleted{});
    if (!released.valid) {
        return false;
    }
    endpoint.slots[connection_index] = TcpConnectionSlot{};
    return true;
}

size_t tcp_endpoint_active_connection_count(const TcpEndpoint& endpoint) {
    size_t count = 0;
    for (size_t i = 0; i < MAX_TCP_CONNECTIONS; ++i) {
        const TcpConnectionSlot& slot = endpoint.slots[i];
        if (slot.in_use && slot.lifecycle.state != tcp_lifecycle::SlotState::Free) {
            ++count;
        }
    }
    return count;
}

size_t tcp_endpoint_tick(TcpEndpoint& endpoint) {
    size_t released = 0;
    for (size_t i = 0; i < MAX_TCP_CONNECTIONS; ++i) {
        TcpConnectionSlot& slot = endpoint.slots[i];
        if (!slot.in_use) {
            continue;
        }
        if (slot.lifecycle.state == tcp_lifecycle::SlotState::Free) {
            // Invariant repair only: protocol state is already Free, so there is
            // no close/release sequence left for tcp_release_lifecycle to decide.
            endpoint.slots[i] = TcpConnectionSlot{};
            ++released;
            continue;
        }
        ++slot.age_ticks;
        if (slot.lifecycle.state == tcp_lifecycle::SlotState::SynReceived &&
            slot.age_ticks - slot.last_activity_tick >= TCP_SYN_RECEIVED_TIMEOUT_TICKS) {
            if (tcp_endpoint_release_connection(endpoint, i, TcpReleaseReason::SynReceivedTimeout)) {
                ++released;
            }
        }
    }
    return released;
}

PacketBuildOutput build_ipv4_tcp_packet(
    const TcpOutboundIntent& intent,
    uint8_t* dest,
    uint64_t capacity
) {
    if (dest == nullptr) {
        return PacketBuildOutput{.result = PacketBuildResult::NullOutput, .size = 0};
    }
    if (intent.payload_length != 0 && intent.payload == nullptr) {
        return PacketBuildOutput{.result = PacketBuildResult::InvalidPayload, .size = 0};
    }
    if (intent.payload_length > IPV4_MAX_TOTAL_LENGTH - IPV4_TCP_HEADER_SIZE) {
        return PacketBuildOutput{.result = PacketBuildResult::PacketTooLarge, .size = 0};
    }

    const uint16_t tcp_length = static_cast<uint16_t>(TCP_HEADER_SIZE + intent.payload_length);
    const uint16_t total_length = static_cast<uint16_t>(ipv4_route::IPV4_MIN_HEADER_SIZE + tcp_length);
    if (capacity < total_length) {
        return PacketBuildOutput{.result = PacketBuildResult::BufferTooSmall, .size = total_length};
    }

    for (uint64_t i = 0; i < total_length; ++i) {
        dest[i] = 0;
    }

    dest[0] = IPV4_VERSION_IHL;
    dest[1] = 0;
    write_be16(dest + 2, total_length);
    write_be16(dest + 4, 0);
    write_be16(dest + 6, 0);
    dest[8] = IPV4_DEFAULT_TTL;
    dest[9] = ipv4_route::IPV4_PROTOCOL_TCP;
    write_be16(dest + 10, 0);
    write_be32(dest + 12, intent.local_ip.value);
    write_be32(dest + 16, intent.remote_ip.value);
    write_be16(dest + 10, ipv4_header_checksum(dest));

    uint8_t* tcp = dest + ipv4_route::IPV4_MIN_HEADER_SIZE;
    write_be16(tcp, intent.local_port);
    write_be16(tcp + 2, intent.remote_port);
    write_be32(tcp + 4, intent.seq.value);
    write_be32(tcp + 8, intent.ack.value);
    tcp[12] = static_cast<uint8_t>((TCP_HEADER_SIZE / 4) << 4);
    tcp[13] = encode_tcp_flags(intent.flags);
    write_be16(tcp + 14, intent.window);
    write_be16(tcp + 16, 0);
    write_be16(tcp + 18, 0);

    for (uint64_t i = 0; i < intent.payload_length; ++i) {
        tcp[TCP_HEADER_SIZE + i] = intent.payload[i];
    }

    write_be16(tcp + 16, tcp_checksum(intent, tcp, tcp_length));

    return PacketBuildOutput{.result = PacketBuildResult::Ok, .size = total_length};
}

} // namespace tcp_endpoint
