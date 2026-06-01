#include "tcp_fsm.hpp"

namespace tcp_fsm {

namespace {

constexpr TcpSeq DEFAULT_LOCAL_INITIAL_SEQ{.value = 0x1000};

void emit(TcpStepResult& result, TcpActionKind kind) {
    if (result.action_count >= MAX_TCP_ACTIONS) {
        return;
    }
    result.actions[result.action_count] = TcpAction{
        .kind = kind,
        .from = TcpConnectionState::Closed,
        .to = TcpConnectionState::Closed,
    };
    ++result.action_count;
}

void emit_transition(TcpStepResult& result, TcpConnectionState from, TcpConnectionState to) {
    if (result.action_count >= MAX_TCP_ACTIONS) {
        return;
    }
    result.actions[result.action_count] = TcpAction{
        .kind = TcpActionKind::ObserveTransition,
        .from = from,
        .to = to,
    };
    ++result.action_count;
}

void transition_to(TcpStepResult& result, TcpConnection& conn, TcpConnectionState to) {
    const TcpConnectionState from = conn.state;
    conn.state = to;
    emit_transition(result, from, to);
}

bool has_payload(const TcpSegmentView& seg) {
    return seg.payload_length != 0;
}

bool valid_payload_shape(const TcpSegmentView& seg) {
    return seg.payload_length == 0 || seg.payload != nullptr;
}

bool payload_length_fits_seq(const TcpSegmentView& seg) {
    return seg.payload_length <= UINT32_MAX;
}

TcpStepResult step_listen(TcpConnection& conn, const TcpSegmentView& seg) {
    TcpStepResult result{};
    if (!seg.flags.syn || seg.flags.ack || seg.flags.rst || !valid_payload_shape(seg) || !payload_length_fits_seq(seg)) {
        emit(result, TcpActionKind::Drop);
        return result;
    }

    conn.remote_port = seg.src_port;
    conn.remote_seq_next = seq_add(seg.seq, 1);
    if (seq_eq(conn.local_seq, TcpSeq{.value = 0})) {
        conn.local_seq = DEFAULT_LOCAL_INITIAL_SEQ;
    }
    conn.local_seq = seq_add(conn.local_seq, 1);

    emit(result, TcpActionKind::SendSynAck);
    transition_to(result, conn, TcpConnectionState::SynReceived);
    return result;
}

TcpStepResult step_syn_received(TcpConnection& conn, const TcpSegmentView& seg) {
    TcpStepResult result{};
    if (seg.flags.rst) {
        emit(result, TcpActionKind::Reset);
        return result;
    }
    if (!seg.flags.ack || !seq_eq(seg.ack, conn.local_seq) || !valid_payload_shape(seg) || !payload_length_fits_seq(seg)) {
        emit(result, TcpActionKind::Drop);
        return result;
    }

    emit(result, TcpActionKind::PublishAccepted);
    transition_to(result, conn, TcpConnectionState::Established);
    return result;
}

TcpStepResult step_established(TcpConnection& conn, const TcpSegmentView& seg) {
    TcpStepResult result{};
    if (seg.flags.rst) {
        emit(result, TcpActionKind::Reset);
        return result;
    }
    if (!valid_payload_shape(seg) || !payload_length_fits_seq(seg)) {
        emit(result, TcpActionKind::Drop);
        return result;
    }

    bool progressed = false;
    if (has_payload(seg)) {
        if (!seq_eq(seg.seq, conn.remote_seq_next)) {
            emit(result, TcpActionKind::Drop);
            return result;
        }
        conn.remote_seq_next = seq_add(conn.remote_seq_next, static_cast<uint32_t>(seg.payload_length));
        emit(result, TcpActionKind::PublishReadable);
        emit(result, TcpActionKind::SendAck);
        progressed = true;
    }

    if (seg.flags.fin) {
        const TcpSeq fin_seq = has_payload(seg) ? conn.remote_seq_next : seg.seq;
        if (!seq_eq(fin_seq, conn.remote_seq_next)) {
            emit(result, TcpActionKind::Drop);
            return result;
        }
        conn.remote_seq_next = seq_add(conn.remote_seq_next, 1);
        emit(result, TcpActionKind::SendAck);
        emit(result, TcpActionKind::PublishClosedByPeer);
        transition_to(result, conn, TcpConnectionState::CloseWait);
        return result;
    }

    if (!progressed) {
        emit(result, TcpActionKind::Drop);
    }
    return result;
}

TcpStepResult step_close_wait(TcpConnection& conn, const TcpSegmentView& seg) {
    TcpStepResult result{};
    if (seg.flags.fin && seq_eq(seg.seq, seq_add(conn.remote_seq_next, UINT32_MAX))) {
        emit(result, TcpActionKind::SendAck);
        return result;
    }

    emit(result, TcpActionKind::Drop);
    return result;
}

TcpStepResult step_time_wait(TcpConnection& conn, const TcpSegmentView& seg) {
    TcpStepResult result{};
    if (seg.flags.rst) {
        emit(result, TcpActionKind::Reset);
        return result;
    }
    if (!valid_payload_shape(seg) || !payload_length_fits_seq(seg) || has_payload(seg) || seg.flags.syn) {
        emit(result, TcpActionKind::Drop);
        return result;
    }
    if (seg.flags.fin) {
        const TcpSeq fin_seq = seg.seq;
        if (!seq_eq(fin_seq, conn.remote_seq_next)) {
            emit(result, TcpActionKind::Drop);
            return result;
        }
        conn.remote_seq_next = seq_add(conn.remote_seq_next, 1);
        emit(result, TcpActionKind::SendCloseAck);
        emit(result, TcpActionKind::CloseConnection);
        return result;
    }
    if (seg.flags.ack) {
        emit(result, TcpActionKind::Drop);
        return result;
    }

    emit(result, TcpActionKind::Drop);
    return result;
}

TcpStepResult step_last_ack(TcpConnection&, const TcpSegmentView& seg) {
    TcpStepResult result{};
    if (seg.flags.rst) {
        emit(result, TcpActionKind::Reset);
        return result;
    }
    if (seg.flags.ack && !seg.flags.syn && !has_payload(seg)) {
        emit(result, TcpActionKind::CloseConnection);
        return result;
    }
    emit(result, TcpActionKind::Drop);
    return result;
}

} // namespace

TcpStepResult tcp_step(TcpConnection& conn, const TcpSegmentView& seg) {
    // Deliberately not implemented yet: retransmission timers, SYN cookies,
    // TIME_WAIT handling, window management, out-of-order queues, full RST
    // handling, checksum validation, MSS/options, and congestion control.
    switch (conn.state) {
    case TcpConnectionState::Listen:
        return step_listen(conn, seg);
    case TcpConnectionState::SynReceived:
        return step_syn_received(conn, seg);
    case TcpConnectionState::Established:
        return step_established(conn, seg);
    case TcpConnectionState::CloseWait:
        return step_close_wait(conn, seg);
    case TcpConnectionState::TimeWait:
        return step_time_wait(conn, seg);
    case TcpConnectionState::LastAck:
        return step_last_ack(conn, seg);
    case TcpConnectionState::Closed:
        break;
    }

    TcpStepResult result{};
    emit(result, TcpActionKind::Drop);
    return result;
}

TcpStepResult tcp_close_after_send(TcpConnection& conn) {
    TcpStepResult result{};
    switch (conn.state) {
    case TcpConnectionState::Established:
        // TODO: add FIN_WAIT states and drive TIME_WAIT from peer ACK/FIN.
        transition_to(result, conn, TcpConnectionState::TimeWait);
        return result;
    case TcpConnectionState::CloseWait:
        // TODO: wait for the peer ACK in LAST_ACK once retransmission timers exist.
        transition_to(result, conn, TcpConnectionState::LastAck);
        return result;
    case TcpConnectionState::Closed:
    case TcpConnectionState::Listen:
    case TcpConnectionState::SynReceived:
    case TcpConnectionState::LastAck:
    case TcpConnectionState::TimeWait:
        break;
    }

    emit(result, TcpActionKind::Drop);
    return result;
}

TcpStepResult tcp_complete_close_after_tx(TcpConnection& conn) {
    TcpStepResult result{};
    switch (conn.state) {
    case TcpConnectionState::LastAck:
    case TcpConnectionState::TimeWait:
        // TODO: replace this deterministic shortcut with peer ACK, TIME_WAIT
        // timer, and retransmission handling.
        transition_to(result, conn, TcpConnectionState::Closed);
        emit(result, TcpActionKind::CloseConnection);
        return result;
    case TcpConnectionState::Closed:
    case TcpConnectionState::Listen:
    case TcpConnectionState::SynReceived:
    case TcpConnectionState::Established:
    case TcpConnectionState::CloseWait:
        break;
    }

    emit(result, TcpActionKind::Drop);
    return result;
}

} // namespace tcp_fsm
