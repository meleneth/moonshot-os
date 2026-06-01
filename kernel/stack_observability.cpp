#include "stack_observability.hpp"

#include "serial.hpp"

namespace stack_observability {

namespace {

uint8_t* tracked_base = nullptr;
size_t tracked_size = 0;
size_t tracked_warning_threshold = LOW_STACK_WARNING_BYTES;

uintptr_t current_stack_pointer() {
    uintptr_t value = 0;
    asm volatile("mov %%rsp, %0" : "=r"(value));
    return value;
}

void write_field(const char* name, unsigned long long value) {
    serial::write(" ");
    serial::write(name);
    serial::write(" ");
    serial::write_hex(value);
}

} // namespace

void init(uint8_t* base, size_t size, size_t warning_threshold) {
    tracked_base = base;
    tracked_size = size;
    tracked_warning_threshold = warning_threshold;
    fill_watermark(tracked_base, tracked_size);

    serial::write("kernel stack observability init base ");
    serial::write_hex(reinterpret_cast<uint64_t>(tracked_base));
    serial::write(" top ");
    serial::write_hex(reinterpret_cast<uint64_t>(tracked_base + tracked_size));
    serial::write(" size ");
    serial::write_hex(tracked_size);
    serial::write(" warning_free_below ");
    serial::write_hex(tracked_warning_threshold);
    serial::write("\n");
}

StackReport report() {
    const size_t watermark_free = measure_watermark_free(tracked_base, tracked_size);
    return make_stack_report(
        reinterpret_cast<uintptr_t>(tracked_base),
        tracked_size,
        current_stack_pointer(),
        tracked_warning_threshold,
        watermark_free
    );
}

void log_report(const char* label) {
    const StackReport current = report();
    serial::write("kernel stack ");
    serial::write(label != nullptr ? label : "(null)");
    write_field("base", current.base);
    write_field("top", current.top);
    write_field("rsp", current.current_sp);
    write_field("size", current.size);
    write_field("current_used", current.current_used);
    write_field("current_free", current.current_free);
    write_field("watermark_used", current.watermark_used);
    write_field("watermark_free", current.watermark_free);
    serial::write(" in_tracked_stack ");
    serial::write(current.current_sp_within_stack ? "yes" : "no");
    serial::write("\n");
    if (current.low_stack) {
        serial::write("kernel stack LOW warning label ");
        serial::write(label != nullptr ? label : "(null)");
        serial::write(" free ");
        serial::write_hex(current.current_sp_within_stack ? current.current_free : current.watermark_free);
        serial::write(" threshold ");
        serial::write_hex(tracked_warning_threshold);
        serial::write("\n");
    }
}

} // namespace stack_observability
