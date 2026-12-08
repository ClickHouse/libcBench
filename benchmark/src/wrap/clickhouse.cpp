// ClickHouse's own inline_memcpy (base/glibc-compatibility/memcpy/memcpy.h),
// as of the commit before it was replaced by LLVM-libc's memcpy.
#include "memcpy.h"
extern "C" void *bench_memcpy(void *d, const void *s, size_t n) { return inline_memcpy(d, s, n); }
