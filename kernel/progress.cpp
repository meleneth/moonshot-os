#include "progress.hpp"

#include "net_device.hpp"

void kernel_progress_once() {
    net_device::net_progress_once();
}
