/*
 * The string routines bound by name. start.c points the portable wrappers
 * at the optimized routines, but a call through a wrapper still loads the
 * pointer, checks it and branches through it, and the GUI makes many short
 * copies. Every aarch64 process gets the same routines, so these names go to
 * them directly, in assembly so each is one direct branch (libc.so binds its
 * own symbols), and they take precedence over the weak wrappers.
 */
	.text

.macro BIND name, target
	.global \name
	.type \name, %function
	.p2align 2
\name:
	b \target
	.size \name, .-\name
.endm

BIND memcpy, __memcpy_aarch64_simd
BIND memmove, __memmove_aarch64_simd
BIND memset, __memset_aarch64
BIND memcmp, __memcmp_aarch64
BIND memchr, __memchr_aarch64
BIND memrchr, __memrchr_aarch64
BIND strlen, __strlen_aarch64
BIND strnlen, __strnlen_aarch64
BIND strcmp, __strcmp_aarch64
BIND strncmp, __strncmp_aarch64
BIND strcpy, __strcpy_aarch64
BIND stpcpy, __stpcpy_aarch64
BIND strchr, __strchr_aarch64
BIND strrchr, __strrchr_aarch64
BIND strchrnul, __strchrnul_aarch64

/* memzero(dest, n) is memset(dest, 0, n). */
	.global memzero
	.type memzero, %function
	.p2align 2
memzero:
	mov x2, x1
	mov w1, #0
	b __memset_aarch64
	.size memzero, .-memzero
