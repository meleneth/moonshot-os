#include "virtio_net.hpp"

#include "arch/x86_64.hpp"
#include "arp.hpp"
#include "ethernet.hpp"
#include "http.hpp"
#include "ipv4_route.hpp"
#include "metrics.hpp"
#include "mm/physical_allocator.hpp"
#include "net_dispatch.hpp"
#include "pci.hpp"
#include "serial.hpp"
#include "stack_observability.hpp"
#include "task_pump.hpp"
#include "tcp_segment.hpp"
#include "tcp_tx_lifecycle.hpp"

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
constexpr uint16_t VIRTIO_ISR_STATUS = 0x13;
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
constexpr uint64_t ETH_FRAME_LOG_BUFFER_SIZE = 1536;
constexpr uint64_t TCP_HTTP_REQUEST_LINE_BUFFER_SIZE = 256;
constexpr uint8_t FALLBACK_MAC_BYTES[6] = {0x02, 0x4d, 0x53, 0x00, 0x00, 0x01};
#ifdef MOONSHOT_NET_PACKET_TRACE
constexpr bool NET_PACKET_TRACE = true;
#else
constexpr bool NET_PACKET_TRACE = false;
#endif
constexpr uint64_t RX_SUMMARY_LOG_INTERVAL = 64;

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
    tcp_tx_lifecycle::Lifecycle tx_lifecycle{};
    bool tx_closes_tcp_connection = false;
    bool tx_completes_close_ack = false;
    size_t tx_connection_index = static_cast<size_t>(-1);
    tcp_tx_lifecycle::Lifecycle pending_tx_lifecycle{};
    uint8_t pending_tx_frame[FRAME_BUFFER_SIZE]{};
    uint32_t pending_tx_size = 0;
    bool pending_tx_closes_tcp_connection = false;
    bool pending_tx_completes_close_ack = false;
    size_t pending_tx_connection_index = static_cast<size_t>(-1);
    uint32_t pending_tx_payload_length = 0;
};

struct RxCounters {
    uint64_t rx_poll_calls_total;
    uint64_t rx_interrupt_notifications_total;
    uint64_t rx_descriptor_chains_total;
    uint64_t rx_descriptor_batches_total;
    uint64_t rx_raw_ethernet_frames_total;
    uint64_t rx_completions_total;
    uint64_t rx_bytes_total;
    uint64_t rx_ethernet_parse_ok_total;
    uint64_t rx_ethernet_parse_error_total;
    uint64_t rx_ipv4_total;
    uint64_t rx_arp_total;
    uint64_t rx_boundary_ethernet_frames_total;
    uint64_t rx_boundary_ethernet_parse_failures_total;
    uint64_t rx_boundary_ipv4_packets_total;
    uint64_t rx_boundary_ipv4_parse_failures_total;
    uint64_t rx_boundary_tcp_segments_total;
    uint64_t rx_boundary_tcp_parse_failures_total;
    uint64_t rx_boundary_tcp_syn_segments_total;
    uint64_t rx_boundary_tcp_non_syn_segments_total;
    uint64_t rx_boundary_tcp_syn_delivered_total;
    uint64_t rx_boundary_drops_total;
};

struct TcpSlotSnapshot {
    bool in_use;
    tcp_lifecycle::SlotState lifecycle;
    tcp_fsm::TcpConnectionState state;
    ipv4_route::Ipv4Address local_ip;
    ipv4_route::Ipv4Address remote_ip;
    uint16_t local_port;
    uint16_t remote_port;
};

DriverState net;
net_dispatch::NetStack net_stack{};
net_dispatch::NetDispatchResult rx_dispatch_result{};
RxCounters rx_counters{};
bool defer_dispatch_tx = false;

const char* tcp_state_name(tcp_fsm::TcpConnectionState state);
const char* tcp_action_name(tcp_fsm::TcpActionKind action);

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

virtio_net::TransmitResult send_ethernet_frame(
    const uint8_t* frame,
    uint32_t frame_size,
    bool closes_tcp_connection = false,
    bool completes_close_ack = false,
    size_t connection_index = static_cast<size_t>(-1),
    uint32_t tcp_payload_length = 0
);
bool queue_pending_tx(
    const uint8_t* frame,
    uint32_t frame_size,
    bool closes_tcp_connection,
    bool completes_close_ack,
    size_t connection_index,
    uint32_t tcp_payload_length
);
void flush_pending_tx();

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

void log_rx_counters_summary() {
    serial::write("virtio-net RX counters completions ");
    serial::write_hex(rx_counters.rx_completions_total);
    serial::write(" bytes ");
    serial::write_hex(rx_counters.rx_bytes_total);
    serial::write(" parse_ok ");
    serial::write_hex(rx_counters.rx_ethernet_parse_ok_total);
    serial::write(" parse_err ");
    serial::write_hex(rx_counters.rx_ethernet_parse_error_total);
    serial::write(" ipv4 ");
    serial::write_hex(rx_counters.rx_ipv4_total);
    serial::write(" arp ");
    serial::write_hex(rx_counters.rx_arp_total);
    serial::write("\n");
}

void log_bytes32(const uint8_t* bytes, uint32_t size) {
    const uint32_t count = size < 32 ? size : 32;
    serial::write(" first32");
    for (uint32_t i = 0; i < count; ++i) {
        serial::write(" ");
        serial::write_hex(bytes[i]);
    }
    if (count == 0) {
        serial::write(" <empty>");
    }
}

void log_device_status(const char* label) {
    serial::write(label);
    serial::write(" device_status ");
    serial::write_hex(io_read8(VIRTIO_DEVICE_STATUS));
    serial::write(" isr_status ");
    serial::write_hex(io_read8(VIRTIO_ISR_STATUS));
    serial::write("\n");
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
    if (index == QUEUE_RX) {
        serial::write("virtio-net readiness: rx-queue-initialized\n");
    }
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
    if constexpr (NET_PACKET_TRACE) {
        serial::write("virtio-net RX resubmit desc ");
        serial::write_hex(desc_id);
        serial::write(" avail_idx ");
        serial::write_hex(rx.avail->idx);
        serial::write(" notify pending\n");
    }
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
    serial::write("virtio-net RX notify queue ");
    serial::write_hex(QUEUE_RX);
    serial::write(" after initial submit\n");
    io_write16(VIRTIO_QUEUE_NOTIFY, QUEUE_RX);
    serial::write("virtio-net RX buffers submitted\n");
    serial::write("virtio-net readiness: rx-buffers-posted count ");
    serial::write_hex(RX_BUFFER_COUNT);
    serial::write("\n");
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

void log_decimal_byte(uint32_t value) {
    if (value >= 100) {
        serial::write_char(static_cast<char>('0' + ((value / 100) % 10)));
        serial::write_char(static_cast<char>('0' + ((value / 10) % 10)));
        serial::write_char(static_cast<char>('0' + (value % 10)));
    } else if (value >= 10) {
        serial::write_char(static_cast<char>('0' + ((value / 10) % 10)));
        serial::write_char(static_cast<char>('0' + (value % 10)));
    } else {
        serial::write_char(static_cast<char>('0' + value));
    }
}

void log_ipv4_address(ipv4_route::Ipv4Address address) {
    log_decimal_byte((address.value >> 24) & 0xffu);
    serial::write(".");
    log_decimal_byte((address.value >> 16) & 0xffu);
    serial::write(".");
    log_decimal_byte((address.value >> 8) & 0xffu);
    serial::write(".");
    log_decimal_byte(address.value & 0xffu);
}

void log_tcp_flags(tcp_fsm::TcpFlags flags) {
    serial::write(flags.fin ? "F" : "-");
    serial::write(flags.syn ? "S" : "-");
    serial::write(flags.rst ? "R" : "-");
    serial::write(flags.psh ? "P" : "-");
    serial::write(flags.ack ? "A" : "-");
    serial::write(flags.urg ? "U" : "-");
}

ethernet::EthernetMac local_mac() {
    ethernet::EthernetMac mac{};
    const uint8_t* src = net.has_mac ? net.mac : FALLBACK_MAC_BYTES;
    for (uint8_t i = 0; i < 6; ++i) {
        mac.bytes[i] = src[i];
    }
    return mac;
}

void log_rx_front_door(const uint8_t* frame, uint32_t len) {
    serial::write("virtio-net RX front-door len ");
    serial::write_hex(len);

    ethernet::EthernetFrameView eth{};
    const ethernet::ParseResult eth_result = ethernet::parse_ethernet_frame(frame, len, &eth);
    if (eth_result != ethernet::ParseResult::Ok) {
        serial::write(" ethernet_parse ");
        serial::write_hex(static_cast<uint64_t>(eth_result));
        serial::write(" consumed drop\n");
        return;
    }

    serial::write(" ethertype ");
    serial::write_hex(eth.ethertype);
    if (eth.ethertype != ethernet::ETHERTYPE_IPV4) {
        serial::write(" route ");
        serial::write(eth.ethertype == ethernet::ETHERTYPE_ARP ? "arp" : "custom/http");
        serial::write("\n");
        return;
    }

    ipv4_route::Ipv4PacketView packet{};
    const ipv4_route::ParseResult ipv4_result =
        ipv4_route::parse_packet(eth.payload, eth.payload_length, &packet);
    if (ipv4_result != ipv4_route::ParseResult::Ok) {
        serial::write(" ipv4_parse ");
        serial::write_hex(static_cast<uint64_t>(ipv4_result));
        serial::write(" consumed drop\n");
        return;
    }

    serial::write(" ipv4_proto ");
    serial::write_hex(packet.protocol);
    serial::write(" src ");
    log_ipv4_address(packet.src);
    serial::write(" dst ");
    log_ipv4_address(packet.dst);
    serial::write(" total_len ");
    serial::write_hex(packet.total_length);
    serial::write(" payload_len ");
    serial::write_hex(packet.payload_length);

    if (packet.protocol != ipv4_route::IPV4_PROTOCOL_TCP) {
        serial::write(" route ");
        serial::write(packet.protocol == ipv4_route::IPV4_PROTOCOL_UDP ? "udp" : "non-tcp-drop");
        serial::write("\n");
        return;
    }

    tcp_segment::ParsedSegment tcp{};
    const tcp_segment::ParseResult tcp_result =
        tcp_segment::parse_segment(packet.payload, packet.payload_length, &tcp);
    if (tcp_result != tcp_segment::ParseResult::Ok) {
        serial::write(" tcp_parse ");
        serial::write_hex(static_cast<uint64_t>(tcp_result));
        serial::write(" consumed drop\n");
        return;
    }

    serial::write(" tcp ");
    serial::write_hex(tcp.view.src_port);
    serial::write("->");
    serial::write_hex(tcp.view.dst_port);
    serial::write(" flags ");
    log_tcp_flags(tcp.view.flags);
    serial::write(" seq ");
    serial::write_hex(tcp.view.seq.value);
    serial::write(" ack ");
    serial::write_hex(tcp.view.ack.value);
    serial::write(" tcp_payload_len ");
    serial::write_hex(tcp.view.payload_length);
    serial::write(" route ");
    if (tcp.view.dst_port == MOONSHOT_TCP_LISTEN_PORT) {
        serial::write("tcp-listener");
    } else {
        serial::write("tcp-port-mismatch");
    }
    serial::write("\n");
}

void log_eth_summary(const uint8_t* frame, uint32_t len) {
    ethernet::EthernetFrameView parsed{};
    const ethernet::ParseResult parse_result = ethernet::parse_ethernet_frame(frame, len, &parsed);
    if (parse_result == ethernet::ParseResult::Ok) {
        ++rx_counters.rx_ethernet_parse_ok_total;
        if constexpr (NET_PACKET_TRACE) {
            serial::write("virtio-net RX frame len ");
            serial::write_hex(len);
            serial::write(" dst ");
            log_mac(parsed.dst);
            serial::write(" src ");
            log_mac(parsed.src);
            serial::write(" ethertype ");
            serial::write_hex(parsed.ethertype);
            serial::write("\n");
        }
        if (parsed.ethertype == ethernet::ETHERTYPE_IPV4) {
            ++rx_counters.rx_ipv4_total;
        } else if (parsed.ethertype == ethernet::ETHERTYPE_ARP) {
            ++rx_counters.rx_arp_total;
        }
    } else {
        ++rx_counters.rx_ethernet_parse_error_total;
        serial::write("virtio-net RX frame len ");
        serial::write_hex(len);
        serial::write(" parse_error ");
        serial::write_hex(static_cast<uint64_t>(parse_result));
        serial::write("\n");
    }
}

void log_ipv4_tcp_readiness(const ethernet::EthernetFrameView& parsed) {
    if (parsed.ethertype != ethernet::ETHERTYPE_IPV4) {
        return;
    }

    ipv4_route::Ipv4PacketView packet{};
    if (ipv4_route::parse_packet(parsed.payload, parsed.payload_length, &packet) != ipv4_route::ParseResult::Ok ||
        packet.protocol != ipv4_route::IPV4_PROTOCOL_TCP) {
        return;
    }

    tcp_segment::ParsedSegment tcp{};
    if (tcp_segment::parse_segment(packet.payload, packet.payload_length, &tcp) != tcp_segment::ParseResult::Ok) {
        return;
    }

    if (tcp.view.dst_port == MOONSHOT_TCP_LISTEN_PORT && tcp.view.flags.syn && !tcp.view.flags.ack) {
        serial::write("virtio-net TCP SYN received src ");
        log_ipv4_address(packet.src);
        serial::write(":");
        serial::write_hex(tcp.view.src_port);
        serial::write(" dst ");
        log_ipv4_address(packet.dst);
        serial::write(":");
        serial::write_hex(tcp.view.dst_port);
        serial::write("\n");
    }
}

bool tcp_tuple_matches_slot(
    const tcp_endpoint::TcpConnectionSlot& slot,
    const ipv4_route::Ipv4PacketView& packet,
    const tcp_fsm::TcpSegmentView& tcp
) {
    return slot.in_use &&
           slot.lifecycle.state != tcp_lifecycle::SlotState::Free &&
           slot.lifecycle.state != tcp_lifecycle::SlotState::Releasing &&
           ipv4_route::addr_eq(slot.local_ip, packet.dst) &&
           ipv4_route::addr_eq(slot.remote_ip, packet.src) &&
           slot.connection.local_port == tcp.dst_port &&
           slot.connection.remote_port == tcp.src_port;
}

size_t find_matching_tcp_slot(
    const tcp_endpoint::TcpEndpoint& endpoint,
    const ipv4_route::Ipv4PacketView& packet,
    const tcp_fsm::TcpSegmentView& tcp
) {
    for (size_t i = 0; i < tcp_endpoint::MAX_TCP_CONNECTIONS; ++i) {
        if (tcp_tuple_matches_slot(endpoint.slots[i], packet, tcp)) {
            return i;
        }
    }
    return static_cast<size_t>(-1);
}

size_t find_free_tcp_slot(const tcp_endpoint::TcpEndpoint& endpoint) {
    for (size_t i = 0; i < tcp_endpoint::MAX_TCP_CONNECTIONS; ++i) {
        const tcp_endpoint::TcpConnectionSlot& slot = endpoint.slots[i];
        if (!slot.in_use && slot.lifecycle.state == tcp_lifecycle::SlotState::Free) {
            return i;
        }
    }
    return static_cast<size_t>(-1);
}

void snapshot_tcp_slots(TcpSlotSnapshot* snapshots, size_t count) {
    if (snapshots == nullptr) {
        return;
    }
    for (size_t i = 0; i < count && i < tcp_endpoint::MAX_TCP_CONNECTIONS; ++i) {
        const tcp_endpoint::TcpConnectionSlot& slot = net_stack.tcp_endpoint.slots[i];
        snapshots[i] = TcpSlotSnapshot{
            .in_use = slot.in_use,
            .lifecycle = slot.lifecycle.state,
            .state = slot.connection.state,
            .local_ip = slot.local_ip,
            .remote_ip = slot.remote_ip,
            .local_port = slot.connection.local_port,
            .remote_port = slot.connection.remote_port,
        };
    }
}

void log_slot_snapshot(const char* label, size_t index, const TcpSlotSnapshot& slot) {
    serial::write(label);
    serial::write(" slot ");
    serial::write_hex(index);
    serial::write(" in_use ");
    serial::write_hex(slot.in_use ? 1 : 0);
    serial::write(" state ");
    serial::write(tcp_state_name(slot.state));
    serial::write(" lifecycle ");
    serial::write(tcp_lifecycle::slot_state_name(slot.lifecycle));
    serial::write(" local ");
    log_ipv4_address(slot.local_ip);
    serial::write(":");
    serial::write_hex(slot.local_port);
    serial::write(" remote ");
    log_ipv4_address(slot.remote_ip);
    serial::write(":");
    serial::write_hex(slot.remote_port);
    serial::write("\n");
}

bool parse_tcp_probe(
    const uint8_t* frame,
    uint32_t len,
    ipv4_route::Ipv4PacketView* packet,
    tcp_segment::ParsedSegment* tcp
) {
    ethernet::EthernetFrameView eth{};
    if (ethernet::parse_ethernet_frame(frame, len, &eth) != ethernet::ParseResult::Ok ||
        eth.ethertype != ethernet::ETHERTYPE_IPV4) {
        return false;
    }
    if (packet == nullptr || tcp == nullptr) {
        return false;
    }
    if (ipv4_route::parse_packet(eth.payload, eth.payload_length, packet) != ipv4_route::ParseResult::Ok ||
        packet->protocol != ipv4_route::IPV4_PROTOCOL_TCP) {
        return false;
    }
    return tcp_segment::parse_segment(packet->payload, packet->payload_length, tcp) == tcp_segment::ParseResult::Ok;
}

void log_tcp_dispatch_before(
    const uint8_t* frame,
    uint32_t len,
    TcpSlotSnapshot* before,
    size_t count
) {
    snapshot_tcp_slots(before, count);

    ipv4_route::Ipv4PacketView packet{};
    tcp_segment::ParsedSegment tcp{};
    if (!parse_tcp_probe(frame, len, &packet, &tcp)) {
        return;
    }

    const size_t existing = find_matching_tcp_slot(net_stack.tcp_endpoint, packet, tcp.view);
    const size_t free_slot = find_free_tcp_slot(net_stack.tcp_endpoint);
    serial::write("virtio-net TCP dispatch probe before rx_frame ");
    serial::write_hex(rx_counters.rx_raw_ethernet_frames_total);
    serial::write(" src ");
    log_ipv4_address(packet.src);
    serial::write(":");
    serial::write_hex(tcp.view.src_port);
    serial::write(" dst ");
    log_ipv4_address(packet.dst);
    serial::write(":");
    serial::write_hex(tcp.view.dst_port);
    serial::write(" flags ");
    log_tcp_flags(tcp.view.flags);
    serial::write(" seq ");
    serial::write_hex(tcp.view.seq.value);
    serial::write(" ack ");
    serial::write_hex(tcp.view.ack.value);
    serial::write(" existing ");
    if (existing == static_cast<size_t>(-1)) {
        serial::write("none");
    } else {
        serial::write_hex(existing);
    }
    serial::write(" free ");
    if (free_slot == static_cast<size_t>(-1)) {
        serial::write("none");
    } else {
        serial::write_hex(free_slot);
    }
    serial::write(" active ");
    serial::write_hex(tcp_endpoint::tcp_endpoint_active_connection_count(net_stack.tcp_endpoint));
    serial::write("\n");

    if (existing != static_cast<size_t>(-1) && existing < count) {
        log_slot_snapshot("virtio-net TCP dispatch before-match", existing, before[existing]);
    }
}

void log_tcp_dispatch_after(
    const uint8_t* frame,
    uint32_t len,
    const TcpSlotSnapshot* before,
    size_t count,
    const net_dispatch::NetDispatchResult& result
) {
    ipv4_route::Ipv4PacketView packet{};
    tcp_segment::ParsedSegment tcp{};
    if (!parse_tcp_probe(frame, len, &packet, &tcp)) {
        return;
    }

    size_t allocated_slot = static_cast<size_t>(-1);
    bool no_capacity = false;
    bool drop_action = false;
    for (size_t i = 0; i < result.action_count; ++i) {
        if (result.actions[i].kind == net_dispatch::NetActionKind::TcpConnectionAllocated) {
            allocated_slot = result.actions[i].connection_index;
        }
        if (result.actions[i].kind == net_dispatch::NetActionKind::TcpNoCapacity) {
            no_capacity = true;
        }
        if (result.actions[i].kind == net_dispatch::NetActionKind::Drop) {
            drop_action = true;
        }
    }

    const size_t after_match = find_matching_tcp_slot(net_stack.tcp_endpoint, packet, tcp.view);
    serial::write("virtio-net TCP dispatch probe after rx_frame ");
    serial::write_hex(rx_counters.rx_raw_ethernet_frames_total);
    serial::write(" actions ");
    serial::write_hex(result.action_count);
    serial::write(" frames ");
    serial::write_hex(result.frame_count);
    serial::write(" rx_drops ");
    serial::write_hex(result.rx.drops);
    serial::write(" allocated ");
    if (allocated_slot == static_cast<size_t>(-1)) {
        serial::write("none");
    } else {
        serial::write_hex(allocated_slot);
    }
    serial::write(" after_match ");
    if (after_match == static_cast<size_t>(-1)) {
        serial::write("none");
    } else {
        serial::write_hex(after_match);
    }
    serial::write(" no_capacity ");
    serial::write_hex(no_capacity ? 1 : 0);
    serial::write(" drop_action ");
    serial::write_hex(drop_action ? 1 : 0);
    if (result.action_count == 0) {
        serial::write(" reason no-actions");
    } else if (drop_action) {
        serial::write(" reason drop-action");
    } else if (no_capacity) {
        serial::write(" reason no-capacity");
    } else {
        serial::write(" reason delivered");
    }
    serial::write("\n");

    if (after_match != static_cast<size_t>(-1) && after_match < count) {
        if (before != nullptr) {
            log_slot_snapshot("virtio-net TCP dispatch slot-before", after_match, before[after_match]);
        }
        const tcp_endpoint::TcpConnectionSlot& current = net_stack.tcp_endpoint.slots[after_match];
        const TcpSlotSnapshot after{
            .in_use = current.in_use,
            .lifecycle = current.lifecycle.state,
            .state = current.connection.state,
            .local_ip = current.local_ip,
            .remote_ip = current.remote_ip,
            .local_port = current.connection.local_port,
            .remote_port = current.connection.remote_port,
        };
        log_slot_snapshot("virtio-net TCP dispatch slot-after", after_match, after);
    }
}

void accumulate_rx_boundary(const net_dispatch::RxBoundaryCounters& counters) {
    rx_counters.rx_boundary_ethernet_frames_total += counters.ethernet_frames;
    rx_counters.rx_boundary_ethernet_parse_failures_total += counters.ethernet_parse_failures;
    rx_counters.rx_boundary_ipv4_packets_total += counters.ipv4_packets;
    rx_counters.rx_boundary_ipv4_parse_failures_total += counters.ipv4_parse_failures;
    rx_counters.rx_boundary_tcp_segments_total += counters.tcp_segments;
    rx_counters.rx_boundary_tcp_parse_failures_total += counters.tcp_parse_failures;
    rx_counters.rx_boundary_tcp_syn_segments_total += counters.tcp_syn_segments;
    rx_counters.rx_boundary_tcp_non_syn_segments_total += counters.tcp_non_syn_segments;
    rx_counters.rx_boundary_tcp_syn_delivered_total += counters.tcp_syn_delivered;
    rx_counters.rx_boundary_drops_total += counters.drops;
}

void log_rx_boundary_counters(const char* context, const net_dispatch::RxBoundaryCounters& frame) {
    serial::write("virtio-net RX boundary ");
    serial::write(context);
    serial::write(" irq ");
    serial::write_hex(rx_counters.rx_interrupt_notifications_total);
    serial::write(" desc ");
    serial::write_hex(rx_counters.rx_descriptor_chains_total);
    serial::write(" raw ");
    serial::write_hex(rx_counters.rx_raw_ethernet_frames_total);
    serial::write(" eth ");
    serial::write_hex(rx_counters.rx_boundary_ethernet_frames_total);
    serial::write(" eth_drop ");
    serial::write_hex(rx_counters.rx_boundary_ethernet_parse_failures_total);
    serial::write(" ipv4 ");
    serial::write_hex(rx_counters.rx_boundary_ipv4_packets_total);
    serial::write(" ipv4_drop ");
    serial::write_hex(rx_counters.rx_boundary_ipv4_parse_failures_total);
    serial::write(" tcp ");
    serial::write_hex(rx_counters.rx_boundary_tcp_segments_total);
    serial::write(" tcp_drop ");
    serial::write_hex(rx_counters.rx_boundary_tcp_parse_failures_total);
    serial::write(" syn_seen ");
    serial::write_hex(rx_counters.rx_boundary_tcp_syn_segments_total);
    serial::write(" syn_delivered ");
    serial::write_hex(rx_counters.rx_boundary_tcp_syn_delivered_total);
    serial::write(" drops ");
    serial::write_hex(rx_counters.rx_boundary_drops_total);
    serial::write(" frame_eth ");
    serial::write_hex(frame.ethernet_frames);
    serial::write(" frame_ipv4 ");
    serial::write_hex(frame.ipv4_packets);
    serial::write(" frame_tcp ");
    serial::write_hex(frame.tcp_segments);
    serial::write(" frame_syn ");
    serial::write_hex(frame.tcp_syn_segments);
    serial::write(" frame_syn_delivered ");
    serial::write_hex(frame.tcp_syn_delivered);
    serial::write(" frame_drops ");
    serial::write_hex(frame.drops);
    serial::write("\n");
}

bool bytes_match(const uint8_t* bytes, uint64_t size, const char* text) {
    uint64_t i = 0;
    while (text[i] != '\0') {
        if (i >= size || bytes[i] != static_cast<uint8_t>(text[i])) {
            return false;
        }
        ++i;
    }
    return true;
}

uint64_t find_byte(const uint8_t* bytes, uint64_t begin, uint64_t end, uint8_t needle) {
    for (uint64_t i = begin; i < end; ++i) {
        if (bytes[i] == needle) {
            return i;
        }
    }
    return end;
}

uint64_t cstr_len_local(const char* text) {
    uint64_t size = 0;
    while (text[size] != '\0') {
        ++size;
    }
    return size;
}

bool append_bytes(uint8_t* dest, uint64_t capacity, uint64_t* size, const uint8_t* src, uint64_t src_size) {
    if (size == nullptr || src == nullptr) {
        return false;
    }
    if (*size > capacity || src_size > capacity - *size) {
        return false;
    }
    for (uint64_t i = 0; i < src_size; ++i) {
        dest[*size + i] = src[i];
    }
    *size += src_size;
    return true;
}

bool append_cstr(uint8_t* dest, uint64_t capacity, uint64_t* size, const char* text) {
    return append_bytes(dest, capacity, size, reinterpret_cast<const uint8_t*>(text), cstr_len_local(text));
}

bool build_http_request_line_from_tcp_payload(
    const uint8_t* payload,
    uint64_t payload_length,
    uint8_t* output,
    uint64_t output_capacity,
    uint64_t* output_size
) {
    if (payload == nullptr || output == nullptr || output_size == nullptr) {
        return false;
    }

    const uint64_t line_end_cr = find_byte(payload, 0, payload_length, '\r');
    const uint64_t line_end_lf = find_byte(payload, 0, payload_length, '\n');
    const uint64_t line_end = line_end_cr < line_end_lf ? line_end_cr : line_end_lf;
    if (line_end == 0 || line_end >= payload_length) {
        return false;
    }

    const uint64_t method_end = find_byte(payload, 0, line_end, ' ');
    if (method_end == line_end || !bytes_match(payload, method_end, "GET")) {
        return false;
    }
    const uint64_t target_begin = method_end + 1;
    const uint64_t target_end = find_byte(payload, target_begin, line_end, ' ');
    if (target_begin >= target_end) {
        return false;
    }

    uint64_t size = 0;
    if (!append_cstr(output, output_capacity, &size, "GET ")) {
        return false;
    }

    const uint8_t* target = payload + target_begin;
    const uint64_t target_size = target_end - target_begin;
    if (bytes_match(target, target_size, "http://")) {
        if (!append_bytes(output, output_capacity, &size, target, target_size)) {
            return false;
        }
    } else if (target[0] == '/') {
        if (!append_cstr(output, output_capacity, &size, "http://moonshot")) {
            return false;
        }
        if (!append_bytes(output, output_capacity, &size, target, target_size)) {
            return false;
        }
    } else {
        return false;
    }

    *output_size = size;
    return true;
}

void handle_tcp_readable_action(const net_dispatch::NetAction& action) {
    serial::write("virtio-net TCP readable event conn ");
    serial::write_hex(action.connection_index);
    serial::write(" payload_len ");
    serial::write_hex(action.payload_length);
    serial::write("\n");

    uint8_t request_line[TCP_HTTP_REQUEST_LINE_BUFFER_SIZE]{};
    uint64_t request_line_size = 0;
    if (!build_http_request_line_from_tcp_payload(
            action.payload,
            action.payload_length,
            request_line,
            sizeof(request_line),
            &request_line_size
        )) {
        serial::write("virtio-net TCP HTTP bridge could not extract request line\n");
        return;
    }

    serial::write("virtio-net TCP HTTP bridge request line: ");
    serial::write(reinterpret_cast<const char*>(request_line), static_cast<size_t>(request_line_size));
    serial::write("\n");
    const bool submitted = http::submit_tcp_request_line(
        request_line,
        request_line_size,
        action.connection_index
    );
    serial::write("virtio-net TCP HTTP bridge submit ");
    serial::write(submitted ? "accepted\n" : "rejected\n");
}

const char* tcp_state_name(tcp_fsm::TcpConnectionState state) {
    switch (state) {
    case tcp_fsm::TcpConnectionState::Closed:
        return "Closed";
    case tcp_fsm::TcpConnectionState::Listen:
        return "Listen";
    case tcp_fsm::TcpConnectionState::SynReceived:
        return "SynReceived";
    case tcp_fsm::TcpConnectionState::Established:
        return "Established";
    case tcp_fsm::TcpConnectionState::CloseWait:
        return "CloseWait";
    case tcp_fsm::TcpConnectionState::LastAck:
        return "LastAck";
    case tcp_fsm::TcpConnectionState::TimeWait:
        return "TimeWait";
    }
    return "Unknown";
}

const char* tcp_action_name(tcp_fsm::TcpActionKind action) {
    switch (action) {
    case tcp_fsm::TcpActionKind::SendSynAck:
        return "SendSynAck";
    case tcp_fsm::TcpActionKind::SendAck:
        return "SendAck";
    case tcp_fsm::TcpActionKind::SendCloseAck:
        return "SendCloseAck";
    case tcp_fsm::TcpActionKind::PublishAccepted:
        return "PublishAccepted";
    case tcp_fsm::TcpActionKind::PublishReadable:
        return "PublishReadable";
    case tcp_fsm::TcpActionKind::PublishClosedByPeer:
        return "PublishClosedByPeer";
    case tcp_fsm::TcpActionKind::CloseConnection:
        return "CloseConnection";
    case tcp_fsm::TcpActionKind::Drop:
        return "Drop";
    case tcp_fsm::TcpActionKind::Reset:
        return "Reset";
    case tcp_fsm::TcpActionKind::ObserveTransition:
        return "ObserveTransition";
    }
    return "Unknown";
}

const char* tcp_release_reason_name(tcp_endpoint::TcpReleaseReason reason) {
    switch (reason) {
    case tcp_endpoint::TcpReleaseReason::FinalTxComplete:
        return "final-tx-complete";
    case tcp_endpoint::TcpReleaseReason::ResetReceived:
        return "reset-received";
    case tcp_endpoint::TcpReleaseReason::TxAbort:
        return "tx-abort";
    case tcp_endpoint::TcpReleaseReason::SynReceivedTimeout:
        return "syn-received-timeout";
    case tcp_endpoint::TcpReleaseReason::ClosedInvariant:
        return "closed-invariant";
    }
    return "unknown";
}

void log_tx_lifecycle_transition(
    const char* owner,
    const tcp_tx_lifecycle::Transition& transition,
    bool final_tx,
    size_t connection_index
) {
    if (!NET_PACKET_TRACE && transition.valid) {
        return;
    }
    serial::write("virtio-net TX lifecycle ");
    serial::write(owner);
    serial::write(" from ");
    serial::write(tcp_tx_lifecycle::state_name(transition.from));
    serial::write(" event ");
    serial::write(tcp_tx_lifecycle::event_name(transition.event));
    serial::write(" to ");
    serial::write(tcp_tx_lifecycle::state_name(transition.to));
    if (final_tx) {
        serial::write(" final_tcp_conn ");
        serial::write_hex(connection_index);
    }
    if (!transition.valid) {
        serial::write(" invalid");
    }
    serial::write("\n");
}

bool tx_in_flight() {
    return net.tx_lifecycle.state == tcp_tx_lifecycle::State::Submitted;
}

bool pending_tx_queued() {
    return net.pending_tx_lifecycle.state == tcp_tx_lifecycle::State::Deferred;
}

void fail_current_tx_attempt(bool closes_tcp_connection, size_t connection_index) {
    tcp_tx_lifecycle::Transition failed =
        tcp_tx_lifecycle::process(net.tx_lifecycle, tcp_tx_lifecycle::Event::SubmitFailed);
    log_tx_lifecycle_transition("submitted", failed, closes_tcp_connection, connection_index);
    tcp_tx_lifecycle::Transition cleared =
        tcp_tx_lifecycle::process(net.tx_lifecycle, tcp_tx_lifecycle::Event::Clear);
    log_tx_lifecycle_transition("submitted", cleared, closes_tcp_connection, connection_index);
}

void dump_tcp_slots() {
    serial::write("virtio-net TCP slot dump active ");
    serial::write_hex(tcp_endpoint::tcp_endpoint_active_connection_count(net_stack.tcp_endpoint));
    serial::write("\n");
    for (size_t i = 0; i < tcp_endpoint::MAX_TCP_CONNECTIONS; ++i) {
        const tcp_endpoint::TcpConnectionSlot& slot = net_stack.tcp_endpoint.slots[i];
        serial::write("  slot ");
        serial::write_hex(i);
        serial::write(" in_use ");
        serial::write_hex(slot.in_use ? 1 : 0);
        serial::write(" state ");
        serial::write(tcp_state_name(slot.connection.state));
        serial::write(" local_port ");
        serial::write_hex(slot.connection.local_port);
        serial::write(" remote_ip ");
        serial::write_hex(slot.remote_ip.value);
        serial::write(" remote_port ");
        serial::write_hex(slot.connection.remote_port);
        serial::write(" seq ");
        serial::write_hex(slot.connection.local_seq.value);
        serial::write(" ack ");
        serial::write_hex(slot.connection.remote_seq_next.value);
        serial::write(" lifecycle ");
        serial::write(tcp_lifecycle::slot_state_name(slot.lifecycle.state));
        serial::write(" age ");
        serial::write_hex(slot.age_ticks);
        serial::write(" last_activity ");
        serial::write_hex(slot.last_activity_tick);
        serial::write(" last_event ");
        serial::write(tcp_action_name(slot.last_event));
        if (net.tx_closes_tcp_connection && net.tx_connection_index == i) {
            serial::write(" tx_final_in_flight");
        }
        if (pending_tx_queued() && net.pending_tx_closes_tcp_connection && net.pending_tx_connection_index == i) {
            serial::write(" pending_final_tx payload_len ");
            serial::write_hex(net.pending_tx_payload_length);
        }
        serial::write("\n");
    }
}

void check_released_tcp_slot(size_t connection_index, const char* context) {
    if (connection_index >= tcp_endpoint::MAX_TCP_CONNECTIONS) {
        return;
    }
    const tcp_endpoint::TcpConnectionSlot& slot = net_stack.tcp_endpoint.slots[connection_index];
    if (!slot.in_use && slot.lifecycle.state == tcp_lifecycle::SlotState::Free) {
        return;
    }
    serial::write("invariant failure TCP released slot still occupied context ");
    serial::write(context != nullptr ? context : "(null)");
    serial::write(" conn ");
    serial::write_hex(connection_index);
    serial::write(" in_use ");
    serial::write_hex(slot.in_use ? 1 : 0);
    serial::write(" lifecycle ");
    serial::write(tcp_lifecycle::slot_state_name(slot.lifecycle.state));
    serial::write(" state ");
    serial::write(tcp_state_name(slot.connection.state));
    serial::write("\n");
    dump_tcp_slots();
}

void clear_pending_tx_storage() {
    net.pending_tx_size = 0;
    net.pending_tx_closes_tcp_connection = false;
    net.pending_tx_completes_close_ack = false;
    net.pending_tx_connection_index = static_cast<size_t>(-1);
    net.pending_tx_payload_length = 0;
}

void check_pending_tx_cleared(const char* context) {
    if (!pending_tx_queued() && net.pending_tx_size == 0) {
        return;
    }
    serial::write("invariant failure deferred TX lane not clear context ");
    serial::write(context != nullptr ? context : "(null)");
    serial::write(" lifecycle ");
    serial::write(tcp_tx_lifecycle::state_name(net.pending_tx_lifecycle.state));
    serial::write(" size ");
    serial::write_hex(net.pending_tx_size);
    serial::write(" conn ");
    serial::write_hex(net.pending_tx_connection_index);
    serial::write("\n");
}

virtio_net::TransmitResult handle_net_dispatch_result(const net_dispatch::NetDispatchResult& result) {
    virtio_net::TransmitResult transmit_result = virtio_net::TransmitResult::Rejected;
    bool saw_transmit = false;
    for (size_t i = 0; i < result.action_count; ++i) {
        const net_dispatch::NetAction& action = result.actions[i];
        if (action.kind == net_dispatch::NetActionKind::TransmitFrame &&
            action.frame_index < result.frame_count) {
            saw_transmit = true;
            const bool closes_tcp_connection =
                action.tcp_kind == tcp_fsm::TcpActionKind::CloseConnection &&
                action.connection_index < tcp_endpoint::MAX_TCP_CONNECTIONS;
            const bool completes_close_ack =
                action.tcp_kind == tcp_fsm::TcpActionKind::SendCloseAck &&
                action.connection_index < tcp_endpoint::MAX_TCP_CONNECTIONS;
            if constexpr (NET_PACKET_TRACE) {
                serial::write("virtio-net dispatch transmit action ");
                serial::write(tcp_action_name(action.tcp_kind));
                serial::write(" frame_index ");
                serial::write_hex(action.frame_index);
                serial::write(" frame_count ");
                serial::write_hex(result.frame_count);
                serial::write(" frame_size ");
                serial::write_hex(action.frame_size);
                if (action.connection_index < tcp_endpoint::MAX_TCP_CONNECTIONS) {
                    serial::write(" conn ");
                    serial::write_hex(action.connection_index);
                }
                serial::write("\n");
            }
            if (defer_dispatch_tx &&
                queue_pending_tx(
                    result.frames[action.frame_index].bytes,
                    action.frame_size,
                    closes_tcp_connection,
                    completes_close_ack,
                    action.connection_index,
                    static_cast<uint32_t>(action.payload_length)
                )) {
                if constexpr (NET_PACKET_TRACE) {
                if (action.tcp_kind == tcp_fsm::TcpActionKind::SendCloseAck) {
                    serial::write("virtio-net TCP close ACK TX deferred conn ");
                    serial::write_hex(action.connection_index);
                    serial::write("\n");
                }
                serial::write("virtio-net dispatch transmit deferred from RX\n");
                }
                transmit_result = virtio_net::TransmitResult::Deferred;
                continue;
            }
            transmit_result = send_ethernet_frame(
                result.frames[action.frame_index].bytes,
                action.frame_size,
                closes_tcp_connection,
                completes_close_ack,
                action.connection_index,
                static_cast<uint32_t>(action.payload_length)
            );
            if constexpr (NET_PACKET_TRACE) {
            if (action.tcp_kind == tcp_fsm::TcpActionKind::SendCloseAck) {
                serial::write("virtio-net TCP close ACK TX ");
                if (transmit_result == virtio_net::TransmitResult::Submitted) {
                    serial::write("submitted");
                } else if (transmit_result == virtio_net::TransmitResult::Deferred) {
                    serial::write("deferred");
                } else {
                    serial::write("rejected");
                }
                serial::write(" conn ");
                serial::write_hex(action.connection_index);
                serial::write("\n");
            }
            }
        } else if (action.kind == net_dispatch::NetActionKind::TcpConnectionAllocated) {
            serial::write("virtio-net TCP listener SYN accepted allocated connection ");
            serial::write_hex(action.connection_index);
            serial::write("\n");
            serial::write("virtio-net TCP allocated connection ");
            serial::write_hex(action.connection_index);
            serial::write("\n");
        } else if (action.kind == net_dispatch::NetActionKind::TcpConnectionReleased) {
            serial::write("virtio-net TCP released connection ");
            serial::write_hex(action.connection_index);
            serial::write(" reason ");
            serial::write(tcp_release_reason_name(action.release_reason));
            serial::write("\n");
            check_released_tcp_slot(action.connection_index, "net-dispatch-release");
            virtio_net::log_cleanup_summary("tcp-release");
        } else if (action.kind == net_dispatch::NetActionKind::TcpNoCapacity) {
            serial::write("virtio-net TCP listener SYN rejected reason no-capacity\n");
            serial::write("virtio-net TCP accept failed: no free connection slots\n");
            dump_tcp_slots();
        } else if (action.kind == net_dispatch::NetActionKind::PublishTcpAccepted) {
            serial::write("virtio-net TCP endpoint accepted connection ");
            serial::write_hex(action.connection_index);
            serial::write("\n");
        } else if (action.kind == net_dispatch::NetActionKind::PublishTcpReadable) {
            handle_tcp_readable_action(action);
        } else if (action.kind == net_dispatch::NetActionKind::ObserveTransition) {
            if constexpr (!NET_PACKET_TRACE) {
                continue;
            }
            serial::write("virtio-net TCP transition conn ");
            serial::write_hex(action.connection_index);
            serial::write(" from ");
            serial::write_hex(static_cast<uint64_t>(action.from));
            serial::write(" ");
            serial::write(tcp_state_name(action.from));
            serial::write(" to ");
            serial::write_hex(static_cast<uint64_t>(action.to));
            serial::write(" ");
            serial::write(tcp_state_name(action.to));
            if (action.to == tcp_fsm::TcpConnectionState::Established) {
                serial::write(" established");
            }
            serial::write("\n");
        } else if (action.kind == net_dispatch::NetActionKind::Drop) {
            if constexpr (NET_PACKET_TRACE) {
                serial::write("virtio-net dispatch drop action: packet ignored due to port/state mismatch or parser rejection\n");
            }
        }
    }
    return saw_transmit ? transmit_result : virtio_net::TransmitResult::Rejected;
}

bool has_drop_action(const net_dispatch::NetDispatchResult& result) {
    for (size_t i = 0; i < result.action_count; ++i) {
        if (result.actions[i].kind == net_dispatch::NetActionKind::Drop) {
            return true;
        }
    }
    return false;
}

bool queue_pending_tx(
    const uint8_t* frame,
    uint32_t frame_size,
    bool closes_tcp_connection,
    bool completes_close_ack,
    size_t connection_index,
    uint32_t tcp_payload_length
) {
    if (pending_tx_queued()) {
        serial::write("virtio-net TX deferred lane busy");
        if (closes_tcp_connection) {
            serial::write(" final_tcp_conn ");
            serial::write_hex(connection_index);
        }
        serial::write("\n");
        return false;
    }

    if (frame == nullptr || frame_size > FRAME_BUFFER_SIZE) {
        const tcp_tx_lifecycle::Transition failed =
            tcp_tx_lifecycle::process(net.pending_tx_lifecycle, tcp_tx_lifecycle::Event::SubmitFailed);
        log_tx_lifecycle_transition("deferred", failed, closes_tcp_connection, connection_index);
        return false;
    }
    tcp_tx_lifecycle::Transition transition =
        tcp_tx_lifecycle::process(net.pending_tx_lifecycle, tcp_tx_lifecycle::Event::QueueFrame);
    log_tx_lifecycle_transition("deferred", transition, closes_tcp_connection, connection_index);
    if (!transition.valid) {
        return false;
    }
    transition = tcp_tx_lifecycle::process(net.pending_tx_lifecycle, tcp_tx_lifecycle::Event::SubmitDeferred);
    log_tx_lifecycle_transition("deferred", transition, closes_tcp_connection, connection_index);
    if (!transition.valid) {
        return false;
    }

    memcpy_local(net.pending_tx_frame, frame, frame_size);
    net.pending_tx_size = frame_size;
    net.pending_tx_closes_tcp_connection = closes_tcp_connection;
    net.pending_tx_completes_close_ack = completes_close_ack;
    net.pending_tx_connection_index = connection_index;
    net.pending_tx_payload_length = tcp_payload_length;
    if constexpr (NET_PACKET_TRACE) {
        serial::write("virtio-net TX deferred until queue is free");
        if (closes_tcp_connection) {
            serial::write(" final_tcp_conn ");
            serial::write_hex(connection_index);
        }
        serial::write("\n");
    }
    return true;
}

void dispatch_rx_frame(const uint8_t* frame, uint32_t len) {
    ++rx_counters.rx_raw_ethernet_frames_total;
    if constexpr (NET_PACKET_TRACE) {
        log_rx_front_door(frame, len);
    }
    log_eth_summary(frame, len);
    ethernet::EthernetFrameView parsed{};
    if (ethernet::parse_ethernet_frame(frame, len, &parsed) != ethernet::ParseResult::Ok) {
        const net_dispatch::RxBoundaryCounters counters{
            .ethernet_frames = 1,
            .ethernet_parse_failures = 1,
            .ipv4_packets = 0,
            .ipv4_parse_failures = 0,
            .tcp_segments = 0,
            .tcp_parse_failures = 0,
            .tcp_syn_segments = 0,
            .tcp_non_syn_segments = 0,
            .tcp_syn_delivered = 0,
            .drops = 1,
        };
        accumulate_rx_boundary(counters);
        if constexpr (NET_PACKET_TRACE) {
            log_rx_boundary_counters("ethernet-parse-drop", counters);
        }
        serial::write("virtio-net RX dispatch consumed drop reason ethernet-parse\n");
        return;
    }
    if constexpr (NET_PACKET_TRACE) {
        log_ipv4_tcp_readiness(parsed);
    }

    const uint16_t ethertype = parsed.ethertype;
    if (ethertype == MOONSHOT_HTTP_ETHERTYPE || ethertype == MOONSHOT_METRICS_REQUEST_ETHERTYPE) {
        metrics::increment(metrics::Counter::CustomEthertypeFramesTotal);
    }

    if (ethertype == MOONSHOT_METRICS_REQUEST_ETHERTYPE) {
        serial::write("virtio-net RX dispatch route metrics-request\n");
        virtio_net::send_metrics_frame();
        return;
    }

    if (ethertype == ethernet::ETHERTYPE_ARP) {
        if constexpr (NET_PACKET_TRACE) {
            serial::write("virtio-net RX dispatch route arp\n");
        }
        net_dispatch::net_receive_ethernet_frame_into(net_stack, frame, len, rx_dispatch_result);
        accumulate_rx_boundary(rx_dispatch_result.rx);
        if constexpr (NET_PACKET_TRACE) {
            log_rx_boundary_counters("arp", rx_dispatch_result.rx);
            serial::write("virtio-net RX dispatch result actions ");
            serial::write_hex(rx_dispatch_result.action_count);
            serial::write(" frames ");
            serial::write_hex(rx_dispatch_result.frame_count);
            serial::write("\n");
            if (rx_dispatch_result.action_count == 0) {
                serial::write("virtio-net RX dispatch no actions: frame consumed with no guest response/event\n");
            }
        }
        defer_dispatch_tx = true;
        handle_net_dispatch_result(rx_dispatch_result);
        defer_dispatch_tx = false;
        if constexpr (NET_PACKET_TRACE) {
            serial::write("virtio-net RX dispatch consumed arp\n");
        }
        return;
    }

    if (ethertype == ethernet::ETHERTYPE_IPV4) {
        if constexpr (NET_PACKET_TRACE) {
            serial::write("virtio-net RX dispatch route ipv4\n");
        }
        TcpSlotSnapshot before[tcp_endpoint::MAX_TCP_CONNECTIONS]{};
        (void)before;
        if constexpr (NET_PACKET_TRACE) {
            log_tcp_dispatch_before(frame, len, before, tcp_endpoint::MAX_TCP_CONNECTIONS);
        }
        net_dispatch::net_receive_ethernet_frame_into(net_stack, frame, len, rx_dispatch_result);
        if constexpr (NET_PACKET_TRACE) {
            log_tcp_dispatch_after(frame, len, before, tcp_endpoint::MAX_TCP_CONNECTIONS, rx_dispatch_result);
        }
        accumulate_rx_boundary(rx_dispatch_result.rx);
        if constexpr (NET_PACKET_TRACE) {
            log_rx_boundary_counters("ipv4", rx_dispatch_result.rx);
            serial::write("virtio-net RX dispatch result actions ");
            serial::write_hex(rx_dispatch_result.action_count);
            serial::write(" frames ");
            serial::write_hex(rx_dispatch_result.frame_count);
            serial::write("\n");
            if (rx_dispatch_result.action_count == 0) {
                serial::write("virtio-net RX dispatch no actions: frame consumed with no guest response/event\n");
            }
        }
        defer_dispatch_tx = true;
        handle_net_dispatch_result(rx_dispatch_result);
        defer_dispatch_tx = false;
        if constexpr (NET_PACKET_TRACE) {
            serial::write("virtio-net RX dispatch consumed ipv4\n");
        }
        return;
    }

    const uint8_t* payload = parsed.payload;
    const uint64_t payload_size = parsed.payload_length;
    serial::write("virtio-net RX dispatch route custom-http\n");
    http::submit_request_line(payload, payload_size, http::HttpIngressSource::Network);
    serial::write("virtio-net RX dispatch consumed custom-http\n");
}

void poll_tx_complete() {
    VirtQueue& tx = net.tx;
    const bool has_completions = tx.last_used_idx != tx.used->idx;
    if constexpr (NET_PACKET_TRACE) {
    if (has_completions) {
        stack_observability::log_report("virtio-tx-complete-before");
    }
    }
    while (tx.last_used_idx != tx.used->idx) {
        const VirtqUsedElem& used = tx.used->ring[tx.last_used_idx % tx.size];
        if constexpr (NET_PACKET_TRACE) {
            serial::write("virtio-net TX complete desc ");
            serial::write_hex(used.id);
            serial::write(" len ");
            serial::write_hex(used.len);
            serial::write("\n");
        }
        // TX completions are edge notifications from the device path. Until a
        // real TX waiter exists, retaining them as durable events would create
        // fixed-queue backlog with no semantic consumer.
        task_pump::publish(task_pump::Event{
            .kind = task_pump::EventKind::VirtioTxComplete,
            .arg0 = used.id,
            .arg1 = used.len,
        }, task_pump::EventDelivery::DropIfNoWaiter);
        if (used.id == TX_HEADER_DESC) {
            const bool closes_tcp_connection = net.tx_closes_tcp_connection;
            const bool completes_close_ack = net.tx_completes_close_ack;
            const size_t connection_index = net.tx_connection_index;
            tcp_tx_lifecycle::Transition completed =
                tcp_tx_lifecycle::process(net.tx_lifecycle, tcp_tx_lifecycle::Event::TxCompleted);
            log_tx_lifecycle_transition("submitted", completed, closes_tcp_connection, connection_index);
            completed = tcp_tx_lifecycle::process(net.tx_lifecycle, tcp_tx_lifecycle::Event::Clear);
            log_tx_lifecycle_transition("submitted", completed, closes_tcp_connection, connection_index);
            net.tx_closes_tcp_connection = false;
            net.tx_completes_close_ack = false;
            net.tx_connection_index = static_cast<size_t>(-1);
            if (closes_tcp_connection) {
                http::network_response_tx_completed(connection_index);
                const net_dispatch::NetDispatchResult result =
                    net_dispatch::net_tcp_final_tx_completed(net_stack, connection_index);
                handle_net_dispatch_result(result);
            }
            if (completes_close_ack) {
                if constexpr (NET_PACKET_TRACE) {
                    serial::write("virtio-net TCP close ACK TX completed conn ");
                    serial::write_hex(connection_index);
                    serial::write("\n");
                }
                const net_dispatch::NetDispatchResult result =
                    net_dispatch::net_tcp_close_ack_completed(net_stack, connection_index);
                handle_net_dispatch_result(result);
            }
        }
        tx.last_used_idx = static_cast<uint16_t>(tx.last_used_idx + 1);
    }
    if constexpr (NET_PACKET_TRACE) {
    if (has_completions) {
        stack_observability::log_report("virtio-tx-complete-after");
    }
    } else {
        (void)has_completions;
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

virtio_net::TransmitResult send_ethernet_frame(
    const uint8_t* frame,
    uint32_t frame_size,
    bool closes_tcp_connection,
    bool completes_close_ack,
    size_t connection_index,
    uint32_t tcp_payload_length
) {
    if constexpr (NET_PACKET_TRACE) {
        serial::write("virtio-net TX begin frame_size ");
        serial::write_hex(frame_size);
        serial::write(" in_flight ");
        serial::write_hex(tx_in_flight() ? 1 : 0);
        serial::write("\n");
    }
    if (!ensure_tx_buffers()) {
        serial::write("virtio-net TX ensure buffers failed\n");
        return virtio_net::TransmitResult::Rejected;
    }
    if constexpr (NET_PACKET_TRACE) {
        serial::write("virtio-net TX buffers ready\n");
    }

    if (tx_in_flight()) {
        if (queue_pending_tx(
                frame,
                frame_size,
                closes_tcp_connection,
                completes_close_ack,
                connection_index,
                tcp_payload_length
            )) {
            return virtio_net::TransmitResult::Deferred;
        }
        serial::write("virtio-net TX busy; dropping frame\n");
        if (closes_tcp_connection) {
            const net_dispatch::NetDispatchResult aborted = net_dispatch::net_tcp_abort_connection(
                net_stack,
                connection_index,
                tcp_endpoint::TcpReleaseReason::TxAbort
            );
            handle_net_dispatch_result(aborted);
        }
        return virtio_net::TransmitResult::Rejected;
    }

    tcp_tx_lifecycle::Transition attempted =
        tcp_tx_lifecycle::process(net.tx_lifecycle, tcp_tx_lifecycle::Event::SubmitAttempted);
    log_tx_lifecycle_transition("submitted", attempted, closes_tcp_connection, connection_index);
    if (!attempted.valid) {
        return virtio_net::TransmitResult::Rejected;
    }

    constexpr uint32_t MIN_ETHERNET_FRAME_SIZE = 60;
    if (frame == nullptr) {
        serial::write("virtio-net TX null frame\n");
        fail_current_tx_attempt(closes_tcp_connection, connection_index);
        if (closes_tcp_connection) {
            const net_dispatch::NetDispatchResult aborted = net_dispatch::net_tcp_abort_connection(
                net_stack,
                connection_index,
                tcp_endpoint::TcpReleaseReason::TxAbort
            );
            handle_net_dispatch_result(aborted);
        }
        return virtio_net::TransmitResult::Rejected;
    }
    if (frame_size < ETH_HEADER_SIZE) {
        serial::write("virtio-net TX frame too small\n");
        fail_current_tx_attempt(closes_tcp_connection, connection_index);
        if (closes_tcp_connection) {
            const net_dispatch::NetDispatchResult aborted = net_dispatch::net_tcp_abort_connection(
                net_stack,
                connection_index,
                tcp_endpoint::TcpReleaseReason::TxAbort
            );
            handle_net_dispatch_result(aborted);
        }
        return virtio_net::TransmitResult::Rejected;
    }
    if (frame_size > FRAME_BUFFER_SIZE) {
        serial::write("virtio-net TX frame too large\n");
        fail_current_tx_attempt(closes_tcp_connection, connection_index);
        if (closes_tcp_connection) {
            const net_dispatch::NetDispatchResult aborted = net_dispatch::net_tcp_abort_connection(
                net_stack,
                connection_index,
                tcp_endpoint::TcpReleaseReason::TxAbort
            );
            handle_net_dispatch_result(aborted);
        }
        return virtio_net::TransmitResult::Rejected;
    }

    uint32_t tx_size = frame_size;
    if (tx_size < MIN_ETHERNET_FRAME_SIZE) {
        tx_size = MIN_ETHERNET_FRAME_SIZE;
    }
    if constexpr (NET_PACKET_TRACE) {
        serial::write("virtio-net TX padded size ");
        serial::write_hex(tx_size);
        serial::write("\n");
    }

    for (uint32_t i = 0; i < tx_size; ++i) {
        net.tx_payload[i] = 0;
    }
    memcpy_local(net.tx_payload, frame, frame_size);
    if constexpr (NET_PACKET_TRACE) {
        serial::write("virtio-net TX payload copied\n");
    }

    net.tx.desc[TX_HEADER_DESC].addr = net.tx_header_phys;
    net.tx.desc[TX_HEADER_DESC].len = sizeof(VirtioNetHdr);
    net.tx.desc[TX_HEADER_DESC].flags = VIRTQ_DESC_F_NEXT;
    net.tx.desc[TX_HEADER_DESC].next = TX_PAYLOAD_DESC;
    net.tx.desc[TX_PAYLOAD_DESC].addr = net.tx_payload_phys;
    net.tx.desc[TX_PAYLOAD_DESC].len = tx_size;
    net.tx.desc[TX_PAYLOAD_DESC].flags = 0;
    net.tx.desc[TX_PAYLOAD_DESC].next = 0;
    if constexpr (NET_PACKET_TRACE) {
        serial::write("virtio-net TX descriptors prepared\n");
    }

    net.tx.avail->ring[net.tx.avail->idx % net.tx.size] = TX_HEADER_DESC;
    net.tx.avail->idx = static_cast<uint16_t>(net.tx.avail->idx + 1);
    tcp_tx_lifecycle::Transition submitted =
        tcp_tx_lifecycle::process(net.tx_lifecycle, tcp_tx_lifecycle::Event::SubmitSucceeded);
    log_tx_lifecycle_transition("submitted", submitted, closes_tcp_connection, connection_index);
    if (!submitted.valid) {
        fail_current_tx_attempt(closes_tcp_connection, connection_index);
        return virtio_net::TransmitResult::Rejected;
    }
    net.tx_closes_tcp_connection = closes_tcp_connection;
    net.tx_completes_close_ack = completes_close_ack;
    net.tx_connection_index =
        (closes_tcp_connection || completes_close_ack) ? connection_index : static_cast<size_t>(-1);
    if (closes_tcp_connection) {
        const net_dispatch::NetDispatchResult result =
            net_dispatch::net_tcp_final_tx_submitted(net_stack, connection_index, tcp_payload_length);
        handle_net_dispatch_result(result);
        if (has_drop_action(result)) {
            serial::write("virtio-net TCP final TX submit rejected after virtqueue submit\n");
            return virtio_net::TransmitResult::Rejected;
        }
    }
    if (completes_close_ack) {
        const net_dispatch::NetDispatchResult result =
            net_dispatch::net_tcp_close_ack_submitted(net_stack, connection_index);
        handle_net_dispatch_result(result);
    }
    if constexpr (NET_PACKET_TRACE) {
        serial::write("virtio-net TX notify queue ");
        serial::write_hex(QUEUE_TX);
        serial::write(" avail_idx ");
        serial::write_hex(net.tx.avail->idx);
        serial::write("\n");
    }
    io_write16(VIRTIO_QUEUE_NOTIFY, QUEUE_TX);
    metrics::increment(metrics::Counter::VirtioTxFramesTotal);
    if constexpr (NET_PACKET_TRACE) {
        serial::write("virtio-net TX submitted frame size ");
        serial::write_hex(tx_size);
        serial::write("\n");
    }
    return virtio_net::TransmitResult::Submitted;
}

void flush_pending_tx() {
    if (!pending_tx_queued() || tx_in_flight()) {
        return;
    }

    const uint32_t frame_size = net.pending_tx_size;
    const bool closes_tcp_connection = net.pending_tx_closes_tcp_connection;
    const bool completes_close_ack = net.pending_tx_completes_close_ack;
    const size_t connection_index = net.pending_tx_connection_index;
    const uint32_t tcp_payload_length = net.pending_tx_payload_length;

    tcp_tx_lifecycle::Transition replay =
        tcp_tx_lifecycle::process(net.pending_tx_lifecycle, tcp_tx_lifecycle::Event::ReplayDeferred);
    log_tx_lifecycle_transition("deferred", replay, closes_tcp_connection, connection_index);
    if (!replay.valid) {
        return;
    }

    if constexpr (NET_PACKET_TRACE) {
        serial::write("virtio-net TX retry");
        if (closes_tcp_connection) {
            serial::write(" final_tcp_conn ");
            serial::write_hex(connection_index);
        }
        serial::write("\n");
    }
    if (send_ethernet_frame(
            net.pending_tx_frame,
            frame_size,
            closes_tcp_connection,
            completes_close_ack,
            connection_index,
            tcp_payload_length
        ) ==
        virtio_net::TransmitResult::Rejected) {
        serial::write("virtio-net TX retry failed\n");
        tcp_tx_lifecycle::Transition failed =
            tcp_tx_lifecycle::process(net.pending_tx_lifecycle, tcp_tx_lifecycle::Event::SubmitFailed);
        log_tx_lifecycle_transition("deferred", failed, closes_tcp_connection, connection_index);
        failed = tcp_tx_lifecycle::process(net.pending_tx_lifecycle, tcp_tx_lifecycle::Event::Clear);
        log_tx_lifecycle_transition("deferred", failed, closes_tcp_connection, connection_index);
        clear_pending_tx_storage();
        check_pending_tx_cleared("deferred-retry-failed");
        return;
    }

    const tcp_tx_lifecycle::Transition cleared =
        tcp_tx_lifecycle::process(net.pending_tx_lifecycle, tcp_tx_lifecycle::Event::Clear);
    log_tx_lifecycle_transition("deferred", cleared, closes_tcp_connection, connection_index);
    clear_pending_tx_storage();
    check_pending_tx_cleared("deferred-retry-complete");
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

void send_static_ipv4_announcement() {
    uint8_t frame[FRAME_BUFFER_SIZE]{};
    const arp::OutboundEthernetOutput built = arp::build_arp_request_ethernet_frame(
        local_mac(),
        MOONSHOT_IPV4_ADDRESS,
        MOONSHOT_IPV4_ADDRESS,
        frame,
        sizeof(frame)
    );
    if (built.result != arp::OutboundEthernetResult::Ok) {
        serial::write("virtio-net static IPv4 ARP announcement build failed\n");
        return;
    }

    serial::write("virtio-net readiness: static-ip-announced\n");
    send_ethernet_frame(frame, static_cast<uint32_t>(built.size));
}

} // namespace

namespace virtio_net {

void init() {
    pci::Device device{};
    if (!pci::find_virtio_net(&device)) return;
    serial::write("virtio-net readiness: device-discovered\n");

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
    log_device_status("virtio-net status after reset");
    io_write8(VIRTIO_DEVICE_STATUS, STATUS_ACKNOWLEDGE);
    log_device_status("virtio-net status after acknowledge");
    io_write8(VIRTIO_DEVICE_STATUS, STATUS_ACKNOWLEDGE | STATUS_DRIVER);
    log_device_status("virtio-net status after driver");

    const uint32_t device_features = io_read32(VIRTIO_DEVICE_FEATURES);
    const uint32_t accepted_features = device_features & VIRTIO_NET_F_MAC;
    io_write32(VIRTIO_GUEST_FEATURES, accepted_features);
    io_write8(VIRTIO_DEVICE_STATUS, STATUS_ACKNOWLEDGE | STATUS_DRIVER | STATUS_FEATURES_OK);
    log_device_status("virtio-net status after features-ok");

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

    net_stack = net_dispatch::make_stack(local_mac(), MOONSHOT_IPV4_ADDRESS, MOONSHOT_TCP_LISTEN_PORT);
    serial::write("virtio-net readiness: dhcp-disabled-static-ip\n");
    serial::write("virtio-net readiness: ipv4-configured address ");
    log_ipv4_address(MOONSHOT_IPV4_ADDRESS);
    serial::write(" raw ");
    serial::write_hex(MOONSHOT_IPV4_ADDRESS.value);
    serial::write("\n");
    serial::write("virtio-net readiness: arp-ready\n");

    io_write8(VIRTIO_DEVICE_STATUS, STATUS_ACKNOWLEDGE | STATUS_DRIVER | STATUS_FEATURES_OK | STATUS_DRIVER_OK);
    log_device_status("virtio-net status after driver-ok");
    net.ready = true;
    serial::write("virtio-net init complete\n");
    send_static_ipv4_announcement();
    send_dummy_broadcast();
}

void poll_rx() {
    if (!net.ready) return;

    VirtQueue& rx = net.rx;
    ++rx_counters.rx_poll_calls_total;
    const uint16_t used_before = rx.used->idx;
    const uint16_t last_used_before = rx.last_used_idx;
    const uint8_t isr_status = io_read8(VIRTIO_ISR_STATUS);
    const bool has_rx_activity = isr_status != 0 || rx.last_used_idx != rx.used->idx;
    if (has_rx_activity) {
        ++rx_counters.rx_descriptor_batches_total;
        if constexpr (NET_PACKET_TRACE) {
            serial::write("virtio-net ISR entered poll ");
            serial::write_hex(rx_counters.rx_poll_calls_total);
            serial::write(" batch ");
            serial::write_hex(rx_counters.rx_descriptor_batches_total);
            serial::write(" isr_status ");
            serial::write_hex(isr_status);
            serial::write(" rx_used_before ");
            serial::write_hex(used_before);
            serial::write(" rx_last_used_before ");
            serial::write_hex(last_used_before);
            serial::write("\n");
            stack_observability::log_report("virtio-rx-before");
        }
    }
    uint64_t consumed_this_poll = 0;
    if (isr_status != 0) {
        ++rx_counters.rx_interrupt_notifications_total;
        if constexpr (NET_PACKET_TRACE) {
            serial::write("virtio-net RX notification received count ");
            serial::write_hex(rx_counters.rx_interrupt_notifications_total);
            serial::write(" isr_status ");
            serial::write_hex(isr_status);
            serial::write("\n");
        }
    }
    if constexpr (NET_PACKET_TRACE) {
    if (isr_status != 0 || rx.last_used_idx != rx.used->idx) {
        serial::write("virtio-net poll_rx isr_status ");
        serial::write_hex(isr_status);
        serial::write(" used_idx ");
        serial::write_hex(rx.used->idx);
        serial::write(" last_used ");
        serial::write_hex(rx.last_used_idx);
        serial::write(" avail_idx ");
        serial::write_hex(rx.avail->idx);
        serial::write("\n");
    }
    }
    while (rx.last_used_idx != rx.used->idx) {
        const VirtqUsedElem& used = rx.used->ring[rx.last_used_idx % rx.size];
        ++rx_counters.rx_descriptor_chains_total;
        ++rx_counters.rx_completions_total;
        rx_counters.rx_bytes_total += used.len;
        if constexpr (NET_PACKET_TRACE) {
            serial::write("virtio-net RX used completion desc ");
            serial::write_hex(used.id);
            serial::write(" chain_count ");
            serial::write_hex(rx_counters.rx_descriptor_chains_total);
            serial::write(" len ");
            serial::write_hex(used.len);
            serial::write(" used_idx ");
            serial::write_hex(rx.used->idx);
            serial::write(" last_used ");
            serial::write_hex(rx.last_used_idx);
            serial::write(" avail_idx ");
            serial::write_hex(rx.avail->idx);
            serial::write("\n");
        }
        if (used.id < RX_BUFFER_COUNT && used.len >= sizeof(VirtioNetHdr)) {
            const uint8_t* buffer = net.rx_buffers[used.id].virt;
            if constexpr (NET_PACKET_TRACE) {
                const auto* header = reinterpret_cast<const VirtioNetHdr*>(buffer);
                serial::write("virtio-net RX header offset ");
                serial::write_hex(sizeof(VirtioNetHdr));
                serial::write(" frame_offset ");
                serial::write_hex(sizeof(VirtioNetHdr));
                serial::write(" frame_len ");
                serial::write_hex(used.len - sizeof(VirtioNetHdr));
                serial::write(" hdr flags ");
                serial::write_hex(header->flags);
                serial::write(" gso ");
                serial::write_hex(header->gso_type);
                serial::write(" hdr_len ");
                serial::write_hex(header->hdr_len);
                serial::write(" csum_start ");
                serial::write_hex(header->csum_start);
                serial::write(" csum_offset ");
                serial::write_hex(header->csum_offset);
                log_bytes32(buffer, used.len);
                serial::write("\n");
            }
            metrics::increment(metrics::Counter::VirtioRxFramesTotal);
            // RX completions are edge notifications; the network stack drains
            // descriptors synchronously in this poll. With no RX task waiting,
            // they must not enter the durable pump queue.
            task_pump::publish(task_pump::Event{
                .kind = task_pump::EventKind::VirtioRx,
                .arg0 = used.id,
                .arg1 = used.len - sizeof(VirtioNetHdr),
            }, task_pump::EventDelivery::DropIfNoWaiter);
            dispatch_rx_frame(buffer + sizeof(VirtioNetHdr), used.len - sizeof(VirtioNetHdr));
            submit_rx_buffer(static_cast<uint16_t>(used.id));
            if constexpr (NET_PACKET_TRACE) {
                serial::write("virtio-net RX resubmitted desc ");
                serial::write_hex(used.id);
                serial::write(" avail_idx ");
                serial::write_hex(rx.avail->idx);
                serial::write("\n");
                serial::write("virtio-net RX notify queue ");
                serial::write_hex(QUEUE_RX);
                serial::write(" after completion desc ");
                serial::write_hex(used.id);
                serial::write("\n");
            }
            io_write16(VIRTIO_QUEUE_NOTIFY, QUEUE_RX);
        } else {
            serial::write("virtio-net RX unexpected desc ");
            serial::write_hex(used.id);
            serial::write(" len ");
            serial::write_hex(used.len);
            if (used.id < RX_BUFFER_COUNT) {
                log_bytes32(net.rx_buffers[used.id].virt, used.len);
            }
            serial::write("\n");
            serial::write("virtio-net RX resubmit skipped invalid completion\n");
        }
        rx.last_used_idx = static_cast<uint16_t>(rx.last_used_idx + 1);
        ++consumed_this_poll;
        if constexpr (NET_PACKET_TRACE) {
            serial::write("virtio-net RX last_used advanced ");
            serial::write_hex(rx.last_used_idx);
            serial::write(" used_idx ");
            serial::write_hex(rx.used->idx);
            serial::write(" avail_idx ");
            serial::write_hex(rx.avail->idx);
            serial::write("\n");
        }
        if (rx_counters.rx_completions_total % RX_SUMMARY_LOG_INTERVAL == 0 ||
            rx_counters.rx_ethernet_parse_error_total != 0) {
            log_rx_counters_summary();
        }
    }

    if constexpr (NET_PACKET_TRACE) {
    if (has_rx_activity) {
        serial::write("virtio-net RX poll complete batch ");
        serial::write_hex(rx_counters.rx_descriptor_batches_total);
        serial::write(" isr_status ");
        serial::write_hex(isr_status);
        serial::write(" rx_used_before ");
        serial::write_hex(used_before);
        serial::write(" rx_last_used_before ");
        serial::write_hex(last_used_before);
        serial::write(" rx_used_after ");
        serial::write_hex(rx.used->idx);
        serial::write(" rx_last_used_after ");
        serial::write_hex(rx.last_used_idx);
        serial::write(" consumed ");
        serial::write_hex(consumed_this_poll);
        serial::write(" consumed_total ");
        serial::write_hex(rx_counters.rx_descriptor_chains_total);
        serial::write("\n");
        stack_observability::log_report("virtio-rx-after");
    }
    } else {
        (void)used_before;
        (void)last_used_before;
        (void)consumed_this_poll;
    }
}

void net_progress_once() {
    if (!net.ready) return;

    const net_dispatch::NetDispatchResult tick = net_dispatch::net_tcp_tick(net_stack);
    handle_net_dispatch_result(tick);
    poll_tx_complete();
    flush_pending_tx();
    poll_rx();
    poll_tx_complete();
    flush_pending_tx();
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

virtio_net::TransmitResult send_tcp_http_response(
    size_t connection_index,
    const uint8_t* payload,
    uint64_t payload_length
) {
    if (!net.ready) {
        return virtio_net::TransmitResult::Rejected;
    }
    if (payload_length > UINT32_MAX) {
        serial::write("virtio-net TCP HTTP response too large\n");
        return virtio_net::TransmitResult::Rejected;
    }

    serial::write("virtio-net TCP HTTP response bridge conn ");
    serial::write_hex(connection_index);
    serial::write(" payload_len ");
    serial::write_hex(payload_length);
    serial::write("\n");

    const net_dispatch::NetDispatchResult result = net_dispatch::net_send_tcp_payload_and_close(
        net_stack,
        connection_index,
        payload,
        static_cast<uint32_t>(payload_length)
    );
    const virtio_net::TransmitResult transmitted = handle_net_dispatch_result(result);
    serial::write("virtio-net TCP HTTP response bridge ");
    if (transmitted == virtio_net::TransmitResult::Submitted) {
        serial::write("submitted\n");
    } else if (transmitted == virtio_net::TransmitResult::Deferred) {
        serial::write("deferred\n");
    } else {
        serial::write("not transmitted\n");
    }
    return transmitted;
}

NetworkCleanupSnapshot network_cleanup_snapshot() {
    return NetworkCleanupSnapshot{
        .active_tcp_slots = tcp_endpoint::tcp_endpoint_active_connection_count(net_stack.tcp_endpoint),
        .pending_tx_queued = pending_tx_queued(),
        .tx_in_flight = tx_in_flight(),
        .pending_tx_size = net.pending_tx_size,
        .rx_completions_total = rx_counters.rx_completions_total,
    };
}

void log_cleanup_summary(const char* label) {
    const NetworkCleanupSnapshot current = network_cleanup_snapshot();
    serial::write("virtio-net cleanup summary ");
    serial::write(label != nullptr ? label : "(null)");
    serial::write(" active_tcp_slots ");
    serial::write_hex(current.active_tcp_slots);
    serial::write(" pending_tx_queued ");
    serial::write_hex(current.pending_tx_queued ? 1 : 0);
    serial::write(" tx_in_flight ");
    serial::write_hex(current.tx_in_flight ? 1 : 0);
    serial::write(" pending_tx_size ");
    serial::write_hex(current.pending_tx_size);
    serial::write(" rx_completions ");
    serial::write_hex(current.rx_completions_total);
    serial::write("\n");
}

} // namespace virtio_net
