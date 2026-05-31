#include "udp_endpoint.hpp"

namespace udp_endpoint {

namespace {

size_t find_listener(const UdpEndpoint& endpoint, uint16_t local_port) {
    for (size_t i = 0; i < MAX_UDP_LISTENERS; ++i) {
        if (endpoint.listeners[i].in_use && endpoint.listeners[i].local_port == local_port) {
            return i;
        }
    }
    return UDP_NO_LISTENER_INDEX;
}

size_t find_free_listener(const UdpEndpoint& endpoint) {
    for (size_t i = 0; i < MAX_UDP_LISTENERS; ++i) {
        if (!endpoint.listeners[i].in_use) {
            return i;
        }
    }
    return UDP_NO_LISTENER_INDEX;
}

UdpEndpointResult make_result(
    ReceiveResultKind kind,
    UdpEventKind event_kind,
    const ipv4_route::Ipv4PacketView& ipv4_packet,
    const udp::UdpDatagramView& udp_datagram,
    size_t listener_index
) {
    return UdpEndpointResult{
        .kind = kind,
        .events = {
            UdpEventIntent{
                .kind = event_kind,
                .local_ip = ipv4_packet.dst,
                .remote_ip = ipv4_packet.src,
                .local_port = udp_datagram.dst_port,
                .remote_port = udp_datagram.src_port,
                .listener_index = listener_index,
            },
        },
        .event_count = 1,
        .listener_index = listener_index,
    };
}

} // namespace

UdpEndpoint make_endpoint(ipv4_route::Ipv4Address local_ip) {
    return UdpEndpoint{
        .local_ip = local_ip,
        .listeners = {},
    };
}

bool udp_endpoint_listen(UdpEndpoint& endpoint, uint16_t local_port) {
    if (find_listener(endpoint, local_port) != UDP_NO_LISTENER_INDEX) {
        return true;
    }
    const size_t slot = find_free_listener(endpoint);
    if (slot == UDP_NO_LISTENER_INDEX) {
        return false;
    }
    endpoint.listeners[slot] = UdpListener{
        .in_use = true,
        .local_port = local_port,
    };
    return true;
}

UdpEndpointResult udp_endpoint_receive(
    const UdpEndpoint& endpoint,
    const ipv4_route::Ipv4PacketView& ipv4_packet,
    const udp::UdpDatagramView& udp_datagram
) {
    if (!ipv4_route::addr_eq(ipv4_packet.dst, endpoint.local_ip)) {
        return make_result(ReceiveResultKind::Drop, UdpEventKind::Drop, ipv4_packet, udp_datagram, UDP_NO_LISTENER_INDEX);
    }

    const size_t listener = find_listener(endpoint, udp_datagram.dst_port);
    if (listener == UDP_NO_LISTENER_INDEX) {
        return make_result(ReceiveResultKind::Drop, UdpEventKind::Drop, ipv4_packet, udp_datagram, UDP_NO_LISTENER_INDEX);
    }

    return make_result(ReceiveResultKind::Delivered, UdpEventKind::UdpReadable, ipv4_packet, udp_datagram, listener);
}

} // namespace udp_endpoint
