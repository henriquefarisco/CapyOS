/* Freestanding C runtime subset (checked calloc, aligned alloc, safe realloc,
 * minimal IEEE-754 libm) for P05 (Etapa 16B). */
#include "capylibc/capy_rt.h"

#include <stddef.h>
#include <stdint.h>

static void cr_zero(void *p, size_t n) {
  uint8_t *b = (uint8_t *)p;
  for (size_t i = 0u; i < n; ++i) b[i] = 0u;
}

static void cr_copy(void *dst, const void *src, size_t n) {
  uint8_t *d = (uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;
  for (size_t i = 0u; i < n; ++i) d[i] = s[i];
}

void *capy_calloc_checked(void *(*alloc_fn)(size_t), size_t count,
                          size_t elem_size) {
  size_t total;
  void *p;
  if (!alloc_fn) return NULL;
  if (count != 0u && elem_size > (size_t)-1 / count) return NULL;
  total = count * elem_size;
  if (total == 0u) total = 1u;
  p = alloc_fn(total);
  if (!p) return NULL;
  cr_zero(p, total);
  return p;
}

void *capy_aligned_alloc(void *(*alloc_fn)(size_t), void (*free_fn)(void *),
                         size_t alignment, size_t size) {
  size_t overhead;
  size_t total;
  void *raw;
  uintptr_t addr;
  uintptr_t aligned;
  void **slot;
  (void)free_fn;
  if (!alloc_fn || alignment < sizeof(void *) ||
      (alignment & (alignment - 1u)) != 0u) {
    return NULL;
  }
  overhead = alignment - 1u + sizeof(void *);
  if (size > (size_t)-1 - overhead) return NULL;
  total = size + overhead;
  raw = alloc_fn(total);
  if (!raw) return NULL;
  addr = (uintptr_t)raw + sizeof(void *);
  aligned = (addr + (alignment - 1u)) & ~(uintptr_t)(alignment - 1u);
  slot = (void **)(aligned - sizeof(void *));
  *slot = raw;
  return (void *)aligned;
}

void capy_aligned_free(void (*free_fn)(void *), void *ptr) {
  void **slot;
  if (!free_fn || !ptr) return;
  slot = (void **)((uintptr_t)ptr - sizeof(void *));
  free_fn(*slot);
}

void *capy_realloc_safe(void *(*alloc_fn)(size_t), void (*free_fn)(void *),
                        void *old_ptr, size_t old_size, size_t new_size) {
  void *np;
  size_t copy_n;
  if (!alloc_fn || !free_fn) return NULL;
  if (new_size == 0u) {
    free_fn(old_ptr);
    return NULL;
  }
  if (!old_ptr) return alloc_fn(new_size);
  np = alloc_fn(new_size);
  if (!np) return NULL; /* old_ptr preserved intact */
  copy_n = old_size < new_size ? old_size : new_size;
  if (copy_n > 0u) cr_copy(np, old_ptr, copy_n);
  free_fn(old_ptr);
  return np;
}

#define CR_PI      3.14159265358979323846
#define CR_TWO_PI  6.28318530717958647692
#define CR_HALF_PI 1.57079632679489661923

double capy_fabs(double x) { return x < 0.0 ? -x : x; }

double capy_trunc(double x) {
  if (x >= 9007199254740992.0 || x <= -9007199254740992.0 || x != x) return x;
  return (double)(int64_t)x;
}

double capy_floor(double x) {
  double t = capy_trunc(x);
  if (t > x) return t - 1.0;
  return t;
}

double capy_ceil(double x) {
  double t = capy_trunc(x);
  if (t < x) return t + 1.0;
  return t;
}

double capy_fmod(double x, double y) {
  double q;
  if (y == 0.0 || x != x || y != y) return 0.0 / 0.0;
  q = capy_trunc(x / y);
  return x - q * y;
}

double capy_sqrt(double x) {
  double g;
  int i;
  if (x < 0.0 || x != x) return 0.0 / 0.0;
  if (x == 0.0) return 0.0;
  g = x > 1.0 ? x : 1.0;
  for (i = 0; i < 64; ++i) {
    double next = 0.5 * (g + x / g);
    if (next == g) break;
    g = next;
  }
  return g;
}

static double cr_wrap_pi(double x) {
  double r = capy_fmod(x, CR_TWO_PI);
  if (r > CR_PI) r -= CR_TWO_PI;
  if (r < -CR_PI) r += CR_TWO_PI;
  return r;
}

double capy_sin(double x) {
  double r = cr_wrap_pi(x);
  double term = r;
  double sum = r;
  int k;
  for (k = 1; k <= 12; ++k) {
    term *= -r * r / (double)((2 * k) * (2 * k + 1));
    sum += term;
  }
  return sum;
}

double capy_cos(double x) {
  double r = cr_wrap_pi(x);
  double term = 1.0;
  double sum = 1.0;
  int k;
  for (k = 1; k <= 12; ++k) {
    term *= -r * r / (double)((2 * k - 1) * (2 * k));
    sum += term;
  }
  return sum;
}

static double cr_atan(double z) {
  double term;
  double sum;
  int k;
  if (z > 1.0) return CR_HALF_PI - cr_atan(1.0 / z);
  if (z < -1.0) return -CR_HALF_PI - cr_atan(1.0 / z);
  if (z > 0.41421356237309504) {
    return 0.78539816339744831 + cr_atan((z - 1.0) / (z + 1.0));
  }
  if (z < -0.41421356237309504) {
    return -0.78539816339744831 + cr_atan((z + 1.0) / (1.0 - z));
  }
  term = z;
  sum = z;
  for (k = 1; k <= 18; ++k) {
    term *= -z * z;
    sum += term / (double)(2 * k + 1);
  }
  return sum;
}

double capy_atan2(double y, double x) {
  if (x > 0.0) return cr_atan(y / x);
  if (x < 0.0 && y >= 0.0) return cr_atan(y / x) + CR_PI;
  if (x < 0.0 && y < 0.0) return cr_atan(y / x) - CR_PI;
  if (y > 0.0) return CR_HALF_PI;
  if (y < 0.0) return -CR_HALF_PI;
  return 0.0;
}

static double cr_ln(double x) {
  int k = 0;
  double y;
  double y2;
  double term;
  double sum;
  int i;
  if (x <= 0.0) return 0.0 / 0.0;
  while (x > 1.5) { x *= 0.5; k++; }
  while (x < 0.75) { x *= 2.0; k--; }
  y = (x - 1.0) / (x + 1.0);
  y2 = y * y;
  term = y;
  sum = y;
  for (i = 1; i <= 20; ++i) {
    term *= y2;
    sum += term / (double)(2 * i + 1);
  }
  return 2.0 * sum + (double)k * 0.69314718055994530942;
}

static double cr_exp(double x) {
  double term = 1.0;
  double sum = 1.0;
  int k;
  if (x > 709.0) return 1.0 / 0.0;
  if (x < -745.0) return 0.0;
  if (x < 0.0) return 1.0 / cr_exp(-x);
  {
    int halve = 0;
    while (x > 0.5) { x *= 0.5; halve++; }
    for (k = 1; k <= 20; ++k) {
      term *= x / (double)k;
      sum += term;
    }
    while (halve-- > 0) sum *= sum;
    return sum;
  }
}

double capy_pow(double base, double exp) {
  if (exp == 0.0) return 1.0;
  if (base == 0.0) return exp > 0.0 ? 0.0 : 1.0 / 0.0;
  if (base < 0.0) {
    double t = capy_trunc(exp);
    if (t != exp) return 0.0 / 0.0;
    {
      int odd = ((int64_t)t & 1LL) != 0LL;
      double r = cr_exp(exp * cr_ln(-base));
      return odd ? -r : r;
    }
  }
  return cr_exp(exp * cr_ln(base));
}
