/* SPDX-License-Identifier: GPL-2.0-only */
/*
 *  lzodefs.h -- architecture, OS and compiler specific defines
 *
 *  Copyright (C) 1996-2012 Markus F.X.J. Oberhumer <markus@oberhumer.com>
 *
 *  The full LZO package can be found at:
 *  http://www.oberhumer.com/opensource/lzo/
 *
 *  Changed for Linux kernel use by:
 *  Nitin Gupta <nitingupta910@gmail.com>
 *  Richard Purdie <rpurdie@openedhand.com>
 */
#ifndef _KERNEL_LIB_LZO_LZODEFS_H
#define _KERNEL_LIB_LZO_LZODEFS_H
#include<endian.h>
#include<stddef.h>
#include<stdint.h>
#include<string.h>

#define LZO_VERSION 1

typedef uint16_t lzo_dict_t;

static inline uint16_t lzo_get_le16(const void*ptr){
	uint16_t value;
	memcpy(&value,ptr,sizeof(value));
	return le16toh(value);
}

static inline uint32_t lzo_get_le32(const void*ptr){
	uint32_t value;
	memcpy(&value,ptr,sizeof(value));
	return le32toh(value);
}

static inline uint64_t lzo_get_le64(const void*ptr){
	uint64_t value;
	memcpy(&value,ptr,sizeof(value));
	return le64toh(value);
}

static inline void lzo_put_le32(void*ptr,uint32_t value){
	value=htole32(value);
	memcpy(ptr,&value,sizeof(value));
}

#define COPY4(dst,src) memcpy((dst),(src),4U)
#define COPY8(dst,src) memcpy((dst),(src),8U)

#if defined(__x86_64__)||defined(__aarch64__)
#define LZO_EFFICIENT_UNALIGNED 1
#define LZO_USE_CTZ64 1
#endif

#define M1_MAX_OFFSET 0x0400
#define M2_MAX_OFFSET 0x0800
#define M3_MAX_OFFSET 0x4000
#define M4_MAX_OFFSET_V0 0xbfff
#define M4_MAX_OFFSET_V1 0xbffe

#define M1_MIN_LEN 2
#define M1_MAX_LEN 2
#define M2_MIN_LEN 3
#define M2_MAX_LEN 8
#define M3_MIN_LEN 3
#define M3_MAX_LEN 33
#define M4_MIN_LEN 3
#define M4_MAX_LEN 9

#define M1_MARKER 0
#define M2_MARKER 64
#define M3_MARKER 32
#define M4_MARKER 16

#define MIN_ZERO_RUN_LENGTH 4
#define MAX_ZERO_RUN_LENGTH (2047+MIN_ZERO_RUN_LENGTH)

#define D_BITS 13
#define D_SIZE (1U<<D_BITS)
#define D_MASK (D_SIZE-1)
#define D_HIGH ((D_MASK>>1)+1)

#endif
