/* SPDX-License-Identifier: GPL-2.0-only */
#include<kernel/crypt/crypto.h>
#include<arm_neon.h>
#define MBEDTLS_ALLOW_PRIVATE_ACCESS
#define MBEDTLS_AESCE_C
#include<mbedtls/aes.h>
#include"aesce.h"
#include<string.h>

static void ce_inverse_keys(uint8_t*inverse,const uint8_t*keys,unsigned rounds){
	memcpy(inverse+rounds*16,keys,16);
	for(unsigned i=1;i<rounds;i++)
		vst1q_u8(inverse+i*16,vaesimcq_u8(vld1q_u8(keys+(rounds-i)*16)));
	memcpy(inverse,keys+rounds*16,16);
}

static int ce_ecb_keys(const uint8_t*keys,const uint8_t*inverse,unsigned rounds,
	const uint8_t*src,uint8_t*dst,size_t length,bool encrypt){
	if(length%16)return EINVAL;
	for(size_t at=0;at<length;at+=16){
		uint8x16_t block=vld1q_u8(src+at);
		if(encrypt){
			for(unsigned round=0;round<rounds-1;round++){
				block=vaeseq_u8(block,vld1q_u8(keys+round*16));
				block=vaesmcq_u8(block);
			}
			block=vaeseq_u8(block,vld1q_u8(keys+(rounds-1)*16));
			block=veorq_u8(block,vld1q_u8(keys+rounds*16));
		}else{
			for(unsigned round=0;round<rounds-1;round++){
				block=vaesdq_u8(block,vld1q_u8(inverse+round*16));
				block=vaesimcq_u8(block);
			}
			block=vaesdq_u8(block,vld1q_u8(inverse+(rounds-1)*16));
			block=veorq_u8(block,vld1q_u8(inverse+rounds*16));
		}
		vst1q_u8(dst+at,block);
	}
	return 0;
}

static int ce_ecb(const mbedtls_aes_context*ctx,const uint8_t*src,uint8_t*dst,
	 size_t length,bool encrypt){
	const uint8_t*keys=(const uint8_t*)(ctx->buf+ctx->rk_offset);
	uint8_t inverse[240]={0};
	if(!encrypt)ce_inverse_keys(inverse,keys,(unsigned)ctx->nr);
	int ret=ce_ecb_keys(keys,inverse,(unsigned)ctx->nr,src,dst,length,encrypt);
	crypto_memzero(inverse,sizeof(inverse));
	return ret;
}

static void ce_xts_mul_x(uint8_t*tweak){
	uint8_t carry=tweak[15]>>7;
	for(unsigned i=15;i>0;i--)tweak[i]=(uint8_t)(tweak[i]<<1)|(tweak[i-1]>>7);
	tweak[0]<<=1;
	if(carry)tweak[0]^=0x87;
}

static int ce_xts(const crypto_request*r){
	mbedtls_aes_context crypt,tweak;
	uint8_t inverse[240]={0},tweak_block[16],work[16];
	const uint8_t*crypt_keys,*tweak_keys;
	size_t half=r->key_length/2;
	int ret;
	if(r->length<16||r->length%16)return EINVAL;
	mbedtls_aes_init(&crypt);mbedtls_aes_init(&tweak);
	ret=mbedtls_aes_setkey_enc(&crypt,r->key,half*8);
	if(!ret)ret=mbedtls_aes_setkey_enc(&tweak,r->key+half,half*8);
	if(ret)goto out;
	crypt_keys=(const uint8_t*)(crypt.buf+crypt.rk_offset);
	tweak_keys=(const uint8_t*)(tweak.buf+tweak.rk_offset);
	if(!r->encrypt)ce_inverse_keys(inverse,crypt_keys,(unsigned)crypt.nr);
	if((ret=ce_ecb_keys(tweak_keys,NULL,(unsigned)tweak.nr,r->iv,tweak_block,16,true)))goto out;
	for(size_t at=0;at<r->length;at+=16){
		for(unsigned i=0;i<16;i++)work[i]=((const uint8_t*)r->src)[at+i]^tweak_block[i];
		ret=ce_ecb_keys(crypt_keys,inverse,(unsigned)crypt.nr,work,work,16,r->encrypt);
		if(ret)goto out;
		for(unsigned i=0;i<16;i++)((uint8_t*)r->dst)[at+i]=work[i]^tweak_block[i];
		ce_xts_mul_x(tweak_block);
	}
out:
	crypto_memzero(inverse,sizeof(inverse));crypto_memzero(tweak_block,sizeof(tweak_block));
	crypto_memzero(work,sizeof(work));mbedtls_aes_free(&crypt);mbedtls_aes_free(&tweak);
	return ret;
}

static void ce_ghash_block(uint8_t*y,const uint8_t*x,const uint8_t*h){
	for(unsigned i=0;i<16;i++)y[i]^=x[i];
	mbedtls_aesce_gcm_mult(y,y,h);
}

static void ce_ghash(uint8_t*y,const uint8_t*h,const uint8_t*data,size_t length){
	while(length>=16){
		ce_ghash_block(y,data,h);data+=16;length-=16;
	}
	if(length){
		uint8_t block[16]={0};
		memcpy(block,data,length);ce_ghash_block(y,block,h);crypto_memzero(block,sizeof(block));
	}
}

static void ce_store_be64(uint8_t*out,uint64_t value){
	for(unsigned i=0;i<8;i++)out[7-i]=(uint8_t)(value>>(i*8));
}

static void ce_inc32(uint8_t*counter){
	for(unsigned i=16;i>12;i--)if(++counter[i-1])break;
}

static int ce_constant_compare(const uint8_t*a,const uint8_t*b,size_t length){
	return crypto_memneq(a,b,length)?EBADMSG:0;
}

static int ce_gcm(const mbedtls_aes_context*ctx,crypto_request*r){
	uint8_t h[16]={0},j0[16]={0},counter[16],stream[16],y[16]={0},lengths[16]={0},tag[16];
	const uint8_t*src=r->src;size_t at=0;int ret;
	if((ret=ce_ecb(ctx,h,h,16,true)))goto out;
	if(r->iv_length==12){
		memcpy(j0,r->iv,12);j0[15]=1;
	}else{
		ce_ghash(y,h,r->iv,r->iv_length);
		ce_store_be64(lengths+8,(uint64_t)r->iv_length*8U);
		ce_ghash_block(y,lengths,h);memcpy(j0,y,16);memset(y,0,16);memset(lengths,0,16);
	}
	memcpy(counter,j0,16);
	if(r->associated_data_length)ce_ghash(y,h,r->associated_data,r->associated_data_length);
	if(!r->encrypt)ce_ghash(y,h,src,r->length);
	for(at=0;at<r->length;at+=16){
		size_t take=MIN((size_t)16,r->length-at);
		ce_inc32(counter);
		if((ret=ce_ecb(ctx,counter,stream,16,true)))goto out;
		for(size_t i=0;i<take;i++)((uint8_t*)r->dst)[at+i]=src[at+i]^stream[i];
		if(r->encrypt)ce_ghash(y,h,(const uint8_t*)r->dst+at,take);
	}
	ce_store_be64(lengths,(uint64_t)r->associated_data_length*8U);
	ce_store_be64(lengths+8,(uint64_t)r->length*8U);
	ce_ghash_block(y,lengths,h);
	if((ret=ce_ecb(ctx,j0,tag,16,true)))goto out;
	for(unsigned i=0;i<16;i++)tag[i]^=y[i];
	if(r->encrypt)memcpy(r->tag,tag,r->tag_length);
	else ret=ce_constant_compare(tag,r->tag,r->tag_length);
out:
	if(ret&&!r->encrypt)crypto_memzero(r->dst,r->length);
	crypto_memzero(h,sizeof(h));crypto_memzero(j0,sizeof(j0));crypto_memzero(counter,sizeof(counter));
	crypto_memzero(stream,sizeof(stream));crypto_memzero(y,sizeof(y));crypto_memzero(lengths,sizeof(lengths));
	crypto_memzero(tag,sizeof(tag));
	return ret;
}

int crypto_arm64_aes_submit(crypto_request*r){
	mbedtls_aes_context ctx;
	uint8_t iv[16],stream[16],x[16],k1[16],k2[16],m[16],zero[16]={0};
	int ret=crypto_request_validate(r);
	if(ret)return ret;
	mbedtls_aes_init(&ctx);
	if(r->algorithm==CRYPTO_ALGORITHM_AES_XTS)
		ret=ce_xts(r);
	else if((ret=mbedtls_aes_setkey_enc(&ctx,r->key,r->key_length*8)))goto out;
	else if(r->algorithm==CRYPTO_ALGORITHM_AES_ECB)
		ret=ce_ecb(&ctx,r->src,r->dst,r->length,r->encrypt);
	else if(r->algorithm==CRYPTO_ALGORITHM_AES_CBC){
		memcpy(iv,r->iv,16);
		for(size_t at=0;at<r->length;at+=16){
			if(r->encrypt){
				for(unsigned i=0;i<16;i++)x[i]=((const uint8_t*)r->src)[at+i]^iv[i];
				ret=ce_ecb(&ctx,x,(uint8_t*)r->dst+at,16,true);
				if(ret)break;
				memcpy(iv,(uint8_t*)r->dst+at,16);
			}else{
				memcpy(x,(const uint8_t*)r->src+at,16);
				ret=ce_ecb(&ctx,x,stream,16,false);
				if(ret)break;
				for(unsigned i=0;i<16;i++)((uint8_t*)r->dst)[at+i]=stream[i]^iv[i];
				memcpy(iv,x,16);
			}
		}
		if(!ret)memcpy(r->iv,iv,16);
	}else if(r->algorithm==CRYPTO_ALGORITHM_AES_CTR){
		memcpy(iv,r->iv,16);
		for(size_t at=0;at<r->length;at+=16){
			size_t take=MIN((size_t)16,r->length-at);
			ret=ce_ecb(&ctx,iv,stream,16,true);
			if(ret)break;
			for(size_t i=0;i<take;i++)((uint8_t*)r->dst)[at+i]=((const uint8_t*)r->src)[at+i]^stream[i];
			for(unsigned i=16;i>0&&++iv[i-1]==0;i--);
		}
	}else if(r->algorithm==CRYPTO_ALGORITHM_AES_CMAC){
		size_t blocks=r->length?(r->length+15)/16:1;
		ret=ce_ecb(&ctx,zero,k1,16,true);
		if(ret)goto out;
		for(unsigned i=0;i<16;i++)k2[i]=(uint8_t)(k1[i]<<1)|(i<15?k1[i+1]>>7:0);
		if(k1[0]&0x80)k2[15]^=0x87;
		memcpy(k1,k2,16);
		for(unsigned i=0;i<16;i++)k2[i]=(uint8_t)(k1[i]<<1)|(i<15?k1[i+1]>>7:0);
		if(k1[0]&0x80)k2[15]^=0x87;
		memset(x,0,16);
		for(size_t n=0;n<blocks;n++){
			size_t off=n*16,left=r->length>off?r->length-off:0;
			memset(m,0,16);if(left)memcpy(m,(const uint8_t*)r->src+off,MIN(left,(size_t)16));
			if(left<16)m[left]=0x80;
			for(unsigned i=0;i<16;i++)m[i]^=x[i];
			if(n+1==blocks)for(unsigned i=0;i<16;i++)m[i]^=(left==16?r->length?k1[i]:k2[i]:k2[i]);
			ret=ce_ecb(&ctx,m,x,16,true);if(ret)break;
		}
		if(!ret)memcpy(r->digest,x,16);
	}else if(r->algorithm==CRYPTO_ALGORITHM_AES_GCM)ret=ce_gcm(&ctx,r);
	else ret=ENOTSUP;
out:
	crypto_memzero(iv,sizeof(iv));crypto_memzero(stream,sizeof(stream));
	crypto_memzero(x,sizeof(x));crypto_memzero(k1,sizeof(k1));crypto_memzero(k2,sizeof(k2));
	crypto_memzero(m,sizeof(m));crypto_memzero(zero,sizeof(zero));mbedtls_aes_free(&ctx);
	return ret;
}
