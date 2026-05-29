#pragma once

#include "moonshot_abi.hpp"

#include <stdint.h>

namespace delay_service {

struct DelayRequest {
    uint64_t wake_time_ms;
    uint64_t token;
    bool active;
};

class DelayQueue {
public:
    static constexpr uint64_t CAPACITY = 8;

    uint64_t schedule(uint64_t now_ms, uint64_t milliseconds) {
        for (auto& request : requests_) {
            if (!request.active) {
                const uint64_t token = next_token_++;
                if (next_token_ == 0) {
                    next_token_ = 1;
                }
                request = DelayRequest{
                    .wake_time_ms = now_ms + milliseconds,
                    .token = token,
                    .active = true,
                };
                return token;
            }
        }
        return 0;
    }

    bool pop_expired(uint64_t now_ms, uint64_t* token) {
        DelayRequest* earliest = nullptr;
        for (auto& request : requests_) {
            if (!request.active || request.wake_time_ms > now_ms) {
                continue;
            }
            if (earliest == nullptr || request.wake_time_ms < earliest->wake_time_ms) {
                earliest = &request;
            }
        }

        if (earliest == nullptr) {
            return false;
        }

        if (token != nullptr) {
            *token = earliest->token;
        }
        earliest->active = false;
        return true;
    }

    bool empty() const {
        for (const auto& request : requests_) {
            if (request.active) {
                return false;
            }
        }
        return true;
    }

private:
    DelayRequest requests_[CAPACITY]{};
    uint64_t next_token_ = 1;
};

void init();
void on_timer_tick();
uint64_t cap_invoke(moonshot::Capability capability, uint64_t selector, uint64_t arg0);

} // namespace delay_service
