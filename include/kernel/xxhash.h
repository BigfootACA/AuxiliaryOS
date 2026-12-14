/* SPDX-License-Identifier: (BSD-2-Clause OR GPL-2.0-only) */
/*
 * xxHash - Extremely Fast Hash algorithm
 * Copyright (C) 2012-2016, Yann Collet.
 *
 * BSD 2-Clause License (http://www.opensource.org/licenses/bsd-license.php)
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are
 * met:
 *
 *   * Redistributions of source code must retain the above copyright
 *     notice, this list of conditions and the following disclaimer.
 *   * Redistributions in binary form must reproduce the above
 *     copyright notice, this list of conditions and the following disclaimer
 *     in the documentation and/or other materials provided with the
 *     distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
 * A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
 * OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
 * SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
 * LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 *
 * This program is free software; you can redistribute it and/or modify it under
 * the terms of the GNU General Public License version 2 as published by the
 * Free Software Foundation. This program is dual-licensed; you may select
 * either version 2 of the GNU General Public License ("GPL") or BSD license
 * ("BSD").
 *
 * You can contact the author at:
 * - xxHash homepage: https://cyan4973.github.io/xxHash/
 * - xxHash source repository: https://github.com/Cyan4973/xxHash
 */
#ifndef _KERNEL_XXHASH_H
#define _KERNEL_XXHASH_H
#include<stddef.h>
#include<stdint.h>
#ifdef __cplusplus
extern "C"{
#endif

extern uint32_t xxh32(const void*input,size_t length,uint32_t seed);
extern uint64_t xxh64(const void*input,size_t length,uint64_t seed);

static inline unsigned long xxhash(const void*input,size_t length,uint64_t seed){
#if __SIZEOF_LONG__==8
	return (unsigned long)xxh64(input,length,seed);
#else
	return (unsigned long)xxh32(input,length,(uint32_t)seed);
#endif
}

struct xxh64_state{
	uint64_t total_len;
	uint64_t v1,v2,v3,v4;
	uint64_t mem64[4];
	uint32_t memsize;
};

extern void xxh64_reset(struct xxh64_state*state,uint64_t seed);
extern int xxh64_update(struct xxh64_state*state,const void*input,size_t length);
extern uint64_t xxh64_digest(const struct xxh64_state*state);

#ifdef __cplusplus
}
#endif
#endif
