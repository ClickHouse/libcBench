// Reference byte loops (also the correctness oracle) and rep-string variants.
// Built with -fno-builtin and vectorization off so clang keeps them as loops.
#include <stddef.h>
#include <stdint.h>

void *ref_memcpy(void *restrict d, const void *restrict s, size_t n) {
  unsigned char *dp = d;
  const unsigned char *sp = s;
  for (size_t i = 0; i < n; i++) dp[i] = sp[i];
  return d;
}

void *ref_memmove(void *d, const void *s, size_t n) {
  unsigned char *dp = d;
  const unsigned char *sp = s;
  if ((uintptr_t)dp - (uintptr_t)sp >= n) {
    for (size_t i = 0; i < n; i++) dp[i] = sp[i];
  } else {
    for (size_t i = n; i-- > 0;) dp[i] = sp[i];
  }
  return d;
}

void *ref_memset(void *d, int c, size_t n) {
  unsigned char *dp = d;
  for (size_t i = 0; i < n; i++) dp[i] = (unsigned char)c;
  return d;
}

int ref_memcmp(const void *a, const void *b, size_t n) {
  const unsigned char *x = a, *y = b;
  for (size_t i = 0; i < n; i++)
    if (x[i] != y[i]) return x[i] - y[i];
  return 0;
}

int ref_bcmp(const void *a, const void *b, size_t n) { return ref_memcmp(a, b, n); }

void *ref_memchr(const void *s, int c, size_t n) {
  const unsigned char *p = s;
  for (; n; n--, p++)
    if (*p == (unsigned char)c) return (void *)p;
  return NULL;
}

size_t ref_strlen(const char *s) {
  const char *p = s;
  while (*p) p++;
  return (size_t)(p - s);
}

#if defined(__x86_64__)
void *rep_memcpy(void *d, const void *s, size_t n) {
  void *ret = d;
  __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n) : : "memory");
  return ret;
}

void *rep_memmove(void *d, const void *s, size_t n) {
  void *ret = d;
  if ((uintptr_t)d - (uintptr_t)s >= n) {
    __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n) : : "memory");
  } else {
    // Backward rep movsb is not fast-string accelerated on any x86 we know of.
    d = (char *)d + n - 1;
    s = (const char *)s + n - 1;
    __asm__ volatile("std; rep movsb; cld" : "+D"(d), "+S"(s), "+c"(n) : : "memory");
  }
  return ret;
}

void *rep_memset(void *d, int c, size_t n) {
  void *ret = d;
  __asm__ volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(c) : "memory");
  return ret;
}
#endif
