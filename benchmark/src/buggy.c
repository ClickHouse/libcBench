// Deliberately broken implementations: `check --selftest` must flag every one,
// otherwise the checker has lost coverage. Each has one classic bug.
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Drops the last byte for some sizes (off-by-one in a tail loop).
void *buggy_memcpy(void *d, const void *s, size_t n) {
  unsigned char *dp = d;
  const unsigned char *sp = s;
  size_t m = (n > 100 && n % 17 == 0) ? n - 1 : n;
  for (size_t i = 0; i < m; i++) dp[i] = sp[i];
  return d;
}

// Corrupt the source before copying. Comparing the two buffers afterward misses this.
void *buggy_source_write(void *d, const void *s, size_t n) {
  if (n) *(volatile unsigned char *)s = 0;
  for (size_t i = 0; i < n; i++) ((unsigned char *)d)[i] = ((const unsigned char *)s)[i];
  return d;
}

// Always copies forward: breaks dst > src overlap.
void *buggy_memmove(void *d, const void *s, size_t n) {
  unsigned char *dp = d;
  const unsigned char *sp = s;
  for (size_t i = 0; i < n; i++) dp[i] = sp[i];
  return d;
}

// Treats out-of-range c as 0 instead of converting to unsigned char.
void *buggy_memset(void *d, int c, size_t n) {
  unsigned char v = (c < 0 || c > 255) ? 0 : (unsigned char)c;
  unsigned char *dp = d;
  for (size_t i = 0; i < n; i++) dp[i] = v;
  return d;
}

// Compares as signed char.
int buggy_memcmp(const void *a, const void *b, size_t n) {
  const signed char *x = a, *y = b;
  for (size_t i = 0; i < n; i++)
    if (x[i] != y[i]) return x[i] - y[i];
  return 0;
}

// Ignores the last n % 8 bytes.
int buggy_bcmp(const void *a, const void *b, size_t n) {
  const unsigned char *x = a, *y = b;
  for (size_t i = 0; i < (n & ~(size_t)7); i++)
    if (x[i] != y[i]) return 1;
  return 0;
}

// Compares c without converting it to unsigned char.
void *buggy_memchr(const void *s, int c, size_t n) {
  const unsigned char *p = s;
  for (; n; n--, p++)
    if (*p == c) return (void *)p;
  return NULL;
}

// Unaligned 8-byte reads: runs into the next page.
size_t buggy_strlen(const char *s) {
  for (size_t i = 0;; i += 8) {
    uint64_t w;
    __builtin_memcpy(&w, s + i, 8);
    for (int k = 0; k < 8; k++)
      if (!((w >> (8 * k)) & 0xff)) return i + (size_t)k;
  }
}
