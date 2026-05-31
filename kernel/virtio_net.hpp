#pragma once

#include <stddef.h>
#include <stdint.h>

namespace virtio_net {

void init();
void poll_rx();
void net_progress_once();
void send_metrics_frame();
bool send_tcp_http_response(size_t connection_index, const uint8_t* payload, uint64_t payload_length);

} // namespace virtio_net
