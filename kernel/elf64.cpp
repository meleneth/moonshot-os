#include "elf64.hpp"
#include "panic.hpp"
#include "serial.hpp"
#include <stddef.h>
#include <stdint.h>

namespace {
constexpr uint32_t PT_LOAD = 1;

struct Elf64_Ehdr {
    unsigned char e_ident[16];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint64_t e_entry;
    uint64_t e_phoff;
    uint64_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint16_t e_shentsize;
    uint16_t e_shnum;
    uint16_t e_shstrndx;
};

struct Elf64_Phdr {
    uint32_t p_type;
    uint32_t p_flags;
    uint64_t p_offset;
    uint64_t p_vaddr;
    uint64_t p_paddr;
    uint64_t p_filesz;
    uint64_t p_memsz;
    uint64_t p_align;
};

void* memset_local(void* dest, int value, size_t n) {
    auto* d = static_cast<unsigned char*>(dest);
    while (n--) *d++ = static_cast<unsigned char>(value);
    return dest;
}

void* memcpy_local(void* dest, const void* src, size_t n) {
    auto* d = static_cast<unsigned char*>(dest);
    auto* s = static_cast<const unsigned char*>(src);
    while (n--) *d++ = *s++;
    return dest;
}
}

namespace elf64 {
EntryPoint load_executable(const void* image, size_t size) {
    if (size < sizeof(Elf64_Ehdr)) panic("ELF image too small");

    auto* ehdr = static_cast<const Elf64_Ehdr*>(image);
    if (ehdr->e_ident[0] != 0x7f || ehdr->e_ident[1] != 'E' || ehdr->e_ident[2] != 'L' || ehdr->e_ident[3] != 'F') {
        panic("bad ELF magic");
    }
    if (ehdr->e_ident[4] != 2) panic("ELF is not 64-bit");
    if (ehdr->e_ident[5] != 1) panic("ELF is not little-endian");
    if (ehdr->e_machine != 0x3e) panic("ELF is not x86_64");
    if (ehdr->e_phoff + (static_cast<uint64_t>(ehdr->e_phentsize) * ehdr->e_phnum) > size) {
        panic("ELF program headers outside image");
    }

    auto* bytes = static_cast<const unsigned char*>(image);
    for (uint16_t i = 0; i < ehdr->e_phnum; ++i) {
        auto* phdr = reinterpret_cast<const Elf64_Phdr*>(bytes + ehdr->e_phoff + i * ehdr->e_phentsize);
        if (phdr->p_type != PT_LOAD) continue;
        if (phdr->p_offset + phdr->p_filesz > size) panic("ELF segment outside image");

        serial::write("loading segment at ");
        serial::write_hex(phdr->p_vaddr);
        serial::write("\n");

        auto* dest = reinterpret_cast<void*>(phdr->p_vaddr);
        memcpy_local(dest, bytes + phdr->p_offset, static_cast<size_t>(phdr->p_filesz));
        if (phdr->p_memsz > phdr->p_filesz) {
            memset_local(reinterpret_cast<unsigned char*>(dest) + phdr->p_filesz, 0,
                         static_cast<size_t>(phdr->p_memsz - phdr->p_filesz));
        }
    }

    return reinterpret_cast<EntryPoint>(ehdr->e_entry);
}
}
