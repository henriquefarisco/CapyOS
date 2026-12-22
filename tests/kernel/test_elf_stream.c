/* T03 (P03, Etapa 16B) — Streaming ELF64 reader/validator + SysV
 * argc/argv/envp packer + 1/21/80 MiB constant-window proof (ASan/UBSan+LSan). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kernel/elf_stream.h"
#include "kernel/syscall_native_abi.h"
#include "memory/kmem.h"
#include "memory/vmm.h"

void *kalloc(size_t sz) { return calloc(1u, sz); }
void kfree(void *p) { free(p); }

struct synth_ctx {
  uint64_t total_size;
  struct elf64_header hdr;
  struct elf64_phdr phdrs[2];
  size_t phnum;
  size_t max_chunk;
  int fail_after_calls;
  int calls;
  int truncate_last;
};

static uint8_t synth_byte(uint64_t off) {
  return (uint8_t)((off * 131u + 17u) & 0xFFu);
}

static long synth_read(void *ctx, uint64_t offset, void *buf, size_t len) {
  struct synth_ctx *sc = (struct synth_ctx *)ctx;
  uint8_t *dst = (uint8_t *)buf;
  size_t take;
  size_t i;
  if (sc->fail_after_calls >= 0 && sc->calls >= sc->fail_after_calls) {
    return -1;
  }
  sc->calls++;
  if (offset >= sc->total_size) return 0;
  take = len;
  if (sc->max_chunk > 0u && take > sc->max_chunk) take = sc->max_chunk;
  if (take > (size_t)(sc->total_size - offset)) {
    take = (size_t)(sc->total_size - offset);
  }
  if (sc->truncate_last && offset + take >= sc->total_size && take > 0u) {
    take--;
  }
  for (i = 0u; i < take; ++i) {
    uint64_t pos = offset + (uint64_t)i;
    if (pos < sizeof(sc->hdr)) {
      dst[i] = ((const uint8_t *)&sc->hdr)[pos];
    } else if (pos >= sc->hdr.e_phoff &&
               pos < sc->hdr.e_phoff + sc->phnum * sizeof(struct elf64_phdr)) {
      size_t rel = (size_t)(pos - sc->hdr.e_phoff);
      dst[i] = ((const uint8_t *)sc->phdrs)[rel];
    } else {
      dst[i] = synth_byte(pos);
    }
  }
  return (long)take;
}

static void init_valid_synth(struct synth_ctx *sc, uint64_t fsize) {
  uint64_t rx_filesz = fsize - 0x2000ULL;
  memset(sc, 0, sizeof(*sc));
  sc->total_size = fsize;
  sc->phnum = 2u;
  sc->max_chunk = 4099u; /* force partial reads */
  sc->fail_after_calls = -1;
  sc->hdr.e_ident[0] = 0x7Fu;
  sc->hdr.e_ident[1] = 'E';
  sc->hdr.e_ident[2] = 'L';
  sc->hdr.e_ident[3] = 'F';
  sc->hdr.e_ident[4] = 2u;
  sc->hdr.e_ident[5] = 1u;
  sc->hdr.e_type = ET_EXEC;
  sc->hdr.e_machine = EM_X86_64;
  sc->hdr.e_version = 1u;
  sc->hdr.e_entry = 0x04200000ULL;
  sc->hdr.e_phoff = sizeof(struct elf64_header);
  sc->hdr.e_ehsize = sizeof(struct elf64_header);
  sc->hdr.e_phentsize = sizeof(struct elf64_phdr);
  sc->hdr.e_phnum = 2u;

  sc->phdrs[0].p_type = PT_LOAD;
  sc->phdrs[0].p_flags = PF_R | PF_X;
  sc->phdrs[0].p_offset = 0x1000ULL;
  sc->phdrs[0].p_vaddr = 0x04200000ULL;
  sc->phdrs[0].p_filesz = rx_filesz;
  sc->phdrs[0].p_memsz = rx_filesz + 0x2000ULL; /* trailing BSS */
  sc->phdrs[0].p_align = 4096ULL;

  sc->phdrs[1].p_type = PT_LOAD;
  sc->phdrs[1].p_flags = PF_R | PF_W;
  sc->phdrs[1].p_offset = 0x1000ULL + rx_filesz;
  sc->phdrs[1].p_vaddr = 0x00500000ULL;
  sc->phdrs[1].p_filesz = 0x1000ULL;
  sc->phdrs[1].p_memsz = 0x3000ULL;
  sc->phdrs[1].p_align = 4096ULL;
}

static int check_stream_sizes(void) {
  static const uint64_t k_sizes[3] = {
      1ULL * 1024ULL * 1024ULL,
      21ULL * 1024ULL * 1024ULL,
      80ULL * 1024ULL * 1024ULL,
  };
  uint8_t *window = (uint8_t *)malloc(ELF_STREAM_WINDOW_BYTES);
  int f = 0;
  size_t s;
  if (!window) return 1;
  for (s = 0u; s < 3u; ++s) {
    struct synth_ctx sc;
    struct elf_reader r;
    struct elf64_header h;
    struct elf64_phdr ps[2];
    uint64_t brk = 0ULL;
    init_valid_synth(&sc, k_sizes[s]);
    r.ctx = &sc;
    r.file_size = sc.total_size;
    r.read_at = synth_read;
    if (elf_reader_read_exact(&r, 0ULL, &h, sizeof(h)) != 0) f++;
    if (elf_stream_validate_header(&h, r.file_size) != 0) f++;
    if (elf_reader_read_exact(&r, h.e_phoff, ps, sizeof(ps)) != 0) f++;
    if (elf_stream_validate_phdrs(&h, ps, r.file_size, &brk) != 0) f++;
    /* Verify fixed-window streaming of start and last block of each ELF. */
    if (elf_reader_read_exact(&r, ps[0].p_offset, window,
                              ELF_STREAM_WINDOW_BYTES) != 0) {
      f++;
    } else if (window[0] != synth_byte(ps[0].p_offset)) {
      f++;
    }
    {
      uint64_t tail_off = ps[0].p_offset + ps[0].p_filesz - ELF_STREAM_WINDOW_BYTES;
      if (elf_reader_read_exact(&r, tail_off, window,
                                ELF_STREAM_WINDOW_BYTES) != 0) {
        f++;
      } else if (window[ELF_STREAM_WINDOW_BYTES - 1u] !=
                 synth_byte(tail_off + ELF_STREAM_WINDOW_BYTES - 1u)) {
        f++;
      }
    }
  }
  /* Truncated final byte fails closed. */
  {
    struct synth_ctx sc;
    struct elf_reader r;
    init_valid_synth(&sc, 1024u * 1024u);
    sc.truncate_last = 1;
    r.ctx = &sc;
    r.file_size = sc.total_size;
    r.read_at = synth_read;
    if (elf_reader_read_exact(&r, sc.total_size - 4096u, window, 4096u) == 0) {
      f++;
    }
  }
  /* Mid-read I/O error fails closed. */
  {
    struct synth_ctx sc;
    struct elf_reader r;
    init_valid_synth(&sc, 1024u * 1024u);
    sc.fail_after_calls = 2;
    r.ctx = &sc;
    r.file_size = sc.total_size;
    r.read_at = synth_read;
    if (elf_reader_read_exact(&r, 0x1000ULL, window, ELF_STREAM_WINDOW_BYTES) == 0) {
      f++;
    }
  }
  /* 100 open/read/validate/close cycles with partial reads. */
  {
    int cycle;
    for (cycle = 0; cycle < 100; ++cycle) {
      struct synth_ctx sc;
      struct elf_reader r;
      struct elf64_header h;
      struct elf64_phdr ps[2];
      uint64_t brk = 0ULL;
      init_valid_synth(&sc, 21ULL * 1024ULL * 1024ULL);
      r.ctx = &sc;
      r.file_size = sc.total_size;
      r.read_at = synth_read;
      if (elf_reader_read_exact(&r, 0ULL, &h, sizeof(h)) != 0 ||
          elf_reader_read_exact(&r, h.e_phoff, ps, sizeof(ps)) != 0 ||
          elf_stream_validate_phdrs(&h, ps, r.file_size, &brk) != 0) {
        f++;
        break;
      }
    }
  }
  free(window);
  return f;
}

static int check_rejections(void) {
  struct synth_ctx sc;
  uint64_t brk = 0ULL;
  int f = 0;

  init_valid_synth(&sc, 1024u * 1024u);
  sc.phdrs[1].p_type = PT_INTERP;
  if (elf_stream_validate_phdrs(&sc.hdr, sc.phdrs, sc.total_size, &brk) != CAPY_ERR_NOSYS) f++;

  init_valid_synth(&sc, 1024u * 1024u);
  sc.phdrs[1].p_type = PT_DYNAMIC;
  if (elf_stream_validate_phdrs(&sc.hdr, sc.phdrs, sc.total_size, &brk) != CAPY_ERR_NOSYS) f++;

  init_valid_synth(&sc, 1024u * 1024u);
  sc.phdrs[0].p_flags = PF_R | PF_W | PF_X;
  if (elf_stream_validate_phdrs(&sc.hdr, sc.phdrs, sc.total_size, &brk) != CAPY_ERR_ACCESS) f++;

  init_valid_synth(&sc, 1024u * 1024u);
  sc.phdrs[1].p_vaddr = sc.phdrs[0].p_vaddr; /* overlap */
  if (elf_stream_validate_phdrs(&sc.hdr, sc.phdrs, sc.total_size, &brk) != CAPY_ERR_INVAL) f++;

  init_valid_synth(&sc, 1024u * 1024u);
  sc.hdr.e_entry = sc.phdrs[1].p_vaddr; /* entry inside non-exec RW segment */
  if (elf_stream_validate_phdrs(&sc.hdr, sc.phdrs, sc.total_size, &brk) != CAPY_ERR_ACCESS) f++;

  init_valid_synth(&sc, 1024u * 1024u);
  sc.phdrs[1].p_vaddr = 0x0FFFF000ULL; /* touches kernel base 0x10000000 */
  sc.phdrs[1].p_memsz = 0x2000ULL;
  if (elf_stream_validate_phdrs(&sc.hdr, sc.phdrs, sc.total_size, &brk) != CAPY_ERR_ACCESS) f++;

  init_valid_synth(&sc, 1024u * 1024u);
  sc.phdrs[1].p_filesz = sc.phdrs[1].p_memsz + 1u;
  if (elf_stream_validate_phdrs(&sc.hdr, sc.phdrs, sc.total_size, &brk) != CAPY_ERR_INVAL) f++;

  init_valid_synth(&sc, 1024u * 1024u);
  sc.phdrs[1].p_align = 3000u; /* non-power-of-2 */
  if (elf_stream_validate_phdrs(&sc.hdr, sc.phdrs, sc.total_size, &brk) != CAPY_ERR_INVAL) f++;

  init_valid_synth(&sc, 1024u * 1024u);
  sc.phdrs[1].p_vaddr = 0x00500100ULL; /* incongruent mod 4096 */
  if (elf_stream_validate_phdrs(&sc.hdr, sc.phdrs, sc.total_size, &brk) != CAPY_ERR_INVAL) f++;

  return f;
}

static int check_argv_env_pack(void) {
  static const char *const k_argv[3] = {
      "/system/bin/capybrowser",
      "a\xC3\xA7\xC3\xA3o\xE2\x86\x92" "caf\xC3\xA9",
      "",
  };
  static const char *const k_envp[4] = {
      "LANG=pt_BR.UTF-8",
      "SECRET_TOKEN=must-not-leak",
      "LD_PRELOAD=/tmp/bad.so",
      "CAPY_PROFILE=lab",
  };
  uint8_t blob[4096];
  uint64_t rsp = 0ULL, argv_ptr = 0ULL, envp_ptr = 0ULL;
  size_t blob_len = 0u;
  uint64_t *slots;
  const char *s1, *s2, *e0, *e1;
  int f = 0;

  if (elf_pack_argv_env(VMM_USER_STACK, k_argv, 3u, k_envp, 4u,
                        blob, sizeof(blob), &rsp, &argv_ptr, &envp_ptr,
                        &blob_len) != 0) {
    return 1;
  }
  if ((rsp & 0xFu) != 0ULL) f++;
  if (rsp + blob_len != VMM_USER_STACK) f++;
  if (argv_ptr != rsp + 8ULL) f++;
  if (envp_ptr != rsp + (2u + 3u) * 8ULL) f++;
  slots = (uint64_t *)(void *)blob;
  if (slots[0] != 3ULL || slots[4] != 0ULL || slots[7] != 0ULL) f++;
  s1 = (const char *)(blob + (slots[2] - rsp));
  s2 = (const char *)(blob + (slots[3] - rsp));
  e0 = (const char *)(blob + (slots[5] - rsp));
  e1 = (const char *)(blob + (slots[6] - rsp));
  if (strcmp(s1, k_argv[1]) != 0) f++;
  if (strcmp(s2, "") != 0) f++;
  if (strcmp(e0, "LANG=pt_BR.UTF-8") != 0) f++;
  if (strcmp(e1, "CAPY_PROFILE=lab") != 0) f++;
  return f;
}

int main(void) {
  int f = 0;
  f += check_stream_sizes();
  f += check_rejections();
  f += check_argv_env_pack();
  printf("[test_elf_stream] failures=%d\n", f);
  return f ? 1 : 0;
}
