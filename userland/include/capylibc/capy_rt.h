#ifndef CAPYLIBC_CAPY_RT_H
#define CAPYLIBC_CAPY_RT_H

#include <stddef.h>
#include <stdint.h>

/* Freestanding C runtime subset for CapyOS userland / CapyBrowser (P05).
 * Pure C11 with zero host libc, stdio, pthreads, or external libm. */

void *capy_calloc_checked(void *(*alloc_fn)(size_t), size_t count,
                          size_t elem_size);
void *capy_aligned_alloc(void *(*alloc_fn)(size_t), void (*free_fn)(void *),
                         size_t alignment, size_t size);
void capy_aligned_free(void (*free_fn)(void *), void *ptr);
void *capy_realloc_safe(void *(*alloc_fn)(size_t), void (*free_fn)(void *),
                        void *old_ptr, size_t old_size, size_t new_size);

/* Minimal IEEE-754 freestanding math subset. */
double capy_fabs(double x);
double capy_floor(double x);
double capy_ceil(double x);
double capy_trunc(double x);
double capy_fmod(double x, double y);
double capy_sqrt(double x);
double capy_sin(double x);
double capy_cos(double x);
double capy_atan2(double y, double x);
double capy_pow(double base, double exp);

#endif /* CAPYLIBC_CAPY_RT_H */
