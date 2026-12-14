/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Accelerated CRC32(C) using AArch64 CRC and PMULL instructions
 *
 * Copyright (C) 2016 - 2018 Linaro Ltd.
 * Copyright (C) 2024 Google LLC
 *
 * Author: Ard Biesheuvel <ardb@kernel.org>
 */
/*
 * CRC-32C using the AArch64 CRC extension, following Linux
 * lib/crc/arm64/crc32-core.S. The CRC32C instructions consume little-endian
 * data, so this file is only built for little-endian arm64.
 */
#include<defines.h>
#include<endian.h>
#include<stddef.h>
#include<stdint.h>
#include"crc32c-internal.h"

#if defined(__aarch64__)&&__BYTE_ORDER==__LITTLE_ENDIAN
static inline uint64_t crc32c_load64(const uint8_t*ptr){
	uint64_t value;
	__builtin_memcpy(&value,ptr,sizeof(value));
	return value;
}

static inline uint32_t crc32c_load32(const uint8_t*ptr){
	uint32_t value;
	__builtin_memcpy(&value,ptr,sizeof(value));
	return value;
}

static inline uint16_t crc32c_load16(const uint8_t*ptr){
	uint16_t value;
	__builtin_memcpy(&value,ptr,sizeof(value));
	return value;
}

cdecl_attr(noinline) cdecl_attr(target("+crc"))
uint32_t crc32c_le_arm64(uint32_t crc,const void*data,size_t length){
	const uint8_t*ptr=data;
	while(length>=32U){
		uint64_t a=crc32c_load64(ptr),b=crc32c_load64(ptr+8U);
		uint64_t c=crc32c_load64(ptr+16U),d=crc32c_load64(ptr+24U);
		asm("crc32cx %w0,%w0,%x1":"+r"(crc):"r"(a));
		asm("crc32cx %w0,%w0,%x1":"+r"(crc):"r"(b));
		asm("crc32cx %w0,%w0,%x1":"+r"(crc):"r"(c));
		asm("crc32cx %w0,%w0,%x1":"+r"(crc):"r"(d));
		ptr+=32U;
		length-=32U;
	}
	while(length>=8U){
		uint64_t value=crc32c_load64(ptr);
		asm("crc32cx %w0,%w0,%x1":"+r"(crc):"r"(value));
		ptr+=8U;
		length-=8U;
	}
	if(length>=4U){
		uint32_t value=crc32c_load32(ptr);
		asm("crc32cw %w0,%w0,%w1":"+r"(crc):"r"(value));
		ptr+=4U;
		length-=4U;
	}
	if(length>=2U){
		uint16_t value=crc32c_load16(ptr);
		asm("crc32ch %w0,%w0,%w1":"+r"(crc):"r"(value));
		ptr+=2U;
		length-=2U;
	}
	if(length)asm("crc32cb %w0,%w0,%w1":"+r"(crc):"r"((uint32_t)*ptr));
	return crc;
}
#endif
