#pragma once

#include "ipv4_route.hpp"

#include <stddef.h>
#include <stdint.h>

namespace dhcp {

constexpr uint16_t DHCP_CLIENT_PORT = 68;
constexpr uint16_t DHCP_SERVER_PORT = 67;
constexpr uint32_t DHCP_MAGIC_COOKIE = 0x63825363;
constexpr uint64_t DHCP_FIXED_HEADER_SIZE = 236;
constexpr uint64_t DHCP_MAGIC_COOKIE_SIZE = 4;
constexpr uint64_t DHCP_MIN_PACKET_SIZE = DHCP_FIXED_HEADER_SIZE + DHCP_MAGIC_COOKIE_SIZE;

constexpr uint8_t DHCP_OP_BOOTREQUEST = 1;
constexpr uint8_t DHCP_OP_BOOTREPLY = 2;
constexpr uint8_t DHCP_HTYPE_ETHERNET = 1;
constexpr uint8_t DHCP_HLEN_ETHERNET = 6;

enum class DhcpMessageType : uint8_t {
    Discover = 1,
    Offer = 2,
    Request = 3,
    Decline = 4,
    Ack = 5,
    Nak = 6,
    Release = 7,
};

enum class DhcpOption : uint8_t {
    Pad = 0,
    SubnetMask = 1,
    Router = 3,
    DnsServer = 6,
    RequestedIpAddress = 50,
    LeaseTime = 51,
    MessageType = 53,
    ServerIdentifier = 54,
    ParameterRequestList = 55,
    End = 255,
};

struct DhcpClientMac {
    uint8_t bytes[6];
};

enum class DhcpParseStatus {
    Ok,
    NullInput,
    NullOutput,
    TooShort,
    BadMagicCookie,
    OptionOverrun,
};

struct DhcpParsedPacket {
    uint8_t op;
    uint32_t xid;
    uint16_t secs;
    uint16_t flags;
    ipv4_route::Ipv4Address ciaddr;
    ipv4_route::Ipv4Address yiaddr;
    ipv4_route::Ipv4Address siaddr;
    ipv4_route::Ipv4Address giaddr;
    uint8_t chaddr[16];
    bool has_message_type;
    DhcpMessageType message_type;
    bool has_server_identifier;
    ipv4_route::Ipv4Address server_identifier;
    bool has_subnet_mask;
    ipv4_route::Ipv4Address subnet_mask;
    bool has_router;
    ipv4_route::Ipv4Address router;
    bool has_dns_server;
    ipv4_route::Ipv4Address dns_server;
    bool has_lease_time;
    uint32_t lease_time;
};

enum class DhcpBuildStatus {
    Ok,
    NullOutput,
    BufferTooSmall,
};

struct DhcpBuildResult {
    DhcpBuildStatus status;
    uint64_t size;
};

enum class DhcpClientState {
    Init,
    Selecting,
    Requesting,
    Bound,
};

struct DhcpLease {
    ipv4_route::Ipv4Address ip;
    ipv4_route::Ipv4Address subnet_mask;
    ipv4_route::Ipv4Address router;
    ipv4_route::Ipv4Address dns_server;
    uint32_t lease_time;
    ipv4_route::Ipv4Address server_identifier;
};

struct DhcpClient {
    DhcpClientState state;
    uint32_t xid;
    DhcpClientMac client_mac;
    ipv4_route::Ipv4Address offered_ip;
    ipv4_route::Ipv4Address server_identifier;
    DhcpLease lease;
};

enum class DhcpAction {
    SendDiscover,
    SendRequest,
    LeaseBound,
    Drop,
    ObserveTransition,
};

constexpr size_t DHCP_MAX_ACTIONS = 4;

struct DhcpActionRecord {
    DhcpAction kind;
    DhcpClientState from;
    DhcpClientState to;
};

struct DhcpOutboundPayload {
    bool present;
    uint8_t* bytes;
    uint64_t size;
};

struct DhcpStepResult {
    DhcpActionRecord actions[DHCP_MAX_ACTIONS];
    size_t action_count;
    DhcpBuildResult build;
    DhcpOutboundPayload outbound;
};

bool mac_eq(DhcpClientMac left, DhcpClientMac right);
DhcpClientMac packet_client_mac(const DhcpParsedPacket& packet);

DhcpParseStatus parse_packet(const uint8_t* bytes, uint64_t size, DhcpParsedPacket* out);

DhcpBuildResult build_discover_payload(
    DhcpClientMac client_mac,
    uint32_t xid,
    uint8_t* output,
    uint64_t output_capacity
);

DhcpBuildResult build_request_payload(
    DhcpClientMac client_mac,
    uint32_t xid,
    ipv4_route::Ipv4Address requested_ip,
    ipv4_route::Ipv4Address server_identifier,
    uint8_t* output,
    uint64_t output_capacity
);

DhcpStepResult dhcp_client_start(DhcpClient& client, uint8_t* output, uint64_t output_capacity);
DhcpStepResult dhcp_client_receive(
    DhcpClient& client,
    const DhcpParsedPacket& packet,
    uint8_t* output,
    uint64_t output_capacity
);

} // namespace dhcp
