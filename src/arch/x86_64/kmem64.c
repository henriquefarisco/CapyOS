/* 64-bit kernel memory allocator.
 * Simple free-list allocator with static heap.
 * Adapted from 32-bit version for x86_64 kernel.
 */
#include "core/kcon.h"
#include "kernel/spinlock.h"
#include "memory/kmem.h"
#include <stddef.h>
#include <stdint.h>

#ifndef KHEAP_SIZE
#define KHEAP_SIZE KHEAP_DEFAULT_SIZE /* 96 MiB includes a bounded 40 MiB decoded
                                      music source, codec scratch and desktop.
                                      The UEFI reservation covers this BSS. */
#endif

/* Block header structure */
struct header {
  struct header *next; /* Next block in list */
  size_t size;         /* Data size (excluding header) */
  uint8_t is_free;     /* 1 = free, 0 = allocated */
  uint8_t magic;       /* 0xCC for corruption detection */
  uint8_t padding[6];  /* Align to 24 bytes for 64-bit */
};

#define HEADER_MAGIC 0xCC
#define ALIGN 16

static uint8_t kheap[KHEAP_SIZE] __attribute__((aligned(ALIGN)));
static struct header *free_list = NULL;
static int kmem_oom_warning = 0;
static int g_kmem_initialized = 0;
static struct spinlock g_kmem_lock = SPINLOCK_INIT;

static void kmem_dbgcon_putc(uint8_t c) {
  __asm__ volatile("outb %0, $0xE9" : : "a"(c));
}

static void kmem_dbgcon_hex8(uint8_t v) {
  uint8_t hi = (uint8_t)((v >> 4) & 0xFu);
  uint8_t lo = (uint8_t)(v & 0xFu);
  kmem_dbgcon_putc((uint8_t)(hi < 10 ? ('0' + hi) : ('A' + (hi - 10))));
  kmem_dbgcon_putc((uint8_t)(lo < 10 ? ('0' + lo) : ('A' + (lo - 10))));
}

static void memzero_internal(void *ptr, size_t len) {
  uintptr_t addr = (uintptr_t)ptr;
  volatile uint8_t *p = (volatile uint8_t *)ptr;
  while (len > 0 && (addr & 7u) != 0u) {
    *p++ = 0;
    addr++;
    len--;
  }
  volatile uint64_t *w = (volatile uint64_t *)p;
  while (len >= 8u) {
    *w++ = 0ULL;
    len -= 8u;
  }
  p = (volatile uint8_t *)w;
  while (len--) {
    *p++ = 0;
  }
}

void kinit(void) {
  spinlock_init(&g_kmem_lock);
  free_list = (struct header *)kheap;
  free_list->size = KHEAP_SIZE - sizeof(struct header);
  free_list->next = NULL;
  free_list->is_free = 1;
  free_list->magic = HEADER_MAGIC;
  if (free_list->magic == HEADER_MAGIC) {
    kmem_dbgcon_putc('Y');
  } else {
    kmem_dbgcon_putc('N');
    kmem_dbgcon_hex8(free_list->magic);
  }
  kmem_oom_warning = 0;
  g_kmem_initialized = 1;
}

void *kalloc(size_t size) {
  if (size == 0)
    return NULL;
  if (!g_kmem_initialized) {
    kmem_dbgcon_putc('U');
    return NULL;
  }

  /* Align size */
  size_t aligned_size = (size + (ALIGN - 1)) & ~(ALIGN - 1);
  void *ptr = NULL;
  size_t zero_size = 0;
  int corrupted = 0;
  uint8_t bad_magic = 0;
  int emit_oom = 0;
  uint64_t flags = 0;

  spin_lock_irqsave(&g_kmem_lock, &flags);
  struct header *curr = free_list;

  while (curr) {
    if (curr->magic != HEADER_MAGIC) {
      corrupted = 1;
      bad_magic = curr->magic;
      break;
    }

    if (curr->is_free && curr->size >= aligned_size) {
      /* Check if we can split the block */
      if (curr->size >= aligned_size + sizeof(struct header) + ALIGN) {
        struct header *new_block =
            (struct header *)((uint8_t *)curr + sizeof(struct header) +
                              aligned_size);
        new_block->size = curr->size - aligned_size - sizeof(struct header);
        new_block->is_free = 1;
        new_block->magic = HEADER_MAGIC;
        new_block->next = curr->next;

        curr->size = aligned_size;
        curr->next = new_block;
      }

      curr->is_free = 0;
      ptr = (void *)((uint8_t *)curr + sizeof(struct header));
      zero_size = curr->size;
      break;
    }
    curr = curr->next;
  }

  if (!ptr && !corrupted && !kmem_oom_warning) {
    kmem_oom_warning = 1;
    emit_oom = 1;
  }
  spin_unlock_irqrestore(&g_kmem_lock, flags);

  if (corrupted) {
    kmem_dbgcon_putc('C');
    kmem_dbgcon_hex8(bad_magic);
    K_ERROR("kmem", "Heap corruption detected!");
    return NULL;
  }
  if (ptr) {
    /* Zero outside g_kmem_lock so IRQs and higher-priority tasks stay responsive. */
    memzero_internal(ptr, zero_size);
    return ptr;
  }
  if (emit_oom) {
    kmem_dbgcon_putc('O');
    K_ERROR("kmem", "Out of memory!");
  }
  return NULL;
}

void kfree(void *ptr) {
  if (!ptr)
    return;
  if (!g_kmem_initialized)
    return;

  uint64_t flags = 0;
  int bad_magic = 0;
  spin_lock_irqsave(&g_kmem_lock, &flags);
  struct header *blk =
      (struct header *)((uint8_t *)ptr - sizeof(struct header));

  if (blk->magic != HEADER_MAGIC) {
    bad_magic = 1;
  } else {
    blk->is_free = 1;

    /* Coalesce adjacent free blocks */
    struct header *curr = free_list;
    while (curr && curr->next) {
      if (curr->is_free && curr->next->is_free) {
        /* Check physical adjacency */
        if ((uint8_t *)curr + sizeof(struct header) + curr->size ==
            (uint8_t *)curr->next) {
          curr->size += sizeof(struct header) + curr->next->size;
          curr->next = curr->next->next;
          continue;
        }
      }
      curr = curr->next;
    }
  }
  spin_unlock_irqrestore(&g_kmem_lock, flags);

  if (bad_magic) {
    K_ERROR("kmem", "Double free or corruption!");
  }
}

size_t kheap_used(void) {
  size_t used = 0;
  uint64_t flags = 0;
  spin_lock_irqsave(&g_kmem_lock, &flags);
  struct header *curr = free_list;
  while (curr) {
    if (!curr->is_free) {
      used += curr->size;
    }
    curr = curr->next;
  }
  spin_unlock_irqrestore(&g_kmem_lock, flags);
  return used;
}

size_t kheap_size(void) { return KHEAP_SIZE; }

uintptr_t kmem_debug_free_list_addr(void) {
  return (uintptr_t)free_list;
}

uintptr_t kmem_debug_kheap_addr(void) {
  return (uintptr_t)kheap;
}

uint8_t kmem_debug_header_magic(void) {
  if (!free_list) return 0;
  return ((volatile struct header *)free_list)->magic;
}

uint8_t kmem_debug_header_is_free(void) {
  if (!free_list) return 0;
  return ((volatile struct header *)free_list)->is_free;
}

int kmem_debug_header_ok(void) {
  if (!free_list) return 0;
  uint8_t magic = ((volatile struct header *)free_list)->magic;
  if (magic != HEADER_MAGIC) {
    kmem_dbgcon_putc('m');
    kmem_dbgcon_hex8(magic);
    return 0;
  }
  return 1;
}

/* Allocate memory with specific alignment (for DMA/XHCI) */
void *kmalloc_aligned(uint64_t size, uint64_t alignment) {
  if (size == 0 || alignment == 0)
    return NULL;

  /* Ensure alignment is power of 2 */
  if (alignment & (alignment - 1))
    return NULL;

  /* Allocate extra space for alignment adjustment and header */
  uint64_t extra = alignment + sizeof(void *);
  void *raw = kalloc((size_t)(size + extra));
  if (!raw)
    return NULL;

  /* Calculate aligned address */
  uintptr_t addr = (uintptr_t)raw + sizeof(void *);
  uintptr_t aligned = (addr + alignment - 1) & ~(alignment - 1);

  /* Store original pointer just before aligned address */
  ((void **)aligned)[-1] = raw;

  return (void *)aligned;
}

/* Free aligned memory */
void kfree_aligned(void *ptr) {
  if (!ptr)
    return;
  void *raw = ((void **)ptr)[-1];
  kfree(raw);
}
