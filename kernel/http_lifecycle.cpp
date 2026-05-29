#include "http_lifecycle.hpp"

namespace http_lifecycle {

bool checked_span_array_size(uint64_t count, uint64_t* size) {
    if (size == nullptr) return false;
    if (count > UINT64_MAX / sizeof(moonshot::ByteSpan)) {
        return false;
    }
    *size = count * sizeof(moonshot::ByteSpan);
    return true;
}

WritevValidation validate_writev_shape(const moonshot::ByteSpan* spans, uint64_t count) {
    if (count == 0) {
        return WritevValidation{.total = 0, .ok = true};
    }
    if (count > moonshot::HTTP_RESPONSE_MAX_WRITEV || spans == nullptr) {
        return WritevValidation{.total = 0, .ok = false};
    }

    uint64_t total = 0;
    for (uint64_t i = 0; i < count; ++i) {
        const moonshot::ByteSpan span = spans[i];
        if (span.size != 0 && span.data == nullptr) {
            return WritevValidation{.total = 0, .ok = false};
        }
        if (span.size > UINT64_MAX - total) {
            return WritevValidation{.total = 0, .ok = false};
        }
        total += span.size;
    }

    return WritevValidation{.total = total, .ok = true};
}

void ResponseLifecycle::reset() {
    state_ = ResponseState::Inactive;
    status_set_ = false;
}

void ResponseLifecycle::begin_invocation() {
    state_ = ResponseState::HeadersOpen;
    status_set_ = false;
}

ResponseState ResponseLifecycle::state() const {
    return state_;
}

bool ResponseLifecycle::status_set() const {
    return status_set_;
}

bool ResponseLifecycle::response_cap_valid() const {
    return state_ == ResponseState::HeadersOpen || state_ == ResponseState::BodyOpen;
}

bool ResponseLifecycle::set_status() {
    if (state_ != ResponseState::HeadersOpen || status_set_) {
        return false;
    }
    status_set_ = true;
    return true;
}

bool ResponseLifecycle::add_header() {
    return state_ == ResponseState::HeadersOpen && status_set_;
}

bool ResponseLifecycle::write() {
    if (!response_cap_valid() || !status_set_) {
        return false;
    }
    if (state_ == ResponseState::HeadersOpen) {
        state_ = ResponseState::BodyOpen;
    }
    return true;
}

bool ResponseLifecycle::writev(const moonshot::ByteSpan* spans, uint64_t count, uint64_t* total) {
    if (!response_cap_valid() || !status_set_) {
        return false;
    }

    const WritevValidation validation = validate_writev_shape(spans, count);
    if (!validation.ok) {
        return false;
    }
    if (total != nullptr) {
        *total = validation.total;
    }
    if (count != 0 && state_ == ResponseState::HeadersOpen) {
        state_ = ResponseState::BodyOpen;
    }
    return true;
}

bool ResponseLifecycle::finish() {
    if (!response_cap_valid() || !status_set_) {
        return false;
    }
    state_ = ResponseState::Finished;
    status_set_ = false;
    return true;
}

} // namespace http_lifecycle
