#pragma once

#include <stdint.h>

namespace pci {

struct Device {
    uint8_t bus;
    uint8_t slot;
    uint8_t function;
    uint16_t vendor_id;
    uint16_t device_id;
    uint8_t class_code;
    uint8_t subclass;
    uint8_t prog_if;
};

bool find_virtio_net(Device* out);
bool find_first_network_controller(Device* out);
void log_all_devices();
uint16_t read_config16(uint8_t bus, uint8_t slot, uint8_t function, uint8_t offset);
uint32_t read_config32(uint8_t bus, uint8_t slot, uint8_t function, uint8_t offset);
void write_config16(uint8_t bus, uint8_t slot, uint8_t function, uint8_t offset, uint16_t value);

} // namespace pci
