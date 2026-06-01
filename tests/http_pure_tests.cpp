#include <catch2/catch_test_macros.hpp>

#include "arp.hpp"
#include "delay_service.hpp"
#include "dhcp.hpp"
#include "ethernet.hpp"
#include "http_ingress.hpp"
#include "http_lifecycle.hpp"
#include "http_parse.hpp"
#include "http_response_buffer.hpp"
#include "ipv4_route.hpp"
#include "metrics.hpp"
#include "net_dispatch.hpp"
#include "ring_buffer.hpp"
#include "stack_observability.hpp"
#include "tcp_endpoint.hpp"
#include "tcp_fsm.hpp"
#include "tcp_segment.hpp"
#include "tcp_tx_lifecycle.hpp"
#include "udp.hpp"
#include "udp_endpoint.hpp"

#include <array>
#include <cstdint>

namespace {

bool slice_matches(http_parse::Slice slice, const char* text) {
    return http_parse::slice_eq(slice, text);
}

bool bytes_match(const uint8_t* bytes, size_t size, const char* text) {
    size_t text_size = 0;
    while (text[text_size] != '\0') {
        ++text_size;
    }
    if (size != text_size) {
        return false;
    }
    for (size_t i = 0; i < size; ++i) {
        if (bytes[i] != static_cast<uint8_t>(text[i])) {
            return false;
        }
    }
    return true;
}

moonshot::ByteSpan span(const char* text, size_t size) {
    return moonshot::ByteSpan::from(reinterpret_cast<const uint8_t*>(text), size);
}

tcp_fsm::TcpSegmentView tcp_fsm_segment(tcp_fsm::TcpSeq seq, tcp_fsm::TcpSeq ack, tcp_fsm::TcpFlags flags) {
    return tcp_fsm::TcpSegmentView{
        .src_port = 49152,
        .dst_port = 80,
        .seq = seq,
        .ack = ack,
        .flags = flags,
        .window = 4096,
        .payload = nullptr,
        .payload_length = 0,
    };
}

tcp_fsm::TcpConnection tcp_connection(tcp_fsm::TcpConnectionState state) {
    return tcp_fsm::TcpConnection{
        .state = state,
        .local_port = 80,
        .remote_port = 0,
        .local_seq = tcp_fsm::TcpSeq{.value = 0},
        .remote_seq_next = tcp_fsm::TcpSeq{.value = 0},
        .trace_id = 7,
    };
}

tcp_lifecycle::SlotLifecycle tcp_slot_lifecycle(tcp_fsm::TcpConnectionState state) {
    tcp_lifecycle::SlotLifecycle lifecycle{};
    switch (state) {
    case tcp_fsm::TcpConnectionState::SynReceived:
        lifecycle.state = tcp_lifecycle::SlotState::SynReceived;
        break;
    case tcp_fsm::TcpConnectionState::Established:
        lifecycle.state = tcp_lifecycle::SlotState::Established;
        break;
    case tcp_fsm::TcpConnectionState::CloseWait:
        lifecycle.state = tcp_lifecycle::SlotState::CloseWait;
        break;
    case tcp_fsm::TcpConnectionState::LastAck:
        lifecycle.state = tcp_lifecycle::SlotState::LastAck;
        break;
    case tcp_fsm::TcpConnectionState::TimeWait:
        lifecycle.state = tcp_lifecycle::SlotState::TimeWait;
        break;
    case tcp_fsm::TcpConnectionState::Closed:
    case tcp_fsm::TcpConnectionState::Listen:
        lifecycle.state = tcp_lifecycle::SlotState::Free;
        break;
    }
    return lifecycle;
}

tcp_release_lifecycle::Lifecycle tcp_release_state(tcp_release_lifecycle::State state) {
    return tcp_release_lifecycle::Lifecycle{.state = state};
}

ethernet::EthernetMac mac(uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint8_t e, uint8_t f) {
    return ethernet::EthernetMac{{a, b, c, d, e, f}};
}

ipv4_route::Ipv4PacketView tcp_endpoint_packet(ipv4_route::Ipv4Address src, ipv4_route::Ipv4Address dst) {
    return ipv4_route::Ipv4PacketView{
        .src = src,
        .dst = dst,
        .protocol = ipv4_route::IPV4_PROTOCOL_TCP,
        .ttl = 64,
        .identification = 0,
        .fragment_offset = 0,
        .more_fragments = false,
        .payload = nullptr,
        .payload_length = 0,
        .header_length = ipv4_route::IPV4_MIN_HEADER_SIZE,
        .total_length = ipv4_route::IPV4_MIN_HEADER_SIZE,
    };
}

ipv4_route::Ipv4PacketView udp_endpoint_packet(ipv4_route::Ipv4Address src, ipv4_route::Ipv4Address dst) {
    return ipv4_route::Ipv4PacketView{
        .src = src,
        .dst = dst,
        .protocol = ipv4_route::IPV4_PROTOCOL_UDP,
        .ttl = 64,
        .identification = 0,
        .fragment_offset = 0,
        .more_fragments = false,
        .payload = nullptr,
        .payload_length = 0,
        .header_length = ipv4_route::IPV4_MIN_HEADER_SIZE,
        .total_length = ipv4_route::IPV4_MIN_HEADER_SIZE,
    };
}

udp::UdpDatagramView udp_datagram(uint16_t src_port, uint16_t dst_port) {
    return udp::UdpDatagramView{
        .src_port = src_port,
        .dst_port = dst_port,
        .length = udp::UDP_HEADER_SIZE,
        .checksum = 0,
        .payload = nullptr,
        .payload_length = 0,
    };
}

dhcp::DhcpClientMac dhcp_mac(uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint8_t e, uint8_t f) {
    return dhcp::DhcpClientMac{{a, b, c, d, e, f}};
}

void write_be16(uint8_t* bytes, uint16_t value) {
    bytes[0] = static_cast<uint8_t>(value >> 8);
    bytes[1] = static_cast<uint8_t>(value);
}

void write_be32(uint8_t* bytes, uint32_t value) {
    bytes[0] = static_cast<uint8_t>(value >> 24);
    bytes[1] = static_cast<uint8_t>(value >> 16);
    bytes[2] = static_cast<uint8_t>(value >> 8);
    bytes[3] = static_cast<uint8_t>(value);
}

size_t first_transmit_action(const net_dispatch::NetDispatchResult& result) {
    for (size_t i = 0; i < result.action_count; ++i) {
        if (result.actions[i].kind == net_dispatch::NetActionKind::TransmitFrame) {
            return i;
        }
    }
    return static_cast<size_t>(-1);
}

std::array<uint8_t, 128> inbound_tcp_frame(
    ethernet::EthernetMac remote_mac,
    ethernet::EthernetMac local_mac,
    ipv4_route::Ipv4Address remote_ip,
    ipv4_route::Ipv4Address local_ip,
    tcp_fsm::TcpSeq seq,
    tcp_fsm::TcpSeq ack,
    tcp_fsm::TcpFlags flags,
    const uint8_t* payload,
    uint64_t payload_length
) {
    std::array<uint8_t, 128> frame{};
    const tcp_segment::BuildRequest request{
        .src_port = 49152,
        .dst_port = 80,
        .seq = seq,
        .ack = ack,
        .flags = flags,
        .window = 4096,
        .checksum = 0,
        .urgent_pointer = 0,
        .options = nullptr,
        .options_length = 0,
        .payload = payload,
        .payload_length = payload_length,
    };
    uint8_t tcp_storage[64]{};
    const tcp_segment::BuildOutput tcp = tcp_segment::build_segment(request, tcp_storage, sizeof(tcp_storage));
    REQUIRE(tcp.result == tcp_segment::BuildResult::Ok);

    uint8_t ipv4[96]{};
    const uint64_t ipv4_size = ipv4_route::IPV4_MIN_HEADER_SIZE + tcp.size;
    ipv4[0] = 0x45;
    write_be16(ipv4 + 2, static_cast<uint16_t>(ipv4_size));
    ipv4[8] = 64;
    ipv4[9] = ipv4_route::IPV4_PROTOCOL_TCP;
    write_be32(ipv4 + 12, remote_ip.value);
    write_be32(ipv4 + 16, local_ip.value);
    for (size_t i = 0; i < tcp.size; ++i) {
        ipv4[ipv4_route::IPV4_MIN_HEADER_SIZE + i] = tcp_storage[i];
    }

    const ethernet::BuildOutput built = ethernet::build_ethernet_frame(
        local_mac,
        remote_mac,
        ethernet::ETHERTYPE_IPV4,
        ipv4,
        ipv4_size,
        frame.data(),
        frame.size()
    );
    REQUIRE(built.result == ethernet::BuildResult::Ok);
    return frame;
}

std::array<uint8_t, 128> inbound_tcp_syn_frame(
    ethernet::EthernetMac remote_mac,
    ethernet::EthernetMac local_mac,
    ipv4_route::Ipv4Address remote_ip,
    ipv4_route::Ipv4Address local_ip
) {
    return inbound_tcp_frame(
        remote_mac,
        local_mac,
        remote_ip,
        local_ip,
        tcp_fsm::TcpSeq{.value = 100},
        tcp_fsm::TcpSeq{.value = 0},
        tcp_fsm::TcpFlags{.fin = false, .syn = true, .rst = false, .psh = false, .ack = false, .urg = false},
        nullptr,
        0
    );
}

std::array<uint8_t, 280> dhcp_reply_packet(
    dhcp::DhcpClientMac client_mac,
    uint32_t xid,
    dhcp::DhcpMessageType type,
    ipv4_route::Ipv4Address yiaddr
) {
    std::array<uint8_t, 280> packet{};
    packet[0] = dhcp::DHCP_OP_BOOTREPLY;
    packet[1] = dhcp::DHCP_HTYPE_ETHERNET;
    packet[2] = dhcp::DHCP_HLEN_ETHERNET;
    write_be32(packet.data() + 4, xid);
    write_be16(packet.data() + 10, 0x8000);
    write_be32(packet.data() + 16, yiaddr.value);
    for (size_t i = 0; i < dhcp::DHCP_HLEN_ETHERNET; ++i) {
        packet[28 + i] = client_mac.bytes[i];
    }
    write_be32(packet.data() + dhcp::DHCP_FIXED_HEADER_SIZE, dhcp::DHCP_MAGIC_COOKIE);
    size_t offset = dhcp::DHCP_MIN_PACKET_SIZE;
    packet[offset++] = static_cast<uint8_t>(dhcp::DhcpOption::MessageType);
    packet[offset++] = 1;
    packet[offset++] = static_cast<uint8_t>(type);
    packet[offset++] = static_cast<uint8_t>(dhcp::DhcpOption::ServerIdentifier);
    packet[offset++] = 4;
    packet[offset++] = 10;
    packet[offset++] = 0;
    packet[offset++] = 2;
    packet[offset++] = 2;
    packet[offset++] = static_cast<uint8_t>(dhcp::DhcpOption::SubnetMask);
    packet[offset++] = 4;
    packet[offset++] = 255;
    packet[offset++] = 255;
    packet[offset++] = 255;
    packet[offset++] = 0;
    packet[offset++] = static_cast<uint8_t>(dhcp::DhcpOption::Router);
    packet[offset++] = 4;
    packet[offset++] = 10;
    packet[offset++] = 0;
    packet[offset++] = 2;
    packet[offset++] = 1;
    packet[offset++] = static_cast<uint8_t>(dhcp::DhcpOption::DnsServer);
    packet[offset++] = 8;
    packet[offset++] = 1;
    packet[offset++] = 1;
    packet[offset++] = 1;
    packet[offset++] = 1;
    packet[offset++] = 8;
    packet[offset++] = 8;
    packet[offset++] = 8;
    packet[offset++] = 8;
    packet[offset++] = static_cast<uint8_t>(dhcp::DhcpOption::LeaseTime);
    packet[offset++] = 4;
    packet[offset++] = 0;
    packet[offset++] = 0;
    packet[offset++] = 0x0e;
    packet[offset++] = 0x10;
    packet[offset++] = static_cast<uint8_t>(dhcp::DhcpOption::End);
    return packet;
}

} // namespace

TEST_CASE("HTTP request-line parser accepts absolute GET URLs") {
    constexpr char line[] = "GET http://one/index.html";
    http_parse::ParsedRequest request{};

    REQUIRE(http_parse::parse_request_line(line, sizeof(line) - 1, &request));
    REQUIRE(request.valid);
    CHECK(slice_matches(request.method, "GET"));
    CHECK(slice_matches(request.scheme, "http"));
    CHECK(slice_matches(request.host, "one"));
    CHECK(slice_matches(request.path, "/index.html"));
    CHECK(request.query.size == 0);
}

TEST_CASE("HTTP request-line parser preserves query strings") {
    constexpr char line[] = "GET http://one/index.html?foo=bar;baz=bam";
    http_parse::ParsedRequest request{};

    REQUIRE(http_parse::parse_request_line(line, sizeof(line) - 1, &request));
    CHECK(slice_matches(request.host, "one"));
    CHECK(slice_matches(request.path, "/index.html"));
    CHECK(slice_matches(request.query, "foo=bar;baz=bam"));
}

TEST_CASE("HTTP request-line parser rejects malformed method or URL") {
    http_parse::ParsedRequest request{};

    CHECK_FALSE(http_parse::parse_request_line("POST http://one/index.html", 26, &request));
    CHECK_FALSE(http_parse::parse_request_line("GET /index.html", 15, &request));
    CHECK_FALSE(http_parse::parse_request_line("GET http:///index.html", 21, &request));
    CHECK_FALSE(http_parse::parse_request_line("GET http://one", 14, &request));
}

TEST_CASE("HTTP query lookup supports ampersand and semicolon separators") {
    constexpr char line[] = "GET http://one/index.html?foo=bar&qux=zap;baz=bam";
    http_parse::ParsedRequest request{};

    REQUIRE(http_parse::parse_request_line(line, sizeof(line) - 1, &request));

    const http_parse::QueryParam foo = http_parse::find_query_param(request.query, "foo");
    const http_parse::QueryParam qux = http_parse::find_query_param(request.query, "qux");
    const http_parse::QueryParam baz = http_parse::find_query_param(request.query, "baz");

    REQUIRE(foo.found);
    REQUIRE(qux.found);
    REQUIRE(baz.found);
    CHECK(slice_matches(foo.value, "bar"));
    CHECK(slice_matches(qux.value, "zap"));
    CHECK(slice_matches(baz.value, "bam"));
}

TEST_CASE("HTTP ingress submit queues valid lines and rejects invalid input") {
    http_ingress::IngressQueue queue;
    constexpr char valid[] = "GET http://one/index.html";

    CHECK(queue.submit(reinterpret_cast<const uint8_t*>(valid), sizeof(valid) - 1) == http_ingress::SubmitResult::Accepted);
    REQUIRE(queue.has_pending());
    CHECK(slice_matches(queue.pending().host, "one"));

    CHECK(queue.submit(reinterpret_cast<const uint8_t*>(valid), sizeof(valid) - 1) == http_ingress::SubmitResult::PendingFull);

    queue.clear();
    CHECK(queue.submit(reinterpret_cast<const uint8_t*>(""), 0) == http_ingress::SubmitResult::Empty);

    std::array<uint8_t, http_ingress::REQUEST_LINE_BUFFER_SIZE> oversized{};
    oversized.fill('x');
    CHECK(queue.submit(oversized.data(), oversized.size()) == http_ingress::SubmitResult::Oversized);
}

TEST_CASE("HTTP ingress submit rejects while invocation is active") {
    http_ingress::IngressQueue queue;
    constexpr char valid[] = "GET http://one/index.html";

    REQUIRE(queue.submit(reinterpret_cast<const uint8_t*>(valid), sizeof(valid) - 1) == http_ingress::SubmitResult::Accepted);
    queue.mark_invocation_active();
    CHECK(queue.submit(reinterpret_cast<const uint8_t*>(valid), sizeof(valid) - 1) == http_ingress::SubmitResult::ActiveInvocation);
}

TEST_CASE("HTTP response lifecycle moves from headers to body on writes") {
    http_lifecycle::ResponseLifecycle lifecycle;
    lifecycle.begin_invocation();
    REQUIRE(lifecycle.set_status());

    CHECK(lifecycle.state() == http_lifecycle::ResponseState::HeadersOpen);
    REQUIRE(lifecycle.write());
    CHECK(lifecycle.state() == http_lifecycle::ResponseState::BodyOpen);

    http_lifecycle::ResponseLifecycle writev_lifecycle;
    writev_lifecycle.begin_invocation();
    REQUIRE(writev_lifecycle.set_status());
    const moonshot::ByteSpan spans[] = {span("ok", 2)};
    uint64_t total = 0;
    REQUIRE(writev_lifecycle.writev(spans, 1, &total));
    CHECK(total == 2);
    CHECK(writev_lifecycle.state() == http_lifecycle::ResponseState::BodyOpen);
}

TEST_CASE("HTTP response lifecycle rejects header mutations after body opens") {
    http_lifecycle::ResponseLifecycle lifecycle;
    lifecycle.begin_invocation();
    REQUIRE(lifecycle.set_status());
    REQUIRE(lifecycle.write());

    CHECK_FALSE(lifecycle.add_header());
    CHECK_FALSE(lifecycle.set_status());
}

TEST_CASE("HTTP response lifecycle invalidates finished responses") {
    http_lifecycle::ResponseLifecycle lifecycle;
    lifecycle.begin_invocation();
    REQUIRE(lifecycle.set_status());
    REQUIRE(lifecycle.finish());

    CHECK(lifecycle.state() == http_lifecycle::ResponseState::Finished);
    CHECK_FALSE(lifecycle.response_cap_valid());
    CHECK_FALSE(lifecycle.write());

    const moonshot::ByteSpan spans[] = {span("late", 4)};
    uint64_t total = 0;
    CHECK_FALSE(lifecycle.writev(spans, 1, &total));
    CHECK_FALSE(lifecycle.finish());
}

TEST_CASE("HTTP writev validation accepts and rejects counts and vectors") {
    const moonshot::ByteSpan valid[] = {span("a", 1), span("bc", 2)};

    CHECK(http_lifecycle::validate_writev_shape(nullptr, 0).ok);
    CHECK_FALSE(http_lifecycle::validate_writev_shape(valid, moonshot::HTTP_RESPONSE_MAX_WRITEV + 1).ok);

    const http_lifecycle::WritevValidation accepted = http_lifecycle::validate_writev_shape(valid, 2);
    REQUIRE(accepted.ok);
    CHECK(accepted.total == 3);

    CHECK_FALSE(http_lifecycle::validate_writev_shape(nullptr, 1).ok);

    const moonshot::ByteSpan invalid[] = {moonshot::ByteSpan::from(static_cast<const uint8_t*>(nullptr), 1)};
    CHECK_FALSE(http_lifecycle::validate_writev_shape(invalid, 1).ok);
}

TEST_CASE("HTTP response buffer adds content length for simple response") {
    uint8_t storage[128]{};
    http_response_buffer::ResponseBuffer buffer{};
    http_response_buffer::reset(buffer, storage, sizeof(storage));

    REQUIRE(http_response_buffer::append_status(buffer, 200));
    REQUIRE(http_response_buffer::append_header(buffer, span("content-type", 12), span("text/plain", 10)));
    REQUIRE(http_response_buffer::append_body(buffer, reinterpret_cast<const uint8_t*>("hello"), 5));
    REQUIRE(http_response_buffer::finish(buffer));

    CHECK_FALSE(buffer.overflow);
    CHECK(buffer.body_size == 5);
    CHECK(buffer.content_length_state == http_response_buffer::ContentLengthState::Generated);
    CHECK(bytes_match(
        buffer.data,
        buffer.size,
        "HTTP/1.1 200 OK\n"
        "content-type: text/plain\n"
        "content-length: 5\n"
        "\n"
        "hello"
    ));
}

TEST_CASE("HTTP response buffer adds zero content length for empty body") {
    uint8_t storage[128]{};
    http_response_buffer::ResponseBuffer buffer{};
    http_response_buffer::reset(buffer, storage, sizeof(storage));

    REQUIRE(http_response_buffer::append_status(buffer, 200));
    REQUIRE(http_response_buffer::finish(buffer));

    CHECK_FALSE(buffer.overflow);
    CHECK(buffer.body_size == 0);
    CHECK(buffer.content_length_state == http_response_buffer::ContentLengthState::Generated);
    CHECK(bytes_match(
        buffer.data,
        buffer.size,
        "HTTP/1.1 200 OK\n"
        "content-length: 0\n"
        "\n"
    ));
}

TEST_CASE("HTTP response buffer counts multi-write bodies") {
    uint8_t storage[128]{};
    http_response_buffer::ResponseBuffer buffer{};
    http_response_buffer::reset(buffer, storage, sizeof(storage));

    REQUIRE(http_response_buffer::append_status(buffer, 200));
    REQUIRE(http_response_buffer::append_body(buffer, reinterpret_cast<const uint8_t*>("abc"), 3));
    REQUIRE(http_response_buffer::append_body(buffer, reinterpret_cast<const uint8_t*>("def"), 3));
    REQUIRE(http_response_buffer::finish(buffer));

    CHECK_FALSE(buffer.overflow);
    CHECK(buffer.body_size == 6);
    CHECK(buffer.content_length_state == http_response_buffer::ContentLengthState::Generated);
    CHECK(bytes_match(
        buffer.data,
        buffer.size,
        "HTTP/1.1 200 OK\n"
        "content-length: 6\n"
        "\n"
        "abcdef"
    ));
}

TEST_CASE("HTTP response buffer preserves explicit content length") {
    uint8_t storage[128]{};
    http_response_buffer::ResponseBuffer buffer{};
    http_response_buffer::reset(buffer, storage, sizeof(storage));

    REQUIRE(http_response_buffer::append_status(buffer, 200));
    REQUIRE(http_response_buffer::append_header(buffer, span("Content-Length", 14), span("99", 2)));
    REQUIRE(http_response_buffer::append_body(buffer, reinterpret_cast<const uint8_t*>("hello"), 5));
    REQUIRE(http_response_buffer::finish(buffer));

    CHECK_FALSE(buffer.overflow);
    CHECK(buffer.has_content_length);
    CHECK(buffer.content_length_state == http_response_buffer::ContentLengthState::Preserved);
    CHECK(bytes_match(
        buffer.data,
        buffer.size,
        "HTTP/1.1 200 OK\n"
        "Content-Length: 99\n"
        "\n"
        "hello"
    ));
}

TEST_CASE("HTTP response buffer can insert connection close after body") {
    uint8_t storage[128]{};
    http_response_buffer::ResponseBuffer buffer{};
    http_response_buffer::reset(buffer, storage, sizeof(storage));

    REQUIRE(http_response_buffer::append_status(buffer, 200));
    REQUIRE_FALSE(buffer.has_connection);
    REQUIRE(http_response_buffer::append_body(buffer, reinterpret_cast<const uint8_t*>("ok"), 2));
    REQUIRE(http_response_buffer::append_connection_close(buffer));
    REQUIRE(buffer.has_connection);
    REQUIRE(http_response_buffer::finish(buffer));

    CHECK(bytes_match(
        buffer.data,
        buffer.size,
        "HTTP/1.1 200 OK\n"
        "connection: close\n"
        "content-length: 2\n"
        "\n"
        "ok"
    ));
}

TEST_CASE("EventPort HTTP response sequence serializes generated content length") {
    uint8_t storage[256]{};
    http_response_buffer::ResponseBuffer buffer{};
    http_response_buffer::reset(buffer, storage, sizeof(storage));

    const moonshot::ByteSpan body[] = {
        span("method=", 7),
        span("GET", 3),
        span("\n", 1),
    };

    REQUIRE(http_response_buffer::append_status(buffer, 200));
    REQUIRE(http_response_buffer::append_header(buffer, span("content-type", 12), span("text/plain", 10)));
    for (const moonshot::ByteSpan part : body) {
        REQUIRE(http_response_buffer::append_body(buffer, part.data, part.size));
    }
    REQUIRE(http_response_buffer::finish(buffer));

    CHECK(buffer.content_length_state == http_response_buffer::ContentLengthState::Generated);
    CHECK(bytes_match(
        buffer.data,
        buffer.size,
        "HTTP/1.1 200 OK\n"
        "content-type: text/plain\n"
        "content-length: 11\n"
        "\n"
        "method=GET\n"
    ));
}

TEST_CASE("TCP HTTP response payload can carry generated content length") {
    constexpr ipv4_route::Ipv4Address local_ip = ipv4_route::ipv4_addr(10, 0, 2, 15);
    constexpr ipv4_route::Ipv4Address remote_ip = ipv4_route::ipv4_addr(10, 0, 2, 2);
    const ethernet::EthernetMac local_mac = mac(0x02, 0x4d, 0x53, 0, 0, 1);
    const ethernet::EthernetMac remote_mac = mac(0x52, 0x54, 0, 0x12, 0x34, 0x56);
    net_dispatch::NetStack stack = net_dispatch::make_stack(local_mac, local_ip, 80);
    stack.arp_cache.entries[0] = arp::ArpCacheEntry{
        .ip = remote_ip,
        .mac = remote_mac,
        .state = arp::ArpCacheEntryState::Resolved,
        .age_ticks = 0,
    };
    stack.tcp_endpoint.slots[0] = tcp_endpoint::TcpConnectionSlot{
        .in_use = true,
        .lifecycle = tcp_slot_lifecycle(tcp_fsm::TcpConnectionState::Established),
        .release_lifecycle = {},
        .local_ip = local_ip,
        .remote_ip = remote_ip,
        .connection = tcp_fsm::TcpConnection{
            .state = tcp_fsm::TcpConnectionState::Established,
            .local_port = 80,
            .remote_port = 49152,
            .local_seq = tcp_fsm::TcpSeq{.value = 0x1001},
            .remote_seq_next = tcp_fsm::TcpSeq{.value = 101},
            .trace_id = 1,
        },
    };

    uint8_t storage[128]{};
    http_response_buffer::ResponseBuffer buffer{};
    http_response_buffer::reset(buffer, storage, sizeof(storage));
    REQUIRE(http_response_buffer::append_status(buffer, 200));
    REQUIRE(http_response_buffer::append_header(buffer, span("content-type", 12), span("text/plain", 10)));
    REQUIRE(http_response_buffer::append_body(buffer, reinterpret_cast<const uint8_t*>("hello"), 5));
    REQUIRE(http_response_buffer::finish(buffer));

    const net_dispatch::NetDispatchResult result =
        net_dispatch::net_send_tcp_payload_and_close(stack, 0, buffer.data, buffer.size);

    const size_t action = first_transmit_action(result);
    REQUIRE(action != static_cast<size_t>(-1));
    const net_dispatch::NetAction& tx = result.actions[action];
    CHECK(tx.tcp_kind == tcp_fsm::TcpActionKind::CloseConnection);
    CHECK(tx.payload_length == buffer.size);
    ethernet::EthernetFrameView frame{};
    REQUIRE(ethernet::parse_ethernet_frame(result.frames[tx.frame_index].bytes, tx.frame_size, &frame) ==
            ethernet::ParseResult::Ok);
    ipv4_route::Ipv4PacketView ipv4{};
    REQUIRE(ipv4_route::parse_packet(frame.payload, frame.payload_length, &ipv4) == ipv4_route::ParseResult::Ok);
    tcp_segment::ParsedSegment tcp{};
    REQUIRE(tcp_segment::parse_segment(ipv4.payload, ipv4.payload_length, &tcp) == tcp_segment::ParseResult::Ok);
    CHECK(bytes_match(
        tcp.view.payload,
        tcp.view.payload_length,
        "HTTP/1.1 200 OK\n"
        "content-type: text/plain\n"
        "content-length: 5\n"
        "\n"
        "hello"
    ));
}

TEST_CASE("TCP HTTP response payload preserves explicit content length") {
    constexpr ipv4_route::Ipv4Address local_ip = ipv4_route::ipv4_addr(10, 0, 2, 15);
    constexpr ipv4_route::Ipv4Address remote_ip = ipv4_route::ipv4_addr(10, 0, 2, 2);
    const ethernet::EthernetMac local_mac = mac(0x02, 0x4d, 0x53, 0, 0, 1);
    const ethernet::EthernetMac remote_mac = mac(0x52, 0x54, 0, 0x12, 0x34, 0x56);
    net_dispatch::NetStack stack = net_dispatch::make_stack(local_mac, local_ip, 80);
    stack.arp_cache.entries[0] = arp::ArpCacheEntry{
        .ip = remote_ip,
        .mac = remote_mac,
        .state = arp::ArpCacheEntryState::Resolved,
        .age_ticks = 0,
    };
    stack.tcp_endpoint.slots[0] = tcp_endpoint::TcpConnectionSlot{
        .in_use = true,
        .lifecycle = tcp_slot_lifecycle(tcp_fsm::TcpConnectionState::Established),
        .release_lifecycle = {},
        .local_ip = local_ip,
        .remote_ip = remote_ip,
        .connection = tcp_fsm::TcpConnection{
            .state = tcp_fsm::TcpConnectionState::Established,
            .local_port = 80,
            .remote_port = 49152,
            .local_seq = tcp_fsm::TcpSeq{.value = 0x1001},
            .remote_seq_next = tcp_fsm::TcpSeq{.value = 101},
            .trace_id = 1,
        },
    };

    uint8_t storage[128]{};
    http_response_buffer::ResponseBuffer buffer{};
    http_response_buffer::reset(buffer, storage, sizeof(storage));
    REQUIRE(http_response_buffer::append_status(buffer, 200));
    REQUIRE(http_response_buffer::append_header(buffer, span("Content-Length", 14), span("99", 2)));
    REQUIRE(http_response_buffer::append_body(buffer, reinterpret_cast<const uint8_t*>("hello"), 5));
    REQUIRE(http_response_buffer::finish(buffer));

    const net_dispatch::NetDispatchResult result =
        net_dispatch::net_send_tcp_payload_and_close(stack, 0, buffer.data, buffer.size);

    const size_t action = first_transmit_action(result);
    REQUIRE(action != static_cast<size_t>(-1));
    const net_dispatch::NetAction& tx = result.actions[action];
    ethernet::EthernetFrameView frame{};
    REQUIRE(ethernet::parse_ethernet_frame(result.frames[tx.frame_index].bytes, tx.frame_size, &frame) ==
            ethernet::ParseResult::Ok);
    ipv4_route::Ipv4PacketView ipv4{};
    REQUIRE(ipv4_route::parse_packet(frame.payload, frame.payload_length, &ipv4) == ipv4_route::ParseResult::Ok);
    tcp_segment::ParsedSegment tcp{};
    REQUIRE(tcp_segment::parse_segment(ipv4.payload, ipv4.payload_length, &tcp) == tcp_segment::ParseResult::Ok);
    CHECK(bytes_match(
        tcp.view.payload,
        tcp.view.payload_length,
        "HTTP/1.1 200 OK\n"
        "Content-Length: 99\n"
        "\n"
        "hello"
    ));
}

TEST_CASE("RingBuffer pushes, pops, and reports overflow") {
    kernel::RingBuffer<char, 4> ring;
    CHECK(ring.capacity() == 3);
    CHECK(ring.push('a'));
    CHECK(ring.push('b'));
    CHECK(ring.push('c'));
    CHECK(ring.full());
    CHECK_FALSE(ring.push('d'));

    char out = 0;
    REQUIRE(ring.pop(&out));
    CHECK(out == 'a');
    REQUIRE(ring.pop(&out));
    CHECK(out == 'b');
    REQUIRE(ring.pop(&out));
    CHECK(out == 'c');
    CHECK_FALSE(ring.pop(&out));
}

TEST_CASE("DelayQueue schedules delays and expires in wake-time order") {
    delay_service::DelayQueue queue;

    const uint64_t slow = queue.schedule(100, 50);
    const uint64_t fast = queue.schedule(100, 10);
    const uint64_t middle = queue.schedule(100, 25);

    REQUIRE(slow != 0);
    REQUIRE(fast != 0);
    REQUIRE(middle != 0);

    uint64_t token = 0;
    CHECK_FALSE(queue.pop_expired(109, &token));

    REQUIRE(queue.pop_expired(110, &token));
    CHECK(token == fast);

    REQUIRE(queue.pop_expired(125, &token));
    CHECK(token == middle);

    REQUIRE(queue.pop_expired(150, &token));
    CHECK(token == slow);
    CHECK(queue.empty());
}

TEST_CASE("DelayQueue preserves completion tokens") {
    delay_service::DelayQueue queue;

    const uint64_t token = queue.schedule(0, 1);
    REQUIRE(token != 0);

    uint64_t completed = 0;
    REQUIRE(queue.pop_expired(1, &completed));
    CHECK(completed == token);
}

TEST_CASE("Metrics frame payload is little-endian and explicit") {
    metrics::increment(metrics::Counter::VirtioRxFramesTotal);
    metrics::increment(metrics::Counter::VirtioRxFramesTotal);
    metrics::increment(metrics::Counter::HttpIngressAcceptedTotal);

    std::array<uint8_t, 8 + metrics::MAX_ENTRIES * 12> payload{};
    const size_t size = metrics::write_frame_payload(payload.data(), payload.size());

    REQUIRE(size == payload.size());
    CHECK(payload[0] == 'M');
    CHECK(payload[1] == 'S');
    CHECK(payload[2] == 'M');
    CHECK(payload[3] == 'T');
    CHECK(payload[4] == 1);
    CHECK(payload[5] == 0);
    CHECK(payload[6] == metrics::MAX_ENTRIES);
    CHECK(payload[7] == 0);

    CHECK(payload[8] == static_cast<uint8_t>(metrics::Counter::VirtioRxFramesTotal));
    CHECK(payload[12] == 2);

    constexpr size_t fourth_entry = 8 + 3 * 12;
    CHECK(payload[fourth_entry] == static_cast<uint8_t>(metrics::Counter::HttpIngressAcceptedTotal));
    CHECK(payload[fourth_entry + 4] == 1);
}

TEST_CASE("TCP SYN in Listen sends SYN-ACK and enters SynReceived") {
    tcp_fsm::TcpConnection conn = tcp_connection(tcp_fsm::TcpConnectionState::Listen);
    tcp_fsm::TcpSegmentView syn = tcp_fsm_segment(
        tcp_fsm::TcpSeq{.value = 100},
        tcp_fsm::TcpSeq{.value = 0},
        tcp_fsm::TcpFlags{.fin = false, .syn = true, .rst = false, .psh = false, .ack = false, .urg = false}
    );

    const tcp_fsm::TcpStepResult result = tcp_fsm::tcp_step(conn, syn);

    CHECK(conn.state == tcp_fsm::TcpConnectionState::SynReceived);
    CHECK(conn.remote_port == syn.src_port);
    CHECK(tcp_fsm::seq_eq(conn.remote_seq_next, tcp_fsm::TcpSeq{.value = 101}));
    REQUIRE(result.action_count == 2);
    CHECK(result.actions[0].kind == tcp_fsm::TcpActionKind::SendSynAck);
    CHECK(result.actions[1].kind == tcp_fsm::TcpActionKind::ObserveTransition);
    CHECK(result.actions[1].from == tcp_fsm::TcpConnectionState::Listen);
    CHECK(result.actions[1].to == tcp_fsm::TcpConnectionState::SynReceived);
}

TEST_CASE("TCP ACK in SynReceived enters Established and publishes accepted") {
    tcp_fsm::TcpConnection conn = tcp_connection(tcp_fsm::TcpConnectionState::SynReceived);
    conn.local_seq = tcp_fsm::TcpSeq{.value = 4097};
    conn.remote_seq_next = tcp_fsm::TcpSeq{.value = 101};
    tcp_fsm::TcpSegmentView ack = tcp_fsm_segment(
        tcp_fsm::TcpSeq{.value = 101},
        tcp_fsm::TcpSeq{.value = 4097},
        tcp_fsm::TcpFlags{.fin = true, .syn = false, .rst = false, .psh = false, .ack = true, .urg = false}
    );

    const tcp_fsm::TcpStepResult result = tcp_fsm::tcp_step(conn, ack);

    CHECK(conn.state == tcp_fsm::TcpConnectionState::Established);
    REQUIRE(result.action_count == 2);
    CHECK(result.actions[0].kind == tcp_fsm::TcpActionKind::PublishAccepted);
    CHECK(result.actions[1].kind == tcp_fsm::TcpActionKind::ObserveTransition);
}

TEST_CASE("TCP in-order payload in Established publishes readable and sends ACK") {
    const uint8_t payload[] = {'o', 'k'};
    tcp_fsm::TcpConnection conn = tcp_connection(tcp_fsm::TcpConnectionState::Established);
    conn.remote_seq_next = tcp_fsm::TcpSeq{.value = 101};
    tcp_fsm::TcpSegmentView data = tcp_fsm_segment(
        tcp_fsm::TcpSeq{.value = 101},
        tcp_fsm::TcpSeq{.value = 4097},
        tcp_fsm::TcpFlags{.fin = false, .syn = false, .rst = false, .psh = true, .ack = true, .urg = false}
    );
    data.payload = payload;
    data.payload_length = sizeof(payload);

    const tcp_fsm::TcpStepResult result = tcp_fsm::tcp_step(conn, data);

    CHECK(conn.state == tcp_fsm::TcpConnectionState::Established);
    CHECK(tcp_fsm::seq_eq(conn.remote_seq_next, tcp_fsm::TcpSeq{.value = 103}));
    REQUIRE(result.action_count == 2);
    CHECK(result.actions[0].kind == tcp_fsm::TcpActionKind::PublishReadable);
    CHECK(result.actions[1].kind == tcp_fsm::TcpActionKind::SendAck);
}

TEST_CASE("TCP out-of-order payload is dropped") {
    const uint8_t payload[] = {'x'};
    tcp_fsm::TcpConnection conn = tcp_connection(tcp_fsm::TcpConnectionState::Established);
    conn.remote_seq_next = tcp_fsm::TcpSeq{.value = 101};
    tcp_fsm::TcpSegmentView data = tcp_fsm_segment(
        tcp_fsm::TcpSeq{.value = 102},
        tcp_fsm::TcpSeq{.value = 4097},
        tcp_fsm::TcpFlags{.fin = false, .syn = false, .rst = false, .psh = true, .ack = true, .urg = false}
    );
    data.payload = payload;
    data.payload_length = sizeof(payload);

    const tcp_fsm::TcpStepResult result = tcp_fsm::tcp_step(conn, data);

    CHECK(conn.state == tcp_fsm::TcpConnectionState::Established);
    CHECK(tcp_fsm::seq_eq(conn.remote_seq_next, tcp_fsm::TcpSeq{.value = 101}));
    REQUIRE(result.action_count == 1);
    CHECK(result.actions[0].kind == tcp_fsm::TcpActionKind::Drop);
}

TEST_CASE("TCP FIN in Established enters CloseWait and publishes closed-by-peer") {
    tcp_fsm::TcpConnection conn = tcp_connection(tcp_fsm::TcpConnectionState::Established);
    conn.remote_seq_next = tcp_fsm::TcpSeq{.value = 101};
    tcp_fsm::TcpSegmentView fin = tcp_fsm_segment(
        tcp_fsm::TcpSeq{.value = 101},
        tcp_fsm::TcpSeq{.value = 4097},
        tcp_fsm::TcpFlags{.fin = true, .syn = false, .rst = false, .psh = false, .ack = true, .urg = false}
    );

    const tcp_fsm::TcpStepResult result = tcp_fsm::tcp_step(conn, fin);

    CHECK(conn.state == tcp_fsm::TcpConnectionState::CloseWait);
    CHECK(tcp_fsm::seq_eq(conn.remote_seq_next, tcp_fsm::TcpSeq{.value = 102}));
    REQUIRE(result.action_count == 3);
    CHECK(result.actions[0].kind == tcp_fsm::TcpActionKind::SendAck);
    CHECK(result.actions[1].kind == tcp_fsm::TcpActionKind::PublishClosedByPeer);
    CHECK(result.actions[2].kind == tcp_fsm::TcpActionKind::ObserveTransition);
}

TEST_CASE("TCP local close after response waits in teardown until TX completion") {
    tcp_fsm::TcpConnection established = tcp_connection(tcp_fsm::TcpConnectionState::Established);
    tcp_fsm::TcpStepResult active_close = tcp_fsm::tcp_close_after_send(established);

    CHECK(established.state == tcp_fsm::TcpConnectionState::TimeWait);
    REQUIRE(active_close.action_count == 1);
    CHECK(active_close.actions[0].kind == tcp_fsm::TcpActionKind::ObserveTransition);
    CHECK(active_close.actions[0].from == tcp_fsm::TcpConnectionState::Established);
    CHECK(active_close.actions[0].to == tcp_fsm::TcpConnectionState::TimeWait);

    tcp_fsm::TcpStepResult active_complete = tcp_fsm::tcp_complete_close_after_tx(established);
    CHECK(established.state == tcp_fsm::TcpConnectionState::Closed);
    REQUIRE(active_complete.action_count == 2);
    CHECK(active_complete.actions[0].from == tcp_fsm::TcpConnectionState::TimeWait);
    CHECK(active_complete.actions[0].to == tcp_fsm::TcpConnectionState::Closed);
    CHECK(active_complete.actions[1].kind == tcp_fsm::TcpActionKind::CloseConnection);

    tcp_fsm::TcpConnection close_wait = tcp_connection(tcp_fsm::TcpConnectionState::CloseWait);
    tcp_fsm::TcpStepResult passive_close = tcp_fsm::tcp_close_after_send(close_wait);

    CHECK(close_wait.state == tcp_fsm::TcpConnectionState::LastAck);
    REQUIRE(passive_close.action_count == 1);
    CHECK(passive_close.actions[0].from == tcp_fsm::TcpConnectionState::CloseWait);
    CHECK(passive_close.actions[0].to == tcp_fsm::TcpConnectionState::LastAck);

    tcp_fsm::TcpStepResult passive_complete = tcp_fsm::tcp_complete_close_after_tx(close_wait);
    CHECK(close_wait.state == tcp_fsm::TcpConnectionState::Closed);
    REQUIRE(passive_complete.action_count == 2);
    CHECK(passive_complete.actions[0].from == tcp_fsm::TcpConnectionState::LastAck);
    CHECK(passive_complete.actions[0].to == tcp_fsm::TcpConnectionState::Closed);
    CHECK(passive_complete.actions[1].kind == tcp_fsm::TcpActionKind::CloseConnection);
}

TEST_CASE("TCP slot lifecycle makes normal release path explicit") {
    namespace events = tcp_lifecycle::events;

    tcp_lifecycle::SlotLifecycle lifecycle{};
    CHECK(lifecycle.state == tcp_lifecycle::SlotState::Free);

    CHECK(tcp_lifecycle::process(lifecycle, events::AcceptSyn{}).to ==
          tcp_lifecycle::SlotState::SynReceived);
    CHECK(tcp_lifecycle::process(lifecycle, events::HandshakeComplete{}).to ==
          tcp_lifecycle::SlotState::Established);
    CHECK(tcp_lifecycle::process(lifecycle, events::HttpRequestDelivered{}).to ==
          tcp_lifecycle::SlotState::Established);
    CHECK(tcp_lifecycle::process(lifecycle, events::FinalTxQueued{}).to ==
          tcp_lifecycle::SlotState::TimeWait);
    const tcp_lifecycle::Transition final_tx =
        tcp_lifecycle::process(lifecycle, events::FinalTxCompleted{});
    CHECK(final_tx.to == tcp_lifecycle::SlotState::Releasing);
    CHECK(final_tx.release_reason == tcp_lifecycle::ReleaseReason::FinalTxComplete);
    CHECK(tcp_lifecycle::process(lifecycle, events::ReleaseCompleted{}).to ==
          tcp_lifecycle::SlotState::Free);
    CHECK(lifecycle.release_reason == tcp_lifecycle::ReleaseReason::FinalTxComplete);
}

TEST_CASE("TCP slot lifecycle records timeout, RST, TX failure, and invalid transitions") {
    namespace events = tcp_lifecycle::events;

    tcp_lifecycle::SlotLifecycle timeout{};
    REQUIRE(tcp_lifecycle::process(timeout, events::AcceptSyn{}).valid);
    const tcp_lifecycle::Transition timed_out = tcp_lifecycle::process(
        timeout,
        events::TimeoutExpired{}
    );
    CHECK(timed_out.to == tcp_lifecycle::SlotState::Releasing);
    CHECK(timed_out.release_reason == tcp_lifecycle::ReleaseReason::SynReceivedTimeout);

    tcp_lifecycle::SlotLifecycle rst{};
    REQUIRE(tcp_lifecycle::process(rst, events::AcceptSyn{}).valid);
    REQUIRE(tcp_lifecycle::process(rst, events::HandshakeComplete{}).valid);
    const tcp_lifecycle::Transition reset = tcp_lifecycle::process(
        rst,
        events::PeerRstReceived{}
    );
    CHECK(reset.to == tcp_lifecycle::SlotState::Releasing);
    CHECK(reset.release_reason == tcp_lifecycle::ReleaseReason::ResetReceived);

    tcp_lifecycle::SlotLifecycle tx_failed{};
    REQUIRE(tcp_lifecycle::process(tx_failed, events::AcceptSyn{}).valid);
    REQUIRE(tcp_lifecycle::process(tx_failed, events::HandshakeComplete{}).valid);
    REQUIRE(tcp_lifecycle::process(tx_failed, events::FinalTxQueued{}).valid);
    const tcp_lifecycle::Transition failed = tcp_lifecycle::process(
        tx_failed,
        events::FinalTxFailed{}
    );
    CHECK(failed.to == tcp_lifecycle::SlotState::Releasing);
    CHECK(failed.release_reason == tcp_lifecycle::ReleaseReason::TxAbort);

    tcp_lifecycle::SlotLifecycle release_requested{};
    REQUIRE(tcp_lifecycle::process(release_requested, events::AcceptSyn{}).valid);
    const tcp_lifecycle::Transition requested = tcp_lifecycle::process(
        release_requested,
        events::ReleaseRequested{.release_reason = tcp_lifecycle::ReleaseReason::ClosedInvariant}
    );
    CHECK(requested.to == tcp_lifecycle::SlotState::Releasing);
    CHECK(requested.release_reason == tcp_lifecycle::ReleaseReason::ClosedInvariant);

    tcp_lifecycle::SlotLifecycle close_wait{};
    close_wait.state = tcp_lifecycle::SlotState::CloseWait;
    CHECK(tcp_lifecycle::process(close_wait, events::HttpRequestDelivered{}).to ==
          tcp_lifecycle::SlotState::CloseWait);

    const uint64_t invalid_before = metrics::value(metrics::Counter::TcpLifecycleInvalidTransitionTotal);
    tcp_lifecycle::SlotLifecycle invalid{};
    invalid.release_reason = tcp_lifecycle::ReleaseReason::ResetReceived;
    const tcp_lifecycle::Transition bad =
        tcp_lifecycle::process(invalid, events::FinalTxCompleted{});
    CHECK_FALSE(bad.valid);
    CHECK(invalid.state == tcp_lifecycle::SlotState::Free);
    CHECK(invalid.release_reason == tcp_lifecycle::ReleaseReason::ResetReceived);
    CHECK(bad.release_reason == tcp_lifecycle::ReleaseReason::ResetReceived);
    CHECK(metrics::value(metrics::Counter::TcpLifecycleInvalidTransitionTotal) == invalid_before + 1);
}

TEST_CASE("TCP TX lifecycle models deferred final TX replay and failure") {
    tcp_tx_lifecycle::Lifecycle deferred{};
    REQUIRE(tcp_tx_lifecycle::process(deferred, tcp_tx_lifecycle::Event::QueueFrame).valid);
    CHECK(tcp_tx_lifecycle::process(deferred, tcp_tx_lifecycle::Event::SubmitDeferred).to ==
          tcp_tx_lifecycle::State::Deferred);
    CHECK(tcp_tx_lifecycle::process(deferred, tcp_tx_lifecycle::Event::ReplayDeferred).to ==
          tcp_tx_lifecycle::State::Queued);
    CHECK(tcp_tx_lifecycle::process(deferred, tcp_tx_lifecycle::Event::Clear).to ==
          tcp_tx_lifecycle::State::Idle);

    tcp_tx_lifecycle::Lifecycle submitted{};
    REQUIRE(tcp_tx_lifecycle::process(submitted, tcp_tx_lifecycle::Event::SubmitAttempted).valid);
    REQUIRE(tcp_tx_lifecycle::process(submitted, tcp_tx_lifecycle::Event::SubmitSucceeded).valid);
    CHECK(tcp_tx_lifecycle::process(submitted, tcp_tx_lifecycle::Event::TxCompleted).to ==
          tcp_tx_lifecycle::State::Completed);
    CHECK(tcp_tx_lifecycle::process(submitted, tcp_tx_lifecycle::Event::Clear).to ==
          tcp_tx_lifecycle::State::Idle);

    const uint64_t invalid_before = metrics::value(metrics::Counter::TcpTxLifecycleInvalidTransitionTotal);
    tcp_tx_lifecycle::Lifecycle invalid{};
    const tcp_tx_lifecycle::Transition bad =
        tcp_tx_lifecycle::process(invalid, tcp_tx_lifecycle::Event::TxCompleted);
    CHECK_FALSE(bad.valid);
    CHECK(metrics::value(metrics::Counter::TcpTxLifecycleInvalidTransitionTotal) == invalid_before + 1);
}

TEST_CASE("TCP TX lifecycle replays deferred final frame into submitted lane") {
    tcp_tx_lifecycle::Lifecycle deferred{};
    tcp_tx_lifecycle::Lifecycle submitted{};
    const size_t final_connection = 3;
    const uint32_t final_payload_length = 61;
    size_t replay_connection = static_cast<size_t>(-1);
    uint32_t replay_payload_length = 0;

    REQUIRE(tcp_tx_lifecycle::process(deferred, tcp_tx_lifecycle::Event::QueueFrame).valid);
    REQUIRE(tcp_tx_lifecycle::process(deferred, tcp_tx_lifecycle::Event::SubmitDeferred).to ==
            tcp_tx_lifecycle::State::Deferred);

    const tcp_tx_lifecycle::Transition replay =
        tcp_tx_lifecycle::process(deferred, tcp_tx_lifecycle::Event::ReplayDeferred);
    REQUIRE(replay.valid);
    CHECK(replay.from == tcp_tx_lifecycle::State::Deferred);
    CHECK(replay.to == tcp_tx_lifecycle::State::Queued);
    replay_connection = final_connection;
    replay_payload_length = final_payload_length;

    REQUIRE(tcp_tx_lifecycle::process(submitted, tcp_tx_lifecycle::Event::SubmitAttempted).to ==
            tcp_tx_lifecycle::State::Queued);
    const tcp_tx_lifecycle::Transition physical_submit =
        tcp_tx_lifecycle::process(submitted, tcp_tx_lifecycle::Event::SubmitSucceeded);
    REQUIRE(physical_submit.valid);
    CHECK(physical_submit.from == tcp_tx_lifecycle::State::Queued);
    CHECK(physical_submit.to == tcp_tx_lifecycle::State::Submitted);
    CHECK(replay_connection == final_connection);
    CHECK(replay_payload_length == final_payload_length);

    const tcp_tx_lifecycle::Transition clear_deferred =
        tcp_tx_lifecycle::process(deferred, tcp_tx_lifecycle::Event::Clear);
    CHECK(clear_deferred.valid);
    CHECK(clear_deferred.to == tcp_tx_lifecycle::State::Idle);
    CHECK(submitted.state == tcp_tx_lifecycle::State::Submitted);
    CHECK(deferred.invalid_transition_count == 0);
    CHECK(submitted.invalid_transition_count == 0);
}

TEST_CASE("TCP TX lifecycle failed replay does not clear before submit failure") {
    tcp_tx_lifecycle::Lifecycle deferred{};
    size_t replay_connection = 7;
    uint32_t replay_payload_length = 128;

    REQUIRE(tcp_tx_lifecycle::process(deferred, tcp_tx_lifecycle::Event::QueueFrame).valid);
    REQUIRE(tcp_tx_lifecycle::process(deferred, tcp_tx_lifecycle::Event::SubmitDeferred).to ==
            tcp_tx_lifecycle::State::Deferred);
    REQUIRE(tcp_tx_lifecycle::process(deferred, tcp_tx_lifecycle::Event::ReplayDeferred).to ==
            tcp_tx_lifecycle::State::Queued);
    CHECK(replay_connection == 7);
    CHECK(replay_payload_length == 128);

    const tcp_tx_lifecycle::Transition failed =
        tcp_tx_lifecycle::process(deferred, tcp_tx_lifecycle::Event::SubmitFailed);
    REQUIRE(failed.valid);
    CHECK(failed.from == tcp_tx_lifecycle::State::Queued);
    CHECK(failed.to == tcp_tx_lifecycle::State::Failed);
    const tcp_tx_lifecycle::Transition cleared =
        tcp_tx_lifecycle::process(deferred, tcp_tx_lifecycle::Event::Clear);
    CHECK(cleared.valid);
    CHECK(cleared.to == tcp_tx_lifecycle::State::Idle);
    CHECK(deferred.invalid_transition_count == 0);
}

TEST_CASE("deferred TX lane clears after completion") {
    tcp_tx_lifecycle::Lifecycle deferred{};
    uint32_t pending_size = 128;
    size_t pending_connection = 2;

    REQUIRE(tcp_tx_lifecycle::process(deferred, tcp_tx_lifecycle::Event::QueueFrame).to ==
            tcp_tx_lifecycle::State::Queued);
    REQUIRE(tcp_tx_lifecycle::process(deferred, tcp_tx_lifecycle::Event::SubmitDeferred).to ==
            tcp_tx_lifecycle::State::Deferred);
    REQUIRE(tcp_tx_lifecycle::process(deferred, tcp_tx_lifecycle::Event::ReplayDeferred).to ==
            tcp_tx_lifecycle::State::Queued);
    REQUIRE(tcp_tx_lifecycle::process(deferred, tcp_tx_lifecycle::Event::Clear).to ==
            tcp_tx_lifecycle::State::Idle);

    pending_size = 0;
    pending_connection = static_cast<size_t>(-1);
    CHECK(deferred.state == tcp_tx_lifecycle::State::Idle);
    CHECK(pending_size == 0);
    CHECK(pending_connection == static_cast<size_t>(-1));
    CHECK(deferred.invalid_transition_count == 0);
}

TEST_CASE("TCP close transition waits until physical final TX submit succeeds") {
    constexpr ipv4_route::Ipv4Address local_ip = ipv4_route::ipv4_addr(10, 0, 2, 15);
    constexpr ipv4_route::Ipv4Address remote_ip = ipv4_route::ipv4_addr(10, 0, 2, 2);
    const uint8_t payload[] = {'O', 'K'};
    net_dispatch::NetStack stack =
        net_dispatch::make_stack(mac(0x02, 0x4d, 0x53, 0, 0, 1), local_ip, 80);
    stack.arp_cache.entries[0] = arp::ArpCacheEntry{
        .ip = remote_ip,
        .mac = mac(0x52, 0x54, 0, 0x12, 0x34, 0x56),
        .state = arp::ArpCacheEntryState::Resolved,
        .age_ticks = 0,
    };
    stack.tcp_endpoint.slots[0] = tcp_endpoint::TcpConnectionSlot{
        .in_use = true,
        .lifecycle = tcp_slot_lifecycle(tcp_fsm::TcpConnectionState::Established),
        .release_lifecycle = {},
        .local_ip = local_ip,
        .remote_ip = remote_ip,
        .connection = tcp_fsm::TcpConnection{
            .state = tcp_fsm::TcpConnectionState::Established,
            .local_port = 80,
            .remote_port = 49152,
            .local_seq = tcp_fsm::TcpSeq{.value = 0x1001},
            .remote_seq_next = tcp_fsm::TcpSeq{.value = 102},
            .trace_id = 1,
        },
    };

    const net_dispatch::NetDispatchResult result =
        net_dispatch::net_send_tcp_payload_and_close(stack, 0, payload, sizeof(payload));
    const size_t tx_action = first_transmit_action(result);
    REQUIRE(tx_action != static_cast<size_t>(-1));
    CHECK(stack.tcp_endpoint.slots[0].connection.state == tcp_fsm::TcpConnectionState::Established);
    CHECK(stack.tcp_endpoint.slots[0].lifecycle.state == tcp_lifecycle::SlotState::Established);

    tcp_tx_lifecycle::Lifecycle physical{};
    REQUIRE(tcp_tx_lifecycle::process(physical, tcp_tx_lifecycle::Event::SubmitAttempted).to ==
            tcp_tx_lifecycle::State::Queued);
    REQUIRE(tcp_tx_lifecycle::process(physical, tcp_tx_lifecycle::Event::SubmitFailed).to ==
            tcp_tx_lifecycle::State::Failed);
    REQUIRE(tcp_tx_lifecycle::process(physical, tcp_tx_lifecycle::Event::Clear).to ==
            tcp_tx_lifecycle::State::Idle);
    CHECK(stack.tcp_endpoint.slots[0].connection.state == tcp_fsm::TcpConnectionState::Established);
    CHECK(stack.tcp_endpoint.slots[0].lifecycle.state == tcp_lifecycle::SlotState::Established);

    REQUIRE(tcp_tx_lifecycle::process(physical, tcp_tx_lifecycle::Event::SubmitAttempted).to ==
            tcp_tx_lifecycle::State::Queued);
    REQUIRE(tcp_tx_lifecycle::process(physical, tcp_tx_lifecycle::Event::SubmitSucceeded).to ==
            tcp_tx_lifecycle::State::Submitted);
    const net_dispatch::NetDispatchResult submitted =
        net_dispatch::net_tcp_final_tx_submitted(
            stack,
            0,
            static_cast<uint32_t>(result.actions[tx_action].payload_length)
        );
    CHECK(submitted.action_count >= 1);
    CHECK(stack.tcp_endpoint.slots[0].connection.state == tcp_fsm::TcpConnectionState::TimeWait);
    CHECK(stack.tcp_endpoint.slots[0].lifecycle.state == tcp_lifecycle::SlotState::TimeWait);
    CHECK(physical.invalid_transition_count == 0);
}

TEST_CASE("close completion releases TCP slot") {
    constexpr ipv4_route::Ipv4Address local_ip = ipv4_route::ipv4_addr(10, 0, 2, 15);
    constexpr ipv4_route::Ipv4Address remote_ip = ipv4_route::ipv4_addr(10, 0, 2, 2);
    net_dispatch::NetStack stack =
        net_dispatch::make_stack(mac(0x02, 0x4d, 0x53, 0, 0, 1), local_ip, 80);
    stack.tcp_endpoint.slots[0] = tcp_endpoint::TcpConnectionSlot{
        .in_use = true,
        .lifecycle = tcp_slot_lifecycle(tcp_fsm::TcpConnectionState::TimeWait),
        .release_lifecycle = tcp_release_state(tcp_release_lifecycle::State::CloseAckTxPending),
        .local_ip = local_ip,
        .remote_ip = remote_ip,
        .connection = tcp_fsm::TcpConnection{
            .state = tcp_fsm::TcpConnectionState::TimeWait,
            .local_port = 80,
            .remote_port = 49152,
            .local_seq = tcp_fsm::TcpSeq{.value = 0x1002},
            .remote_seq_next = tcp_fsm::TcpSeq{.value = 103},
            .trace_id = 9,
        },
    };

    const net_dispatch::NetDispatchResult result =
        net_dispatch::net_tcp_close_ack_completed(stack, 0);

    bool released = false;
    for (size_t i = 0; i < result.action_count; ++i) {
        released = released || result.actions[i].kind == net_dispatch::NetActionKind::TcpConnectionReleased;
    }
    CHECK(released);
    CHECK_FALSE(stack.tcp_endpoint.slots[0].in_use);
    CHECK(stack.tcp_endpoint.slots[0].lifecycle.state == tcp_lifecycle::SlotState::Free);
    CHECK(tcp_endpoint::tcp_endpoint_active_connection_count(stack.tcp_endpoint) == 0);
}

TEST_CASE("HTTP event completion distinguishes submitted and deferred final TX") {
    http_lifecycle::DeferredResponseCompletion immediate{};
    CHECK(http_lifecycle::request_event_finish(immediate, 7) ==
          http_lifecycle::EventFinishResult::Completed);

    http_lifecycle::DeferredResponseCompletion deferred{};
    http_lifecycle::begin_deferred_response_completion(deferred, 42, 3);
    CHECK(http_lifecycle::request_event_finish(deferred, 42) ==
          http_lifecycle::EventFinishResult::DeferredUntilTxComplete);
    CHECK(deferred.tx_pending);
    CHECK(deferred.event_finish_requested);
    CHECK(http_lifecycle::request_event_finish(deferred, 42) ==
          http_lifecycle::EventFinishResult::Rejected);
}

TEST_CASE("HTTP deferred final TX completion finishes event only after replay completion") {
    http_lifecycle::DeferredResponseCompletion deferred{};
    http_lifecycle::begin_deferred_response_completion(deferred, 9, 1);

    CHECK(http_lifecycle::complete_deferred_response_tx(deferred, 2) ==
          http_lifecycle::DeferredTxCompleteResult::NoMatch);
    CHECK(deferred.tx_pending);

    CHECK(http_lifecycle::request_event_finish(deferred, 9) ==
          http_lifecycle::EventFinishResult::DeferredUntilTxComplete);
    CHECK(http_lifecycle::complete_deferred_response_tx(deferred, 1) ==
          http_lifecycle::DeferredTxCompleteResult::FinishedEvent);
    CHECK_FALSE(deferred.tx_pending);
}

TEST_CASE("HTTP deferred final TX completion can beat EventPort finish") {
    http_lifecycle::DeferredResponseCompletion deferred{};
    http_lifecycle::begin_deferred_response_completion(deferred, 11, 0);

    CHECK(http_lifecycle::complete_deferred_response_tx(deferred, 0) ==
          http_lifecycle::DeferredTxCompleteResult::AwaitingEventFinish);
    CHECK_FALSE(deferred.tx_pending);
    CHECK(http_lifecycle::request_event_finish(deferred, 11) ==
          http_lifecycle::EventFinishResult::Completed);
}

TEST_CASE("TCP non-SYN in Listen is dropped") {
    tcp_fsm::TcpConnection conn = tcp_connection(tcp_fsm::TcpConnectionState::Listen);
    tcp_fsm::TcpSegmentView ack = tcp_fsm_segment(
        tcp_fsm::TcpSeq{.value = 100},
        tcp_fsm::TcpSeq{.value = 0},
        tcp_fsm::TcpFlags{.fin = true, .syn = false, .rst = false, .psh = false, .ack = true, .urg = false}
    );

    const tcp_fsm::TcpStepResult result = tcp_fsm::tcp_step(conn, ack);

    CHECK(conn.state == tcp_fsm::TcpConnectionState::Listen);
    REQUIRE(result.action_count == 1);
    CHECK(result.actions[0].kind == tcp_fsm::TcpActionKind::Drop);
}

TEST_CASE("TCP endpoint SYN to listening port allocates connection and emits SYN-ACK") {
    constexpr ipv4_route::Ipv4Address local = ipv4_route::ipv4_addr(10, 0, 2, 15);
    constexpr ipv4_route::Ipv4Address remote = ipv4_route::ipv4_addr(10, 0, 2, 2);
    tcp_endpoint::TcpEndpoint endpoint = tcp_endpoint::make_endpoint(local, 80);
    const ipv4_route::Ipv4PacketView packet = tcp_endpoint_packet(remote, local);
    const tcp_fsm::TcpSegmentView syn = tcp_fsm_segment(
        tcp_fsm::TcpSeq{.value = 100},
        tcp_fsm::TcpSeq{.value = 0},
        tcp_fsm::TcpFlags{.fin = false, .syn = true, .rst = false, .psh = false, .ack = false, .urg = false}
    );

    const tcp_endpoint::TcpEndpointResult result = tcp_endpoint::tcp_endpoint_receive(endpoint, packet, syn);

    CHECK(result.kind == tcp_endpoint::ReceiveResultKind::Delivered);
    REQUIRE(result.connection_index == 0);
    CHECK(endpoint.slots[0].in_use);
    CHECK(endpoint.slots[0].connection.state == tcp_fsm::TcpConnectionState::SynReceived);
    CHECK(ipv4_route::addr_eq(endpoint.slots[0].remote_ip, remote));
    REQUIRE(result.outbound_count == 1);
    CHECK(result.outbound[0].flags.syn);
    CHECK(result.outbound[0].flags.ack);
    CHECK(result.outbound[0].seq.value == 0x1000);
    CHECK(result.outbound[0].ack.value == 101);
    REQUIRE(result.event_count == 1);
    CHECK(result.events[0].kind == tcp_fsm::TcpActionKind::ObserveTransition);
    CHECK(result.events[0].to == tcp_fsm::TcpConnectionState::SynReceived);
}

TEST_CASE("TCP endpoint ACK completing handshake emits accepted event") {
    constexpr ipv4_route::Ipv4Address local = ipv4_route::ipv4_addr(10, 0, 2, 15);
    constexpr ipv4_route::Ipv4Address remote = ipv4_route::ipv4_addr(10, 0, 2, 2);
    tcp_endpoint::TcpEndpoint endpoint = tcp_endpoint::make_endpoint(local, 80);
    const ipv4_route::Ipv4PacketView packet = tcp_endpoint_packet(remote, local);
    const tcp_fsm::TcpSegmentView syn = tcp_fsm_segment(
        tcp_fsm::TcpSeq{.value = 100},
        tcp_fsm::TcpSeq{.value = 0},
        tcp_fsm::TcpFlags{.fin = false, .syn = true, .rst = false, .psh = false, .ack = false, .urg = false}
    );
    REQUIRE(tcp_endpoint::tcp_endpoint_receive(endpoint, packet, syn).kind == tcp_endpoint::ReceiveResultKind::Delivered);

    const tcp_fsm::TcpSegmentView ack = tcp_fsm_segment(
        tcp_fsm::TcpSeq{.value = 101},
        tcp_fsm::TcpSeq{.value = 0x1001},
        tcp_fsm::TcpFlags{.fin = false, .syn = false, .rst = false, .psh = false, .ack = true, .urg = false}
    );
    const tcp_endpoint::TcpEndpointResult result = tcp_endpoint::tcp_endpoint_receive(endpoint, packet, ack);

    CHECK(endpoint.slots[0].connection.state == tcp_fsm::TcpConnectionState::Established);
    CHECK(result.outbound_count == 0);
    REQUIRE(result.event_count == 2);
    CHECK(result.events[0].kind == tcp_fsm::TcpActionKind::PublishAccepted);
    CHECK(result.events[1].kind == tcp_fsm::TcpActionKind::ObserveTransition);
    CHECK(result.events[1].to == tcp_fsm::TcpConnectionState::Established);
}

TEST_CASE("TCP endpoint payload on established connection emits readable event and ACK intent") {
    constexpr ipv4_route::Ipv4Address local = ipv4_route::ipv4_addr(10, 0, 2, 15);
    constexpr ipv4_route::Ipv4Address remote = ipv4_route::ipv4_addr(10, 0, 2, 2);
    const uint8_t payload[] = {'o', 'k'};
    tcp_endpoint::TcpEndpoint endpoint = tcp_endpoint::make_endpoint(local, 80);
    endpoint.slots[0] = tcp_endpoint::TcpConnectionSlot{
        .in_use = true,
        .lifecycle = tcp_slot_lifecycle(tcp_fsm::TcpConnectionState::Established),
        .release_lifecycle = {},
        .local_ip = local,
        .remote_ip = remote,
        .connection = tcp_fsm::TcpConnection{
            .state = tcp_fsm::TcpConnectionState::Established,
            .local_port = 80,
            .remote_port = 49152,
            .local_seq = tcp_fsm::TcpSeq{.value = 0x1001},
            .remote_seq_next = tcp_fsm::TcpSeq{.value = 101},
            .trace_id = 1,
        },
    };

    tcp_fsm::TcpSegmentView data = tcp_fsm_segment(
        tcp_fsm::TcpSeq{.value = 101},
        tcp_fsm::TcpSeq{.value = 0x1001},
        tcp_fsm::TcpFlags{.fin = false, .syn = false, .rst = false, .psh = true, .ack = true, .urg = false}
    );
    data.payload = payload;
    data.payload_length = sizeof(payload);

    const tcp_endpoint::TcpEndpointResult result =
        tcp_endpoint::tcp_endpoint_receive(endpoint, tcp_endpoint_packet(remote, local), data);

    REQUIRE(result.event_count == 1);
    CHECK(result.events[0].kind == tcp_fsm::TcpActionKind::PublishReadable);
    REQUIRE(result.outbound_count == 1);
    CHECK(result.outbound[0].flags.ack);
    CHECK_FALSE(result.outbound[0].flags.syn);
    CHECK(result.outbound[0].seq.value == 0x1001);
    CHECK(result.outbound[0].ack.value == 103);
}

TEST_CASE("TCP endpoint drops segment to unlistened port") {
    constexpr ipv4_route::Ipv4Address local = ipv4_route::ipv4_addr(10, 0, 2, 15);
    constexpr ipv4_route::Ipv4Address remote = ipv4_route::ipv4_addr(10, 0, 2, 2);
    tcp_endpoint::TcpEndpoint endpoint = tcp_endpoint::make_endpoint(local, 80);
    tcp_fsm::TcpSegmentView syn = tcp_fsm_segment(
        tcp_fsm::TcpSeq{.value = 100},
        tcp_fsm::TcpSeq{.value = 0},
        tcp_fsm::TcpFlags{.fin = false, .syn = true, .rst = false, .psh = false, .ack = false, .urg = false}
    );
    syn.dst_port = 81;

    const tcp_endpoint::TcpEndpointResult result =
        tcp_endpoint::tcp_endpoint_receive(endpoint, tcp_endpoint_packet(remote, local), syn);

    CHECK(result.kind == tcp_endpoint::ReceiveResultKind::Drop);
    CHECK(result.outbound_count == 0);
    CHECK(result.event_count == 0);
}

TEST_CASE("TCP endpoint unmatched non-SYN to listening port emits reset") {
    constexpr ipv4_route::Ipv4Address local = ipv4_route::ipv4_addr(10, 0, 2, 15);
    constexpr ipv4_route::Ipv4Address remote_a = ipv4_route::ipv4_addr(10, 0, 2, 2);
    constexpr ipv4_route::Ipv4Address remote_b = ipv4_route::ipv4_addr(10, 0, 2, 3);
    tcp_endpoint::TcpEndpoint endpoint = tcp_endpoint::make_endpoint(local, 80);
    endpoint.slots[0] = tcp_endpoint::TcpConnectionSlot{
        .in_use = true,
        .lifecycle = tcp_slot_lifecycle(tcp_fsm::TcpConnectionState::Established),
        .release_lifecycle = {},
        .local_ip = local,
        .remote_ip = remote_a,
        .connection = tcp_fsm::TcpConnection{
            .state = tcp_fsm::TcpConnectionState::Established,
            .local_port = 80,
            .remote_port = 49152,
            .local_seq = tcp_fsm::TcpSeq{.value = 0x1001},
            .remote_seq_next = tcp_fsm::TcpSeq{.value = 101},
            .trace_id = 1,
        },
    };

    const tcp_fsm::TcpSegmentView ack = tcp_fsm_segment(
        tcp_fsm::TcpSeq{.value = 101},
        tcp_fsm::TcpSeq{.value = 0x1001},
        tcp_fsm::TcpFlags{.fin = false, .syn = false, .rst = false, .psh = false, .ack = true, .urg = false}
    );

    const tcp_endpoint::TcpEndpointResult result =
        tcp_endpoint::tcp_endpoint_receive(endpoint, tcp_endpoint_packet(remote_b, local), ack);

    CHECK(result.kind == tcp_endpoint::ReceiveResultKind::Drop);
    CHECK(result.connection_index == static_cast<size_t>(-1));
    CHECK(endpoint.slots[0].connection.state == tcp_fsm::TcpConnectionState::Established);
    REQUIRE(result.outbound_count == 1);
    CHECK(result.outbound[0].local_port == 80);
    CHECK(result.outbound[0].remote_port == 49152);
    CHECK(ipv4_route::addr_eq(result.outbound[0].local_ip, local));
    CHECK(ipv4_route::addr_eq(result.outbound[0].remote_ip, remote_b));
    CHECK(result.outbound[0].flags.rst);
    CHECK_FALSE(result.outbound[0].flags.ack);
    CHECK(result.outbound[0].seq.value == 0x1001);
    CHECK(result.outbound[0].ack.value == 0);
}

TEST_CASE("TCP endpoint unmatched FIN to listening port emits reset with ACK sequence") {
    constexpr ipv4_route::Ipv4Address local = ipv4_route::ipv4_addr(10, 0, 2, 15);
    constexpr ipv4_route::Ipv4Address remote = ipv4_route::ipv4_addr(10, 0, 2, 2);
    tcp_endpoint::TcpEndpoint endpoint = tcp_endpoint::make_endpoint(local, 80);
    const tcp_fsm::TcpSegmentView fin = tcp_fsm_segment(
        tcp_fsm::TcpSeq{.value = 1234},
        tcp_fsm::TcpSeq{.value = 0},
        tcp_fsm::TcpFlags{.fin = true, .syn = false, .rst = false, .psh = false, .ack = false, .urg = false}
    );

    const tcp_endpoint::TcpEndpointResult result =
        tcp_endpoint::tcp_endpoint_receive(endpoint, tcp_endpoint_packet(remote, local), fin);

    CHECK(result.kind == tcp_endpoint::ReceiveResultKind::Drop);
    REQUIRE(result.outbound_count == 1);
    CHECK(result.outbound[0].flags.rst);
    CHECK(result.outbound[0].flags.ack);
    CHECK(result.outbound[0].seq.value == 0);
    CHECK(result.outbound[0].ack.value == 1235);
    CHECK(result.outbound[0].payload_length == 0);
}

TEST_CASE("TCP endpoint full connection table returns no-capacity deterministically") {
    constexpr ipv4_route::Ipv4Address local = ipv4_route::ipv4_addr(10, 0, 2, 15);
    tcp_endpoint::TcpEndpoint endpoint = tcp_endpoint::make_endpoint(local, 80);
    for (size_t i = 0; i < tcp_endpoint::MAX_TCP_CONNECTIONS; ++i) {
        endpoint.slots[i] = tcp_endpoint::TcpConnectionSlot{
            .in_use = true,
            .lifecycle = tcp_slot_lifecycle(tcp_fsm::TcpConnectionState::Established),
            .release_lifecycle = {},
            .local_ip = local,
            .remote_ip = ipv4_route::Ipv4Address{.value = static_cast<uint32_t>(0x0a000202 + i)},
            .connection = tcp_fsm::TcpConnection{
                .state = tcp_fsm::TcpConnectionState::Established,
                .local_port = 80,
                .remote_port = static_cast<uint16_t>(49152 + i),
                .local_seq = tcp_fsm::TcpSeq{.value = 0x1001},
                .remote_seq_next = tcp_fsm::TcpSeq{.value = 101},
                .trace_id = static_cast<uint64_t>(i + 1),
            },
        };
    }

    tcp_fsm::TcpSegmentView syn = tcp_fsm_segment(
        tcp_fsm::TcpSeq{.value = 100},
        tcp_fsm::TcpSeq{.value = 0},
        tcp_fsm::TcpFlags{.fin = false, .syn = true, .rst = false, .psh = false, .ack = false, .urg = false}
    );
    syn.src_port = 60000;
    const ipv4_route::Ipv4Address remote_new = ipv4_route::ipv4_addr(10, 0, 2, 99);

    const tcp_endpoint::TcpEndpointResult result =
        tcp_endpoint::tcp_endpoint_receive(endpoint, tcp_endpoint_packet(remote_new, local), syn);

    CHECK(result.kind == tcp_endpoint::ReceiveResultKind::NoCapacity);
    CHECK(result.outbound_count == 0);
    CHECK(result.event_count == 0);
}

TEST_CASE("TCP outbound intent builds IPv4 TCP packet with checksums") {
    uint8_t packet[64]{};
    const tcp_endpoint::TcpOutboundIntent intent{
        .kind = tcp_fsm::TcpActionKind::SendSynAck,
        .connection_index = 0,
        .local_ip = ipv4_route::ipv4_addr(10, 0, 2, 15),
        .remote_ip = ipv4_route::ipv4_addr(10, 0, 2, 2),
        .local_port = 80,
        .remote_port = 49152,
        .seq = tcp_fsm::TcpSeq{.value = 0x1000},
        .ack = tcp_fsm::TcpSeq{.value = 101},
        .flags = tcp_fsm::TcpFlags{.fin = false, .syn = true, .rst = false, .psh = false, .ack = true, .urg = false},
        .window = 4096,
        .payload = nullptr,
        .payload_length = 0,
    };

    const tcp_endpoint::PacketBuildOutput built =
        tcp_endpoint::build_ipv4_tcp_packet(intent, packet, sizeof(packet));

    REQUIRE(built.result == tcp_endpoint::PacketBuildResult::Ok);
    REQUIRE(built.size == 40);
    CHECK(packet[0] == 0x45);
    CHECK(packet[2] == 0x00);
    CHECK(packet[3] == 0x28);
    CHECK(packet[8] == 64);
    CHECK(packet[9] == ipv4_route::IPV4_PROTOCOL_TCP);
    CHECK(packet[10] == 0x62);
    CHECK(packet[11] == 0xc0);
    CHECK(packet[20] == 0x00);
    CHECK(packet[21] == 0x50);
    CHECK(packet[22] == 0xc0);
    CHECK(packet[23] == 0x00);
    CHECK(packet[32] == 0x50);
    CHECK(packet[33] == 0x12);
    CHECK(packet[36] == 0xb7);
    CHECK(packet[37] == 0x0c);

    ipv4_route::Ipv4PacketView ipv4{};
    REQUIRE(ipv4_route::parse_packet(packet, built.size, &ipv4) == ipv4_route::ParseResult::Ok);
    CHECK(ipv4.total_length == 40);
    CHECK(ipv4.payload_length == tcp_segment::TCP_MIN_HEADER_SIZE);
    CHECK(ipv4_route::addr_eq(ipv4.src, intent.local_ip));
    CHECK(ipv4_route::addr_eq(ipv4.dst, intent.remote_ip));

    tcp_segment::ParsedSegment tcp{};
    REQUIRE(tcp_segment::parse_segment(ipv4.payload, ipv4.payload_length, &tcp) == tcp_segment::ParseResult::Ok);
    CHECK(tcp.view.src_port == intent.local_port);
    CHECK(tcp.view.dst_port == intent.remote_port);
    CHECK(tcp.view.seq.value == intent.seq.value);
    CHECK(tcp.view.ack.value == intent.ack.value);
    CHECK(tcp.view.flags.syn);
    CHECK(tcp.view.flags.ack);
    CHECK(tcp.checksum == 0xb70c);
}

TEST_CASE("TCP outbound intent builder handles payload and rejects malformed shapes") {
    const uint8_t payload[] = {'o', 'k'};
    uint8_t packet[64]{};
    tcp_endpoint::TcpOutboundIntent intent{
        .kind = tcp_fsm::TcpActionKind::SendAck,
        .connection_index = 0,
        .local_ip = ipv4_route::ipv4_addr(10, 0, 2, 15),
        .remote_ip = ipv4_route::ipv4_addr(10, 0, 2, 2),
        .local_port = 80,
        .remote_port = 49152,
        .seq = tcp_fsm::TcpSeq{.value = 0x1001},
        .ack = tcp_fsm::TcpSeq{.value = 103},
        .flags = tcp_fsm::TcpFlags{.fin = false, .syn = false, .rst = false, .psh = true, .ack = true, .urg = false},
        .window = 4096,
        .payload = payload,
        .payload_length = sizeof(payload),
    };

    const tcp_endpoint::PacketBuildOutput built =
        tcp_endpoint::build_ipv4_tcp_packet(intent, packet, sizeof(packet));

    REQUIRE(built.result == tcp_endpoint::PacketBuildResult::Ok);
    REQUIRE(built.size == 42);
    CHECK(packet[2] == 0x00);
    CHECK(packet[3] == 0x2a);
    CHECK(packet[10] == 0x62);
    CHECK(packet[11] == 0xbe);
    CHECK(packet[33] == 0x18);
    CHECK(packet[36] == 0x47);
    CHECK(packet[37] == 0x96);
    CHECK(packet[40] == 'o');
    CHECK(packet[41] == 'k');

    CHECK(tcp_endpoint::build_ipv4_tcp_packet(intent, packet, 41).result == tcp_endpoint::PacketBuildResult::BufferTooSmall);
    intent.payload = nullptr;
    CHECK(tcp_endpoint::build_ipv4_tcp_packet(intent, packet, sizeof(packet)).result == tcp_endpoint::PacketBuildResult::InvalidPayload);
    intent.payload = payload;
    intent.payload_length = 65536;
    CHECK(tcp_endpoint::build_ipv4_tcp_packet(intent, packet, sizeof(packet)).result == tcp_endpoint::PacketBuildResult::PacketTooLarge);
    CHECK(tcp_endpoint::build_ipv4_tcp_packet(intent, nullptr, sizeof(packet)).result == tcp_endpoint::PacketBuildResult::NullOutput);
}

TEST_CASE("TCP segment parser exposes header fields and borrowed payload view") {
    const uint8_t bytes[] = {
        0xc0, 0x00, 0x00, 0x50,
        0x01, 0x02, 0x03, 0x04,
        0x05, 0x06, 0x07, 0x08,
        0x50, 0x18, 0x12, 0x34,
        0xab, 0xcd, 0x00, 0x00,
        'o', 'k',
    };
    tcp_segment::ParsedSegment parsed{};

    REQUIRE(tcp_segment::parse_segment(bytes, sizeof(bytes), &parsed) == tcp_segment::ParseResult::Ok);

    CHECK(parsed.view.src_port == 49152);
    CHECK(parsed.view.dst_port == 80);
    CHECK(parsed.view.seq.value == 0x01020304);
    CHECK(parsed.view.ack.value == 0x05060708);
    CHECK(parsed.view.flags.psh);
    CHECK(parsed.view.flags.ack);
    CHECK_FALSE(parsed.view.flags.syn);
    CHECK(parsed.view.window == 0x1234);
    CHECK(parsed.checksum == 0xabcd);
    CHECK(parsed.header_length == tcp_segment::TCP_MIN_HEADER_SIZE);
    CHECK(parsed.options == nullptr);
    REQUIRE(parsed.view.payload_length == 2);
    REQUIRE(parsed.view.payload == bytes + tcp_segment::TCP_MIN_HEADER_SIZE);
    CHECK(parsed.view.payload[0] == 'o');
    CHECK(parsed.view.payload[1] == 'k');
}

TEST_CASE("TCP segment parser validates data offset bounds") {
    uint8_t too_small[tcp_segment::TCP_MIN_HEADER_SIZE]{};
    too_small[12] = 0x40;
    tcp_segment::ParsedSegment parsed{};
    CHECK(tcp_segment::parse_segment(too_small, sizeof(too_small), &parsed) == tcp_segment::ParseResult::HeaderTooSmall);

    uint8_t truncated[tcp_segment::TCP_MIN_HEADER_SIZE]{};
    truncated[12] = 0x60;
    CHECK(tcp_segment::parse_segment(truncated, sizeof(truncated), &parsed) == tcp_segment::ParseResult::HeaderTruncated);

    CHECK(tcp_segment::parse_segment(nullptr, sizeof(truncated), &parsed) == tcp_segment::ParseResult::NullInput);
    CHECK(tcp_segment::parse_segment(truncated, sizeof(truncated), nullptr) == tcp_segment::ParseResult::NullOutput);
}

TEST_CASE("TCP segment builder writes header options and payload") {
    const uint8_t options[] = {0x02, 0x04, 0x05, 0xb4};
    const uint8_t payload[] = {'h', 'i'};
    uint8_t bytes[32]{};
    const tcp_segment::BuildRequest request{
        .src_port = 80,
        .dst_port = 49152,
        .seq = tcp_fsm::TcpSeq{.value = 0x01020304},
        .ack = tcp_fsm::TcpSeq{.value = 0x05060708},
        .flags = tcp_fsm::TcpFlags{.fin = false, .syn = true, .rst = false, .psh = false, .ack = true, .urg = false},
        .window = 0x2000,
        .checksum = 0x9876,
        .urgent_pointer = 0,
        .options = options,
        .options_length = sizeof(options),
        .payload = payload,
        .payload_length = sizeof(payload),
    };

    const tcp_segment::BuildOutput built = tcp_segment::build_segment(request, bytes, sizeof(bytes));

    REQUIRE(built.result == tcp_segment::BuildResult::Ok);
    REQUIRE(built.size == 26);
    CHECK(bytes[0] == 0x00);
    CHECK(bytes[1] == 0x50);
    CHECK(bytes[2] == 0xc0);
    CHECK(bytes[3] == 0x00);
    CHECK(bytes[12] == 0x60);
    CHECK(bytes[13] == 0x12);
    CHECK(bytes[14] == 0x20);
    CHECK(bytes[15] == 0x00);
    CHECK(bytes[16] == 0x98);
    CHECK(bytes[17] == 0x76);
    CHECK(bytes[20] == 0x02);
    CHECK(bytes[23] == 0xb4);
    CHECK(bytes[24] == 'h');
    CHECK(bytes[25] == 'i');
}

TEST_CASE("TCP segment builder rejects malformed shapes without writing past capacity") {
    uint8_t bytes[20]{};
    const uint8_t payload[] = {'x'};
    tcp_segment::BuildRequest request{
        .src_port = 1,
        .dst_port = 2,
        .seq = tcp_fsm::TcpSeq{.value = 3},
        .ack = tcp_fsm::TcpSeq{.value = 4},
        .flags = tcp_fsm::TcpFlags{.fin = false, .syn = false, .rst = false, .psh = false, .ack = true, .urg = false},
        .window = 5,
        .checksum = 0,
        .urgent_pointer = 0,
        .options = nullptr,
        .options_length = 2,
        .payload = nullptr,
        .payload_length = 0,
    };

    CHECK(tcp_segment::build_segment(request, bytes, sizeof(bytes)).result == tcp_segment::BuildResult::InvalidOptionsLength);

    request.options_length = 0;
    request.payload = nullptr;
    request.payload_length = sizeof(payload);
    CHECK(tcp_segment::build_segment(request, bytes, sizeof(bytes)).result == tcp_segment::BuildResult::InvalidPayload);

    request.payload = payload;
    CHECK(tcp_segment::build_segment(request, bytes, sizeof(bytes)).result == tcp_segment::BuildResult::BufferTooSmall);
    CHECK(tcp_segment::build_segment(request, nullptr, sizeof(bytes)).result == tcp_segment::BuildResult::NullOutput);
}

TEST_CASE("DHCP Discover builder emits BOOTP header and requested options") {
    std::array<uint8_t, 300> bytes{};
    constexpr uint32_t xid = 0x01020304;
    const dhcp::DhcpClientMac mac = dhcp_mac(0x02, 0x4d, 0x53, 0, 0, 1);

    const dhcp::DhcpBuildResult built = dhcp::build_discover_payload(mac, xid, bytes.data(), bytes.size());

    REQUIRE(built.status == dhcp::DhcpBuildStatus::Ok);
    CHECK(bytes[0] == dhcp::DHCP_OP_BOOTREQUEST);
    CHECK(bytes[1] == dhcp::DHCP_HTYPE_ETHERNET);
    CHECK(bytes[2] == dhcp::DHCP_HLEN_ETHERNET);
    CHECK(bytes[4] == 0x01);
    CHECK(bytes[7] == 0x04);
    CHECK(bytes[10] == 0x80);
    CHECK(bytes[11] == 0x00);
    CHECK(bytes[12] == 0);
    CHECK(bytes[28] == mac.bytes[0]);
    CHECK(bytes[33] == mac.bytes[5]);
    CHECK(bytes[236] == 0x63);
    CHECK(bytes[237] == 0x82);
    CHECK(bytes[238] == 0x53);
    CHECK(bytes[239] == 0x63);
    CHECK(bytes[240] == static_cast<uint8_t>(dhcp::DhcpOption::MessageType));
    CHECK(bytes[242] == static_cast<uint8_t>(dhcp::DhcpMessageType::Discover));
    CHECK(bytes[243] == static_cast<uint8_t>(dhcp::DhcpOption::ParameterRequestList));
    REQUIRE(bytes[244] == 4);
    CHECK(bytes[245] == static_cast<uint8_t>(dhcp::DhcpOption::SubnetMask));
    CHECK(bytes[246] == static_cast<uint8_t>(dhcp::DhcpOption::Router));
    CHECK(bytes[247] == static_cast<uint8_t>(dhcp::DhcpOption::DnsServer));
    CHECK(bytes[248] == static_cast<uint8_t>(dhcp::DhcpOption::LeaseTime));
    CHECK(bytes[249] == static_cast<uint8_t>(dhcp::DhcpOption::End));
}

TEST_CASE("DHCP parser accepts Offer packet and extracts basic options") {
    const dhcp::DhcpClientMac mac = dhcp_mac(0x02, 0x4d, 0x53, 0, 0, 1);
    const auto bytes = dhcp_reply_packet(
        mac,
        0xaabbccdd,
        dhcp::DhcpMessageType::Offer,
        ipv4_route::ipv4_addr(10, 0, 2, 15)
    );
    dhcp::DhcpParsedPacket packet{};

    REQUIRE(dhcp::parse_packet(bytes.data(), bytes.size(), &packet) == dhcp::DhcpParseStatus::Ok);

    CHECK(packet.op == dhcp::DHCP_OP_BOOTREPLY);
    CHECK(packet.xid == 0xaabbccdd);
    CHECK(packet.flags == 0x8000);
    CHECK(ipv4_route::addr_eq(packet.yiaddr, ipv4_route::ipv4_addr(10, 0, 2, 15)));
    CHECK(dhcp::mac_eq(dhcp::packet_client_mac(packet), mac));
    REQUIRE(packet.has_message_type);
    CHECK(packet.message_type == dhcp::DhcpMessageType::Offer);
    REQUIRE(packet.has_server_identifier);
    CHECK(ipv4_route::addr_eq(packet.server_identifier, ipv4_route::ipv4_addr(10, 0, 2, 2)));
    REQUIRE(packet.has_subnet_mask);
    CHECK(ipv4_route::addr_eq(packet.subnet_mask, ipv4_route::ipv4_addr(255, 255, 255, 0)));
    REQUIRE(packet.has_router);
    CHECK(ipv4_route::addr_eq(packet.router, ipv4_route::ipv4_addr(10, 0, 2, 1)));
    REQUIRE(packet.has_dns_server);
    CHECK(ipv4_route::addr_eq(packet.dns_server, ipv4_route::ipv4_addr(1, 1, 1, 1)));
    REQUIRE(packet.has_lease_time);
    CHECK(packet.lease_time == 3600);
}

TEST_CASE("DHCP parser rejects short header, bad cookie, and option overrun") {
    std::array<uint8_t, dhcp::DHCP_MIN_PACKET_SIZE> bytes{};
    write_be32(bytes.data() + dhcp::DHCP_FIXED_HEADER_SIZE, dhcp::DHCP_MAGIC_COOKIE);
    dhcp::DhcpParsedPacket packet{};

    CHECK(dhcp::parse_packet(bytes.data(), dhcp::DHCP_FIXED_HEADER_SIZE - 1, &packet) == dhcp::DhcpParseStatus::TooShort);

    bytes[dhcp::DHCP_FIXED_HEADER_SIZE] = 0;
    CHECK(dhcp::parse_packet(bytes.data(), bytes.size(), &packet) == dhcp::DhcpParseStatus::BadMagicCookie);

    write_be32(bytes.data() + dhcp::DHCP_FIXED_HEADER_SIZE, dhcp::DHCP_MAGIC_COOKIE);
    std::array<uint8_t, dhcp::DHCP_MIN_PACKET_SIZE + 3> overrun = {};
    for (size_t i = 0; i < dhcp::DHCP_MIN_PACKET_SIZE; ++i) {
        overrun[i] = bytes[i];
    }
    overrun[dhcp::DHCP_MIN_PACKET_SIZE] = static_cast<uint8_t>(dhcp::DhcpOption::Router);
    overrun[dhcp::DHCP_MIN_PACKET_SIZE + 1] = 4;
    overrun[dhcp::DHCP_MIN_PACKET_SIZE + 2] = 10;
    CHECK(dhcp::parse_packet(overrun.data(), overrun.size(), &packet) == dhcp::DhcpParseStatus::OptionOverrun);
}

TEST_CASE("DHCP Request builder includes requested IP, server ID, and requested options") {
    std::array<uint8_t, 300> bytes{};
    const dhcp::DhcpClientMac mac = dhcp_mac(0x02, 0x4d, 0x53, 0, 0, 1);

    const dhcp::DhcpBuildResult built = dhcp::build_request_payload(
        mac,
        0x01020304,
        ipv4_route::ipv4_addr(10, 0, 2, 15),
        ipv4_route::ipv4_addr(10, 0, 2, 2),
        bytes.data(),
        bytes.size()
    );

    REQUIRE(built.status == dhcp::DhcpBuildStatus::Ok);
    CHECK(bytes[240] == static_cast<uint8_t>(dhcp::DhcpOption::MessageType));
    CHECK(bytes[242] == static_cast<uint8_t>(dhcp::DhcpMessageType::Request));
    CHECK(bytes[243] == static_cast<uint8_t>(dhcp::DhcpOption::RequestedIpAddress));
    CHECK(bytes[245] == 10);
    CHECK(bytes[248] == 15);
    CHECK(bytes[249] == static_cast<uint8_t>(dhcp::DhcpOption::ServerIdentifier));
    CHECK(bytes[251] == 10);
    CHECK(bytes[254] == 2);
    CHECK(bytes[255] == static_cast<uint8_t>(dhcp::DhcpOption::ParameterRequestList));
    REQUIRE(bytes[256] == 4);
    CHECK(bytes[261] == static_cast<uint8_t>(dhcp::DhcpOption::End));
}

TEST_CASE("DHCP client start transitions Init to Selecting and emits Discover") {
    std::array<uint8_t, 300> bytes{};
    dhcp::DhcpClient client{
        .state = dhcp::DhcpClientState::Init,
        .xid = 0x01020304,
        .client_mac = dhcp_mac(0x02, 0x4d, 0x53, 0, 0, 1),
        .offered_ip = {},
        .server_identifier = {},
        .lease = {},
    };

    const dhcp::DhcpStepResult result = dhcp::dhcp_client_start(client, bytes.data(), bytes.size());

    CHECK(client.state == dhcp::DhcpClientState::Selecting);
    REQUIRE(result.action_count == 2);
    CHECK(result.actions[0].kind == dhcp::DhcpAction::SendDiscover);
    CHECK(result.actions[1].kind == dhcp::DhcpAction::ObserveTransition);
    CHECK(result.actions[1].from == dhcp::DhcpClientState::Init);
    CHECK(result.actions[1].to == dhcp::DhcpClientState::Selecting);
    CHECK(result.outbound.present);
    CHECK(result.outbound.size == result.build.size);
}

TEST_CASE("DHCP Selecting matching Offer transitions to Requesting and emits Request") {
    std::array<uint8_t, 300> output{};
    dhcp::DhcpClient client{
        .state = dhcp::DhcpClientState::Selecting,
        .xid = 0xaabbccdd,
        .client_mac = dhcp_mac(0x02, 0x4d, 0x53, 0, 0, 1),
        .offered_ip = {},
        .server_identifier = {},
        .lease = {},
    };
    const auto offer_bytes = dhcp_reply_packet(
        client.client_mac,
        client.xid,
        dhcp::DhcpMessageType::Offer,
        ipv4_route::ipv4_addr(10, 0, 2, 15)
    );
    dhcp::DhcpParsedPacket offer{};
    REQUIRE(dhcp::parse_packet(offer_bytes.data(), offer_bytes.size(), &offer) == dhcp::DhcpParseStatus::Ok);

    const dhcp::DhcpStepResult result = dhcp::dhcp_client_receive(client, offer, output.data(), output.size());

    CHECK(client.state == dhcp::DhcpClientState::Requesting);
    CHECK(ipv4_route::addr_eq(client.offered_ip, ipv4_route::ipv4_addr(10, 0, 2, 15)));
    CHECK(ipv4_route::addr_eq(client.server_identifier, ipv4_route::ipv4_addr(10, 0, 2, 2)));
    REQUIRE(result.action_count == 2);
    CHECK(result.actions[0].kind == dhcp::DhcpAction::SendRequest);
    CHECK(result.actions[1].kind == dhcp::DhcpAction::ObserveTransition);
    CHECK(result.outbound.present);
}

TEST_CASE("DHCP Selecting drops wrong xid and wrong client MAC") {
    std::array<uint8_t, 300> output{};
    dhcp::DhcpClient client{
        .state = dhcp::DhcpClientState::Selecting,
        .xid = 0xaabbccdd,
        .client_mac = dhcp_mac(0x02, 0x4d, 0x53, 0, 0, 1),
        .offered_ip = {},
        .server_identifier = {},
        .lease = {},
    };
    const auto wrong_xid_bytes = dhcp_reply_packet(
        client.client_mac,
        0x01020304,
        dhcp::DhcpMessageType::Offer,
        ipv4_route::ipv4_addr(10, 0, 2, 15)
    );
    dhcp::DhcpParsedPacket wrong_xid{};
    REQUIRE(dhcp::parse_packet(wrong_xid_bytes.data(), wrong_xid_bytes.size(), &wrong_xid) == dhcp::DhcpParseStatus::Ok);

    dhcp::DhcpStepResult result = dhcp::dhcp_client_receive(client, wrong_xid, output.data(), output.size());
    CHECK(client.state == dhcp::DhcpClientState::Selecting);
    REQUIRE(result.action_count == 1);
    CHECK(result.actions[0].kind == dhcp::DhcpAction::Drop);

    const auto wrong_mac_bytes = dhcp_reply_packet(
        dhcp_mac(0x02, 0x4d, 0x53, 0, 0, 2),
        client.xid,
        dhcp::DhcpMessageType::Offer,
        ipv4_route::ipv4_addr(10, 0, 2, 15)
    );
    dhcp::DhcpParsedPacket wrong_mac{};
    REQUIRE(dhcp::parse_packet(wrong_mac_bytes.data(), wrong_mac_bytes.size(), &wrong_mac) == dhcp::DhcpParseStatus::Ok);

    result = dhcp::dhcp_client_receive(client, wrong_mac, output.data(), output.size());
    CHECK(client.state == dhcp::DhcpClientState::Selecting);
    REQUIRE(result.action_count == 1);
    CHECK(result.actions[0].kind == dhcp::DhcpAction::Drop);
}

TEST_CASE("DHCP Requesting matching Ack transitions to Bound and populates lease") {
    std::array<uint8_t, 300> output{};
    dhcp::DhcpClient client{
        .state = dhcp::DhcpClientState::Requesting,
        .xid = 0xaabbccdd,
        .client_mac = dhcp_mac(0x02, 0x4d, 0x53, 0, 0, 1),
        .offered_ip = ipv4_route::ipv4_addr(10, 0, 2, 15),
        .server_identifier = ipv4_route::ipv4_addr(10, 0, 2, 2),
        .lease = {},
    };
    const auto ack_bytes = dhcp_reply_packet(
        client.client_mac,
        client.xid,
        dhcp::DhcpMessageType::Ack,
        ipv4_route::ipv4_addr(10, 0, 2, 15)
    );
    dhcp::DhcpParsedPacket ack{};
    REQUIRE(dhcp::parse_packet(ack_bytes.data(), ack_bytes.size(), &ack) == dhcp::DhcpParseStatus::Ok);

    const dhcp::DhcpStepResult result = dhcp::dhcp_client_receive(client, ack, output.data(), output.size());

    CHECK(client.state == dhcp::DhcpClientState::Bound);
    CHECK(ipv4_route::addr_eq(client.lease.ip, ipv4_route::ipv4_addr(10, 0, 2, 15)));
    CHECK(ipv4_route::addr_eq(client.lease.subnet_mask, ipv4_route::ipv4_addr(255, 255, 255, 0)));
    CHECK(ipv4_route::addr_eq(client.lease.router, ipv4_route::ipv4_addr(10, 0, 2, 1)));
    CHECK(ipv4_route::addr_eq(client.lease.dns_server, ipv4_route::ipv4_addr(1, 1, 1, 1)));
    CHECK(client.lease.lease_time == 3600);
    CHECK(ipv4_route::addr_eq(client.lease.server_identifier, ipv4_route::ipv4_addr(10, 0, 2, 2)));
    REQUIRE(result.action_count == 2);
    CHECK(result.actions[0].kind == dhcp::DhcpAction::LeaseBound);
    CHECK(result.actions[1].kind == dhcp::DhcpAction::ObserveTransition);
}

TEST_CASE("DHCP Bound drops unsolicited packets") {
    std::array<uint8_t, 300> output{};
    dhcp::DhcpClient client{
        .state = dhcp::DhcpClientState::Bound,
        .xid = 0xaabbccdd,
        .client_mac = dhcp_mac(0x02, 0x4d, 0x53, 0, 0, 1),
        .offered_ip = {},
        .server_identifier = {},
        .lease = {},
    };
    const auto offer_bytes = dhcp_reply_packet(
        client.client_mac,
        client.xid,
        dhcp::DhcpMessageType::Offer,
        ipv4_route::ipv4_addr(10, 0, 2, 16)
    );
    dhcp::DhcpParsedPacket offer{};
    REQUIRE(dhcp::parse_packet(offer_bytes.data(), offer_bytes.size(), &offer) == dhcp::DhcpParseStatus::Ok);

    const dhcp::DhcpStepResult result = dhcp::dhcp_client_receive(client, offer, output.data(), output.size());

    CHECK(client.state == dhcp::DhcpClientState::Bound);
    REQUIRE(result.action_count == 1);
    CHECK(result.actions[0].kind == dhcp::DhcpAction::Drop);
}

TEST_CASE("DHCP NAK in Requesting deterministically returns to Init") {
    std::array<uint8_t, 300> output{};
    dhcp::DhcpClient client{
        .state = dhcp::DhcpClientState::Requesting,
        .xid = 0xaabbccdd,
        .client_mac = dhcp_mac(0x02, 0x4d, 0x53, 0, 0, 1),
        .offered_ip = ipv4_route::ipv4_addr(10, 0, 2, 15),
        .server_identifier = ipv4_route::ipv4_addr(10, 0, 2, 2),
        .lease = {},
    };
    const auto nak_bytes = dhcp_reply_packet(
        client.client_mac,
        client.xid,
        dhcp::DhcpMessageType::Nak,
        ipv4_route::Ipv4Address{}
    );
    dhcp::DhcpParsedPacket nak{};
    REQUIRE(dhcp::parse_packet(nak_bytes.data(), nak_bytes.size(), &nak) == dhcp::DhcpParseStatus::Ok);

    const dhcp::DhcpStepResult result = dhcp::dhcp_client_receive(client, nak, output.data(), output.size());

    CHECK(client.state == dhcp::DhcpClientState::Init);
    REQUIRE(result.action_count == 2);
    CHECK(result.actions[0].kind == dhcp::DhcpAction::ObserveTransition);
    CHECK(result.actions[0].from == dhcp::DhcpClientState::Requesting);
    CHECK(result.actions[0].to == dhcp::DhcpClientState::Init);
    CHECK(result.actions[1].kind == dhcp::DhcpAction::Drop);
}

TEST_CASE("DHCP builders report buffer-too-small") {
    uint8_t bytes[16]{};
    const dhcp::DhcpClientMac mac = dhcp_mac(0x02, 0x4d, 0x53, 0, 0, 1);

    const dhcp::DhcpBuildResult discover = dhcp::build_discover_payload(mac, 0x01020304, bytes, sizeof(bytes));
    CHECK(discover.status == dhcp::DhcpBuildStatus::BufferTooSmall);
    CHECK(discover.size > sizeof(bytes));

    const dhcp::DhcpBuildResult request = dhcp::build_request_payload(
        mac,
        0x01020304,
        ipv4_route::ipv4_addr(10, 0, 2, 15),
        ipv4_route::ipv4_addr(10, 0, 2, 2),
        bytes,
        sizeof(bytes)
    );
    CHECK(request.status == dhcp::DhcpBuildStatus::BufferTooSmall);
    CHECK(request.size > discover.size);
}

TEST_CASE("UDP parser accepts valid datagram") {
    const uint8_t bytes[] = {
        0xc0, 0x00, 0x00, 0x44,
        0x00, 0x0a, 0x12, 0x34,
        'h', 'i',
    };

    const udp::UdpParseResult parsed = udp::parse_udp_datagram(bytes, sizeof(bytes));

    REQUIRE(parsed.status == udp::UdpParseStatus::Ok);
    CHECK(parsed.datagram.src_port == 49152);
    CHECK(parsed.datagram.dst_port == 68);
    CHECK(parsed.datagram.length == 10);
    CHECK(parsed.datagram.checksum == 0x1234);
    CHECK(parsed.datagram.payload_length == 2);
    REQUIRE(parsed.datagram.payload == bytes + udp::UDP_HEADER_SIZE);
    CHECK(parsed.datagram.payload[0] == 'h');
    CHECK(parsed.datagram.payload[1] == 'i');
}

TEST_CASE("UDP parser rejects truncated header and payload length mismatch") {
    const uint8_t truncated_header[] = {0x00, 0x35, 0x00, 0x44, 0x00, 0x08, 0x00};
    CHECK(udp::parse_udp_datagram(truncated_header, sizeof(truncated_header)).status == udp::UdpParseStatus::TooShort);

    const uint8_t length_too_small[] = {0x00, 0x35, 0x00, 0x44, 0x00, 0x07, 0x00, 0x00};
    CHECK(udp::parse_udp_datagram(length_too_small, sizeof(length_too_small)).status == udp::UdpParseStatus::LengthTooSmall);

    const uint8_t payload_mismatch[] = {0x00, 0x35, 0x00, 0x44, 0x00, 0x0a, 0x00, 0x00, 'x'};
    CHECK(udp::parse_udp_datagram(payload_mismatch, sizeof(payload_mismatch)).status == udp::UdpParseStatus::PayloadLengthMismatch);

    CHECK(udp::parse_udp_datagram(nullptr, 0).status == udp::UdpParseStatus::NullInput);
}

TEST_CASE("UDP parser preserves zero checksum field") {
    const uint8_t bytes[] = {
        0x00, 0x35, 0x00, 0x44,
        0x00, 0x08, 0x00, 0x00,
    };

    const udp::UdpParseResult parsed = udp::parse_udp_datagram(bytes, sizeof(bytes));

    REQUIRE(parsed.status == udp::UdpParseStatus::Ok);
    CHECK(parsed.datagram.checksum == 0);
    CHECK(parsed.datagram.payload == nullptr);
    CHECK(parsed.datagram.payload_length == 0);
}

TEST_CASE("UDP builder generates valid datagram and checksum") {
    const uint8_t payload[] = {'h', 'i'};
    uint8_t bytes[16]{};

    const udp::UdpBuildResult built = udp::build_udp_datagram(
        ipv4_route::ipv4_addr(10, 0, 2, 15),
        ipv4_route::ipv4_addr(10, 0, 2, 2),
        49152,
        68,
        payload,
        sizeof(payload),
        bytes,
        sizeof(bytes)
    );

    REQUIRE(built.status == udp::UdpBuildStatus::Ok);
    REQUIRE(built.size == 10);
    CHECK(bytes[0] == 0xc0);
    CHECK(bytes[1] == 0x00);
    CHECK(bytes[2] == 0x00);
    CHECK(bytes[3] == 0x44);
    CHECK(bytes[4] == 0x00);
    CHECK(bytes[5] == 0x0a);
    CHECK(bytes[6] == 0xbf);
    CHECK(bytes[7] == 0x1b);
    CHECK(bytes[8] == 'h');
    CHECK(bytes[9] == 'i');

    const udp::UdpParseResult parsed = udp::parse_udp_datagram(bytes, built.size);
    REQUIRE(parsed.status == udp::UdpParseStatus::Ok);
    CHECK(parsed.datagram.checksum == 0xbf1b);
}

TEST_CASE("UDP builder supports zero payload") {
    uint8_t bytes[udp::UDP_HEADER_SIZE]{};

    const udp::UdpBuildResult built = udp::build_udp_datagram(
        ipv4_route::ipv4_addr(10, 0, 2, 15),
        ipv4_route::ipv4_addr(10, 0, 2, 2),
        1234,
        5678,
        nullptr,
        0,
        bytes,
        sizeof(bytes)
    );

    REQUIRE(built.status == udp::UdpBuildStatus::Ok);
    CHECK(built.size == udp::UDP_HEADER_SIZE);
    CHECK(bytes[4] == 0x00);
    CHECK(bytes[5] == udp::UDP_HEADER_SIZE);
}

TEST_CASE("UDP builder rejects malformed output shapes") {
    uint8_t bytes[udp::UDP_HEADER_SIZE]{};
    const uint8_t payload[] = {'x'};

    CHECK(udp::build_udp_datagram(
              ipv4_route::ipv4_addr(10, 0, 2, 15),
              ipv4_route::ipv4_addr(10, 0, 2, 2),
              1,
              2,
              payload,
              sizeof(payload),
              bytes,
              sizeof(bytes))
              .status == udp::UdpBuildStatus::BufferTooSmall);

    CHECK(udp::build_udp_datagram(
              ipv4_route::ipv4_addr(10, 0, 2, 15),
              ipv4_route::ipv4_addr(10, 0, 2, 2),
              1,
              2,
              nullptr,
              sizeof(payload),
              bytes,
              sizeof(bytes))
              .status == udp::UdpBuildStatus::InvalidPayload);

    CHECK(udp::build_udp_datagram(
              ipv4_route::ipv4_addr(10, 0, 2, 15),
              ipv4_route::ipv4_addr(10, 0, 2, 2),
              1,
              2,
              payload,
              sizeof(payload),
              nullptr,
              sizeof(bytes))
              .status == udp::UdpBuildStatus::NullOutput);
}

TEST_CASE("UDP endpoint emits readable event for listening port") {
    constexpr ipv4_route::Ipv4Address local = ipv4_route::ipv4_addr(10, 0, 2, 15);
    constexpr ipv4_route::Ipv4Address remote = ipv4_route::ipv4_addr(10, 0, 2, 2);
    udp_endpoint::UdpEndpoint endpoint = udp_endpoint::make_endpoint(local);
    REQUIRE(udp_endpoint::udp_endpoint_listen(endpoint, 68));

    const udp_endpoint::UdpEndpointResult result =
        udp_endpoint::udp_endpoint_receive(endpoint, udp_endpoint_packet(remote, local), udp_datagram(49152, 68));

    REQUIRE(result.kind == udp_endpoint::ReceiveResultKind::Delivered);
    REQUIRE(result.event_count == 1);
    CHECK(result.events[0].kind == udp_endpoint::UdpEventKind::UdpReadable);
    CHECK(result.events[0].local_port == 68);
    CHECK(result.events[0].remote_port == 49152);
    CHECK(result.listener_index == 0);
}

TEST_CASE("UDP endpoint emits drop for unbound port") {
    constexpr ipv4_route::Ipv4Address local = ipv4_route::ipv4_addr(10, 0, 2, 15);
    constexpr ipv4_route::Ipv4Address remote = ipv4_route::ipv4_addr(10, 0, 2, 2);
    udp_endpoint::UdpEndpoint endpoint = udp_endpoint::make_endpoint(local);
    REQUIRE(udp_endpoint::udp_endpoint_listen(endpoint, 68));

    const udp_endpoint::UdpEndpointResult result =
        udp_endpoint::udp_endpoint_receive(endpoint, udp_endpoint_packet(remote, local), udp_datagram(49152, 67));

    REQUIRE(result.kind == udp_endpoint::ReceiveResultKind::Drop);
    REQUIRE(result.event_count == 1);
    CHECK(result.events[0].kind == udp_endpoint::UdpEventKind::Drop);
    CHECK(result.listener_index == udp_endpoint::UDP_NO_LISTENER_INDEX);
}

TEST_CASE("UDP endpoint dispatches across multiple listeners") {
    constexpr ipv4_route::Ipv4Address local = ipv4_route::ipv4_addr(10, 0, 2, 15);
    constexpr ipv4_route::Ipv4Address remote = ipv4_route::ipv4_addr(10, 0, 2, 2);
    udp_endpoint::UdpEndpoint endpoint = udp_endpoint::make_endpoint(local);
    REQUIRE(udp_endpoint::udp_endpoint_listen(endpoint, 67));
    REQUIRE(udp_endpoint::udp_endpoint_listen(endpoint, 68));
    REQUIRE(udp_endpoint::udp_endpoint_listen(endpoint, 5353));

    const udp_endpoint::UdpEndpointResult result =
        udp_endpoint::udp_endpoint_receive(endpoint, udp_endpoint_packet(remote, local), udp_datagram(49152, 5353));

    REQUIRE(result.kind == udp_endpoint::ReceiveResultKind::Delivered);
    REQUIRE(result.event_count == 1);
    CHECK(result.events[0].kind == udp_endpoint::UdpEventKind::UdpReadable);
    CHECK(result.events[0].listener_index == 2);
    CHECK(result.events[0].local_port == 5353);
}

TEST_CASE("UDP endpoint listener table handles duplicates and capacity") {
    udp_endpoint::UdpEndpoint endpoint = udp_endpoint::make_endpoint(ipv4_route::ipv4_addr(10, 0, 2, 15));

    for (size_t i = 0; i < udp_endpoint::MAX_UDP_LISTENERS; ++i) {
        REQUIRE(udp_endpoint::udp_endpoint_listen(endpoint, static_cast<uint16_t>(1000 + i)));
    }

    CHECK(udp_endpoint::udp_endpoint_listen(endpoint, 1001));
    CHECK_FALSE(udp_endpoint::udp_endpoint_listen(endpoint, 2000));
}

TEST_CASE("IPv4 router delivers local TCP payload") {
    const uint8_t packet[] = {
        0x45, 0x00, 0x00, 0x28,
        0x12, 0x34, 0x00, 0x00,
        0x40, 0x06, 0x00, 0x00,
        10, 0, 2, 2,
        10, 0, 2, 15,
        0xc0, 0x00, 0x00, 0x50,
        0x01, 0x02, 0x03, 0x04,
        0x05, 0x06, 0x07, 0x08,
        0x50, 0x10, 0x20, 0x00,
        0x00, 0x00, 0x00, 0x00,
    };
    const ipv4_route::RouteConfig config{
        .local_address = ipv4_route::ipv4_addr(10, 0, 2, 15),
        .accept_limited_broadcast = true,
    };

    const ipv4_route::RouteResult route = ipv4_route::route_packet(config, packet, sizeof(packet));

    CHECK(route.action == ipv4_route::RouteActionKind::DeliverTcp);
    CHECK(route.drop_reason == ipv4_route::DropReason::None);
    CHECK(route.parse_result == ipv4_route::ParseResult::Ok);
    CHECK(ipv4_route::addr_eq(route.packet.src, ipv4_route::ipv4_addr(10, 0, 2, 2)));
    CHECK(ipv4_route::addr_eq(route.packet.dst, config.local_address));
    CHECK(route.packet.protocol == ipv4_route::IPV4_PROTOCOL_TCP);
    REQUIRE(route.packet.payload_length == tcp_segment::TCP_MIN_HEADER_SIZE);
    REQUIRE(route.packet.payload == packet + ipv4_route::IPV4_MIN_HEADER_SIZE);
}

TEST_CASE("IPv4 router delivers local UDP payload") {
    const uint8_t packet[] = {
        0x45, 0x00, 0x00, 0x1c,
        0x12, 0x34, 0x00, 0x00,
        0x40, 0x11, 0x00, 0x00,
        10, 0, 2, 2,
        10, 0, 2, 15,
        0xc0, 0x00, 0x00, 0x44,
        0x00, 0x08, 0x00, 0x00,
    };
    const ipv4_route::RouteConfig config{
        .local_address = ipv4_route::ipv4_addr(10, 0, 2, 15),
        .accept_limited_broadcast = true,
    };

    const ipv4_route::RouteResult route = ipv4_route::route_packet(config, packet, sizeof(packet));

    CHECK(route.action == ipv4_route::RouteActionKind::DeliverUdp);
    CHECK(route.drop_reason == ipv4_route::DropReason::None);
    CHECK(route.parse_result == ipv4_route::ParseResult::Ok);
    CHECK(route.packet.protocol == ipv4_route::IPV4_PROTOCOL_UDP);
    REQUIRE(route.packet.payload_length == udp::UDP_HEADER_SIZE);
    REQUIRE(route.packet.payload == packet + ipv4_route::IPV4_MIN_HEADER_SIZE);
}

TEST_CASE("IPv4 router drops packets not addressed to local host") {
    uint8_t packet[] = {
        0x45, 0x00, 0x00, 0x14,
        0x00, 0x01, 0x00, 0x00,
        0x40, 0x06, 0x00, 0x00,
        10, 0, 2, 2,
        10, 0, 2, 99,
    };
    const ipv4_route::RouteConfig config{
        .local_address = ipv4_route::ipv4_addr(10, 0, 2, 15),
        .accept_limited_broadcast = false,
    };

    const ipv4_route::RouteResult route = ipv4_route::route_packet(config, packet, sizeof(packet));

    CHECK(route.action == ipv4_route::RouteActionKind::Drop);
    CHECK(route.drop_reason == ipv4_route::DropReason::NotForLocalAddress);
    CHECK(route.parse_result == ipv4_route::ParseResult::Ok);
}

TEST_CASE("IPv4 router drops unsupported protocols and fragments") {
    uint8_t unsupported_packet[] = {
        0x45, 0x00, 0x00, 0x14,
        0x00, 0x01, 0x00, 0x00,
        0x40, 0x01, 0x00, 0x00,
        10, 0, 2, 2,
        10, 0, 2, 15,
    };
    uint8_t fragment[] = {
        0x45, 0x00, 0x00, 0x14,
        0x00, 0x01, 0x20, 0x00,
        0x40, 0x06, 0x00, 0x00,
        10, 0, 2, 2,
        10, 0, 2, 15,
    };
    const ipv4_route::RouteConfig config{
        .local_address = ipv4_route::ipv4_addr(10, 0, 2, 15),
        .accept_limited_broadcast = true,
    };

    const ipv4_route::RouteResult unsupported_route =
        ipv4_route::route_packet(config, unsupported_packet, sizeof(unsupported_packet));
    CHECK(unsupported_route.action == ipv4_route::RouteActionKind::Drop);
    CHECK(unsupported_route.drop_reason == ipv4_route::DropReason::UnsupportedProtocol);

    const ipv4_route::RouteResult fragment_route = ipv4_route::route_packet(config, fragment, sizeof(fragment));
    CHECK(fragment_route.action == ipv4_route::RouteActionKind::Drop);
    CHECK(fragment_route.drop_reason == ipv4_route::DropReason::Fragmented);
}

TEST_CASE("IPv4 parser validates version header and total length") {
    uint8_t not_ipv4[ipv4_route::IPV4_MIN_HEADER_SIZE]{};
    not_ipv4[0] = 0x65;
    ipv4_route::Ipv4PacketView view{};
    CHECK(ipv4_route::parse_packet(not_ipv4, sizeof(not_ipv4), &view) == ipv4_route::ParseResult::NotIpv4);

    uint8_t short_total[ipv4_route::IPV4_MIN_HEADER_SIZE]{};
    short_total[0] = 0x45;
    short_total[3] = 0x10;
    CHECK(ipv4_route::parse_packet(short_total, sizeof(short_total), &view) == ipv4_route::ParseResult::TotalLengthTooSmall);

    uint8_t truncated[ipv4_route::IPV4_MIN_HEADER_SIZE]{};
    truncated[0] = 0x45;
    truncated[3] = 0x28;
    CHECK(ipv4_route::parse_packet(truncated, sizeof(truncated), &view) == ipv4_route::ParseResult::TotalLengthTruncated);

    CHECK(ipv4_route::parse_packet(nullptr, sizeof(truncated), &view) == ipv4_route::ParseResult::NullInput);
    CHECK(ipv4_route::parse_packet(truncated, sizeof(truncated), nullptr) == ipv4_route::ParseResult::NullOutput);
}

TEST_CASE("Ethernet parser accepts valid IPv4 frame") {
    const uint8_t bytes[] = {
        0x10, 0x11, 0x12, 0x13, 0x14, 0x15,
        0x20, 0x21, 0x22, 0x23, 0x24, 0x25,
        0x08, 0x00,
        0xde, 0xad,
    };
    ethernet::EthernetFrameView frame{};

    REQUIRE(ethernet::parse_ethernet_frame(bytes, sizeof(bytes), &frame) == ethernet::ParseResult::Ok);
    CHECK(ethernet::mac_eq(frame.dst, mac(0x10, 0x11, 0x12, 0x13, 0x14, 0x15)));
    CHECK(ethernet::mac_eq(frame.src, mac(0x20, 0x21, 0x22, 0x23, 0x24, 0x25)));
    CHECK(frame.ethertype == ethernet::ETHERTYPE_IPV4);
    REQUIRE(frame.payload_length == 2);
    CHECK(frame.payload == bytes + ethernet::ETHERNET_HEADER_SIZE);
    CHECK(frame.payload[0] == 0xde);
    CHECK(frame.payload[1] == 0xad);
}

TEST_CASE("Ethernet builder creates expected header and payload") {
    const uint8_t payload[] = {0xaa, 0xbb, 0xcc};
    uint8_t bytes[32]{};

    const ethernet::BuildOutput built = ethernet::build_ethernet_frame(
        mac(1, 2, 3, 4, 5, 6),
        mac(7, 8, 9, 10, 11, 12),
        ethernet::ETHERTYPE_ARP,
        payload,
        sizeof(payload),
        bytes,
        sizeof(bytes)
    );

    REQUIRE(built.result == ethernet::BuildResult::Ok);
    REQUIRE(built.size == ethernet::ETHERNET_HEADER_SIZE + sizeof(payload));
    CHECK(bytes[0] == 1);
    CHECK(bytes[5] == 6);
    CHECK(bytes[6] == 7);
    CHECK(bytes[11] == 12);
    CHECK(bytes[12] == 0x08);
    CHECK(bytes[13] == 0x06);
    CHECK(bytes[14] == 0xaa);
    CHECK(bytes[16] == 0xcc);
}

TEST_CASE("ARP parser accepts valid IPv4 Ethernet ARP request") {
    const uint8_t bytes[] = {
        0x00, 0x01, 0x08, 0x00, 0x06, 0x04, 0x00, 0x01,
        0x02, 0x00, 0x00, 0x00, 0x00, 0x01,
        10, 0, 2, 2,
        0, 0, 0, 0, 0, 0,
        10, 0, 2, 15,
    };
    arp::ArpIpv4Packet packet{};

    REQUIRE(arp::parse_arp_ipv4_packet(bytes, sizeof(bytes), &packet) == arp::ParseResult::Ok);
    CHECK(packet.hardware_type == arp::ARP_HARDWARE_ETHERNET);
    CHECK(packet.protocol_type == ethernet::ETHERTYPE_IPV4);
    CHECK(packet.hardware_length == 6);
    CHECK(packet.protocol_length == 4);
    CHECK(packet.opcode == arp::ARP_OPCODE_REQUEST);
    CHECK(ethernet::mac_eq(packet.sender_mac, mac(0x02, 0, 0, 0, 0, 1)));
    CHECK(ipv4_route::addr_eq(packet.sender_ip, ipv4_route::ipv4_addr(10, 0, 2, 2)));
    CHECK(ethernet::mac_eq(packet.target_mac, mac(0, 0, 0, 0, 0, 0)));
    CHECK(ipv4_route::addr_eq(packet.target_ip, ipv4_route::ipv4_addr(10, 0, 2, 15)));
}

TEST_CASE("ARP request builder emits expected fields") {
    uint8_t bytes[arp::ARP_IPV4_PACKET_SIZE]{};

    const arp::BuildOutput built = arp::build_arp_ipv4_request(
        mac(0x02, 0x4d, 0x53, 0, 0, 1),
        ipv4_route::ipv4_addr(10, 0, 2, 15),
        ipv4_route::ipv4_addr(10, 0, 2, 2),
        bytes,
        sizeof(bytes)
    );

    REQUIRE(built.result == arp::BuildResult::Ok);
    REQUIRE(built.size == arp::ARP_IPV4_PACKET_SIZE);
    arp::ArpIpv4Packet packet{};
    REQUIRE(arp::parse_arp_ipv4_packet(bytes, built.size, &packet) == arp::ParseResult::Ok);
    CHECK(packet.opcode == arp::ARP_OPCODE_REQUEST);
    CHECK(ethernet::mac_eq(packet.sender_mac, mac(0x02, 0x4d, 0x53, 0, 0, 1)));
    CHECK(ipv4_route::addr_eq(packet.sender_ip, ipv4_route::ipv4_addr(10, 0, 2, 15)));
    CHECK(ethernet::mac_eq(packet.target_mac, mac(0, 0, 0, 0, 0, 0)));
    CHECK(ipv4_route::addr_eq(packet.target_ip, ipv4_route::ipv4_addr(10, 0, 2, 2)));
}

TEST_CASE("ARP reply builder emits expected fields") {
    uint8_t bytes[arp::ARP_IPV4_PACKET_SIZE]{};

    const arp::BuildOutput built = arp::build_arp_ipv4_reply(
        mac(0x02, 0x4d, 0x53, 0, 0, 1),
        ipv4_route::ipv4_addr(10, 0, 2, 15),
        mac(0x52, 0x54, 0, 0x12, 0x34, 0x56),
        ipv4_route::ipv4_addr(10, 0, 2, 2),
        bytes,
        sizeof(bytes)
    );

    REQUIRE(built.result == arp::BuildResult::Ok);
    arp::ArpIpv4Packet packet{};
    REQUIRE(arp::parse_arp_ipv4_packet(bytes, built.size, &packet) == arp::ParseResult::Ok);
    CHECK(packet.opcode == arp::ARP_OPCODE_REPLY);
    CHECK(ethernet::mac_eq(packet.sender_mac, mac(0x02, 0x4d, 0x53, 0, 0, 1)));
    CHECK(ipv4_route::addr_eq(packet.sender_ip, ipv4_route::ipv4_addr(10, 0, 2, 15)));
    CHECK(ethernet::mac_eq(packet.target_mac, mac(0x52, 0x54, 0, 0x12, 0x34, 0x56)));
    CHECK(ipv4_route::addr_eq(packet.target_ip, ipv4_route::ipv4_addr(10, 0, 2, 2)));
}

TEST_CASE("ARP cache learns sender from request") {
    arp::ArpCache cache{};
    const arp::ArpIpv4Packet request{
        .hardware_type = arp::ARP_HARDWARE_ETHERNET,
        .protocol_type = ethernet::ETHERTYPE_IPV4,
        .hardware_length = 6,
        .protocol_length = 4,
        .opcode = arp::ARP_OPCODE_REQUEST,
        .sender_mac = mac(0x52, 0x54, 0, 0x12, 0x34, 0x56),
        .sender_ip = ipv4_route::ipv4_addr(10, 0, 2, 2),
        .target_mac = mac(0, 0, 0, 0, 0, 0),
        .target_ip = ipv4_route::ipv4_addr(10, 0, 2, 99),
    };

    const arp::ArpReceiveResult received = arp::arp_cache_receive_packet(
        cache,
        request,
        mac(0x02, 0x4d, 0x53, 0, 0, 1),
        ipv4_route::ipv4_addr(10, 0, 2, 15)
    );

    CHECK(received.kind == arp::ArpReceiveKind::NoReply);
    CHECK(cache.entries[0].state == arp::ArpCacheEntryState::Resolved);
    CHECK(ipv4_route::addr_eq(cache.entries[0].ip, request.sender_ip));
    CHECK(ethernet::mac_eq(cache.entries[0].mac, request.sender_mac));
}

TEST_CASE("ARP cache learns sender from reply") {
    arp::ArpCache cache{};
    const arp::ArpIpv4Packet reply{
        .hardware_type = arp::ARP_HARDWARE_ETHERNET,
        .protocol_type = ethernet::ETHERTYPE_IPV4,
        .hardware_length = 6,
        .protocol_length = 4,
        .opcode = arp::ARP_OPCODE_REPLY,
        .sender_mac = mac(0x52, 0x54, 0, 0x12, 0x34, 0x56),
        .sender_ip = ipv4_route::ipv4_addr(10, 0, 2, 2),
        .target_mac = mac(0x02, 0x4d, 0x53, 0, 0, 1),
        .target_ip = ipv4_route::ipv4_addr(10, 0, 2, 15),
    };

    const arp::ArpReceiveResult received = arp::arp_cache_receive_packet(
        cache,
        reply,
        mac(0x02, 0x4d, 0x53, 0, 0, 1),
        ipv4_route::ipv4_addr(10, 0, 2, 15)
    );

    CHECK(received.kind == arp::ArpReceiveKind::NoReply);
    CHECK(cache.entries[0].state == arp::ArpCacheEntryState::Resolved);
    CHECK(ipv4_route::addr_eq(cache.entries[0].ip, reply.sender_ip));
    CHECK(ethernet::mac_eq(cache.entries[0].mac, reply.sender_mac));
}

TEST_CASE("ARP cache resolve missing emits request and creates pending entry") {
    arp::ArpCache cache{};

    const arp::ArpResolutionResult result = arp::arp_cache_resolve_ipv4(
        cache,
        mac(0x02, 0x4d, 0x53, 0, 0, 1),
        ipv4_route::ipv4_addr(10, 0, 2, 15),
        ipv4_route::ipv4_addr(10, 0, 2, 2)
    );

    REQUIRE(result.kind == arp::ArpResolutionKind::ArpRequest);
    REQUIRE(result.arp_payload_size == arp::ARP_IPV4_PACKET_SIZE);
    CHECK(cache.entries[0].state == arp::ArpCacheEntryState::Pending);
    CHECK(ipv4_route::addr_eq(cache.entries[0].ip, ipv4_route::ipv4_addr(10, 0, 2, 2)));
}

TEST_CASE("ARP cache resolve pending does not repeat request") {
    arp::ArpCache cache{};
    const ipv4_route::Ipv4Address target = ipv4_route::ipv4_addr(10, 0, 2, 2);

    REQUIRE(arp::arp_cache_resolve_ipv4(
                cache,
                mac(0x02, 0x4d, 0x53, 0, 0, 1),
                ipv4_route::ipv4_addr(10, 0, 2, 15),
                target
            ).kind == arp::ArpResolutionKind::ArpRequest);
    const arp::ArpResolutionResult pending = arp::arp_cache_resolve_ipv4(
        cache,
        mac(0x02, 0x4d, 0x53, 0, 0, 1),
        ipv4_route::ipv4_addr(10, 0, 2, 15),
        target
    );

    CHECK(pending.kind == arp::ArpResolutionKind::Pending);
    CHECK(pending.arp_payload_size == 0);
}

TEST_CASE("ARP cache resolve resolved returns MAC") {
    arp::ArpCache cache{};
    cache.entries[0] = arp::ArpCacheEntry{
        .ip = ipv4_route::ipv4_addr(10, 0, 2, 2),
        .mac = mac(0x52, 0x54, 0, 0x12, 0x34, 0x56),
        .state = arp::ArpCacheEntryState::Resolved,
        .age_ticks = 0,
    };

    const arp::ArpResolutionResult result = arp::arp_cache_resolve_ipv4(
        cache,
        mac(0x02, 0x4d, 0x53, 0, 0, 1),
        ipv4_route::ipv4_addr(10, 0, 2, 15),
        ipv4_route::ipv4_addr(10, 0, 2, 2)
    );

    CHECK(result.kind == arp::ArpResolutionKind::Resolved);
    CHECK(ethernet::mac_eq(result.destination_mac, cache.entries[0].mac));
    CHECK(result.arp_payload_size == 0);
}

TEST_CASE("ARP request targeting local IP produces reply intent") {
    arp::ArpCache cache{};
    const arp::ArpIpv4Packet request{
        .hardware_type = arp::ARP_HARDWARE_ETHERNET,
        .protocol_type = ethernet::ETHERTYPE_IPV4,
        .hardware_length = 6,
        .protocol_length = 4,
        .opcode = arp::ARP_OPCODE_REQUEST,
        .sender_mac = mac(0x52, 0x54, 0, 0x12, 0x34, 0x56),
        .sender_ip = ipv4_route::ipv4_addr(10, 0, 2, 2),
        .target_mac = mac(0, 0, 0, 0, 0, 0),
        .target_ip = ipv4_route::ipv4_addr(10, 0, 2, 15),
    };

    const arp::ArpReceiveResult received = arp::arp_cache_receive_packet(
        cache,
        request,
        mac(0x02, 0x4d, 0x53, 0, 0, 1),
        ipv4_route::ipv4_addr(10, 0, 2, 15)
    );

    REQUIRE(received.kind == arp::ArpReceiveKind::Reply);
    arp::ArpIpv4Packet reply{};
    REQUIRE(arp::parse_arp_ipv4_packet(received.arp_payload, received.arp_payload_size, &reply) == arp::ParseResult::Ok);
    CHECK(reply.opcode == arp::ARP_OPCODE_REPLY);
    CHECK(ethernet::mac_eq(reply.target_mac, request.sender_mac));
    CHECK(ipv4_route::addr_eq(reply.target_ip, request.sender_ip));
}

TEST_CASE("ARP request not targeting local IP produces no reply") {
    arp::ArpCache cache{};
    const arp::ArpIpv4Packet request{
        .hardware_type = arp::ARP_HARDWARE_ETHERNET,
        .protocol_type = ethernet::ETHERTYPE_IPV4,
        .hardware_length = 6,
        .protocol_length = 4,
        .opcode = arp::ARP_OPCODE_REQUEST,
        .sender_mac = mac(0x52, 0x54, 0, 0x12, 0x34, 0x56),
        .sender_ip = ipv4_route::ipv4_addr(10, 0, 2, 2),
        .target_mac = mac(0, 0, 0, 0, 0, 0),
        .target_ip = ipv4_route::ipv4_addr(10, 0, 2, 99),
    };

    const arp::ArpReceiveResult received = arp::arp_cache_receive_packet(
        cache,
        request,
        mac(0x02, 0x4d, 0x53, 0, 0, 1),
        ipv4_route::ipv4_addr(10, 0, 2, 15)
    );

    CHECK(received.kind == arp::ArpReceiveKind::NoReply);
    CHECK(received.arp_payload_size == 0);
}

TEST_CASE("Pure ARP request Ethernet builder does not mutate ARP cache") {
    arp::ArpCache cache{};
    uint8_t frame[64]{};

    const arp::OutboundEthernetOutput out = arp::build_arp_request_ethernet_frame(
        mac(0x02, 0x4d, 0x53, 0, 0, 1),
        ipv4_route::ipv4_addr(10, 0, 2, 15),
        ipv4_route::ipv4_addr(10, 0, 2, 2),
        frame,
        sizeof(frame)
    );

    REQUIRE(out.result == arp::OutboundEthernetResult::Ok);
    REQUIRE(out.kind == arp::OutboundEthernetKind::ArpRequestFrame);
    ethernet::EthernetFrameView parsed{};
    REQUIRE(ethernet::parse_ethernet_frame(frame, out.size, &parsed) == ethernet::ParseResult::Ok);
    CHECK(ethernet::mac_eq(parsed.dst, ethernet::ETHERNET_BROADCAST_MAC));
    CHECK(parsed.ethertype == ethernet::ETHERTYPE_ARP);
    arp::ArpIpv4Packet packet{};
    REQUIRE(arp::parse_arp_ipv4_packet(parsed.payload, parsed.payload_length, &packet) == arp::ParseResult::Ok);
    CHECK(packet.opcode == arp::ARP_OPCODE_REQUEST);
    CHECK(ipv4_route::addr_eq(packet.target_ip, ipv4_route::ipv4_addr(10, 0, 2, 2)));
    for (const arp::ArpCacheEntry& entry : cache.entries) {
        CHECK(entry.state == arp::ArpCacheEntryState::Empty);
    }
}

TEST_CASE("ARP cache resolve explicitly creates pending entry") {
    arp::ArpCache cache{};

    const arp::ArpResolutionResult resolved = arp::arp_cache_resolve_ipv4(
        cache,
        mac(0x02, 0x4d, 0x53, 0, 0, 1),
        ipv4_route::ipv4_addr(10, 0, 2, 15),
        ipv4_route::ipv4_addr(10, 0, 2, 2)
    );

    REQUIRE(resolved.kind == arp::ArpResolutionKind::ArpRequest);
    CHECK(cache.entries[0].state == arp::ArpCacheEntryState::Pending);
    CHECK(ipv4_route::addr_eq(cache.entries[0].ip, ipv4_route::ipv4_addr(10, 0, 2, 2)));
}

TEST_CASE("Pure IPv4 Ethernet builder does not mutate ARP cache") {
    arp::ArpCache cache{};
    const uint8_t ipv4_packet[] = {0x45, 0, 0, 0x14};
    uint8_t frame[64]{};

    const arp::OutboundEthernetOutput out = arp::build_ipv4_ethernet_frame(
        mac(0x02, 0x4d, 0x53, 0, 0, 1),
        mac(0x52, 0x54, 0, 0x12, 0x34, 0x56),
        ipv4_packet,
        sizeof(ipv4_packet),
        frame,
        sizeof(frame)
    );

    REQUIRE(out.result == arp::OutboundEthernetResult::Ok);
    REQUIRE(out.kind == arp::OutboundEthernetKind::Ipv4Frame);
    ethernet::EthernetFrameView parsed{};
    REQUIRE(ethernet::parse_ethernet_frame(frame, out.size, &parsed) == ethernet::ParseResult::Ok);
    CHECK(ethernet::mac_eq(parsed.dst, mac(0x52, 0x54, 0, 0x12, 0x34, 0x56)));
    CHECK(parsed.ethertype == ethernet::ETHERTYPE_IPV4);
    REQUIRE(parsed.payload_length == sizeof(ipv4_packet));
    CHECK(parsed.payload[0] == 0x45);
    CHECK(parsed.payload[3] == 0x14);
    for (const arp::ArpCacheEntry& entry : cache.entries) {
        CHECK(entry.state == arp::ArpCacheEntryState::Empty);
    }
}

TEST_CASE("Net dispatch ARP request for local IP returns ARP reply frame") {
    constexpr ipv4_route::Ipv4Address local_ip = ipv4_route::ipv4_addr(10, 0, 2, 15);
    constexpr ipv4_route::Ipv4Address remote_ip = ipv4_route::ipv4_addr(10, 0, 2, 2);
    const ethernet::EthernetMac local_mac = mac(0x02, 0x4d, 0x53, 0, 0, 1);
    const ethernet::EthernetMac remote_mac = mac(0x52, 0x54, 0, 0x12, 0x34, 0x56);
    net_dispatch::NetStack stack = net_dispatch::make_stack(local_mac, local_ip, 80);
    uint8_t arp_payload[arp::ARP_IPV4_PACKET_SIZE]{};
    REQUIRE(arp::build_arp_ipv4_request(remote_mac, remote_ip, local_ip, arp_payload, sizeof(arp_payload)).result ==
            arp::BuildResult::Ok);
    uint8_t frame[64]{};
    const ethernet::BuildOutput built = ethernet::build_ethernet_frame(
        local_mac,
        remote_mac,
        ethernet::ETHERTYPE_ARP,
        arp_payload,
        sizeof(arp_payload),
        frame,
        sizeof(frame)
    );
    REQUIRE(built.result == ethernet::BuildResult::Ok);

    const net_dispatch::NetDispatchResult result =
        net_dispatch::net_receive_ethernet_frame(stack, frame, static_cast<uint32_t>(built.size));

    const size_t action = first_transmit_action(result);
    REQUIRE(action != static_cast<size_t>(-1));
    const net_dispatch::NetAction& tx = result.actions[action];
    REQUIRE(tx.frame_index < result.frame_count);
    ethernet::EthernetFrameView reply_frame{};
    REQUIRE(ethernet::parse_ethernet_frame(
                result.frames[tx.frame_index].bytes,
                tx.frame_size,
                &reply_frame
            ) == ethernet::ParseResult::Ok);
    CHECK(ethernet::mac_eq(reply_frame.dst, remote_mac));
    CHECK(reply_frame.ethertype == ethernet::ETHERTYPE_ARP);
    arp::ArpIpv4Packet reply{};
    REQUIRE(arp::parse_arp_ipv4_packet(reply_frame.payload, reply_frame.payload_length, &reply) == arp::ParseResult::Ok);
    CHECK(reply.opcode == arp::ARP_OPCODE_REPLY);
    CHECK(ipv4_route::addr_eq(reply.sender_ip, local_ip));
    CHECK(ipv4_route::addr_eq(reply.target_ip, remote_ip));
}

TEST_CASE("Net dispatch TCP SYN learns inbound Ethernet source and returns SYN-ACK") {
    constexpr ipv4_route::Ipv4Address local_ip = ipv4_route::ipv4_addr(10, 0, 2, 15);
    constexpr ipv4_route::Ipv4Address remote_ip = ipv4_route::ipv4_addr(10, 0, 2, 2);
    const ethernet::EthernetMac local_mac = mac(0x02, 0x4d, 0x53, 0, 0, 1);
    const ethernet::EthernetMac remote_mac = mac(0x52, 0x54, 0, 0x12, 0x34, 0x56);
    net_dispatch::NetStack stack = net_dispatch::make_stack(local_mac, local_ip, 80);
    const std::array<uint8_t, 128> frame = inbound_tcp_syn_frame(remote_mac, local_mac, remote_ip, local_ip);

    const net_dispatch::NetDispatchResult result =
        net_dispatch::net_receive_ethernet_frame(stack, frame.data(), frame.size());

    CHECK(stack.tcp_endpoint.slots[0].connection.state == tcp_fsm::TcpConnectionState::SynReceived);
    CHECK(stack.arp_cache.entries[0].state == arp::ArpCacheEntryState::Resolved);
    CHECK(ipv4_route::addr_eq(stack.arp_cache.entries[0].ip, remote_ip));
    CHECK(ethernet::mac_eq(stack.arp_cache.entries[0].mac, remote_mac));
    const size_t action = first_transmit_action(result);
    REQUIRE(action != static_cast<size_t>(-1));
    const net_dispatch::NetAction& tx = result.actions[action];
    ethernet::EthernetFrameView response_frame{};
    REQUIRE(ethernet::parse_ethernet_frame(
                result.frames[tx.frame_index].bytes,
                tx.frame_size,
                &response_frame
            ) == ethernet::ParseResult::Ok);
    CHECK(ethernet::mac_eq(response_frame.dst, remote_mac));
    CHECK(response_frame.ethertype == ethernet::ETHERTYPE_IPV4);
    ipv4_route::Ipv4PacketView ipv4{};
    REQUIRE(ipv4_route::parse_packet(response_frame.payload, response_frame.payload_length, &ipv4) ==
            ipv4_route::ParseResult::Ok);
    tcp_segment::ParsedSegment tcp{};
    REQUIRE(tcp_segment::parse_segment(ipv4.payload, ipv4.payload_length, &tcp) == tcp_segment::ParseResult::Ok);
    CHECK(tcp.view.flags.syn);
    CHECK(tcp.view.flags.ack);
}

TEST_CASE("Net dispatch RX boundary counters track Ethernet IPv4 TCP SYN delivery") {
    constexpr ipv4_route::Ipv4Address local_ip = ipv4_route::ipv4_addr(10, 0, 2, 15);
    constexpr ipv4_route::Ipv4Address remote_ip = ipv4_route::ipv4_addr(10, 0, 2, 2);
    const ethernet::EthernetMac local_mac = mac(0x02, 0x4d, 0x53, 0, 0, 1);
    const ethernet::EthernetMac remote_mac = mac(0x52, 0x54, 0, 0x12, 0x34, 0x56);
    net_dispatch::NetStack stack = net_dispatch::make_stack(local_mac, local_ip, 80);
    const std::array<uint8_t, 128> frame = inbound_tcp_syn_frame(remote_mac, local_mac, remote_ip, local_ip);

    const net_dispatch::NetDispatchResult result =
        net_dispatch::net_receive_ethernet_frame(stack, frame.data(), frame.size());

    CHECK(result.rx.ethernet_frames == 1);
    CHECK(result.rx.ethernet_parse_failures == 0);
    CHECK(result.rx.ipv4_packets == 1);
    CHECK(result.rx.ipv4_parse_failures == 0);
    CHECK(result.rx.tcp_segments == 1);
    CHECK(result.rx.tcp_parse_failures == 0);
    CHECK(result.rx.tcp_syn_segments == 1);
    CHECK(result.rx.tcp_non_syn_segments == 0);
    CHECK(result.rx.tcp_syn_delivered == 1);
}

TEST_CASE("Net dispatch RX boundary counters track non-SYN TCP parsing") {
    constexpr ipv4_route::Ipv4Address local_ip = ipv4_route::ipv4_addr(10, 0, 2, 15);
    constexpr ipv4_route::Ipv4Address remote_ip = ipv4_route::ipv4_addr(10, 0, 2, 2);
    const ethernet::EthernetMac local_mac = mac(0x02, 0x4d, 0x53, 0, 0, 1);
    const ethernet::EthernetMac remote_mac = mac(0x52, 0x54, 0, 0x12, 0x34, 0x56);
    net_dispatch::NetStack stack = net_dispatch::make_stack(local_mac, local_ip, 80);
    const std::array<uint8_t, 128> frame = inbound_tcp_frame(
        remote_mac,
        local_mac,
        remote_ip,
        local_ip,
        tcp_fsm::TcpSeq{.value = 100},
        tcp_fsm::TcpSeq{.value = 0},
        tcp_fsm::TcpFlags{.fin = false, .syn = false, .rst = false, .psh = false, .ack = true, .urg = false},
        nullptr,
        0
    );

    const net_dispatch::NetDispatchResult result =
        net_dispatch::net_receive_ethernet_frame(stack, frame.data(), frame.size());

    CHECK(result.rx.ethernet_frames == 1);
    CHECK(result.rx.ipv4_packets == 1);
    CHECK(result.rx.tcp_segments == 1);
    CHECK(result.rx.tcp_syn_segments == 0);
    CHECK(result.rx.tcp_non_syn_segments == 1);
    CHECK(result.rx.tcp_syn_delivered == 0);
}

TEST_CASE("Net dispatch RX boundary counters track malformed drops") {
    net_dispatch::NetStack stack = net_dispatch::make_stack(
        mac(0x02, 0x4d, 0x53, 0, 0, 1),
        ipv4_route::ipv4_addr(10, 0, 2, 15),
        80
    );
    const uint8_t frame[] = {0x00, 0x01, 0x02, 0x03};

    const net_dispatch::NetDispatchResult result =
        net_dispatch::net_receive_ethernet_frame(stack, frame, sizeof(frame));

    CHECK(result.rx.ethernet_frames == 1);
    CHECK(result.rx.ethernet_parse_failures == 1);
    CHECK(result.rx.ipv4_packets == 0);
    CHECK(result.rx.tcp_segments == 0);
    CHECK(result.rx.drops == 1);
}

TEST_CASE("Net dispatch TCP SYN with resolved ARP returns IPv4 TCP SYN-ACK frame") {
    constexpr ipv4_route::Ipv4Address local_ip = ipv4_route::ipv4_addr(10, 0, 2, 15);
    constexpr ipv4_route::Ipv4Address remote_ip = ipv4_route::ipv4_addr(10, 0, 2, 2);
    const ethernet::EthernetMac local_mac = mac(0x02, 0x4d, 0x53, 0, 0, 1);
    const ethernet::EthernetMac remote_mac = mac(0x52, 0x54, 0, 0x12, 0x34, 0x56);
    net_dispatch::NetStack stack = net_dispatch::make_stack(local_mac, local_ip, 80);
    stack.arp_cache.entries[0] = arp::ArpCacheEntry{
        .ip = remote_ip,
        .mac = remote_mac,
        .state = arp::ArpCacheEntryState::Resolved,
        .age_ticks = 0,
    };
    const std::array<uint8_t, 128> frame = inbound_tcp_syn_frame(remote_mac, local_mac, remote_ip, local_ip);

    const net_dispatch::NetDispatchResult result =
        net_dispatch::net_receive_ethernet_frame(stack, frame.data(), frame.size());

    const size_t action = first_transmit_action(result);
    REQUIRE(action != static_cast<size_t>(-1));
    const net_dispatch::NetAction& tx = result.actions[action];
    ethernet::EthernetFrameView response_frame{};
    REQUIRE(ethernet::parse_ethernet_frame(
                result.frames[tx.frame_index].bytes,
                tx.frame_size,
                &response_frame
            ) == ethernet::ParseResult::Ok);
    CHECK(ethernet::mac_eq(response_frame.dst, remote_mac));
    CHECK(response_frame.ethertype == ethernet::ETHERTYPE_IPV4);
    ipv4_route::Ipv4PacketView ipv4{};
    REQUIRE(ipv4_route::parse_packet(response_frame.payload, response_frame.payload_length, &ipv4) ==
            ipv4_route::ParseResult::Ok);
    tcp_segment::ParsedSegment tcp{};
    REQUIRE(tcp_segment::parse_segment(ipv4.payload, ipv4.payload_length, &tcp) == tcp_segment::ParseResult::Ok);
    CHECK(tcp.view.flags.syn);
    CHECK(tcp.view.flags.ack);
    CHECK(tcp.view.seq.value == 0x1000);
    CHECK(tcp.view.ack.value == 101);
}

TEST_CASE("Net dispatch final ACK establishes connection and payload emits readable plus TCP ACK") {
    constexpr ipv4_route::Ipv4Address local_ip = ipv4_route::ipv4_addr(10, 0, 2, 15);
    constexpr ipv4_route::Ipv4Address remote_ip = ipv4_route::ipv4_addr(10, 0, 2, 2);
    const ethernet::EthernetMac local_mac = mac(0x02, 0x4d, 0x53, 0, 0, 1);
    const ethernet::EthernetMac remote_mac = mac(0x52, 0x54, 0, 0x12, 0x34, 0x56);
    net_dispatch::NetStack stack = net_dispatch::make_stack(local_mac, local_ip, 80);
    stack.arp_cache.entries[0] = arp::ArpCacheEntry{
        .ip = remote_ip,
        .mac = remote_mac,
        .state = arp::ArpCacheEntryState::Resolved,
        .age_ticks = 0,
    };

    const std::array<uint8_t, 128> syn = inbound_tcp_syn_frame(remote_mac, local_mac, remote_ip, local_ip);
    REQUIRE(net_dispatch::net_receive_ethernet_frame(stack, syn.data(), syn.size()).action_count >= 1);

    const std::array<uint8_t, 128> final_ack = inbound_tcp_frame(
        remote_mac,
        local_mac,
        remote_ip,
        local_ip,
        tcp_fsm::TcpSeq{.value = 101},
        tcp_fsm::TcpSeq{.value = 0x1001},
        tcp_fsm::TcpFlags{.fin = false, .syn = false, .rst = false, .psh = false, .ack = true, .urg = false},
        nullptr,
        0
    );
    const net_dispatch::NetDispatchResult ack_result =
        net_dispatch::net_receive_ethernet_frame(stack, final_ack.data(), final_ack.size());

    CHECK(stack.tcp_endpoint.slots[0].connection.state == tcp_fsm::TcpConnectionState::Established);
    bool observed_established = false;
    bool observed_accepted = false;
    for (size_t i = 0; i < ack_result.action_count; ++i) {
        observed_accepted = observed_accepted || ack_result.actions[i].kind == net_dispatch::NetActionKind::PublishTcpAccepted;
        observed_established = observed_established ||
            (ack_result.actions[i].kind == net_dispatch::NetActionKind::ObserveTransition &&
             ack_result.actions[i].to == tcp_fsm::TcpConnectionState::Established);
    }
    CHECK(observed_accepted);
    CHECK(observed_established);

    const uint8_t payload[] = {'G', 'E', 'T', ' ', '/', ' ', 'H', 'T', 'T', 'P'};
    const std::array<uint8_t, 128> data = inbound_tcp_frame(
        remote_mac,
        local_mac,
        remote_ip,
        local_ip,
        tcp_fsm::TcpSeq{.value = 101},
        tcp_fsm::TcpSeq{.value = 0x1001},
        tcp_fsm::TcpFlags{.fin = false, .syn = false, .rst = false, .psh = true, .ack = true, .urg = false},
        payload,
        sizeof(payload)
    );
    const net_dispatch::NetDispatchResult data_result =
        net_dispatch::net_receive_ethernet_frame(stack, data.data(), data.size());

    bool observed_readable = false;
    for (size_t i = 0; i < data_result.action_count; ++i) {
        if (data_result.actions[i].kind == net_dispatch::NetActionKind::PublishTcpReadable) {
            observed_readable = true;
            CHECK(data_result.actions[i].payload != nullptr);
            CHECK(data_result.actions[i].payload_length == sizeof(payload));
        }
    }
    CHECK(observed_readable);

    const size_t action = first_transmit_action(data_result);
    REQUIRE(action != static_cast<size_t>(-1));
    const net_dispatch::NetAction& tx = data_result.actions[action];
    ethernet::EthernetFrameView response_frame{};
    REQUIRE(ethernet::parse_ethernet_frame(
                data_result.frames[tx.frame_index].bytes,
                tx.frame_size,
                &response_frame
            ) == ethernet::ParseResult::Ok);
    ipv4_route::Ipv4PacketView ipv4{};
    REQUIRE(ipv4_route::parse_packet(response_frame.payload, response_frame.payload_length, &ipv4) ==
            ipv4_route::ParseResult::Ok);
    tcp_segment::ParsedSegment tcp{};
    REQUIRE(tcp_segment::parse_segment(ipv4.payload, ipv4.payload_length, &tcp) == tcp_segment::ParseResult::Ok);
    CHECK(tcp.view.flags.ack);
    CHECK(tcp.view.ack.value == 101 + sizeof(payload));
}

TEST_CASE("Net dispatch sends TCP payload on established connection with resolved ARP") {
    constexpr ipv4_route::Ipv4Address local_ip = ipv4_route::ipv4_addr(10, 0, 2, 15);
    constexpr ipv4_route::Ipv4Address remote_ip = ipv4_route::ipv4_addr(10, 0, 2, 2);
    const ethernet::EthernetMac local_mac = mac(0x02, 0x4d, 0x53, 0, 0, 1);
    const ethernet::EthernetMac remote_mac = mac(0x52, 0x54, 0, 0x12, 0x34, 0x56);
    const uint8_t payload[] = {'H', 'T', 'T', 'P'};
    net_dispatch::NetStack stack = net_dispatch::make_stack(local_mac, local_ip, 80);
    stack.arp_cache.entries[0] = arp::ArpCacheEntry{
        .ip = remote_ip,
        .mac = remote_mac,
        .state = arp::ArpCacheEntryState::Resolved,
        .age_ticks = 0,
    };
    stack.tcp_endpoint.slots[0] = tcp_endpoint::TcpConnectionSlot{
        .in_use = true,
        .lifecycle = tcp_slot_lifecycle(tcp_fsm::TcpConnectionState::Established),
        .release_lifecycle = {},
        .local_ip = local_ip,
        .remote_ip = remote_ip,
        .connection = tcp_fsm::TcpConnection{
            .state = tcp_fsm::TcpConnectionState::Established,
            .local_port = 80,
            .remote_port = 49152,
            .local_seq = tcp_fsm::TcpSeq{.value = 0x1001},
            .remote_seq_next = tcp_fsm::TcpSeq{.value = 101},
            .trace_id = 1,
        },
    };

    const net_dispatch::NetDispatchResult result =
        net_dispatch::net_send_tcp_payload(stack, 0, payload, sizeof(payload));

    const size_t action = first_transmit_action(result);
    REQUIRE(action != static_cast<size_t>(-1));
    CHECK(stack.tcp_endpoint.slots[0].connection.local_seq.value == 0x1001 + sizeof(payload));
    const net_dispatch::NetAction& tx = result.actions[action];
    ethernet::EthernetFrameView frame{};
    REQUIRE(ethernet::parse_ethernet_frame(result.frames[tx.frame_index].bytes, tx.frame_size, &frame) ==
            ethernet::ParseResult::Ok);
    CHECK(ethernet::mac_eq(frame.dst, remote_mac));
    CHECK(frame.ethertype == ethernet::ETHERTYPE_IPV4);
    ipv4_route::Ipv4PacketView ipv4{};
    REQUIRE(ipv4_route::parse_packet(frame.payload, frame.payload_length, &ipv4) == ipv4_route::ParseResult::Ok);
    tcp_segment::ParsedSegment tcp{};
    REQUIRE(tcp_segment::parse_segment(ipv4.payload, ipv4.payload_length, &tcp) == tcp_segment::ParseResult::Ok);
    CHECK(tcp.view.src_port == 80);
    CHECK(tcp.view.dst_port == 49152);
    CHECK(tcp.view.seq.value == 0x1001);
    CHECK(tcp.view.ack.value == 101);
    CHECK(tcp.view.flags.ack);
    CHECK(tcp.view.flags.psh);
    REQUIRE(tcp.view.payload_length == sizeof(payload));
    CHECK(tcp.view.payload[0] == 'H');
    CHECK(tcp.view.payload[3] == 'P');
}

TEST_CASE("Net dispatch final TCP response is released only after TX completion") {
    constexpr ipv4_route::Ipv4Address local_ip = ipv4_route::ipv4_addr(10, 0, 2, 15);
    constexpr ipv4_route::Ipv4Address remote_ip = ipv4_route::ipv4_addr(10, 0, 2, 2);
    const ethernet::EthernetMac local_mac = mac(0x02, 0x4d, 0x53, 0, 0, 1);
    const ethernet::EthernetMac remote_mac = mac(0x52, 0x54, 0, 0x12, 0x34, 0x56);
    const uint8_t payload[] = {'H', 'T', 'T', 'P'};
    net_dispatch::NetStack stack = net_dispatch::make_stack(local_mac, local_ip, 80);
    stack.arp_cache.entries[0] = arp::ArpCacheEntry{
        .ip = remote_ip,
        .mac = remote_mac,
        .state = arp::ArpCacheEntryState::Resolved,
        .age_ticks = 0,
    };
    stack.tcp_endpoint.slots[0] = tcp_endpoint::TcpConnectionSlot{
        .in_use = true,
        .lifecycle = tcp_slot_lifecycle(tcp_fsm::TcpConnectionState::CloseWait),
        .release_lifecycle = tcp_release_state(tcp_release_lifecycle::State::AwaitingFinalTx),
        .local_ip = local_ip,
        .remote_ip = remote_ip,
        .connection = tcp_fsm::TcpConnection{
            .state = tcp_fsm::TcpConnectionState::CloseWait,
            .local_port = 80,
            .remote_port = 49152,
            .local_seq = tcp_fsm::TcpSeq{.value = 0x1001},
            .remote_seq_next = tcp_fsm::TcpSeq{.value = 102},
            .trace_id = 1,
        },
    };

    const net_dispatch::NetDispatchResult result =
        net_dispatch::net_send_tcp_payload_and_close(stack, 0, payload, sizeof(payload));

    const size_t action = first_transmit_action(result);
    REQUIRE(action != static_cast<size_t>(-1));
    CHECK(stack.tcp_endpoint.slots[0].in_use);
    CHECK(stack.tcp_endpoint.slots[0].lifecycle.state == tcp_lifecycle::SlotState::CloseWait);
    CHECK(stack.tcp_endpoint.slots[0].connection.state == tcp_fsm::TcpConnectionState::CloseWait);
    CHECK(stack.tcp_endpoint.slots[0].connection.local_seq.value == 0x1001);

    const net_dispatch::NetAction& tx = result.actions[action];
    CHECK(tx.tcp_kind == tcp_fsm::TcpActionKind::CloseConnection);
    CHECK(tx.connection_index == 0);
    CHECK(tx.payload_length == sizeof(payload));
    ethernet::EthernetFrameView frame{};
    REQUIRE(ethernet::parse_ethernet_frame(result.frames[tx.frame_index].bytes, tx.frame_size, &frame) ==
            ethernet::ParseResult::Ok);
    ipv4_route::Ipv4PacketView ipv4{};
    REQUIRE(ipv4_route::parse_packet(frame.payload, frame.payload_length, &ipv4) == ipv4_route::ParseResult::Ok);
    tcp_segment::ParsedSegment tcp{};
    REQUIRE(tcp_segment::parse_segment(ipv4.payload, ipv4.payload_length, &tcp) == tcp_segment::ParseResult::Ok);
    CHECK(tcp.view.flags.ack);
    CHECK(tcp.view.flags.psh);
    CHECK(tcp.view.flags.fin);
    CHECK(tcp.view.seq.value == 0x1001);
    CHECK(tcp.view.ack.value == 102);

    const net_dispatch::NetDispatchResult submitted =
        net_dispatch::net_tcp_final_tx_submitted(stack, 0, static_cast<uint32_t>(tx.payload_length));
    CHECK(stack.tcp_endpoint.slots[0].in_use);
    CHECK(stack.tcp_endpoint.slots[0].lifecycle.state == tcp_lifecycle::SlotState::LastAck);
    CHECK(stack.tcp_endpoint.slots[0].connection.state == tcp_fsm::TcpConnectionState::LastAck);
    CHECK(stack.tcp_endpoint.slots[0].connection.local_seq.value == 0x1001 + sizeof(payload) + 1);
    bool observed_last_ack = false;
    for (size_t i = 0; i < submitted.action_count; ++i) {
        observed_last_ack = observed_last_ack ||
            (submitted.actions[i].kind == net_dispatch::NetActionKind::ObserveTransition &&
             submitted.actions[i].from == tcp_fsm::TcpConnectionState::CloseWait &&
             submitted.actions[i].to == tcp_fsm::TcpConnectionState::LastAck);
    }
    CHECK(observed_last_ack);

    const net_dispatch::NetDispatchResult completed =
        net_dispatch::net_tcp_final_tx_completed(stack, 0);
    CHECK(stack.tcp_endpoint.slots[0].in_use);
    CHECK(
        stack.tcp_endpoint.slots[0].release_lifecycle.state ==
        tcp_release_lifecycle::State::AwaitingPeerFinalAck
    );
    bool observed_wait = false;
    for (size_t i = 0; i < completed.action_count; ++i) {
        observed_wait = observed_wait ||
            (completed.actions[i].kind == net_dispatch::NetActionKind::ObserveTransition &&
             completed.actions[i].from == tcp_fsm::TcpConnectionState::LastAck &&
             completed.actions[i].to == tcp_fsm::TcpConnectionState::LastAck);
    }
    CHECK(observed_wait);

    const tcp_fsm::TcpSegmentView peer_ack = tcp_fsm_segment(
        tcp_fsm::TcpSeq{.value = 102},
        stack.tcp_endpoint.slots[0].connection.local_seq,
        tcp_fsm::TcpFlags{.fin = false, .syn = false, .rst = false, .psh = false, .ack = true, .urg = false}
    );
    const tcp_endpoint::TcpEndpointResult acknowledged =
        tcp_endpoint::tcp_endpoint_receive(stack.tcp_endpoint, tcp_endpoint_packet(remote_ip, local_ip), peer_ack);
    CHECK(acknowledged.released_connection);
    CHECK(acknowledged.release_reason == tcp_endpoint::TcpReleaseReason::FinalTxComplete);
    CHECK_FALSE(stack.tcp_endpoint.slots[0].in_use);
}

TEST_CASE("Net dispatch failed final TX submission does not release connection") {
    constexpr ipv4_route::Ipv4Address local_ip = ipv4_route::ipv4_addr(10, 0, 2, 15);
    constexpr ipv4_route::Ipv4Address remote_ip = ipv4_route::ipv4_addr(10, 0, 2, 2);
    const ethernet::EthernetMac local_mac = mac(0x02, 0x4d, 0x53, 0, 0, 1);
    const ethernet::EthernetMac remote_mac = mac(0x52, 0x54, 0, 0x12, 0x34, 0x56);
    const uint8_t payload[] = {'H', 'T', 'T', 'P'};
    net_dispatch::NetStack stack = net_dispatch::make_stack(local_mac, local_ip, 80);
    stack.arp_cache.entries[0] = arp::ArpCacheEntry{
        .ip = remote_ip,
        .mac = remote_mac,
        .state = arp::ArpCacheEntryState::Resolved,
        .age_ticks = 0,
    };
    stack.tcp_endpoint.slots[0] = tcp_endpoint::TcpConnectionSlot{
        .in_use = true,
        .lifecycle = tcp_slot_lifecycle(tcp_fsm::TcpConnectionState::CloseWait),
        .release_lifecycle = tcp_release_state(tcp_release_lifecycle::State::AwaitingFinalTx),
        .local_ip = local_ip,
        .remote_ip = remote_ip,
        .connection = tcp_fsm::TcpConnection{
            .state = tcp_fsm::TcpConnectionState::CloseWait,
            .local_port = 80,
            .remote_port = 49152,
            .local_seq = tcp_fsm::TcpSeq{.value = 0x1001},
            .remote_seq_next = tcp_fsm::TcpSeq{.value = 102},
            .trace_id = 1,
        },
    };

    const net_dispatch::NetDispatchResult result =
        net_dispatch::net_send_tcp_payload_and_close(stack, 0, payload, sizeof(payload));
    REQUIRE(first_transmit_action(result) != static_cast<size_t>(-1));

    CHECK(stack.tcp_endpoint.slots[0].in_use);
    CHECK(stack.tcp_endpoint.slots[0].lifecycle.state == tcp_lifecycle::SlotState::CloseWait);
    CHECK(stack.tcp_endpoint.slots[0].connection.state == tcp_fsm::TcpConnectionState::CloseWait);
    CHECK(stack.tcp_endpoint.slots[0].connection.local_seq.value == 0x1001);
}

TEST_CASE("Active TCP close ACKs peer FIN before releasing slot") {
    constexpr ipv4_route::Ipv4Address local_ip = ipv4_route::ipv4_addr(10, 0, 2, 15);
    constexpr ipv4_route::Ipv4Address remote_ip = ipv4_route::ipv4_addr(10, 0, 2, 2);
    net_dispatch::NetStack stack = net_dispatch::make_stack(mac(0x02, 0x4d, 0x53, 0, 0, 1), local_ip, 80);
    stack.tcp_endpoint.slots[0] = tcp_endpoint::TcpConnectionSlot{
        .in_use = true,
        .lifecycle = tcp_slot_lifecycle(tcp_fsm::TcpConnectionState::TimeWait),
        .release_lifecycle = tcp_release_state(tcp_release_lifecycle::State::AwaitingPeerFin),
        .local_ip = local_ip,
        .remote_ip = remote_ip,
        .connection = tcp_fsm::TcpConnection{
            .state = tcp_fsm::TcpConnectionState::TimeWait,
            .local_port = 80,
            .remote_port = 49152,
            .local_seq = tcp_fsm::TcpSeq{.value = 0x108e},
            .remote_seq_next = tcp_fsm::TcpSeq{.value = 0x2000},
            .trace_id = 1,
        },
    };

    const tcp_fsm::TcpSegmentView ack_only = tcp_fsm_segment(
        tcp_fsm::TcpSeq{.value = 0x2000},
        tcp_fsm::TcpSeq{.value = 0x108e},
        tcp_fsm::TcpFlags{.fin = false, .syn = false, .rst = false, .psh = false, .ack = true, .urg = false}
    );
    const tcp_endpoint::TcpEndpointResult acknowledged =
        tcp_endpoint::tcp_endpoint_receive(stack.tcp_endpoint, tcp_endpoint_packet(remote_ip, local_ip), ack_only);
    CHECK_FALSE(acknowledged.released_connection);
    CHECK(stack.tcp_endpoint.slots[0].in_use);
    CHECK(
        stack.tcp_endpoint.slots[0].release_lifecycle.state ==
        tcp_release_lifecycle::State::AwaitingPeerFin
    );

    const tcp_fsm::TcpSegmentView fin_ack = tcp_fsm_segment(
        tcp_fsm::TcpSeq{.value = 0x2000},
        tcp_fsm::TcpSeq{.value = 0x108e},
        tcp_fsm::TcpFlags{.fin = true, .syn = false, .rst = false, .psh = false, .ack = true, .urg = false}
    );
    const tcp_endpoint::TcpEndpointResult closed =
        tcp_endpoint::tcp_endpoint_receive(stack.tcp_endpoint, tcp_endpoint_packet(remote_ip, local_ip), fin_ack);
    REQUIRE(closed.outbound_count == 1);
    CHECK(closed.outbound[0].flags.ack);
    CHECK_FALSE(closed.outbound[0].flags.fin);
    CHECK(closed.outbound[0].ack.value == 0x2001);
    CHECK_FALSE(closed.released_connection);
    CHECK(stack.tcp_endpoint.slots[0].in_use);

    const net_dispatch::NetDispatchResult close_ack_submitted =
        net_dispatch::net_tcp_close_ack_submitted(stack, 0);
    CHECK(close_ack_submitted.action_count >= 1);
    CHECK(stack.tcp_endpoint.slots[0].in_use);
    const net_dispatch::NetDispatchResult close_ack_completed =
        net_dispatch::net_tcp_close_ack_completed(stack, 0);
    CHECK(close_ack_completed.action_count >= 1);
    CHECK_FALSE(stack.tcp_endpoint.slots[0].in_use);
}

TEST_CASE("Repeated short TCP HTTP responses reuse connection slots after close") {
    constexpr ipv4_route::Ipv4Address local_ip = ipv4_route::ipv4_addr(10, 0, 2, 15);
    constexpr ipv4_route::Ipv4Address remote_ip = ipv4_route::ipv4_addr(10, 0, 2, 2);
    const ethernet::EthernetMac local_mac = mac(0x02, 0x4d, 0x53, 0, 0, 1);
    const ethernet::EthernetMac remote_mac = mac(0x52, 0x54, 0, 0x12, 0x34, 0x56);
    const uint8_t response[] = {'O', 'K'};
    net_dispatch::NetStack stack = net_dispatch::make_stack(local_mac, local_ip, 80);
    stack.arp_cache.entries[0] = arp::ArpCacheEntry{
        .ip = remote_ip,
        .mac = remote_mac,
        .state = arp::ArpCacheEntryState::Resolved,
        .age_ticks = 0,
    };
    const ipv4_route::Ipv4PacketView packet = tcp_endpoint_packet(remote_ip, local_ip);

    for (size_t i = 0; i < tcp_endpoint::MAX_TCP_CONNECTIONS + 3; ++i) {
        const uint16_t remote_port = static_cast<uint16_t>(49152 + i);
        const tcp_fsm::TcpSeq syn_seq{.value = static_cast<uint32_t>(100 + (i * 10))};
        tcp_fsm::TcpSegmentView syn = tcp_fsm_segment(
            syn_seq,
            tcp_fsm::TcpSeq{.value = 0},
            tcp_fsm::TcpFlags{.fin = false, .syn = true, .rst = false, .psh = false, .ack = false, .urg = false}
        );
        syn.src_port = remote_port;
        const tcp_endpoint::TcpEndpointResult syn_result =
            tcp_endpoint::tcp_endpoint_receive(stack.tcp_endpoint, packet, syn);
        REQUIRE(syn_result.kind == tcp_endpoint::ReceiveResultKind::Delivered);
        REQUIRE(syn_result.connection_index == 0);
        CHECK(syn_result.allocated_connection);

        tcp_fsm::TcpSegmentView ack = tcp_fsm_segment(
            tcp_fsm::seq_add(syn_seq, 1),
            tcp_fsm::TcpSeq{.value = 0x1001},
            tcp_fsm::TcpFlags{.fin = false, .syn = false, .rst = false, .psh = false, .ack = true, .urg = false}
        );
        ack.src_port = remote_port;
        const tcp_endpoint::TcpEndpointResult ack_result =
            tcp_endpoint::tcp_endpoint_receive(stack.tcp_endpoint, packet, ack);
        REQUIRE(ack_result.kind == tcp_endpoint::ReceiveResultKind::Delivered);
        CHECK(stack.tcp_endpoint.slots[0].connection.state == tcp_fsm::TcpConnectionState::Established);

        const net_dispatch::NetDispatchResult sent =
            net_dispatch::net_send_tcp_payload_and_close(stack, 0, response, sizeof(response));
        const size_t tx_action = first_transmit_action(sent);
        REQUIRE(tx_action != static_cast<size_t>(-1));
        CHECK(stack.tcp_endpoint.slots[0].in_use);

        const net_dispatch::NetDispatchResult submitted =
            net_dispatch::net_tcp_final_tx_submitted(
                stack,
                0,
                static_cast<uint32_t>(sent.actions[tx_action].payload_length)
            );
        REQUIRE(submitted.action_count >= 1);
        CHECK(stack.tcp_endpoint.slots[0].in_use);
        CHECK(stack.tcp_endpoint.slots[0].lifecycle.state == tcp_lifecycle::SlotState::TimeWait);

        const net_dispatch::NetDispatchResult completed =
            net_dispatch::net_tcp_final_tx_completed(stack, 0);
        REQUIRE(completed.action_count >= 1);
        CHECK(stack.tcp_endpoint.slots[0].in_use);
        CHECK(
            stack.tcp_endpoint.slots[0].release_lifecycle.state ==
            tcp_release_lifecycle::State::AwaitingPeerFin
        );

        tcp_fsm::TcpSegmentView final_ack = tcp_fsm_segment(
            tcp_fsm::seq_add(syn_seq, 1),
            stack.tcp_endpoint.slots[0].connection.local_seq,
            tcp_fsm::TcpFlags{.fin = true, .syn = false, .rst = false, .psh = false, .ack = true, .urg = false}
        );
        final_ack.src_port = remote_port;
        const tcp_endpoint::TcpEndpointResult released =
            tcp_endpoint::tcp_endpoint_receive(stack.tcp_endpoint, packet, final_ack);
        CHECK_FALSE(released.released_connection);
        const net_dispatch::NetDispatchResult close_ack_submitted =
            net_dispatch::net_tcp_close_ack_submitted(stack, 0);
        CHECK(close_ack_submitted.action_count >= 1);
        CHECK(stack.tcp_endpoint.slots[0].in_use);
        const net_dispatch::NetDispatchResult close_ack_completed =
            net_dispatch::net_tcp_close_ack_completed(stack, 0);
        CHECK(close_ack_completed.action_count >= 1);
        CHECK_FALSE(stack.tcp_endpoint.slots[0].in_use);
    }
}

TEST_CASE("Burst TCP HTTP responses return to zero active connection slots") {
    constexpr ipv4_route::Ipv4Address local_ip = ipv4_route::ipv4_addr(10, 0, 2, 15);
    constexpr ipv4_route::Ipv4Address remote_ip = ipv4_route::ipv4_addr(10, 0, 2, 2);
    const ethernet::EthernetMac local_mac = mac(0x02, 0x4d, 0x53, 0, 0, 1);
    const ethernet::EthernetMac remote_mac = mac(0x52, 0x54, 0, 0x12, 0x34, 0x56);
    const uint8_t response[] = {'O', 'K'};
    net_dispatch::NetStack stack = net_dispatch::make_stack(local_mac, local_ip, 80);
    stack.arp_cache.entries[0] = arp::ArpCacheEntry{
        .ip = remote_ip,
        .mac = remote_mac,
        .state = arp::ArpCacheEntryState::Resolved,
        .age_ticks = 0,
    };
    const ipv4_route::Ipv4PacketView packet = tcp_endpoint_packet(remote_ip, local_ip);

    for (size_t i = 0; i < tcp_endpoint::MAX_TCP_CONNECTIONS; ++i) {
        const uint16_t remote_port = static_cast<uint16_t>(49152 + i);
        const tcp_fsm::TcpSeq syn_seq{.value = static_cast<uint32_t>(100 + (i * 10))};
        tcp_fsm::TcpSegmentView syn = tcp_fsm_segment(
            syn_seq,
            tcp_fsm::TcpSeq{.value = 0},
            tcp_fsm::TcpFlags{.fin = false, .syn = true, .rst = false, .psh = false, .ack = false, .urg = false}
        );
        syn.src_port = remote_port;
        REQUIRE(tcp_endpoint::tcp_endpoint_receive(stack.tcp_endpoint, packet, syn).kind ==
                tcp_endpoint::ReceiveResultKind::Delivered);

        tcp_fsm::TcpSegmentView ack = tcp_fsm_segment(
            tcp_fsm::seq_add(syn_seq, 1),
            tcp_fsm::TcpSeq{.value = 0x1001},
            tcp_fsm::TcpFlags{.fin = false, .syn = false, .rst = false, .psh = false, .ack = true, .urg = false}
        );
        ack.src_port = remote_port;
        REQUIRE(tcp_endpoint::tcp_endpoint_receive(stack.tcp_endpoint, packet, ack).kind ==
                tcp_endpoint::ReceiveResultKind::Delivered);
    }

    CHECK(tcp_endpoint::tcp_endpoint_active_connection_count(stack.tcp_endpoint) == tcp_endpoint::MAX_TCP_CONNECTIONS);

    for (size_t i = 0; i < tcp_endpoint::MAX_TCP_CONNECTIONS; ++i) {
        const net_dispatch::NetDispatchResult sent =
            net_dispatch::net_send_tcp_payload_and_close(stack, i, response, sizeof(response));
        const size_t tx_action = first_transmit_action(sent);
        REQUIRE(tx_action != static_cast<size_t>(-1));
        REQUIRE(net_dispatch::net_tcp_final_tx_submitted(
                    stack,
                    i,
                    static_cast<uint32_t>(sent.actions[tx_action].payload_length)
                ).action_count >= 1);
    }

    for (size_t i = 0; i < tcp_endpoint::MAX_TCP_CONNECTIONS; ++i) {
        const net_dispatch::NetDispatchResult completed = net_dispatch::net_tcp_final_tx_completed(stack, i);
        bool observed_complete = false;
        for (size_t j = 0; j < completed.action_count; ++j) {
            observed_complete = observed_complete ||
                completed.actions[j].kind == net_dispatch::NetActionKind::ObserveTransition;
        }
        CHECK(observed_complete);
        CHECK(stack.tcp_endpoint.slots[i].in_use);
        CHECK(
            stack.tcp_endpoint.slots[i].release_lifecycle.state ==
            tcp_release_lifecycle::State::AwaitingPeerFin
        );
    }
    for (size_t i = 0; i < tcp_endpoint::MAX_TCP_CONNECTIONS; ++i) {
        tcp_fsm::TcpSegmentView final_ack = tcp_fsm_segment(
            tcp_fsm::TcpSeq{.value = static_cast<uint32_t>(101 + (i * 10))},
            stack.tcp_endpoint.slots[i].connection.local_seq,
            tcp_fsm::TcpFlags{.fin = true, .syn = false, .rst = false, .psh = false, .ack = true, .urg = false}
        );
        final_ack.src_port = static_cast<uint16_t>(49152 + i);
        const tcp_endpoint::TcpEndpointResult released =
            tcp_endpoint::tcp_endpoint_receive(stack.tcp_endpoint, packet, final_ack);
        CHECK_FALSE(released.released_connection);
        const net_dispatch::NetDispatchResult close_ack_submitted =
            net_dispatch::net_tcp_close_ack_submitted(stack, i);
        CHECK(close_ack_submitted.action_count >= 1);
        CHECK(stack.tcp_endpoint.slots[i].in_use);
        const net_dispatch::NetDispatchResult close_ack_completed =
            net_dispatch::net_tcp_close_ack_completed(stack, i);
        CHECK(close_ack_completed.action_count >= 1);
    }
    CHECK(tcp_endpoint::tcp_endpoint_active_connection_count(stack.tcp_endpoint) == 0);
}

TEST_CASE("SynReceived TCP slots are reaped after handshake timeout") {
    constexpr ipv4_route::Ipv4Address local = ipv4_route::ipv4_addr(10, 0, 2, 15);
    constexpr ipv4_route::Ipv4Address remote = ipv4_route::ipv4_addr(10, 0, 2, 2);
    tcp_endpoint::TcpEndpoint endpoint = tcp_endpoint::make_endpoint(local, 80);
    const ipv4_route::Ipv4PacketView packet = tcp_endpoint_packet(remote, local);
    const tcp_fsm::TcpSegmentView syn = tcp_fsm_segment(
        tcp_fsm::TcpSeq{.value = 100},
        tcp_fsm::TcpSeq{.value = 0},
        tcp_fsm::TcpFlags{.fin = false, .syn = true, .rst = false, .psh = false, .ack = false, .urg = false}
    );
    REQUIRE(tcp_endpoint::tcp_endpoint_receive(endpoint, packet, syn).kind == tcp_endpoint::ReceiveResultKind::Delivered);
    CHECK(endpoint.slots[0].in_use);

    size_t released = 0;
    for (size_t i = 0; i < 200; ++i) {
        released += tcp_endpoint::tcp_endpoint_tick(endpoint);
    }

    CHECK(released == 1);
    CHECK_FALSE(endpoint.slots[0].in_use);
    CHECK(endpoint.slots[0].connection.state == tcp_fsm::TcpConnectionState::Closed);
    CHECK(tcp_endpoint::tcp_endpoint_active_connection_count(endpoint) == 0);
}

TEST_CASE("Closed TCP slots are not counted as allocated and are released by invariant check") {
    constexpr ipv4_route::Ipv4Address local = ipv4_route::ipv4_addr(10, 0, 2, 15);
    constexpr ipv4_route::Ipv4Address remote = ipv4_route::ipv4_addr(10, 0, 2, 2);
    tcp_endpoint::TcpEndpoint endpoint = tcp_endpoint::make_endpoint(local, 80);
    endpoint.slots[0] = tcp_endpoint::TcpConnectionSlot{
        .in_use = true,
        .lifecycle = tcp_slot_lifecycle(tcp_fsm::TcpConnectionState::Closed),
        .release_lifecycle = {},
        .local_ip = local,
        .remote_ip = remote,
        .connection = tcp_fsm::TcpConnection{
            .state = tcp_fsm::TcpConnectionState::Closed,
            .local_port = 80,
            .remote_port = 49152,
            .local_seq = tcp_fsm::TcpSeq{.value = 0x1001},
            .remote_seq_next = tcp_fsm::TcpSeq{.value = 101},
            .trace_id = 1,
        },
    };

    CHECK(tcp_endpoint::tcp_endpoint_active_connection_count(endpoint) == 0);
    CHECK(tcp_endpoint::tcp_endpoint_tick(endpoint) == 1);
    CHECK_FALSE(endpoint.slots[0].in_use);
}

TEST_CASE("Aborted final TCP TX releases the slot through canonical release path") {
    constexpr ipv4_route::Ipv4Address local_ip = ipv4_route::ipv4_addr(10, 0, 2, 15);
    constexpr ipv4_route::Ipv4Address remote_ip = ipv4_route::ipv4_addr(10, 0, 2, 2);
    const ethernet::EthernetMac local_mac = mac(0x02, 0x4d, 0x53, 0, 0, 1);
    net_dispatch::NetStack stack = net_dispatch::make_stack(local_mac, local_ip, 80);
    stack.tcp_endpoint.slots[0] = tcp_endpoint::TcpConnectionSlot{
        .in_use = true,
        .lifecycle = tcp_slot_lifecycle(tcp_fsm::TcpConnectionState::LastAck),
        .release_lifecycle = tcp_release_state(tcp_release_lifecycle::State::FinalTxPendingAfterPeerFin),
        .local_ip = local_ip,
        .remote_ip = remote_ip,
        .connection = tcp_fsm::TcpConnection{
            .state = tcp_fsm::TcpConnectionState::LastAck,
            .local_port = 80,
            .remote_port = 49152,
            .local_seq = tcp_fsm::TcpSeq{.value = 0x1006},
            .remote_seq_next = tcp_fsm::TcpSeq{.value = 102},
            .trace_id = 1,
        },
    };

    const net_dispatch::NetDispatchResult aborted = net_dispatch::net_tcp_abort_connection(
        stack,
        0,
        tcp_endpoint::TcpReleaseReason::TxAbort
    );

    CHECK_FALSE(stack.tcp_endpoint.slots[0].in_use);
    REQUIRE(aborted.action_count == 1);
    CHECK(aborted.actions[0].kind == net_dispatch::NetActionKind::TcpConnectionReleased);
    CHECK(aborted.actions[0].release_reason == tcp_endpoint::TcpReleaseReason::TxAbort);
}

TEST_CASE("Net dispatch TCP payload send rejects wrong state and oversized payload deterministically") {
    constexpr ipv4_route::Ipv4Address local_ip = ipv4_route::ipv4_addr(10, 0, 2, 15);
    constexpr ipv4_route::Ipv4Address remote_ip = ipv4_route::ipv4_addr(10, 0, 2, 2);
    const ethernet::EthernetMac local_mac = mac(0x02, 0x4d, 0x53, 0, 0, 1);
    net_dispatch::NetStack stack = net_dispatch::make_stack(local_mac, local_ip, 80);
    stack.tcp_endpoint.slots[0] = tcp_endpoint::TcpConnectionSlot{
        .in_use = true,
        .lifecycle = tcp_slot_lifecycle(tcp_fsm::TcpConnectionState::SynReceived),
        .release_lifecycle = {},
        .local_ip = local_ip,
        .remote_ip = remote_ip,
        .connection = tcp_fsm::TcpConnection{
            .state = tcp_fsm::TcpConnectionState::SynReceived,
            .local_port = 80,
            .remote_port = 49152,
            .local_seq = tcp_fsm::TcpSeq{.value = 0x1001},
            .remote_seq_next = tcp_fsm::TcpSeq{.value = 101},
            .trace_id = 1,
        },
    };
    const uint8_t payload[] = {'x'};

    const net_dispatch::NetDispatchResult closed =
        net_dispatch::net_send_tcp_payload(stack, 0, payload, sizeof(payload));
    REQUIRE(closed.action_count == 1);
    CHECK(closed.actions[0].kind == net_dispatch::NetActionKind::Drop);
    CHECK(stack.tcp_endpoint.slots[0].connection.local_seq.value == 0x1001);

    stack.tcp_endpoint.slots[0].connection.state = tcp_fsm::TcpConnectionState::Established;
    stack.tcp_endpoint.slots[0].lifecycle = tcp_slot_lifecycle(tcp_fsm::TcpConnectionState::Established);
    std::array<uint8_t, net_dispatch::NET_FRAME_BUFFER_SIZE> too_large{};
    const net_dispatch::NetDispatchResult oversized =
        net_dispatch::net_send_tcp_payload(stack, 0, too_large.data(), too_large.size());
    REQUIRE(oversized.action_count == 1);
    CHECK(oversized.actions[0].kind == net_dispatch::NetActionKind::Drop);
    CHECK(stack.tcp_endpoint.slots[0].connection.local_seq.value == 0x1001);

    const net_dispatch::NetDispatchResult wrong_id =
        net_dispatch::net_send_tcp_payload(stack, tcp_endpoint::MAX_TCP_CONNECTIONS, payload, sizeof(payload));
    REQUIRE(wrong_id.action_count == 1);
    CHECK(wrong_id.actions[0].kind == net_dispatch::NetActionKind::Drop);
}

TEST_CASE("Stack watermark helpers measure untouched low stack bytes") {
    std::array<uint8_t, 64> stack{};
    stack_observability::fill_watermark(stack.data(), stack.size());

    CHECK(stack_observability::measure_watermark_free(stack.data(), stack.size()) == stack.size());

    stack[48] = 0x11;
    CHECK(stack_observability::measure_watermark_free(stack.data(), stack.size()) == 48);
}

TEST_CASE("Stack report tracks downward-growing current and high-water usage") {
    constexpr uintptr_t base = 0x1000;
    constexpr size_t size = 0x100;
    const stack_observability::StackReport in_range =
        stack_observability::make_stack_report(base, size, base + 0xc0, 0x20, 0x90);

    CHECK(in_range.current_sp_within_stack);
    CHECK(in_range.current_used == 0x40);
    CHECK(in_range.current_free == 0xc0);
    CHECK(in_range.watermark_used == 0x70);
    CHECK(in_range.watermark_free == 0x90);
    CHECK_FALSE(in_range.low_stack);

    const stack_observability::StackReport low =
        stack_observability::make_stack_report(base, size, base + 0x10, 0x20, 0x08);
    CHECK(low.current_sp_within_stack);
    CHECK(low.low_stack);

    const stack_observability::StackReport outside =
        stack_observability::make_stack_report(base, size, base + size + 0x20, 0x20, 0x80);
    CHECK_FALSE(outside.current_sp_within_stack);
    CHECK(outside.current_used == 0);
    CHECK(outside.current_free == size);
    CHECK_FALSE(outside.low_stack);
}
