#pragma once
#include <stddef.h>

typedef void *(*memcpy_fn)(void *, const void *, size_t);
typedef void *(*memset_fn)(void *, int, size_t);
typedef int (*memcmp_fn)(const void *, const void *, size_t);
typedef void *(*memchr_fn)(const void *, int, size_t);
typedef size_t (*strlen_fn)(const char *);

enum func_id { F_MEMCPY, F_MEMMOVE, F_MEMSET, F_MEMCMP, F_BCMP, F_MEMCHR, F_STRLEN, F_COUNT };
extern const char *const func_names[F_COUNT];

typedef struct {
  const char *name;
  const char *desc;
  int (*available)(void); // NULL = always
  memcpy_fn memcpy, memmove;
  memset_fn memset;
  memcmp_fn memcmp, bcmp;
  memchr_fn memchr;
  strlen_fn strlen;
  const char *isa; // compile-time ISA variant id (v1..v4, v8, v8_2, sve, ...), or NULL
} impl_t;

extern impl_t impls[];
extern const int n_impls;

void impls_init(void);
const void *impl_func(const impl_t *im, int f);
int impl_usable(const impl_t *im);
// Can this CPU run code built for ISA variant id?
int isa_supported(const char *id);
// Which glibc internal symbol each function resolved to ("" if unknown); set by impls_init.
const char *glibc_resolved(int f);
// Name of an earlier ISA variant with byte-identical code for f, or NULL.
const char *impl_dup_of(const impl_t *im, int f, const char *selected);
// Select impls/funcs from comma lists ("all" or NULL = everything).
int name_selected(const char *list, const char *name);

// Oracles (simple.c).
void *ref_memcpy(void *restrict d, const void *restrict s, size_t n);
void *ref_memmove(void *, const void *, size_t);
void *ref_memset(void *, int, size_t);
int ref_memcmp(const void *, const void *, size_t);
void *ref_memchr(const void *, int, size_t);
size_t ref_strlen(const char *);
