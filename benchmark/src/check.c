// Correctness / edge-case checker for memory functions across libc implementations.
//
// Every (impl, func, test) job runs in its own forked child so a crash or hang
// is attributed to one test, with the exact arguments recorded in shared memory.
// Buffers are bracketed by PROT_NONE pages to catch over-reads and over-writes.
//
// Test kinds:
//   REQ   ISO C behavior or the bcmp zero/nonzero contract
//   INFO  behavior beyond the standard that real code relies on
//         (memcpy with dst==src, n==0 with NULL, memcmp stopping early, ...)
#define _GNU_SOURCE
#include "impls.h"

#include <errno.h>
#include <getopt.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

// Compiled with -fno-builtin: nothing below may silently call the host libc's
// mem* functions, so the checker does not depend on any implementation under test.

static size_t PAGE;
static int quick, huge;
static int timeout_s = 900;

// ------------------------------------------------------------------ utilities

typedef struct {
  unsigned char *lo, *hi; // usable [lo, hi); PROT_NONE page at lo-PAGE and at hi
} region_t;

static region_t region(size_t len) {
  size_t L = (len + PAGE - 1) / PAGE * PAGE;
  if (!L) L = PAGE;
  unsigned char *b = mmap(NULL, L + 2 * PAGE, PROT_READ | PROT_WRITE,
                          MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
  if (b == MAP_FAILED) {
    perror("mmap");
    _exit(3);
  }
  if (mprotect(b, PAGE, PROT_NONE) || mprotect(b + PAGE + L, PAGE, PROT_NONE)) {
    perror("mprotect guard");
    _exit(3);
  }
  return (region_t){b + PAGE, b + PAGE + L};
}

static void protect_source(region_t r) {
  if (mprotect(r.lo, (size_t)(r.hi - r.lo), PROT_READ)) {
    perror("mprotect source");
    _exit(3);
  }
}

static void release_region(region_t r) {
  if (munmap(r.lo - PAGE, (size_t)(r.hi - r.lo) + 2 * PAGE)) {
    perror("munmap");
    _exit(3);
  }
}

static uint64_t rng_state = 0x9E3779B97F4A7C15ull;
static inline uint64_t rnd(void) {
  uint64_t x = rng_state;
  x ^= x >> 12, x ^= x << 25, x ^= x >> 27;
  rng_state = x;
  return x * 0x2545F4914F6CDD1Dull;
}

static void fill_rand(unsigned char *p, size_t n) {
  size_t i = 0;
  for (; i + 8 <= n; i += 8) {
    uint64_t v = rnd();
    for (int j = 0; j < 8; j++) p[i + j] = (unsigned char)(v >> (8 * j));
  }
  for (; i < n; i++) p[i] = (unsigned char)rnd();
}

// Random bytes, none equal to c (and none zero if c is 0 -- same thing).
static void fill_rand_not(unsigned char *p, size_t n, unsigned char c) {
  fill_rand(p, n);
  for (size_t i = 0; i < n; i++)
    if (p[i] == c) p[i] = c ^ 0x5a;
}

static void fill(unsigned char *p, unsigned char c, size_t n) {
  for (size_t i = 0; i < n; i++) p[i] = c;
}

static void copy(unsigned char *d, const unsigned char *s, size_t n) {
  for (size_t i = 0; i < n; i++) d[i] = s[i];
}

// Index of first differing byte, or n.
static size_t mismatch(const unsigned char *a, const unsigned char *b, size_t n) {
  size_t i = 0;
  for (; i + 64 <= n; i += 64) {
    unsigned char acc = 0;
    for (int j = 0; j < 64; j++) acc |= a[i + j] ^ b[i + j];
    if (acc) break;
  }
  for (; i < n; i++)
    if (a[i] != b[i]) return i;
  return n;
}

// Index of first byte != c, or n.
static size_t find_ne(const unsigned char *p, unsigned char c, size_t n) {
  size_t i = 0;
  for (; i + 64 <= n; i += 64) {
    unsigned char acc = 0;
    for (int j = 0; j < 64; j++) acc |= p[i + j] ^ c;
    if (acc) break;
  }
  for (; i < n; i++)
    if (p[i] != c) return i;
  return n;
}

static int sgn(int x) { return (x > 0) - (x < 0); }

// ------------------------------------------------------------------ test state

typedef struct {
  char test[64];
  long n, a, b, x;
} progress_t;
static progress_t *prog; // shared with parent; last arguments before a crash
#define AT(N, A, B, X) (prog->n = (long)(N), prog->a = (long)(A), prog->b = (long)(B), prog->x = (long)(X))

static long checks, fails;
static char first_fail[400];

__attribute__((format(printf, 1, 2))) static void fail(const char *fmt, ...) {
  if (fails++) return;
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(first_fail, sizeof first_fail, fmt, ap);
  va_end(ap);
}
#define CHECK(cond, ...)       \
  do {                         \
    checks++;                  \
    if (!(cond)) fail(__VA_ARGS__); \
  } while (0)

// ------------------------------------------------------------------ case lists

typedef struct {
  size_t n;
  int a, b;
} case_t;
typedef struct {
  case_t *v;
  size_t len, cap;
} cases_t;

static void push(cases_t *c, size_t n, int a, int b) {
  if (c->len == c->cap) {
    c->cap = c->cap ? c->cap * 2 : 4096;
    c->v = realloc(c->v, c->cap * sizeof(case_t));
    if (!c->v) { perror("realloc"); _exit(3); }
  }
  c->v[c->len++] = (case_t){n, a, b};
}

static const int AL_FEW[] = {0, 1, 2, 3, 4, 7, 8, 15, 16, 17, 31, 32, 33, 48, 63};
#define N_AL_FEW (int)(sizeof AL_FEW / sizeof AL_FEW[0])
static const int AL_BIG[][2] = {{0, 0}, {1, 0}, {0, 1}, {3, 61}, {32, 0}, {0, 32}, {63, 63}, {17, 9}};
#define N_AL_BIG (int)(sizeof AL_BIG / sizeof AL_BIG[0])

static size_t small_all(void) { return quick ? 64 : 160; }
static size_t mid_max(void) { return quick ? 600 : 1100; }
static int big_max_log(void) { return quick ? 17 : 22; }

// Sizes x (a, b) alignments, a/b in [0,64). two=0 means b is unused.
static cases_t basic_cases(int two) {
  cases_t c = {0};
  for (size_t n = 0; n <= small_all(); n++)
    for (int a = 0; a < 64; a++)
      for (int b = 0; b < (two ? 64 : 1); b++) push(&c, n, a, b);
  for (size_t n = small_all() + 1; n <= mid_max(); n += quick ? 7 : 1)
    for (int i = 0; i < N_AL_FEW; i++)
      for (int j = 0; j < (two ? N_AL_FEW : 1); j++) push(&c, n, AL_FEW[i], AL_FEW[j]);
  for (int k = 11; k <= big_max_log(); k++) {
    size_t p = (size_t)1 << k, ns[] = {p - 1, p, p + 1, p + p / 2 + 3};
    for (int t = 0; t < 4; t++)
      for (int i = 0; i < N_AL_BIG; i++) push(&c, ns[t], AL_BIG[i][0], two ? AL_BIG[i][1] : 0);
  }
  return c;
}

static size_t cases_max_n(const cases_t *c) {
  size_t m = 0;
  for (size_t i = 0; i < c->len; i++)
    if (c->v[i].n > m) m = c->v[i].n;
  return m;
}

static const size_t LARGE_N[] = {(32u << 20) + 1, (128u << 20) + 13, (300u << 20) + 7};
#define N_LARGE (quick ? 0 : (int)(sizeof LARGE_N / sizeof LARGE_N[0]))
static const size_t HUGE_N = (4ull << 30) + 3;

// Sizes used for guard-page tests: all up to ~1K, then sparse to 70K.
static cases_t guard_sizes(void) {
  cases_t c = {0};
  for (size_t n = 0; n <= mid_max(); n++) push(&c, n, 0, 0);
  for (size_t n = mid_max() + 1; n <= (quick ? 9000u : 70000u); n = n * 9 / 8 + 1) push(&c, n, 0, 0);
  return c;
}

#define CAN 0xC3 // canary byte around destinations

// ------------------------------------------------------------------ memcpy / memmove

static void t_copy(const void *fp, int large) {
  memcpy_fn f = (memcpy_fn)fp;
  cases_t c = {0};
  if (large) {
    for (int i = 0; i < N_LARGE; i++)
      for (int j = 0; j < 4; j++) push(&c, LARGE_N[i], AL_BIG[j][0], AL_BIG[j][1]);
    if (huge) push(&c, HUGE_N, 0, 0), push(&c, HUGE_N, 1, 0);
  } else {
    c = basic_cases(1);
  }
  if (!c.len) return;
  size_t maxn = cases_max_n(&c);
  region_t S = region(maxn + 256), D = region(maxn + 256);
  fill_rand(S.lo, maxn + 256);
  protect_source(S);
  for (size_t i = 0; i < c.len; i++) {
    size_t n = c.v[i].n;
    unsigned char *s = S.lo + 64 + c.v[i].b, *d = D.lo + 64 + c.v[i].a;
    fill(d - 64, CAN, n + 128);
    AT(n, c.v[i].a, c.v[i].b, 0);
    void *r = f(d, s, n);
    CHECK(r == d, "n=%zu da=%d sa=%d: returned %p, want dst %p", n, c.v[i].a, c.v[i].b, r, (void *)d);
    size_t m = mismatch(d, s, n);
    CHECK(m == n, "n=%zu da=%d sa=%d: byte %zu is %02x, want %02x", n, c.v[i].a, c.v[i].b, m,
          m < n ? d[m] : 0, m < n ? s[m] : 0);
    size_t b = find_ne(d - 64, CAN, 64), e = find_ne(d + n, CAN, 64);
    CHECK(b == 64, "n=%zu da=%d sa=%d: wrote %zu bytes before dst", n, c.v[i].a, c.v[i].b, 64 - b);
    CHECK(e == 64, "n=%zu da=%d sa=%d: wrote byte dst[%zu] past the end", n, c.v[i].a, c.v[i].b, n + e);
  }
}
static void t_copy_basic(const void *f) { t_copy(f, 0); }
static void t_copy_large(const void *f) { t_copy(f, 1); }

// Source and/or destination ending exactly at a guard page, or starting right after one.
static void t_copy_guard(const void *fp, int at_end) {
  memcpy_fn f = (memcpy_fn)fp;
  cases_t c = guard_sizes();
  size_t maxn = cases_max_n(&c);
  region_t S = region(maxn + 128), D = region(maxn + 128);
  fill_rand(S.lo, maxn + 128);
  protect_source(S);
  for (size_t i = 0; i < c.len; i++) {
    size_t n = c.v[i].n;
    // mode 0: both at the guard; 1: only src; 2: only dst.
    for (int mode = 0; mode < 3; mode++) {
      unsigned char *s, *d;
      if (at_end) {
        s = mode == 2 ? S.lo + 7 : S.hi - n;
        d = mode == 1 ? D.lo + 64 + 13 : D.hi - n;
      } else {
        s = mode == 2 ? S.lo + 64 + 5 : S.lo;
        d = mode == 1 ? D.lo + 64 + 3 : D.lo;
      }
      AT(n, mode, 0, 0);
      void *r = f(d, s, n);
      size_t m = mismatch(d, s, n);
      CHECK(r == d && m == n, "n=%zu mode=%d: bad copy at byte %zu", n, mode, m);
    }
  }
}
static void t_copy_guard_end(const void *f) { t_copy_guard(f, 1); }
static void t_copy_guard_start(const void *f) { t_copy_guard(f, 0); }

// memmove semantics for every overlap. 'large' covers sizes where
// implementations switch to non-temporal / rep-movs / backward-loop paths.
static void t_overlap(const void *fp, int large) {
  memcpy_fn f = (memcpy_fn)fp;
  cases_t c = {0};
  if (!large) {
    size_t all = quick ? 48 : 160;
    static const int base_al[] = {0, 1, 31, 63};
    for (size_t n = 0; n <= all; n++)
      for (long dl = -(long)n - 2; dl <= (long)n + 2; dl++)
        for (int k = 0; k < 4; k++) push(&c, n, (int)dl, base_al[k]);
  }
  static const size_t nl_small[] = {161, 200, 255, 256, 257, 300, 511, 512, 513, 777, 1024, 2047,
                                    4096, 8191, 16384 + 5, 65536 + 3};
  static const size_t nl_large[] = {(1u << 20) + 5, (8u << 20) + 1, (64u << 20) + 13, (300u << 20) + 7};
  static const long dls[] = {1, 2, 3, 7, 8, 15, 16, 17, 31, 32, 33, 63, 64, 65, 127, 128, 129,
                             255, 256, 4095, 4096, 4097};
  const size_t *nl = large ? nl_large : nl_small;
  int nn = large ? (quick ? 1 : 4) : 16;
  for (int i = 0; i < nn; i++) {
    size_t n = nl[i];
    long extra[] = {(long)n / 2, (long)n - 1, (long)n - 32, (long)n - 64, (long)n};
    for (int sgn_ = -1; sgn_ <= 1; sgn_ += 2) {
      for (size_t k = 0; k < sizeof dls / sizeof dls[0]; k++)
        if (dls[k] <= (long)n) push(&c, n, (int)(sgn_ * dls[k]), (int)(i & 7));
      for (int k = 0; k < 5; k++)
        if (extra[k] > 0) push(&c, n, (int)(sgn_ * extra[k]), 0);
    }
  }
  if (large && huge) push(&c, HUGE_N, 4097, 0), push(&c, HUGE_N, -4097, 0);
  if (!c.len) return;
  size_t maxn = cases_max_n(&c);
  size_t win = 2 * maxn + 4 + 256;
  region_t R = region(win), E = region(win);
  for (size_t i = 0; i < c.len; i++) {
    size_t n = c.v[i].n;
    long dl = c.v[i].a;
    size_t ad = (size_t)(dl < 0 ? -dl : dl), w = n + ad + 128;
    unsigned char *base = R.lo + c.v[i].b, *exp = E.lo + c.v[i].b;
    fill_rand(base, w);
    copy(exp, base, w);
    size_t so = 64 + (dl < 0 ? ad : 0), dof = (size_t)((long)so + dl);
    AT(n, dl, c.v[i].b, 0);
    void *r = f(base + dof, base + so, n);
    CHECK(r == base + dof, "n=%zu delta=%ld: wrong return value", n, dl);
    size_t m = mismatch(base + dof, exp + so, n);
    CHECK(m == n, "n=%zu delta=%ld base_al=%d: dst[%zu]=%02x want %02x", n, dl, c.v[i].b, m,
          m < n ? base[dof + m] : 0, m < n ? exp[so + m] : 0);
    size_t pre = mismatch(base, exp, dof), post = mismatch(base + dof + n, exp + dof + n, w - dof - n);
    CHECK(pre == dof && post == w - dof - n, "n=%zu delta=%ld: modified bytes outside dst", n, dl);
  }
}
static void t_overlap_basic(const void *f) { t_overlap(f, 0); }
static void t_overlap_large(const void *f) { t_overlap(f, 1); }

// memcpy(p, p, n): UB per ISO C, but compilers emit it for struct self-assignment
// (LLVM and GCC both assume it is harmless).
static void t_copy_self(const void *fp) {
  memcpy_fn f = (memcpy_fn)fp;
  region_t R = region(1 << 21), E = region(1 << 21);
  fill_rand(R.lo, 1 << 21);
  copy(E.lo, R.lo, 1 << 21);
  for (size_t n = 0; n <= (1u << 20); n = n < 300 ? n + 1 : n * 5 / 4)
    for (int a = 0; a < 64; a += 7) {
      AT(n, a, 0, 0);
      f(R.lo + a, R.lo + a, n);
      CHECK(mismatch(R.lo, E.lo, 1 << 21) == 1u << 21, "n=%zu a=%d: data changed", n, a);
    }
}

// n == 0 with NULL pointers: UB until C2y (N3322), defined from C2y on.
static void t_copy_null0(const void *fp) {
  memcpy_fn f = (memcpy_fn)fp;
  unsigned char buf[16] = {0};
  AT(0, 0, 0, 0);
  CHECK(f(NULL, NULL, 0) == NULL, "f(NULL, NULL, 0) did not return NULL");
  AT(0, 1, 0, 0);
  CHECK(f(buf, NULL, 0) == buf, "f(buf, NULL, 0) wrong return");
  AT(0, 2, 0, 0);
  CHECK(f(NULL, buf, 0) == NULL, "f(NULL, buf, 0) wrong return");
}

// ------------------------------------------------------------------ memset

static const int SET_VALS[] = {0x00, 0xA5, 0xFF};

static void t_set(const void *fp, int large) {
  memset_fn f = (memset_fn)fp;
  cases_t c = {0};
  if (large) {
    for (int i = 0; i < N_LARGE; i++)
      for (int j = 0; j < 3; j++) push(&c, LARGE_N[i], AL_BIG[j][0], 0);
    if (huge) push(&c, HUGE_N, 1, 0);
  } else {
    c = basic_cases(0);
  }
  if (!c.len) return;
  size_t maxn = cases_max_n(&c);
  region_t D = region(maxn + 256);
  for (size_t i = 0; i < c.len; i++) {
    size_t n = c.v[i].n;
    unsigned char *d = D.lo + 64 + c.v[i].a;
    int nv = n <= small_all() ? 3 : 1;
    for (int k = 0; k < nv; k++) {
      int v = SET_VALS[nv == 3 ? k : i % 3];
      fill(d - 64, v == CAN ? 0x3C : CAN, n + 128);
      unsigned char can = v == CAN ? 0x3C : CAN;
      AT(n, c.v[i].a, v, 0);
      void *r = f(d, v, n);
      CHECK(r == d, "n=%zu a=%d: wrong return value", n, c.v[i].a);
      size_t m = find_ne(d, (unsigned char)v, n);
      CHECK(m == n, "n=%zu a=%d c=%#x: byte %zu is %02x", n, c.v[i].a, v, m, m < n ? d[m] : 0);
      CHECK(find_ne(d - 64, can, 64) == 64 && find_ne(d + n, can, 64) == 64,
            "n=%zu a=%d c=%#x: wrote outside [d, d+n)", n, c.v[i].a, v);
    }
  }
}
static void t_set_basic(const void *f) { t_set(f, 0); }
static void t_set_large(const void *f) { t_set(f, 1); }

// "copies the value of c (converted to an unsigned char)".
static void t_set_convert(const void *fp) {
  memset_fn f = (memset_fn)fp;
  static const int vals[] = {0x1A5, -1, -91 /* 0xA5 */, INT_MIN | 0x5A, 0x7FFFFF00, 0x100, -256};
  region_t D = region(1 << 17);
  for (size_t v = 0; v < sizeof vals / sizeof vals[0]; v++)
    for (size_t n = 0; n <= (1u << 16); n = n < 300 ? n + 1 : n * 3 / 2)
      for (int a = 0; a < 64; a += 9) {
        unsigned char *d = D.lo + 64 + a, want = (unsigned char)vals[v];
        fill(d - 64, (unsigned char)~want, n + 128);
        AT(n, a, vals[v], 0);
        f(d, vals[v], n);
        size_t m = find_ne(d, want, n);
        CHECK(m == n, "c=%#x n=%zu a=%d: byte %zu is %02x, want %02x", vals[v], n, a, m,
              m < n ? d[m] : 0, want);
        CHECK(find_ne(d + n, (unsigned char)~want, 64) == 64 && find_ne(d - 64, (unsigned char)~want, 64) == 64,
              "c=%#x n=%zu a=%d: wrote outside [d, d+n)", vals[v], n, a);
      }
}

static void t_set_guard(const void *fp, int at_end) {
  memset_fn f = (memset_fn)fp;
  cases_t c = guard_sizes();
  region_t D = region(cases_max_n(&c) + 128);
  for (size_t i = 0; i < c.len; i++) {
    size_t n = c.v[i].n;
    unsigned char *d = at_end ? D.hi - n : D.lo;
    AT(n, 0, 0, 0);
    f(d, 0x5A, n);
    CHECK(find_ne(d, 0x5A, n) == n, "n=%zu: bad fill", n);
  }
}
static void t_set_guard_end(const void *f) { t_set_guard(f, 1); }
static void t_set_guard_start(const void *f) { t_set_guard(f, 0); }

static void t_set_null0(const void *fp) {
  memset_fn f = (memset_fn)fp;
  AT(0, 0, 0, 0);
  CHECK(f(NULL, 0x5A, 0) == NULL, "memset(NULL, c, 0) did not return NULL");
}

// ------------------------------------------------------------------ memcmp / bcmp

static int is_bcmp; // only zero/non-zero matters

static int same_sign(int got, int want) { return is_bcmp ? (!got == !want) : sgn(got) == sgn(want); }

static void t_cmp_equal(const void *fp) {
  memcmp_fn f = (memcmp_fn)fp;
  cases_t c = basic_cases(1);
  size_t maxn = cases_max_n(&c);
  region_t A = region(maxn + 128), B = region(maxn + 128);
  fill_rand(A.lo, maxn + 128);
  protect_source(A);
  for (size_t i = 0; i < c.len; i++) {
    size_t n = c.v[i].n;
    unsigned char *a = A.lo + c.v[i].a, *b = B.lo + c.v[i].b;
    copy(b, a, n);
    AT(n, c.v[i].a, c.v[i].b, 0);
    int r = f(a, b, n);
    CHECK(r == 0, "n=%zu a=%d b=%d: equal buffers returned %d", n, c.v[i].a, c.v[i].b, r);
  }
}

static const unsigned char PAIRS[][2] = {{0x00, 0x01}, {0x01, 0x00}, {0x7f, 0x80}, {0x80, 0x7f},
                                         {0x00, 0xff}, {0xff, 0x00}, {0xfe, 0xff}, {0x41, 0x61}};
#define N_PAIRS 8

static void cmp_positions(size_t n, size_t *out, int *cnt) {
  *cnt = 0;
  if (n <= small_all()) {
    for (size_t p = 0; p < n; p++) out[(*cnt)++] = p;
    return;
  }
  size_t cand[] = {0, 1, 7, 15, 16, 31, 32, 63, 64, 65, n / 2, n - 65, n - 64, n - 33, n - 32, n - 17, n - 16, n - 2, n - 1};
  for (size_t i = 0; i < sizeof cand / sizeof cand[0]; i++)
    if (cand[i] < n) out[(*cnt)++] = cand[i];
}

// One difference at every position, both orders, bytes on both sides of 0x80.
static void t_cmp_diff(const void *fp) {
  memcmp_fn f = (memcmp_fn)fp;
  cases_t c = basic_cases(0);
  size_t maxn = cases_max_n(&c);
  region_t A = region(maxn + 128), B = region(maxn + 128);
  size_t *pos = malloc((small_all() + 32) * sizeof *pos);
  if (!pos) { perror("malloc"); _exit(3); }
  int last_n = -1;
  for (size_t i = 0; i < c.len; i++) {
    size_t n = c.v[i].n;
    if (n == 0 || (long)n == last_n) continue; // alignments come from AL_FEW below
    last_n = (int)n;
    int np;
    cmp_positions(n, pos, &np);
    for (int k = 0; k < np; k++) {
      size_t p = pos[k];
      int aa = AL_FEW[(n + p) % N_AL_FEW], ba = AL_FEW[(n * 7 + p * 3) % N_AL_FEW];
      unsigned char *a = A.lo + aa, *b = B.lo + ba;
      fill_rand(a, n);
      copy(b, a, n);
      for (int q = 0; q < N_PAIRS; q++) {
        a[p] = PAIRS[q][0], b[p] = PAIRS[q][1];
        AT(n, aa, ba, p);
        int r = f(a, b, n), want = (int)PAIRS[q][0] - (int)PAIRS[q][1];
        CHECK(same_sign(r, want), "n=%zu a=%d b=%d diff@%zu %02x vs %02x: got %d", n, aa, ba, p,
              PAIRS[q][0], PAIRS[q][1], r);
      }
    }
  }
  free(pos);
}

// First difference decides even when a later one has the opposite sign.
static void t_cmp_first(const void *fp) {
  memcmp_fn f = (memcmp_fn)fp;
  size_t maxn = quick ? 160 : 400;
  region_t A = region(maxn + 128), B = region(maxn + 128);
  for (size_t n = 2; n <= maxn; n++)
    for (size_t p = 0; p + 1 < n; p += (n <= 128 ? 1 : 3)) {
      size_t qs[] = {p + 1, p + 7, p + 15, p + 16, p + 31, p + 63, n - 1};
      int aa = AL_FEW[p % N_AL_FEW], ba = AL_FEW[(p * 5 + n) % N_AL_FEW];
      unsigned char *a = A.lo + aa, *b = B.lo + ba;
      fill_rand(a, n);
      copy(b, a, n);
      for (int k = 0; k < 7; k++) {
        size_t q = qs[k];
        if (q >= n || q <= p) continue;
        unsigned char sa = a[q], sb = b[q];
        a[p] = 0x10, b[p] = 0x90; // a < b at p
        a[q] = 0xF0, b[q] = 0x01; // a > b at q
        AT(n, p, q, 0);
        int r = f(a, b, n);
        CHECK(is_bcmp ? r != 0 : r < 0, "n=%zu diffs@%zu(<) and @%zu(>): got %d", n, p, q, r);
        a[q] = sa, b[q] = sb;
        a[p] = b[p];
      }
    }
}

static void t_cmp_guard(const void *fp, int at_end) {
  memcmp_fn f = (memcmp_fn)fp;
  cases_t c = guard_sizes();
  size_t maxn = cases_max_n(&c);
  region_t A = region(maxn + 128), B = region(maxn + 128);
  for (size_t i = 0; i < c.len; i++) {
    size_t n = c.v[i].n;
    for (int mode = 0; mode < 3; mode++) {
      unsigned char *a, *b;
      if (at_end) {
        a = mode == 2 ? A.lo + 5 : A.hi - n;
        b = mode == 1 ? B.lo + 11 : B.hi - n;
      } else {
        a = mode == 2 ? A.lo + 64 + 5 : A.lo;
        b = mode == 1 ? B.lo + 64 + 11 : B.lo;
      }
      fill_rand(a, n);
      copy(b, a, n);
      AT(n, mode, 0, 0);
      int r = f(a, b, n);
      CHECK(r == 0, "n=%zu mode=%d: equal returned %d", n, mode, r);
      if (n) {
        size_t p = at_end ? n - 1 : 0;
        b[p] = a[p] ^ 0x80;
        AT(n, mode, 1, p);
        r = f(a, b, n);
        CHECK(same_sign(r, (int)a[p] - (int)b[p]), "n=%zu mode=%d diff@%zu: got %d", n, mode, p, r);
      }
    }
  }
}
static void t_cmp_guard_end(const void *f) { t_cmp_guard(f, 1); }
static void t_cmp_guard_start(const void *f) { t_cmp_guard(f, 0); }

static void t_cmp_large(const void *fp) {
  memcmp_fn f = (memcmp_fn)fp;
  size_t ns[4];
  int nn = 0;
  for (int i = 0; i < N_LARGE; i++) ns[nn++] = LARGE_N[i];
  if (huge) ns[nn++] = HUGE_N;
  for (int i = 0; i < nn; i++) {
    size_t n = ns[i];
    region_t A = region(n + 64), B = region(n + 64);
    unsigned char *a = A.lo + 3, *b = B.lo + 1;
    fill_rand(a, n);
    copy(b, a, n);
    protect_source(A);
    AT(n, 0, 0, 0);
    CHECK(f(a, b, n) == 0, "n=%zu: equal returned nonzero", n);
    CHECK(f(b, a, n) == 0, "n=%zu: equal returned nonzero in reverse order", n);
    size_t ps[] = {n - 1, n / 2 + 1, n - 4097};
    for (int k = 0; k < 3; k++) {
      size_t p = ps[k];
      unsigned char s = b[p];
      b[p] = a[p] ^ 0x81;
      AT(n, 1, 0, p);
      int r = f(a, b, n);
      CHECK(same_sign(r, (int)a[p] - (int)b[p]), "n=%zu diff@%zu: got %d", n, p, r);
      b[p] = s;
    }
    release_region(A);
    release_region(B);
  }
}

static void t_cmp_null0(const void *fp) {
  memcmp_fn f = (memcmp_fn)fp;
  AT(0, 0, 0, 0);
  CHECK(f(NULL, NULL, 0) == 0, "f(NULL, NULL, 0) != 0");
}

// Difference at p, then the object ends (guard page) but n claims more.
// UB per ISO C; several libcs document that they stop at the first difference.
static void t_cmp_early_stop(const void *fp) {
  memcmp_fn f = (memcmp_fn)fp;
  region_t A = region(1 << 16), B = region(1 << 16);
  for (size_t p = 0; p < 300; p++)
    for (int bside = 0; bside < 2; bside++) {
      unsigned char *a = A.hi - (p + 1), *b = B.hi - (p + 1);
      fill_rand(a, p + 1);
      copy(b, a, p + 1);
      a[p] = 0x20, b[p] = 0x30;
      // keep the other buffer in-bounds for the full n in one of the modes
      if (bside) b = B.lo + 64, copy(b, a, p + 1), b[p] = 0x30, fill_rand(b + p + 1, 4096);
      AT(p + 1 + 4096, p, bside, 0);
      int r = f(a, b, p + 1 + 4096);
      CHECK(is_bcmp ? r != 0 : r < 0, "diff@%zu: got %d", p, r);
    }
}

static void t_cmp_bytediff(const void *fp) {
  memcmp_fn f = (memcmp_fn)fp;
  unsigned char a[64], b[64];
  for (int i = 0; i < 64; i++) a[i] = b[i] = (unsigned char)i;
  for (int q = 0; q < N_PAIRS; q++)
    for (size_t p = 0; p < 64; p += 13) {
      a[p] = PAIRS[q][0], b[p] = PAIRS[q][1];
      AT(64, p, q, 0);
      int r = f(a, b, 64), want = (int)PAIRS[q][0] - (int)PAIRS[q][1];
      CHECK(r == want, "%02x vs %02x: returned %d (not the byte difference %d)", PAIRS[q][0],
            PAIRS[q][1], r, want);
      a[p] = b[p] = (unsigned char)p;
    }
}

// ------------------------------------------------------------------ memchr

static const int CHR_VALS[] = {0x00, 0x01, 0x41, 0x7f, 0x80, 0xfe, 0xff, 0x5a};
#define N_CHR_VALS 8

static void t_chr_find(const void *fp, int mode) { // 0 find, 1 not found
  memchr_fn f = (memchr_fn)fp;
  cases_t c = basic_cases(0);
  size_t maxn = cases_max_n(&c);
  region_t R = region(maxn + 128);
  size_t *pos = malloc((small_all() + 32) * sizeof *pos);
  if (!pos) { perror("malloc"); _exit(3); }
  for (size_t i = 0; i < c.len; i++) {
    size_t n = c.v[i].n;
    unsigned char *s = R.lo + c.v[i].a;
    int cv = CHR_VALS[i % N_CHR_VALS];
    fill_rand_not(s, n + 64, (unsigned char)cv);
    if (mode == 1) {
      s[n] = (unsigned char)cv; // just past the end: must not be found
      AT(n, c.v[i].a, cv, -1);
      void *r = f(s, cv, n);
      CHECK(r == NULL, "n=%zu a=%d c=%#x absent: returned %p", n, c.v[i].a, cv, r);
      continue;
    }
    int np;
    if (n <= 64 || (n <= small_all() && c.v[i].a % 8 == 0)) {
      cmp_positions(n, pos, &np);
    } else {
      np = 0;
      size_t cand[] = {0, n / 2, n - 1, n > 16 ? n - 16 : 0, n > 33 ? 33 : 0};
      for (int k = 0; k < 5; k++)
        if (cand[k] < n) pos[np++] = cand[k];
    }
    for (int k = 0; k < np; k++) {
      size_t p = pos[k];
      s[p] = (unsigned char)cv;
      AT(n, c.v[i].a, cv, p);
      void *r = f(s, cv, n);
      CHECK(r == s + p, "n=%zu a=%d c=%#x @%zu: returned %p", n, c.v[i].a, cv, p, r);
      s[p] = (unsigned char)(cv ^ 0x5a);
    }
  }
  free(pos);
}
static void t_chr_basic(const void *f) { t_chr_find(f, 0); }
static void t_chr_absent(const void *f) { t_chr_find(f, 1); }

static void t_chr_first(const void *fp) {
  memchr_fn f = (memchr_fn)fp;
  region_t R = region(4096);
  for (size_t n = 2; n <= 400; n++)
    for (size_t p = 0; p < n; p += (n < 100 ? 1 : 5)) {
      unsigned char *s = R.lo + (n + p) % 64;
      int cv = CHR_VALS[(n + p) % N_CHR_VALS];
      fill_rand_not(s, n, (unsigned char)cv);
      for (size_t q = p; q < n; q += 1 + (q % 7)) s[q] = (unsigned char)cv;
      AT(n, p, cv, 0);
      void *r = f(s, cv, n);
      CHECK(r == s + p, "n=%zu c=%#x first@%zu: returned %p", n, cv, p, r);
    }
}

// "c (converted to an unsigned char)".
static void t_chr_convert(const void *fp) {
  memchr_fn f = (memchr_fn)fp;
  region_t R = region(8192);
  for (size_t n = 1; n <= 600; n += (n < 128 ? 1 : 7))
    for (int k = 0; k < N_CHR_VALS; k++) {
      unsigned char v = (unsigned char)CHR_VALS[k];
      int args[] = {0x100 | v, (int)v - 256, INT_MIN | v, 0x7fffff00 | v};
      size_t p = (n - 1) * (size_t)k / (N_CHR_VALS - 1);
      unsigned char *s = R.lo + (n % 64);
      fill_rand_not(s, n, v);
      s[p] = v;
      for (int a = 0; a < 4; a++) {
        AT(n, args[a], p, 0);
        void *r = f(s, args[a], n);
        CHECK(r == s + p, "c=%#x (byte %02x) n=%zu @%zu: returned %p", args[a], v, n, p, r);
      }
    }
}

// Neighbours of c that trip naive SWAR "has byte" tricks.
static void t_chr_swar(const void *fp) {
  memchr_fn f = (memchr_fn)fp;
  region_t R = region(8192);
  for (int k = 0; k < N_CHR_VALS; k++) {
    unsigned char c = (unsigned char)CHR_VALS[k];
    unsigned char nb[] = {c ^ 0x80, c ^ 0x01, (unsigned char)(c + 1), (unsigned char)(c - 1),
                          (unsigned char)~c, 0x80, 0x00, 0xff, 0x01, 0x7f};
    for (size_t n = 1; n <= 300; n++)
      for (int a = 0; a < 16; a += 5) {
        unsigned char *s = R.lo + a;
        for (size_t i = 0; i < n; i++) {
          unsigned char x = nb[(i * 7 + n) % 10];
          s[i] = x == c ? (unsigned char)(c ^ 0x40) : x;
        }
        AT(n, a, c, -1);
        void *r = f(s, c, n);
        CHECK(r == NULL, "c=%02x n=%zu a=%d neighbours only: returned %p", c, n, a, r);
        size_t p = (n - 1) * (size_t)a / 15;
        unsigned char sv = s[p];
        s[p] = c;
        AT(n, a, c, p);
        r = f(s, c, n);
        CHECK(r == s + p, "c=%02x n=%zu a=%d @%zu among neighbours: returned %p", c, n, a, p, r);
        s[p] = sv;
      }
  }
}

static void t_chr_guard(const void *fp, int at_end) {
  memchr_fn f = (memchr_fn)fp;
  cases_t c = guard_sizes();
  region_t R = region(cases_max_n(&c) + 128);
  for (size_t i = 0; i < c.len; i++) {
    size_t n = c.v[i].n;
    unsigned char *s = at_end ? R.hi - n : R.lo;
    fill_rand_not(s, n, 0x5a);
    AT(n, 0, 0, -1);
    void *r = f(s, 0x5a, n);
    CHECK(r == NULL, "n=%zu absent: returned %p", n, r);
    if (!n) continue;
    size_t p = at_end ? n - 1 : 0;
    s[p] = 0x5a;
    AT(n, 0, 0, p);
    r = f(s, 0x5a, n);
    CHECK(r == s + p, "n=%zu @%zu: wrong result", n, p);
  }
}
static void t_chr_guard_end(const void *f) { t_chr_guard(f, 1); }
static void t_chr_guard_start(const void *f) { t_chr_guard(f, 0); }

// C11 7.24.5.1p2: memchr "shall behave as if it reads the characters sequentially and
// stops as soon as a matching character is found". So n may exceed the object as
// long as the match is inside it -- including n == SIZE_MAX (classic s+n overflow bug).
static void t_chr_beyond(const void *fp) {
  memchr_fn f = (memchr_fn)fp;
  region_t R = region(1 << 16);
  static const int tails[] = {0, 1, 7, 15, 31, 63};
  for (size_t p = 0; p < 200; p++)
    for (int t = 0; t < 6; t++) {
      unsigned char *s = R.hi - (p + 1 + (size_t)tails[t]);
      fill_rand_not(s, p + 1 + (size_t)tails[t], 0x5a);
      s[p] = 0x5a;
      size_t ns[] = {p + 1 + (size_t)tails[t] + PAGE * 8, (size_t)1 << 40, SIZE_MAX / 2,
                     SIZE_MAX - (uintptr_t)s, SIZE_MAX};
      for (int k = 0; k < 5; k++) {
        AT(ns[k], p, tails[t], k);
        void *r = f(s, 0x5a, ns[k]);
        CHECK(r == s + p, "match@%zu, %d bytes before guard, n=%#zx: returned %p", p, tails[t],
              ns[k], r);
      }
    }
}

static void t_chr_large(const void *fp) {
  memchr_fn f = (memchr_fn)fp;
  size_t ns[4];
  int nn = 0;
  for (int i = 0; i < N_LARGE; i++) ns[nn++] = LARGE_N[i];
  if (huge) ns[nn++] = HUGE_N;
  for (int i = 0; i < nn; i++) {
    size_t n = ns[i];
    region_t R = region(n + 64);
    unsigned char *s = R.lo + 5;
    fill_rand_not(s, n + 1, 0x5a);
    s[n] = 0x5a;
    AT(n, 0, 0, -1);
    void *r = f(s, 0x5a, n);
    CHECK(r == NULL, "n=%zu absent: returned %p", n, r);
    s[n - 1] = 0x5a;
    if (n <= (1ull << 32)) protect_source(R);
    AT(n, 0, 0, n - 1);
    r = f(s, 0x5a, n);
    CHECK(r == s + n - 1, "n=%zu match at end: wrong result", n);
    // A match beyond 4 GiB is where 32-bit length truncation would show.
    if (n > (1ull << 32)) {
      s[n - 1] = 0;
      s[(1ull << 32) + 1] = 0x5a;
      protect_source(R);
      AT(n, 0, 0, (1ull << 32) + 1);
      r = f(s, 0x5a, n);
      CHECK(r == s + (1ull << 32) + 1, "n=%zu match at 4G+1: wrong result", n);
    }
    release_region(R);
  }
}

static void t_chr_null0(const void *fp) {
  memchr_fn f = (memchr_fn)fp;
  AT(0, 0, 0, 0);
  CHECK(f(NULL, 0, 0) == NULL, "memchr(NULL, 0, 0) != NULL");
}

// ------------------------------------------------------------------ strlen

static void t_len_basic(const void *fp, int high) {
  strlen_fn f = (strlen_fn)fp;
  size_t maxn = high ? 400 : mid_max();
  region_t R = region(maxn + 256);
  static const unsigned char hb[] = {0x80, 0xff, 0x01, 0x7f, 0xfe, 0x81, 0x7e, 0x02};
  for (size_t n = 0; n <= maxn; n++) {
    int na = (n <= small_all() || high) ? 64 : N_AL_FEW;
    for (int ai = 0; ai < na; ai += high ? 3 : 1) {
      int a = na == 64 ? ai : AL_FEW[ai];
      unsigned char *s = R.lo + a;
      if (high) {
        for (size_t i = 0; i < n; i++) s[i] = hb[(i * 5 + n + (size_t)a) % 8];
      } else {
        fill_rand_not(s, n, 0);
      }
      s[n] = 0;
      fill_rand_not(s + n + 1, 64, 0); // nonzero garbage after the terminator
      AT(n, a, 0, 0);
      size_t r = f((const char *)s);
      CHECK(r == n, "len=%zu a=%d%s: returned %zu", n, a, high ? " (high bytes)" : "", r);
    }
  }
}
static void t_len_lengths(const void *f) { t_len_basic(f, 0); }
static void t_len_high(const void *f) { t_len_basic(f, 1); }

static void t_len_guard(const void *fp, int at_end) {
  strlen_fn f = (strlen_fn)fp;
  size_t maxn = quick ? 4200 : 9000;
  region_t R = region(maxn + 128);
  for (size_t n = 0; n <= maxn; n++) {
    unsigned char *s = at_end ? R.hi - (n + 1) : R.lo;
    fill_rand_not(s, n, 0);
    s[n] = 0;
    AT(n, 0, 0, 0);
    size_t r = f((const char *)s);
    CHECK(r == n, "len=%zu: returned %zu", n, r);
  }
}
static void t_len_guard_end(const void *f) { t_len_guard(f, 1); }
static void t_len_guard_start(const void *f) { t_len_guard(f, 0); }

static void t_len_large(const void *fp) {
  strlen_fn f = (strlen_fn)fp;
  size_t ns[4];
  int nn = 0;
  for (int i = 0; i < N_LARGE; i++) ns[nn++] = LARGE_N[i];
  if (huge) ns[nn++] = HUGE_N;
  for (int i = 0; i < nn; i++) {
    size_t n = ns[i];
    region_t R = region(n + 64);
    unsigned char *s = R.lo + 3;
    fill_rand_not(s, n, 0);
    s[n] = 0;
    protect_source(R);
    AT(n, 0, 0, 0);
    size_t r = f((const char *)s);
    CHECK(r == n, "len=%zu: returned %zu", n, r);
    release_region(R);
  }
}

// ------------------------------------------------------------------ AVX state (x86)

static int cur_func __attribute__((unused));

#if defined(__x86_64__)
#include <cpuid.h>
// XINUSE bit 2 = upper halves of ymm0-15, bit 6 = upper 256 bits of zmm0-15. If a
// function returns with these dirty (no vzeroupper), later legacy-SSE code pays a
// state-transition penalty or false dependency on many Intel cores. ymm16-31/zmm16-31
// (bit 7) do not cause that, which is why glibc's evex variants use them.
static unsigned xinuse(void) {
  unsigned eax, edx;
  __asm__ volatile("xgetbv" : "=a"(eax), "=d"(edx) : "c"(1));
  return eax;
}
static int have_xinuse(void) {
  unsigned a, b, c, d;
  return __get_cpuid_count(0xd, 1, &a, &b, &c, &d) && (a & 4);
}

static void t_avx_clean(const void *fp) {
  if (!have_xinuse() || !__builtin_cpu_supports("avx")) return;
  region_t A = region(1 << 20), B = region(1 << 20);
  fill_rand(A.lo, 1 << 20);
  copy(B.lo, A.lo, 1 << 20);
  A.lo[(1 << 20) - 1] = 0;
  static const size_t ns[] = {0, 1, 7, 16, 31, 33, 64, 100, 256, 1000, 4096, 65536, 1 << 19};
  for (size_t k = 0; k < sizeof ns / sizeof ns[0]; k++) {
    size_t n = ns[k];
    AT(n, 0, 0, 0);
    __asm__ volatile("vzeroupper" ::: "memory");
    switch (cur_func) {
    case F_MEMCPY: case F_MEMMOVE: ((memcpy_fn)fp)(B.lo, A.lo, n); break;
    case F_MEMSET: ((memset_fn)fp)(B.lo, 0x5a, n); break;
    case F_MEMCMP: case F_BCMP: copy(B.lo, A.lo, n); ((memcmp_fn)fp)(A.lo, B.lo, n); break;
    case F_MEMCHR: ((memchr_fn)fp)(A.lo, 0x100, n); break;
    case F_STRLEN: ((strlen_fn)fp)((const char *)A.lo + (1 << 20) - 1 - n); break;
    }
    unsigned x = xinuse();
    CHECK(!(x & 0x44), "n=%zu: returned with dirty upper %s state (XINUSE=%#x), no vzeroupper", n,
          (x & 0x40) ? "ZMM" : "YMM", x);
  }
}
#endif

// ------------------------------------------------------------------ test table

enum { REQ, INFO };
typedef struct {
  int func;
  const char *name;
  int kind;
  void (*fn)(const void *);
  const char *what;
} test_t;

#define COPY_TESTS(F)                                                                        \
  {F, "copy", REQ, t_copy_basic, "all alignment pairs to 160, sampled to 4M"},               \
  {F, "copy-large", REQ, t_copy_large, "32M..300M (non-temporal paths), --huge: >4G"},        \
  {F, "guard-end", REQ, t_copy_guard_end, "src/dst ending at a PROT_NONE page"},              \
  {F, "guard-start", REQ, t_copy_guard_start, "src/dst starting right after a PROT_NONE page"}

static const test_t tests[] = {
    COPY_TESTS(F_MEMCPY),
    {F_MEMCPY, "self-copy", INFO, t_copy_self, "memcpy(p, p, n) leaves data intact"},
    {F_MEMCPY, "overlap", INFO, t_overlap_basic, "behaves like memmove on overlap"},
    {F_MEMCPY, "null-n0", INFO, t_copy_null0, "NULL with n=0 (defined in C2y)"},
    COPY_TESTS(F_MEMMOVE),
    {F_MEMMOVE, "overlap", REQ, t_overlap_basic, "every overlap distance, n<=160; sampled to 64K"},
    {F_MEMMOVE, "overlap-large", REQ, t_overlap_large, "overlap at 1M..300M"},
    {F_MEMMOVE, "null-n0", INFO, t_copy_null0, "NULL with n=0 (defined in C2y)"},
    {F_MEMSET, "set", REQ, t_set_basic, "sizes x alignments x {00,a5,ff}"},
    {F_MEMSET, "set-large", REQ, t_set_large, "32M..300M, --huge: >4G"},
    {F_MEMSET, "c-convert", REQ, t_set_convert, "c is converted to unsigned char"},
    {F_MEMSET, "guard-end", REQ, t_set_guard_end, "dst ending at a PROT_NONE page"},
    {F_MEMSET, "guard-start", REQ, t_set_guard_start, "dst starting after a PROT_NONE page"},
    {F_MEMSET, "null-n0", INFO, t_set_null0, "NULL with n=0 (defined in C2y)"},
#define CMP_TESTS(F)                                                                    \
  {F, "equal", REQ, t_cmp_equal, "equal buffers, all alignment pairs to 160"},                  \
  {F, "diff", REQ, t_cmp_diff, "one difference, all positions to 160"},    \
  {F, "first-diff", REQ, t_cmp_first, "first difference decides"},                      \
  {F, "guard-end", REQ, t_cmp_guard_end, "buffers ending at a PROT_NONE page"},         \
  {F, "guard-start", REQ, t_cmp_guard_start, "buffers starting after a PROT_NONE page"}, \
  {F, "large", REQ, t_cmp_large, "32M..300M, --huge: >4G"},                             \
  {F, "null-n0", INFO, t_cmp_null0, "NULL with n=0 (defined in C2y)"},                   \
  {F, "early-stop", INFO, t_cmp_early_stop, "no reads past first difference when n > object"}
    CMP_TESTS(F_MEMCMP),
    {F_MEMCMP, "byte-diff", INFO, t_cmp_bytediff, "returns the byte difference, not just the sign"},
    CMP_TESTS(F_BCMP),
    {F_MEMCHR, "find", REQ, t_chr_basic, "every position and alignment to 64, then sampled"},
    {F_MEMCHR, "absent", REQ, t_chr_absent, "no match (with c just past the end)"},
    {F_MEMCHR, "first-match", REQ, t_chr_first, "returns the first of several matches"},
    {F_MEMCHR, "c-convert", REQ, t_chr_convert, "c is converted to unsigned char"},
    {F_MEMCHR, "swar-traps", REQ, t_chr_swar, "neighbour bytes c^0x80, c+-1, 0x80, 0xff..."},
    {F_MEMCHR, "guard-end", REQ, t_chr_guard_end, "buffer ending at a PROT_NONE page"},
    {F_MEMCHR, "guard-start", REQ, t_chr_guard_start, "buffer starting after a PROT_NONE page"},
    {F_MEMCHR, "beyond-match", REQ, t_chr_beyond, "n past the object, up to SIZE_MAX (C11 7.24.5.1p2)"},
    {F_MEMCHR, "large", REQ, t_chr_large, "32M..300M, --huge: >4G"},
    {F_MEMCHR, "null-n0", INFO, t_chr_null0, "NULL with n=0 (defined in C2y)"},
    {F_STRLEN, "lengths", REQ, t_len_lengths, "0..1100 x alignments, garbage after NUL"},
    {F_STRLEN, "high-bytes", REQ, t_len_high, "strings of 0x80/0xff/0x01/0x7f... bytes"},
    {F_STRLEN, "guard-end", REQ, t_len_guard_end, "NUL is the last byte before a PROT_NONE page"},
    {F_STRLEN, "guard-start", REQ, t_len_guard_start, "string starts after a PROT_NONE page"},
    {F_STRLEN, "large", REQ, t_len_large, "32M..300M, --huge: >4G"},
#if defined(__x86_64__)
#define AVX(F) {F, "avx-clean", INFO, t_avx_clean, "returns with clean upper YMM/ZMM state (vzeroupper)"}
    AVX(F_MEMCPY), AVX(F_MEMMOVE), AVX(F_MEMSET), AVX(F_MEMCMP), AVX(F_BCMP), AVX(F_MEMCHR), AVX(F_STRLEN),
#endif
};
#define N_TESTS (int)(sizeof tests / sizeof tests[0])

// ------------------------------------------------------------------ driver

typedef struct {
  int impl, test;
  pid_t pid;
  int fd;
  progress_t *prog;
  double t0, secs;
  int signal;
  char status[16];
  long checks, fails;
  char detail[512];
} job_t;

static double now(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static void run_child(job_t *j) {
  const test_t *t = &tests[j->test];
  const impl_t *im = &impls[j->impl];
  prog = j->prog;
  snprintf(prog->test, sizeof prog->test, "%s", t->name);
  is_bcmp = t->func == F_BCMP;
  cur_func = t->func;
  rng_state ^= (uint64_t)j->test * 0x100000001b3ull;
  alarm(timeout_s);
  t->fn(impl_func(im, t->func));
  char buf[600];
  int len = snprintf(buf, sizeof buf, "%ld %ld %s", checks, fails, first_fail);
  if (len < 0 || (size_t)len >= sizeof buf || write(j->fd, buf, (size_t)len) != len) _exit(4);
  _exit(0);
}

static void finish(job_t *j, int st) {
  char buf[600] = {0};
  ssize_t got = read(j->fd, buf, sizeof buf - 1);
  close(j->fd);
  j->secs = now() - j->t0;
  if (WIFEXITED(st) && WEXITSTATUS(st) == 0 && got > 0) {
    int off = 0;
    if (sscanf(buf, "%ld %ld %n", &j->checks, &j->fails, &off) != 2) {
      snprintf(j->status, sizeof j->status, "ERROR");
      snprintf(j->detail, sizeof j->detail, "invalid checker result");
    } else {
      snprintf(j->detail, sizeof j->detail, "%s", buf + off);
      snprintf(j->status, sizeof j->status, "%s", j->fails ? "FAIL" : j->checks ? "ok" : "SKIP");
    }
  } else {
    const progress_t *p = j->prog;
    int sig = j->signal = WIFSIGNALED(st) ? WTERMSIG(st) : 0;
    const char *status = sig == SIGALRM ? "TIMEOUT" : !sig || sig == SIGKILL ? "ERROR" : "CRASH";
    snprintf(j->status, sizeof j->status, "%s", status);
    snprintf(j->detail, sizeof j->detail, "%s during n=%ld a=%ld b=%ld x=%ld",
             sig ? strsignal(sig) : "exit", p->n, p->a, p->b, p->x);
  }
  munmap(j->prog, sizeof(progress_t));
}

static void csv_field(FILE *f, const char *s) {
  fputc('"', f);
  for (; *s; s++) {
    if (*s == '"') fputc('"', f);
    fputc(*s, f);
  }
  fputc('"', f);
}

// Each planted defect has a specific witness. Run the same tests on the reference.
static const char *selftest_expected(const impl_t *im, const test_t *test) {
  static const char *const witness[F_COUNT] = {
      "copy", "overlap", "c-convert", "diff", "diff", "c-convert", "guard-end"};
  if (test->kind != REQ || strcmp(test->name, witness[test->func])) return NULL;
  if (!strcmp(im->name, "ref")) return "ok";
  if (!strcmp(im->name, "buggy-write") || test->func == F_STRLEN) return "CRASH";
  return "FAIL";
}

static int check_selftest(const job_t *all, int nj) {
  int failed = nj != 2 * F_COUNT + 1;
  for (int k = 0; k < nj; k++) {
    const job_t *j = &all[k];
    const test_t *test = &tests[j->test];
    const impl_t *im = &impls[j->impl];
    const char *want = selftest_expected(im, test);
    if (strcmp(j->status, want) ||
        (!strcmp(want, "CRASH") && j->signal != SIGSEGV && j->signal != SIGBUS)) {
      fprintf(stderr, "selftest: %s %s %s expected %s, got %s (%s)\n", im->name,
              func_names[test->func], test->name, want, j->status, j->detail);
      failed = 1;
    }
  }
  printf("selftest %s\n", failed ? "FAILED" : "passed: every planted bug detected");
  return failed;
}

// A large overlap test touches up to 1.2 GiB across its two mappings.
static int default_jobs(void) {
  long cpus = sysconf(_SC_NPROCESSORS_ONLN);
  long pages = sysconf(_SC_AVPHYS_PAGES);
  if (cpus < 1 || pages < 1) return 1;
  unsigned long long bytes = (unsigned long long)pages * PAGE;
  FILE *limit = fopen("/sys/fs/cgroup/memory.max", "r");
  if (limit) {
    unsigned long long max;
    if (fscanf(limit, "%llu", &max) == 1 && max < bytes) bytes = max;
    fclose(limit);
  }
  unsigned long long per_job = huge ? 10ull << 30 : 1536ull << 20;
  unsigned long long jobs = bytes / per_job;
  if (jobs < 1) return 1;
  return jobs < (unsigned long long)cpus ? (int)jobs : (int)cpus;
}

static void usage(void) {
  fprintf(stderr,
          "usage: check [-i impl,..] [-f func,..] [-t test,..] [-j jobs] [-o out.csv]\n"
          "             [--quick] [--huge] [--timeout s] [--list] [--selftest]\n");
  exit(2);
}

int main(int argc, char **argv) {
  const char *isel = NULL, *fsel = NULL, *tsel = NULL, *csv = NULL;
  int jobs = 0, list = 0, selftest = 0;
  static const struct option lo[] = {{"quick", 0, 0, 'q'}, {"huge", 0, 0, 'H'},
                                     {"timeout", 1, 0, 'T'}, {"list", 0, 0, 'l'}, {"selftest", 0, 0, 's'}, {0}};
  for (int o; (o = getopt_long(argc, argv, "i:f:t:j:o:", lo, NULL)) != -1;) switch (o) {
    case 'i': isel = optarg; break;
    case 'f': fsel = optarg; break;
    case 't': tsel = optarg; break;
    case 'j': jobs = atoi(optarg); if (jobs < 1) usage(); break;
    case 'o': csv = optarg; break;
    case 'q': quick = 1; break;
    case 'H': huge = 1; break;
    case 'T': timeout_s = atoi(optarg); break;
    case 'l': list = 1; break;
    case 's': selftest = 1; break;
    default: usage();
    }
  if (timeout_s < 1 || optind != argc) usage();
  if (selftest) {
    if (isel || fsel || tsel || huge || list) usage();
    setenv("CHECK_SELFTEST", "1", 1);
    isel = "buggy,buggy-write,ref";
    quick = 1;
  }
  PAGE = (size_t)sysconf(_SC_PAGESIZE);
  if (!jobs) jobs = default_jobs();
  impls_init();
  struct utsname u;
  uname(&u);

  if (list) {
    for (int i = 0; i < n_impls; i++) {
      printf("%-12s %-36s %s:", impls[i].name, impls[i].desc, impl_usable(&impls[i]) ? "" : " (unavailable)");
      for (int f = 0; f < F_COUNT; f++)
        if (impl_func(&impls[i], f)) printf(" %s", func_names[f]);
      printf("\n");
    }
    printf("\n");
    for (int t = 0; t < N_TESTS; t++)
      printf("%-8s %-13s %-4s %s\n", func_names[tests[t].func], tests[t].name,
             tests[t].kind == REQ ? "REQ" : "INFO", tests[t].what);
    return 0;
  }

  job_t *all = calloc((size_t)n_impls * N_TESTS, sizeof *all);
  if (!all) { perror("calloc"); return 2; }
  int nj = 0;
  for (int i = 0; i < n_impls; i++) {
    if (!name_selected(isel, impls[i].name) || !impl_usable(&impls[i])) continue;
    for (int t = 0; t < N_TESTS; t++) {
      if (!name_selected(fsel, func_names[tests[t].func]) || !name_selected(tsel, tests[t].name)) continue;
      if (!impl_func(&impls[i], tests[t].func)) continue;
      if (selftest && !selftest_expected(&impls[i], &tests[t])) continue;
      all[nj++] = (job_t){.impl = i, .test = t};
    }
  }
  if (jobs > nj) jobs = nj;
  if (!nj) { fprintf(stderr, "no matching checks\n"); return 2; }
  fflush(stdout);
  int next = 0, running = 0, done = 0;
  job_t **slot = calloc((size_t)jobs, sizeof *slot);
  if (!slot) { perror("calloc"); return 2; }
  while (done < nj) {
    while (running < jobs && next < nj) {
      job_t *j = &all[next++];
      int pfd[2];
      if (pipe(pfd)) { perror("pipe"); return 2; }
      j->prog = mmap(NULL, sizeof(progress_t), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
      if (j->prog == MAP_FAILED) { perror("mmap"); return 2; }
      j->t0 = now();
      j->pid = fork();
      if (j->pid < 0) { perror("fork"); return 2; }
      if (j->pid == 0) {
        close(pfd[0]);
        j->fd = pfd[1];
        run_child(j);
      }
      close(pfd[1]);
      j->fd = pfd[0];
      for (int s = 0; s < jobs; s++)
        if (!slot[s]) { slot[s] = j; break; }
      running++;
    }
    int st;
    pid_t pid;
    do { pid = wait(&st); } while (pid < 0 && errno == EINTR);
    if (pid < 0) { perror("wait"); return 2; }
    for (int s = 0; s < jobs; s++)
      if (slot[s] && slot[s]->pid == pid) {
        job_t *j = slot[s];
        finish(j, st);
        slot[s] = NULL;
        running--, done++;
        const test_t *t = &tests[j->test];
        if (!selftest && strcmp(j->status, "ok") && strcmp(j->status, "SKIP"))
          fprintf(stderr, "%-11s %-8s %-13s %-4s %-7s %s\n", impls[j->impl].name,
                  func_names[t->func], t->name, t->kind == REQ ? "REQ" : "INFO", j->status, j->detail);
        break;
      }
  }

  int ran = 0, errors = 0;
  for (int k = 0; k < nj; k++) {
    ran |= strcmp(all[k].status, "SKIP") != 0;
    errors |= !strcmp(all[k].status, "ERROR") || !strcmp(all[k].status, "TIMEOUT");
  }
  if (!ran) { fprintf(stderr, "all matching checks skipped\n"); return 2; }
  if (csv) {
    FILE *f = fopen(csv, "w");
    if (!f) { perror(csv); return 2; }
    fprintf(f, "arch,impl,func,test,kind,status,checks,fails,seconds,detail\n");
    for (int k = 0; k < nj; k++) {
      job_t *j = &all[k];
      const test_t *t = &tests[j->test];
      fprintf(f, "%s,%s,%s,%s,%s,%s,%ld,%ld,%.2f,", u.machine, impls[j->impl].name,
              func_names[t->func], t->name, t->kind == REQ ? "REQ" : "INFO", j->status, j->checks,
              j->fails, j->secs);
      csv_field(f, j->detail);
      fputc('\n', f);
    }
    if (fclose(f)) { perror(csv); return 2; }
  }

  if (selftest) return check_selftest(all, nj);
  if (errors) return 2;

  // Summary: impl x func; REQ problems listed by test name, INFO results as +/-.
  printf("\n%s  (%s)%s\n\nREQUIRED behavior (ISO C and bcmp):\n%-12s", u.machine, u.release,
         quick ? "  [quick]" : "", "");
  for (int f = 0; f < F_COUNT; f++) printf(" %-10s", func_names[f]);
  printf("\n");
  int bad = 0;
  for (int i = 0; i < n_impls; i++) {
    int any = 0, skipped[F_COUNT] = {0};
    char line[F_COUNT][256] = {{0}};
    for (int k = 0; k < nj; k++) {
      job_t *j = &all[k];
      if (j->impl != i) continue;
      const test_t *t = &tests[j->test];
      if (t->kind != REQ) continue;
      any = 1;
      if (!strcmp(j->status, "SKIP")) { skipped[t->func] = 1; continue; }
      if (!line[t->func][0]) snprintf(line[t->func], 256, "ok");
      if (strcmp(j->status, "ok")) {
        bad = 1;
        if (!strcmp(line[t->func], "ok")) line[t->func][0] = 0;
        size_t l = strlen(line[t->func]);
        snprintf(line[t->func] + l, 256 - l, "%s%s%s", l ? "," : "", t->name,
                 strcmp(j->status, "FAIL") ? "!" : "");
      }
    }
    if (!any) continue;
    printf("%-12s", impls[i].name);
    for (int f = 0; f < F_COUNT; f++) {
      const char *label = line[f][0] ? line[f] : "-";
      if (skipped[f] && !line[f][0]) label = "skipped";
      if (skipped[f] && !strcmp(label, "ok")) label = "partial";
      printf(" %-10s", label);
    }
    printf("\n");
  }
  printf("\nBEYOND-STANDARD behavior (+ = holds, - = does not, ! = crashed):\n%-12s", "");
  for (int t = 0; t < N_TESTS; t++)
    if (tests[t].kind == INFO && name_selected(fsel, func_names[tests[t].func]) && name_selected(tsel, tests[t].name)) {
      char h[32];
      snprintf(h, sizeof h, "%s:%s", func_names[tests[t].func], tests[t].name);
      printf(" %-17s", h);
    }
  printf("\n");
  for (int i = 0; i < n_impls; i++) {
    int any = 0;
    for (int k = 0; k < nj; k++) any |= all[k].impl == i && tests[all[k].test].kind == INFO;
    if (!any) continue;
    printf("%-12s", impls[i].name);
    for (int t = 0; t < N_TESTS; t++) {
      if (tests[t].kind != INFO || !name_selected(fsel, func_names[tests[t].func]) || !name_selected(tsel, tests[t].name)) continue;
      const char *v = "";
      for (int k = 0; k < nj; k++)
        if (all[k].impl == i && all[k].test == t)
          v = !strcmp(all[k].status, "SKIP") ? "skip" : !strcmp(all[k].status, "ok") ? "+" : !strcmp(all[k].status, "FAIL") ? "-" : "!";
      printf(" %-17s", v);
    }
    printf("\n");
  }
  printf("\nlegend: test! = crashed/timed out; details on stderr%s\n", csv ? " and in the CSV" : "");
  return bad;
}
