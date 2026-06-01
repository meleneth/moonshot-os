#include "pci.hpp"

#include "arch/x86_64.hpp"
#include "serial.hpp"

namespace {

constexpr uint16_t PCI_CONFIG_ADDRESS = 0xcf8;
constexpr uint16_t PCI_CONFIG_DATA = 0xcfc;
constexpr uint16_t VENDOR_VIRTIO = 0x1af4;
constexpr uint16_t DEVICE_VIRTIO_NET_LEGACY = 0x1000;
constexpr uint8_t PCI_CLASS_NETWORK = 0x02;

uint32_t config_address(uint8_t bus, uint8_t slot, uint8_t function, uint8_t offset) {
    return 0x80000000U |
           (static_cast<uint32_t>(bus) << 16) |
           (static_cast<uint32_t>(slot) << 11) |
           (static_cast<uint32_t>(function) << 8) |
           (offset & 0xfc);
}

void log_device(const pci::Device& device) {
    serial::write("PCI device bus ");
    serial::write_hex(device.bus);
    serial::write(" slot ");
    serial::write_hex(device.slot);
    serial::write(" fn ");
    serial::write_hex(device.function);
    serial::write(" vendor ");
    serial::write_hex(device.vendor_id);
    serial::write(" device ");
    serial::write_hex(device.device_id);
    serial::write(" class ");
    serial::write_hex(device.class_code);
    serial::write(" subclass ");
    serial::write_hex(device.subclass);
    serial::write(" prog_if ");
    serial::write_hex(device.prog_if);
    const uint8_t header_type = static_cast<uint8_t>(pci::read_config16(device.bus, device.slot, device.function, 0x0e) & 0xff);
    serial::write(" header ");
    serial::write_hex(header_type);
    serial::write("\n");
}

template <typename Visitor>
bool scan_devices(Visitor visitor) {
    for (uint16_t bus = 0; bus < 256; ++bus) {
        for (uint8_t slot = 0; slot < 32; ++slot) {
            for (uint8_t function = 0; function < 8; ++function) {
                const uint8_t bus8 = static_cast<uint8_t>(bus);
                const uint16_t vendor = pci::read_config16(bus8, slot, function, 0x00);
                if (vendor == 0xffff) {
                    if (function == 0) break;
                    continue;
                }

                const uint16_t device_id = pci::read_config16(bus8, slot, function, 0x02);
                const uint32_t class_reg = pci::read_config32(bus8, slot, function, 0x08);
                pci::Device device{
                    .bus = bus8,
                    .slot = slot,
                    .function = function,
                    .vendor_id = vendor,
                    .device_id = device_id,
                    .class_code = static_cast<uint8_t>(class_reg >> 24),
                    .subclass = static_cast<uint8_t>(class_reg >> 16),
                    .prog_if = static_cast<uint8_t>(class_reg >> 8),
                };

                if (visitor(device)) {
                    return true;
                }

                const uint8_t header_type = static_cast<uint8_t>(pci::read_config16(bus8, slot, function, 0x0e) & 0xff);
                if (function == 0 && (header_type & 0x80) == 0) break;
            }
        }
    }

    return false;
}

} // namespace

namespace pci {

uint32_t read_config32(uint8_t bus, uint8_t slot, uint8_t function, uint8_t offset) {
    arch::x86_64::outl(PCI_CONFIG_ADDRESS, config_address(bus, slot, function, offset));
    return arch::x86_64::inl(static_cast<uint16_t>(PCI_CONFIG_DATA + (offset & 0x03)));
}

uint16_t read_config16(uint8_t bus, uint8_t slot, uint8_t function, uint8_t offset) {
    const uint32_t value = read_config32(bus, slot, function, offset & 0xfc);
    return static_cast<uint16_t>(value >> ((offset & 0x02) * 8));
}

void write_config16(uint8_t bus, uint8_t slot, uint8_t function, uint8_t offset, uint16_t value) {
    const uint32_t aligned = offset & 0xfc;
    const uint32_t shift = (offset & 0x02) * 8;
    uint32_t current = read_config32(bus, slot, function, static_cast<uint8_t>(aligned));
    current &= ~(0xffffU << shift);
    current |= static_cast<uint32_t>(value) << shift;
    arch::x86_64::outl(PCI_CONFIG_ADDRESS, config_address(bus, slot, function, static_cast<uint8_t>(aligned)));
    arch::x86_64::outl(PCI_CONFIG_DATA, current);
}

bool find_virtio_net(Device* out) {
    serial::write("PCI scan start\n");

    const bool found = scan_devices([out](const Device& device) {
        log_device(device);

        if (device.vendor_id == VENDOR_VIRTIO && device.device_id == DEVICE_VIRTIO_NET_LEGACY) {
            serial::write("virtio-net PCI device found\n");
            if (out != nullptr) *out = device;
            return true;
        }
        return false;
    });
    if (found) {
        return true;
    }

    serial::write("virtio-net PCI device not found\n");
    return false;
}

bool find_first_network_controller(Device* out) {
    return scan_devices([out](const Device& device) {
        if (device.class_code != PCI_CLASS_NETWORK) {
            return false;
        }
        if (out != nullptr) *out = device;
        return true;
    });
}

void log_all_devices() {
    serial::write("PCI enumeration begin\n");
    scan_devices([](const Device& device) {
        log_device(device);
        return false;
    });
    serial::write("PCI enumeration end\n");
}

} // namespace pci
