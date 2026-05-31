#pragma once

#include "ipv4_route.hpp"
#include "udp.hpp"

#include <stddef.h>
#include <stdint.h>

namespace udp_endpoint {

constexpr size_t MAX_UDP_LISTENERS = 4;
constexpr size_t MAX_UDP_EVENT_INTENTS = 1;
constexpr size_t UDP_NO_LISTENER_INDEX = static_cast<size_t>(-1);

struct UdpListener {
    bool in_use;
    uint16_t local_port;
};

struct UdpEndpoint {
    ipv4_route::Ipv4Address local_ip;
    UdpListener listeners[MAX_UDP_LISTENERS];
};

enum class ReceiveResultKind {
    Delivered,
    Drop,
};

enum class UdpEventKind {
    UdpReadable,
    Drop,
};

struct UdpEventIntent {
    UdpEventKind kind;
    ipv4_route::Ipv4Address local_ip;
    ipv4_route::Ipv4Address remote_ip;
    uint16_t local_port;
    uint16_t remote_port;
    size_t listener_index;
};

struct UdpEndpointResult {
    ReceiveResultKind kind;
    UdpEventIntent events[MAX_UDP_EVENT_INTENTS];
    size_t event_count;
    size_t listener_index;
};

UdpEndpoint make_endpoint(ipv4_route::Ipv4Address local_ip);

bool udp_endpoint_listen(UdpEndpoint& endpoint, uint16_t local_port);

UdpEndpointResult udp_endpoint_receive(
    const UdpEndpoint& endpoint,
    const ipv4_route::Ipv4PacketView& ipv4_packet,
    const udp::UdpDatagramView& udp_datagram
);

} // namespace udp_endpoint
