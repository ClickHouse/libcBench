#define _GNU_SOURCE
#include "impls.h"

#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#if defined(__aarch64__)
#include <asm/hwcap.h>
#include <sys/auxv.h>
#endif

const char *const func_names[F_COUNT] = {"memcpy", "memmove", "memset", "memcmp",
                                         "bcmp",   "memchr",  "strlen"};

#define DECL_STD(p)                                                  \
  void *p##_memcpy(void *, const void *, size_t);                    \
  void *p##_memmove(void *, const void *, size_t);                   \
  void *p##_memset(void *, int, size_t);                             \
  int p##_memcmp(const void *, const void *, size_t);                \
  int p##_bcmp(const void *, const void *, size_t);                  \
  void *p##_memchr(const void *, int, size_t);                       \
  size_t p##_strlen(const char *);
#define STD(p) p##_memcpy, p##_memmove, p##_memset, p##_memcmp, p##_bcmp, p##_memchr, p##_strlen

DECL_STD(fbsd)
DECL_STD(uclibc)
// Per-ISA builds; wrapper libs provide only some functions, the rest stay NULL.
#define W __attribute__((weak))
#define DECL_WEAK(p)                                                 \
  W void *p##_memcpy(void *, const void *, size_t);                  \
  W void *p##_memmove(void *, const void *, size_t);                 \
  W void *p##_memset(void *, int, size_t);                           \
  W int p##_memcmp(const void *, const void *, size_t);              \
  W int p##_bcmp(const void *, const void *, size_t);                \
  W void *p##_memchr(const void *, int, size_t);                     \
  W size_t p##_strlen(const char *);
#define VARIANT(lib, id, flags) DECL_WEAK(lib##_##id)
#include "variants.h"
#undef VARIANT

void *folly_memcpy(void *, const void *, size_t);
void *folly_memmove(void *, const void *, size_t);
void *folly_memset(void *, int, size_t);
void *rep_memcpy(void *, const void *, size_t);
void *rep_memmove(void *, const void *, size_t);
void *rep_memset(void *, int, size_t);
int ref_bcmp(const void *, const void *, size_t);
DECL_STD(buggy)
void *buggy_source_write(void *, const void *, size_t);
static int selftest_only(void) { const char *e = getenv("CHECK_SELFTEST"); return e && *e == '1'; }

// glibc: whatever its ifunc resolver picks for this process (GLIBC_TUNABLES applies).
#define GLIBC (memcpy_fn)memcpy, (memcpy_fn)memmove, (memset_fn)memset, (memcmp_fn)memcmp, \
              (memcmp_fn)bcmp, (memchr_fn)memchr, (strlen_fn)strlen

#if defined(__x86_64__)
// bionic x86_64 (Intel Silvermont/Kaby Lake asm). bionic dispatches memset on AVX2.
void *bionic_memcpy(void *, const void *, size_t);
void *bionic_memmove(void *, const void *, size_t);
void *bionic_memset_avx2(void *, int, size_t);
void *bionic_memset_generic(void *, int, size_t);
int bionic_memcmp(const void *, const void *, size_t);
size_t bionic_strlen(const char *);
extern size_t bionic___x86_data_cache_size, bionic___x86_data_cache_size_half,
    bionic___x86_shared_cache_size, bionic___x86_shared_cache_size_half;

static int has_avx2(void) { return __builtin_cpu_supports("avx2"); }
void *cosmo_memcpy_jart(void *, const void *, size_t);
DECL_STD(pg83_str)
DECL_STD(clickhouse)
#endif

#if defined(__aarch64__)
#define AOR_DECL_CPY(n) void *aor___##n(void *, const void *, size_t);
#define AOR_DECL_SET(n) void *aor___##n(void *, int, size_t);
#define AOR_DECL_CHR(n) void *aor___##n(const void *, int, size_t);
#define AOR_DECL_LEN(n) size_t aor___##n(const char *);
AOR_DECL_CPY(memcpy_aarch64) AOR_DECL_CPY(memmove_aarch64)
AOR_DECL_CPY(memcpy_aarch64_simd) AOR_DECL_CPY(memmove_aarch64_simd)
AOR_DECL_CPY(memcpy_aarch64_sve) AOR_DECL_CPY(memmove_aarch64_sve)
AOR_DECL_CPY(memcpy_aarch64_mops) AOR_DECL_CPY(memmove_aarch64_mops)
AOR_DECL_CPY(memcpy_aarch64_nt) AOR_DECL_CPY(memmove_aarch64_nt)
AOR_DECL_SET(memset_aarch64) AOR_DECL_SET(memset_scalar) AOR_DECL_SET(memset_aarch64_sve)
AOR_DECL_SET(memset_aarch64_mops) AOR_DECL_SET(memset_aarch64_nt)
AOR_DECL_CHR(memchr_aarch64) AOR_DECL_CHR(memchr_aarch64_mte) AOR_DECL_CHR(memchr_scalar)
AOR_DECL_CHR(memchr_aarch64_sve2)
AOR_DECL_LEN(strlen_aarch64) AOR_DECL_LEN(strlen_aarch64_mte) AOR_DECL_LEN(strlen_aarch64_sve2)
int aor___memcmp_aarch64(const void *, const void *, size_t);

static int has_sve(void) { return !!(getauxval(AT_HWCAP) & HWCAP_SVE); }
static int has_sve2(void) { return !!(getauxval(AT_HWCAP2) & HWCAP2_SVE2); }
#ifndef HWCAP2_MOPS
#define HWCAP2_MOPS (1UL << 43)
#endif
#ifndef HWCAP2_MTE
#define HWCAP2_MTE (1 << 18)
#endif
static int has_mops(void) { return !!(getauxval(AT_HWCAP2) & HWCAP2_MOPS); }

// Adapted from Bionic's arm64 dispatch policy (2019 The Android Open Source Project).
// See licenses/Bionic.txt for the copyright notice and terms.
static int is_oryon(void) {
  if (!(getauxval(AT_HWCAP) & HWCAP_CPUID)) return 0;
  unsigned long midr;
  __asm__ __volatile__("mrs %0, MIDR_EL1" : "=r"(midr));
  unsigned cpu = (midr >> 20) & 0xfff;
  return cpu >= (('Q' << 4) | 1) && cpu <= (('Q' << 4) | 5);
}
static void bionic_resolve(impl_t *im) {
  unsigned long h2 = getauxval(AT_HWCAP2);
  if (h2 & HWCAP2_MOPS) {
    im->memcpy = im->memmove = aor___memmove_aarch64_mops;
    im->memset = aor___memset_aarch64_mops;
  } else if (is_oryon()) {
    im->memcpy = aor___memcpy_aarch64_nt;
    im->memmove = aor___memmove_aarch64_nt;
    im->memset = aor___memset_aarch64_nt;
  } else if (getauxval(AT_HWCAP) & HWCAP_ASIMD) {
    im->memcpy = aor___memcpy_aarch64_simd;
    im->memmove = aor___memmove_aarch64_simd;
    im->memset = aor___memset_aarch64;
  } else {
    im->memcpy = aor___memcpy_aarch64;
    im->memmove = aor___memmove_aarch64;
    im->memset = aor___memset_aarch64;
  }
  im->memchr = (h2 & HWCAP2_MTE) ? aor___memchr_aarch64_mte : aor___memchr_aarch64;
  im->strlen = (h2 & HWCAP2_MTE) ? aor___strlen_aarch64_mte : aor___strlen_aarch64;
}
#endif

impl_t impls[] = {
    {"ref", "byte loops (oracle)", NULL, ref_memcpy, ref_memmove, ref_memset, ref_memcmp,
     ref_bcmp, ref_memchr, ref_strlen},
    {"buggy", "deliberately broken (check --selftest)", selftest_only, STD(buggy)},
    {"buggy-write", "writes through source", selftest_only, buggy_source_write},
    {"glibc", "host glibc, ifunc-selected", NULL, GLIBC},
#define VARIANT(lib, id, flags) {#lib "-" #id, #lib " " flags, NULL, STD(lib##_##id), #id},
#include "variants.h"
#undef VARIANT
    {"uclibc-ng", "uClibc-ng optimized string routines", NULL, STD(uclibc)},
    {"freebsd", "FreeBSD 13.4 libc.a", NULL, STD(fbsd)},
#if defined(__x86_64__)
    {"bionic", "bionic x86_64 asm", NULL, bionic_memcpy, bionic_memmove, NULL /* resolved */,
     bionic_memcmp, NULL, NULL, bionic_strlen},
    {"bionic-sse2", "bionic x86_64, sse2 memset", NULL, NULL, NULL, bionic_memset_generic, NULL,
     NULL, NULL, NULL},
    {"cosmo", "Cosmopolitan libc memcpy (jart)", NULL, cosmo_memcpy_jart},
    {"pg83/str", "pg83/str x86_64 runtime dispatch", NULL, STD(pg83_str)},
    {"folly", "Folly x86_64 AVX2", has_avx2, folly_memcpy, folly_memmove, folly_memset},
    // ClickHouse also builds unmodified LLVM libc `memcmp` and `bcmp`. Only time its own routines.
    {"clickhouse", "ClickHouse x86-64-v3 with runtime AVX-512 dispatch", NULL,
     clickhouse_memcpy, clickhouse_memmove, clickhouse_memset, NULL, NULL,
     clickhouse_memchr, clickhouse_strlen, "v3"},
    {"rep", "rep movsb/stosb", NULL, rep_memcpy, rep_memmove, rep_memset, NULL, NULL, NULL, NULL},
#elif defined(__aarch64__)
    {"aor", "ARM optimized-routines generic", NULL, aor___memcpy_aarch64,
     aor___memmove_aarch64, aor___memset_aarch64, aor___memcmp_aarch64, NULL,
     aor___memchr_aarch64, aor___strlen_aarch64},
    {"aor-simd", "AOR advsimd memcpy", NULL, aor___memcpy_aarch64_simd,
     aor___memmove_aarch64_simd, NULL, NULL, NULL, NULL, NULL},
    {"aor-scalar", "AOR scalar", NULL, NULL, NULL, aor___memset_scalar, NULL, NULL,
     aor___memchr_scalar, NULL},
    {"aor-mte", "AOR MTE-safe", NULL, NULL, NULL, NULL, NULL, NULL, aor___memchr_aarch64_mte,
     aor___strlen_aarch64_mte},
    {"aor-sve", "AOR SVE", has_sve, aor___memcpy_aarch64_sve, aor___memmove_aarch64_sve,
     aor___memset_aarch64_sve, NULL, NULL, NULL, NULL},
    {"aor-sve2", "AOR SVE2", has_sve2, NULL, NULL, NULL, NULL, NULL, aor___memchr_aarch64_sve2,
     aor___strlen_aarch64_sve2},
    {"aor-mops", "AOR FEAT_MOPS", has_mops, aor___memcpy_aarch64_mops,
     aor___memmove_aarch64_mops, aor___memset_aarch64_mops, NULL, NULL, NULL, NULL},
    {"aor-nt", "bionic Oryon non-temporal", NULL, aor___memcpy_aarch64_nt,
     aor___memmove_aarch64_nt, aor___memset_aarch64_nt, NULL, NULL, NULL, NULL},
    {"bionic", "bionic arm64 dispatch over AOR", .memcmp = aor___memcmp_aarch64},
    {"folly", "Folly arm64 ifunc dispatch"},
#endif
};
const int n_impls = sizeof(impls) / sizeof(impls[0]);

static char glibc_sym[F_COUNT][64];
const char *glibc_resolved(int f) { return glibc_sym[f]; }

// Map each glibc function pointer (already ifunc-resolved) back to the internal
// symbol name, e.g. __memmove_avx512_unaligned_erms. Needs symbols: libc.so.6 itself
// if unstripped, else $GLIBC_DEBUGINFO (e.g. from `debuginfod-find debuginfo`).
static void resolve_glibc_names(void) {
  const void *ptrs[F_COUNT] = {(void *)memcpy, (void *)memmove, (void *)memset, (void *)memcmp,
                               (void *)bcmp, (void *)memchr, (void *)strlen};
  uintptr_t off[F_COUNT];
  Dl_info info;
  if (!dladdr(ptrs[0], &info)) return;
  for (int f = 0; f < F_COUNT; f++) {
    Dl_info i2;
    off[f] = dladdr(ptrs[f], &i2) ? (uintptr_t)ptrs[f] - (uintptr_t)i2.dli_fbase : 0;
  }
  const char *file = getenv("GLIBC_DEBUGINFO");
  if (!file || !*file) file = info.dli_fname;
  char cmd[600];
  snprintf(cmd, sizeof cmd, "nm '%s' 2>/dev/null", file);
  FILE *p = popen(cmd, "r");
  if (!p) return;
  char line[512];
  int glibc_score[F_COUNT] = {0};
  while (fgets(line, sizeof line, p)) {
    unsigned long a;
    char t, name[256];
    if (sscanf(line, "%lx %c %255s", &a, &t, name) != 3) continue;
    if (!strncmp(name, "__GI_", 5) || !strncmp(name, "__EI_", 5)) continue;
    // Several aliases share an address (memcmp, __memcmpeq, __memcmp_generic): prefer the
    // ifunc variant "__<func>_*", then the plain name, then anything else.
    for (int f = 0; f < F_COUNT; f++) {
      if (!off[f] || a != off[f]) continue;
      char pre[32];
      snprintf(pre, sizeof pre, "__%s_", func_names[f]);
      int score = !strncmp(name, pre, strlen(pre)) ? 3 : !strcmp(name, func_names[f]) ? 2 : 1;
      if (score > glibc_score[f]) {
        glibc_score[f] = score;
        snprintf(glibc_sym[f], sizeof glibc_sym[f], "%s", name);
      }
    }
  }
  pclose(p);
}

void impls_init(void) {
  const char *label = getenv("GLIBC_LABEL"); // set by run scripts under GLIBC_TUNABLES
  resolve_glibc_names();
#if defined(__x86_64__)
  // Same as bionic's __libc_init_x86_cache_info.
  long l1 = sysconf(_SC_LEVEL1_DCACHE_SIZE), l2 = sysconf(_SC_LEVEL2_CACHE_SIZE);
  if (l1 > 0) bionic___x86_data_cache_size = l1, bionic___x86_data_cache_size_half = l1 / 2;
  if (l2 > 0) bionic___x86_shared_cache_size = l2, bionic___x86_shared_cache_size_half = l2 / 2;
#endif
  for (int i = 0; i < n_impls; i++) {
    impl_t *im = &impls[i];
    if (label && *label && !strcmp(im->name, "glibc")) im->name = label;
#if defined(__aarch64__)
    else if (!strcmp(im->name, "folly")) {
      // Static initializers would point at PLT stubs instead of the resolved IFUNC targets.
      im->memcpy = folly_memcpy;
      im->memmove = folly_memmove;
      im->memset = folly_memset;
    }
#endif
    else if (!strcmp(im->name, "bionic")) {
      // Install the resolved targets directly so timed calls pay one indirect call.
#if defined(__x86_64__)
      im->memset = has_avx2() ? bionic_memset_avx2 : bionic_memset_generic;
      if (!__builtin_cpu_supports("sse4.1")) im->memcmp = NULL;
#elif defined(__aarch64__)
      bionic_resolve(im);
#endif
    }
  }
}

const void *impl_func(const impl_t *im, int f) {
  switch (f) {
  case F_MEMCPY: return im->memcpy;
  case F_MEMMOVE: return im->memmove;
  case F_MEMSET: return im->memset;
  case F_MEMCMP: return im->memcmp;
  case F_BCMP: return im->bcmp;
  case F_MEMCHR: return im->memchr;
  case F_STRLEN: return im->strlen;
  }
  return NULL;
}

int isa_supported(const char *id) {
  if (!strcmp(id, "native")) return 1; // built on this machine
#if defined(__x86_64__)
  if (!strcmp(id, "v1")) return 1;
  if (!strcmp(id, "v2")) return __builtin_cpu_supports("x86-64-v2");
  if (!strcmp(id, "v3")) return __builtin_cpu_supports("x86-64-v3");
  if (!strcmp(id, "v4")) return __builtin_cpu_supports("x86-64-v4");
#elif defined(__aarch64__)
  unsigned long h = getauxval(AT_HWCAP);
  // v8.2-a = LSE atomics + RDM (8.1) + DC CVAP (8.2), the ones the kernel reports.
  int v82 = (h & HWCAP_ATOMICS) && (h & HWCAP_ASIMDRDM) && (h & HWCAP_DCPOP);
  if (!strcmp(id, "v8")) return 1;
  if (!strcmp(id, "v8_2")) return v82;
  if (!strcmp(id, "sve")) return v82 && has_sve();
  if (!strcmp(id, "sve2")) return v82 && has_sve2();
  if (!strcmp(id, "mops")) return v82 && has_mops();
#endif
  return 0;
}

int impl_usable(const impl_t *im) {
  if (im->isa && !isa_supported(im->isa)) return 0;
  return !im->available || im->available();
}

int name_selected(const char *list, const char *name) {
  if (!list || !*list || !strcmp(list, "all")) return 1;
  size_t n = strlen(name);
  for (const char *p = list; *p;) {
    const char *e = strchr(p, ',');
    size_t l = e ? (size_t)(e - p) : strlen(p);
    if (l == n && !strncmp(p, name, n)) return 1;
    if (!e) break;
    p = e + 1;
  }
  return 0;
}

static const struct {
  const char *impl, *func, *same;
} dups[] = {
#define DUP(i, f, s) {i, f, s},
#include "dups.h"
#undef DUP
    {NULL, NULL, NULL}};

const char *impl_dup_of(const impl_t *im, int f, const char *selected) {
  for (int i = 0; dups[i].impl; i++) {
    if (strcmp(dups[i].impl, im->name) || strcmp(dups[i].func, func_names[f])) continue;
    const char *target = dups[i].same;
    if (!name_selected(selected, target)) return NULL;
    for (int j = 0; j < n_impls; j++)
      if (!strcmp(impls[j].name, target) && impl_usable(&impls[j]) && impl_func(&impls[j], f))
        return target;
  }
  return NULL;
}
