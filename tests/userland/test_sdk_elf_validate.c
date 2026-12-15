#include "kernel/elf_loader.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t *read_entire_file(const char *path, size_t *out_len) {
  FILE *f = fopen(path, "rb");
  long sz;
  uint8_t *buf;
  if (!f) return NULL;
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    return NULL;
  }
  sz = ftell(f);
  if (sz <= 0 || fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    return NULL;
  }
  buf = (uint8_t *)malloc((size_t)sz);
  if (!buf) {
    fclose(f);
    return NULL;
  }
  if (fread(buf, 1u, (size_t)sz, f) != (size_t)sz) {
    free(buf);
    fclose(f);
    return NULL;
  }
  fclose(f);
  *out_len = (size_t)sz;
  return buf;
}

int main(int argc, char **argv) {
  size_t len = 0u;
  uint8_t *data;
  const struct elf64_header *hdr;
  uint16_t i;
  int pt_load_count = 0;

  if (argc < 2) {
    fprintf(stderr, "usage: %s <elf64-binary>\n", argv[0]);
    return 2;
  }
  data = read_entire_file(argv[1], &len);
  if (!data) {
    fprintf(stderr, "[test_sdk_elf_validate] failed to read %s\n", argv[1]);
    return 1;
  }
  if (elf_validate(data, len) != 0) {
    fprintf(stderr, "[test_sdk_elf_validate] elf_validate rejected %s\n",
            argv[1]);
    free(data);
    return 1;
  }
  hdr = (const struct elf64_header *)data;
  if (hdr->e_type != ET_EXEC || hdr->e_machine != EM_X86_64 ||
      hdr->e_entry == 0u || hdr->e_phentsize < sizeof(struct elf64_phdr) ||
      hdr->e_phoff + (uint64_t)hdr->e_phnum * hdr->e_phentsize > len) {
    fprintf(stderr, "[test_sdk_elf_validate] invalid static ELF64 fields\n");
    free(data);
    return 1;
  }
  for (i = 0u; i < hdr->e_phnum; ++i) {
    const struct elf64_phdr *ph =
        (const struct elf64_phdr *)(data + hdr->e_phoff +
                                    (uint64_t)i * hdr->e_phentsize);
    if (ph->p_type == PT_INTERP || ph->p_type == PT_DYNAMIC) {
      fprintf(stderr, "[test_sdk_elf_validate] forbidden PT_INTERP/PT_DYNAMIC\n");
      free(data);
      return 1;
    }
    if (ph->p_type == PT_LOAD) pt_load_count++;
  }
  if (pt_load_count <= 0) {
    fprintf(stderr, "[test_sdk_elf_validate] missing PT_LOAD\n");
    free(data);
    return 1;
  }
  printf("[test_sdk_elf_validate] OK %s (%zu bytes, entry=0x%llx, pt_load=%d)\n",
         argv[1], len, (unsigned long long)hdr->e_entry, pt_load_count);
  free(data);
  return 0;
}
