// Performance benchmark for memory functions across libc implementations.
//
// Modes:
//   sweep  fixed size per measurement (hot buffers, perfectly predicted branches),
//          aligned and misaligned, 0 B .. 256 MiB
//   dist   sizes drawn at random per call -- the Google fleet distributions shipped
//          with llvm-libc (libc/benchmarks/distributions) plus synthetic uniform /
//          log-uniform ones -- at random offsets inside an address window,
//          alternating copy direction, so size-dispatch branches are not trivially
//          predicted
//
// --threads 1,2,4,... runs the same work on N threads at once, each pinned to its
// own CPU from the affinity mask (use taskset -c LIST) with private buffers: memory
// functions that win single-threaded can lose once the memory bus is saturated.
//
// Reports ns/call (per thread), aggregate GB/s across threads, and core cycles +
// instructions per call (thread 0) from perf_event_open when available.
#define _GNU_SOURCE
#include "impls.h"

#include <getopt.h>
#include <linux/perf_event.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

// ------------------------------------------------------------------ bench kinds

enum {
  B_MEMCPY,
  B_MEMMOVE,     // non-overlapping
  B_MEMMOVE_FWD, // overlapping, dst < src (forward copy is safe)
  B_MEMMOVE_BWD, // overlapping, dst > src (needs backward copy)
  B_MEMSET,      // c = 0x5a
  B_MEMSET0,     // c = 0 (arm64 implementations may use DC ZVA)
  B_MEMCMP,      // equal buffers: full-length compare
  B_BCMP,
  B_MEMCHR, // match at the last byte (sweep) / absent (dist)
  B_STRLEN, // NUL at n
  B_COUNT
};
static const char *const bnames[B_COUNT] = {"memcpy", "memmove", "memmove-fwd", "memmove-bwd",
                                            "memset", "memset0", "memcmp", "bcmp",
                                            "memchr", "strlen"};
static const int bfunc[B_COUNT] = {F_MEMCPY, F_MEMMOVE, F_MEMMOVE, F_MEMMOVE, F_MEMSET,
                                   F_MEMSET, F_MEMCMP, F_BCMP, F_MEMCHR, F_STRLEN};

static size_t overlap_delta(size_t n) { return n / 4 ? n / 4 : 1; }

// ------------------------------------------------------------------ timing

static double now_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
  return ts.tv_sec * 1e9 + ts.tv_nsec;
}

static int pfd_cyc = -1, pfd_ins = -1;

static int perf_open(uint64_t config) {
  struct perf_event_attr a = {0};
  a.type = PERF_TYPE_HARDWARE;
  a.size = sizeof a;
  a.config = config;
  a.exclude_kernel = 1;
  a.exclude_hv = 1;
  return (int)syscall(SYS_perf_event_open, &a, 0, -1, -1, 0);
}

static uint64_t perf_read(int fd) {
  uint64_t v = 0;
  if (fd < 0) return 0;
  if (read(fd, &v, sizeof v) != sizeof v) {
    fprintf(stderr, "cannot read performance counter\n");
    exit(1);
  }
  return v;
}

static _Thread_local volatile uintptr_t sink;

typedef struct {
  int kind;
  const void *fn;
  unsigned char *d, *s;
  size_t n;
  // dist mode (cnt > 0): per-call sizes and offsets into d / s
  size_t cnt;
  const uint32_t *sizes, *doff, *soff;
} work_t;

// Each kind gets its own loop so the indirect call is the only thing in the body.
__attribute__((noinline)) static void run_fixed(const work_t *w, long iters) {
  unsigned char *d = w->d, *s = w->s;
  size_t n = w->n;
  uintptr_t acc = 0;
  switch (w->kind) {
  case B_MEMCPY:
  case B_MEMMOVE:
  case B_MEMMOVE_FWD:
  case B_MEMMOVE_BWD: {
    memcpy_fn f = (memcpy_fn)w->fn;
    for (long i = 0; i < iters; i++) f(d, s, n);
    break;
  }
  case B_MEMSET:
  case B_MEMSET0: {
    memset_fn f = (memset_fn)w->fn;
    int c = w->kind == B_MEMSET ? 0x5a : 0;
    for (long i = 0; i < iters; i++) f(d, c, n);
    break;
  }
  case B_MEMCMP:
  case B_BCMP: {
    memcmp_fn f = (memcmp_fn)w->fn;
    for (long i = 0; i < iters; i++) acc += f(d, s, n);
    break;
  }
  case B_MEMCHR: {
    memchr_fn f = (memchr_fn)w->fn;
    for (long i = 0; i < iters; i++) acc += (uintptr_t)f(s, 0x5a, n);
    break;
  }
  case B_STRLEN: {
    strlen_fn f = (strlen_fn)w->fn;
    for (long i = 0; i < iters; i++) acc += f((const char *)s);
    break;
  }
  }
  sink = acc;
}

__attribute__((noinline)) static void run_dist(const work_t *w, long iters) {
  uintptr_t acc = 0;
  size_t cnt = w->cnt;
  const uint32_t *sz = w->sizes, *dof = w->doff, *sof = w->soff;
  unsigned char *d = w->d, *s = w->s;
  for (long it = 0; it < iters; it++) {
    switch (w->kind) {
    case B_MEMCPY:
    case B_MEMMOVE: {
      memcpy_fn f = (memcpy_fn)w->fn;
      // alternate direction: d->s on odd calls
      for (size_t i = 0; i + 1 < cnt; i += 2) {
        f(d + dof[i], s + sof[i], sz[i]);
        f(s + sof[i + 1], d + dof[i + 1], sz[i + 1]);
      }
      break;
    }
    case B_MEMSET:
    case B_MEMSET0: {
      memset_fn f = (memset_fn)w->fn;
      int c = w->kind == B_MEMSET ? 0x5a : 0;
      for (size_t i = 0; i < cnt; i++) f(d + dof[i], c, sz[i]);
      break;
    }
    case B_MEMCMP:
    case B_BCMP: {
      memcmp_fn f = (memcmp_fn)w->fn;
      for (size_t i = 0; i < cnt; i++) acc += f(d + dof[i], s + dof[i], sz[i]);
      break;
    }
    case B_MEMCHR: {
      memchr_fn f = (memchr_fn)w->fn;
      for (size_t i = 0; i < cnt; i++) acc += (uintptr_t)f(s + sof[i], 0x5a, sz[i]);
      break;
    }
    }
  }
  sink = acc;
}

static void run_work(const work_t *w, long iters) { (w->cnt ? run_dist : run_fixed)(w, iters); }

// ------------------------------------------------------------------ threads

static double min_time_ns = 20e6;
static int reps = 5;

static int cpus[CPU_SETSIZE], ncpus; // from the affinity mask, in order

typedef struct {
  pthread_t tid;
  int idx;
  work_t w;    // this thread's work (own buffers)
  double start, end; // common monotonic clock across workers
} worker_t;

static worker_t workers[CPU_SETSIZE];
static int nthreads = 1;
static pthread_barrier_t bar_go, bar_done;
static long cur_iters;
static volatile int quit;

static void pin_self(int cpu) {
  cpu_set_t cs;
  CPU_ZERO(&cs);
  CPU_SET(cpu, &cs);
  if (sched_setaffinity(0, sizeof cs, &cs)) {
    perror("sched_setaffinity");
    exit(1);
  }
}

static void check_pthread(int error, const char *what) {
  if (error) {
    fprintf(stderr, "%s: %s\n", what, strerror(error));
    exit(1);
  }
}

static void *worker_main(void *arg) {
  worker_t *me = arg;
  pin_self(cpus[me->idx]);
  for (;;) {
    pthread_barrier_wait(&bar_go);
    if (quit) return NULL;
    me->start = now_ns();
    run_work(&me->w, cur_iters);
    me->end = now_ns();
    pthread_barrier_wait(&bar_done);
  }
}

static void start_threads(int n) {
  nthreads = n;
  check_pthread(pthread_barrier_init(&bar_go, NULL, (unsigned)n), "pthread_barrier_init");
  check_pthread(pthread_barrier_init(&bar_done, NULL, (unsigned)n), "pthread_barrier_init");
  quit = 0;
  for (int i = 1; i < n; i++) {
    workers[i].idx = i;
    check_pthread(pthread_create(&workers[i].tid, NULL, worker_main, &workers[i]), "pthread_create");
  }
  pin_self(cpus[0]); // the main thread is worker 0
}

static void stop_threads(void) {
  quit = 1;
  if (nthreads > 1) pthread_barrier_wait(&bar_go);
  for (int i = 1; i < nthreads; i++) check_pthread(pthread_join(workers[i].tid, NULL), "pthread_join");
  pthread_barrier_destroy(&bar_go);
  pthread_barrier_destroy(&bar_done);
  nthreads = 1;
}

// Run all threads once with cur_iters; returns wall time from first start to last finish.
static double run_all(void) {
  if (nthreads > 1) pthread_barrier_wait(&bar_go);
  workers[0].start = now_ns();
  run_work(&workers[0].w, cur_iters);
  workers[0].end = now_ns();
  if (nthreads > 1) pthread_barrier_wait(&bar_done);
  double first = workers[0].start, last = workers[0].end;
  for (int i = 1; i < nthreads; i++) {
    if (workers[i].start < first) first = workers[i].start;
    if (workers[i].end > last) last = workers[i].end;
  }
  return last - first;
}

typedef struct {
  double ns;   // per unit, per thread (median over reps, mean over threads)
  double cyc;  // thread 0
  double ins;  // thread 0
  double wall; // per unit, wall clock across all workers
} sample_t;

static int cmp_dbl(const void *a, const void *b) {
  double x = *(const double *)a, y = *(const double *)b;
  return (x > y) - (x < y);
}

// Median over reps; a unit is one call (fixed) or one batch (dist).
static sample_t measure(long *iters_out) {
  cur_iters = 1;
  run_all(); // warm up caches / page tables / predictors
  for (;;) {
    double t = run_all();
    if (cur_iters > (1L << 40)) break;
    if (t > min_time_ns / 8) {
      long want = (long)(cur_iters * (min_time_ns / (t > 1 ? t : 1)));
      cur_iters = want > 1 ? want : 1;
      break;
    }
    cur_iters *= 4;
  }
  double ns[64], cyc[64], ins[64], wall[64];
  int R = reps;
  for (int r = 0; r < R; r++) {
    uint64_t c0 = perf_read(pfd_cyc), i0 = perf_read(pfd_ins);
    double w = run_all();
    uint64_t c1 = perf_read(pfd_cyc), i1 = perf_read(pfd_ins);
    double sum = 0;
    for (int i = 0; i < nthreads; i++) sum += workers[i].end - workers[i].start;
    ns[r] = sum / nthreads / cur_iters;
    wall[r] = w / cur_iters;
    cyc[r] = pfd_cyc >= 0 ? (double)(c1 - c0) / cur_iters : NAN;
    ins[r] = pfd_ins >= 0 ? (double)(i1 - i0) / cur_iters : NAN;
  }
  qsort(ns, R, sizeof(double), cmp_dbl);
  qsort(cyc, R, sizeof(double), cmp_dbl);
  qsort(ins, R, sizeof(double), cmp_dbl);
  qsort(wall, R, sizeof(double), cmp_dbl);
  *iters_out = cur_iters;
  return (sample_t){ns[R / 2], cyc[R / 2], ins[R / 2], wall[R / 2]};
}

// ------------------------------------------------------------------ buffers

typedef struct {
  unsigned char *D, *S;
} bufs_t;
static bufs_t bufs[CPU_SETSIZE];
static size_t buf_len;

static unsigned char *big_alloc(size_t n) {
  size_t align = 2u << 20, len = (n + align - 1) / align * align + align;
  unsigned char *p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (p == MAP_FAILED) {
    perror("mmap");
    exit(1);
  }
  unsigned char *a = (unsigned char *)(((uintptr_t)p + align - 1) & ~(uintptr_t)(align - 1));
  madvise(a, len - (size_t)(a - p), MADV_HUGEPAGE); // same TLB conditions for every impl
  return a;
}

// Per-thread buffers, first touched by a thread pinned to that CPU (NUMA-local).
static void *touch_main(void *arg) {
  int i = (int)(intptr_t)arg;
  pin_self(cpus[i]);
  for (size_t k = 0; k < buf_len; k += 4096) bufs[i].D[k] = bufs[i].S[k] = 1;
  return NULL;
}

static void alloc_bufs(int n, size_t len) {
  buf_len = len;
  pthread_t t[CPU_SETSIZE];
  for (int i = 0; i < n; i++) {
    bufs[i].D = big_alloc(len), bufs[i].S = big_alloc(len);
    check_pthread(pthread_create(&t[i], NULL, touch_main, (void *)(intptr_t)i), "pthread_create");
  }
  for (int i = 0; i < n; i++) check_pthread(pthread_join(t[i], NULL), "pthread_join");
}

// ------------------------------------------------------------------ distributions

enum { D_TABLE, D_UNIFORM, D_LOGUNIFORM };
enum { DIST_BINS = 4097 }; // sizes 0 through 4096 inclusive
typedef struct {
  char name[64];
  int type;
  int kinds[4], nk; // -1 terminated list of bench kinds it applies to
  double p[DIST_BINS];
  int np;
  size_t lo, hi; // synthetic
} dist_t;

static int add_synthetic(dist_t *v, int n) {
  static const struct {
    const char *name;
    int type;
    size_t lo, hi;
  } syn[] = {{"uniform-0-64", D_UNIFORM, 0, 64},         {"uniform-0-256", D_UNIFORM, 0, 256},
             {"uniform-0-4K", D_UNIFORM, 0, 4096},       {"uniform-4K-64K", D_UNIFORM, 4096, 65536},
             {"loguniform-1-1M", D_LOGUNIFORM, 1, 1 << 20}};
  for (size_t i = 0; i < sizeof syn / sizeof syn[0]; i++) {
    dist_t *d = &v[n++];
    snprintf(d->name, sizeof d->name, "%s", syn[i].name);
    d->type = syn[i].type, d->lo = syn[i].lo, d->hi = syn[i].hi;
    int k[] = {B_MEMCPY, B_MEMSET, B_MEMCMP, B_MEMCHR};
    memcpy(d->kinds, k, sizeof k);
    d->nk = 4;
  }
  return n;
}

static int load_dists(const char *dir, dist_t **out) {
  static const struct {
    const char *prefix;
    int kinds[4], nk;
  } map[] = {{"Memcpy", {B_MEMCPY}, 1},
             {"Memmove", {B_MEMMOVE}, 1},
             {"Memset", {B_MEMSET, B_MEMSET0}, 2},
             {"Memcmp", {B_MEMCMP, B_BCMP}, 2},
             {"Uniform384To4096", {B_MEMCPY}, 1}};
  static const char *const letters = "ABDLMQSUW";
  dist_t *v = calloc(64, sizeof *v);
  if (!v) { perror("calloc"); exit(1); }
  int n = 0;
  for (size_t m = 0; m < sizeof map / sizeof map[0]; m++) {
    for (const char *l = letters; *l; l++) {
      char path[1024], name[64];
      if (!strcmp(map[m].prefix, "Uniform384To4096")) {
        if (l != letters) break;
        snprintf(name, sizeof name, "%s", map[m].prefix);
      } else {
        snprintf(name, sizeof name, "%sGoogle%c", map[m].prefix, *l);
      }
      snprintf(path, sizeof path, "%s/%s.csv", dir, name);
      FILE *f = fopen(path, "r");
      if (!f) { perror(path); exit(1); }
      dist_t *d = &v[n];
      snprintf(d->name, sizeof d->name, "%s", name);
      d->type = D_TABLE;
      memcpy(d->kinds, map[m].kinds, sizeof d->kinds);
      d->nk = map[m].nk;
      double total = 0;
      char sep;
      do {
        double weight;
        if (d->np == DIST_BINS || fscanf(f, "%lf", &weight) != 1 || weight < 0 || !isfinite(weight)) {
          fprintf(stderr, "invalid distribution: %s\n", path);
          exit(1);
        }
        total += weight;
        d->p[d->np++] = weight;
      } while (fscanf(f, " %c", &sep) == 1 && sep == ',');
      if (!feof(f) || ferror(f) || !isfinite(total) || total == 0 ||
          (!strcmp(name, "Uniform384To4096") && d->np != DIST_BINS)) {
        fprintf(stderr, "invalid distribution: %s\n", path);
        exit(1);
      }
      fclose(f);
      n++;
    }
  }
  n = add_synthetic(v, n);
  *out = v;
  return n;
}

static int dist_applies(const dist_t *d, int b) {
  for (int j = 0; j < d->nk; j++)
    if (d->kinds[j] == b) return 1;
  return 0;
}

static size_t dist_max(const dist_t *d) { return d->type == D_TABLE ? (size_t)d->np - 1 : d->hi; }

enum { CNT = 8192 };
typedef struct {
  uint32_t sz[CNT], dof[CNT], sof[CNT];
  double bytes;
} plan_t;

static void make_plan(plan_t *p, const dist_t *ds, size_t window, uint64_t seed) {
  double cum[DIST_BINS], tot = 0;
  if (ds->type == D_TABLE)
    for (int j = 0; j < ds->np; j++) cum[j] = (tot += ds->p[j]);
  uint64_t x = 0x243F6A8885A308D3ull ^ seed;
#define NEXT() (x ^= x << 13, x ^= x >> 7, x ^= x << 17, x)
  p->bytes = 0;
  for (int j = 0; j < CNT; j++) {
    double u01 = (double)(NEXT() >> 11) / 9007199254740992.0;
    size_t n;
    if (ds->type == D_TABLE) {
      int lo = 0, hi = ds->np - 1;
      double t = u01 * tot;
      while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (cum[mid] < t) lo = mid + 1; else hi = mid;
      }
      n = (size_t)lo;
    } else if (ds->type == D_UNIFORM) {
      n = ds->lo + (size_t)(u01 * (double)(ds->hi - ds->lo + 1));
      if (n > ds->hi) n = ds->hi;
    } else {
      n = (size_t)exp(log((double)ds->lo) + u01 * (log((double)ds->hi) - log((double)ds->lo)));
    }
    p->sz[j] = (uint32_t)n;
    size_t room = window - n + 1;
    p->dof[j] = (uint32_t)(NEXT() % room);
    p->sof[j] = (uint32_t)(NEXT() % room);
    p->bytes += (double)n;
  }
#undef NEXT
}

// ------------------------------------------------------------------ main

static const size_t DEFAULT_SIZES[] = {
    0,     1,     2,     3,     4,     5,     6,      7,      8,      12,     15,     16,
    24,    31,    32,    48,    63,    64,    96,     128,    192,    256,    384,    512,
    768,   1024,  1536,  2048,  3072,  4096,  6144,   8192,   12288,  16384,  32768,  65536,
    131072, 262144, 524288, 1 << 20, 2 << 20, 4 << 20, 8 << 20, 16 << 20, 32 << 20, 64 << 20,
    128 << 20, 256 << 20};

static void usage(void) {
  fprintf(stderr,
          "usage: bench [-m sweep|dist|all] [-i impl,..] [-f bench,..] [-o out.csv]\n"
          "             [--threads 1,2,4,..] [--sizes n,n,..] [--max-size N]\n"
          "             [--align aligned|misaligned|both] [--window 32K,1M,..] [--dists name,..]\n"
          "             [--min-time ms] [--reps N] [--dist-dir DIR] [--no-dedupe] [--list]\n"
          "benches: memcpy memmove memmove-fwd memmove-bwd memset memset0 memcmp bcmp memchr strlen\n"
          "threads are pinned to the CPUs of the affinity mask in order: run under taskset -c LIST\n");
  exit(2);
}

static size_t parse_size(const char *s) {
  char *e;
  double v = strtod(s, &e);
  switch (*e) {
  case 'k': case 'K': v *= 1024; break;
  case 'm': case 'M': v *= 1024 * 1024; break;
  case 'g': case 'G': v *= 1024.0 * 1024 * 1024; break;
  }
  if (e == s || (*e && (!strchr("kKmMgG", *e) || e[1])) || !(v >= 0 && v <= (double)SIZE_MAX / 4))
    usage();
  return (size_t)v;
}

static int parse_list(char *arg, size_t *out, int max) {
  int n = 0;
  for (char *t = strtok(arg, ","); t; t = strtok(NULL, ",")) {
    if (n == max) usage();
    out[n++] = parse_size(t);
  }
  if (!n) usage();
  return n;
}

static void fmt_size(char *buf, size_t len, size_t n) {
  if (n >= (1u << 30) && n % (1u << 30) == 0) snprintf(buf, len, "%zuG", n >> 30);
  else if (n >= (1u << 20) && n % (1u << 20) == 0) snprintf(buf, len, "%zuM", n >> 20);
  else if (n >= 1024 && n % 1024 == 0) snprintf(buf, len, "%zuK", n >> 10);
  else snprintf(buf, len, "%zu", n);
}

int main(int argc, char **argv) {
  const char *isel = NULL, *bsel = NULL, *csv = NULL, *mode = "all", *aligns = "both", *dsel = NULL;
  const char *dist_dir = "distributions";
  size_t max_size = 256u << 20;
  size_t sizes[256], nsizes = 0, thr[64] = {1}, windows[16] = {32 << 10};
  int nthr = 1, nwin = 1;
  int dedupe = 1, list = 0;
  static const struct option lo[] = {
      {"sizes", 1, 0, 'S'},    {"max-size", 1, 0, 'M'}, {"align", 1, 0, 'a'},
      {"min-time", 1, 0, 'T'}, {"reps", 1, 0, 'r'},     {"dist-dir", 1, 0, 'D'},
      {"no-dedupe", 0, 0, 'N'}, {"list", 0, 0, 'l'},    {"threads", 1, 0, 't'},
      {"window", 1, 0, 'w'},   {"dists", 1, 0, 'd'},    {0}};
  for (int o; (o = getopt_long(argc, argv, "m:i:f:o:", lo, NULL)) != -1;) switch (o) {
    case 'm': mode = optarg; break;
    case 'i': isel = optarg; break;
    case 'f': bsel = optarg; break;
    case 'o': csv = optarg; break;
    case 'S': nsizes = (size_t)parse_list(optarg, sizes, 256); break;
    case 'M': max_size = parse_size(optarg); break;
    case 'a': aligns = optarg; break;
    case 'T': min_time_ns = atof(optarg) * 1e6; break;
    case 'r': reps = atoi(optarg); break;
    case 'D': dist_dir = optarg; break;
    case 'N': dedupe = 0; break;
    case 'l': list = 1; break;
    case 't': nthr = parse_list(optarg, thr, 64); break;
    case 'w': nwin = parse_list(optarg, windows, 16); break;
    case 'd': dsel = optarg; break;
    default: usage();
    }
  if (optind != argc || reps < 1 || reps > 64 || !(min_time_ns > 0 && min_time_ns <= 1e12) || !nthr || !nwin)
    usage();
  for (int i = 0; i < nthr; i++)
    if (!thr[i] || thr[i] > CPU_SETSIZE) usage();
  for (int i = 0; i < nwin; i++)
    if (!windows[i] || windows[i] > UINT32_MAX) usage();
  if (!nsizes) {
    nsizes = sizeof DEFAULT_SIZES / sizeof DEFAULT_SIZES[0];
    memcpy(sizes, DEFAULT_SIZES, sizeof DEFAULT_SIZES);
  }
  impls_init();

  if (list) {
    for (int i = 0; i < n_impls; i++) {
      printf("%-20s %-36s%s", impls[i].name, impls[i].desc, impl_usable(&impls[i]) ? "" : " (unavailable on this CPU)");
      if (!strncmp(impls[i].name, "glibc", 5))
        for (int f = 0; f < F_COUNT; f++) printf(" %s", glibc_resolved(f)[0] ? glibc_resolved(f) : "?");
      printf("\n");
    }
    return 0;
  }

  cpu_set_t cs;
  if (sched_getaffinity(0, sizeof cs, &cs)) { perror("sched_getaffinity"); return 1; }
  for (int c = 0; c < CPU_SETSIZE; c++)
    if (CPU_ISSET(c, &cs)) cpus[ncpus++] = c;
  int max_thr = 1;
  for (int i = 0; i < nthr; i++)
    if ((int)thr[i] > max_thr) max_thr = (int)thr[i];
  if (max_thr == 1 && ncpus != 1)
    fprintf(stderr, "warning: not pinned to a single CPU (%d allowed); run under taskset -c N\n", ncpus);
  if (max_thr > ncpus) {
    fprintf(stderr, "error: --threads %d needs at least that many CPUs in the affinity mask (have %d); "
                    "use taskset -c LIST\n", max_thr, ncpus);
    return 2;
  }
  pin_self(cpus[0]);
  pfd_cyc = perf_open(PERF_COUNT_HW_CPU_CYCLES);
  pfd_ins = perf_open(PERF_COUNT_HW_INSTRUCTIONS);
  if (pfd_cyc < 0) fprintf(stderr, "note: perf_event_open unavailable, cycles not reported\n");

  struct utsname u;
  uname(&u);
  char cpu_model[128] = "?";
  FILE *ci = fopen("/proc/cpuinfo", "r");
  if (ci) {
    char line[512];
    while (fgets(line, sizeof line, ci)) {
      char *c = strchr(line, ':');
      if (c && (!strncmp(line, "model name", 10) || (!strncmp(line, "CPU part", 8) && cpu_model[0] == '?'))) {
        snprintf(cpu_model, sizeof cpu_model, "%s", c + 2);
        cpu_model[strcspn(cpu_model, "\n")] = 0;
        for (char *p = cpu_model; *p; p++)
          if (*p == ',') *p = ' ';
        if (line[0] == 'm') break;
      }
    }
    fclose(ci);
  }
  char cpulist[256] = "";
  for (int i = 0; i < max_thr; i++) {
    size_t l = strlen(cpulist);
    snprintf(cpulist + l, sizeof cpulist - l, "%s%d", i ? " " : "", cpus[i]);
  }

  FILE *out = csv ? fopen(csv, "w") : stdout;
  if (!out) {
    perror(csv);
    return 1;
  }
  fprintf(out, "arch,cpu,cpus,threads,impl,variant,bench,mode,align,size,window,ns,wall_ns,cycles,"
               "instructions,gbps_per_thread,gbps_total,iters,dup_of,reps,min_time_ms\n");

  int do_sweep = !strcmp(mode, "sweep") || !strcmp(mode, "all");
  int do_dist = !strcmp(mode, "dist") || !strcmp(mode, "all");
  size_t maxn = 0, maxw = 0;
  if (do_sweep)
    for (size_t i = 0; i < nsizes; i++)
      if (sizes[i] <= max_size && sizes[i] > maxn) maxn = sizes[i];
  dist_t *dists = NULL;
  int ndist = do_dist ? load_dists(dist_dir, &dists) : 0;
  if (do_dist) {
    for (int k = 0; k < ndist; k++)
      if (dist_max(&dists[k]) > maxn) maxn = dist_max(&dists[k]);
    for (int k = 0; k < nwin; k++)
      if (windows[k] > maxw) maxw = windows[k];
  }
  size_t blen = maxn + overlap_delta(maxn) + maxw + 8192;
  alloc_bufs(max_thr, blen);
  plan_t *plans = calloc((size_t)max_thr, sizeof *plans);
  if (!plans) { perror("calloc"); return 1; }

  int measured = 0;
  for (int ti = 0; ti < nthr; ti++) {
    int T = (int)thr[ti];
    start_threads(T);
    for (int i = 0; i < n_impls; i++) {
      const impl_t *im = &impls[i];
      if (!name_selected(isel, im->name)) continue;
      if (!impl_usable(im)) {
        if (ti == 0) fprintf(stderr, "skip %s: not supported on this CPU\n", im->name);
        continue;
      }
      for (int b = 0; b < B_COUNT; b++) {
        if (!name_selected(bsel, bnames[b])) continue;
        const void *fn = impl_func(im, bfunc[b]);
        if (!fn) continue;
        const char *dup = dedupe ? impl_dup_of(im, bfunc[b], isel) : NULL;
        const char *variant = !strncmp(im->name, "glibc", 5) ? glibc_resolved(bfunc[b]) : "";
        if (dup) {
          fprintf(out, "%s,%s,%s,%d,%s,%s,%s,dup,,,,,,,,,,,%s,,\n", u.machine, cpu_model, cpulist, T,
                  im->name, variant, bnames[b], dup);
          continue;
        }
        fprintf(stderr, "[T=%d] %-20s %-12s", T, im->name, bnames[b]);
        if (do_sweep) {
          for (int al = 0; al < 2; al++) {
            const char *aname = al ? "misaligned" : "aligned";
            if (strcmp(aligns, "both") && strcmp(aligns, aname)) continue;
            size_t doff = al ? 3 : 0, soff = al ? 37 : 0;
            for (size_t k = 0; k < nsizes; k++) {
              size_t n = sizes[k];
              if (n > max_size) continue;
              // ref byte loops at 256 MiB would take minutes per point
              if (!strcmp(im->name, "ref") && n > (1u << 20)) continue;
              for (int t = 0; t < T; t++) {
                unsigned char *D = bufs[t].D, *S = bufs[t].S, *d = D + doff, *s = S + soff;
                switch (b) {
                case B_MEMMOVE_FWD: s = D + soff + overlap_delta(n), d = D + soff; break;
                case B_MEMMOVE_BWD: s = D + soff, d = D + soff + overlap_delta(n); break;
                case B_MEMCMP:
                case B_BCMP:
                  for (size_t j = 0; j < n; j++) d[j] = s[j] = (unsigned char)(j * 7 + 1);
                  break;
                case B_MEMCHR:
                  for (size_t j = 0; j < n; j++) s[j] = 0x11;
                  if (n) s[n - 1] = 0x5a;
                  break;
                case B_STRLEN:
                  for (size_t j = 0; j < n; j++) s[j] = 'a';
                  s[n] = 0;
                  break;
                }
                workers[t].w = (work_t){.kind = b, .fn = fn, .d = d, .s = s, .n = n};
              }
              long iters;
              sample_t r = measure(&iters);
              measured = 1;
              double bytes = (double)n; // GB/s = n / time, as conventionally quoted
              fprintf(out, "%s,%s,%s,%d,%s,%s,%s,sweep,%s,%zu,,%.3f,%.3f,%.2f,%.1f,%.3f,%.3f,%ld,,%d,%g\n",
                      u.machine, cpu_model, cpulist, T, im->name, variant, bnames[b], aname, n, r.ns,
                      r.wall, r.cyc, r.ins, r.ns > 0 ? bytes / r.ns : 0,
                      r.wall > 0 ? T * bytes / r.wall : 0, iters, reps, min_time_ns / 1e6);
              fflush(out);
            }
            fputc('.', stderr);
          }
        }
        if (do_dist) {
          for (int k = 0; k < ndist; k++) {
            dist_t *ds = &dists[k];
            if (!dist_applies(ds, b) || !name_selected(dsel, ds->name)) continue;
            for (int wi = 0; wi < nwin; wi++) {
              size_t window = windows[wi];
              if (dist_max(ds) > window) continue;
              double total_bytes = 0;
              for (int t = 0; t < T; t++) {
                plan_t *p = &plans[t];
                make_plan(p, ds, window, (uint64_t)k * 1000003u + (uint64_t)t);
                total_bytes += p->bytes;
                unsigned char *D = bufs[t].D, *S = bufs[t].S;
                size_t span = window + dist_max(ds) + 64;
                if (b == B_MEMCMP || b == B_BCMP)
                  for (size_t j = 0; j < span; j++) D[j] = S[j] = (unsigned char)(j * 7 + 1);
                if (b == B_MEMCHR)
                  for (size_t j = 0; j < span; j++) S[j] = 0x11;
                workers[t].w = (work_t){.kind = b, .fn = fn, .d = D, .s = S, .cnt = CNT,
                                        .sizes = p->sz, .doff = p->dof, .soff = p->sof};
              }
              long iters;
              sample_t r = measure(&iters);
              measured = 1;
              char wb[32];
              fmt_size(wb, sizeof wb, window);
              double bytes = total_bytes / T;
              fprintf(out, "%s,%s,%s,%d,%s,%s,%s,dist,random,%s,%s,%.3f,%.3f,%.2f,%.1f,%.3f,%.3f,%ld,,%d,%g\n",
                      u.machine, cpu_model, cpulist, T, im->name, variant, bnames[b], ds->name, wb,
                      r.ns / CNT, r.wall / CNT, r.cyc / CNT, r.ins / CNT,
                      r.ns > 0 ? bytes / r.ns : 0, r.wall > 0 ? total_bytes / r.wall : 0, iters, reps, min_time_ns / 1e6);
              fflush(out);
              fputc('d', stderr);
            }
          }
        }
        fputc('\n', stderr);
      }
    }
    stop_threads();
  }
  if (out != stdout && fclose(out)) { perror(csv); return 1; }
  if (!measured) { fprintf(stderr, "no matching benchmarks\n"); return 2; }
  return 0;
}
