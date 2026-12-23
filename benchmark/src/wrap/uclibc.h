// Only the public symbols are needed when building the string routines in isolation.
#define libc_hidden_def(name)
#define libc_hidden_weak(name)

#ifdef __ASSEMBLER__
#define C_SYMBOL_NAME(name) name
#define HAVE_ASM_CFI_DIRECTIVES 1
#else
#define __ptr_t void *
#define __UCLIBC_SUSV3_LEGACY__ 1
#define strong_alias(name, other) extern __typeof__(name) other __attribute__((alias(#name)));
#endif
