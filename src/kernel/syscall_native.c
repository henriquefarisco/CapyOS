#include "kernel/syscall_native.h"

#include "fs/vfs.h"
#include "kernel/container.h"
#include "kernel/process.h"
#include "memory/vmm.h"

#include <stddef.h>
#include <stdint.h>

#define NATIVE_PATH_MAX 256u
#define NATIVE_AUDIO_FREQ_MIN 20u
#define NATIVE_AUDIO_FREQ_MAX 20000u
#define NATIVE_AUDIO_DUR_MAX_MS 10000u
#define NATIVE_AUDIO_GAIN_MAX 32768u
#define NATIVE_AUDIO_PCM_MAX (2u * 1024u * 1024u)

static const struct syscall_native_ops *g_native_ops = NULL;
static uint8_t g_native_audio_pcm_buf[NATIVE_AUDIO_PCM_MAX];

static int copy_user_path(const char *user_path, char *out, size_t out_cap) {
  size_t i;
  if (!user_path || !out || out_cap < 2u) return -1;
  for (i = 0u; i + 1u < out_cap; ++i) {
    char ch = user_path[i];
    out[i] = ch;
    if (ch == '\0') return 0;
  }
  out[out_cap - 1u] = '\0';
  return -1;
}

static void fill_stat_from_vfs(const struct vfs_stat *st,
                               struct capy_stat *out) {
  out->size = st->size;
  out->ino = st->ino;
  out->uid = st->uid;
  out->gid = st->gid;
  out->mode = st->mode;
  out->perm = st->perm;
  out->reserved = 0u;
}

void syscall_native_install_ops(const struct syscall_native_ops *ops) {
  g_native_ops = ops;
}

const struct syscall_native_ops *syscall_native_get_ops(void) {
  return g_native_ops;
}

int64_t sys_native_stat(struct syscall_frame *f) {
  const char *user_path = f ? (const char *)f->rdi : NULL;
  struct capy_stat *out = f ? (struct capy_stat *)f->rsi : NULL;
  struct process *proc = process_current();
  struct vfs_stat st;
  char kpath[NATIVE_PATH_MAX];
  if (!proc || !user_path || !out) return -1;
  if (proc->container_id != 0u &&
      !container_check_cap(proc->container_id, CONTAINER_CAP_VFS_READ)) {
    return -1;
  }
  if (!vmm_prepare_user_write((uint64_t)(uintptr_t)out, sizeof(*out))) {
    return -1;
  }
  if (copy_user_path(user_path, kpath, sizeof(kpath)) != 0) return -1;
  if (vfs_stat_path(kpath, &st) != 0) return -1;
  fill_stat_from_vfs(&st, out);
  return 0;
}

int64_t sys_native_fstat(struct syscall_frame *f) {
  int fd = f ? (int)f->rdi : -1;
  struct capy_stat *out = f ? (struct capy_stat *)f->rsi : NULL;
  struct process *proc = process_current();
  struct file *file;
  struct inode *ino;
  struct vfs_stat st;
  if (!proc || !out || fd < 0 || fd >= PROCESS_FD_MAX) return -1;
  if (proc->container_id != 0u &&
      !container_check_cap(proc->container_id, CONTAINER_CAP_VFS_READ)) {
    return -1;
  }
  if (!vmm_prepare_user_write((uint64_t)(uintptr_t)out, sizeof(*out))) {
    return -1;
  }
  if (proc->fds[fd].type != FD_TYPE_VFS) return -1;
  file = (struct file *)proc->fds[fd].private_data;
  if (!file || !file->dentry || !file->dentry->inode) return -1;
  ino = file->dentry->inode;
  st.ino = ino->ino;
  st.size = ino->size;
  st.uid = ino->uid;
  st.gid = ino->gid;
  st.mode = ino->mode;
  st.perm = ino->perm;
  fill_stat_from_vfs(&st, out);
  return 0;
}

int64_t sys_native_lseek(struct syscall_frame *f) {
  int fd = f ? (int)f->rdi : -1;
  int64_t offset = f ? (int64_t)f->rsi : 0;
  int whence = f ? (int)f->rdx : -1;
  struct process *proc = process_current();
  struct file *file;
  int64_t base;
  int64_t target;
  if (!proc || fd < 0 || fd >= PROCESS_FD_MAX) return -1;
  if (proc->fds[fd].type != FD_TYPE_VFS) return -1;
  file = (struct file *)proc->fds[fd].private_data;
  if (!file || !file->dentry || !file->dentry->inode) return -1;

  if (whence == CAPY_SEEK_SET) {
    base = 0;
  } else if (whence == CAPY_SEEK_CUR) {
    if (file->position > (uint64_t)INT64_MAX) return -1;
    base = (int64_t)file->position;
  } else if (whence == CAPY_SEEK_END) {
    if (file->dentry->inode->size > (uint64_t)INT64_MAX) return -1;
    base = (int64_t)file->dentry->inode->size;
  } else {
    return -1;
  }

  if ((offset > 0 && base > INT64_MAX - offset) ||
      (offset < 0 && base < -offset)) {
    return -1;
  }
  target = base + offset;
  if (target < 0) return -1;
  if (vfs_seek(file, (uint64_t)target) != 0) return -1;
  proc->fds[fd].offset = (uint64_t)target;
  return target;
}

int64_t sys_clock_monotonic_us(struct syscall_frame *f) {
  (void)f;
  if (!g_native_ops || !g_native_ops->clock_monotonic_us) return -1;
  return (int64_t)g_native_ops->clock_monotonic_us();
}

int64_t sys_audio_tone(struct syscall_frame *f) {
  uint32_t freq_hz;
  uint32_t duration_ms;
  uint32_t gain_q15;
  uint32_t app_id;
  if (!f || !g_native_ops || !g_native_ops->audio_tone) return -1;
  freq_hz = (uint32_t)f->rdi;
  duration_ms = (uint32_t)f->rsi;
  gain_q15 = (uint32_t)f->rdx;
  app_id = (uint32_t)f->r10;
  if (freq_hz < NATIVE_AUDIO_FREQ_MIN || freq_hz > NATIVE_AUDIO_FREQ_MAX) {
    return -1;
  }
  if (duration_ms == 0u || duration_ms > NATIVE_AUDIO_DUR_MAX_MS) return -1;
  if (gain_q15 > NATIVE_AUDIO_GAIN_MAX) return -1;
  return g_native_ops->audio_tone(freq_hz, duration_ms, gain_q15, app_id);
}

int64_t sys_audio_status(struct syscall_frame *f) {
  struct capy_audio_status_abi *out =
      f ? (struct capy_audio_status_abi *)f->rdi : NULL;
  if (!out || !g_native_ops || !g_native_ops->audio_status) return -1;
  if (!vmm_prepare_user_write((uint64_t)(uintptr_t)out, sizeof(*out))) {
    return -1;
  }
  return g_native_ops->audio_status(out);
}

int64_t sys_container_self(struct syscall_frame *f) {
  struct capy_container_info_abi *out =
      f ? (struct capy_container_info_abi *)f->rdi : NULL;
  struct process *proc = process_current();
  if (!proc || !out || !g_native_ops || !g_native_ops->container_self) {
    return -1;
  }
  if (!vmm_prepare_user_write((uint64_t)(uintptr_t)out, sizeof(*out))) {
    return -1;
  }
  return g_native_ops->container_self(proc->pid, proc->container_id, out);
}

int64_t sys_audio_pcm_play(struct syscall_frame *f) {
  const uint8_t *user_wav = f ? (const uint8_t *)f->rdi : NULL;
  size_t wav_len = f ? (size_t)f->rsi : 0u;
  uint32_t app_id = f ? (uint32_t)f->rdx : 0u;
  size_t i;
  uint64_t addr;
  if (!f || !g_native_ops || !g_native_ops->audio_pcm_play) return -1;
  if (wav_len == 0u) {
    return g_native_ops->audio_pcm_play(app_id, NULL, 0u);
  }
  if (!user_wav || wav_len < 44u || wav_len > NATIVE_AUDIO_PCM_MAX) return -1;
  addr = (uint64_t)(uintptr_t)user_wav;
  if (addr >= 0x0000800000000000ULL ||
      wav_len > (size_t)(0x0000800000000000ULL - addr)) {
    return -1;
  }
  for (i = 0u; i < wav_len; ++i) {
    g_native_audio_pcm_buf[i] = user_wav[i];
  }
  return g_native_ops->audio_pcm_play(app_id, g_native_audio_pcm_buf, wav_len);
}

int64_t sys_query_caps(struct syscall_frame *f) {
  struct capy_caps_info_abi *out =
      f ? (struct capy_caps_info_abi *)f->rdi : NULL;
  struct capy_caps_info_abi local;
  uint64_t addr;
  uint32_t req_ver, req_size, req_flags;
  size_t i;
  uint8_t *dst;
  const uint8_t *src;
  if (!f || !out) return CAPY_ERR_FAULT;
  addr = (uint64_t)(uintptr_t)out;
  if (addr >= 0x0000800000000000ULL ||
      sizeof(*out) > (size_t)(0x0000800000000000ULL - addr)) {
    return CAPY_ERR_FAULT;
  }
  if (!vmm_prepare_user_write(addr, sizeof(uint32_t) * 3u)) {
    return CAPY_ERR_FAULT;
  }
  req_ver = out->abi_version;
  req_size = out->struct_size;
  req_flags = out->flags;
  if (req_size < (uint32_t)sizeof(local)) return CAPY_ERR_BADSIZE;
  if (req_ver != CAPY_CAPS_ABI_VERSION) return CAPY_ERR_NOSYS;
  if (req_flags != 0u) return CAPY_ERR_FLAGS;
  if (!vmm_prepare_user_write(addr, sizeof(local))) return CAPY_ERR_FAULT;
  if (!g_native_ops || !g_native_ops->query_caps) return CAPY_ERR_NOSYS;

  dst = (uint8_t *)&local;
  for (i = 0u; i < sizeof(local); ++i) dst[i] = 0u;
  local.abi_version = CAPY_CAPS_ABI_VERSION;
  local.struct_size = (uint32_t)sizeof(local);
  local.syscall_count = (uint32_t)SYSCALL_COUNT;
  if (g_native_ops->query_caps(&local) != 0) return CAPY_ERR_GENERIC;
  local.abi_version = CAPY_CAPS_ABI_VERSION;
  local.struct_size = (uint32_t)sizeof(local);
  local.flags = 0u;
  local.syscall_count = (uint32_t)SYSCALL_COUNT;

  dst = (uint8_t *)out;
  src = (const uint8_t *)&local;
  for (i = 0u; i < sizeof(local); ++i) dst[i] = src[i];
  return 0;
}

void syscall_native_register_handlers(void) {
  syscall_register(SYS_STAT, sys_native_stat);
  syscall_register(SYS_FSTAT, sys_native_fstat);
  syscall_register(SYS_LSEEK, sys_native_lseek);
  syscall_register(SYS_CLOCK_MONOTONIC_US, sys_clock_monotonic_us);
  syscall_register(SYS_AUDIO_TONE, sys_audio_tone);
  syscall_register(SYS_AUDIO_STATUS, sys_audio_status);
  syscall_register(SYS_CONTAINER_SELF, sys_container_self);
  syscall_register(SYS_AUDIO_PCM_PLAY, sys_audio_pcm_play);
  syscall_register(SYS_QUERY_CAPS, sys_query_caps);
  {
    extern void syscall_audio_stream_register(void) __attribute__((weak));
    if (syscall_audio_stream_register) syscall_audio_stream_register();
  }
}
