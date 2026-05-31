#pragma once

#include <stddef.h>
#include <stdint.h>

namespace virtio_net {

enum class TransmitResult {
    Submitted,
    Deferred,
    Rejected,
};

void init();
void poll_rx();
void net_progress_once();
void send_metrics_frame();
TransmitResult send_tcp_http_response(size_t connection_index, const uint8_t* payload, uint64_t payload_length);

} // namespace virtio_net
