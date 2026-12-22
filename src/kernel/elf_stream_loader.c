/* Kernel streaming ELF64 loader and unified exec path for P03 (Etapa 16B).
 * Reads PT_LOAD segments in a fixed 32 KiB window (no kmalloc(file_size)),
 * rejects PT_INTERP/PT_DYNAMIC, enforces W^X and non-overlapping segments,
 * packs SysV argc/argv/envp onto the stack, and cleans up on every failure. */
#include "kernel/elf_stream.h"

#include "fs/vfs.h"
#include "kernel/elf_bounds.h"
#include "kernel/embedded_progs.h"
#include "kernel/process.h"
#include "kernel/syscall.h"
#include "kernel/syscall_native_abi.h"
#include "kernel/user_task_init.h"
#include "memory/kmem.h"
#include "memory/pmm.h"
#include "memory/vmm.h"
#include "util/kstring.h"

#include <stddef.h>
#include <stdint.h>

#define ELF_STREAM_STACK_EAGER_PAGES 16u
#define ELF_STREAM_STACK_TOTAL_PAGES 256u
#define ELF_STREAM_MAX_FILE_BYTES    (1024ULL * 1024ULL * 1024ULL)

struct vfs_elf_reader_ctx {
  struct file *file;
};

static long vfs_elf_read_at(void *ctx, uint64_t offset, void *buf, size_t len) {
  struct vfs_elf_reader_ctx *vc = (struct vfs_elf_reader_ctx *)ctx;
  if (!vc || !vc->file || !buf) return -1;
  if (vfs_seek(vc->file, offset) != 0) return -1;
  return vfs_read(vc->file, buf, len);
}

static uint64_t esl_seg_flags(uint32_t p_flags) {
  uint64_t flags = VMM_PAGE_USER;
  if (p_flags & PF_W) flags |= VMM_PAGE_WRITE;
  if (!(p_flags & PF_X)) flags |= VMM_PAGE_NX;
  return flags;
}

static void esl_cleanup_mapped_segs(struct vmm_address_space *as,
                                    const uint64_t *starts,
                                    const uint64_t *ends, size_t count) {
  size_t i;
  for (i = 0u; i < count; ++i) {
    size_t pages = (size_t)((ends[i] - starts[i]) / (uint64_t)VMM_PAGE_SIZE);
    if (pages > 0u) (void)vmm_unmap_anon_pages(as, starts[i], pages);
  }
}

static int esl_stream_segment(struct vmm_address_space *as,
                              const struct elf_reader *reader,
                              const struct elf64_phdr *p, uint8_t *window,
                              void (*progress)(void)) {
  uint64_t vstart = p->p_vaddr & ~((uint64_t)VMM_PAGE_SIZE - 1ULL);
  uint64_t vend = (p->p_vaddr + p->p_memsz + (uint64_t)VMM_PAGE_SIZE - 1ULL) &
                  ~((uint64_t)VMM_PAGE_SIZE - 1ULL);
  size_t num_pages = (size_t)((vend - vstart) / (uint64_t)VMM_PAGE_SIZE);
  uint64_t flags = esl_seg_flags(p->p_flags);
  uint64_t prev_cr3 = vmm_enter_kernel_tables();
  size_t k;
  uint64_t copied = 0ULL;

  for (k = 0u; k < num_pages; ++k) {
    uint64_t va = vstart + (uint64_t)k * (uint64_t)VMM_PAGE_SIZE;
    uint64_t phys = pmm_alloc_page();
    if (!phys) {
      if (k > 0u) (void)vmm_unmap_anon_pages(as, vstart, k);
      vmm_leave_kernel_tables(prev_cr3);
      return CAPY_ERR_NOMEM;
    }
    kmemzero((void *)(uintptr_t)phys, VMM_PAGE_SIZE);
    if (vmm_map_page(as, va, phys, flags) != 0) {
      pmm_free_page(phys);
      if (k > 0u) (void)vmm_unmap_anon_pages(as, vstart, k);
      vmm_leave_kernel_tables(prev_cr3);
      return CAPY_ERR_NOMEM;
    }
    if (progress && (k & 31u) == 31u) progress();
  }

  while (copied < p->p_filesz) {
    uint64_t chunk = p->p_filesz - copied;
    uint64_t chunk_done = 0ULL;
    if (chunk > (uint64_t)ELF_STREAM_WINDOW_BYTES) {
      chunk = (uint64_t)ELF_STREAM_WINDOW_BYTES;
    }
    vmm_leave_kernel_tables(prev_cr3);
    if (elf_reader_read_exact(reader, p->p_offset + copied, window,
                              (size_t)chunk) != 0) {
      (void)vmm_unmap_anon_pages(as, vstart, num_pages);
      return CAPY_ERR_GENERIC;
    }
    prev_cr3 = vmm_enter_kernel_tables();
    while (chunk_done < chunk) {
      uint64_t cur_va = p->p_vaddr + copied + chunk_done;
      uint64_t page_base = cur_va & ~((uint64_t)VMM_PAGE_SIZE - 1ULL);
      uint64_t page_off = cur_va - page_base;
      uint64_t page_rem = (uint64_t)VMM_PAGE_SIZE - page_off;
      uint64_t take = chunk - chunk_done;
      uint64_t page_phys;
      if (take > page_rem) take = page_rem;
      page_phys = vmm_virt_to_phys(as, page_base);
      if (!page_phys) {
        vmm_leave_kernel_tables(prev_cr3);
        (void)vmm_unmap_anon_pages(as, vstart, num_pages);
        return CAPY_ERR_FAULT;
      }
      kmemcpy((void *)(uintptr_t)(page_phys + page_off),
              window + chunk_done, (size_t)take);
      chunk_done += take;
    }
    copied += chunk;
    if (progress) progress();
  }

  vmm_leave_kernel_tables(prev_cr3);
  return 0;
}

int elf_load_stream_into_process(struct process *proc,
                                 const struct elf_reader *reader,
                                 const struct elf_argv_image *args,
                                 void (*progress)(void)) {
  struct elf64_header hdr;
  struct elf64_phdr *phdrs = NULL;
  uint64_t *seg_starts = NULL;
  uint64_t *seg_ends = NULL;
  size_t seg_mapped = 0u;
  uint64_t window_phys = 0ULL;
  uint8_t *window = NULL;
  uint64_t brk = 0ULL;
  uint64_t stack_phys = 0ULL;
  uint64_t stack_base;
  size_t stack_bytes = (size_t)ELF_STREAM_STACK_EAGER_PAGES * VMM_PAGE_SIZE;
  uint64_t initial_rsp;
  uint16_t i;
  int rc = CAPY_ERR_INVAL;

  if (!proc || !proc->address_space || !reader || !reader->read_at) {
    return CAPY_ERR_INVAL;
  }
  if (elf_reader_read_exact(reader, 0ULL, &hdr, sizeof(hdr)) != 0) {
    return CAPY_ERR_INVAL;
  }
  rc = elf_stream_validate_header(&hdr, reader->file_size);
  if (rc != 0) return rc;

  phdrs = (struct elf64_phdr *)kmalloc(
      (size_t)hdr.e_phnum * sizeof(struct elf64_phdr));
  seg_starts = (uint64_t *)kmalloc((size_t)hdr.e_phnum * sizeof(uint64_t));
  seg_ends = (uint64_t *)kmalloc((size_t)hdr.e_phnum * sizeof(uint64_t));
  window_phys = pmm_alloc_pages(ELF_STREAM_WINDOW_PAGES);
  if (!phdrs || !seg_starts || !seg_ends || !window_phys) {
    rc = CAPY_ERR_NOMEM;
    goto fail;
  }
  window = (uint8_t *)(uintptr_t)window_phys;

  for (i = 0u; i < hdr.e_phnum; ++i) {
    uint64_t off = hdr.e_phoff + (uint64_t)i * (uint64_t)hdr.e_phentsize;
    if (elf_reader_read_exact(reader, off, &phdrs[i],
                              sizeof(struct elf64_phdr)) != 0) {
      rc = CAPY_ERR_GENERIC;
      goto fail;
    }
  }
  rc = elf_stream_validate_phdrs(&hdr, phdrs, reader->file_size, &brk);
  if (rc != 0) goto fail;

  for (i = 0u; i < hdr.e_phnum; ++i) {
    if (phdrs[i].p_type != PT_LOAD || phdrs[i].p_memsz == 0ULL) continue;
    rc = esl_stream_segment(proc->address_space, reader, &phdrs[i], window,
                            progress);
    if (rc != 0) goto fail;
    seg_starts[seg_mapped] = phdrs[i].p_vaddr & ~((uint64_t)VMM_PAGE_SIZE - 1ULL);
    seg_ends[seg_mapped] =
        (phdrs[i].p_vaddr + phdrs[i].p_memsz + (uint64_t)VMM_PAGE_SIZE - 1ULL) &
        ~((uint64_t)VMM_PAGE_SIZE - 1ULL);
    seg_mapped++;
  }

  stack_phys = pmm_alloc_pages(ELF_STREAM_STACK_EAGER_PAGES);
  if (!stack_phys) {
    rc = CAPY_ERR_NOMEM;
    goto fail;
  }
  stack_base = VMM_USER_STACK - (uint64_t)stack_bytes;
  {
    uint64_t prev_cr3 = vmm_enter_kernel_tables();
    kmemzero((void *)(uintptr_t)stack_phys, stack_bytes);
    if (args && args->blob && args->blob_len > 0u) {
      if (args->blob_len > stack_bytes ||
          args->initial_rsp < stack_base ||
          args->initial_rsp + args->blob_len > VMM_USER_STACK) {
        vmm_leave_kernel_tables(prev_cr3);
        rc = CAPY_ERR_BADSIZE;
        goto fail;
      }
      kmemcpy((void *)(uintptr_t)(stack_phys + (args->initial_rsp - stack_base)),
              args->blob, args->blob_len);
      initial_rsp = args->initial_rsp;
    } else {
      /* Reserve 16 zeroed bytes below VMM_USER_STACK (exclusive top) so
       * crt0.S can safely read [%rsp] == 0 while keeping RSP 16-byte aligned. */
      initial_rsp = elf_initial_user_rsp(VMM_USER_STACK) - 16ULL;
    }
    vmm_leave_kernel_tables(prev_cr3);
  }
  if (vmm_map_range(proc->address_space, stack_base, stack_phys,
                    ELF_STREAM_STACK_EAGER_PAGES,
                    VMM_PAGE_USER | VMM_PAGE_WRITE | VMM_PAGE_NX) != 0) {
    vmm_unmap_range(proc->address_space, stack_base,
                    ELF_STREAM_STACK_EAGER_PAGES);
    rc = CAPY_ERR_NOMEM;
    goto fail;
  }
  stack_phys = 0ULL; /* owned by address_space now */

  {
    const size_t expand_pages =
        ELF_STREAM_STACK_TOTAL_PAGES - ELF_STREAM_STACK_EAGER_PAGES;
    uint64_t expand_base = stack_base - (uint64_t)expand_pages * VMM_PAGE_SIZE;
    /* One page below expand_base stays unmapped as a stack guard page. */
    if (vmm_register_anon_region(proc->address_space, expand_base, expand_pages,
                                 VMM_PAGE_USER | VMM_PAGE_WRITE |
                                     VMM_PAGE_NX) != 0) {
      (void)vmm_unmap_anon_pages(proc->address_space, stack_base,
                                 ELF_STREAM_STACK_EAGER_PAGES);
      rc = CAPY_ERR_NOMEM;
      goto fail;
    }
  }

  proc->brk = brk;
  proc->heap_start = brk;
  proc->stack_top = VMM_USER_STACK;
  if (proc->main_thread) {
    proc->main_thread->context.rip = hdr.e_entry;
    proc->main_thread->context.rsp = initial_rsp;
    proc->main_thread->cr3 = proc->address_space->pml4_phys;
    proc->main_thread->context.cr3 = proc->address_space->pml4_phys;
  }

  pmm_free_pages(window_phys, ELF_STREAM_WINDOW_PAGES);
  kfree(seg_ends);
  kfree(seg_starts);
  kfree(phdrs);
  return 0;

fail:
  if (stack_phys) pmm_free_pages(stack_phys, ELF_STREAM_STACK_EAGER_PAGES);
  esl_cleanup_mapped_segs(proc->address_space, seg_starts, seg_ends, seg_mapped);
  if (window_phys) pmm_free_pages(window_phys, ELF_STREAM_WINDOW_PAGES);
  if (seg_ends) kfree(seg_ends);
  if (seg_starts) kfree(seg_starts);
  if (phdrs) kfree(phdrs);
  return rc;
}

int elf_load_from_file_argv(struct process *proc, const char *path,
                            const char *const *argv, size_t argc,
                            const char *const *envp, size_t envc) {
  struct file *f;
  struct vfs_stat st;
  struct vfs_elf_reader_ctx vc;
  struct elf_reader reader;
  uint8_t *blob = NULL;
  size_t blob_len = 0u;
  struct elf_argv_image img;
  int rc;

  if (!proc || !path) return CAPY_ERR_INVAL;
  if (vfs_stat_path(path, &st) != 0) return CAPY_ERR_GENERIC;
  if (st.size < sizeof(struct elf64_header) ||
      st.size > ELF_STREAM_MAX_FILE_BYTES) {
    return CAPY_ERR_BADSIZE;
  }
  f = vfs_open(path, VFS_OPEN_READ);
  if (!f) return CAPY_ERR_GENERIC;

  kmemzero(&img, sizeof(img));
  if (argc > 0u || envc > 0u) {
    blob = (uint8_t *)kmalloc(ELF_ARGV_BLOB_MAX);
    if (!blob) {
      vfs_close(f);
      return CAPY_ERR_NOMEM;
    }
    rc = elf_pack_argv_env(VMM_USER_STACK, argv, argc, envp, envc, blob,
                           ELF_ARGV_BLOB_MAX, &img.initial_rsp, &img.user_argv,
                           &img.user_envp, &blob_len);
    if (rc != 0) {
      kfree(blob);
      vfs_close(f);
      return rc;
    }
    img.argc = (uint64_t)argc;
    img.blob = blob;
    img.blob_len = blob_len;
  }

  vc.file = f;
  reader.ctx = &vc;
  reader.file_size = st.size;
  reader.read_at = vfs_elf_read_at;
  rc = elf_load_stream_into_process(proc, &reader, blob ? &img : NULL, NULL);
  vfs_close(f);
  if (blob) kfree(blob);
  return rc;
}

static int esl_copy_user_cstr(const char *uptr, char *dst, size_t cap) {
  size_t i;
  if (!uptr || !dst || cap == 0u) return CAPY_ERR_FAULT;
  for (i = 0u; i + 1u < cap; ++i) {
    if (!vmm_user_range_accessible(vmm_current_address_space(),
                                   (uint64_t)(uintptr_t)(uptr + i), 1u, 0)) {
      return CAPY_ERR_FAULT;
    }
    dst[i] = uptr[i];
    if (dst[i] == '\0') return 0;
  }
  dst[cap - 1u] = '\0';
  return CAPY_ERR_BADSIZE;
}

int64_t elf_exec_syscall(struct syscall_frame *f, uint8_t *user_fp) {
  struct process *proc = process_current();
  const char *upath = (const char *)f->rdi;
  const char *const *uargv = (const char *const *)f->rsi;
  char path[PROCESS_ARG_MAX];
  char *argv_buf[ELF_ARGV_MAX_COUNT];
  size_t argc = 0u;
  int rc = CAPY_ERR_GENERIC;
  size_t i;
  uint8_t *blob = NULL;
  struct elf_argv_image img;
  struct elf_argv_image *img_ptr = NULL;

  if (!proc || !proc->main_thread || !upath) return CAPY_ERR_INVAL;
  if (esl_copy_user_cstr(upath, path, sizeof(path)) != 0) return CAPY_ERR_FAULT;

  for (i = 0u; i < ELF_ARGV_MAX_COUNT; ++i) argv_buf[i] = NULL;
  if (uargv) {
    for (i = 0u; i < ELF_ARGV_MAX_COUNT; ++i) {
      const char *ap = NULL;
      if (!vmm_user_range_accessible(vmm_current_address_space(),
                                     (uint64_t)(uintptr_t)&uargv[i],
                                     sizeof(ap), 0)) {
        rc = CAPY_ERR_FAULT;
        goto out;
      }
      ap = uargv[i];
      if (!ap) break;
      argv_buf[i] = (char *)kmalloc(PROCESS_ARG_MAX);
      if (!argv_buf[i]) {
        rc = CAPY_ERR_NOMEM;
        goto out;
      }
      rc = esl_copy_user_cstr(ap, argv_buf[i], PROCESS_ARG_MAX);
      if (rc != 0) goto out;
      argc++;
    }
    if (i == ELF_ARGV_MAX_COUNT) {
      rc = CAPY_ERR_BADSIZE;
      goto out;
    }
  }

  kmemzero(&img, sizeof(img));
  if (argc > 0u) {
    size_t blob_len = 0u;
    blob = (uint8_t *)kmalloc(ELF_ARGV_BLOB_MAX);
    if (!blob) {
      rc = CAPY_ERR_NOMEM;
      goto out;
    }
    rc = elf_pack_argv_env(VMM_USER_STACK, (const char *const *)argv_buf, argc,
                           NULL, 0u, blob, ELF_ARGV_BLOB_MAX, &img.initial_rsp,
                           &img.user_argv, &img.user_envp, &blob_len);
    if (rc != 0) goto out;
    img.argc = (uint64_t)argc;
    img.blob = blob;
    img.blob_len = blob_len;
    img_ptr = &img;
  }

  /* Unified route: try streaming VFS ELF first (fail closed if present on VFS);
   * fall back to embedded image only when absent from VFS. */
  {
    struct vfs_stat st;
    if (vfs_stat_path(path, &st) == 0) {
      if (st.size < sizeof(struct elf64_header) ||
          st.size > ELF_STREAM_MAX_FILE_BYTES) {
        rc = CAPY_ERR_BADSIZE;
        goto out;
      }
      {
        struct file *fp = vfs_open(path, VFS_OPEN_READ);
        if (!fp) {
          rc = CAPY_ERR_GENERIC;
          goto out;
        }
        {
          struct vfs_elf_reader_ctx vc;
          struct elf_reader reader;
          vc.file = fp;
          reader.ctx = &vc;
          reader.file_size = st.size;
          reader.read_at = vfs_elf_read_at;
          rc = process_exec_replace_stream(proc, &reader, img_ptr);
          vfs_close(fp);
        }
      }
      if (rc != 0) goto out;
      goto activated;
    }
  }
  {
    const uint8_t *data = NULL;
    size_t size = 0u;
    if (embedded_progs_lookup(path, &data, &size) != 0) {
      rc = CAPY_ERR_GENERIC;
      goto out;
    }
    {
      struct elf_mem_reader_ctx mc;
      struct elf_reader reader;
      elf_reader_mem_init(&reader, &mc, data, size);
      rc = process_exec_replace_stream(proc, &reader, img_ptr);
      if (rc != 0) goto out;
    }
  }

activated:
  f->rcx = proc->main_thread->context.rip;
  f->rsp = proc->main_thread->context.rsp;
  f->r11 = (uint64_t)USER_TASK_USER_RFLAGS;
  f->rax = 0ULL;
  if (user_fp) {
    for (i = 0u; i < 512u; ++i) user_fp[i] = 0u;
    user_fp[0] = 0x7fu;
    user_fp[1] = 0x03u;
    user_fp[24] = 0x80u;
    user_fp[25] = 0x1fu;
  }
  rc = 0;

out:
  if (blob) kfree(blob);
  for (i = 0u; i < argc; ++i) {
    if (argv_buf[i]) kfree(argv_buf[i]);
  }
  return rc == 0 ? 0 : -1;
}
