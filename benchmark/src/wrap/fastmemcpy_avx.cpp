#include "FastMemcpy_Avx.h"
extern "C" void *bench_memcpy(void *d, const void *s, size_t n) { return memcpy_fast_avx(d, s, n); }
