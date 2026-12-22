#ifndef KERNEL_ELF_STREAM_H
#define KERNEL_ELF_STREAM_H

#include <stddef.h>
#include <stdint.h>

#include "kernel/elf_loader.h"

/* Streaming transfer window size (within P03's 4-64 KiB contract). */
#define ELF_STREAM_WINDOW_BYTES 32768u
#define ELF_STREAM_WINDOW_PAGES (ELF_STREAM_WINDOW_BYTES / VMM_PAGE_SIZE)
#define ELF_STREAM_MAX_PHDRS    256u

/* SysV argc/argv/envp staging bounds (copied and validated before AS swap). */
#define ELF_ARGV_MAX_COUNT  64u
#define ELF_ENVP_MAX_COUNT  32u
#define ELF_ARG_STR_MAX     4096u
#define ELF_ARGV_BLOB_MAX   32768u

/* Random-access byte source backed by VFS, memory, or host test fixtures. */
struct elf_reader {
  void *ctx;
  uint64_t file_size;
  /* Returns number of bytes read (>0, may be partial), 0 on EOF, <0 on error. */
  long (*read_at)(void *ctx, uint64_t offset, void *buf, size_t len);
};

struct elf_mem_reader_ctx {
  const uint8_t *data;
  size_t size;
};

/* Pure host-testable helpers (src/kernel/elf_stream_policy.c). */
void elf_reader_mem_init(struct elf_reader *reader,
                         struct elf_mem_reader_ctx *ctx,
                         const uint8_t *data, size_t size);
int elf_reader_read_exact(const struct elf_reader *reader, uint64_t offset,
                          void *buf, size_t len);
int elf_stream_validate_header(const struct elf64_header *hdr,
                               uint64_t file_size);
int elf_stream_validate_phdrs(const struct elf64_header *hdr,
                              const struct elf64_phdr *phdrs,
                              uint64_t file_size, uint64_t *out_brk);
int elf_env_key_allowed(const char *entry);
int elf_pack_argv_env(uint64_t stack_top, const char *const *argv, size_t argc,
                      const char *const *envp, size_t envc,
                      uint8_t *out_blob, size_t out_cap, uint64_t *out_rsp,
                      uint64_t *out_argv_ptr, uint64_t *out_envp_ptr,
                      size_t *out_blob_len);

/* Kernel streaming loader (src/kernel/elf_stream_loader.c). */
struct elf_argv_image {
  uint64_t argc;
  uint64_t initial_rsp;
  uint64_t user_argv;
  uint64_t user_envp;
  const uint8_t *blob;
  size_t blob_len;
};

int elf_load_stream_into_process(struct process *proc,
                                 const struct elf_reader *reader,
                                 const struct elf_argv_image *args,
                                 void (*progress)(void));
int elf_load_from_file_argv(struct process *proc, const char *path,
                            const char *const *argv, size_t argc,
                            const char *const *envp, size_t envc);

#endif /* KERNEL_ELF_STREAM_H */
