#pragma once

#include "moonshot_abi.hpp"

#include <stddef.h>
#include <stdint.h>

namespace http_lifecycle {

enum class ResponseState {
    Inactive,
    HeadersOpen,
    BodyOpen,
    Finished,
};

struct WritevValidation {
    uint64_t total;
    bool ok;
};

struct DeferredResponseCompletion {
    bool tx_pending = false;
    bool event_finish_requested = false;
    uint64_t event_id = 0;
    size_t connection_index = static_cast<size_t>(-1);
};

enum class EventFinishResult {
    Completed,
    DeferredUntilTxComplete,
    Rejected,
};

enum class DeferredTxCompleteResult {
    NoMatch,
    AwaitingEventFinish,
    FinishedEvent,
};

bool checked_span_array_size(uint64_t count, uint64_t* size);
WritevValidation validate_writev_shape(const moonshot::ByteSpan* spans, uint64_t count);
void begin_deferred_response_completion(
    DeferredResponseCompletion& completion,
    uint64_t event_id,
    size_t connection_index
);
EventFinishResult request_event_finish(
    DeferredResponseCompletion& completion,
    uint64_t event_id
);
DeferredTxCompleteResult complete_deferred_response_tx(
    DeferredResponseCompletion& completion,
    size_t connection_index
);

class ResponseLifecycle {
public:
    void reset();
    void begin_invocation();

    ResponseState state() const;
    bool status_set() const;
    bool response_cap_valid() const;

    bool set_status();
    bool add_header();
    bool write();
    bool writev(const moonshot::ByteSpan* spans, uint64_t count, uint64_t* total);
    bool finish();

private:
    ResponseState state_ = ResponseState::Inactive;
    bool status_set_ = false;
};

} // namespace http_lifecycle
