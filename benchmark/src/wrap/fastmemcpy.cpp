// skywind3000/FastMemcpy as vendored in ClickHouse utils/memcpy-bench.
#include "FastMemcpy.h"
extern "C" void *bench_memcpy(void *d, const void *s, size_t n) { return memcpy_fast_sse(d, s, n); }
