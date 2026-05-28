extern "C" void _start() {
    // No syscalls yet. This is just proof the kernel loaded and jumped here.
    volatile unsigned long long proof = 0xfeedfacecafebeefULL;
    (void)proof;
    for (;;) {
        asm volatile ("hlt");
    }
}
