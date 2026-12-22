#include "capylang/capylang_vm.h"
#include "capylang_bench_blobs.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static struct capylang_module g_mod;
static struct capylang_vm g_vm;
static struct capylang_host_v1 g_host;

static int test_blake3(void) {
  uint8_t digest[16];
  uint8_t empty_expected[16] = {0xaf, 0x13, 0x49, 0xb9, 0xf5, 0xf9, 0xa1, 0xa6,
                                0xa0, 0x40, 0x4d, 0xea, 0x36, 0xdc, 0xc9, 0x49};
  static uint8_t big_buf[2500];
  uint8_t big_a[16], big_b[16];
  size_t i;

  capylang_blake3_128((const uint8_t *)"", 0u, digest);
  if (memcmp(digest, empty_expected, 16u) != 0) {
    printf("FAIL: blake3 empty reference mismatch\n");
    return 1;
  }

  for (i = 0u; i < sizeof(big_buf); ++i) big_buf[i] = (uint8_t)(i & 0xFFu);
  capylang_blake3_128(big_buf, sizeof(big_buf), big_a);
  big_buf[1500] ^= 0x01u;
  capylang_blake3_128(big_buf, sizeof(big_buf), big_b);
  if (memcmp(big_a, big_b, 16u) == 0) {
    printf("FAIL: blake3 multi-chunk mutation undetected\n");
    return 1;
  }
  return 0;
}

static int test_corrupt_rejection(void) {
  static uint8_t bad[256];
  size_t n = capylang_blob_ui_glass_demo_len < sizeof(bad)
                 ? capylang_blob_ui_glass_demo_len
                 : sizeof(bad);
  if (capylang_module_parse(capylang_blob_ui_glass_demo, 16u, &g_mod) !=
      CAPYLANG_ERR_MALFORMED_MODULE) {
    printf("FAIL: truncated header accepted\n");
    return 1;
  }
  memcpy(bad, capylang_blob_ui_glass_demo, n);
  bad[n - 1u] ^= 0x5Au;
  if (capylang_module_parse(bad, n, &g_mod) != CAPYLANG_ERR_MALFORMED_MODULE) {
    printf("FAIL: corrupted checksum accepted\n");
    return 1;
  }
  return 0;
}

static int run_case(const char *label, const uint8_t *blob, size_t len,
                    uint64_t fuel, int expected_rc, int64_t expected_int,
                    uint64_t expected_draws, const char *err_sub) {
  struct capylang_val ret;
  int rc = capylang_module_parse(blob, len, &g_mod);
  if (rc != CAPYLANG_OK) {
    printf("FAIL: %s parse err=%s\n", label, capylang_err_code(rc));
    return 1;
  }
  capylang_host_v1_init(&g_host, 0);
  capylang_vm_init(&g_vm, &g_mod, capylang_host_v1_dispatch, &g_host, fuel);
  rc = capylang_vm_run(&g_vm, "main", &ret);
  if (rc != expected_rc) {
    printf("FAIL: %s rc=%d (%s) expected=%d detail=%s\n", label, rc,
           capylang_err_code(rc), expected_rc, g_vm.error_detail);
    return 1;
  }
  if (expected_rc == CAPYLANG_OK) {
    if (ret.kind != CAPYLANG_VAL_INT || ret.int_val != expected_int) {
      printf("FAIL: %s val=%lld expected=%lld\n", label,
             (long long)ret.int_val, (long long)expected_int);
      return 1;
    }
    if (expected_draws > 0u && g_host.draw_ops != expected_draws) {
      printf("FAIL: %s draws=%llu expected=%llu\n", label,
             (unsigned long long)g_host.draw_ops,
             (unsigned long long)expected_draws);
      return 1;
    }
  } else if (err_sub && strstr(g_vm.error_detail, err_sub) == NULL) {
    printf("FAIL: %s detail `%s` missing `%s`\n", label, g_vm.error_detail,
           err_sub);
    return 1;
  }
  return 0;
}

int main(void) {
  int fails = 0;
  printf("[test_capylang_host_v1]\n");
  fails += test_blake3();
  fails += test_corrupt_rejection();
  fails += run_case("snake#1", capylang_blob_snake, capylang_blob_snake_len,
                    CAPYLANG_DEFAULT_FUEL, CAPYLANG_OK, 810709806LL, 812u,
                    NULL);
  if (g_host.last_frame_checksum != 810709806LL) {
    printf("FAIL: snake last_frame_checksum mismatch\n");
    fails++;
  }
  fails += run_case("snake#2", capylang_blob_snake, capylang_blob_snake_len,
                    CAPYLANG_DEFAULT_FUEL, CAPYLANG_OK, 810709806LL, 812u,
                    NULL);
  fails += run_case("asteroids#1", capylang_blob_asteroids,
                    capylang_blob_asteroids_len, CAPYLANG_DEFAULT_FUEL,
                    CAPYLANG_OK, 1756891456LL, 1151u, NULL);
  if (g_host.last_frame_checksum != 1756891456LL) {
    printf("FAIL: asteroids last_frame_checksum mismatch\n");
    fails++;
  }
  fails += run_case("asteroids#2", capylang_blob_asteroids,
                    capylang_blob_asteroids_len, CAPYLANG_DEFAULT_FUEL,
                    CAPYLANG_OK, 1756891456LL, 1151u, NULL);
  fails += run_case("ui_glass_demo", capylang_blob_ui_glass_demo,
                    capylang_blob_ui_glass_demo_len, CAPYLANG_DEFAULT_FUEL,
                    CAPYLANG_OK, 1012LL, 0u, NULL);
  fails += run_case("sandbox_escape", capylang_blob_sandbox_escape,
                    capylang_blob_sandbox_escape_len, CAPYLANG_DEFAULT_FUEL,
                    CAPYLANG_ERR_HOST_CALL_FAILED, 0, 0u, "H0001");
  fails += run_case("infinite_loop", capylang_blob_infinite_loop,
                    capylang_blob_infinite_loop_len, 50000ULL,
                    CAPYLANG_ERR_BUDGET_EXHAUSTED, 0, 0u, NULL);
  if (g_vm.fuel_used != 50000ULL) {
    printf("FAIL: infinite_loop fuel_used=%llu expected 50000\n",
           (unsigned long long)g_vm.fuel_used);
    fails++;
  }
  if (fails == 0) {
    printf(
        "[test_capylang_host_v1] OK snake=810709806(812) "
        "asteroids=1756891456(1151) ui=1012 sandbox=V0016 fuel=V0007\n");
    return 0;
  }
  return 1;
}
