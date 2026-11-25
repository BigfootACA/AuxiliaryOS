/* SPDX-License-Identifier: GPL-2.0 OR MIT */
#ifndef KERNEL_CRYPT_BLAKE2S_H
#define KERNEL_CRYPT_BLAKE2S_H

#include<stddef.h>
#include<stdint.h>

#define BLAKE2S_BLOCK_SIZE 64
#define BLAKE2S_HASH_SIZE 32

struct blake2s_ctx{
	uint32_t h[8];
	uint64_t bytes;
	uint8_t buf[BLAKE2S_BLOCK_SIZE];
	size_t used,outlen;
};

/* outlen is 1..32 and keylen is 0..32. */
extern void blake2s_init(struct blake2s_ctx*ctx,size_t outlen,const void*key,size_t keylen);
extern void blake2s_update(struct blake2s_ctx*ctx,const void*data,size_t length);
extern void blake2s_final(struct blake2s_ctx*ctx,uint8_t*out);

#endif
