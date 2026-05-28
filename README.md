# Moonshot OS Skeleton

A deliberately tiny x86_64 freestanding C++ OS wedge:

- boots with Limine under QEMU
- prints to serial
- receives `hello.elf` as a Limine module
- parses enough ELF64 to find `PT_LOAD` segments
- jumps to the user executable entry point

This is not yet a capability OS. It is the first steel tooth: boot, load, jump.

## Expected tools

On Debian-ish hosts:

```bash
sudo apt install build-essential clang lld xorriso qemu-system-x86 mtools git
```

You also need Limine checked out into `third_party/limine`:

```bash
git clone https://github.com/limine-bootloader/limine.git third_party/limine
make -C third_party/limine
cp third_party/limine/limine.h kernel/limine.h
```

## Build and run

```bash
make iso
make run
```

Serial output is wired to stdio.

## Shape

```text
kernel/       freestanding C++ kernel
user/         freestanding ELF module loaded by the kernel
iso_root/     ISO staging tree
third_party/  Limine checkout goes here
```

## Big warning

The user program is currently loaded and entered in the most toy possible way. No isolation, no real process model, no syscalls, no page-permission discipline. That is intentional. First boot. Then dignity.
