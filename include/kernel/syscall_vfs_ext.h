#ifndef KERNEL_SYSCALL_VFS_EXT_H
#define KERNEL_SYSCALL_VFS_EXT_H

#include <stddef.h>
#include <stdint.h>

/* Allowlisted native ioctl commands (P05, Etapa 16B). Unknown requests fail
 * closed with CAPY_ERR_INVAL / CAPY_ERR_NOSYS. */
#define CAPY_IOCTL_FIONREAD 0x541Bu

/* Pure path normalization helper (host-testable, resolves '.' and '..' against
 * cwd and clamps at '/'). Returns 0 on success, -1 if output buffer is small. */
int vfs_ext_normalize_path(const char *cwd, const char *path,
                           char *out, size_t out_cap);

/* Open-file-description (OFD) reference tracking for VFS handles shared by
 * dup/dup2/fork so closing one alias preserves the other and offsets stay
 * shared. Calling release returns 1 when the caller MUST invoke vfs_close(). */
void vfs_ext_ofd_init(void);
int vfs_ext_ofd_ref(void *vfs_file);
int vfs_ext_ofd_release(void *vfs_file);

/* Registers SYS_DUP (19), SYS_DUP2 (20), SYS_RENAME (25), SYS_GETCWD (26),
 * SYS_CHDIR (27), and SYS_IOCTL (40). */
void syscall_vfs_ext_register(void);

#endif /* KERNEL_SYSCALL_VFS_EXT_H */
