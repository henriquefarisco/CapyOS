/* P11 (Etapa 16B): kernel-managed shared-memory objects (non-executable,
 * generation-tagged, refcounted, owner-granted) and versioned bounded-ring IPC
 * channels with explicit release/acquire publication, credit backpressure,
 * cancellation, and peer-death cleanup. */
#include "kernel/shm_ipc.h"

#include "kernel/container.h"
#include "kernel/process.h"
#include "kernel/syscall.h"
#include "kernel/syscall_numbers.h"
#include "memory/kmem.h"
#include "memory/pmm.h"
#include "memory/vmm.h"

#include <stddef.h>
#include <stdint.h>

#define SHM_USER_MAP_BASE 0x0000300000000000ULL
#define SHM_USER_MAP_STRIDE (SHM_MAX_SIZE_BYTES + 0x10000ULL)

struct shm_grant {
  uint8_t used;
  uint32_t pid;
  uint32_t perms;
};

struct shm_object {
  uint8_t used;
  uint8_t owner_alive;
  uint8_t revoked;
  uint8_t pad;
  uint32_t generation;
  uint32_t owner_pid;
  uint32_t container_id;
  uint32_t owner_perms;
  uint32_t page_count;
  uint32_t map_refs;
  uint64_t size_bytes;
  uint64_t *frames;
  struct shm_grant grants[SHM_MAX_GRANTS];
};

struct shm_mapping {
  uint8_t used;
  uint8_t vmm_mapped;
  uint8_t dup_noted;
  uint8_t peer_charged;
  uint32_t pid;
  uint32_t container_id;
  uint32_t obj_idx;
  uint32_t obj_gen;
  uint32_t perms;
  uint32_t page_count;
  uint64_t virt_addr;
};

struct ipc_slot {
  uint8_t ready;
  uint8_t pad[7];
  struct capy_ipc_msg_hdr hdr;
};

struct ipc_channel {
  uint8_t used;
  uint8_t canceled;
  uint8_t closed;
  uint8_t pad;
  uint32_t generation;
  uint32_t peer_a;
  uint32_t peer_b;
  uint32_t head;
  uint32_t tail;
  uint32_t count;
  uint32_t credit;
  uint64_t next_seq;
  uint64_t last_acked_seq;
  struct ipc_slot ring[IPC_RING_CAP];
};

static struct shm_object g_shm[SHM_MAX_OBJECTS];
static struct shm_mapping g_maps[SHM_MAX_MAPPINGS];
static struct ipc_channel g_chans[IPC_MAX_CHANNELS];
static uint32_t g_shm_next_gen = 1u;
static uint32_t g_ipc_next_gen = 1u;
static volatile unsigned char g_shm_lock = 0;

static inline uint64_t si_lock(void) {
  uint64_t flags = 0;
#if defined(__x86_64__) && !defined(UNIT_TEST)
  __asm__ volatile("pushfq; popq %0; cli" : "=r"(flags) :: "memory");
#endif
  while (__atomic_test_and_set(&g_shm_lock, __ATOMIC_ACQUIRE)) {
#if defined(__x86_64__) && !defined(UNIT_TEST)
    __asm__ volatile("pause" ::: "memory");
#endif
  }
  return flags;
}

static inline void si_unlock(uint64_t flags) {
  __atomic_clear(&g_shm_lock, __ATOMIC_RELEASE);
#if defined(__x86_64__) && !defined(UNIT_TEST)
  if (flags & 0x200u) __asm__ volatile("sti" ::: "memory");
#else
  (void)flags;
#endif
}

static void si_zero_mem(void *p, size_t n) {
  uint8_t *b = (uint8_t *)p;
  for (size_t i = 0u; i < n; ++i) b[i] = 0u;
}

static struct shm_object *shm_lookup_locked(struct capy_gen_handle h,
                                            int allow_revoked) {
  if (h.id == 0u || h.id > SHM_MAX_OBJECTS) return NULL;
  struct shm_object *o = &g_shm[h.id - 1u];
  if (!o->used || o->generation != h.generation) return NULL;
  if (!allow_revoked && o->revoked) return NULL;
  return o;
}

static uint32_t shm_perms_for_pid_locked(const struct shm_object *o,
                                         uint32_t pid) {
  if (!o || o->revoked) return 0u;
  if (o->owner_alive && o->owner_pid == pid) return o->owner_perms;
  for (size_t i = 0u; i < SHM_MAX_GRANTS; ++i) {
    if (o->grants[i].used && o->grants[i].pid == pid) return o->grants[i].perms;
  }
  return 0u;
}

static void shm_try_reclaim_locked(struct shm_object *o) {
  if (!o || !o->used) return;
  if (o->owner_alive || o->map_refs != 0u) return;
  if (o->frames) {
    for (uint32_t i = 0u; i < o->page_count; ++i) {
      uint64_t phys = o->frames[i];
      if (phys != 0u && pmm_frame_refcount_dec(phys) == 0u) {
        pmm_free_page(phys);
      }
    }
    kfree(o->frames);
    o->frames = NULL;
  }
  if (o->container_id != 0u && o->page_count != 0u) {
    container_uncharge_shm_pages(o->container_id, o->page_count);
  }
  si_zero_mem(o->grants, sizeof(o->grants));
  o->used = 0u;
  o->revoked = 0u;
  o->page_count = 0u;
  o->size_bytes = 0u;
}

static struct ipc_channel *ipc_lookup_locked(struct capy_gen_handle h) {
  if (h.id == 0u || h.id > IPC_MAX_CHANNELS) return NULL;
  struct ipc_channel *c = &g_chans[h.id - 1u];
  if (!c->used || c->generation != h.generation) return NULL;
  return c;
}

static void shm_ipc_reset_tables(void) {
  uint64_t flags = si_lock();
  for (size_t i = 0u; i < SHM_MAX_MAPPINGS; ++i) {
    if (g_maps[i].used && g_maps[i].peer_charged && g_maps[i].container_id != 0u) {
      container_uncharge_shm_pages(g_maps[i].container_id, g_maps[i].page_count);
    }
    if (g_maps[i].used && g_maps[i].dup_noted && g_maps[i].container_id != 0u) {
      container_shm_note_vmm_unmap(g_maps[i].container_id, g_maps[i].page_count);
    }
  }
  for (size_t i = 0u; i < SHM_MAX_OBJECTS; ++i) {
    if (g_shm[i].used) {
      if (g_shm[i].container_id != 0u && g_shm[i].page_count != 0u) {
        container_uncharge_shm_pages(g_shm[i].container_id, g_shm[i].page_count);
      }
      if (g_shm[i].frames) {
        for (uint32_t p = 0u; p < g_shm[i].page_count; ++p) {
          uint64_t phys = g_shm[i].frames[p];
          if (phys != 0u && pmm_frame_refcount_dec(phys) == 0u) {
            pmm_free_page(phys);
          }
        }
        kfree(g_shm[i].frames);
        g_shm[i].frames = NULL;
      }
    }
    si_zero_mem(&g_shm[i], sizeof(g_shm[i]));
  }
  si_zero_mem(g_maps, sizeof(g_maps));
  si_zero_mem(g_chans, sizeof(g_chans));
  g_shm_next_gen = 1u;
  g_ipc_next_gen = 1u;
  si_unlock(flags);
}

void shm_ipc_init(void) {
  extern void capy_ipc_origin_init(void) __attribute__((weak));
  shm_ipc_reset_tables();
  if (capy_ipc_origin_init) capy_ipc_origin_init();
}

int shm_create(uint32_t owner_pid, uint32_t container_id, uint64_t size,
               uint32_t perms, struct capy_gen_handle *out_handle) {
  uint64_t pages64;
  uint32_t pages;
  uint64_t *frames;
  size_t slot = SHM_MAX_OBJECTS;
  uint32_t gen;
  uint64_t flags;

  if (!out_handle || owner_pid == 0u) return CAPY_ERR_INVAL;
  if ((perms & ~SHM_PERM_VALID_MASK) != 0u) return CAPY_ERR_FLAGS;
  if (size == 0u || (size & (VMM_PAGE_SIZE - 1u)) != 0u ||
      size > SHM_MAX_SIZE_BYTES) {
    return CAPY_ERR_BADSIZE;
  }
  pages64 = size / VMM_PAGE_SIZE;
  if (pages64 == 0u || pages64 > (SHM_MAX_SIZE_BYTES / VMM_PAGE_SIZE)) {
    return CAPY_ERR_BADSIZE;
  }
  pages = (uint32_t)pages64;
  if (container_id != 0u && container_charge_shm_pages(container_id, pages) != 0) {
    return CAPY_ERR_NOMEM;
  }
  frames = (uint64_t *)kmalloc((size_t)pages * sizeof(uint64_t));
  if (!frames) {
    container_uncharge_shm_pages(container_id, pages);
    return CAPY_ERR_NOMEM;
  }
  si_zero_mem(frames, (size_t)pages * sizeof(uint64_t));
  for (uint32_t i = 0u; i < pages; ++i) {
    uint64_t phys = pmm_alloc_page();
    if (phys == 0u) {
      for (uint32_t j = 0u; j < i; ++j) {
        if (pmm_frame_refcount_dec(frames[j]) == 0u) pmm_free_page(frames[j]);
      }
      kfree(frames);
      container_uncharge_shm_pages(container_id, pages);
      return CAPY_ERR_NOMEM;
    }
#if defined(__x86_64__) && !defined(UNIT_TEST)
    si_zero_mem((void *)(uintptr_t)phys, VMM_PAGE_SIZE);
#endif
    pmm_frame_refcount_inc(phys);
    frames[i] = phys;
  }

  flags = si_lock();
  for (size_t i = 0u; i < SHM_MAX_OBJECTS; ++i) {
    if (!g_shm[i].used) {
      slot = i;
      break;
    }
  }
  if (slot == SHM_MAX_OBJECTS) {
    si_unlock(flags);
    for (uint32_t i = 0u; i < pages; ++i) {
      if (pmm_frame_refcount_dec(frames[i]) == 0u) pmm_free_page(frames[i]);
    }
    kfree(frames);
    container_uncharge_shm_pages(container_id, pages);
    return CAPY_ERR_NOMEM;
  }
  gen = g_shm_next_gen++;
  if (g_shm_next_gen == 0u) g_shm_next_gen = 1u;
  si_zero_mem(&g_shm[slot], sizeof(g_shm[slot]));
  g_shm[slot].used = 1u;
  g_shm[slot].owner_alive = 1u;
  g_shm[slot].generation = gen;
  g_shm[slot].owner_pid = owner_pid;
  g_shm[slot].container_id = container_id;
  g_shm[slot].owner_perms = perms;
  g_shm[slot].page_count = pages;
  g_shm[slot].size_bytes = size;
  g_shm[slot].frames = frames;
  out_handle->id = (uint32_t)(slot + 1u);
  out_handle->generation = gen;
  si_unlock(flags);
  return 0;
}

int shm_grant(uint32_t caller_pid, struct capy_gen_handle handle,
              uint32_t target_pid, uint32_t perms) {
  uint64_t flags;
  struct shm_object *o;
  size_t free_idx = SHM_MAX_GRANTS;
  if (target_pid == 0u) return CAPY_ERR_INVAL;
  if ((perms & ~SHM_PERM_VALID_MASK) != 0u) return CAPY_ERR_FLAGS;
  flags = si_lock();
  o = shm_lookup_locked(handle, 0);
  if (!o) {
    si_unlock(flags);
    return CAPY_ERR_STALE;
  }
  if (!o->owner_alive || o->owner_pid != caller_pid ||
      (o->owner_perms & SHM_PERM_TRANSFER) == 0u) {
    si_unlock(flags);
    return CAPY_ERR_ACCESS;
  }
  if ((perms & ~o->owner_perms) != 0u) {
    si_unlock(flags);
    return CAPY_ERR_ACCESS;
  }
  for (size_t i = 0u; i < SHM_MAX_GRANTS; ++i) {
    if (o->grants[i].used && o->grants[i].pid == target_pid) {
      o->grants[i].perms = perms;
      si_unlock(flags);
      return 0;
    }
    if (!o->grants[i].used && free_idx == SHM_MAX_GRANTS) free_idx = i;
  }
  if (free_idx == SHM_MAX_GRANTS) {
    si_unlock(flags);
    return CAPY_ERR_NOMEM;
  }
  o->grants[free_idx].used = 1u;
  o->grants[free_idx].pid = target_pid;
  o->grants[free_idx].perms = perms;
  si_unlock(flags);
  return 0;
}

int shm_map(uint32_t caller_pid, struct capy_gen_handle handle,
            uint32_t req_perms, uint64_t *out_va) {
  uint64_t flags;
  struct shm_object *o;
  uint32_t allowed;
  size_t mslot = SHM_MAX_MAPPINGS;
  uint64_t va;
  struct process *proc;
  uint32_t pages;
  uint64_t vmm_flags;
  uint8_t mapped = 0u;

  if (!out_va || caller_pid == 0u) return CAPY_ERR_INVAL;
  if ((req_perms & ~SHM_PERM_VALID_MASK) != 0u) return CAPY_ERR_FLAGS;
  flags = si_lock();
  o = shm_lookup_locked(handle, 0);
  if (!o) {
    si_unlock(flags);
    return CAPY_ERR_STALE;
  }
  allowed = shm_perms_for_pid_locked(o, caller_pid);
  if ((allowed & SHM_PERM_MAP) == 0u || (req_perms & ~allowed) != 0u) {
    si_unlock(flags);
    return CAPY_ERR_ACCESS;
  }
  for (size_t i = 0u; i < SHM_MAX_MAPPINGS; ++i) {
    if (!g_maps[i].used) {
      mslot = i;
      break;
    }
  }
  if (mslot == SHM_MAX_MAPPINGS) {
    si_unlock(flags);
    return CAPY_ERR_NOMEM;
  }
  va = SHM_USER_MAP_BASE + (uint64_t)mslot * SHM_USER_MAP_STRIDE;
  pages = o->page_count;
  vmm_flags = VMM_PAGE_USER | VMM_PAGE_NX;
  if (req_perms & SHM_PERM_WRITE) vmm_flags |= VMM_PAGE_WRITE;

  uint32_t caller_cid = 0u;
  uint8_t dup_noted = 0u;
  uint8_t peer_charged = 0u;
  proc = process_by_pid(caller_pid);
  caller_cid = proc ? proc->container_id : 0u;
  /* Charge SHM mapped physical pages BEFORE mapping (zero double-charge):
   * - Same container as creator: already charged in shm_pages; if VMM maps
   *   the pages into as->rss_pages, note dup so sum_rss subtracts it once.
   * - Different container: charge/check caller container before mapping. */
  if (caller_cid != 0u && caller_cid != o->container_id) {
#if !defined(UNIT_TEST)
    if (proc && proc->address_space) {
      if (container_check_ram_alloc(caller_cid, pages) != 0) {
        si_unlock(flags);
        return CAPY_ERR_NOMEM;
      }
    } else
#endif
    {
      if (container_charge_shm_pages(caller_cid, pages) != 0) {
        si_unlock(flags);
        return CAPY_ERR_NOMEM;
      }
      peer_charged = 1u;
    }
  }
  if (proc && proc->address_space) {
#if !defined(UNIT_TEST)
    uint32_t mapped_i = 0u;
    for (; mapped_i < pages; ++mapped_i) {
      if (vmm_map_page(proc->address_space, va + (uint64_t)mapped_i * VMM_PAGE_SIZE,
                       o->frames[mapped_i], vmm_flags) != 0) {
        for (uint32_t j = 0u; j < mapped_i; ++j) {
          (void)vmm_unmap_page(proc->address_space,
                               va + (uint64_t)j * VMM_PAGE_SIZE);
        }
        if (peer_charged) container_uncharge_shm_pages(caller_cid, pages);
        si_unlock(flags);
        return CAPY_ERR_NOMEM;
      }
    }
    mapped = 1u;
    if (caller_cid != 0u && caller_cid == o->container_id) {
      container_shm_note_vmm_map(caller_cid, pages);
      dup_noted = 1u;
    }
#else
    (void)vmm_flags;
#endif
  }
  for (uint32_t i = 0u; i < pages; ++i) pmm_frame_refcount_inc(o->frames[i]);
  o->map_refs++;
  g_maps[mslot].used = 1u;
  g_maps[mslot].vmm_mapped = mapped;
  g_maps[mslot].dup_noted = dup_noted;
  g_maps[mslot].peer_charged = peer_charged;
  g_maps[mslot].pid = caller_pid;
  g_maps[mslot].container_id = caller_cid;
  g_maps[mslot].obj_idx = handle.id - 1u;
  g_maps[mslot].obj_gen = handle.generation;
  g_maps[mslot].perms = req_perms;
  g_maps[mslot].page_count = pages;
  g_maps[mslot].virt_addr = va;
  *out_va = va;
  si_unlock(flags);
  return 0;
}

static void shm_unmap_slot_locked(size_t mslot) {
  struct shm_mapping *m = &g_maps[mslot];
  struct shm_object *o;
  struct process *proc;
  if (!m->used) return;
  o = &g_shm[m->obj_idx];
  proc = process_by_pid(m->pid);
  if (m->vmm_mapped && proc && proc->address_space) {
#if !defined(UNIT_TEST)
    for (uint32_t i = 0u; i < m->page_count; ++i) {
      (void)vmm_unmap_page(proc->address_space,
                           m->virt_addr + (uint64_t)i * VMM_PAGE_SIZE);
    }
#endif
  }
  if (m->dup_noted && m->container_id != 0u) {
    container_shm_note_vmm_unmap(m->container_id, m->page_count);
  }
  if (m->peer_charged && m->container_id != 0u) {
    container_uncharge_shm_pages(m->container_id, m->page_count);
  }
  if (o->used && o->generation == m->obj_gen && o->frames) {
    for (uint32_t i = 0u; i < m->page_count && i < o->page_count; ++i) {
      (void)pmm_frame_refcount_dec(o->frames[i]);
    }
    if (o->map_refs > 0u) o->map_refs--;
    shm_try_reclaim_locked(o);
  }
  si_zero_mem(m, sizeof(*m));
}

int shm_unmap(uint32_t caller_pid, struct capy_gen_handle handle, uint64_t va) {
  uint64_t flags = si_lock();
  for (size_t i = 0u; i < SHM_MAX_MAPPINGS; ++i) {
    if (g_maps[i].used && g_maps[i].pid == caller_pid &&
        g_maps[i].obj_idx == (handle.id - 1u) &&
        g_maps[i].obj_gen == handle.generation &&
        g_maps[i].virt_addr == va && handle.id > 0u) {
      shm_unmap_slot_locked(i);
      si_unlock(flags);
      return 0;
    }
  }
  si_unlock(flags);
  return CAPY_ERR_STALE;
}

int shm_revoke(uint32_t caller_pid, struct capy_gen_handle handle) {
  uint64_t flags = si_lock();
  struct shm_object *o = shm_lookup_locked(handle, 1);
  if (!o) {
    si_unlock(flags);
    return CAPY_ERR_STALE;
  }
  if (!o->owner_alive || o->owner_pid != caller_pid) {
    si_unlock(flags);
    return CAPY_ERR_ACCESS;
  }
  o->revoked = 1u;
  o->owner_alive = 0u;
  si_zero_mem(o->grants, sizeof(o->grants));
  shm_try_reclaim_locked(o);
  si_unlock(flags);
  return 0;
}

int shm_get_frame(uint32_t caller_pid, struct capy_gen_handle handle,
                  uint64_t page_index, uint64_t *out_phys) {
  uint64_t flags;
  struct shm_object *o;
  if (!out_phys) return CAPY_ERR_INVAL;
  flags = si_lock();
  o = shm_lookup_locked(handle, 0);
  if (!o) {
    si_unlock(flags);
    return CAPY_ERR_STALE;
  }
  if (shm_perms_for_pid_locked(o, caller_pid) == 0u) {
    si_unlock(flags);
    return CAPY_ERR_ACCESS;
  }
  if (page_index >= o->page_count) {
    si_unlock(flags);
    return CAPY_ERR_BADSIZE;
  }
  *out_phys = o->frames[page_index];
  si_unlock(flags);
  return 0;
}

int shm_query_size(struct capy_gen_handle handle, uint64_t *out_size,
                   uint32_t *out_refs) {
  uint64_t flags = si_lock();
  struct shm_object *o = shm_lookup_locked(handle, 1);
  if (!o) {
    si_unlock(flags);
    return CAPY_ERR_STALE;
  }
  if (out_size) *out_size = o->size_bytes;
  if (out_refs) *out_refs = o->map_refs + (o->owner_alive ? 1u : 0u);
  si_unlock(flags);
  return 0;
}

int ipc_channel_create(uint32_t peer_a, uint32_t peer_b,
                       struct capy_gen_handle *out_handle) {
  uint64_t flags;
  if (!out_handle || peer_a == 0u || peer_b == 0u || peer_a == peer_b) {
    return CAPY_ERR_INVAL;
  }
  flags = si_lock();
  for (size_t i = 0u; i < IPC_MAX_CHANNELS; ++i) {
    if (!g_chans[i].used) {
      uint32_t gen = g_ipc_next_gen++;
      if (g_ipc_next_gen == 0u) g_ipc_next_gen = 1u;
      si_zero_mem(&g_chans[i], sizeof(g_chans[i]));
      g_chans[i].used = 1u;
      g_chans[i].generation = gen;
      g_chans[i].peer_a = peer_a;
      g_chans[i].peer_b = peer_b;
      g_chans[i].credit = IPC_RING_CAP;
      g_chans[i].next_seq = 1u;
      out_handle->id = (uint32_t)(i + 1u);
      out_handle->generation = gen;
      si_unlock(flags);
      return 0;
    }
  }
  si_unlock(flags);
  return CAPY_ERR_NOMEM;
}

static int ipc_validate_shm_ref_locked(uint32_t sender_pid, uint32_t receiver_pid,
                                       const struct capy_ipc_msg_hdr *msg) {
  struct capy_gen_handle sh;
  struct shm_object *o;
  if (msg->shm_id == 0u) {
    return (msg->offset == 0u && msg->length == 0u) ? 0 : CAPY_ERR_BADSIZE;
  }
  sh.id = msg->shm_id;
  sh.generation = msg->shm_gen;
  o = shm_lookup_locked(sh, 0);
  if (!o) return CAPY_ERR_STALE;
  if (shm_perms_for_pid_locked(o, sender_pid) == 0u ||
      shm_perms_for_pid_locked(o, receiver_pid) == 0u) {
    return CAPY_ERR_ACCESS;
  }
  if (msg->offset > o->size_bytes ||
      msg->length > (o->size_bytes - msg->offset)) {
    return CAPY_ERR_BADSIZE;
  }
  return 0;
}

int ipc_send(uint32_t sender_pid, struct capy_gen_handle ch,
             const struct capy_ipc_msg_hdr *msg, uint64_t *out_seq) {
  uint64_t flags;
  struct ipc_channel *c;
  uint32_t peer_pid;
  struct capy_ipc_msg_hdr copy;
  int rc;

  if (!msg) return CAPY_ERR_INVAL;
  if (msg->abi_version != CAPY_IPC_ABI_VERSION) return CAPY_ERR_NOSYS;
  if (msg->struct_size != (uint32_t)sizeof(*msg)) return CAPY_ERR_BADSIZE;
  if ((msg->flags & ~CAPY_IPC_FLAG_ACK) != 0u) return CAPY_ERR_FLAGS;

  flags = si_lock();
  c = ipc_lookup_locked(ch);
  if (!c || c->closed) {
    si_unlock(flags);
    return CAPY_ERR_STALE;
  }
  if (c->canceled) {
    si_unlock(flags);
    return CAPY_ERR_CANCELED;
  }
  if (sender_pid != c->peer_a && sender_pid != c->peer_b) {
    si_unlock(flags);
    return CAPY_ERR_ACCESS;
  }
  peer_pid = (sender_pid == c->peer_a) ? c->peer_b : c->peer_a;
  rc = ipc_validate_shm_ref_locked(sender_pid, peer_pid, msg);
  if (rc != 0) {
    si_unlock(flags);
    return rc;
  }
  if (c->count >= IPC_RING_CAP || c->credit == 0u) {
    si_unlock(flags);
    return CAPY_ERR_AGAIN;
  }
  copy = *msg;
  copy.seq = c->next_seq++;
  c->ring[c->tail].hdr = copy;
  __atomic_store_n(&c->ring[c->tail].ready, 1u, __ATOMIC_RELEASE);
  c->tail = (c->tail + 1u) % IPC_RING_CAP;
  c->count++;
  c->credit--;
  if (out_seq) *out_seq = copy.seq;
  si_unlock(flags);
  return 0;
}

int ipc_recv(uint32_t receiver_pid, struct capy_gen_handle ch,
             struct capy_ipc_msg_hdr *out_msg) {
  uint64_t flags;
  struct ipc_channel *c;
  struct ipc_slot *slot;
  if (!out_msg) return CAPY_ERR_INVAL;
  flags = si_lock();
  c = ipc_lookup_locked(ch);
  if (!c || c->closed) {
    si_unlock(flags);
    return CAPY_ERR_STALE;
  }
  if (c->canceled) {
    si_unlock(flags);
    return CAPY_ERR_CANCELED;
  }
  if (receiver_pid != c->peer_a && receiver_pid != c->peer_b) {
    si_unlock(flags);
    return CAPY_ERR_ACCESS;
  }
  if (c->count == 0u) {
    si_unlock(flags);
    return CAPY_ERR_AGAIN;
  }
  slot = &c->ring[c->head];
  if (__atomic_load_n(&slot->ready, __ATOMIC_ACQUIRE) == 0u) {
    si_unlock(flags);
    return CAPY_ERR_AGAIN;
  }
  *out_msg = slot->hdr;
  __atomic_store_n(&slot->ready, 0u, __ATOMIC_RELEASE);
  c->head = (c->head + 1u) % IPC_RING_CAP;
  c->count--;
  if ((out_msg->flags & CAPY_IPC_FLAG_ACK) == 0u && c->credit < IPC_RING_CAP) {
    c->credit++;
  }
  si_unlock(flags);
  return 0;
}

int ipc_ack_buffer(uint32_t receiver_pid, struct capy_gen_handle ch,
                   uint64_t seq) {
  uint64_t flags = si_lock();
  struct ipc_channel *c = ipc_lookup_locked(ch);
  if (!c || c->closed) {
    si_unlock(flags);
    return CAPY_ERR_STALE;
  }
  if (receiver_pid != c->peer_a && receiver_pid != c->peer_b) {
    si_unlock(flags);
    return CAPY_ERR_ACCESS;
  }
  if (seq == 0u || seq <= c->last_acked_seq || seq >= c->next_seq) {
    si_unlock(flags);
    return CAPY_ERR_INVAL;
  }
  c->last_acked_seq = seq;
  if (c->credit < IPC_RING_CAP) c->credit++;
  si_unlock(flags);
  return 0;
}

int ipc_channel_cancel(uint32_t caller_pid, struct capy_gen_handle ch) {
  uint64_t flags = si_lock();
  struct ipc_channel *c = ipc_lookup_locked(ch);
  if (!c) {
    si_unlock(flags);
    return CAPY_ERR_STALE;
  }
  if (caller_pid != c->peer_a && caller_pid != c->peer_b) {
    si_unlock(flags);
    return CAPY_ERR_ACCESS;
  }
  __atomic_store_n(&c->canceled, 1u, __ATOMIC_RELEASE);
  si_unlock(flags);
  return 0;
}

int ipc_channel_close(uint32_t caller_pid, struct capy_gen_handle ch) {
  uint64_t flags = si_lock();
  struct ipc_channel *c = ipc_lookup_locked(ch);
  if (!c) {
    si_unlock(flags);
    return CAPY_ERR_STALE;
  }
  if (caller_pid != c->peer_a && caller_pid != c->peer_b) {
    si_unlock(flags);
    return CAPY_ERR_ACCESS;
  }
  si_zero_mem(c, sizeof(*c));
  si_unlock(flags);
  return 0;
}

void shm_ipc_on_process_exit(uint32_t pid) {
  uint64_t flags;
  if (pid == 0u) return;
  flags = si_lock();
  for (size_t i = 0u; i < SHM_MAX_MAPPINGS; ++i) {
    if (g_maps[i].used && g_maps[i].pid == pid) shm_unmap_slot_locked(i);
  }
  for (size_t i = 0u; i < SHM_MAX_OBJECTS; ++i) {
    if (!g_shm[i].used) continue;
    for (size_t g = 0u; g < SHM_MAX_GRANTS; ++g) {
      if (g_shm[i].grants[g].used && g_shm[i].grants[g].pid == pid) {
        g_shm[i].grants[g].used = 0u;
        g_shm[i].grants[g].pid = 0u;
        g_shm[i].grants[g].perms = 0u;
      }
    }
    if (g_shm[i].owner_alive && g_shm[i].owner_pid == pid) {
      g_shm[i].revoked = 1u;
      g_shm[i].owner_alive = 0u;
      si_zero_mem(g_shm[i].grants, sizeof(g_shm[i].grants));
      shm_try_reclaim_locked(&g_shm[i]);
    }
  }
  for (size_t i = 0u; i < IPC_MAX_CHANNELS; ++i) {
    if (g_chans[i].used &&
        (g_chans[i].peer_a == pid || g_chans[i].peer_b == pid)) {
      g_chans[i].canceled = 1u;
      g_chans[i].closed = 1u;
    }
  }
  si_unlock(flags);
  {
    extern void capy_ipc_origin_on_process_exit(uint32_t pid) __attribute__((weak));
    if (capy_ipc_origin_on_process_exit) capy_ipc_origin_on_process_exit(pid);
  }
}

void shm_ipc_stats_get(struct shm_ipc_stats *out) {
  uint64_t flags;
  if (!out) return;
  si_zero_mem(out, sizeof(*out));
  flags = si_lock();
  for (size_t i = 0u; i < SHM_MAX_OBJECTS; ++i) {
    if (g_shm[i].used) {
      out->active_objects++;
      out->total_pages_charged += g_shm[i].page_count;
    }
  }
  for (size_t i = 0u; i < SHM_MAX_MAPPINGS; ++i) {
    if (g_maps[i].used) out->active_mappings++;
  }
  for (size_t i = 0u; i < IPC_MAX_CHANNELS; ++i) {
    if (g_chans[i].used && !g_chans[i].closed) out->active_channels++;
  }
  si_unlock(flags);
}

#if !defined(UNIT_TEST)
static int64_t sys_shm_create(struct syscall_frame *f) {
  struct process *p = process_current();
  struct capy_gen_handle h;
  int rc;
  if (!f || !p) return CAPY_ERR_INVAL;
  if (!vmm_prepare_user_write(f->rdx, sizeof(h))) return CAPY_ERR_FAULT;
  rc = shm_create(p->pid, p->container_id, f->rdi, (uint32_t)f->rsi, &h);
  if (rc != 0) return rc;
  *(struct capy_gen_handle *)(uintptr_t)f->rdx = h;
  return 0;
}

static int64_t sys_shm_map(struct syscall_frame *f) {
  struct process *p = process_current();
  struct capy_gen_handle h;
  uint64_t va = 0u;
  int rc;
  if (!f || !p) return CAPY_ERR_INVAL;
  if (!vmm_prepare_user_write(f->r10, sizeof(va))) return CAPY_ERR_FAULT;
  h.id = (uint32_t)f->rdi;
  h.generation = (uint32_t)f->rsi;
  rc = shm_map(p->pid, h, (uint32_t)f->rdx, &va);
  if (rc != 0) return rc;
  *(uint64_t *)(uintptr_t)f->r10 = va;
  return 0;
}

static int64_t sys_shm_unmap(struct syscall_frame *f) {
  struct process *p = process_current();
  struct capy_gen_handle h;
  if (!f || !p) return CAPY_ERR_INVAL;
  h.id = (uint32_t)f->rdi;
  h.generation = (uint32_t)f->rsi;
  return shm_unmap(p->pid, h, f->rdx);
}

static int64_t sys_ipc_send(struct syscall_frame *f) {
  struct process *p = process_current();
  struct capy_gen_handle ch;
  struct capy_ipc_msg_hdr local;
  if (!f || !p || !p->address_space) return CAPY_ERR_INVAL;
  if (!vmm_user_range_accessible(p->address_space, f->rdx, sizeof(local), 0)) {
    return CAPY_ERR_FAULT;
  }
  local = *(const struct capy_ipc_msg_hdr *)(uintptr_t)f->rdx;
  ch.id = (uint32_t)f->rdi;
  ch.generation = (uint32_t)f->rsi;
  return ipc_send(p->pid, ch, &local, NULL);
}

static int64_t sys_ipc_recv(struct syscall_frame *f) {
  struct process *p = process_current();
  struct capy_gen_handle ch;
  struct capy_ipc_msg_hdr local;
  int rc;
  if (!f || !p) return CAPY_ERR_INVAL;
  if (!vmm_prepare_user_write(f->rdx, sizeof(local))) return CAPY_ERR_FAULT;
  ch.id = (uint32_t)f->rdi;
  ch.generation = (uint32_t)f->rsi;
  rc = ipc_recv(p->pid, ch, &local);
  if (rc != 0) return rc;
  *(struct capy_ipc_msg_hdr *)(uintptr_t)f->rdx = local;
  return 0;
}

void syscall_shm_ipc_register(void) {
  shm_ipc_init();
  syscall_register(SYS_SHM_CREATE, sys_shm_create);
  syscall_register(SYS_SHM_MAP, sys_shm_map);
  syscall_register(SYS_SHM_UNMAP, sys_shm_unmap);
  syscall_register(SYS_IPC_SEND, sys_ipc_send);
  syscall_register(SYS_IPC_RECV, sys_ipc_recv);
}
#else
void syscall_shm_ipc_register(void) { shm_ipc_init(); }
#endif
