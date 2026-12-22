#include "capylang/capylang_vm.h"
#include "capylang_bench_blobs.h"
#include "capyos/capyos.h"

static struct capylang_module g_mod;
static struct capylang_vm g_vm;
static struct capylang_host_v1 g_host;

static size_t cstr_len(const char *s) {
  size_t n = 0u;
  while (s && s[n]) n++;
  return n;
}

static size_t append_s(char *dst, size_t cap, size_t pos, const char *s) {
  while (s && *s && pos + 1u < cap) dst[pos++] = *s++;
  return pos;
}

static size_t append_i64(char *dst, size_t cap, size_t pos, int64_t v) {
  char tmp[24];
  size_t n = 0u;
  uint64_t mag;
  if (v < 0) {
    if (pos + 1u < cap) dst[pos++] = '-';
    mag = (uint64_t)(-(v + 1)) + 1u;
  } else {
    mag = (uint64_t)v;
  }
  if (mag == 0u) {
    if (pos + 1u < cap) dst[pos++] = '0';
    return pos;
  }
  while (mag > 0u && n < sizeof(tmp)) {
    tmp[n++] = (char)('0' + (mag % 10u));
    mag /= 10u;
  }
  while (n > 0u && pos + 1u < cap) dst[pos++] = tmp[--n];
  return pos;
}

static void write_line(const char *s) {
  capy_write(1, s, cstr_len(s));
}

static int run_blob(const uint8_t *blob, size_t blob_len, uint64_t fuel,
                    int live_mode, struct capylang_val *out_ret) {
  int rc = capylang_module_parse(blob, blob_len, &g_mod);
  if (rc != CAPYLANG_OK) return rc;
  capylang_host_v1_init(&g_host, live_mode);
  capylang_vm_init(&g_vm, &g_mod, capylang_host_v1_dispatch, &g_host, fuel);
  return capylang_vm_run(&g_vm, "main", out_ret);
}

static int run_container_mode(void) {
  struct capylang_val ret;
  struct capy_container_info_abi cinfo;
  char line[192];
  size_t pos = 0u;
  int64_t ui_val;
  int rc_ui, rc_esc, rc_loop;

  rc_ui = run_blob(capylang_blob_ui_glass_demo, capylang_blob_ui_glass_demo_len,
                   CAPYLANG_DEFAULT_FUEL, 1, &ret);
  if (rc_ui != CAPYLANG_OK || ret.kind != CAPYLANG_VAL_INT || ret.int_val != 1012) {
    write_line("[capylang-container] fail ui_glass_demo\n");
    return 1;
  }
  ui_val = ret.int_val;

  rc_esc = run_blob(capylang_blob_sandbox_escape,
                    capylang_blob_sandbox_escape_len, CAPYLANG_DEFAULT_FUEL, 1, &ret);
  if (rc_esc != CAPYLANG_ERR_HOST_CALL_FAILED) {
    write_line("[capylang-container] fail sandbox_escape expected V0016\n");
    return 2;
  }

  rc_loop = run_blob(capylang_blob_infinite_loop,
                     capylang_blob_infinite_loop_len, 50000ULL, 1, &ret);
  if (rc_loop != CAPYLANG_ERR_BUDGET_EXHAUSTED || g_vm.fuel_used != 50000ULL) {
    write_line("[capylang-container] fail infinite_loop expected V0007\n");
    return 3;
  }

  (void)capy_container_self(&cinfo);
  pos = append_s(line, sizeof(line), pos, "[capylang-container] ok ui=");
  pos = append_i64(line, sizeof(line), pos, ui_val);
  pos = append_s(line, sizeof(line), pos, " sandbox=");
  pos = append_s(line, sizeof(line), pos, capylang_err_code(rc_esc));
  pos = append_s(line, sizeof(line), pos, " fuel=");
  pos = append_s(line, sizeof(line), pos, capylang_err_code(rc_loop));
  pos = append_s(line, sizeof(line), pos, " container=");
  pos = append_i64(line, sizeof(line), pos, (int64_t)cinfo.id);
  pos = append_s(line, sizeof(line), pos, " tier=");
  pos = append_i64(line, sizeof(line), pos, (int64_t)cinfo.tier);
  pos = append_s(line, sizeof(line), pos, "\n");
  line[pos < sizeof(line) ? pos : sizeof(line) - 1u] = '\0';
  write_line(line);
  return 0;
}

static int run_bench_games_mode(void) {
  struct capylang_val snake_ret, ast_ret;
  struct capyos_bench_window bw;
  uint64_t t0, t1, t2;
  char line[224];
  size_t pos = 0u;
  uint64_t snake_draws, ast_draws;

  capyos_bench_begin(&bw);
  t0 = capy_clock_monotonic_us();
  if (run_blob(capylang_blob_snake, capylang_blob_snake_len,
               CAPYLANG_DEFAULT_FUEL, 1, &snake_ret) != CAPYLANG_OK ||
      snake_ret.kind != CAPYLANG_VAL_INT || snake_ret.int_val != 810709806LL) {
    write_line("[capylang-bench] fail snake checksum\n");
    return 4;
  }
  snake_draws = g_host.draw_ops;
  t1 = capy_clock_monotonic_us();
  capyos_bench_record_frame(&bw, t1 >= t0 ? t1 - t0 : 0u);

  if (run_blob(capylang_blob_asteroids, capylang_blob_asteroids_len,
               CAPYLANG_DEFAULT_FUEL, 1, &ast_ret) != CAPYLANG_OK ||
      ast_ret.kind != CAPYLANG_VAL_INT || ast_ret.int_val != 1756891456LL) {
    write_line("[capylang-bench] fail asteroids checksum\n");
    return 5;
  }
  ast_draws = g_host.draw_ops;
  t2 = capy_clock_monotonic_us();
  capyos_bench_record_frame(&bw, t2 >= t1 ? t2 - t1 : 0u);
  capyos_bench_finish(&bw);

  pos = append_s(line, sizeof(line), pos, "[capylang-bench] snake_checksum=");
  pos = append_i64(line, sizeof(line), pos, snake_ret.int_val);
  pos = append_s(line, sizeof(line), pos, " snake_draws=");
  pos = append_i64(line, sizeof(line), pos, (int64_t)snake_draws);
  pos = append_s(line, sizeof(line), pos, " asteroids_checksum=");
  pos = append_i64(line, sizeof(line), pos, ast_ret.int_val);
  pos = append_s(line, sizeof(line), pos, " asteroids_draws=");
  pos = append_i64(line, sizeof(line), pos, (int64_t)ast_draws);
  pos = append_s(line, sizeof(line), pos, " ok\n");
  line[pos < sizeof(line) ? pos : sizeof(line) - 1u] = '\0';
  write_line(line);

  pos = capyos_bench_format_line("capylang-games", &bw, ast_ret.int_val, line,
                                  sizeof(line));
  if (pos > 0u) capy_write(1, line, pos);
  return 0;
}

int main(int mode) {
  if (mode == 1) return run_container_mode();
  if (mode == 2) return run_bench_games_mode();
  if (run_container_mode() != 0) return 10;
  if (run_bench_games_mode() != 0) return 20;
  return 0;
}
