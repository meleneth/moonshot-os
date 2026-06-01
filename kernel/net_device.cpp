#include "net_device.hpp"

#include "pci.hpp"
#include "serial.hpp"
#include "virtio_net.hpp"

namespace {

constexpr uint16_t VENDOR_INTEL = 0x8086;
constexpr uint16_t DEVICE_E1000_82540EM = 0x100e;
constexpr uint16_t DEVICE_E1000_82545EM = 0x100f;
constexpr uint16_t DEVICE_E1000_82543GC = 0x1004;
constexpr uint16_t VENDOR_AMD = 0x1022;
constexpr uint16_t DEVICE_PCNET_PCI_II = 0x2000;

enum class ActiveDevice {
    None,
    VirtioNet,
};

ActiveDevice active_device = ActiveDevice::None;

net_device::TransmitResult convert(virtio_net::TransmitResult result) {
    switch (result) {
    case virtio_net::TransmitResult::Submitted:
        return net_device::TransmitResult::Submitted;
    case virtio_net::TransmitResult::Deferred:
        return net_device::TransmitResult::Deferred;
    case virtio_net::TransmitResult::Rejected:
        return net_device::TransmitResult::Rejected;
    }
    return net_device::TransmitResult::Rejected;
}

net_device::NetworkCleanupSnapshot convert(const virtio_net::NetworkCleanupSnapshot& snapshot) {
    return net_device::NetworkCleanupSnapshot{
        .active_tcp_slots = snapshot.active_tcp_slots,
        .pending_tx_queued = snapshot.pending_tx_queued,
        .tx_in_flight = snapshot.tx_in_flight,
        .pending_tx_size = snapshot.pending_tx_size,
        .rx_completions_total = snapshot.rx_completions_total,
    };
}

void log_network_candidate(const pci::Device& device) {
    serial::write("net-device candidate vendor ");
    serial::write_hex(device.vendor_id);
    serial::write(" device ");
    serial::write_hex(device.device_id);
    serial::write(" class ");
    serial::write_hex(device.class_code);
    serial::write(" subclass ");
    serial::write_hex(device.subclass);
    serial::write(" prog_if ");
    serial::write_hex(device.prog_if);

    if (device.vendor_id == VENDOR_INTEL &&
        (device.device_id == DEVICE_E1000_82540EM ||
         device.device_id == DEVICE_E1000_82545EM ||
         device.device_id == DEVICE_E1000_82543GC)) {
        serial::write(" target e1000 unsupported");
    } else if (device.vendor_id == VENDOR_AMD && device.device_id == DEVICE_PCNET_PCI_II) {
        serial::write(" target pcnet unsupported");
    } else {
        serial::write(" target unknown unsupported");
    }
    serial::write("\n");
}

} // namespace

namespace net_device {

void init() {
    pci::log_all_devices();

    pci::Device virtio{};
    if (pci::find_virtio_net(&virtio)) {
        active_device = ActiveDevice::VirtioNet;
        serial::write("net-device selected virtio-net\n");
        virtio_net::init();
        return;
    }

    pci::Device network{};
    if (pci::find_first_network_controller(&network)) {
        log_network_candidate(network);
    } else {
        serial::write("net-device no PCI network controller found\n");
    }
}

void handle_interrupt() {
    if (active_device == ActiveDevice::VirtioNet) {
        virtio_net::poll_rx();
    }
}

void net_progress_once() {
    if (active_device == ActiveDevice::VirtioNet) {
        virtio_net::net_progress_once();
    }
}

void replenish_rx() {
    if (active_device == ActiveDevice::VirtioNet) {
        virtio_net::poll_rx();
    }
}

void send_metrics_frame() {
    if (active_device == ActiveDevice::VirtioNet) {
        virtio_net::send_metrics_frame();
    }
}

TransmitResult send_tcp_http_response(size_t connection_index, const uint8_t* payload, uint64_t payload_length) {
    if (active_device != ActiveDevice::VirtioNet) {
        return TransmitResult::Rejected;
    }
    return convert(virtio_net::send_tcp_http_response(connection_index, payload, payload_length));
}

NetworkCleanupSnapshot network_cleanup_snapshot() {
    if (active_device != ActiveDevice::VirtioNet) {
        return NetworkCleanupSnapshot{
            .active_tcp_slots = 0,
            .pending_tx_queued = false,
            .tx_in_flight = false,
            .pending_tx_size = 0,
            .rx_completions_total = 0,
        };
    }
    return convert(virtio_net::network_cleanup_snapshot());
}

DebugSummary debug_summary() {
    return DebugSummary{
        .name = active_device == ActiveDevice::VirtioNet ? "virtio-net" : "none",
        .ready = active_device != ActiveDevice::None,
    };
}

void log_cleanup_summary(const char* label) {
    if (active_device == ActiveDevice::VirtioNet) {
        virtio_net::log_cleanup_summary(label);
        return;
    }
    serial::write("net-device cleanup summary ");
    serial::write(label != nullptr ? label : "(null)");
    serial::write(" inactive\n");
}

} // namespace net_device
