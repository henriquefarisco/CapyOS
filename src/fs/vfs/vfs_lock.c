#include "fs/vfs.h"
#include "kernel/scheduler.h"
#include "kernel/spinlock.h"
#include "kernel/task.h"

#ifdef UNIT_TEST
void vfs_io_lock(void) {}
void vfs_io_unlock(void) {}
int vfs_io_is_contended(void) { return 0; }
#else
static struct mutex g_vfs_io_mutex = MUTEX_INIT;
static struct task *volatile g_vfs_io_owner = NULL;
static volatile uint32_t g_vfs_io_depth = 0;

void vfs_io_lock(void) {
  struct task *cur = task_current();
  if (!scheduler_running() || !cur) {
    return;
  }
  if (g_vfs_io_owner == cur) {
    ++g_vfs_io_depth;
    return;
  }
  mutex_lock(&g_vfs_io_mutex);
  g_vfs_io_owner = cur;
  g_vfs_io_depth = 1u;
}

void vfs_io_unlock(void) {
  struct task *cur = task_current();
  if (!cur || g_vfs_io_owner != cur) {
    return;
  }
  if (g_vfs_io_depth > 1u) {
    --g_vfs_io_depth;
    return;
  }
  if (g_vfs_io_depth == 1u) {
    g_vfs_io_depth = 0u;
    g_vfs_io_owner = NULL;
    mutex_unlock(&g_vfs_io_mutex);
  }
}

int vfs_io_is_contended(void) {
  return g_vfs_io_depth > 0u ||
         __atomic_load_n(&g_vfs_io_mutex.locked, __ATOMIC_ACQUIRE) != 0u;
}
#endif
