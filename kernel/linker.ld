ENTRY(kmain)

SECTIONS
{
    . = 0xffffffff80000000;
    __kernel_start = .;

    .limine_requests_start : { KEEP(*(.limine_requests_start)) }
    .limine_requests : { KEEP(*(.limine_requests)) }
    .limine_requests_end : { KEEP(*(.limine_requests_end)) }

    .text : ALIGN(4K) { *(.text .text.*) }
    .rodata : ALIGN(4K) { *(.rodata .rodata.*) }
    .data : ALIGN(4K) { *(.data .data.*) }
    .bss : ALIGN(4K) { *(COMMON) *(.bss .bss.*) }

    __kernel_end = .;
}
