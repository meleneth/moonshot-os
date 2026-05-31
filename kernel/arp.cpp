#include "arp.hpp"

namespace arp {

namespace {

uint16_t read_be16(const uint8_t* bytes) {
    return static_cast<uint16_t>((static_cast<uint16_t>(bytes[0]) << 8) | bytes[1]);
}

uint32_t read_be32(const uint8_t* bytes) {
    return (static_cast<uint32_t>(bytes[0]) << 24) |
           (static_cast<uint32_t>(bytes[1]) << 16) |
           (static_cast<uint32_t>(bytes[2]) << 8) |
           static_cast<uint32_t>(bytes[3]);
}

void write_be16(uint8_t* bytes, uint16_t value) {
    bytes[0] = static_cast<uint8_t>((value >> 8) & 0xff);
    bytes[1] = static_cast<uint8_t>(value & 0xff);
}

void write_be32(uint8_t* bytes, uint32_t value) {
    bytes[0] = static_cast<uint8_t>((value >> 24) & 0xff);
    bytes[1] = static_cast<uint8_t>((value >> 16) & 0xff);
    bytes[2] = static_cast<uint8_t>((value >> 8) & 0xff);
    bytes[3] = static_cast<uint8_t>(value & 0xff);
}

void copy_mac(uint8_t* dest, ethernet::EthernetMac mac) {
    for (uint8_t i = 0; i < 6; ++i) {
        dest[i] = mac.bytes[i];
    }
}

ethernet::EthernetMac zero_mac() {
    return ethernet::EthernetMac{{0, 0, 0, 0, 0, 0}};
}

BuildOutput build_packet(
    uint16_t opcode,
    ethernet::EthernetMac sender_mac,
    ipv4_route::Ipv4Address sender_ip,
    ethernet::EthernetMac target_mac,
    ipv4_route::Ipv4Address target_ip,
    uint8_t* output,
    uint64_t output_capacity
) {
    if (output == nullptr) return BuildOutput{.result = BuildResult::NullOutput, .size = 0};
    if (output_capacity < ARP_IPV4_PACKET_SIZE) {
        return BuildOutput{.result = BuildResult::BufferTooSmall, .size = 0};
    }

    write_be16(output, ARP_HARDWARE_ETHERNET);
    write_be16(output + 2, ARP_PROTOCOL_IPV4);
    output[4] = ARP_ETHERNET_HARDWARE_LENGTH;
    output[5] = ARP_IPV4_PROTOCOL_LENGTH;
    write_be16(output + 6, opcode);
    copy_mac(output + 8, sender_mac);
    write_be32(output + 14, sender_ip.value);
    copy_mac(output + 18, target_mac);
    write_be32(output + 24, target_ip.value);
    return BuildOutput{.result = BuildResult::Ok, .size = ARP_IPV4_PACKET_SIZE};
}

ArpCacheEntry* find_entry(ArpCache& cache, ipv4_route::Ipv4Address ip) {
    for (size_t i = 0; i < ARP_CACHE_CAPACITY; ++i) {
        if (cache.entries[i].state != ArpCacheEntryState::Empty && ipv4_route::addr_eq(cache.entries[i].ip, ip)) {
            return &cache.entries[i];
        }
    }
    return nullptr;
}

ArpCacheEntry* first_empty_entry(ArpCache& cache) {
    for (size_t i = 0; i < ARP_CACHE_CAPACITY; ++i) {
        if (cache.entries[i].state == ArpCacheEntryState::Empty) {
            return &cache.entries[i];
        }
    }
    return nullptr;
}

bool learn_sender(ArpCache& cache, ipv4_route::Ipv4Address ip, ethernet::EthernetMac mac) {
    ArpCacheEntry* entry = find_entry(cache, ip);
    if (entry == nullptr) {
        entry = first_empty_entry(cache);
    }
    if (entry == nullptr) return false;

    entry->ip = ip;
    entry->mac = mac;
    entry->state = ArpCacheEntryState::Resolved;
    entry->age_ticks = 0;
    return true;
}

} // namespace

ParseResult parse_arp_ipv4_packet(const uint8_t* bytes, uint64_t size, ArpIpv4Packet* out) {
    if (out == nullptr) return ParseResult::NullOutput;
    if (bytes == nullptr) return ParseResult::NullInput;
    if (size < ARP_IPV4_PACKET_SIZE) return ParseResult::TooShort;

    const uint16_t hardware_type = read_be16(bytes);
    const uint16_t protocol_type = read_be16(bytes + 2);
    const uint8_t hardware_length = bytes[4];
    const uint8_t protocol_length = bytes[5];
    const uint16_t opcode = read_be16(bytes + 6);
    if (hardware_type != ARP_HARDWARE_ETHERNET ||
        protocol_type != ARP_PROTOCOL_IPV4 ||
        hardware_length != ARP_ETHERNET_HARDWARE_LENGTH ||
        protocol_length != ARP_IPV4_PROTOCOL_LENGTH) {
        return ParseResult::UnsupportedShape;
    }
    if (opcode != ARP_OPCODE_REQUEST && opcode != ARP_OPCODE_REPLY) {
        return ParseResult::UnsupportedOpcode;
    }

    ethernet::EthernetMac sender_mac{};
    ethernet::EthernetMac target_mac{};
    for (uint8_t i = 0; i < 6; ++i) {
        sender_mac.bytes[i] = bytes[8 + i];
        target_mac.bytes[i] = bytes[18 + i];
    }

    *out = ArpIpv4Packet{
        .hardware_type = hardware_type,
        .protocol_type = protocol_type,
        .hardware_length = hardware_length,
        .protocol_length = protocol_length,
        .opcode = opcode,
        .sender_mac = sender_mac,
        .sender_ip = ipv4_route::Ipv4Address{.value = read_be32(bytes + 14)},
        .target_mac = target_mac,
        .target_ip = ipv4_route::Ipv4Address{.value = read_be32(bytes + 24)},
    };
    return ParseResult::Ok;
}

BuildOutput build_arp_ipv4_request(
    ethernet::EthernetMac local_mac,
    ipv4_route::Ipv4Address local_ip,
    ipv4_route::Ipv4Address target_ip,
    uint8_t* output,
    uint64_t output_capacity
) {
    return build_packet(ARP_OPCODE_REQUEST, local_mac, local_ip, zero_mac(), target_ip, output, output_capacity);
}

BuildOutput build_arp_ipv4_reply(
    ethernet::EthernetMac local_mac,
    ipv4_route::Ipv4Address local_ip,
    ethernet::EthernetMac requester_mac,
    ipv4_route::Ipv4Address requester_ip,
    uint8_t* output,
    uint64_t output_capacity
) {
    return build_packet(ARP_OPCODE_REPLY, local_mac, local_ip, requester_mac, requester_ip, output, output_capacity);
}

ArpResolutionResult arp_cache_resolve_ipv4(
    ArpCache& cache,
    ethernet::EthernetMac local_mac,
    ipv4_route::Ipv4Address local_ip,
    ipv4_route::Ipv4Address target_ip
) {
    ArpCacheEntry* entry = find_entry(cache, target_ip);
    if (entry != nullptr) {
        if (entry->state == ArpCacheEntryState::Resolved) {
            return ArpResolutionResult{
                .kind = ArpResolutionKind::Resolved,
                .destination_mac = entry->mac,
                .arp_payload = {},
                .arp_payload_size = 0,
            };
        }
        if (entry->state == ArpCacheEntryState::Pending) {
            return ArpResolutionResult{
                .kind = ArpResolutionKind::Pending,
                .destination_mac = {},
                .arp_payload = {},
                .arp_payload_size = 0,
            };
        }
    }

    entry = first_empty_entry(cache);
    if (entry == nullptr) {
        return ArpResolutionResult{
            .kind = ArpResolutionKind::CacheFull,
            .destination_mac = {},
            .arp_payload = {},
            .arp_payload_size = 0,
        };
    }

    entry->ip = target_ip;
    entry->mac = {};
    entry->state = ArpCacheEntryState::Pending;
    entry->age_ticks = 0;

    ArpResolutionResult result{
        .kind = ArpResolutionKind::ArpRequest,
        .destination_mac = {},
        .arp_payload = {},
        .arp_payload_size = 0,
    };
    const BuildOutput built =
        build_arp_ipv4_request(local_mac, local_ip, target_ip, result.arp_payload, sizeof(result.arp_payload));
    if (built.result != BuildResult::Ok) {
        result.kind = ArpResolutionKind::BuildError;
        return result;
    }
    result.arp_payload_size = built.size;
    return result;
}

bool arp_cache_learn_ipv4(
    ArpCache& cache,
    ipv4_route::Ipv4Address ip,
    ethernet::EthernetMac mac
) {
    return learn_sender(cache, ip, mac);
}

ArpReceiveResult arp_cache_receive_packet(
    ArpCache& cache,
    const ArpIpv4Packet& packet,
    ethernet::EthernetMac local_mac,
    ipv4_route::Ipv4Address local_ip
) {
    learn_sender(cache, packet.sender_ip, packet.sender_mac);

    if (packet.opcode != ARP_OPCODE_REQUEST || !ipv4_route::addr_eq(packet.target_ip, local_ip)) {
        return ArpReceiveResult{.kind = ArpReceiveKind::NoReply, .arp_payload = {}, .arp_payload_size = 0};
    }

    ArpReceiveResult result{.kind = ArpReceiveKind::Reply, .arp_payload = {}, .arp_payload_size = 0};
    const BuildOutput built = build_arp_ipv4_reply(
        local_mac,
        local_ip,
        packet.sender_mac,
        packet.sender_ip,
        result.arp_payload,
        sizeof(result.arp_payload)
    );
    if (built.result != BuildResult::Ok) {
        result.kind = ArpReceiveKind::BuildError;
        return result;
    }
    result.arp_payload_size = built.size;
    return result;
}

OutboundEthernetOutput build_ipv4_ethernet_frame(
    ethernet::EthernetMac local_mac,
    ethernet::EthernetMac destination_mac,
    const uint8_t* ipv4_packet,
    uint64_t ipv4_packet_size,
    uint8_t* output,
    uint64_t output_capacity
) {
    if (output == nullptr) {
        return OutboundEthernetOutput{.kind = OutboundEthernetKind::Drop, .result = OutboundEthernetResult::NullOutput, .size = 0};
    }
    if (ipv4_packet == nullptr) {
        return OutboundEthernetOutput{.kind = OutboundEthernetKind::Drop, .result = OutboundEthernetResult::NullInput, .size = 0};
    }
    if (ipv4_packet_size == 0) {
        return OutboundEthernetOutput{
            .kind = OutboundEthernetKind::Drop,
            .result = OutboundEthernetResult::InvalidIpv4Packet,
            .size = 0,
        };
    }

    const ethernet::BuildOutput built = ethernet::build_ethernet_frame(
        destination_mac,
        local_mac,
        ethernet::ETHERTYPE_IPV4,
        ipv4_packet,
        ipv4_packet_size,
        output,
        output_capacity
    );
    if (built.result != ethernet::BuildResult::Ok) {
        return OutboundEthernetOutput{
            .kind = OutboundEthernetKind::Drop,
            .result = OutboundEthernetResult::BufferTooSmall,
            .size = 0,
        };
    }

    return OutboundEthernetOutput{.kind = OutboundEthernetKind::Ipv4Frame, .result = OutboundEthernetResult::Ok, .size = built.size};
}

OutboundEthernetOutput build_arp_request_ethernet_frame(
    ethernet::EthernetMac local_mac,
    ipv4_route::Ipv4Address local_ip,
    ipv4_route::Ipv4Address target_ip,
    uint8_t* output,
    uint64_t output_capacity
) {
    if (output == nullptr) {
        return OutboundEthernetOutput{.kind = OutboundEthernetKind::Drop, .result = OutboundEthernetResult::NullOutput, .size = 0};
    }

    uint8_t arp_payload[ARP_IPV4_PACKET_SIZE]{};
    const BuildOutput arp_packet =
        build_arp_ipv4_request(local_mac, local_ip, target_ip, arp_payload, sizeof(arp_payload));
    if (arp_packet.result != BuildResult::Ok) {
        return OutboundEthernetOutput{.kind = OutboundEthernetKind::Drop, .result = OutboundEthernetResult::BuildError, .size = 0};
    }

    const ethernet::BuildOutput built = ethernet::build_ethernet_frame(
        ethernet::ETHERNET_BROADCAST_MAC,
        local_mac,
        ethernet::ETHERTYPE_ARP,
        arp_payload,
        arp_packet.size,
        output,
        output_capacity
    );
    if (built.result != ethernet::BuildResult::Ok) {
        return OutboundEthernetOutput{.kind = OutboundEthernetKind::Drop, .result = OutboundEthernetResult::BufferTooSmall, .size = 0};
    }

    return OutboundEthernetOutput{.kind = OutboundEthernetKind::ArpRequestFrame, .result = OutboundEthernetResult::Ok, .size = built.size};
}

OutboundEthernetOutput build_arp_reply_ethernet_frame(
    ethernet::EthernetMac local_mac,
    ipv4_route::Ipv4Address local_ip,
    ethernet::EthernetMac requester_mac,
    ipv4_route::Ipv4Address requester_ip,
    uint8_t* output,
    uint64_t output_capacity
) {
    if (output == nullptr) {
        return OutboundEthernetOutput{.kind = OutboundEthernetKind::Drop, .result = OutboundEthernetResult::NullOutput, .size = 0};
    }

    uint8_t arp_payload[ARP_IPV4_PACKET_SIZE]{};
    const BuildOutput arp_packet =
        build_arp_ipv4_reply(local_mac, local_ip, requester_mac, requester_ip, arp_payload, sizeof(arp_payload));
    if (arp_packet.result != BuildResult::Ok) {
        return OutboundEthernetOutput{.kind = OutboundEthernetKind::Drop, .result = OutboundEthernetResult::BuildError, .size = 0};
    }

    const ethernet::BuildOutput built = ethernet::build_ethernet_frame(
        requester_mac,
        local_mac,
        ethernet::ETHERTYPE_ARP,
        arp_payload,
        arp_packet.size,
        output,
        output_capacity
    );
    if (built.result != ethernet::BuildResult::Ok) {
        return OutboundEthernetOutput{.kind = OutboundEthernetKind::Drop, .result = OutboundEthernetResult::BufferTooSmall, .size = 0};
    }

    return OutboundEthernetOutput{.kind = OutboundEthernetKind::ArpReplyFrame, .result = OutboundEthernetResult::Ok, .size = built.size};
}

} // namespace arp
