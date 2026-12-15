#ifndef CAPYOS_SDK_TLS_H
#define CAPYOS_SDK_TLS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifdef CAPYOS_TLS_USERLAND_HANDSHAKE
#define CAPYOS_SDK_TLS_AVAILABLE 1
#else
#define CAPYOS_SDK_TLS_AVAILABLE 0
#endif

static inline int capyos_tls_available(void) {
  return CAPYOS_SDK_TLS_AVAILABLE;
}

#ifdef __cplusplus
}
#endif

#endif /* CAPYOS_SDK_TLS_H */
