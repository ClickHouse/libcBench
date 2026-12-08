// Globals and fail hooks the bionic x86_64 string asm expects from the rest of
// bionic. Defaults match libc_init_common.cpp; the harness overwrites them from
// sysconf() at startup, as bionic's __libc_init_x86_cache_info does.
#include <stddef.h>

size_t __x86_data_cache_size = 24 * 1024;
size_t __x86_data_cache_size_half = 12 * 1024;
size_t __x86_shared_cache_size = 4096 * 1024;
size_t __x86_shared_cache_size_half = 2048 * 1024;

void __memcpy_chk_fail(void) { __builtin_trap(); }
void __memset_chk_fail(void) { __builtin_trap(); }
