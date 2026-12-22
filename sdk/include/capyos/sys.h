#ifndef CAPYOS_SDK_SYS_H
#define CAPYOS_SDK_SYS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CAPY_PROT_NONE  0x0u
#define CAPY_PROT_READ  0x1u
#define CAPY_PROT_WRITE 0x2u
#define CAPY_PROT_EXEC  0x4u

void capy_exit(int status) __attribute__((noreturn));
int capy_getpid(void);
int capy_getppid(void);
void capy_yield(void);
void capy_sleep(unsigned long ticks);
long capy_time(void);
long capy_clock_realtime(void);
uint64_t capy_clock_monotonic_us(void);
long capy_getrandom(void *buf, size_t len, unsigned int flags);
long capy_get_session_lang(void);
void *capy_mmap(void *addr_hint, size_t len, unsigned int prot,
                unsigned int flags);
int capy_munmap(void *addr, size_t len);
int capy_mprotect(void *addr, size_t len, unsigned int prot);
long capy_brk(unsigned long addr);

#ifdef __cplusplus
}
#endif

#endif /* CAPYOS_SDK_SYS_H */
