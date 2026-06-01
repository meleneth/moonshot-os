#pragma once

#include <stddef.h>
#include <stdint.h>

namespace virtio_net {

enum class TransmitResult {
    Submitted,
    Deferred,
    Rejected,
};

struct NetworkCleanupSnapshot {
    size_t active_tcp_slots;
    bool pending_tx_queued;
    bool tx_in_flight;
    uint32_t pending_tx_size;
    uint64_t rx_completions_total;
};

void init();
void poll_rx();
void net_progress_once();
void send_metrics_frame();
TransmitResult send_tcp_http_response(size_t connection_index, const uint8_t* payload, uint64_t payload_length);
NetworkCleanupSnapshot network_cleanup_snapshot();
void log_cleanup_summary(const char* label);

} // namespace virtio_net
