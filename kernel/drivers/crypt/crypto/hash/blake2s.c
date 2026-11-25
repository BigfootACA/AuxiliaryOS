// SPDX-License-Identifier: GPL-2.0 OR MIT
/* Copyright (C) 2015-2019 Jason A. Donenfeld <Jason@zx2c4.com>. */
#include<endian.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/crypt/blake2s.h>

static const uint32_t iv[8]={
	0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,
	0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19,
};

static const uint8_t sigma[10][16]={
	{0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15},
	{14,10,4,8,9,15,13,6,1,12,0,2,11,7,5,3},
	{11,8,12,0,5,2,15,13,10,14,3,6,7,1,9,4},
	{7,9,3,1,13,12,11,14,2,6,5,10,4,0,15,8},
	{9,0,5,7,2,4,10,15,14,1,11,12,6,8,3,13},
	{2,12,6,10,0,11,8,3,4,13,7,5,15,14,1,9},
	{12,5,1,15,14,13,4,10,0,7,6,3,9,2,8,11},
	{13,11,7,14,12,1,3,9,5,0,15,4,8,6,2,10},
	{6,15,14,9,11,3,0,8,12,2,13,7,1,4,10,5},
	{10,2,8,4,7,6,1,5,15,11,9,14,3,12,13,0},
};

static uint32_t ror32(uint32_t value,unsigned bits){
	return (value>>bits)|(value<<(32-bits));
}

static void compress(struct blake2s_ctx*ctx,unsigned length,bool last){
	uint32_t m[16],v[16];
	ctx->bytes+=length;
	memcpy(m,ctx->buf,sizeof(m));
	for(unsigned i=0;i<16;i++)m[i]=le32toh(m[i]);
	memcpy(v,ctx->h,sizeof(ctx->h));
	memcpy(v+8,iv,sizeof(iv));
	v[12]^=(uint32_t)ctx->bytes;
	v[13]^=(uint32_t)(ctx->bytes>>32);
	if(last)v[14]^=UINT32_MAX;
#define G(i,a,b,c,d) do{ \
	a+=b+m[sigma[r][2*(i)]];d=ror32(d^a,16); \
	c+=d;b=ror32(b^c,12); \
	a+=b+m[sigma[r][2*(i)+1]];d=ror32(d^a,8); \
	c+=d;b=ror32(b^c,7); \
}while(0)
	for(unsigned r=0;r<10;r++){
		G(0,v[0],v[4],v[8],v[12]);
		G(1,v[1],v[5],v[9],v[13]);
		G(2,v[2],v[6],v[10],v[14]);
		G(3,v[3],v[7],v[11],v[15]);
		G(4,v[0],v[5],v[10],v[15]);
		G(5,v[1],v[6],v[11],v[12]);
		G(6,v[2],v[7],v[8],v[13]);
		G(7,v[3],v[4],v[9],v[14]);
	}
#undef G
	for(unsigned i=0;i<8;i++)ctx->h[i]^=v[i]^v[i+8];
	explicit_bzero(m,sizeof(m));
	explicit_bzero(v,sizeof(v));
}

void blake2s_init(struct blake2s_ctx*ctx,size_t outlen,const void*key,size_t keylen){
	memset(ctx,0,sizeof(*ctx));
	memcpy(ctx->h,iv,sizeof(iv));
	ctx->h[0]^=0x01010000U|(uint32_t)keylen<<8|(uint32_t)outlen;
	ctx->outlen=outlen;
	if(keylen){
		memcpy(ctx->buf,key,keylen);
		ctx->used=BLAKE2S_BLOCK_SIZE;
	}
}

void blake2s_update(struct blake2s_ctx*ctx,const void*data,size_t length){
	const uint8_t*in=data;
	while(length){
		size_t take=BLAKE2S_BLOCK_SIZE-ctx->used;
		if(!take){
			compress(ctx,BLAKE2S_BLOCK_SIZE,false);
			ctx->used=0;
			take=BLAKE2S_BLOCK_SIZE;
		}
		if(take>length)take=length;
		memcpy(ctx->buf+ctx->used,in,take);
		in+=take;
		length-=take;
		ctx->used+=take;
	}
}

void blake2s_final(struct blake2s_ctx*ctx,uint8_t*out){
	memset(ctx->buf+ctx->used,0,sizeof(ctx->buf)-ctx->used);
	compress(ctx,ctx->used,true);
	for(unsigned i=0;i<8;i++)ctx->h[i]=htole32(ctx->h[i]);
	memcpy(out,ctx->h,ctx->outlen);
	explicit_bzero(ctx,sizeof(*ctx));
}
