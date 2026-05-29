#pragma once

#include "http_parse.hpp"

#include <stddef.h>
#include <stdint.h>

namespace http_ingress {

constexpr size_t REQUEST_LINE_BUFFER_SIZE = 512;

enum class SubmitResult {
    Accepted,
    Empty,
    Oversized,
    NonAscii,
    ActiveInvocation,
    PendingFull,
    ParseError,
};

struct SubmitValidation {
    SubmitResult result;
    uint64_t trimmed_size;
};

SubmitValidation validate_request_line_submission(
    const uint8_t* bytes,
    uint64_t size,
    bool invocation_active,
    bool pending_request
);

class IngressQueue {
public:
    SubmitResult submit(const uint8_t* bytes, uint64_t size);
    bool has_pending() const;
    const http_parse::ParsedRequest& pending() const;
    void mark_invocation_active();
    void clear();

private:
    http_parse::ParsedRequest pending_{};
    bool has_pending_ = false;
    bool invocation_active_ = false;
};

} // namespace http_ingress
