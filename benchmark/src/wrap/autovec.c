// Plain loops; built with -fno-builtin (so they stay loops) but with clang's
// vectorizers on, per ISA level -- "let the compiler do it".
#include <stddef.h>
#include <stdint.h>

void *bench_memcpy(void *restrict d, const void *restrict s, size_t n) {
  unsigned char *dp = d;
  const unsigned char *sp = s;
  for (size_t i = 0; i < n; i++) dp[i] = sp[i];
  return d;
}
void *bench_memmove(void *d, const void *s, size_t n) {
  unsigned char *dp = d;
  const unsigned char *sp = s;
  if ((uintptr_t)dp - (uintptr_t)sp >= n)
    for (size_t i = 0; i < n; i++) dp[i] = sp[i];
  else
    for (size_t i = n; i-- > 0;) dp[i] = sp[i];
  return d;
}
void *bench_memset(void *d, int c, size_t n) {
  unsigned char *dp = d;
  for (size_t i = 0; i < n; i++) dp[i] = (unsigned char)c;
  return d;
}
int bench_memcmp(const void *a, const void *b, size_t n) {
  const unsigned char *x = a, *y = b;
  for (size_t i = 0; i < n; i++)
    if (x[i] != y[i]) return x[i] - y[i];
  return 0;
}
int bench_bcmp(const void *a, const void *b, size_t n) {
  const unsigned char *x = a, *y = b;
  unsigned char acc = 0;
  for (size_t i = 0; i < n; i++) acc |= x[i] ^ y[i];
  return acc;
}
void *bench_memchr(const void *s, int c, size_t n) {
  const unsigned char *p = s;
  for (size_t i = 0; i < n; i++)
    if (p[i] == (unsigned char)c) return (void *)(p + i);
  return NULL;
}
size_t bench_strlen(const char *s) {
  size_t i = 0;
  while (s[i]) i++;
  return i;
}
