/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _LIBC_FLOAT16_INTERNAL_H
#define _LIBC_FLOAT16_INTERNAL_H
#include<defines.h>
#include<stdint.h>

extern float __extendhfsf2_u16(uint16_t half) cdecl_attr_hidden;
extern uint16_t __truncsfhf2_u16(float value) cdecl_attr_hidden;
extern uint16_t __truncdfhf2_u16(double value) cdecl_attr_hidden;

#endif
