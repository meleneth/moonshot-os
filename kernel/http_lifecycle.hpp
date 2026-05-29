#pragma once

#include "moonshot_abi.hpp"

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

bool checked_span_array_size(uint64_t count, uint64_t* size);
WritevValidation validate_writev_shape(const moonshot::ByteSpan* spans, uint64_t count);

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
