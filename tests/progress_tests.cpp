#include <catch2/catch_test_macros.hpp>

#include "progress.hpp"

namespace {

uint32_t net_progress_calls = 0;

} // namespace

namespace net_device {

void net_progress_once() {
    ++net_progress_calls;
}

} // namespace net_device

TEST_CASE("kernel progress delegates to net progress") {
    net_progress_calls = 0;

    kernel_progress_once();

    CHECK(net_progress_calls == 1);
}
