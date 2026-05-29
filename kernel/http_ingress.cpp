#include "http_ingress.hpp"

namespace http_ingress {

SubmitValidation validate_request_line_submission(
    const uint8_t* bytes,
    uint64_t size,
    bool invocation_active,
    bool pending_request
) {
    if (bytes == nullptr && size != 0) {
        return SubmitValidation{.result = SubmitResult::NonAscii, .trimmed_size = 0};
    }
    while (size > 0 && bytes[size - 1] == 0) {
        --size;
    }
    while (size > 0 && (bytes[size - 1] == '\n' || bytes[size - 1] == '\r')) {
        --size;
    }
    if (size == 0) {
        return SubmitValidation{.result = SubmitResult::Empty, .trimmed_size = 0};
    }
    if (size >= REQUEST_LINE_BUFFER_SIZE) {
        return SubmitValidation{.result = SubmitResult::Oversized, .trimmed_size = size};
    }
    for (uint64_t i = 0; i < size; ++i) {
        if (!http_parse::is_printable_ascii(static_cast<char>(bytes[i]))) {
            return SubmitValidation{.result = SubmitResult::NonAscii, .trimmed_size = size};
        }
    }
    if (invocation_active) {
        return SubmitValidation{.result = SubmitResult::ActiveInvocation, .trimmed_size = size};
    }
    if (pending_request) {
        return SubmitValidation{.result = SubmitResult::PendingFull, .trimmed_size = size};
    }
    return SubmitValidation{.result = SubmitResult::Accepted, .trimmed_size = size};
}

SubmitResult IngressQueue::submit(const uint8_t* bytes, uint64_t size) {
    const SubmitValidation validation = validate_request_line_submission(
        bytes,
        size,
        invocation_active_,
        has_pending_
    );
    if (validation.result != SubmitResult::Accepted) {
        return validation.result;
    }

    http_parse::ParsedRequest parsed{};
    if (!http_parse::parse_request_line(
            reinterpret_cast<const char*>(bytes),
            static_cast<size_t>(validation.trimmed_size),
            &parsed
        )) {
        return SubmitResult::ParseError;
    }

    pending_ = parsed;
    has_pending_ = true;
    return SubmitResult::Accepted;
}

bool IngressQueue::has_pending() const {
    return has_pending_;
}

const http_parse::ParsedRequest& IngressQueue::pending() const {
    return pending_;
}

void IngressQueue::mark_invocation_active() {
    has_pending_ = false;
    invocation_active_ = true;
}

void IngressQueue::clear() {
    pending_ = {};
    has_pending_ = false;
    invocation_active_ = false;
}

} // namespace http_ingress
