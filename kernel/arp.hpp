#pragma once

#include "ethernet.hpp"
#include "ipv4_route.hpp"

#include <stddef.h>
#include <stdint.h>

namespace arp {

constexpr uint16_t ARP_HARDWARE_ETHERNET = 1;
constexpr uint16_t ARP_PROTOCOL_IPV4 = ethernet::ETHERTYPE_IPV4;
constexpr uint8_t ARP_ETHERNET_HARDWARE_LENGTH = 6;
constexpr uint8_t ARP_IPV4_PROTOCOL_LENGTH = 4;
constexpr uint16_t ARP_OPCODE_REQUEST = 1;
constexpr uint16_t ARP_OPCODE_REPLY = 2;
constexpr uint64_t ARP_IPV4_PACKET_SIZE = 28;
constexpr size_t ARP_CACHE_CAPACITY = 8;

struct ArpIpv4Packet {
    uint16_t hardware_type;
    uint16_t protocol_type;
    uint8_t hardware_length;
    uint8_t protocol_length;
    uint16_t opcode;
    ethernet::EthernetMac sender_mac;
    ipv4_route::Ipv4Address sender_ip;
    ethernet::EthernetMac target_mac;
    ipv4_route::Ipv4Address target_ip;
};

enum class ParseResult {
    Ok,
    NullInput,
    NullOutput,
    TooShort,
    UnsupportedShape,
    UnsupportedOpcode,
};

ParseResult parse_arp_ipv4_packet(const uint8_t* bytes, uint64_t size, ArpIpv4Packet* out);

enum class BuildResult {
    Ok,
    NullOutput,
    BufferTooSmall,
};

struct BuildOutput {
    BuildResult result;
    uint64_t size;
};

BuildOutput build_arp_ipv4_request(
    ethernet::EthernetMac local_mac,
    ipv4_route::Ipv4Address local_ip,
    ipv4_route::Ipv4Address target_ip,
    uint8_t* output,
    uint64_t output_capacity
);

BuildOutput build_arp_ipv4_reply(
    ethernet::EthernetMac local_mac,
    ipv4_route::Ipv4Address local_ip,
    ethernet::EthernetMac requester_mac,
    ipv4_route::Ipv4Address requester_ip,
    uint8_t* output,
    uint64_t output_capacity
);

enum class ArpCacheEntryState {
    Empty,
    Pending,
    Resolved,
};

struct ArpCacheEntry {
    ipv4_route::Ipv4Address ip;
    ethernet::EthernetMac mac;
    ArpCacheEntryState state;
    uint64_t age_ticks;
};

struct ArpCache {
    ArpCacheEntry entries[ARP_CACHE_CAPACITY];
};

enum class ArpResolutionKind {
    Resolved,
    ArpRequest,
    Pending,
    CacheFull,
    BuildError,
};

struct ArpResolutionResult {
    ArpResolutionKind kind;
    ethernet::EthernetMac destination_mac;
    uint8_t arp_payload[ARP_IPV4_PACKET_SIZE];
    uint64_t arp_payload_size;
};

ArpResolutionResult arp_cache_resolve_ipv4(
    ArpCache& cache,
    ethernet::EthernetMac local_mac,
    ipv4_route::Ipv4Address local_ip,
    ipv4_route::Ipv4Address target_ip
);

bool arp_cache_learn_ipv4(
    ArpCache& cache,
    ipv4_route::Ipv4Address ip,
    ethernet::EthernetMac mac
);

enum class ArpReceiveKind {
    NoReply,
    Reply,
    BuildError,
};

struct ArpReceiveResult {
    ArpReceiveKind kind;
    uint8_t arp_payload[ARP_IPV4_PACKET_SIZE];
    uint64_t arp_payload_size;
};

ArpReceiveResult arp_cache_receive_packet(
    ArpCache& cache,
    const ArpIpv4Packet& packet,
    ethernet::EthernetMac local_mac,
    ipv4_route::Ipv4Address local_ip
);

enum class OutboundEthernetKind {
    Ipv4Frame,
    ArpRequestFrame,
    ArpReplyFrame,
    Pending,
    Drop,
};

enum class OutboundEthernetResult {
    Ok,
    NullInput,
    NullOutput,
    InvalidIpv4Packet,
    BufferTooSmall,
    CacheFull,
    BuildError,
};

struct OutboundEthernetOutput {
    OutboundEthernetKind kind;
    OutboundEthernetResult result;
    uint64_t size;
};

OutboundEthernetOutput build_ipv4_ethernet_frame(
    ethernet::EthernetMac local_mac,
    ethernet::EthernetMac destination_mac,
    const uint8_t* ipv4_packet,
    uint64_t ipv4_packet_size,
    uint8_t* output,
    uint64_t output_capacity
);

OutboundEthernetOutput build_arp_request_ethernet_frame(
    ethernet::EthernetMac local_mac,
    ipv4_route::Ipv4Address local_ip,
    ipv4_route::Ipv4Address target_ip,
    uint8_t* output,
    uint64_t output_capacity
);

OutboundEthernetOutput build_arp_reply_ethernet_frame(
    ethernet::EthernetMac local_mac,
    ipv4_route::Ipv4Address local_ip,
    ethernet::EthernetMac requester_mac,
    ipv4_route::Ipv4Address requester_ip,
    uint8_t* output,
    uint64_t output_capacity
);

} // namespace arp
