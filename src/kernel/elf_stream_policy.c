/* Pure streaming ELF64 validation, exact partial-read loop, and SysV
 * argc/argv/envp stack packing for P03 (Etapa 16B). Host-testable with zero
 * architecture inline asm or kernel heap globals. */
#include "kernel/elf_stream.h"

#include "kernel/elf_bounds.h"
#include "kernel/syscall_native_abi.h"
#include "memory/vmm_protect.h"

#include <stddef.h>
#include <stdint.h>

static size_t es_strnlen(const char *s, size_t max_len) {
  size_t n = 0u;
  if (!s) return 0u;
  while (n < max_len && s[n] != '\0') n++;
  return n;
}

static int es_starts_with(const char *s, const char *prefix) {
  size_t i = 0u;
  if (!s || !prefix) return 0;
  while (prefix[i] != '\0') {
    if (s[i] != prefix[i]) return 0;
    i++;
  }
  return 1;
}

static void es_memcpy(uint8_t *dst, const uint8_t *src, size_t n) {
  size_t i;
  for (i = 0u; i < n; ++i) dst[i] = src[i];
}

static void es_memset(uint8_t *dst, uint8_t v, size_t n) {
  size_t i;
  for (i = 0u; i < n; ++i) dst[i] = v;
}

static long es_mem_read_at(void *ctx, uint64_t offset, void *buf, size_t len) {
  struct elf_mem_reader_ctx *m = (struct elf_mem_reader_ctx *)ctx;
  size_t avail;
  size_t n;
  if (!m || !buf || offset >= m->size) return 0;
  if (len == 0u) return 0;
  avail = m->size - (size_t)offset;
  n = len < avail ? len : avail;
  es_memcpy((uint8_t *)buf, m->data + (size_t)offset, n);
  return (long)n;
}

void elf_reader_mem_init(struct elf_reader *reader,
                         struct elf_mem_reader_ctx *ctx,
                         const uint8_t *data, size_t size) {
  if (!reader || !ctx) return;
  ctx->data = data;
  ctx->size = data ? size : 0u;
  reader->ctx = ctx;
  reader->file_size = (uint64_t)ctx->size;
  reader->read_at = es_mem_read_at;
}

int elf_reader_read_exact(const struct elf_reader *reader, uint64_t offset,
                          void *buf, size_t len) {
  size_t done = 0u;
  uint8_t *dst = (uint8_t *)buf;
  if (!reader || !reader->read_at || (!buf && len > 0u)) return CAPY_ERR_INVAL;
  if (!elf_range_in_bounds(offset, (uint64_t)len, reader->file_size)) {
    return CAPY_ERR_INVAL;
  }
  while (done < len) {
    long got = reader->read_at(reader->ctx, offset + (uint64_t)done,
                               dst + done, len - done);
    if (got <= 0) return CAPY_ERR_GENERIC;
    if ((size_t)got > len - done) return CAPY_ERR_GENERIC;
    done += (size_t)got;
  }
  return 0;
}

int elf_stream_validate_header(const struct elf64_header *hdr,
                               uint64_t file_size) {
  uint64_t table_bytes;
  if (!hdr || file_size < sizeof(struct elf64_header)) return CAPY_ERR_INVAL;
  if (hdr->e_ident[0] != 0x7Fu || hdr->e_ident[1] != 'E' ||
      hdr->e_ident[2] != 'L' || hdr->e_ident[3] != 'F') {
    return CAPY_ERR_INVAL;
  }
  if (hdr->e_ident[4] != 2u || hdr->e_ident[5] != 1u) return CAPY_ERR_INVAL;
  if (hdr->e_machine != EM_X86_64) return CAPY_ERR_INVAL;
  if (hdr->e_type != ET_EXEC && hdr->e_type != ET_DYN) return CAPY_ERR_INVAL;
  if (hdr->e_version != 1u) return CAPY_ERR_INVAL;
  if (hdr->e_ehsize < sizeof(struct elf64_header)) return CAPY_ERR_INVAL;
  if (hdr->e_phnum == 0u || hdr->e_phnum > ELF_STREAM_MAX_PHDRS) {
    return CAPY_ERR_INVAL;
  }
  if (hdr->e_phentsize < sizeof(struct elf64_phdr)) return CAPY_ERR_INVAL;
  if ((uint64_t)hdr->e_phnum > UINT64_MAX / (uint64_t)hdr->e_phentsize) {
    return CAPY_ERR_INVAL;
  }
  table_bytes = (uint64_t)hdr->e_phnum * (uint64_t)hdr->e_phentsize;
  if (!elf_range_in_bounds(hdr->e_phoff, table_bytes, file_size)) {
    return CAPY_ERR_INVAL;
  }
  return 0;
}

static int es_is_pow2(uint64_t v) {
  return v != 0ULL && (v & (v - 1ULL)) == 0ULL;
}

int elf_stream_validate_phdrs(const struct elf64_header *hdr,
                              const struct elf64_phdr *phdrs,
                              uint64_t file_size, uint64_t *out_brk) {
  uint64_t max_brk = 0ULL;
  uint64_t load_starts[ELF_STREAM_MAX_PHDRS];
  uint64_t load_ends[ELF_STREAM_MAX_PHDRS];
  size_t load_count = 0u;
  int entry_exec_ok = 0;
  uint16_t i;

  if (!hdr || !phdrs || hdr->e_phnum > ELF_STREAM_MAX_PHDRS) {
    return CAPY_ERR_INVAL;
  }

  for (i = 0u; i < hdr->e_phnum; ++i) {
    const struct elf64_phdr *p = &phdrs[i];
    uint64_t vstart;
    uint64_t vend;
    size_t j;

    if (p->p_type == PT_INTERP || p->p_type == PT_DYNAMIC) {
      return CAPY_ERR_NOSYS;
    }
    if (p->p_type != PT_LOAD) continue;
    if (p->p_filesz > p->p_memsz) return CAPY_ERR_INVAL;
    if (!elf_range_in_bounds(p->p_offset, p->p_filesz, file_size)) {
      return CAPY_ERR_INVAL;
    }
    if (p->p_memsz == 0ULL) continue;
    if (!elf_sum_no_wrap(p->p_vaddr, p->p_memsz)) return CAPY_ERR_INVAL;
    if (p->p_vaddr < VMM_USER_BASE ||
        !elf_vaddr_in_user_range(p->p_vaddr, p->p_memsz, VMM_USER_TOP)) {
      return CAPY_ERR_FAULT;
    }
    /* Enforce W^X and forbid kernel/MMIO overlap. */
    if ((p->p_flags & (PF_W | PF_X)) == (PF_W | PF_X)) {
      return CAPY_ERR_ACCESS;
    }
    if (!vmm_low_range_allowed_user(p->p_vaddr, p->p_vaddr + p->p_memsz)) {
      return CAPY_ERR_ACCESS;
    }
    if (p->p_align > 1ULL) {
      if (!es_is_pow2(p->p_align)) return CAPY_ERR_INVAL;
      if (p->p_filesz > 0ULL &&
          (p->p_vaddr & (p->p_align - 1ULL)) !=
              (p->p_offset & (p->p_align - 1ULL))) {
        return CAPY_ERR_INVAL;
      }
    }

    vstart = p->p_vaddr & ~((uint64_t)VMM_PAGE_SIZE - 1ULL);
    vend = (p->p_vaddr + p->p_memsz + (uint64_t)VMM_PAGE_SIZE - 1ULL) &
           ~((uint64_t)VMM_PAGE_SIZE - 1ULL);
    if (vend <= vstart || vend > VMM_USER_TOP) return CAPY_ERR_FAULT;

    for (j = 0u; j < load_count; ++j) {
      if (vstart < load_ends[j] && load_starts[j] < vend) {
        return CAPY_ERR_INVAL;
      }
    }
    load_starts[load_count] = vstart;
    load_ends[load_count] = vend;
    load_count++;

    if (vend > max_brk) max_brk = vend;
    if ((p->p_flags & PF_X) &&
        hdr->e_entry >= p->p_vaddr &&
        hdr->e_entry < p->p_vaddr + p->p_memsz) {
      entry_exec_ok = 1;
    }
  }

  if (load_count == 0u) return CAPY_ERR_INVAL;
  if (!entry_exec_ok) return CAPY_ERR_ACCESS;
  if (out_brk) *out_brk = max_brk;
  return 0;
}

int elf_env_key_allowed(const char *entry) {
  static const char *const k_allow[] = {
      "LANG=", "LC_ALL=", "TERM=", "HOME=", "PATH=", "TZ=", "CAPY_",
  };
  size_t i;
  const char *eq;
  if (!entry || entry[0] == '\0' || entry[0] == '=') return 0;
  eq = NULL;
  for (i = 0u; i < ELF_ARG_STR_MAX && entry[i] != '\0'; ++i) {
    if (entry[i] == '=') {
      eq = &entry[i];
      break;
    }
  }
  if (!eq) return 0;
  for (i = 0u; i < sizeof(k_allow) / sizeof(k_allow[0]); ++i) {
    if (es_starts_with(entry, k_allow[i])) return 1;
  }
  return 0;
}

int elf_pack_argv_env(uint64_t stack_top, const char *const *argv, size_t argc,
                      const char *const *envp, size_t envc,
                      uint8_t *out_blob, size_t out_cap, uint64_t *out_rsp,
                      uint64_t *out_argv_ptr, uint64_t *out_envp_ptr,
                      size_t *out_blob_len) {
  const char *kept_env[ELF_ENVP_MAX_COUNT];
  size_t kept_env_len[ELF_ENVP_MAX_COUNT];
  size_t arg_len[ELF_ARGV_MAX_COUNT];
  size_t kept_envc = 0u;
  size_t str_bytes = 0u;
  size_t vec_slots;
  size_t vec_bytes;
  size_t total_unaligned;
  size_t blob_len;
  uint64_t aligned_top = stack_top & ~(uint64_t)0xFu;
  uint64_t rsp;
  uint64_t str_cursor;
  size_t str_off;
  uint64_t *slots;
  size_t i;

  if (!out_blob || !out_rsp || !out_blob_len) return CAPY_ERR_INVAL;
  if (argc > ELF_ARGV_MAX_COUNT || envc > ELF_ENVP_MAX_COUNT) {
    return CAPY_ERR_BADSIZE;
  }
  if (aligned_top < ELF_ARGV_BLOB_MAX + (uint64_t)VMM_PAGE_SIZE) {
    return CAPY_ERR_FAULT;
  }

  for (i = 0u; i < argc; ++i) {
    size_t n;
    if (!argv || !argv[i]) return CAPY_ERR_FAULT;
    n = es_strnlen(argv[i], ELF_ARG_STR_MAX);
    if (n == ELF_ARG_STR_MAX && argv[i][n] != '\0') return CAPY_ERR_BADSIZE;
    arg_len[i] = n + 1u;
    if (str_bytes > ELF_ARGV_BLOB_MAX - arg_len[i]) return CAPY_ERR_BADSIZE;
    str_bytes += arg_len[i];
  }

  for (i = 0u; i < envc; ++i) {
    size_t n;
    if (!envp || !envp[i]) return CAPY_ERR_FAULT;
    if (!elf_env_key_allowed(envp[i])) continue;
    n = es_strnlen(envp[i], ELF_ARG_STR_MAX);
    if (n == ELF_ARG_STR_MAX && envp[i][n] != '\0') return CAPY_ERR_BADSIZE;
    if (str_bytes > ELF_ARGV_BLOB_MAX - (n + 1u)) return CAPY_ERR_BADSIZE;
    kept_env[kept_envc] = envp[i];
    kept_env_len[kept_envc] = n + 1u;
    str_bytes += n + 1u;
    kept_envc++;
  }

  /* Layout from low address `rsp` upward to `aligned_top`:
   *   [0]               = argc
   *   [8 .. 8*argc]     = argv[0..argc-1]
   *   [8*(argc+1)]      = NULL
   *   [envp...]         = envp[0..kept_envc-1], NULL
   *   [str_off..]       = NUL-terminated UTF-8 strings (argv, then envp)
   *   [..aligned_top]   = zero alignment pad (ensures rsp % 16 == 0). */
  vec_slots = 1u + argc + 1u + kept_envc + 1u;
  vec_bytes = vec_slots * sizeof(uint64_t);
  if (vec_bytes > ELF_ARGV_BLOB_MAX ||
      str_bytes > ELF_ARGV_BLOB_MAX - vec_bytes) {
    return CAPY_ERR_BADSIZE;
  }
  total_unaligned = vec_bytes + str_bytes;
  blob_len = (total_unaligned + 15u) & ~(size_t)15u;
  if (blob_len > out_cap || blob_len > ELF_ARGV_BLOB_MAX) {
    return CAPY_ERR_BADSIZE;
  }

  es_memset(out_blob, 0u, blob_len);
  rsp = aligned_top - (uint64_t)blob_len;
  slots = (uint64_t *)(void *)out_blob;
  slots[0] = (uint64_t)argc;

  str_off = vec_bytes;
  str_cursor = rsp + (uint64_t)str_off;
  for (i = 0u; i < argc; ++i) {
    slots[1u + i] = str_cursor;
    es_memcpy(out_blob + str_off, (const uint8_t *)argv[i], arg_len[i]);
    str_off += arg_len[i];
    str_cursor += (uint64_t)arg_len[i];
  }
  slots[1u + argc] = 0ULL;

  for (i = 0u; i < kept_envc; ++i) {
    slots[1u + argc + 1u + i] = str_cursor;
    es_memcpy(out_blob + str_off, (const uint8_t *)kept_env[i], kept_env_len[i]);
    str_off += kept_env_len[i];
    str_cursor += (uint64_t)kept_env_len[i];
  }
  slots[1u + argc + 1u + kept_envc] = 0ULL;

  *out_rsp = rsp;
  if (out_argv_ptr) *out_argv_ptr = rsp + 8ULL;
  if (out_envp_ptr) *out_envp_ptr = rsp + (uint64_t)(2u + argc) * 8ULL;
  *out_blob_len = blob_len;
  return 0;
}
