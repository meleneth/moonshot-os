#include "moonshot_abi.hpp"
#include "moonshot_runtime.hpp"

extern "C" void _start() {
    moonshot::serial_write("hello from hello.elf\n");

#ifdef MOONSHOT_TEST_BAD_KERNEL_ACCESS
    volatile uint64_t value = *reinterpret_cast<volatile uint64_t*>(0xffffffff80000000ULL);
    (void)value;
#endif

    moonshot::exit(0);
}
