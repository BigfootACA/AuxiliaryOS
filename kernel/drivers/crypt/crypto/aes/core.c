/* SPDX-License-Identifier: GPL-2.0-only */
#include<kernel/crypt/crypto.h>
#include<kernel/core/initdata.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<mbedtls/aes.h>
#include<mbedtls/ccm.h>
#include<mbedtls/gcm.h>
#include<kernel/core/reboot.h>

static void xor_block(uint8_t*out,const uint8_t*a,const uint8_t*b){
	for(unsigned i=0;i<16;i++)out[i]=a[i]^b[i];
}

static void dbl_block(uint8_t*out,const uint8_t*in){
	uint8_t carry=in[0]>>7;
	for(unsigned i=0;i<15;i++)out[i]=(uint8_t)(in[i]<<1)|(in[i+1]>>7);
	out[15]=(uint8_t)(in[15]<<1);
	if(carry)out[15]^=0x87;
}

static int aes_ecb(mbedtls_aes_context*ctx,const uint8_t*src,uint8_t*dst,size_t length,bool encrypt){
	for(size_t at=0;at<length;at+=16)
		if(mbedtls_aes_crypt_ecb(ctx,encrypt?MBEDTLS_AES_ENCRYPT:MBEDTLS_AES_DECRYPT,src+at,dst+at))return EIO;
	return 0;
}

static int aes_cmac(crypto_request*r){
	mbedtls_aes_context ctx;
	uint8_t l[16],k1[16],k2[16],x[16],m[16];
	size_t blocks=r->length?((r->length+15)/16):1,at;
	int ret;
	mbedtls_aes_init(&ctx);
	ret=mbedtls_aes_setkey_enc(&ctx,r->key,r->key_length*8);
	if(ret)goto out;
	memzero(l,sizeof(l));
	if((ret=mbedtls_aes_crypt_ecb(&ctx,MBEDTLS_AES_ENCRYPT,l,l)))goto out;
	dbl_block(k1,l);dbl_block(k2,k1);memzero(x,sizeof(x));
	for(at=0;at<blocks;at++){
		size_t offset=at*16,left=r->length>offset?r->length-offset:0;
		memzero(m,sizeof(m));
		if(left>=16)memcpy(m,(const uint8_t*)r->src+offset,16);
		else if(left){memcpy(m,(const uint8_t*)r->src+offset,left);m[left]=0x80;}
		else m[0]=0x80;
		if(at+1==blocks)xor_block(m,m,left==16&&r->length?k1:k2);
		xor_block(m,x,m);
		if((ret=mbedtls_aes_crypt_ecb(&ctx,MBEDTLS_AES_ENCRYPT,m,x)))goto out;
	}
	memcpy(r->digest,x,16);ret=0;
out:
	crypto_memzero(l,sizeof(l));crypto_memzero(k1,sizeof(k1));crypto_memzero(k2,sizeof(k2));
	crypto_memzero(x,sizeof(x));crypto_memzero(m,sizeof(m));mbedtls_aes_free(&ctx);
	return ret?EIO:0;
}

static int aes_kw(crypto_request*r){
	mbedtls_aes_context ctx;
	uint8_t a[8],b[16],*work=NULL;
	size_t n=r->encrypt?r->length/8:(r->length/8)-1;
	int ret=0;
	if(!(work=malloc(r->encrypt?r->length:r->output_length)))return ENOMEM;
	if(r->encrypt){
		memcpy(a,"\xa6\xa6\xa6\xa6\xa6\xa6\xa6\xa6",8);
		memcpy(work,r->src,r->length);
		mbedtls_aes_init(&ctx);ret=mbedtls_aes_setkey_enc(&ctx,r->key,r->key_length*8);
		if(ret)goto out;
	}else{
		memcpy(a,r->src,8);memcpy(work,(const uint8_t*)r->src+8,r->output_length);
		mbedtls_aes_init(&ctx);ret=mbedtls_aes_setkey_dec(&ctx,r->key,r->key_length*8);
		if(ret)goto out;
	}
	for(unsigned j=0;j<6;j++){
		unsigned round=r->encrypt?j:5-j;
		for(size_t i=0;i<n;i++){
			size_t index=r->encrypt?i:(n-1-i);
			memcpy(b,a,8);memcpy(b+8,work+index*8,8);
			if(!r->encrypt){
				uint64_t t=(uint64_t)(n*round+index+1);
				for(unsigned k=0;k<8;k++)b[k]^=(uint8_t)(t>>(56-8*k));
			}
			if((ret=mbedtls_aes_crypt_ecb(&ctx,r->encrypt?MBEDTLS_AES_ENCRYPT:MBEDTLS_AES_DECRYPT,b,b)))goto out;
			if(r->encrypt){
				uint64_t t=(uint64_t)(n*round+i+1);
				for(unsigned k=0;k<8;k++)a[k]=b[k]^((uint8_t)(t>>(56-8*k)));
			}else memcpy(a,b,8);
			memcpy(work+index*8,b+8,8);
		}
	}
	if(r->encrypt){memcpy((uint8_t*)r->dst+8,work,r->length);memcpy(r->dst,a,8);}
	else{
		if(crypto_memneq(a,"\xa6\xa6\xa6\xa6\xa6\xa6\xa6\xa6",8)){ret=EBADMSG;goto out;}
		memcpy(r->dst,work,r->output_length);
	}
out:
	if(work){crypto_memzero(work,r->encrypt?r->length:r->output_length);free(work);}
	crypto_memzero(a,sizeof(a));crypto_memzero(b,sizeof(b));mbedtls_aes_free(&ctx);
	return ret;
}

typedef struct software_xts_cache{
	spinlock lock;
	mbedtls_aes_xts_context context;
	uint8_t key[64];
	size_t key_length;
	bool encrypt;
	bool valid;
}software_xts_cache;

static software_xts_cache xts_cache={.lock=spinlock_initiator};

static void aes_xts_cache_clear_locked(void){
	mbedtls_aes_xts_free(&xts_cache.context);
	crypto_memzero(&xts_cache.context,sizeof(xts_cache.context));
	crypto_memzero(xts_cache.key,sizeof(xts_cache.key));
	xts_cache.key_length=0;
	xts_cache.encrypt=false;
	xts_cache.valid=false;
}

void crypto_software_aes_xts_cache_flush(void){
	spinlock_lock(&xts_cache.lock);
	aes_xts_cache_clear_locked();
	spinlock_unlock(&xts_cache.lock);
}

static int aes_xts_submit_cached(crypto_request*r){
	int ret=0;
	spinlock_lock(&xts_cache.lock);
	if(!xts_cache.valid||xts_cache.key_length!=r->key_length||
		xts_cache.encrypt!=r->encrypt||crypto_memneq(xts_cache.key,r->key,r->key_length)){
		aes_xts_cache_clear_locked();
		mbedtls_aes_xts_init(&xts_cache.context);
		ret=r->encrypt?mbedtls_aes_xts_setkey_enc(&xts_cache.context,r->key,r->key_length*8):
			mbedtls_aes_xts_setkey_dec(&xts_cache.context,r->key,r->key_length*8);
		if(!ret){
			memcpy(xts_cache.key,r->key,r->key_length);
			xts_cache.key_length=r->key_length;xts_cache.encrypt=r->encrypt;
			xts_cache.valid=true;
		}
	}
	if(!ret&&r->length)ret=mbedtls_aes_crypt_xts(&xts_cache.context,
		r->encrypt?MBEDTLS_AES_ENCRYPT:MBEDTLS_AES_DECRYPT,
		r->length,r->iv,r->src,r->dst);
	spinlock_unlock(&xts_cache.lock);
	return ret?EIO:0;
}

int crypto_software_aes_submit(crypto_request*r){
	mbedtls_aes_context aes;
	int ret;
	if((ret=crypto_request_validate(r))!=0)return ret;
	if(r->algorithm==CRYPTO_ALGORITHM_AES_CMAC)return aes_cmac(r);
	if(r->algorithm==CRYPTO_ALGORITHM_AES_KW)return aes_kw(r);
	if(r->algorithm==CRYPTO_ALGORITHM_AES_XTS)return aes_xts_submit_cached(r);
	if(r->algorithm==CRYPTO_ALGORITHM_AES_CCM_RFC4309){
		uint8_t iv[16]={3};
		crypto_request request=*r;
		request.algorithm=CRYPTO_ALGORITHM_AES_CCM;
		request.key_length-=3;
		memcpy(iv+1,r->key+request.key_length,3);
		memcpy(iv+4,r->iv,8);
		request.iv=iv;request.iv_length=16;
		ret=crypto_software_aes_submit(&request);
		crypto_memzero(iv,sizeof(iv));
		return ret;
	}
	if(r->algorithm==CRYPTO_ALGORITHM_AES_GCM){
		mbedtls_gcm_context gcm;
		mbedtls_gcm_init(&gcm);
		ret=mbedtls_gcm_setkey(&gcm,MBEDTLS_CIPHER_ID_AES,r->key,r->key_length*8);
		if(!ret){
			if(r->encrypt)ret=mbedtls_gcm_crypt_and_tag(&gcm,MBEDTLS_GCM_ENCRYPT,r->length,r->iv,r->iv_length,
				r->associated_data,r->associated_data_length,r->src,r->dst,r->tag_length,r->tag);
			else ret=mbedtls_gcm_auth_decrypt(&gcm,r->length,r->iv,r->iv_length,r->associated_data,r->associated_data_length,
				r->tag,r->tag_length,r->src,r->dst);
		}
		mbedtls_gcm_free(&gcm);
		return ret==MBEDTLS_ERR_GCM_AUTH_FAILED?EBADMSG:ret?EIO:0;
	}
	if(r->algorithm==CRYPTO_ALGORITHM_AES_ECB||r->algorithm==CRYPTO_ALGORITHM_AES_CBC||
		r->algorithm==CRYPTO_ALGORITHM_AES_CTR){
		mbedtls_aes_init(&aes);ret=(r->encrypt||r->algorithm==CRYPTO_ALGORITHM_AES_CTR)?
			mbedtls_aes_setkey_enc(&aes,r->key,r->key_length*8):
			mbedtls_aes_setkey_dec(&aes,r->key,r->key_length*8);
		if(!ret&&r->algorithm==CRYPTO_ALGORITHM_AES_ECB)
			ret=aes_ecb(&aes,r->src,r->dst,r->length,r->encrypt);
		else if(!ret&&r->algorithm==CRYPTO_ALGORITHM_AES_CBC)
			ret=mbedtls_aes_crypt_cbc(&aes,r->encrypt?MBEDTLS_AES_ENCRYPT:MBEDTLS_AES_DECRYPT,
				r->length,r->iv,r->src,r->dst);
		else if(!ret&&r->algorithm==CRYPTO_ALGORITHM_AES_CTR){
			size_t off=0;
			uint8_t stream[16],nonce[16];
			memcpy(nonce,r->iv,16);
			ret=mbedtls_aes_crypt_ctr(&aes,r->length,&off,nonce,stream,r->src,r->dst);
			crypto_memzero(stream,sizeof(stream));crypto_memzero(nonce,sizeof(nonce));
		}
		mbedtls_aes_free(&aes);return ret;
	}
	if(r->algorithm!=CRYPTO_ALGORITHM_AES_CCM)return ENOTSUP;
	mbedtls_ccm_context ccm;mbedtls_ccm_init(&ccm);
	ret=mbedtls_ccm_setkey(&ccm,MBEDTLS_CIPHER_ID_AES,r->key,r->key_length*8);
	if(!ret){
		unsigned l=r->iv[0]+1;
		if(l<2||l>8){mbedtls_ccm_free(&ccm);return EINVAL;}
		if(r->encrypt)ret=mbedtls_ccm_encrypt_and_tag(&ccm,r->length,r->iv+1,15-l,r->associated_data,r->associated_data_length,r->src,r->dst,r->tag,r->tag_length);
		else ret=mbedtls_ccm_auth_decrypt(&ccm,r->length,r->iv+1,15-l,r->associated_data,r->associated_data_length,r->src,r->dst,r->tag,r->tag_length);
	}
	mbedtls_ccm_free(&ccm);return ret==MBEDTLS_ERR_CCM_AUTH_FAILED?EBADMSG:ret?EIO:0;
}

static bool aes_supports(crypto_provider*p,crypto_algorithm algorithm){
	(void)p;
	return algorithm==CRYPTO_ALGORITHM_AES_CCM||algorithm==CRYPTO_ALGORITHM_AES_ECB||
		algorithm==CRYPTO_ALGORITHM_AES_XTS||algorithm==CRYPTO_ALGORITHM_AES_CCM_RFC4309||
		algorithm==CRYPTO_ALGORITHM_AES_CBC||algorithm==CRYPTO_ALGORITHM_AES_CTR||
		algorithm==CRYPTO_ALGORITHM_AES_GCM||algorithm==CRYPTO_ALGORITHM_AES_CMAC||algorithm==CRYPTO_ALGORITHM_AES_KW;
}

static int aes_submit(crypto_provider*p,crypto_request*r){
	(void)p;
	return crypto_software_aes_submit(r);
}

static const crypto_provider_ops aes_ops={.supports=aes_supports,.submit=aes_submit};
static crypto_provider aes_provider={.name="software-aes",.ops=&aes_ops,.priority=1};

static void aes_reboot(kern_reboot_notify_data*data){
	(void)data;
	crypto_software_aes_xts_cache_flush();
}

static void aes_init(void){
	crypto_provider_register(&aes_provider);
	(void)kern_reboot_notify_register(REBOOT_PRIO_PRE,aes_reboot,NULL);
}
KERNEL_CONSTRUCTOR(aes_init);
