#include "delay_service.hpp"

#include "metrics.hpp"
#include "serial.hpp"

#include <stddef.h>
#include <stdint.h>

namespace delay_service {
namespace {

constexpr uint64_t TIMER_TICK_MS = 10;

DelayQueue queue;
uint64_t now_ms = 0;
bool invocation_suspended = false;
uint64_t suspended_token = 0;

void complete_expired_delays() {
    uint64_t token = 0;
    if (!queue.pop_expired(now_ms, &token)) {
        return;
    }

    if (invocation_suspended && suspended_token == token) {
        invocation_suspended = false;
        suspended_token = 0;
        metrics::increment(metrics::Counter::InvocationsResumedTotal);
        serial::write("DelayService resumed invocation token ");
        serial::write_hex(token);
        serial::write("\n");
    }
}

uint64_t handle_after(uint64_t milliseconds) {
    if (invocation_suspended) {
        serial::write("DelayService rejected nested suspension\n");
        return moonshot::ERR_INVALID;
    }

    const uint64_t token = queue.schedule(now_ms, milliseconds);
    if (token == 0) {
        serial::write("DelayService queue full\n");
        return moonshot::ERR_NO_MORE;
    }

    invocation_suspended = true;
    suspended_token = token;
    metrics::increment(metrics::Counter::DelayRequestsTotal);
    metrics::increment(metrics::Counter::InvocationsSuspendedTotal);
    serial::write("DelayService suspended invocation token ");
    serial::write_hex(token);
    serial::write("\n");
    return token;
}

} // namespace

void init() {
    queue = DelayQueue{};
    now_ms = 0;
    invocation_suspended = false;
    suspended_token = 0;
}

void on_timer_tick() {
    now_ms += TIMER_TICK_MS;
    complete_expired_delays();
}

uint64_t cap_invoke(moonshot::Capability capability, uint64_t selector, uint64_t arg0) {
    if (capability == moonshot::CAP_DELAY_SERVICE) {
        if (static_cast<moonshot::DelayServiceOp>(selector) != moonshot::DelayServiceOp::After) {
            serial::write("DelayService invalid selector\n");
            return moonshot::ERR_INVALID;
        }
        return handle_after(arg0);
    }

    return moonshot::ERR_INVALID;
}

} // namespace delay_service
