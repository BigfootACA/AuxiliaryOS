/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_CRYPT_SIMD_H
#define _KERNEL_CRYPT_SIMD_H
#include<stdbool.h>
#include<stdint.h>

/* Only call vector workers between a successful begin and end. IRQ entry
 * saves all Q registers; atomic_depth excludes scheduling during the chunk. */
extern bool crypto_simd_begin(uint64_t capabilities);
extern void crypto_simd_end(void);
#endif
