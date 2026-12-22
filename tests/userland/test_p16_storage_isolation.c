/* T16 (P16, Etapa 16B) — Partitioned per-origin storage: 33 origins, 129 keys,
 * explicit quota errors (never overwrites slot 0), same-origin localStorage
 * sharing vs per-context sessionStorage isolation, and scheme/port separation. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern int browser_rt_storage_set_ex(const char *origin, uint32_t context_id,
                                     int is_session, int privacy_strict,
                                     const char *key, const char *val);
extern int browser_rt_storage_get_ctx(const char *origin, uint32_t context_id,
                                      int is_session, const char *key,
                                      char *out_val, size_t out_cap);
extern void browser_rt_storage_clr(const char *origin, int is_session,
                                   int privacy_strict);

int main(void) {
  int f = 0;
  char buf[128];

  /* 1. 33 distinct origins stored cleanly (exceeds legacy 32-origin cap). */
  for (int i = 0; i < 33; ++i) {
    char origin[64];
    snprintf(origin, sizeof(origin), "https://o%02d.example.test", i);
    if (browser_rt_storage_set_ex(origin, 0u, 0, 0, "id", origin) != 0) f++;
  }
  /* Verify origin 0 was NOT overwritten and origin 32 persisted. */
  if (!browser_rt_storage_get_ctx("https://o00.example.test", 0u, 0, "id", buf, sizeof(buf)) ||
      strcmp(buf, "https://o00.example.test") != 0) f++;
  if (!browser_rt_storage_get_ctx("https://o32.example.test", 0u, 0, "id", buf, sizeof(buf)) ||
      strcmp(buf, "https://o32.example.test") != 0) f++;

  /* 2. Fill remaining origins up to 64, then verify 65th fails explicitly with
   *    quota error (-1) and leaves origin 0 intact! */
  for (int i = 33; i < 64; ++i) {
    char origin[64];
    snprintf(origin, sizeof(origin), "https://o%02d.example.test", i);
    if (browser_rt_storage_set_ex(origin, 0u, 0, 0, "id", origin) != 0) f++;
  }
  if (browser_rt_storage_set_ex("https://o64.example.test", 0u, 0, 0, "id", "x") != -1) f++;
  if (!browser_rt_storage_get_ctx("https://o00.example.test", 0u, 0, "id", buf, sizeof(buf)) ||
      strcmp(buf, "https://o00.example.test") != 0) f++;

  /* 3. 129 keys inside one origin (exceeds legacy 128-key cap). */
  browser_rt_storage_clr("https://o01.example.test", 0, 0);
  for (int k = 0; k < 129; ++k) {
    char key[32], val[32];
    snprintf(key, sizeof(key), "k%03d", k);
    snprintf(val, sizeof(val), "v%03d", k);
    if (browser_rt_storage_set_ex("https://o01.example.test", 0u, 0, 0, key, val) != 0) f++;
  }
  if (!browser_rt_storage_get_ctx("https://o01.example.test", 0u, 0, "k128", buf, sizeof(buf)) ||
      strcmp(buf, "v128") != 0) f++;

  /* 4. Two contexts on the same origin share localStorage, isolate sessionStorage. */
  if (browser_rt_storage_set_ex("https://o02.example.test", 1u, 0, 0, "shared", "yes") != 0) f++;
  if (!browser_rt_storage_get_ctx("https://o02.example.test", 2u, 0, "shared", buf, sizeof(buf)) ||
      strcmp(buf, "yes") != 0) f++;
  if (browser_rt_storage_set_ex("https://o02.example.test", 1u, 1, 0, "tab", "one") != 0) f++;
  if (browser_rt_storage_set_ex("https://o02.example.test", 2u, 1, 0, "tab", "two") != 0) f++;
  if (!browser_rt_storage_get_ctx("https://o02.example.test", 1u, 1, "tab", buf, sizeof(buf)) ||
      strcmp(buf, "one") != 0) f++;
  if (!browser_rt_storage_get_ctx("https://o02.example.test", 2u, 1, "tab", buf, sizeof(buf)) ||
      strcmp(buf, "two") != 0) f++;

  /* 5. Distinct port / scheme origins never collide. */
  if (browser_rt_storage_get_ctx("https://o02.example.test:8443", 1u, 0, "shared", buf, sizeof(buf))) f++;
  if (browser_rt_storage_get_ctx("http://o02.example.test", 1u, 0, "shared", buf, sizeof(buf))) f++;

  printf("[test_p16_storage_isolation] failures=%d\n", f);
  return f ? 1 : 0;
}
