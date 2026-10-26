/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef AEABI_H
#define AEABI_H

#include <stdint.h>

uint64_t __aeabi_dadd(uint64_t a, uint64_t b);
uint64_t __aeabi_ddiv(uint64_t a, uint64_t b);
uint64_t __aeabi_dmul(uint64_t a, uint64_t b);
uint64_t __aeabi_f2d(uint32_t a);
uint32_t __aeabi_fadd(uint32_t a, uint32_t b);
int32_t __aeabi_d2iz(uint64_t a);
uint64_t __aeabi_i2d(int32_t a);

extern uint8_t softfloat_exceptionFlags;
extern uint8_t softfloat_roundingMode;

#endif
