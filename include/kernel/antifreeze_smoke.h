#ifndef KERNEL_ANTIFREEZE_SMOKE_H
#define KERNEL_ANTIFREEZE_SMOKE_H

#include <stdint.h>

#ifdef CAPYOS_ANTIFREEZE_SMOKE
void antifreeze_smoke_start(void);
void antifreeze_smoke_frame(uint64_t paint_us);
int antifreeze_smoke_result(void);
#else
static inline void antifreeze_smoke_start(void) {}
static inline void antifreeze_smoke_frame(uint64_t paint_us) { (void)paint_us; }
static inline int antifreeze_smoke_result(void) { return 0; }
#endif

#endif /* KERNEL_ANTIFREEZE_SMOKE_H */
