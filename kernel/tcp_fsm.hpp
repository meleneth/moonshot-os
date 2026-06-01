#pragma once

#include <stddef.h>
#include <stdint.h>

namespace tcp_fsm {

enum class TcpConnectionState {
    Closed,
    Listen,
    SynReceived,
    Established,
    CloseWait,
    LastAck,
    TimeWait,
};

struct TcpFlags {
    bool fin;
    bool syn;
    bool rst;
    bool psh;
    bool ack;
    bool urg;
};

struct TcpSeq {
    uint32_t value;
};

constexpr bool seq_eq(TcpSeq left, TcpSeq right) {
    return left.value == right.value;
}

constexpr TcpSeq seq_add(TcpSeq seq, uint32_t delta) {
    return TcpSeq{.value = seq.value + delta};
}

struct TcpSegmentView {
    uint16_t src_port;
    uint16_t dst_port;
    TcpSeq seq;
    TcpSeq ack;
    TcpFlags flags;
    uint16_t window;
    const uint8_t* payload;
    uint64_t payload_length;
};

struct TcpConnection {
    TcpConnectionState state;
    uint16_t local_port;
    uint16_t remote_port;
    TcpSeq local_seq;
    TcpSeq remote_seq_next;
    uint64_t trace_id;
};

enum class TcpActionKind {
    SendSynAck,
    SendAck,
    SendCloseAck,
    PublishAccepted,
    PublishReadable,
    PublishClosedByPeer,
    CloseConnection,
    Drop,
    Reset,
    ObserveTransition,
};

struct TcpAction {
    TcpActionKind kind;
    TcpConnectionState from;
    TcpConnectionState to;
};

constexpr size_t MAX_TCP_ACTIONS = 6;

struct TcpStepResult {
    TcpAction actions[MAX_TCP_ACTIONS];
    size_t action_count;
};

TcpStepResult tcp_step(TcpConnection& conn, const TcpSegmentView& seg);
TcpStepResult tcp_close_after_send(TcpConnection& conn);
TcpStepResult tcp_complete_close_after_tx(TcpConnection& conn);

} // namespace tcp_fsm
