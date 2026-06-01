#include "arch/x86_64.hpp"
#include "panic.hpp"
#include "serial.hpp"
#include "stack_observability.hpp"
#include "task_pump.hpp"
#include "virtio_net.hpp"

[[noreturn]] void panic(const char* message) {
    serial::write("\n*** KERNEL PANIC ***\n");
    serial::write(message);
    serial::write("\n");
    stack_observability::log_report("panic");
    task_pump::log_summary();
    virtio_net::log_cleanup_summary("panic");
    arch::x86_64::halt_forever();
}
