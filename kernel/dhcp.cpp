#include "dhcp.hpp"

namespace dhcp {

namespace {

constexpr uint16_t DHCP_BROADCAST_FLAG = 0x8000;
constexpr uint64_t DHCP_XID_OFFSET = 4;
constexpr uint64_t DHCP_SECS_OFFSET = 8;
constexpr uint64_t DHCP_FLAGS_OFFSET = 10;
constexpr uint64_t DHCP_CIADDR_OFFSET = 12;
constexpr uint64_t DHCP_YIADDR_OFFSET = 16;
constexpr uint64_t DHCP_SIADDR_OFFSET = 20;
constexpr uint64_t DHCP_GIADDR_OFFSET = 24;
constexpr uint64_t DHCP_CHADDR_OFFSET = 28;
constexpr uint64_t DHCP_MAGIC_COOKIE_OFFSET = DHCP_FIXED_HEADER_SIZE;
constexpr uint64_t DHCP_OPTIONS_OFFSET = DHCP_FIXED_HEADER_SIZE + DHCP_MAGIC_COOKIE_SIZE;
constexpr uint64_t DHCP_DISCOVER_SIZE = DHCP_OPTIONS_OFFSET + 3 + 6 + 1;
constexpr uint64_t DHCP_REQUEST_SIZE = DHCP_OPTIONS_OFFSET + 3 + 6 + 6 + 1;
constexpr uint8_t DHCP_PARAMETER_REQUESTS[] = {
    static_cast<uint8_t>(DhcpOption::SubnetMask),
    static_cast<uint8_t>(DhcpOption::Router),
    static_cast<uint8_t>(DhcpOption::DnsServer),
    static_cast<uint8_t>(DhcpOption::LeaseTime),
};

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
    bytes[0] = static_cast<uint8_t>(value >> 8);
    bytes[1] = static_cast<uint8_t>(value);
}

void write_be32(uint8_t* bytes, uint32_t value) {
    bytes[0] = static_cast<uint8_t>(value >> 24);
    bytes[1] = static_cast<uint8_t>(value >> 16);
    bytes[2] = static_cast<uint8_t>(value >> 8);
    bytes[3] = static_cast<uint8_t>(value);
}

void write_ipv4(uint8_t* bytes, ipv4_route::Ipv4Address address) {
    write_be32(bytes, address.value);
}

void zero_bytes(uint8_t* bytes, uint64_t size) {
    for (uint64_t i = 0; i < size; ++i) {
        bytes[i] = 0;
    }
}

void copy_mac_to_chaddr(DhcpClientMac mac, uint8_t* output) {
    for (size_t i = 0; i < DHCP_HLEN_ETHERNET; ++i) {
        output[DHCP_CHADDR_OFFSET + i] = mac.bytes[i];
    }
}

void copy_chaddr(const uint8_t* input, uint8_t* output) {
    for (size_t i = 0; i < 16; ++i) {
        output[i] = input[DHCP_CHADDR_OFFSET + i];
    }
}

uint64_t write_option_message_type(uint8_t* output, uint64_t offset, DhcpMessageType type) {
    output[offset] = static_cast<uint8_t>(DhcpOption::MessageType);
    output[offset + 1] = 1;
    output[offset + 2] = static_cast<uint8_t>(type);
    return offset + 3;
}

uint64_t write_option_ipv4(uint8_t* output, uint64_t offset, DhcpOption option, ipv4_route::Ipv4Address address) {
    output[offset] = static_cast<uint8_t>(option);
    output[offset + 1] = 4;
    write_ipv4(output + offset + 2, address);
    return offset + 6;
}

uint64_t write_option_parameter_request_list(uint8_t* output, uint64_t offset) {
    output[offset] = static_cast<uint8_t>(DhcpOption::ParameterRequestList);
    output[offset + 1] = sizeof(DHCP_PARAMETER_REQUESTS);
    for (size_t i = 0; i < sizeof(DHCP_PARAMETER_REQUESTS); ++i) {
        output[offset + 2 + i] = DHCP_PARAMETER_REQUESTS[i];
    }
    return offset + 2 + sizeof(DHCP_PARAMETER_REQUESTS);
}

void write_bootrequest_header(DhcpClientMac client_mac, uint32_t xid, uint8_t* output, uint64_t size) {
    zero_bytes(output, size);
    output[0] = DHCP_OP_BOOTREQUEST;
    output[1] = DHCP_HTYPE_ETHERNET;
    output[2] = DHCP_HLEN_ETHERNET;
    write_be32(output + DHCP_XID_OFFSET, xid);
    write_be16(output + DHCP_SECS_OFFSET, 0);
    write_be16(output + DHCP_FLAGS_OFFSET, DHCP_BROADCAST_FLAG);
    copy_mac_to_chaddr(client_mac, output);
    write_be32(output + DHCP_MAGIC_COOKIE_OFFSET, DHCP_MAGIC_COOKIE);
}

void emit(DhcpStepResult& result, DhcpAction kind) {
    if (result.action_count >= DHCP_MAX_ACTIONS) {
        return;
    }
    result.actions[result.action_count] = DhcpActionRecord{
        .kind = kind,
        .from = DhcpClientState::Init,
        .to = DhcpClientState::Init,
    };
    ++result.action_count;
}

void emit_transition(DhcpStepResult& result, DhcpClientState from, DhcpClientState to) {
    if (result.action_count >= DHCP_MAX_ACTIONS) {
        return;
    }
    result.actions[result.action_count] = DhcpActionRecord{
        .kind = DhcpAction::ObserveTransition,
        .from = from,
        .to = to,
    };
    ++result.action_count;
}

void transition_to(DhcpStepResult& result, DhcpClient& client, DhcpClientState to) {
    const DhcpClientState from = client.state;
    client.state = to;
    emit_transition(result, from, to);
}

bool packet_matches_client(const DhcpClient& client, const DhcpParsedPacket& packet) {
    return packet.xid == client.xid && mac_eq(packet_client_mac(packet), client.client_mac);
}

bool message_type_is(const DhcpParsedPacket& packet, DhcpMessageType type) {
    return packet.has_message_type && packet.message_type == type;
}

void publish_outbound(DhcpStepResult& result, uint8_t* output, DhcpBuildResult build) {
    result.build = build;
    if (build.status == DhcpBuildStatus::Ok) {
        result.outbound = DhcpOutboundPayload{
            .present = true,
            .bytes = output,
            .size = build.size,
        };
    }
}

void populate_lease(DhcpClient& client, const DhcpParsedPacket& packet) {
    client.lease.ip = packet.yiaddr;
    client.lease.subnet_mask = packet.has_subnet_mask ? packet.subnet_mask : ipv4_route::Ipv4Address{};
    client.lease.router = packet.has_router ? packet.router : ipv4_route::Ipv4Address{};
    client.lease.dns_server = packet.has_dns_server ? packet.dns_server : ipv4_route::Ipv4Address{};
    client.lease.lease_time = packet.has_lease_time ? packet.lease_time : 0;
    client.lease.server_identifier =
        packet.has_server_identifier ? packet.server_identifier : client.server_identifier;
}

} // namespace

bool mac_eq(DhcpClientMac left, DhcpClientMac right) {
    for (size_t i = 0; i < DHCP_HLEN_ETHERNET; ++i) {
        if (left.bytes[i] != right.bytes[i]) {
            return false;
        }
    }
    return true;
}

DhcpClientMac packet_client_mac(const DhcpParsedPacket& packet) {
    DhcpClientMac mac{};
    for (size_t i = 0; i < DHCP_HLEN_ETHERNET; ++i) {
        mac.bytes[i] = packet.chaddr[i];
    }
    return mac;
}

DhcpParseStatus parse_packet(const uint8_t* bytes, uint64_t size, DhcpParsedPacket* out) {
    if (out == nullptr) {
        return DhcpParseStatus::NullOutput;
    }
    if (bytes == nullptr) {
        return DhcpParseStatus::NullInput;
    }
    if (size < DHCP_FIXED_HEADER_SIZE || size < DHCP_MIN_PACKET_SIZE) {
        return DhcpParseStatus::TooShort;
    }
    if (read_be32(bytes + DHCP_MAGIC_COOKIE_OFFSET) != DHCP_MAGIC_COOKIE) {
        return DhcpParseStatus::BadMagicCookie;
    }

    DhcpParsedPacket packet{
        .op = bytes[0],
        .xid = read_be32(bytes + DHCP_XID_OFFSET),
        .secs = read_be16(bytes + DHCP_SECS_OFFSET),
        .flags = read_be16(bytes + DHCP_FLAGS_OFFSET),
        .ciaddr = ipv4_route::Ipv4Address{.value = read_be32(bytes + DHCP_CIADDR_OFFSET)},
        .yiaddr = ipv4_route::Ipv4Address{.value = read_be32(bytes + DHCP_YIADDR_OFFSET)},
        .siaddr = ipv4_route::Ipv4Address{.value = read_be32(bytes + DHCP_SIADDR_OFFSET)},
        .giaddr = ipv4_route::Ipv4Address{.value = read_be32(bytes + DHCP_GIADDR_OFFSET)},
        .chaddr = {},
        .has_message_type = false,
        .message_type = DhcpMessageType::Discover,
        .has_server_identifier = false,
        .server_identifier = {},
        .has_subnet_mask = false,
        .subnet_mask = {},
        .has_router = false,
        .router = {},
        .has_dns_server = false,
        .dns_server = {},
        .has_lease_time = false,
        .lease_time = 0,
    };
    copy_chaddr(bytes, packet.chaddr);

    uint64_t offset = DHCP_OPTIONS_OFFSET;
    while (offset < size) {
        const uint8_t option = bytes[offset];
        ++offset;
        if (option == static_cast<uint8_t>(DhcpOption::Pad)) {
            continue;
        }
        if (option == static_cast<uint8_t>(DhcpOption::End)) {
            break;
        }
        if (offset >= size) {
            return DhcpParseStatus::OptionOverrun;
        }
        const uint8_t length = bytes[offset];
        ++offset;
        if (size - offset < length) {
            return DhcpParseStatus::OptionOverrun;
        }

        const uint8_t* value = bytes + offset;
        if (option == static_cast<uint8_t>(DhcpOption::MessageType) && length == 1) {
            packet.has_message_type = true;
            packet.message_type = static_cast<DhcpMessageType>(value[0]);
        } else if (option == static_cast<uint8_t>(DhcpOption::ServerIdentifier) && length == 4) {
            packet.has_server_identifier = true;
            packet.server_identifier = ipv4_route::Ipv4Address{.value = read_be32(value)};
        } else if (option == static_cast<uint8_t>(DhcpOption::SubnetMask) && length == 4) {
            packet.has_subnet_mask = true;
            packet.subnet_mask = ipv4_route::Ipv4Address{.value = read_be32(value)};
        } else if (option == static_cast<uint8_t>(DhcpOption::Router) && length >= 4) {
            packet.has_router = true;
            packet.router = ipv4_route::Ipv4Address{.value = read_be32(value)};
        } else if (option == static_cast<uint8_t>(DhcpOption::DnsServer) && length >= 4) {
            packet.has_dns_server = true;
            packet.dns_server = ipv4_route::Ipv4Address{.value = read_be32(value)};
        } else if (option == static_cast<uint8_t>(DhcpOption::LeaseTime) && length == 4) {
            packet.has_lease_time = true;
            packet.lease_time = read_be32(value);
        }
        offset += length;
    }

    *out = packet;
    return DhcpParseStatus::Ok;
}

DhcpBuildResult build_discover_payload(
    DhcpClientMac client_mac,
    uint32_t xid,
    uint8_t* output,
    uint64_t output_capacity
) {
    if (output == nullptr) {
        return DhcpBuildResult{.status = DhcpBuildStatus::NullOutput, .size = 0};
    }
    if (output_capacity < DHCP_DISCOVER_SIZE) {
        return DhcpBuildResult{.status = DhcpBuildStatus::BufferTooSmall, .size = DHCP_DISCOVER_SIZE};
    }

    write_bootrequest_header(client_mac, xid, output, DHCP_DISCOVER_SIZE);
    uint64_t offset = DHCP_OPTIONS_OFFSET;
    offset = write_option_message_type(output, offset, DhcpMessageType::Discover);
    offset = write_option_parameter_request_list(output, offset);
    output[offset] = static_cast<uint8_t>(DhcpOption::End);
    ++offset;
    return DhcpBuildResult{.status = DhcpBuildStatus::Ok, .size = offset};
}

DhcpBuildResult build_request_payload(
    DhcpClientMac client_mac,
    uint32_t xid,
    ipv4_route::Ipv4Address requested_ip,
    ipv4_route::Ipv4Address server_identifier,
    uint8_t* output,
    uint64_t output_capacity
) {
    if (output == nullptr) {
        return DhcpBuildResult{.status = DhcpBuildStatus::NullOutput, .size = 0};
    }
    if (output_capacity < DHCP_REQUEST_SIZE) {
        return DhcpBuildResult{.status = DhcpBuildStatus::BufferTooSmall, .size = DHCP_REQUEST_SIZE};
    }

    write_bootrequest_header(client_mac, xid, output, DHCP_REQUEST_SIZE);
    uint64_t offset = DHCP_OPTIONS_OFFSET;
    offset = write_option_message_type(output, offset, DhcpMessageType::Request);
    offset = write_option_ipv4(output, offset, DhcpOption::RequestedIpAddress, requested_ip);
    offset = write_option_ipv4(output, offset, DhcpOption::ServerIdentifier, server_identifier);
    offset = write_option_parameter_request_list(output, offset);
    output[offset] = static_cast<uint8_t>(DhcpOption::End);
    ++offset;
    return DhcpBuildResult{.status = DhcpBuildStatus::Ok, .size = offset};
}

DhcpStepResult dhcp_client_start(DhcpClient& client, uint8_t* output, uint64_t output_capacity) {
    DhcpStepResult result{};
    if (client.state != DhcpClientState::Init) {
        emit(result, DhcpAction::Drop);
        return result;
    }

    const DhcpBuildResult built = build_discover_payload(client.client_mac, client.xid, output, output_capacity);
    if (built.status != DhcpBuildStatus::Ok) {
        result.build = built;
        emit(result, DhcpAction::Drop);
        return result;
    }

    publish_outbound(result, output, built);
    emit(result, DhcpAction::SendDiscover);
    transition_to(result, client, DhcpClientState::Selecting);
    return result;
}

DhcpStepResult dhcp_client_receive(
    DhcpClient& client,
    const DhcpParsedPacket& packet,
    uint8_t* output,
    uint64_t output_capacity
) {
    // Deliberately not implemented yet: retransmission timers, lease renewal
    // T1/T2, rebinding, NAK recovery policy beyond deterministic reset,
    // DHCP options beyond the basics, hostname/client identifier,
    // broadcast/unicast transition, and persistence.
    DhcpStepResult result{};
    if (!packet_matches_client(client, packet)) {
        emit(result, DhcpAction::Drop);
        return result;
    }

    if (client.state == DhcpClientState::Selecting) {
        if (!message_type_is(packet, DhcpMessageType::Offer)) {
            emit(result, DhcpAction::Drop);
            return result;
        }
        client.offered_ip = packet.yiaddr;
        client.server_identifier = packet.has_server_identifier ? packet.server_identifier : ipv4_route::Ipv4Address{};

        const DhcpBuildResult built = build_request_payload(
            client.client_mac,
            client.xid,
            client.offered_ip,
            client.server_identifier,
            output,
            output_capacity
        );
        if (built.status != DhcpBuildStatus::Ok) {
            result.build = built;
            emit(result, DhcpAction::Drop);
            return result;
        }

        publish_outbound(result, output, built);
        emit(result, DhcpAction::SendRequest);
        transition_to(result, client, DhcpClientState::Requesting);
        return result;
    }

    if (client.state == DhcpClientState::Requesting) {
        if (message_type_is(packet, DhcpMessageType::Ack)) {
            populate_lease(client, packet);
            emit(result, DhcpAction::LeaseBound);
            transition_to(result, client, DhcpClientState::Bound);
            return result;
        }
        if (message_type_is(packet, DhcpMessageType::Nak)) {
            transition_to(result, client, DhcpClientState::Init);
            emit(result, DhcpAction::Drop);
            return result;
        }
        emit(result, DhcpAction::Drop);
        return result;
    }

    emit(result, DhcpAction::Drop);
    return result;
}

} // namespace dhcp
