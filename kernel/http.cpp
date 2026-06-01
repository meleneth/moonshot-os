#include "http.hpp"

#include "delay_service.hpp"
#include "http_ingress.hpp"
#include "http_lifecycle.hpp"
#include "http_parse.hpp"
#include "http_response_buffer.hpp"
#include "metrics.hpp"
#include "mm/paging.hpp"
#include "progress.hpp"
#include "serial.hpp"
#include "stack_observability.hpp"
#include "task_pump.hpp"
#include "virtio_net.hpp"

#include <stddef.h>
#include <stdint.h>

namespace {

struct HttpRequestObject {
    uintptr_t user_mapping_base;
    uintptr_t physical_page;
    uint64_t mapping_size;
    moonshot::HttpRequestView view;
    bool active;
    bool mapped;
};

constexpr uint64_t ERROR = UINT64_MAX;

constexpr char REQUEST_LINE[] = "GET http://domain/page.html?foo=bar;baz=bam";
constexpr uint64_t USER_HTTP_REQUEST_PAGE = 0x0000000070001000ULL;
constexpr uint64_t USER_HTTP_REQUEST_PAGE_SIZE = 4096;
constexpr uint64_t NETWORK_RESPONSE_BUFFER_SIZE = 1024;

http_parse::ParsedRequest request{};
HttpRequestObject request_object{
    .user_mapping_base = USER_HTTP_REQUEST_PAGE,
    .physical_page = 0,
    .mapping_size = USER_HTTP_REQUEST_PAGE_SIZE,
    .view = {},
    .active = false,
    .mapped = false,
};
bool invocation_accepted = false;
uint64_t next_event_id = 1;
uint64_t active_event_id = 0;
uint64_t completed_event_id = 0;
volatile bool event_finish_pending = false;
http_lifecycle::ResponseLifecycle response_lifecycle{};
http_lifecycle::DeferredResponseCompletion deferred_response_completion{};
bool request_has_tcp_connection = false;
size_t request_tcp_connection_index = static_cast<size_t>(-1);
uint8_t network_response_buffer[NETWORK_RESPONSE_BUFFER_SIZE]{};
http_response_buffer::ResponseBuffer network_response{};
bool line_discarding = false;
bool saw_carriage_return = false;
uint32_t last_reported_input_dropped = 0;
size_t line_size = 0;
char line_buffer[http_ingress::REQUEST_LINE_BUFFER_SIZE]{};

void pump_serial_ingress();

void check_completed_http_invariants(const char* context) {
    const task_pump::StatsSnapshot pump_stats = task_pump::stats();
    const task_pump::EventKindStats& http_request_stats =
        pump_stats.kinds[static_cast<size_t>(task_pump::EventKind::HttpRequest)];
    const uint64_t pending_http_requests =
        http_request_stats.published_total >= http_request_stats.delivered_total
            ? http_request_stats.published_total - http_request_stats.delivered_total
            : 0;
    if (pump_stats.durable_queue_depth == pending_http_requests) {
        if (pump_stats.durable_queue_depth != 0) {
            serial::write("HTTP durable queue carries next request context ");
            serial::write(context != nullptr ? context : "(null)");
            serial::write(" depth ");
            serial::write_hex(pump_stats.durable_queue_depth);
            serial::write(" high_water ");
            serial::write_hex(pump_stats.durable_queue_high_water);
            serial::write("\n");
        }
        return;
    }

    if (pump_stats.durable_queue_depth != 0) {
        serial::write("invariant failure HTTP durable queue not empty context ");
        serial::write(context != nullptr ? context : "(null)");
        serial::write(" depth ");
        serial::write_hex(pump_stats.durable_queue_depth);
        serial::write(" high_water ");
        serial::write_hex(pump_stats.durable_queue_high_water);
        serial::write(" pending_http_requests ");
        serial::write_hex(pending_http_requests);
        serial::write("\n");
    }
}

void log_completed_http_summary(const char* context) {
    check_completed_http_invariants(context);
    task_pump::log_summary();
    virtio_net::log_cleanup_summary(context);
    stack_observability::log_report("eventport-finish-after");
}

void wait_for_task_event(task_pump::WaitReason reason, bool pump_serial) {
    const task_pump::TaskId task = task_pump::create_task();
    if (task == task_pump::INVALID_TASK_ID || !task_pump::wait(task, reason)) {
        serial::write("task-pump HTTP wait setup failed\n");
        return;
    }

    while (!task_pump::runnable(task)) {
        kernel_progress_once();
        if (pump_serial) {
            pump_serial_ingress();
        }
        if (!task_pump::runnable(task)) {
            asm volatile("sti; pause" ::: "memory");
        }
    }

    task_pump::Event event{};
    task_pump::take_event(task, &event);
    task_pump::finish(task);
}

const char* ingress_source_name(http::HttpIngressSource source) {
    switch (source) {
    case http::HttpIngressSource::Serial:
        return "serial";
    case http::HttpIngressSource::Network:
        return "network";
    case http::HttpIngressSource::Synthetic:
        return "synthetic";
    }
    return "unknown";
}

moonshot::HttpRequestView view_from_request(const http_parse::ParsedRequest& parsed) {
    return moonshot::HttpRequestView{
        .method = moonshot::ByteSpan::from(reinterpret_cast<const uint8_t*>(parsed.method.data), parsed.method.size),
        .scheme = moonshot::ByteSpan::from(reinterpret_cast<const uint8_t*>(parsed.scheme.data), parsed.scheme.size),
        .host = moonshot::ByteSpan::from(reinterpret_cast<const uint8_t*>(parsed.host.data), parsed.host.size),
        .path = moonshot::ByteSpan::from(reinterpret_cast<const uint8_t*>(parsed.path.data), parsed.path.size),
        .query = moonshot::ByteSpan::from(reinterpret_cast<const uint8_t*>(parsed.query.data), parsed.query.size),
    };
}

bool span_inside_request_storage(moonshot::ByteSpan span) {
    const uint64_t begin = reinterpret_cast<uint64_t>(span.data);
    const uint64_t base = request_object.user_mapping_base;
    if (span.size == 0) {
        return begin >= base && begin <= base + request_object.mapping_size;
    }
    if (begin < base) {
        return false;
    }
    if (span.size > UINT64_MAX - begin) {
        return false;
    }
    return begin + span.size <= base + request_object.mapping_size;
}

bool request_view_inside_storage(moonshot::HttpRequestView view) {
    return span_inside_request_storage(view.method)
        && span_inside_request_storage(view.scheme)
        && span_inside_request_storage(view.host)
        && span_inside_request_storage(view.path)
        && span_inside_request_storage(view.query);
}

void clear_request_object() {
    request = http_parse::ParsedRequest{};
    request_object.view = {};
    request_object.active = false;
}

uint64_t allocate_event_id() {
    const uint64_t id = next_event_id++;
    if (next_event_id == 0) {
        next_event_id = 1;
    }
    return id;
}

bool ensure_request_mapping() {
    if (request_object.mapped) {
        return true;
    }

    request_object.physical_page = mm::alloc_page();
    mm::zero_page(request_object.physical_page);
    mm::map_page(
        request_object.user_mapping_base,
        request_object.physical_page,
        mm::PageFlags::user_data()
    );
    mm::mark_readonly(request_object.user_mapping_base, request_object.mapping_size);
    request_object.mapped = true;
    return true;
}

bool read_user_bytes(uint64_t ptr, uint64_t size) {
    return mm::user_range_readable(ptr, size);
}

void reset_response_state() {
    response_lifecycle.reset();
    http_response_buffer::reset(network_response, network_response_buffer, NETWORK_RESPONSE_BUFFER_SIZE);
}

bool response_cap_valid() {
    return response_lifecycle.response_cap_valid();
}

void log_lifecycle_violation(const char* message) {
    metrics::increment(metrics::Counter::LifecycleRejectsTotal);
    serial::write("HTTP lifecycle violation: ");
    serial::write(message);
    serial::write("\n");
}

void log_event_lifecycle_violation(const char* message) {
    metrics::increment(metrics::Counter::EventLifecycleRejectsTotal);
    log_lifecycle_violation(message);
}

void log_selector_violation(const char* capability, uint64_t selector) {
    metrics::increment(metrics::Counter::LifecycleRejectsTotal);
    serial::write("HTTP lifecycle violation: invalid ");
    serial::write(capability);
    serial::write(" selector ");
    serial::write_hex(selector);
    serial::write("\n");
}

bool enqueue_request_line(const char* line, uint64_t size) {
    if (request.valid) {
        metrics::increment(metrics::Counter::RequestStorageRejectsTotal);
        serial::write("HTTP request queue full; dropping request line\n");
        return false;
    }

    clear_request_object();
    invocation_accepted = false;
    active_event_id = 0;
    completed_event_id = 0;
    event_finish_pending = false;
    deferred_response_completion = http_lifecycle::DeferredResponseCompletion{};
    request_has_tcp_connection = false;
    request_tcp_connection_index = static_cast<size_t>(-1);
    reset_response_state();

    if (size + 1 > request_object.mapping_size) {
        metrics::increment(metrics::Counter::RequestStorageRejectsTotal);
        serial::write("HTTP request view storage overflow\n");
        return false;
    }

    if (!ensure_request_mapping()) {
        serial::write("HTTP request mapping setup failure\n");
        return false;
    }

    mm::mark_writable(request_object.user_mapping_base, request_object.mapping_size);
    auto* user_request_line = reinterpret_cast<char*>(request_object.user_mapping_base);
    for (uint64_t i = 0; i < size; ++i) {
        user_request_line[i] = line[i];
    }
    user_request_line[size] = '\0';
    mm::mark_readonly(request_object.user_mapping_base, request_object.mapping_size);

    request.valid = http_parse::parse_request_line(
        user_request_line,
        static_cast<size_t>(size),
        &request
    );
    if (!request.valid) {
        metrics::increment(metrics::Counter::HttpParseFailedTotal);
        request_object.view = {};
        return false;
    }

    request_object.view = view_from_request(request);
    if (!request_view_inside_storage(request_object.view)) {
        serial::write("HTTP request object contains out-of-storage view\n");
        clear_request_object();
        return false;
    }
    request_object.active = true;
    return request.valid;
}

bool append_network_response_header(moonshot::ByteSpan name, moonshot::ByteSpan value) {
    if (!request_has_tcp_connection || network_response.overflow) {
        return false;
    }
    return http_response_buffer::append_header(network_response, name, value);
}

bool append_network_response_body(const uint8_t* bytes, uint64_t size) {
    if (!request_has_tcp_connection || network_response.overflow) {
        return false;
    }
    return http_response_buffer::append_body(network_response, bytes, size);
}

bool finish_network_response() {
    if (!request_has_tcp_connection || network_response.overflow) {
        return !network_response.overflow;
    }
    if (!http_response_buffer::append_connection_close(network_response)) {
        return false;
    }
    return http_response_buffer::finish(network_response);
}

void log_network_response_finish() {
    serial::write("HTTP network response Content-Length ");
    if (network_response.overflow) {
        serial::write("overflow/rejected");
    } else if (network_response.content_length_state == http_response_buffer::ContentLengthState::Generated) {
        serial::write("generated");
    } else if (network_response.content_length_state == http_response_buffer::ContentLengthState::Preserved) {
        serial::write("preserved");
    } else {
        serial::write("absent");
    }
    serial::write(" body_len ");
    serial::write_hex(network_response.body_size);
    serial::write(" serialized_len ");
    serial::write_hex(network_response.size);
    serial::write("\n");
}

bool submit_complete_request_line(const uint8_t* bytes, uint64_t size, http::HttpIngressSource source) {
    const char* source_name = ingress_source_name(source);
    const http_ingress::SubmitValidation validation =
        http_ingress::validate_request_line_submission(bytes, size, invocation_accepted, request.valid);

    if (validation.result == http_ingress::SubmitResult::Empty) {
        metrics::increment(metrics::Counter::RequestStorageRejectsTotal);
        serial::write("HTTP ");
        serial::write(source_name);
        serial::write(" ingress rejected empty request line\n");
        return false;
    }

    if (validation.result == http_ingress::SubmitResult::Oversized) {
        metrics::increment(metrics::Counter::RequestStorageRejectsTotal);
        serial::write("HTTP ");
        serial::write(source_name);
        serial::write(" ingress rejected oversized request line\n");
        return false;
    }

    if (validation.result == http_ingress::SubmitResult::NonAscii) {
        metrics::increment(metrics::Counter::RequestStorageRejectsTotal);
        serial::write("HTTP ");
        serial::write(source_name);
        serial::write(" ingress rejected non-ASCII request line\n");
        return false;
    }

    if (validation.result == http_ingress::SubmitResult::ActiveInvocation) {
        metrics::increment(metrics::Counter::RequestStorageRejectsTotal);
        serial::write("HTTP ");
        serial::write(source_name);
        serial::write(" ingress dropped request line; invocation active\n");
        return false;
    }

    if (validation.result == http_ingress::SubmitResult::PendingFull) {
        metrics::increment(metrics::Counter::RequestStorageRejectsTotal);
        serial::write("HTTP ");
        serial::write(source_name);
        serial::write(" ingress dropped request line; pending slot full\n");
        return false;
    }

    serial::write("HTTP ");
    serial::write(source_name);
    serial::write(" ingress request line: ");
    serial::write(reinterpret_cast<const char*>(bytes), static_cast<size_t>(validation.trimmed_size));
    serial::write("\n");

    if (!enqueue_request_line(reinterpret_cast<const char*>(bytes), validation.trimmed_size)) {
        serial::write("HTTP ");
        serial::write(source_name);
        serial::write(" ingress parse error\n");
        return false;
    }

    serial::write("HTTP ");
    serial::write(source_name);
    serial::write(" ingress accepted; queued HTTP request event\n");
    metrics::increment(metrics::Counter::HttpIngressAcceptedTotal);
    task_pump::publish(task_pump::Event{
        .kind = task_pump::EventKind::HttpRequest,
        .arg0 = static_cast<uint64_t>(source),
        .arg1 = validation.trimmed_size,
    }, task_pump::EventDelivery::Durable);
    return true;
}

void report_serial_overflow_if_needed() {
    const uint32_t dropped = serial::dropped_input_bytes();
    if (dropped == last_reported_input_dropped) {
        return;
    }

    serial::write("serial input overflow; dropped bytes total ");
    serial::write_hex(dropped);
    serial::write("\n");
    last_reported_input_dropped = dropped;
}

void complete_line() {
    if (line_discarding) {
        serial::write("request line too long; discarded\n");
        line_discarding = false;
        line_size = 0;
        return;
    }
    if (line_size == 0) {
        return;
    }

    submit_complete_request_line(
        reinterpret_cast<const uint8_t*>(line_buffer),
        line_size,
        http::HttpIngressSource::Serial
    );
    line_size = 0;
}

void process_serial_byte(char c) {
    if (saw_carriage_return) {
        saw_carriage_return = false;
        if (c == '\n') {
            return;
        }
    }

    if (c == '\r' || c == '\n') {
        saw_carriage_return = c == '\r';
        complete_line();
        return;
    }

    if (c == '\b' || c == 0x7f) {
        if (!line_discarding && line_size > 0) {
            --line_size;
        }
        return;
    }

    if (!http_parse::is_printable_ascii(c)) {
        return;
    }

    if (line_discarding) {
        return;
    }

    if (line_size + 1 >= http_ingress::REQUEST_LINE_BUFFER_SIZE) {
        serial::write("request line too long; discarding until newline\n");
        line_discarding = true;
        line_size = 0;
        return;
    }

    line_buffer[line_size++] = c;
}

void pump_serial_ingress() {
    report_serial_overflow_if_needed();

    char c = 0;
    while (!request.valid && serial::read_received_char(&c)) {
        process_serial_byte(c);
    }
}

void wait_for_queued_request() {
    serial::write("waiting for HTTP request event\n");
    while (!request.valid) {
        wait_for_task_event(task_pump::WaitReason::HttpRequest, true);
    }
}

void wait_for_pending_event_finish() {
    serial::write("HTTP response deferred; waiting for event finish completion\n");
    while (event_finish_pending) {
        wait_for_task_event(task_pump::WaitReason::EventPortFinish, false);
    }
    serial::write("HTTP deferred event finish observed; resuming wait\n");
}

uint64_t handle_event_wait(uint64_t arg0) {
    if (invocation_accepted) {
        log_event_lifecycle_violation("event wait while previous event is active");
        return moonshot::ERR_NO_MORE;
    }

    if (event_finish_pending) {
        wait_for_pending_event_finish();
    }

    wait_for_queued_request();

    if (!mm::user_range_writable(arg0, sizeof(moonshot::EventInvocation))) {
        log_event_lifecycle_violation("event wait with unwritable invocation pointer");
        return moonshot::ERR_INVALID;
    }

    auto* invocation = reinterpret_cast<moonshot::EventInvocation*>(arg0);
    invocation->abi_version = moonshot::ABI_VERSION;
    if (!request_object.active) {
        log_event_lifecycle_violation("request object missing or inactive at event wait");
        return moonshot::ERR_INVALID;
    }
    active_event_id = allocate_event_id();
    invocation->event_id = active_event_id;
    invocation->kind = moonshot::EventKind::HttpRequest;
    invocation->event = moonshot::CAP_HTTP_EVENT;

    invocation_accepted = true;
    response_lifecycle.begin_invocation();
    metrics::increment(metrics::Counter::InvocationsAcceptedTotal);
    metrics::increment(metrics::Counter::EventWaitTotal);
    metrics::increment(metrics::Counter::EventsDeliveredTotal);

    stack_observability::log_report("eventport-delivery-before");
    serial::write("EventPort delivered HTTP request event\n");
    stack_observability::log_report("eventport-delivery-after");
    return moonshot::OK;
}

uint64_t handle_event_finish(uint64_t event_id) {
    stack_observability::log_report("eventport-finish-before");
    if (invocation_accepted) {
        log_event_lifecycle_violation("event finish before response finish");
        stack_observability::log_report("eventport-finish-after");
        return moonshot::ERR_INVALID;
    }

    if (!event_finish_pending || event_id != completed_event_id) {
        log_event_lifecycle_violation("event finish for stale or unknown event");
        stack_observability::log_report("eventport-finish-after");
        return moonshot::ERR_INVALID;
    }

    const http_lifecycle::EventFinishResult finish_result =
        http_lifecycle::request_event_finish(deferred_response_completion, event_id);
    if (finish_result == http_lifecycle::EventFinishResult::Rejected) {
        log_event_lifecycle_violation("event finish for deferred response already requested");
        stack_observability::log_report("eventport-finish-after");
        return moonshot::ERR_INVALID;
    }
    if (finish_result == http_lifecycle::EventFinishResult::DeferredUntilTxComplete) {
        serial::write("EventPort finish deferred until HTTP response TX complete\n");
        stack_observability::log_report("eventport-finish-after");
        return moonshot::OK;
    }

    event_finish_pending = false;
    completed_event_id = 0;
    serial::write("EventPort finished HTTP request event\n");
    log_completed_http_summary("eventport-finish");
    return moonshot::OK;
}

uint64_t handle_event_port(uint64_t selector, uint64_t arg0) {
    switch (static_cast<moonshot::EventPortOp>(selector)) {
    case moonshot::EventPortOp::Wait:
        return handle_event_wait(arg0);
    case moonshot::EventPortOp::Finish:
        return handle_event_finish(arg0);
    }

    log_selector_violation("event port", selector);
    return moonshot::ERR_INVALID;
}

uint64_t handle_http_event(uint64_t selector, uint64_t arg0) {
    if (static_cast<moonshot::HttpEventOp>(selector) != moonshot::HttpEventOp::Read) {
        log_selector_violation("HTTP event", selector);
        return moonshot::ERR_INVALID;
    }

    if (!request_object.active || !invocation_accepted || active_event_id == 0) {
        log_event_lifecycle_violation("stale or inactive HTTP event capability used");
        return moonshot::ERR_INVALID;
    }

    if (!mm::user_range_writable(arg0, sizeof(moonshot::HttpRequestEvent))) {
        log_event_lifecycle_violation("HTTP event read with unwritable event pointer");
        return moonshot::ERR_INVALID;
    }

    auto* event = reinterpret_cast<moonshot::HttpRequestEvent*>(arg0);
    event->abi_version = moonshot::ABI_VERSION;
    event->request = moonshot::CAP_HTTP_REQUEST;
    event->request_view = request_object.view;
    event->response = moonshot::CAP_HTTP_RESPONSE;
    metrics::increment(metrics::Counter::HttpEventsDeliveredTotal);
    return moonshot::OK;
}

void write_status(uint64_t status) {
    serial::write("HTTP/1.1 ");
    if (status == 200) {
        serial::write("200 OK\n");
    } else {
        serial::write_hex(status);
        serial::write(" Unknown\n");
    }
    if (request_has_tcp_connection && !http_response_buffer::append_status(network_response, status)) {
        serial::write("HTTP network response status append overflow/rejected\n");
    }
}

void write_header_body_separator_if_needed(http_lifecycle::ResponseState previous_state) {
    if (previous_state == http_lifecycle::ResponseState::HeadersOpen) {
        serial::write("\n");
    }
}

uint64_t handle_response(uint64_t selector, uint64_t arg0, uint64_t arg1) {
    if (!response_cap_valid()) {
        if (response_lifecycle.state() == http_lifecycle::ResponseState::Finished) {
            log_lifecycle_violation("response operation after finish");
        } else {
            log_lifecycle_violation("response operation without active invocation");
        }
        return moonshot::ERR_INVALID;
    }

    switch (static_cast<moonshot::HttpResponseOp>(selector)) {
    case moonshot::HttpResponseOp::SetStatus:
        if (!response_lifecycle.set_status()) {
            if (response_lifecycle.state() != http_lifecycle::ResponseState::HeadersOpen) {
                log_lifecycle_violation("set status after body write");
            } else {
                log_lifecycle_violation("set status more than once");
            }
            return moonshot::ERR_INVALID;
        }
        write_status(arg0);
        return moonshot::OK;
    case moonshot::HttpResponseOp::AddHeader: {
        if (!response_lifecycle.add_header()) {
            if (response_lifecycle.state() != http_lifecycle::ResponseState::HeadersOpen) {
                log_lifecycle_violation("add header after body write");
            } else {
                log_lifecycle_violation("add header before status");
            }
            return moonshot::ERR_INVALID;
        }
        if (!read_user_bytes(arg0, sizeof(moonshot::HeaderArgs))) {
            log_lifecycle_violation("add header with unreadable header args");
            return moonshot::ERR_INVALID;
        }
        auto* args = reinterpret_cast<const moonshot::HeaderArgs*>(arg0);
        if (!read_user_bytes(reinterpret_cast<uint64_t>(args->name.data), args->name.size)) {
            log_lifecycle_violation("add header with unreadable name");
            return moonshot::ERR_INVALID;
        }
        if (!read_user_bytes(reinterpret_cast<uint64_t>(args->value.data), args->value.size)) {
            log_lifecycle_violation("add header with unreadable value");
            return moonshot::ERR_INVALID;
        }
        serial::write(reinterpret_cast<const char*>(args->name.data), args->name.size);
        serial::write(": ");
        serial::write(reinterpret_cast<const char*>(args->value.data), args->value.size);
        serial::write("\n");
        append_network_response_header(args->name, args->value);
        return moonshot::OK;
    }
    case moonshot::HttpResponseOp::Write:
        if (!response_lifecycle.status_set()) {
            log_lifecycle_violation("write before status");
            return moonshot::ERR_INVALID;
        }
        if (!read_user_bytes(arg0, arg1)) {
            log_lifecycle_violation("write with unreadable body bytes");
            return moonshot::ERR_INVALID;
        }
        {
            const auto previous_state = response_lifecycle.state();
            if (!response_lifecycle.write()) {
                log_lifecycle_violation("write rejected by response lifecycle");
                return moonshot::ERR_INVALID;
            }
            write_header_body_separator_if_needed(previous_state);
        }
        serial::write(reinterpret_cast<const char*>(arg0), static_cast<size_t>(arg1));
        append_network_response_body(reinterpret_cast<const uint8_t*>(arg0), arg1);
        return arg1;
    case moonshot::HttpResponseOp::Writev: {
        metrics::increment(metrics::Counter::WritevCallsTotal);
        if (!response_lifecycle.status_set()) {
            log_lifecycle_violation("writev before status");
            return moonshot::ERR_INVALID;
        }

        if (arg1 == 0) {
            return moonshot::OK;
        }
        if (arg1 > moonshot::HTTP_RESPONSE_MAX_WRITEV) {
            log_lifecycle_violation("writev span count too large");
            return moonshot::ERR_INVALID;
        }

        uint64_t vector_size = 0;
        if (!http_lifecycle::checked_span_array_size(arg1, &vector_size)) {
            log_lifecycle_violation("writev span array size overflow");
            return moonshot::ERR_INVALID;
        }
        if (!read_user_bytes(arg0, vector_size)) {
            log_lifecycle_violation("writev with unreadable span array");
            return moonshot::ERR_INVALID;
        }

        auto* user_spans = reinterpret_cast<const moonshot::ByteSpan*>(arg0);
        moonshot::ByteSpan spans[moonshot::HTTP_RESPONSE_MAX_WRITEV]{};
        for (uint64_t i = 0; i < arg1; ++i) {
            spans[i] = user_spans[i];
        }

        uint64_t total = 0;
        for (uint64_t i = 0; i < arg1; ++i) {
            const moonshot::ByteSpan span = spans[i];
            const uint64_t data = reinterpret_cast<uint64_t>(span.data);
            if (!read_user_bytes(data, span.size)) {
                log_lifecycle_violation("writev with unreadable span bytes");
                return moonshot::ERR_INVALID;
            }
            if (span.size > UINT64_MAX - total) {
                log_lifecycle_violation("writev byte count overflow");
                return moonshot::ERR_INVALID;
            }
            total += span.size;
        }

        {
            const auto previous_state = response_lifecycle.state();
            if (!response_lifecycle.writev(spans, arg1, &total)) {
                log_lifecycle_violation("writev rejected by response lifecycle");
                return moonshot::ERR_INVALID;
            }
            write_header_body_separator_if_needed(previous_state);
        }
        for (uint64_t i = 0; i < arg1; ++i) {
            const moonshot::ByteSpan span = spans[i];
            serial::write(reinterpret_cast<const char*>(span.data), span.size);
            append_network_response_body(span.data, span.size);
        }
        return total;
    }
    case moonshot::HttpResponseOp::Finish:
        if (!response_lifecycle.finish()) {
            log_lifecycle_violation("finish before status");
            return moonshot::ERR_INVALID;
        }
        const uint64_t finished_event_id = active_event_id;
        const size_t finished_connection_index = request_tcp_connection_index;
        if (request_has_tcp_connection) {
            finish_network_response();
            log_network_response_finish();
            if (network_response.overflow) {
                serial::write("HTTP network response too large; not sending TCP response\n");
            } else {
                const virtio_net::TransmitResult sent = virtio_net::send_tcp_http_response(
                    request_tcp_connection_index,
                    network_response.data,
                    network_response.size
                );
                if (sent == virtio_net::TransmitResult::Submitted) {
                    serial::write("HTTP network response TCP send submitted\n");
                } else if (sent == virtio_net::TransmitResult::Deferred) {
                    http_lifecycle::begin_deferred_response_completion(
                        deferred_response_completion,
                        finished_event_id,
                        finished_connection_index
                    );
                    serial::write("HTTP network response TCP send deferred\n");
                    serial::write("HTTP response deferred; event remains pending\n");
                } else {
                    serial::write("HTTP network response TCP send failed\n");
                }
            }
        }
        clear_request_object();
        invocation_accepted = false;
        event_finish_pending = true;
        completed_event_id = active_event_id;
        active_event_id = 0;
        request_has_tcp_connection = false;
        request_tcp_connection_index = static_cast<size_t>(-1);
        metrics::increment(metrics::Counter::ResponsesFinishedTotal);
        serial::write("HTTP response finished; event awaiting finish\n");
        return moonshot::OK;
    }

    log_selector_violation("response", selector);
    return moonshot::ERR_INVALID;
}

uint64_t handle_request(uint64_t selector) {
    if (!request_object.active || !invocation_accepted) {
        log_lifecycle_violation("stale or inactive request capability used");
        return moonshot::ERR_INVALID;
    }

    log_selector_violation("request", selector);
    return moonshot::ERR_INVALID;
}

} // namespace

namespace http {

bool prepare_request_line(const char* line, uint64_t size) {
    return submit_request_line(
        reinterpret_cast<const uint8_t*>(line),
        size,
        HttpIngressSource::Synthetic
    );
}

bool submit_request_line(const uint8_t* bytes, uint64_t size, HttpIngressSource source) {
    return submit_complete_request_line(bytes, size, source);
}

bool submit_tcp_request_line(const uint8_t* bytes, uint64_t size, size_t connection_index) {
    const bool submitted = submit_complete_request_line(bytes, size, HttpIngressSource::Network);
    if (!submitted) {
        return false;
    }
    request_has_tcp_connection = true;
    request_tcp_connection_index = connection_index;
    serial::write("HTTP network request associated with TCP conn ");
    serial::write_hex(connection_index);
    serial::write("\n");
    return true;
}

void network_response_tx_completed(size_t connection_index) {
    const uint64_t deferred_event_id = deferred_response_completion.event_id;
    const http_lifecycle::DeferredTxCompleteResult completed =
        http_lifecycle::complete_deferred_response_tx(deferred_response_completion, connection_index);
    if (completed == http_lifecycle::DeferredTxCompleteResult::NoMatch) {
        return;
    }

    if (completed == http_lifecycle::DeferredTxCompleteResult::FinishedEvent) {
        stack_observability::log_report("eventport-finish-before");
        event_finish_pending = false;
        completed_event_id = 0;
        task_pump::publish(task_pump::Event{
            .kind = task_pump::EventKind::EventPortFinish,
            .arg0 = deferred_event_id,
            .arg1 = connection_index,
        }, task_pump::EventDelivery::Durable);
        serial::write("HTTP deferred response TX completed; finishing event\n");
        serial::write("EventPort finished HTTP request event\n");
        log_completed_http_summary("network-tx-complete");
        return;
    }

    task_pump::publish(task_pump::Event{
        .kind = task_pump::EventKind::VirtioTxComplete,
        .arg0 = connection_index,
        .arg1 = 0,
    }, task_pump::EventDelivery::DropIfNoWaiter);
    serial::write("HTTP deferred response TX completed; event awaiting finish\n");
}

void init_synthetic_request() {
    const bool ok = prepare_request_line(REQUEST_LINE, sizeof(REQUEST_LINE) - 1);

    serial::write("synthetic HTTP request: ");
    serial::write(REQUEST_LINE);
    serial::write("\n");
    if (!ok) {
        serial::write("synthetic HTTP request failed to parse\n");
    }
}

uint64_t cap_invoke(
    moonshot::Capability capability,
    uint64_t selector,
    uint64_t arg0,
    uint64_t arg1,
    uint64_t
) {
    if (capability == moonshot::CAP_EVENT_PORT) {
        return handle_event_port(selector, arg0);
    }
    if (capability == moonshot::CAP_HTTP_EVENT) {
        return handle_http_event(selector, arg0);
    }
    if (capability == moonshot::CAP_HTTP_RESPONSE) {
        return handle_response(selector, arg0, arg1);
    }
    if (capability == moonshot::CAP_HTTP_REQUEST) {
        return handle_request(selector);
    }
    if (capability == moonshot::CAP_LOG) {
        if (selector != 1 || !read_user_bytes(arg0, arg1)) return moonshot::ERR_INVALID;
        serial::write(reinterpret_cast<const char*>(arg0), static_cast<size_t>(arg1));
        return arg1;
    }
    if (capability == moonshot::CAP_DELAY_SERVICE) {
        return delay_service::cap_invoke(capability, selector, arg0);
    }

    serial::write("HTTP lifecycle violation: unknown capability ");
    serial::write_hex(capability);
    serial::write("\n");
    return ERROR;
}

} // namespace http
