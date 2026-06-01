#pragma once

#include "arp.hpp"
#include "ethernet.hpp"
#include "ipv4_route.hpp"
#include "tcp_endpoint.hpp"
#include "udp_endpoint.hpp"

#include <stddef.h>
#include <stdint.h>

namespace net_dispatch {

constexpr size_t MAX_NET_ACTIONS = 8;
constexpr size_t MAX_NET_FRAMES = 4;
constexpr uint32_t NET_FRAME_BUFFER_SIZE = 1536;
constexpr size_t NET_NO_FRAME_INDEX = static_cast<size_t>(-1);

struct NetStack {
    ethernet::EthernetMac local_mac;
    ipv4_route::Ipv4Address local_ip;
    arp::ArpCache arp_cache;
    tcp_endpoint::TcpEndpoint tcp_endpoint;
    udp_endpoint::UdpEndpoint udp_endpoint;
};

enum class NetActionKind {
    TransmitFrame,
    PublishTcpAccepted,
    PublishTcpReadable,
    PublishTcpClosedByPeer,
    PublishUdpReadable,
    ObserveTransition,
    TcpConnectionAllocated,
    TcpConnectionReleased,
    TcpNoCapacity,
    Drop,
};

struct NetAction {
    NetActionKind kind;
    size_t frame_index;
    uint32_t frame_size;
    tcp_fsm::TcpActionKind tcp_kind;
    tcp_fsm::TcpConnectionState from;
    tcp_fsm::TcpConnectionState to;
    size_t connection_index;
    size_t listener_index;
    const uint8_t* payload;
    uint64_t payload_length;
    tcp_endpoint::TcpReleaseReason release_reason;
};

struct NetFrame {
    uint8_t bytes[NET_FRAME_BUFFER_SIZE];
    uint32_t size;
};

struct RxBoundaryCounters {
    uint64_t ethernet_frames;
    uint64_t ethernet_parse_failures;
    uint64_t ipv4_packets;
    uint64_t ipv4_parse_failures;
    uint64_t tcp_segments;
    uint64_t tcp_parse_failures;
    uint64_t tcp_syn_segments;
    uint64_t tcp_non_syn_segments;
    uint64_t tcp_syn_delivered;
    uint64_t drops;
};

struct NetDispatchResult {
    NetAction actions[MAX_NET_ACTIONS];
    size_t action_count;
    NetFrame frames[MAX_NET_FRAMES];
    size_t frame_count;
    RxBoundaryCounters rx;
};

NetStack make_stack(
    ethernet::EthernetMac local_mac,
    ipv4_route::Ipv4Address local_ip,
    uint16_t tcp_listen_port
);

NetDispatchResult net_receive_ethernet_frame(
    NetStack& stack,
    const uint8_t* frame,
    uint32_t frame_size
);
void net_receive_ethernet_frame_into(
    NetStack& stack,
    const uint8_t* frame,
    uint32_t frame_size,
    NetDispatchResult& result
);

NetDispatchResult net_send_tcp_payload(
    NetStack& stack,
    size_t connection_index,
    const uint8_t* payload,
    uint32_t payload_length
);

NetDispatchResult net_send_tcp_payload_and_close(
    NetStack& stack,
    size_t connection_index,
    const uint8_t* payload,
    uint32_t payload_length
);

NetDispatchResult net_tcp_final_tx_submitted(
    NetStack& stack,
    size_t connection_index,
    uint32_t payload_length
);
NetDispatchResult net_tcp_final_tx_completed(NetStack& stack, size_t connection_index);
NetDispatchResult net_tcp_close_ack_submitted(NetStack& stack, size_t connection_index);
NetDispatchResult net_tcp_close_ack_completed(NetStack& stack, size_t connection_index);
NetDispatchResult net_tcp_abort_connection(
    NetStack& stack,
    size_t connection_index,
    tcp_endpoint::TcpReleaseReason reason
);
NetDispatchResult net_tcp_tick(NetStack& stack);

} // namespace net_dispatch
