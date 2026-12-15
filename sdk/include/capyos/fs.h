#ifndef CAPYOS_SDK_FS_H
#define CAPYOS_SDK_FS_H

#include <stddef.h>
#include <stdint.h>

#ifndef KERNEL_SYSCALL_NATIVE_ABI_H
#define CAPY_O_RDONLY  0x01u
#define CAPY_O_WRONLY  0x02u
#define CAPY_O_RDWR    0x03u
#define CAPY_O_CREAT   0x04u
#define CAPY_O_TRUNC   0x08u
#define CAPY_O_APPEND  0x10u

#define CAPY_SEEK_SET 0
#define CAPY_SEEK_CUR 1
#define CAPY_SEEK_END 2

struct capy_stat {
  uint64_t size;
  uint32_t ino;
  uint32_t uid;
  uint32_t gid;
  uint16_t mode;
  uint16_t perm;
  uint32_t reserved;
};
#endif /* KERNEL_SYSCALL_NATIVE_ABI_H */

#ifdef __cplusplus
extern "C" {
#endif

int capy_open(const char *path, unsigned int flags);
int capy_close(int fd);
long capy_read(int fd, void *buf, size_t len);
long capy_write(int fd, const void *buf, size_t len);
int capy_stat(const char *path, struct capy_stat *out);
int capy_fstat(int fd, struct capy_stat *out);
long capy_lseek(int fd, long offset, int whence);
int capy_mkdir(const char *path);
int capy_rmdir(const char *path);
int capy_unlink(const char *path);
int capy_pipe(int fds[2]);

#ifdef __cplusplus
}
#endif

#endif /* CAPYOS_SDK_FS_H */
