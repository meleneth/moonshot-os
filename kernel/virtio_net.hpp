#pragma once

namespace virtio_net {

void init();
void poll_rx();
void send_metrics_frame();

} // namespace virtio_net
