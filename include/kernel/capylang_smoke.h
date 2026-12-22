#ifndef KERNEL_CAPYLANG_SMOKE_H
#define KERNEL_CAPYLANG_SMOKE_H

#include <stdint.h>

#define CAPYLANG_SMOKE_CONTAINER_MARKER "[smoke] capylang-container ok"
#define CAPYLANG_SMOKE_BENCH_MARKER "[smoke] capylang-bench-games ok"

int kernel_boot_run_capylang_smoke(void);
int capylang_smoke_try_latch_exit(int32_t code);
void capylang_smoke_emit_marker(void);

#endif /* KERNEL_CAPYLANG_SMOKE_H */
