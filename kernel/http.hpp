#pragma once

#include "moonshot_abi.hpp"

#include <stddef.h>
#include <stdint.h>

namespace http {

enum class HttpIngressSource {
    Serial,
    Network,
    Synthetic,
};

void init_synthetic_request();
bool prepare_request_line(const char* line, uint64_t size);
bool submit_request_line(const uint8_t* bytes, uint64_t size, HttpIngressSource source);
bool submit_tcp_request_line(const uint8_t* bytes, uint64_t size, size_t connection_index);
void network_response_tx_completed(size_t connection_index);
uint64_t cap_invoke(
    moonshot::Capability capability,
    uint64_t selector,
    uint64_t arg0,
    uint64_t arg1,
    uint64_t arg2
);

} // namespace http
