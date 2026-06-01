#include "arch/x86_64.hpp"
#include "delay_service.hpp"
#include "http.hpp"
#include "mm/paging.hpp"
#include "moonshot_abi.hpp"
#include "serial.hpp"

extern "C" void isr_page_fault();
extern "C" void isr_general_protection();
extern "C" void isr_int80();
extern "C" void isr_irq0();
extern "C" void isr_irq4();

extern "C" {
uint64_t moonshot_user_return_rsp = 0;
uint64_t moonshot_user_return_rip = 0;
uint64_t moonshot_user_exit_code = 0;
uint8_t moonshot_user_exit_requested = 0;
}

namespace arch::x86_64 {

namespace {

constexpr uint16_t KERNEL_CODE = 0x08;
constexpr uint16_t KERNEL_DATA = 0x10;
constexpr uint16_t USER_CODE = 0x18 | 3;
constexpr uint16_t USER_DATA = 0x20 | 3;
constexpr uint16_t TSS_SELECTOR = 0x28;
constexpr uint8_t PIC_VECTOR_BASE = 0x20;
constexpr uint8_t IRQ_TIMER = 0;
constexpr uint8_t IRQ_COM1 = 4;

struct [[gnu::packed]] DescriptorTablePointer {
    uint16_t limit;
    uint64_t base;
};

struct [[gnu::packed]] Tss {
    uint32_t reserved0;
    uint64_t rsp0;
    uint64_t rsp1;
    uint64_t rsp2;
    uint64_t reserved1;
    uint64_t ist1;
    uint64_t ist2;
    uint64_t ist3;
    uint64_t ist4;
    uint64_t ist5;
    uint64_t ist6;
    uint64_t ist7;
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iomap_base;
};

struct [[gnu::packed]] IdtEntry {
    uint16_t offset_low;
    uint16_t selector;
    uint8_t ist;
    uint8_t type_attr;
    uint16_t offset_mid;
    uint32_t offset_high;
    uint32_t zero;
};

struct InterruptFrame {
    uint64_t rax;
    uint64_t rbx;
    uint64_t rcx;
    uint64_t rdx;
    uint64_t rsi;
    uint64_t rdi;
    uint64_t rbp;
    uint64_t r8;
    uint64_t r9;
    uint64_t r10;
    uint64_t r11;
    uint64_t r12;
    uint64_t r13;
    uint64_t r14;
    uint64_t r15;
    uint64_t vector;
    uint64_t error;
    uint64_t rip;
    uint64_t cs;
    uint64_t rflags;
    uint64_t rsp;
    uint64_t ss;
};

alignas(16) uint64_t gdt[7];
Tss tss{};
constexpr size_t KERNEL_TRANSITION_STACK_SIZE = 64 * 1024;
alignas(16) uint8_t kernel_transition_stack[KERNEL_TRANSITION_STACK_SIZE];
alignas(16) IdtEntry idt[256];

uint64_t make_tss_low(uint64_t base, uint32_t limit) {
    return (limit & 0xffffULL) |
           ((base & 0xffffffULL) << 16) |
           (0x89ULL << 40) |
           (((limit >> 16) & 0xfULL) << 48) |
           (((base >> 24) & 0xffULL) << 56);
}

void set_idt_gate(uint8_t vector, void (*handler)(), uint8_t dpl) {
    const uint64_t offset = reinterpret_cast<uint64_t>(handler);
    idt[vector] = IdtEntry{
        .offset_low = static_cast<uint16_t>(offset),
        .selector = KERNEL_CODE,
        .ist = 0,
        .type_attr = static_cast<uint8_t>(0x8e | (dpl << 5)),
        .offset_mid = static_cast<uint16_t>(offset >> 16),
        .offset_high = static_cast<uint32_t>(offset >> 32),
        .zero = 0,
    };
}

void remap_pic() {
    constexpr uint16_t PIC1_COMMAND = 0x20;
    constexpr uint16_t PIC1_DATA = 0x21;
    constexpr uint16_t PIC2_COMMAND = 0xa0;
    constexpr uint16_t PIC2_DATA = 0xa1;

    outb(PIC1_COMMAND, 0x11);
    outb(PIC2_COMMAND, 0x11);
    outb(PIC1_DATA, PIC_VECTOR_BASE);
    outb(PIC2_DATA, PIC_VECTOR_BASE + 8);
    outb(PIC1_DATA, 0x04);
    outb(PIC2_DATA, 0x02);
    outb(PIC1_DATA, 0x01);
    outb(PIC2_DATA, 0x01);
    outb(PIC1_DATA, 0xff);
    outb(PIC2_DATA, 0xff);
    serial::write("PIC remapped and masked\n");
}

void init_pit_100hz() {
    constexpr uint16_t PIT_COMMAND = 0x43;
    constexpr uint16_t PIT_CHANNEL0 = 0x40;
    constexpr uint16_t PIT_DIVISOR = 11932;

    outb(PIT_COMMAND, 0x36);
    outb(PIT_CHANNEL0, static_cast<uint8_t>(PIT_DIVISOR & 0xff));
    outb(PIT_CHANNEL0, static_cast<uint8_t>((PIT_DIVISOR >> 8) & 0xff));
    serial::write("PIT timer initialized at 100 Hz\n");
}

void send_pic_eoi(uint8_t irq) {
    if (irq >= 8) {
        outb(0xa0, 0x20);
    }
    outb(0x20, 0x20);
}

void print_fault_flag(const char* name, bool set) {
    serial::write(name);
    serial::write(set ? "yes" : "no");
    serial::write(" ");
}

[[noreturn]] void stop_after_fault() {
    serial::write("halting after fault\n");
    halt_forever();
}

} // namespace

uint64_t read_cr3() {
    uint64_t value;
    asm volatile("mov %%cr3, %0" : "=r"(value));
    return value;
}

uint64_t read_cr2() {
    uint64_t value;
    asm volatile("mov %%cr2, %0" : "=r"(value));
    return value;
}

void invlpg(void* addr) {
    asm volatile("invlpg (%0)" : : "r"(addr) : "memory");
}

uint8_t inb(uint16_t port) {
    uint8_t value;
    asm volatile("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

uint16_t inw(uint16_t port) {
    uint16_t value;
    asm volatile("inw %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

uint32_t inl(uint16_t port) {
    uint32_t value;
    asm volatile("inl %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

void outb(uint16_t port, uint8_t value) {
    asm volatile("outb %0, %1" : : "a"(value), "Nd"(port));
}

void outw(uint16_t port, uint16_t value) {
    asm volatile("outw %0, %1" : : "a"(value), "Nd"(port));
}

void outl(uint16_t port, uint32_t value) {
    asm volatile("outl %0, %1" : : "a"(value), "Nd"(port));
}

uint8_t* kernel_stack_base() {
    return kernel_transition_stack;
}

size_t kernel_stack_size() {
    return sizeof(kernel_transition_stack);
}

void init_cpu_tables() {
    gdt[0] = 0;
    gdt[1] = 0x00af9a000000ffffULL;
    gdt[2] = 0x00af92000000ffffULL;
    gdt[3] = 0x00affa000000ffffULL;
    gdt[4] = 0x00aff2000000ffffULL;

    tss.rsp0 = reinterpret_cast<uint64_t>(kernel_transition_stack + sizeof(kernel_transition_stack));
    tss.iomap_base = sizeof(Tss);

    const uint64_t tss_base = reinterpret_cast<uint64_t>(&tss);
    gdt[5] = make_tss_low(tss_base, sizeof(Tss) - 1);
    gdt[6] = tss_base >> 32;

    const DescriptorTablePointer gdtr{
        .limit = static_cast<uint16_t>(sizeof(gdt) - 1),
        .base = reinterpret_cast<uint64_t>(&gdt),
    };
    const uint16_t tss_selector = TSS_SELECTOR;

    asm volatile(
        "lgdt %[gdtr]\n"
        "pushq $%c[kcs]\n"
        "leaq 1f(%%rip), %%rax\n"
        "pushq %%rax\n"
        "lretq\n"
        "1:\n"
        "mov $%c[kds], %%ax\n"
        "mov %%ax, %%ds\n"
        "mov %%ax, %%es\n"
        "mov %%ax, %%ss\n"
        "mov %%ax, %%fs\n"
        "mov %%ax, %%gs\n"
        "ltr %[tss]\n"
        :
        : [gdtr] "m"(gdtr),
          [kcs] "i"(KERNEL_CODE),
          [kds] "i"(KERNEL_DATA),
          [tss] "m"(tss_selector)
        : "rax", "memory"
    );

    set_idt_gate(14, isr_page_fault, 0);
    set_idt_gate(13, isr_general_protection, 0);
    set_idt_gate(0x80, isr_int80, 3);
    set_idt_gate(PIC_VECTOR_BASE + IRQ_TIMER, isr_irq0, 0);
    set_idt_gate(PIC_VECTOR_BASE + IRQ_COM1, isr_irq4, 0);

    const DescriptorTablePointer idtr{
        .limit = static_cast<uint16_t>(sizeof(idt) - 1),
        .base = reinterpret_cast<uint64_t>(&idt),
    };
    asm volatile("lidt %0" : : "m"(idtr) : "memory");
    remap_pic();
    init_pit_100hz();
    serial::write("GDT/TSS/IDT ready\n");
}

void enable_irq(uint8_t irq) {
    const uint16_t port = irq < 8 ? 0x21 : 0xa1;
    const uint8_t line = irq < 8 ? irq : static_cast<uint8_t>(irq - 8);
    const uint8_t mask = arch::x86_64::inb(port);
    arch::x86_64::outb(port, static_cast<uint8_t>(mask & ~(1u << line)));
}

uint64_t enter_user(void (*entry)(), uint64_t stack_top, uint64_t arg0) {
    serial::write("entering ring 3\n");
    moonshot_user_exit_requested = 0;
    asm volatile(
        "pushq %%rbx\n"
        "pushq %%rbp\n"
        "pushq %%r12\n"
        "pushq %%r13\n"
        "pushq %%r14\n"
        "pushq %%r15\n"
        "movq %%rsp, moonshot_user_return_rsp(%%rip)\n"
        "leaq 1f(%%rip), %%rax\n"
        "movq %%rax, moonshot_user_return_rip(%%rip)\n"
        "cli\n"
        "movq %[arg0], %%rdi\n"
        "mov %w[uds], %%ax\n"
        "mov %%ax, %%ds\n"
        "mov %%ax, %%es\n"
        "pushq %[uds]\n"
        "pushq %[rsp]\n"
        "pushfq\n"
        "popq %%rax\n"
        "orq $0x200, %%rax\n"
        "pushq %%rax\n"
        "pushq %[ucs]\n"
        "pushq %[rip]\n"
        "iretq\n"
        "1:\n"
        "popq %%r15\n"
        "popq %%r14\n"
        "popq %%r13\n"
        "popq %%r12\n"
        "popq %%rbp\n"
        "popq %%rbx\n"
        :
        : [uds] "r"(static_cast<uint64_t>(USER_DATA)),
          [ucs] "r"(static_cast<uint64_t>(USER_CODE)),
          [rsp] "r"(stack_top),
          [rip] "r"(reinterpret_cast<uint64_t>(entry)),
          [arg0] "r"(arg0)
        : "rax", "rdi", "memory"
    );
    return moonshot_user_exit_code;
}

[[noreturn]] void halt_forever() {
    for (;;) {
        asm volatile("hlt");
    }
}

} // namespace arch::x86_64

namespace arch::x86_64 {

extern "C" void interrupt_dispatch(InterruptFrame* frame) {
    if (frame->vector == PIC_VECTOR_BASE + IRQ_TIMER) {
        delay_service::on_timer_tick();
        send_pic_eoi(IRQ_TIMER);
        return;
    }

    if (frame->vector == PIC_VECTOR_BASE + IRQ_COM1) {
        serial::handle_receive_interrupt();
        send_pic_eoi(IRQ_COM1);
        return;
    }

    if (frame->vector == 0x80) {
        if (frame->rax == moonshot::ABI_SERIAL_WRITE) {
            if (!mm::user_range_readable(frame->rdi, frame->rsi)) {
                serial::write("ABI_SERIAL_WRITE rejected invalid user buffer\n");
                frame->rax = UINT64_MAX;
                return;
            }
            serial::write(reinterpret_cast<const char*>(frame->rdi), static_cast<size_t>(frame->rsi));
            frame->rax = 0;
            return;
        }
        if (frame->rax == moonshot::ABI_EXIT) {
            serial::write("userspace exited via ABI with code ");
            serial::write_hex(frame->rdi);
            serial::write("\n");
            moonshot_user_exit_code = frame->rdi;
            moonshot_user_exit_requested = 1;
            return;
        }
        if (frame->rax == moonshot::ABI_CAP_INVOKE) {
            frame->rax = http::cap_invoke(frame->rdi, frame->rsi, frame->rdx, frame->rcx, frame->r8);
            return;
        }
        serial::write("unknown userspace ABI call ");
        serial::write_hex(frame->rax);
        serial::write("\n");
        frame->rax = UINT64_MAX;
        return;
    }

    serial::write("\n*** CPU FAULT ***\n");
    serial::write("vector ");
    serial::write_hex(frame->vector);
    serial::write(" rip ");
    serial::write_hex(frame->rip);
    serial::write(" error ");
    serial::write_hex(frame->error);
    serial::write("\n");

    if (frame->vector == 14) {
        serial::write("cr2 ");
        serial::write_hex(read_cr2());
        serial::write("\n");
        print_fault_flag("user=", (frame->error & (1ULL << 2)) != 0);
        print_fault_flag("present=", (frame->error & (1ULL << 0)) != 0);
        print_fault_flag("write=", (frame->error & (1ULL << 1)) != 0);
        print_fault_flag("instruction=", (frame->error & (1ULL << 4)) != 0);
        serial::write("\n");
    }

    stop_after_fault();
}

} // namespace arch::x86_64

extern "C" void isr_common();
extern "C" void isr_page_fault();
extern "C" void isr_general_protection();
extern "C" void isr_int80();
extern "C" void isr_irq4();

asm(
".global isr_common\n"
"isr_common:\n"
"    pushq %r15\n"
"    pushq %r14\n"
"    pushq %r13\n"
"    pushq %r12\n"
"    pushq %r11\n"
"    pushq %r10\n"
"    pushq %r9\n"
"    pushq %r8\n"
"    pushq %rbp\n"
"    pushq %rdi\n"
"    pushq %rsi\n"
"    pushq %rdx\n"
"    pushq %rcx\n"
"    pushq %rbx\n"
"    pushq %rax\n"
"    movq %rsp, %rdi\n"
"    call interrupt_dispatch\n"
"    cmpb $0, moonshot_user_exit_requested(%rip)\n"
"    jne 1f\n"
"    popq %rax\n"
"    popq %rbx\n"
"    popq %rcx\n"
"    popq %rdx\n"
"    popq %rsi\n"
"    popq %rdi\n"
"    popq %rbp\n"
"    popq %r8\n"
"    popq %r9\n"
"    popq %r10\n"
"    popq %r11\n"
"    popq %r12\n"
"    popq %r13\n"
"    popq %r14\n"
"    popq %r15\n"
"    addq $16, %rsp\n"
"    iretq\n"
"1:\n"
"    movq moonshot_user_return_rsp(%rip), %rsp\n"
"    movb $0, moonshot_user_exit_requested(%rip)\n"
"    jmp *moonshot_user_return_rip(%rip)\n"
".global isr_page_fault\n"
"isr_page_fault:\n"
"    pushq $14\n"
"    jmp isr_common\n"
".global isr_general_protection\n"
"isr_general_protection:\n"
"    pushq $13\n"
"    jmp isr_common\n"
".global isr_int80\n"
"isr_int80:\n"
"    pushq $0\n"
"    pushq $128\n"
"    jmp isr_common\n"
".global isr_irq0\n"
"isr_irq0:\n"
"    pushq $0\n"
"    pushq $32\n"
"    jmp isr_common\n"
".global isr_irq4\n"
"isr_irq4:\n"
"    pushq $0\n"
"    pushq $36\n"
"    jmp isr_common\n"
);
