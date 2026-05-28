#include "moonshot_abi.hpp"

namespace {

uint64_t abi_call(uint64_t number, uint64_t arg0 = 0, uint64_t arg1 = 0) {
    uint64_t result;
    asm volatile(
        "int $0x80"
        : "=a"(result)
        : "a"(number), "D"(arg0), "S"(arg1)
        : "rcx", "r11", "memory"
    );
    return result;
}

void serial_write(moonshot::ByteSpan bytes) {
    abi_call(
        moonshot::ABI_SERIAL_WRITE,
        reinterpret_cast<uint64_t>(bytes.data),
        bytes.size
    );
}

[[noreturn]] void exit(uint64_t code) {
    abi_call(moonshot::ABI_EXIT, code);
    for (;;) {
        asm volatile("hlt");
    }
}

} // namespace

extern "C" void _start() {
    const char msg[] = "hello from hello.elf\n";
    serial_write(moonshot::ByteSpan::from(msg, sizeof(msg) - 1));

#ifdef MOONSHOT_TEST_BAD_KERNEL_ACCESS
    volatile uint64_t value = *reinterpret_cast<volatile uint64_t*>(0xffffffff80000000ULL);
    (void)value;
#endif

    exit(0);
}
