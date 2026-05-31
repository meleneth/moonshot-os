#include "virtio_net.hpp"

#include "arch/x86_64.hpp"
#include "arp.hpp"
#include "ethernet.hpp"
#include "http.hpp"
#include "ipv4_route.hpp"
#include "metrics.hpp"
#include "mm/physical_allocator.hpp"
#include "pci.hpp"
#include "serial.hpp"
#include "tcp_endpoint.hpp"
#include "tcp_segment.hpp"

#include <stddef.h>
#include <stdint.h>

namespace {

constexpr uint16_t PCI_COMMAND = 0x04;
constexpr uint16_t PCI_BAR0 = 0x10;
constexpr uint16_t PCI_COMMAND_IO = 1u << 0;
constexpr uint16_t PCI_COMMAND_BUS_MASTER = 1u << 2;

constexpr uint16_t VIRTIO_DEVICE_FEATURES = 0x00;
constexpr uint16_t VIRTIO_GUEST_FEATURES = 0x04;
constexpr uint16_t VIRTIO_QUEUE_PFN = 0x08;
constexpr uint16_t VIRTIO_QUEUE_NUM = 0x0c;
constexpr uint16_t VIRTIO_QUEUE_SEL = 0x0e;
constexpr uint16_t VIRTIO_QUEUE_NOTIFY = 0x10;
constexpr uint16_t VIRTIO_DEVICE_STATUS = 0x12;
constexpr uint16_t VIRTIO_CONFIG = 0x14;

constexpr uint8_t STATUS_ACKNOWLEDGE = 1;
constexpr uint8_t STATUS_DRIVER = 2;
constexpr uint8_t STATUS_DRIVER_OK = 4;
constexpr uint8_t STATUS_FEATURES_OK = 8;
constexpr uint8_t STATUS_FAILED = 128;

constexpr uint32_t VIRTIO_NET_F_MAC = 1u << 5;
constexpr uint16_t VIRTQ_DESC_F_NEXT = 1;
constexpr uint16_t VIRTQ_DESC_F_WRITE = 2;
constexpr uint16_t VIRTQ_AVAIL_F_NO_INTERRUPT = 1;

constexpr uint16_t QUEUE_RX = 0;
constexpr uint16_t QUEUE_TX = 1;
constexpr uint16_t RX_BUFFER_COUNT = 8;
constexpr uint16_t TX_HEADER_DESC = 0;
constexpr uint16_t TX_PAYLOAD_DESC = 1;
constexpr uint32_t FRAME_BUFFER_SIZE = 2048;
constexpr uint16_t ETH_HEADER_SIZE = 14;
constexpr uint16_t MOONSHOT_HTTP_ETHERTYPE = 0x88b6;
constexpr uint16_t MOONSHOT_METRICS_ETHERTYPE = 0x88b7;
constexpr uint16_t MOONSHOT_METRICS_REQUEST_ETHERTYPE = 0x88b8;
constexpr uint64_t PAGE_SIZE = 4096;
constexpr ipv4_route::Ipv4Address MOONSHOT_IPV4_ADDRESS = ipv4_route::ipv4_addr(10, 0, 2, 15);
constexpr uint16_t MOONSHOT_TCP_LISTEN_PORT = 80;
constexpr uint64_t TCP_PACKET_LOG_BUFFER_SIZE = 1536;
constexpr uint64_t ETH_FRAME_LOG_BUFFER_SIZE = 1536;
constexpr uint8_t FALLBACK_MAC_BYTES[6] = {0x02, 0x4d, 0x53, 0x00, 0x00, 0x01};

struct [[gnu::packed]] VirtqDesc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
};

struct [[gnu::packed]] VirtqAvail {
    uint16_t flags;
    uint16_t idx;
    uint16_t ring[];
};

struct [[gnu::packed]] VirtqUsedElem {
    uint32_t id;
    uint32_t len;
};

struct [[gnu::packed]] VirtqUsed {
    uint16_t flags;
    uint16_t idx;
    VirtqUsedElem ring[];
};

struct [[gnu::packed]] VirtioNetHdr {
    uint8_t flags;
    uint8_t gso_type;
    uint16_t hdr_len;
    uint16_t gso_size;
    uint16_t csum_start;
    uint16_t csum_offset;
};

struct VirtQueue {
    uint16_t index = 0;
    uint16_t size = 0;
    uint16_t last_used_idx = 0;
    mm::PhysAddr phys = 0;
    VirtqDesc* desc = nullptr;
    VirtqAvail* avail = nullptr;
    VirtqUsed* used = nullptr;
};

struct RxBuffer {
    mm::PhysAddr phys = 0;
    uint8_t* virt = nullptr;
};

struct DriverState {
    bool ready = false;
    uint16_t io_base = 0;
    uint8_t mac[6]{};
    bool has_mac = false;
    VirtQueue rx{};
    VirtQueue tx{};
    RxBuffer rx_buffers[RX_BUFFER_COUNT]{};
    mm::PhysAddr tx_header_phys = 0;
    VirtioNetHdr* tx_header = nullptr;
    mm::PhysAddr tx_payload_phys = 0;
    uint8_t* tx_payload = nullptr;
    bool tx_in_flight = false;
};

DriverState net;
tcp_endpoint::TcpEndpoint tcp_endpoint_state{
    .local_ip = MOONSHOT_IPV4_ADDRESS,
    .listen_port = MOONSHOT_TCP_LISTEN_PORT,
    .slots = {},
};
arp::ArpCache arp_cache_state{};

uint64_t align_up(uint64_t value, uint64_t alignment) {
    return (value + alignment - 1) & ~(alignment - 1);
}

void memcpy_local(void* dest, const void* src, size_t size) {
    auto* d = static_cast<uint8_t*>(dest);
    const auto* s = static_cast<const uint8_t*>(src);
    for (size_t i = 0; i < size; ++i) d[i] = s[i];
}

uint8_t io_read8(uint16_t offset) {
    return arch::x86_64::inb(static_cast<uint16_t>(net.io_base + offset));
}

bool send_ethernet_frame(const uint8_t* frame, uint32_t frame_size);

uint16_t io_read16(uint16_t offset) {
    return arch::x86_64::inw(static_cast<uint16_t>(net.io_base + offset));
}

uint32_t io_read32(uint16_t offset) {
    return arch::x86_64::inl(static_cast<uint16_t>(net.io_base + offset));
}

void io_write8(uint16_t offset, uint8_t value) {
    arch::x86_64::outb(static_cast<uint16_t>(net.io_base + offset), value);
}

void io_write16(uint16_t offset, uint16_t value) {
    arch::x86_64::outw(static_cast<uint16_t>(net.io_base + offset), value);
}

void io_write32(uint16_t offset, uint32_t value) {
    arch::x86_64::outl(static_cast<uint16_t>(net.io_base + offset), value);
}

mm::PhysAddr alloc_contiguous_pages(uint32_t count) {
    const mm::PhysAddr first = mm::alloc_page();
    mm::zero_page(first);
    mm::PhysAddr previous = first;

    for (uint32_t i = 1; i < count; ++i) {
        const mm::PhysAddr page = mm::alloc_page();
        if (page != previous + PAGE_SIZE) {
            serial::write("virtio-net contiguous allocation failed\n");
            io_write8(VIRTIO_DEVICE_STATUS, STATUS_FAILED);
            return 0;
        }
        mm::zero_page(page);
        previous = page;
    }

    return first;
}

bool setup_queue(VirtQueue* queue, uint16_t index) {
    io_write16(VIRTIO_QUEUE_SEL, index);
    const uint16_t size = io_read16(VIRTIO_QUEUE_NUM);
    if (size == 0) {
        serial::write("virtio-net queue missing ");
        serial::write_hex(index);
        serial::write("\n");
        return false;
    }

    const uint64_t desc_size = sizeof(VirtqDesc) * size;
    const uint64_t avail_size = sizeof(uint16_t) * (3 + size);
    const uint64_t used_offset = align_up(desc_size + avail_size, PAGE_SIZE);
    const uint64_t total_size = used_offset + sizeof(uint16_t) * 3 + sizeof(VirtqUsedElem) * size;
    const uint32_t pages = static_cast<uint32_t>((total_size + PAGE_SIZE - 1) / PAGE_SIZE);
    const mm::PhysAddr phys = alloc_contiguous_pages(pages);
    if (phys == 0) return false;

    auto* base = static_cast<uint8_t*>(mm::phys_to_virt(phys));
    queue->index = index;
    queue->size = size;
    queue->last_used_idx = 0;
    queue->phys = phys;
    queue->desc = reinterpret_cast<VirtqDesc*>(base);
    queue->avail = reinterpret_cast<VirtqAvail*>(base + desc_size);
    queue->used = reinterpret_cast<VirtqUsed*>(base + used_offset);
    queue->avail->flags = VIRTQ_AVAIL_F_NO_INTERRUPT;

    io_write32(VIRTIO_QUEUE_PFN, static_cast<uint32_t>(phys >> 12));

    serial::write("virtio-net virtqueue ");
    serial::write_hex(index);
    serial::write(" ready size ");
    serial::write_hex(size);
    serial::write(" phys ");
    serial::write_hex(phys);
    serial::write("\n");
    return true;
}

void submit_rx_buffer(uint16_t desc_id) {
    VirtQueue& rx = net.rx;
    rx.desc[desc_id].addr = net.rx_buffers[desc_id].phys;
    rx.desc[desc_id].len = FRAME_BUFFER_SIZE;
    rx.desc[desc_id].flags = VIRTQ_DESC_F_WRITE;
    rx.desc[desc_id].next = 0;
    rx.avail->ring[rx.avail->idx % rx.size] = desc_id;
    rx.avail->idx = static_cast<uint16_t>(rx.avail->idx + 1);
}

bool setup_rx_buffers() {
    if (net.rx.size < RX_BUFFER_COUNT) {
        serial::write("virtio-net RX queue too small\n");
        return false;
    }

    for (uint16_t i = 0; i < RX_BUFFER_COUNT; ++i) {
        net.rx_buffers[i].phys = mm::alloc_page();
        mm::zero_page(net.rx_buffers[i].phys);
        net.rx_buffers[i].virt = static_cast<uint8_t*>(mm::phys_to_virt(net.rx_buffers[i].phys));
        submit_rx_buffer(i);
    }
    io_write16(VIRTIO_QUEUE_NOTIFY, QUEUE_RX);
    serial::write("virtio-net RX buffers submitted\n");
    return true;
}

void log_mac(const uint8_t* mac) {
    constexpr char digits[] = "0123456789abcdef";
    for (uint8_t i = 0; i < 6; ++i) {
        if (i != 0) serial::write(":");
        serial::write_char(digits[mac[i] >> 4]);
        serial::write_char(digits[mac[i] & 0x0f]);
    }
}

void log_mac(ethernet::EthernetMac mac) {
    log_mac(mac.bytes);
}

ethernet::EthernetMac local_mac() {
    ethernet::EthernetMac mac{};
    const uint8_t* src = net.has_mac ? net.mac : FALLBACK_MAC_BYTES;
    for (uint8_t i = 0; i < 6; ++i) {
        mac.bytes[i] = src[i];
    }
    return mac;
}

void log_eth_summary(const uint8_t* frame, uint32_t len) {
    serial::write("virtio-net RX frame len ");
    serial::write_hex(len);
    ethernet::EthernetFrameView parsed{};
    if (ethernet::parse_ethernet_frame(frame, len, &parsed) == ethernet::ParseResult::Ok) {
        serial::write(" dst ");
        log_mac(parsed.dst);
        serial::write(" src ");
        log_mac(parsed.src);
        serial::write(" ethertype ");
        serial::write_hex(parsed.ethertype);
    }
    serial::write("\n");
}

void log_ipv4_addr(ipv4_route::Ipv4Address addr) {
    serial::write_hex((addr.value >> 24) & 0xff);
    serial::write(".");
    serial::write_hex((addr.value >> 16) & 0xff);
    serial::write(".");
    serial::write_hex((addr.value >> 8) & 0xff);
    serial::write(".");
    serial::write_hex(addr.value & 0xff);
}

void log_tcp_flags(tcp_fsm::TcpFlags flags) {
    if (flags.syn) serial::write(" SYN");
    if (flags.ack) serial::write(" ACK");
    if (flags.rst) serial::write(" RST");
    if (flags.fin) serial::write(" FIN");
    if (flags.psh) serial::write(" PSH");
}

void log_tcp_endpoint_result(const tcp_endpoint::TcpEndpointResult& result) {
    serial::write("tcp endpoint result ");
    serial::write_hex(static_cast<uint64_t>(result.kind));
    serial::write(" conn ");
    serial::write_hex(result.connection_index);
    serial::write("\n");

    for (size_t i = 0; i < result.outbound_count; ++i) {
        const tcp_endpoint::TcpOutboundIntent& intent = result.outbound[i];
        serial::write("tcp outbound intent ");
        log_ipv4_addr(intent.local_ip);
        serial::write(":");
        serial::write_hex(intent.local_port);
        serial::write(" -> ");
        log_ipv4_addr(intent.remote_ip);
        serial::write(":");
        serial::write_hex(intent.remote_port);
        serial::write(" seq ");
        serial::write_hex(intent.seq.value);
        serial::write(" ack ");
        serial::write_hex(intent.ack.value);
        log_tcp_flags(intent.flags);
        serial::write("\n");

        uint8_t packet[TCP_PACKET_LOG_BUFFER_SIZE]{};
        const tcp_endpoint::PacketBuildOutput built =
            tcp_endpoint::build_ipv4_tcp_packet(intent, packet, sizeof(packet));
        serial::write("tcp ipv4 packet build ");
        serial::write_hex(static_cast<uint64_t>(built.result));
        serial::write(" size ");
        serial::write_hex(built.size);
        serial::write("\n");
        if (built.result != tcp_endpoint::PacketBuildResult::Ok) {
            continue;
        }

        uint8_t frame[ETH_FRAME_LOG_BUFFER_SIZE]{};
        const arp::OutboundEthernetOutput outbound = arp::build_direct_ipv4_ethernet_intent(
            arp_cache_state,
            local_mac(),
            intent.local_ip,
            intent.remote_ip,
            packet,
            built.size,
            frame,
            sizeof(frame)
        );
        serial::write("tcp ethernet intent ");
        serial::write_hex(static_cast<uint64_t>(outbound.kind));
        serial::write(" result ");
        serial::write_hex(static_cast<uint64_t>(outbound.result));
        serial::write(" size ");
        serial::write_hex(outbound.size);
        serial::write("\n");
        if (outbound.result == arp::OutboundEthernetResult::Ok && outbound.size > 0) {
            send_ethernet_frame(frame, static_cast<uint32_t>(outbound.size));
        }
    }

    for (size_t i = 0; i < result.event_count; ++i) {
        const tcp_endpoint::TcpEventIntent& event = result.events[i];
        serial::write("tcp event intent ");
        serial::write_hex(static_cast<uint64_t>(event.kind));
        serial::write(" from ");
        serial::write_hex(static_cast<uint64_t>(event.from));
        serial::write(" to ");
        serial::write_hex(static_cast<uint64_t>(event.to));
        serial::write(" conn ");
        serial::write_hex(event.connection_index);
        serial::write("\n");
    }
}

void dispatch_arp_packet(const ethernet::EthernetFrameView& frame) {
    arp::ArpIpv4Packet packet{};
    const arp::ParseResult parsed = arp::parse_arp_ipv4_packet(frame.payload, frame.payload_length, &packet);
    if (parsed != arp::ParseResult::Ok) {
        serial::write("arp parse drop ");
        serial::write_hex(static_cast<uint64_t>(parsed));
        serial::write("\n");
        return;
    }

    serial::write("arp packet opcode ");
    serial::write_hex(packet.opcode);
    serial::write(" sender ");
    log_ipv4_addr(packet.sender_ip);
    serial::write(" target ");
    log_ipv4_addr(packet.target_ip);
    serial::write("\n");

    const arp::ArpReceiveResult received =
        arp::arp_cache_receive_packet(arp_cache_state, packet, local_mac(), MOONSHOT_IPV4_ADDRESS);
    if (received.kind != arp::ArpReceiveKind::Reply) {
        return;
    }

    uint8_t frame_bytes[ETH_FRAME_LOG_BUFFER_SIZE]{};
    const ethernet::BuildOutput built = ethernet::build_ethernet_frame(
        packet.sender_mac,
        local_mac(),
        ethernet::ETHERTYPE_ARP,
        received.arp_payload,
        received.arp_payload_size,
        frame_bytes,
        sizeof(frame_bytes)
    );
    serial::write("arp reply ethernet frame build ");
    serial::write_hex(static_cast<uint64_t>(built.result));
    serial::write(" size ");
    serial::write_hex(built.size);
    serial::write("\n");
    if (built.result == ethernet::BuildResult::Ok) {
        send_ethernet_frame(frame_bytes, static_cast<uint32_t>(built.size));
    }
}

void dispatch_ipv4_packet(const uint8_t* packet, uint64_t size) {
    const ipv4_route::RouteConfig config{
        .local_address = MOONSHOT_IPV4_ADDRESS,
        .accept_limited_broadcast = true,
    };
    const ipv4_route::RouteResult route = ipv4_route::route_packet(config, packet, size);
    if (route.action != ipv4_route::RouteActionKind::DeliverTcp) {
        serial::write("ipv4 route drop reason ");
        serial::write_hex(static_cast<uint64_t>(route.drop_reason));
        serial::write(" parse ");
        serial::write_hex(static_cast<uint64_t>(route.parse_result));
        serial::write("\n");
        return;
    }

    tcp_segment::ParsedSegment tcp{};
    const tcp_segment::ParseResult parsed =
        tcp_segment::parse_segment(route.packet.payload, route.packet.payload_length, &tcp);
    if (parsed != tcp_segment::ParseResult::Ok) {
        serial::write("ipv4 TCP parse failed ");
        serial::write_hex(static_cast<uint64_t>(parsed));
        serial::write("\n");
        return;
    }

    serial::write("ipv4 TCP ");
    log_ipv4_addr(route.packet.src);
    serial::write(":");
    serial::write_hex(tcp.view.src_port);
    serial::write(" -> ");
    log_ipv4_addr(route.packet.dst);
    serial::write(":");
    serial::write_hex(tcp.view.dst_port);
    serial::write(" payload ");
    serial::write_hex(tcp.view.payload_length);
    serial::write("\n");

    const tcp_endpoint::TcpEndpointResult endpoint_result =
        tcp_endpoint::tcp_endpoint_receive(tcp_endpoint_state, route.packet, tcp.view);
    log_tcp_endpoint_result(endpoint_result);
}

void dispatch_rx_frame(const uint8_t* frame, uint32_t len) {
    log_eth_summary(frame, len);
    ethernet::EthernetFrameView parsed{};
    if (ethernet::parse_ethernet_frame(frame, len, &parsed) != ethernet::ParseResult::Ok) {
        return;
    }

    const uint16_t ethertype = parsed.ethertype;
    if (ethertype == MOONSHOT_HTTP_ETHERTYPE || ethertype == MOONSHOT_METRICS_REQUEST_ETHERTYPE) {
        metrics::increment(metrics::Counter::CustomEthertypeFramesTotal);
    }

    if (ethertype == MOONSHOT_METRICS_REQUEST_ETHERTYPE) {
        virtio_net::send_metrics_frame();
        return;
    }

    if (ethertype == ethernet::ETHERTYPE_ARP) {
        dispatch_arp_packet(parsed);
        return;
    }

    if (ethertype == ethernet::ETHERTYPE_IPV4) {
        dispatch_ipv4_packet(parsed.payload, parsed.payload_length);
        return;
    }

    if (ethertype != MOONSHOT_HTTP_ETHERTYPE) {
        return;
    }

    const uint8_t* payload = parsed.payload;
    const uint64_t payload_size = parsed.payload_length;
    http::submit_request_line(payload, payload_size, http::HttpIngressSource::Network);
}

void poll_tx_complete() {
    VirtQueue& tx = net.tx;
    while (tx.last_used_idx != tx.used->idx) {
        const VirtqUsedElem& used = tx.used->ring[tx.last_used_idx % tx.size];
        serial::write("virtio-net TX complete desc ");
        serial::write_hex(used.id);
        serial::write(" len ");
        serial::write_hex(used.len);
        serial::write("\n");
        if (used.id == TX_HEADER_DESC) {
            net.tx_in_flight = false;
        }
        tx.last_used_idx = static_cast<uint16_t>(tx.last_used_idx + 1);
    }
}

bool ensure_tx_buffers() {
    if (net.tx.size < 2) {
        serial::write("virtio-net TX queue too small\n");
        return false;
    }

    if (net.tx_header != nullptr && net.tx_payload != nullptr) {
        return true;
    }

    net.tx_header_phys = mm::alloc_page();
    mm::zero_page(net.tx_header_phys);
    net.tx_header = static_cast<VirtioNetHdr*>(mm::phys_to_virt(net.tx_header_phys));
    net.tx_payload_phys = mm::alloc_page();
    mm::zero_page(net.tx_payload_phys);
    net.tx_payload = static_cast<uint8_t*>(mm::phys_to_virt(net.tx_payload_phys));
    return true;
}

bool send_ethernet_frame(const uint8_t* frame, uint32_t frame_size) {
    if (!ensure_tx_buffers()) {
        return false;
    }

    poll_tx_complete();
    if (net.tx_in_flight) {
        serial::write("virtio-net TX busy; dropping frame\n");
        return false;
    }

    constexpr uint32_t MIN_ETHERNET_FRAME_SIZE = 60;
    if (frame == nullptr) {
        serial::write("virtio-net TX null frame\n");
        return false;
    }
    if (frame_size < ETH_HEADER_SIZE) {
        serial::write("virtio-net TX frame too small\n");
        return false;
    }
    if (frame_size > FRAME_BUFFER_SIZE) {
        serial::write("virtio-net TX frame too large\n");
        return false;
    }

    uint32_t tx_size = frame_size;
    if (tx_size < MIN_ETHERNET_FRAME_SIZE) {
        tx_size = MIN_ETHERNET_FRAME_SIZE;
    }

    for (uint32_t i = 0; i < tx_size; ++i) {
        net.tx_payload[i] = 0;
    }
    memcpy_local(net.tx_payload, frame, frame_size);

    net.tx.desc[TX_HEADER_DESC].addr = net.tx_header_phys;
    net.tx.desc[TX_HEADER_DESC].len = sizeof(VirtioNetHdr);
    net.tx.desc[TX_HEADER_DESC].flags = VIRTQ_DESC_F_NEXT;
    net.tx.desc[TX_HEADER_DESC].next = TX_PAYLOAD_DESC;
    net.tx.desc[TX_PAYLOAD_DESC].addr = net.tx_payload_phys;
    net.tx.desc[TX_PAYLOAD_DESC].len = tx_size;
    net.tx.desc[TX_PAYLOAD_DESC].flags = 0;
    net.tx.desc[TX_PAYLOAD_DESC].next = 0;

    net.tx.avail->ring[net.tx.avail->idx % net.tx.size] = TX_HEADER_DESC;
    net.tx.avail->idx = static_cast<uint16_t>(net.tx.avail->idx + 1);
    net.tx_in_flight = true;
    io_write16(VIRTIO_QUEUE_NOTIFY, QUEUE_TX);
    metrics::increment(metrics::Counter::VirtioTxFramesTotal);
    serial::write("virtio-net TX submitted frame size ");
    serial::write_hex(tx_size);
    serial::write("\n");
    poll_tx_complete();
    return true;
}

void send_dummy_broadcast() {
    const uint8_t payload[] = {'M', 'S'};
    uint8_t frame[ETH_HEADER_SIZE + sizeof(payload)]{};
    const ethernet::BuildOutput built = ethernet::build_ethernet_frame(
        ethernet::ETHERNET_BROADCAST_MAC,
        local_mac(),
        0x88b5,
        payload,
        sizeof(payload),
        frame,
        sizeof(frame)
    );
    if (built.result == ethernet::BuildResult::Ok) {
        send_ethernet_frame(frame, static_cast<uint32_t>(built.size));
    }
}

} // namespace

namespace virtio_net {

void init() {
    pci::Device device{};
    if (!pci::find_virtio_net(&device)) return;

    const uint32_t bar0 = pci::read_config32(device.bus, device.slot, device.function, PCI_BAR0);
    if ((bar0 & 1u) == 0) {
        serial::write("virtio-net BAR0 is not an I/O BAR\n");
        return;
    }
    net.io_base = static_cast<uint16_t>(bar0 & ~0x3u);

    const uint16_t command = pci::read_config16(device.bus, device.slot, device.function, PCI_COMMAND);
    pci::write_config16(
        device.bus,
        device.slot,
        device.function,
        PCI_COMMAND,
        static_cast<uint16_t>(command | PCI_COMMAND_IO | PCI_COMMAND_BUS_MASTER)
    );

    io_write8(VIRTIO_DEVICE_STATUS, 0);
    io_write8(VIRTIO_DEVICE_STATUS, STATUS_ACKNOWLEDGE);
    io_write8(VIRTIO_DEVICE_STATUS, STATUS_ACKNOWLEDGE | STATUS_DRIVER);

    const uint32_t device_features = io_read32(VIRTIO_DEVICE_FEATURES);
    const uint32_t accepted_features = device_features & VIRTIO_NET_F_MAC;
    io_write32(VIRTIO_GUEST_FEATURES, accepted_features);
    io_write8(VIRTIO_DEVICE_STATUS, STATUS_ACKNOWLEDGE | STATUS_DRIVER | STATUS_FEATURES_OK);

    serial::write("virtio-net features device ");
    serial::write_hex(device_features);
    serial::write(" accepted ");
    serial::write_hex(accepted_features);
    serial::write(" io ");
    serial::write_hex(net.io_base);
    serial::write("\n");

    if ((accepted_features & VIRTIO_NET_F_MAC) != 0) {
        for (uint8_t i = 0; i < 6; ++i) {
            net.mac[i] = io_read8(static_cast<uint16_t>(VIRTIO_CONFIG + i));
        }
        net.has_mac = true;
        serial::write("virtio-net MAC ");
        log_mac(net.mac);
        serial::write("\n");
    }

    if (!setup_queue(&net.rx, QUEUE_RX) || !setup_queue(&net.tx, QUEUE_TX) || !setup_rx_buffers()) {
        io_write8(VIRTIO_DEVICE_STATUS, STATUS_FAILED);
        return;
    }

    io_write8(VIRTIO_DEVICE_STATUS, STATUS_ACKNOWLEDGE | STATUS_DRIVER | STATUS_FEATURES_OK | STATUS_DRIVER_OK);
    net.ready = true;
    serial::write("virtio-net init complete\n");
    send_dummy_broadcast();
}

void poll_rx() {
    if (!net.ready) return;

    VirtQueue& rx = net.rx;
    while (rx.last_used_idx != rx.used->idx) {
        const VirtqUsedElem& used = rx.used->ring[rx.last_used_idx % rx.size];
        if (used.id < RX_BUFFER_COUNT && used.len >= sizeof(VirtioNetHdr)) {
            metrics::increment(metrics::Counter::VirtioRxFramesTotal);
            dispatch_rx_frame(net.rx_buffers[used.id].virt + sizeof(VirtioNetHdr), used.len - sizeof(VirtioNetHdr));
            submit_rx_buffer(static_cast<uint16_t>(used.id));
            io_write16(VIRTIO_QUEUE_NOTIFY, QUEUE_RX);
        } else {
            serial::write("virtio-net RX unexpected desc ");
            serial::write_hex(used.id);
            serial::write(" len ");
            serial::write_hex(used.len);
            serial::write("\n");
        }
        rx.last_used_idx = static_cast<uint16_t>(rx.last_used_idx + 1);
    }

    poll_tx_complete();
}

void send_metrics_frame() {
    if (!net.ready) return;

    uint8_t payload[8 + metrics::MAX_ENTRIES * 12]{};
    const size_t payload_size = metrics::write_frame_payload(payload, sizeof(payload));
    if (payload_size == 0) {
        serial::write("metrics payload serialization failed\n");
        return;
    }

    uint8_t frame[ETH_HEADER_SIZE + sizeof(payload)]{};
    const ethernet::BuildOutput built = ethernet::build_ethernet_frame(
        ethernet::ETHERNET_BROADCAST_MAC,
        local_mac(),
        MOONSHOT_METRICS_ETHERTYPE,
        payload,
        payload_size,
        frame,
        sizeof(frame)
    );
    if (built.result != ethernet::BuildResult::Ok) {
        serial::write("metrics ethernet frame serialization failed\n");
        return;
    }

    send_ethernet_frame(frame, static_cast<uint32_t>(built.size));
}

} // namespace virtio_net
