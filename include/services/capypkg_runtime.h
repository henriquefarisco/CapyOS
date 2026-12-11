#ifndef SERVICES_CAPYPKG_RUNTIME_H
#define SERVICES_CAPYPKG_RUNTIME_H

#include "services/capypkg_fetch_pool.h"

void kernel_capypkg_bind_runtime_adapters(void);
void kernel_capypkg_prefetch(struct capypkg_prefetch *items, size_t count,
                             const struct capypkg_fetch_observer *observer);

#endif /* SERVICES_CAPYPKG_RUNTIME_H */
