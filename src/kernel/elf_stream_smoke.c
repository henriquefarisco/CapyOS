/* Gated T03 (P03, Etapa 16B) runtime smoke for QEMU (4 vCPUs, 2048 MiB, UEFI).
 * Compiles to nothing outside -DCAPYOS_ELF_STREAM_SMOKE so release kernels
 * carry zero smoke code or data. */
#ifdef CAPYOS_ELF_STREAM_SMOKE

#include "drivers/serial/serial_com1.h"
#include "kernel/elf_stream.h"
#include "kernel/process.h"
#include "memory/kmem.h"
#include "memory/pmm.h"
#include "memory/vmm.h"

#include <stddef.h>
#include <stdint.h>

#define T03_21MB_SIZE     (21ULL * 1024ULL * 1024ULL)
#define T03_1MB_SIZE      (1ULL * 1024ULL * 1024ULL)
#define T03_RX_VA         0x04200000ULL
#define T03_RW_VA         0x00500000ULL
#define T03_STACK_EXP_LO  (VMM_USER_STACK - 256ULL * (uint64_t)VMM_PAGE_SIZE)

struct t03_synth {
  uint64_t total_size;
  struct elf64_header hdr;
  struct elf64_phdr phdrs[2];
  size_t max_chunk;
  int truncate_last;
};

static uint8_t g_t03_blob[4096];

static void t03_dbgcon_putc(char c) {
  __asm__ volatile("outb %0, %1" : : "a"(c), "Nd"((uint16_t)0xE9));
}

static void t03_log(const char *s) {
  for (size_t i = 0u; s[i]; ++i) t03_dbgcon_putc(s[i]);
  com1_puts(s);
}

static void t03_log_u64(uint64_t v) {
  char buf[24];
  int n = 0;
  if (v == 0u) {
    t03_log("0");
    return;
  }
  while (v > 0u && n < 22) {
    buf[n++] = (char)('0' + (v % 10u));
    v /= 10u;
  }
  while (n > 0) {
    char c[2] = {buf[--n], '\0'};
    t03_log(c);
  }
}

static void t03_fail(const char *msg) {
  t03_log("[T03] FAIL: ");
  t03_log(msg);
  t03_log("\n");
}

static int t03_streq(const char *a, const char *b) {
  size_t i = 0u;
  while (a[i] && b[i]) {
    if (a[i] != b[i]) return 0;
    i++;
  }
  return a[i] == b[i];
}

static uint8_t t03_pattern(uint64_t off) {
  return (uint8_t)((off * 131u + 17u) & 0xFFu);
}

static long t03_read(void *ctx, uint64_t offset, void *buf, size_t len) {
  struct t03_synth *sc = (struct t03_synth *)ctx;
  uint8_t *dst = (uint8_t *)buf;
  size_t take;
  size_t i;
  if (offset >= sc->total_size) return 0;
  take = len;
  if (take > sc->max_chunk) take = sc->max_chunk;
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
               pos < sc->hdr.e_phoff + sizeof(sc->phdrs)) {
      dst[i] = ((const uint8_t *)sc->phdrs)[pos - sc->hdr.e_phoff];
    } else {
      dst[i] = t03_pattern(pos);
    }
  }
  return (long)take;
}

static void t03_init_synth(struct t03_synth *sc, uint64_t fsize, int trunc) {
  size_t i;
  uint8_t *raw = (uint8_t *)sc;
  uint64_t rx_filesz = fsize - 0x2000ULL;
  for (i = 0u; i < sizeof(*sc); ++i) raw[i] = 0u;
  sc->total_size = fsize;
  sc->max_chunk = 4099u; /* exercise partial reads on every call */
  sc->truncate_last = trunc;
  sc->hdr.e_ident[0] = 0x7Fu;
  sc->hdr.e_ident[1] = 'E';
  sc->hdr.e_ident[2] = 'L';
  sc->hdr.e_ident[3] = 'F';
  sc->hdr.e_ident[4] = 2u;
  sc->hdr.e_ident[5] = 1u;
  sc->hdr.e_type = ET_EXEC;
  sc->hdr.e_machine = EM_X86_64;
  sc->hdr.e_version = 1u;
  sc->hdr.e_entry = T03_RX_VA;
  sc->hdr.e_phoff = sizeof(struct elf64_header);
  sc->hdr.e_ehsize = sizeof(struct elf64_header);
  sc->hdr.e_phentsize = sizeof(struct elf64_phdr);
  sc->hdr.e_phnum = 2u;

  sc->phdrs[0].p_type = PT_LOAD;
  sc->phdrs[0].p_flags = PF_R | PF_X;
  sc->phdrs[0].p_offset = 0x1000ULL;
  sc->phdrs[0].p_vaddr = T03_RX_VA;
  sc->phdrs[0].p_filesz = rx_filesz;
  sc->phdrs[0].p_memsz = rx_filesz + 0x2000ULL; /* trailing zeroed BSS */
  sc->phdrs[0].p_align = 4096ULL;

  sc->phdrs[1].p_type = PT_LOAD;
  sc->phdrs[1].p_flags = PF_R | PF_W;
  sc->phdrs[1].p_offset = 0x1000ULL + rx_filesz;
  sc->phdrs[1].p_vaddr = T03_RW_VA;
  sc->phdrs[1].p_filesz = 0x1000ULL;
  sc->phdrs[1].p_memsz = 0x3000ULL;
  sc->phdrs[1].p_align = 4096ULL;
}

static uint8_t t03_peek_user(struct vmm_address_space *as, uint64_t va) {
  uint64_t pa = vmm_virt_to_phys(as, va);
  if (!pa) return 0xEEu;
  return *(const volatile uint8_t *)(uintptr_t)pa;
}

static int t03_read_stack_bytes(struct vmm_address_space *as, uint64_t va,
                                void *dst, size_t len) {
  uint8_t *out = (uint8_t *)dst;
  size_t i;
  for (i = 0u; i < len; ++i) {
    uint64_t pa = vmm_virt_to_phys(as, va + (uint64_t)i);
    if (!pa) return -1;
    out[i] = *(const volatile uint8_t *)(uintptr_t)pa;
  }
  return 0;
}

void elf_stream_smoke_run(void) {
  static const char *const k_argv[3] = {
      "/system/bin/capybrowser",
      "a\xC3\xA7\xC3\xA3o\xE2\x86\x92" "caf\xC3\xA9",
      "",
  };
  static const char *const k_envp[2] = {
      "LANG=pt_BR.UTF-8",
      "SECRET_TOKEN=must-strip",
  };
  struct pmm_stats base_pmm, after_pmm;
  struct t03_synth sc;
  struct elf_reader reader;
  struct elf_argv_image img;
  struct process *proc = NULL;
  uint64_t old_as_ptr = 0ULL;
  uint64_t old_rip = 0ULL;
  uint64_t old_rsp = 0ULL;
  uint64_t old_brk = 0ULL;
  size_t blob_len = 0u;
  int ok = 1;
  int cycle;

  t03_log("[T03] start\n");
  pmm_stats_get(&base_pmm);

  proc = process_create_root("t03_stream", 0u, 0u);
  if (!proc || !proc->address_space || !proc->main_thread) {
    t03_fail("proc_create");
    return;
  }

  /* 1. Pack SysV UTF-8 argv + empty arg + allowlisted envp. */
  img.argc = 3u;
  if (elf_pack_argv_env(VMM_USER_STACK, k_argv, 3u, k_envp, 2u, g_t03_blob,
                        sizeof(g_t03_blob), &img.initial_rsp, &img.user_argv,
                        &img.user_envp, &blob_len) != 0) {
    t03_fail("pack_argv");
    ok = 0;
    goto cleanup;
  }
  img.blob = g_t03_blob;
  img.blob_len = blob_len;

  /* 2. Stream a 21 MiB ELF64 with forced partial reads (4099 B). */
  t03_init_synth(&sc, T03_21MB_SIZE, 0);
  reader.ctx = &sc;
  reader.file_size = sc.total_size;
  reader.read_at = t03_read;
  if (elf_load_stream_into_process(proc, &reader, &img, NULL) != 0) {
    t03_fail("load_21mb");
    ok = 0;
    goto cleanup;
  }
  {
    uint64_t rx_filesz = sc.phdrs[0].p_filesz;
    uint64_t mid = 10ULL * 1024ULL * 1024ULL;
    uint64_t slots[7];
    char s1[32], s2[8], e0[32];
    if (t03_peek_user(proc->address_space, T03_RX_VA) != t03_pattern(0x1000ULL) ||
        t03_peek_user(proc->address_space, T03_RX_VA + mid) !=
            t03_pattern(0x1000ULL + mid) ||
        t03_peek_user(proc->address_space, T03_RX_VA + rx_filesz - 1ULL) !=
            t03_pattern(0x1000ULL + rx_filesz - 1ULL)) {
      t03_fail("payload_mismatch");
      ok = 0;
    }
    if (t03_peek_user(proc->address_space, T03_RX_VA + rx_filesz) != 0u ||
        t03_peek_user(proc->address_space, T03_RW_VA + 0x1000ULL) != 0u) {
      t03_fail("bss_not_zero");
      ok = 0;
    }
    if ((proc->main_thread->context.rsp & 0xFu) != 0ULL) {
      t03_fail("rsp_unaligned");
      ok = 0;
    }
    if (vmm_virt_to_phys(proc->address_space, T03_STACK_EXP_LO - 4096ULL) != 0ULL ||
        vmm_anon_region_find(proc->address_space, T03_STACK_EXP_LO - 4096ULL) != NULL) {
      t03_fail("guard_page_mapped");
      ok = 0;
    }
    if (t03_read_stack_bytes(proc->address_space, img.initial_rsp, slots,
                             sizeof(slots)) != 0 ||
        slots[0] != 3ULL || slots[4] != 0ULL || slots[6] != 0ULL) {
      t03_fail("stack_slots_bad");
      ok = 0;
    } else {
      if (t03_read_stack_bytes(proc->address_space, slots[2], s1, sizeof(s1)) != 0 ||
          t03_read_stack_bytes(proc->address_space, slots[3], s2, sizeof(s2)) != 0 ||
          t03_read_stack_bytes(proc->address_space, slots[5], e0, sizeof(e0)) != 0 ||
          !t03_streq(s1, k_argv[1]) || !t03_streq(s2, "") ||
          !t03_streq(e0, "LANG=pt_BR.UTF-8")) {
        t03_fail("argv_env_mismatch");
        ok = 0;
      }
    }
  }

  /* 3. Transactional rollback on truncated 21 MiB exec + CLOEXEC semantics. */
  proc->fds[3].type = FD_TYPE_VFS;
  proc->fds[3].flags = FD_FLAG_CLOEXEC;
  proc->fds[3].private_data = NULL;
  proc->fds[4].type = FD_TYPE_PIPE;
  proc->fds[4].flags = FD_PIPE_FLAG_READ;
  proc->fds[4].private_data = (void *)(uintptr_t)99;
  old_as_ptr = (uint64_t)(uintptr_t)proc->address_space;
  old_rip = proc->main_thread->context.rip;
  old_rsp = proc->main_thread->context.rsp;
  old_brk = proc->brk;

  t03_init_synth(&sc, T03_21MB_SIZE, 1);
  if (process_exec_replace_stream(proc, &reader, &img) == 0) {
    t03_fail("truncated_exec_succeeded");
    ok = 0;
  }
  if ((uint64_t)(uintptr_t)proc->address_space != old_as_ptr ||
      proc->main_thread->context.rip != old_rip ||
      proc->main_thread->context.rsp != old_rsp ||
      proc->brk != old_brk ||
      proc->fds[3].type != FD_TYPE_VFS) {
    t03_fail("rollback_corrupted_old_state");
    ok = 0;
  }

  /* Successful exec closes FD_FLAG_CLOEXEC while keeping non-cloexec FDs. */
  t03_init_synth(&sc, T03_1MB_SIZE, 0);
  {
    uint64_t kernel_cr3 = vmm_kernel_pml4_phys();
    if (process_exec_replace_stream(proc, &reader, &img) != 0) {
      t03_fail("replace_1mb_failed");
      ok = 0;
    }
    /* Restore kernel CR3 before tearing down proc so AS is not active. */
    __asm__ volatile("movq %0, %%cr3" : : "r"(kernel_cr3) : "memory");
    if (proc->fds[3].type != FD_TYPE_FREE || proc->fds[4].type != FD_TYPE_PIPE) {
      t03_fail("cloexec_semantics_bad");
      ok = 0;
    }
    proc->fds[4].type = FD_TYPE_FREE;
    proc->fds[4].private_data = NULL;
  }

  /* 4. 20 load/destroy cycles (1 MiB streaming each) -> zero PMM leaks. */
  for (cycle = 0; cycle < 20; ++cycle) {
    struct process *p = process_create_root("t03_cyc", 0u, 0u);
    if (!p) {
      t03_fail("cycle_proc_create");
      ok = 0;
      break;
    }
    if (elf_load_stream_into_process(p, &reader, NULL, NULL) != 0) {
      process_destroy(p);
      t03_fail("cycle_load_fail");
      ok = 0;
      break;
    }
    process_destroy(p);
  }

cleanup:
  if (proc) {
    proc->fds[3].type = FD_TYPE_FREE;
    proc->fds[3].private_data = NULL;
    proc->fds[4].type = FD_TYPE_FREE;
    proc->fds[4].private_data = NULL;
    process_destroy(proc);
  }
  pmm_stats_get(&after_pmm);
  if (after_pmm.used_pages != base_pmm.used_pages ||
      after_pmm.free_pages != base_pmm.free_pages) {
    t03_fail("pmm_leak");
    t03_log("[T03] pmm base_used=");
    t03_log_u64(base_pmm.used_pages);
    t03_log(" after_used=");
    t03_log_u64(after_pmm.used_pages);
    t03_log("\n");
    ok = 0;
  }
  if (ok) {
    t03_log("[T03] PASS 21mb_stream=OK argv_utf8=OK rollback=OK cloexec=OK cycles=20 pmm_delta=0\n");
  }
}

#endif /* CAPYOS_ELF_STREAM_SMOKE */
