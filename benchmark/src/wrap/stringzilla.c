// StringZilla (header-only, backend chosen by the target ISA macros) behind the
// libc signatures. extract.sh renames bench_X to <prefix>_X.
#include <stddef.h>
#include <stringzilla/stringzilla.h>

void *bench_memcpy(void *d, const void *s, size_t n) { sz_copy(d, s, n); return d; }
void *bench_memmove(void *d, const void *s, size_t n) { sz_move(d, s, n); return d; }
void *bench_memset(void *d, int c, size_t n) { sz_fill(d, n, (sz_u8_t)c); return d; }
int bench_memcmp(const void *a, const void *b, size_t n) { return sz_order(a, n, b, n); }
int bench_bcmp(const void *a, const void *b, size_t n) { return !sz_equal(a, b, n); }
void *bench_memchr(const void *s, int c, size_t n) {
  char ch = (char)c;
  return (void *)sz_find_byte(s, n, &ch);
}
