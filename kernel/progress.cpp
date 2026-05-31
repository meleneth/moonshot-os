#include "progress.hpp"

#include "virtio_net.hpp"

void kernel_progress_once() {
    virtio_net::net_progress_once();
}
