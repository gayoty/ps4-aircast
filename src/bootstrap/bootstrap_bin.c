/* SPDX-License-Identifier: GPL-3.0-or-later
 * Adapted from ps4-payload-dev/elfldr bootstrap-bin.c
 * Copyright (C) 2025 John Törnblom
 *
 * Wraps ps4aircast-daemon.elf in a position-independent flat x86-64 binary (.bin)
 * so older GoldHEN BinLoader versions on port 9090 (which execute raw .bin payloads
 * from byte 0) can map, relocate, and run the PIE daemon ELF seamlessly. */

#include "daemon_elf_embed.h"

#define MAP_PRIVATE 0x0002
#define MAP_ANONYMOUS 0x1000
#define MAP_FAILED ((void *)-1)

#define PROT_READ 1
#define PROT_WRITE 2
#define PROT_EXEC 4

#define PAGE_SIZE 0x4000UL
#define ROUND_PG(x) (((x) + (PAGE_SIZE - 1UL)) & ~(PAGE_SIZE - 1UL))
#define TRUNC_PG(x) ((x) & ~(PAGE_SIZE - 1UL))

#define PT_LOAD 1u
#define R_X86_64_RELATIVE 8UL
#define SHT_RELA 4u

typedef struct {
  unsigned char e_ident[16];
  unsigned short e_type;
  unsigned short e_machine;
  unsigned int e_version;
  unsigned long e_entry;
  unsigned long e_phoff;
  unsigned long e_shoff;
  unsigned int e_flags;
  unsigned short e_ehsize;
  unsigned short e_phentsize;
  unsigned short e_phnum;
  unsigned short e_shentsize;
  unsigned short e_shnum;
  unsigned short e_shstrndx;
} Elf64_Ehdr;

typedef struct {
  unsigned int p_type;
  unsigned int p_flags;
  unsigned long p_offset;
  unsigned long p_vaddr;
  unsigned long p_paddr;
  unsigned long p_filesz;
  unsigned long p_memsz;
  unsigned long p_align;
} Elf64_Phdr;

typedef struct {
  unsigned int sh_name;
  unsigned int sh_type;
  unsigned long sh_flags;
  unsigned long sh_addr;
  unsigned long sh_offset;
  unsigned long sh_size;
  unsigned int sh_link;
  unsigned int sh_info;
  unsigned long sh_addralign;
  unsigned long sh_entsize;
} Elf64_Shdr;

typedef struct {
  unsigned long r_offset;
  unsigned long r_info;
  long r_addend;
} Elf64_Rela;

static void *ac_memcpy(void *dest, const void *src, unsigned long n) {
  asm __volatile__("rep movsb" : "+D"(dest), "+S"(src), "+c"(n) : : "memory");
  return dest;
}

static inline long ac_syscall(long n, long a1, long a2, long a3, long a4, long a5, long a6) {
  unsigned long ret;
  char iserror;
  register long r10 __asm__("r10") = a4;
  register long r8 __asm__("r8") = a5;
  register long r9 __asm__("r9") = a6;
  __asm__ __volatile__("syscall"
                       : "=a"(ret), "=@ccc"(iserror), "+r"(r10), "+r"(r8), "+r"(r9)
                       : "a"(n), "D"(a1), "S"(a2), "d"(a3)
                       : "rcx", "r11", "memory");
  return iserror ? -(long)ret : (long)ret;
}

static inline void *ac_mmap(void *addr, unsigned long len, int prot, int flags, int fd, unsigned long off) {
  return (void *)ac_syscall(477, (long)addr, (long)len, prot, flags, fd, (long)off);
}

static inline int ac_munmap(void *addr, unsigned long len) {
  return (int)ac_syscall(73, (long)addr, (long)len, 0, 0, 0, 0);
}

static void ac_elf_exec(const unsigned char *elf) {
  const Elf64_Ehdr *ehdr = (const Elf64_Ehdr *)elf;
  const Elf64_Phdr *phdr = (const Elf64_Phdr *)(elf + ehdr->e_phoff);
  const Elf64_Shdr *shdr = (const Elf64_Shdr *)(elf + ehdr->e_shoff);
  unsigned long min_vaddr = ~0UL;
  unsigned long max_vaddr = 0;

  if (ehdr->e_ident[0] != 0x7f || ehdr->e_ident[1] != 'E' ||
      ehdr->e_ident[2] != 'L' || ehdr->e_ident[3] != 'F') {
    return;
  }

  for (int i = 0; i < ehdr->e_phnum; i++) {
    if (phdr[i].p_type != PT_LOAD) continue;
    if (phdr[i].p_vaddr < min_vaddr) min_vaddr = phdr[i].p_vaddr;
    if (max_vaddr < phdr[i].p_vaddr + phdr[i].p_memsz) {
      max_vaddr = phdr[i].p_vaddr + phdr[i].p_memsz;
    }
  }
  if (min_vaddr >= max_vaddr) return;

  min_vaddr = TRUNC_PG(min_vaddr);
  max_vaddr = ROUND_PG(max_vaddr);
  unsigned long img_size = max_vaddr - min_vaddr;

  unsigned char *img = (unsigned char *)ac_mmap(
      0, img_size, PROT_READ | PROT_WRITE | PROT_EXEC,
      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (img == MAP_FAILED) return;

  for (int i = 0; i < ehdr->e_phnum; i++) {
    if (phdr[i].p_type == PT_LOAD && phdr[i].p_memsz && phdr[i].p_filesz) {
      ac_memcpy(img + phdr[i].p_vaddr, elf + phdr[i].p_offset, phdr[i].p_filesz);
    }
  }

  for (int i = 0; i < ehdr->e_shnum; i++) {
    if (shdr[i].sh_type != SHT_RELA) continue;
    const Elf64_Rela *rela = (const Elf64_Rela *)(elf + shdr[i].sh_offset);
    unsigned long count = shdr[i].sh_size / sizeof(Elf64_Rela);
    for (unsigned long j = 0; j < count; j++) {
      if ((rela[j].r_info & 0xffffffffUL) == R_X86_64_RELATIVE) {
        void *loc = img + rela[j].r_offset;
        unsigned long val = (unsigned long)(img + rela[j].r_addend);
        ac_memcpy(loc, &val, sizeof(val));
      }
    }
  }

  void (*entry)(void) = (void (*)(void))(img + ehdr->e_entry);
  entry();
  ac_munmap(img, img_size);
}

__attribute__((section(".text.entry"), used))
int _start(void) {
  ac_elf_exec(ps4aircast_daemon_elf);
  return 0;
}
