/* P05 (Etapa 16B): dup, dup2, rename, per-process cwd/chdir/getcwd,
 * allowlisted ioctl, and OFD refcounting for shared VFS offsets. */
#include "kernel/syscall_vfs_ext.h"

#include "fs/vfs.h"
#include "kernel/container.h"
#include "kernel/pipe.h"
#include "kernel/process.h"
#include "kernel/syscall.h"
#include "kernel/syscall_native_abi.h"
#include "kernel/syscall_numbers.h"
#include "memory/vmm.h"

#include <stddef.h>
#include <stdint.h>

#define VFS_OFD_MAX 512u

struct vfs_ofd_slot {
  void *file;
  uint32_t refs;
};

static struct vfs_ofd_slot g_ofd[VFS_OFD_MAX];
static volatile unsigned char g_ofd_lock = 0;

static inline uint64_t ve_lock(void) {
  uint64_t flags = 0;
#if defined(__x86_64__) && !defined(UNIT_TEST)
  __asm__ volatile("pushfq; popq %0; cli" : "=r"(flags) :: "memory");
#endif
  while (__atomic_test_and_set(&g_ofd_lock, __ATOMIC_ACQUIRE)) {
#if defined(__x86_64__) && !defined(UNIT_TEST)
    __asm__ volatile("pause" ::: "memory");
#endif
  }
  return flags;
}

static inline void ve_unlock(uint64_t flags) {
  __atomic_clear(&g_ofd_lock, __ATOMIC_RELEASE);
#if defined(__x86_64__) && !defined(UNIT_TEST)
  if (flags & 0x200u) __asm__ volatile("sti" ::: "memory");
#else
  (void)flags;
#endif
}

void vfs_ext_ofd_init(void) {
  uint64_t flags = ve_lock();
  size_t i;
  for (i = 0u; i < VFS_OFD_MAX; ++i) {
    g_ofd[i].file = NULL;
    g_ofd[i].refs = 0u;
  }
  ve_unlock(flags);
}

int vfs_ext_ofd_ref(void *vfs_file) {
  uint64_t flags;
  size_t i;
  size_t free_idx = VFS_OFD_MAX;
  int rc = -1;
  if (!vfs_file) return -1;
  flags = ve_lock();
  for (i = 0u; i < VFS_OFD_MAX; ++i) {
    if (g_ofd[i].file == vfs_file && g_ofd[i].refs > 0u) {
      g_ofd[i].refs++;
      rc = 0;
      goto out;
    }
    if (free_idx == VFS_OFD_MAX && g_ofd[i].refs == 0u) free_idx = i;
  }
  if (free_idx < VFS_OFD_MAX) {
    /* First dup/fork on an opened file transitions implicit ref=1 -> ref=2. */
    g_ofd[free_idx].file = vfs_file;
    g_ofd[free_idx].refs = 2u;
    rc = 0;
  }
out:
  ve_unlock(flags);
  return rc;
}

int vfs_ext_ofd_release(void *vfs_file) {
  uint64_t flags;
  size_t i;
  int should_close = 1;
  if (!vfs_file) return 0;
  flags = ve_lock();
  for (i = 0u; i < VFS_OFD_MAX; ++i) {
    if (g_ofd[i].file == vfs_file && g_ofd[i].refs > 0u) {
      g_ofd[i].refs--;
      if (g_ofd[i].refs == 0u) {
        g_ofd[i].file = NULL;
        should_close = 1;
      } else {
        should_close = 0;
      }
      break;
    }
  }
  ve_unlock(flags);
  return should_close;
}

int vfs_ext_normalize_path(const char *cwd, const char *path,
                           char *out, size_t out_cap) {
  char joined[PROCESS_ARG_MAX * 2u];
  size_t jlen = 0u;
  size_t seg_ends[64];
  size_t depth = 0u;
  size_t i = 0u;
  size_t out_len = 0u;

  if (!path || path[0] == '\0' || !out || out_cap < 2u) return -1;
  if (path[0] == '/') {
    while (path[i] != '\0') {
      if (jlen + 1u >= sizeof(joined)) return -1;
      joined[jlen++] = path[i++];
    }
  } else {
    const char *base = (cwd && cwd[0] == '/') ? cwd : "/";
    while (base[i] != '\0') {
      if (jlen + 2u >= sizeof(joined)) return -1;
      joined[jlen++] = base[i++];
    }
    if (jlen == 0u || joined[jlen - 1u] != '/') joined[jlen++] = '/';
    i = 0u;
    while (path[i] != '\0') {
      if (jlen + 1u >= sizeof(joined)) return -1;
      joined[jlen++] = path[i++];
    }
  }
  joined[jlen] = '\0';

  out[0] = '/';
  out_len = 1u;
  i = 0u;
  while (i < jlen) {
    size_t start;
    size_t slen;
    while (i < jlen && joined[i] == '/') i++;
    if (i >= jlen) break;
    start = i;
    while (i < jlen && joined[i] != '/') i++;
    slen = i - start;
    if (slen == 1u && joined[start] == '.') continue;
    if (slen == 2u && joined[start] == '.' && joined[start + 1u] == '.') {
      if (depth > 0u) {
        depth--;
        out_len = depth > 0u ? seg_ends[depth - 1u] : 1u;
      }
      continue;
    }
    if (depth >= 64u) return -1;
    if (out_len > 1u) {
      if (out_len + 1u >= out_cap) return -1;
      out[out_len++] = '/';
    }
    if (out_len + slen >= out_cap) return -1;
    for (size_t k = 0u; k < slen; ++k) out[out_len++] = joined[start + k];
    seg_ends[depth++] = out_len;
  }
  out[out_len] = '\0';
  return 0;
}

#ifndef UNIT_TEST
static int ve_copy_user_cstr(const char *uptr, char *dst, size_t cap) {
  size_t i;
  struct vmm_address_space *as = vmm_current_address_space();
  if (!uptr || !dst || cap == 0u) return -1;
  for (i = 0u; i + 1u < cap; ++i) {
    if (!vmm_user_range_accessible(as, (uint64_t)(uintptr_t)(uptr + i), 1u, 0)) {
      return -1;
    }
    dst[i] = uptr[i];
    if (dst[i] == '\0') return 0;
  }
  dst[cap - 1u] = '\0';
  return -1;
}

static uint32_t ve_count_open_fds(const struct process *proc) {
  uint32_t count = 0u;
  int fd;
  for (fd = 3; fd < PROCESS_FD_MAX; ++fd) {
    if (proc->fds[fd].type != FD_TYPE_FREE) count++;
  }
  return count;
}

extern int socket_ref(int fd) __attribute__((weak));

static int ve_dup_supported(const struct file_descriptor *src) {
  if (!src) return 0;
  if (src->type == FD_TYPE_VFS) return src->private_data != NULL;
  if (src->type == FD_TYPE_PIPE) return 1;
  if (src->type == FD_TYPE_SOCKET) return socket_ref != NULL;
  return 0;
}

static int ve_clone_slot_into(struct process *proc, int oldfd, int newfd) {
  struct file_descriptor *src = &proc->fds[oldfd];
  uint32_t keep_gen = proc->fds[newfd].fd_gen;
  if (keep_gen == 0u) keep_gen = 1u;
  if (src->type == FD_TYPE_VFS && src->private_data) {
    if (vfs_ext_ofd_ref(src->private_data) != 0) return CAPY_ERR_NOMEM;
  } else if (src->type == FD_TYPE_PIPE) {
    int pipe_id = (int)(intptr_t)src->private_data;
    int rc = (src->flags & FD_PIPE_FLAG_WRITE) ? pipe_ref_write(pipe_id)
                                               : pipe_ref_read(pipe_id);
    if (rc != 0) return CAPY_ERR_INVAL;
  } else if (src->type == FD_TYPE_SOCKET && socket_ref) {
    int kfd = (int)(intptr_t)src->private_data;
    if (socket_ref(kfd) != 0) return CAPY_ERR_INVAL;
  } else {
    return CAPY_ERR_NOSYS;
  }
  proc->fds[newfd] = *src;
  proc->fds[newfd].fd_gen = keep_gen;
  proc->fds[newfd].flags &= ~FD_FLAG_CLOEXEC;
  return newfd;
}

static int64_t sys_dup_impl(struct syscall_frame *f) {
  struct process *proc = process_current();
  int oldfd = (int)f->rdi;
  int newfd;
  if (!proc || oldfd < 0 || oldfd >= PROCESS_FD_MAX) return CAPY_ERR_INVAL;
  if (proc->fds[oldfd].type == FD_TYPE_FREE) return CAPY_ERR_INVAL;
  if (!ve_dup_supported(&proc->fds[oldfd])) return CAPY_ERR_NOSYS;
  newfd = process_fd_alloc(proc);
  if (newfd < 0) return CAPY_ERR_NOMEM;
  return (int64_t)ve_clone_slot_into(proc, oldfd, newfd);
}

static int64_t sys_dup2_impl(struct syscall_frame *f) {
  struct process *proc = process_current();
  int oldfd = (int)f->rdi;
  int newfd = (int)f->rsi;
  if (!proc || oldfd < 0 || oldfd >= PROCESS_FD_MAX ||
      newfd < 0 || newfd >= PROCESS_FD_MAX) {
    return CAPY_ERR_INVAL;
  }
  if (proc->fds[oldfd].type == FD_TYPE_FREE) return CAPY_ERR_INVAL;
  if (oldfd == newfd) return (int64_t)newfd;
  if (!ve_dup_supported(&proc->fds[oldfd])) return CAPY_ERR_NOSYS;
  if (proc->fds[newfd].type == FD_TYPE_FREE && newfd >= 3 &&
      proc->container_id != 0u &&
      !container_check_fd_limit(proc->container_id, ve_count_open_fds(proc))) {
    return CAPY_ERR_NOMEM;
  }
  if (proc->fds[newfd].type != FD_TYPE_FREE) process_fd_free(proc, newfd);
  return (int64_t)ve_clone_slot_into(proc, oldfd, newfd);
}

static int64_t sys_rename_impl(struct syscall_frame *f) {
  struct process *proc = process_current();
  char raw_src[PROCESS_ARG_MAX], raw_dst[PROCESS_ARG_MAX];
  char src[PROCESS_ARG_MAX], dst[PROCESS_ARG_MAX];
  if (!proc) return -1;
  if (ve_copy_user_cstr((const char *)f->rdi, raw_src, sizeof(raw_src)) != 0 ||
      ve_copy_user_cstr((const char *)f->rsi, raw_dst, sizeof(raw_dst)) != 0) {
    return -1;
  }
  if (vfs_ext_normalize_path(proc->cwd, raw_src, src, sizeof(src)) != 0 ||
      vfs_ext_normalize_path(proc->cwd, raw_dst, dst, sizeof(dst)) != 0) {
    return -1;
  }
  return vfs_rename(src, dst) == 0 ? 0 : -1;
}

static int64_t sys_getcwd_impl(struct syscall_frame *f) {
  struct process *proc = process_current();
  char *ubuf = (char *)f->rdi;
  size_t cap = (size_t)f->rsi;
  const char *cwd;
  size_t len = 0u;
  if (!proc || !ubuf || cap < 2u) return -1;
  cwd = proc->cwd[0] ? proc->cwd : "/";
  while (cwd[len] != '\0') len++;
  if (len + 1u > cap) return CAPY_ERR_BADSIZE;
  if (!vmm_prepare_user_write((uint64_t)(uintptr_t)ubuf, len + 1u)) return -1;
  for (size_t i = 0u; i <= len; ++i) ubuf[i] = cwd[i];
  return (int64_t)len;
}

static int64_t sys_chdir_impl(struct syscall_frame *f) {
  struct process *proc = process_current();
  char raw[PROCESS_ARG_MAX];
  char norm[PROCESS_ARG_MAX];
  struct vfs_stat st;
  size_t i;
  if (!proc) return -1;
  if (ve_copy_user_cstr((const char *)f->rdi, raw, sizeof(raw)) != 0) return -1;
  if (vfs_ext_normalize_path(proc->cwd, raw, norm, sizeof(norm)) != 0) return -1;
  if (vfs_stat_path(norm, &st) != 0 || st.mode != VFS_MODE_DIR) return -1;
  for (i = 0u; norm[i] != '\0' && i + 1u < sizeof(proc->cwd); ++i) {
    proc->cwd[i] = norm[i];
  }
  proc->cwd[i] = '\0';
  return 0;
}

static int64_t sys_ioctl_impl(struct syscall_frame *f) {
  struct process *proc = process_current();
  int fd = (int)f->rdi;
  uint64_t req = f->rsi;
  int *uout = (int *)f->rdx;
  if (!proc || fd < 0 || fd >= PROCESS_FD_MAX) return CAPY_ERR_INVAL;
  if (proc->fds[fd].type == FD_TYPE_FREE) return CAPY_ERR_INVAL;
  if (req != CAPY_IOCTL_FIONREAD) return CAPY_ERR_NOSYS;
  if (!uout || !vmm_prepare_user_write((uint64_t)(uintptr_t)uout, sizeof(*uout))) {
    return CAPY_ERR_FAULT;
  }
  if (proc->fds[fd].type == FD_TYPE_VFS && proc->fds[fd].private_data) {
    struct file *fp = (struct file *)proc->fds[fd].private_data;
    uint64_t sz = (fp->dentry && fp->dentry->inode) ? fp->dentry->inode->size : 0ULL;
    uint64_t rem = sz > fp->position ? (sz - fp->position) : 0ULL;
    *uout = rem > 0x7FFFFFFFULL ? 0x7FFFFFFF : (int)rem;
    return 0;
  }
  *uout = 0;
  return 0;
}

void syscall_vfs_ext_register(void) {
  syscall_register(SYS_DUP, sys_dup_impl);
  syscall_register(SYS_DUP2, sys_dup2_impl);
  syscall_register(SYS_RENAME, sys_rename_impl);
  syscall_register(SYS_GETCWD, sys_getcwd_impl);
  syscall_register(SYS_CHDIR, sys_chdir_impl);
  syscall_register(SYS_IOCTL, sys_ioctl_impl);
}
#else
void syscall_vfs_ext_register(void) {}
#endif
