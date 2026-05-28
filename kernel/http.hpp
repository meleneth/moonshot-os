#pragma once

#include "moonshot_abi.hpp"

#include <stdint.h>

namespace http {

void init_synthetic_request();
uint64_t cap_invoke(
    moonshot::Capability capability,
    uint64_t selector,
    uint64_t arg0,
    uint64_t arg1,
    uint64_t arg2
);

} // namespace http
