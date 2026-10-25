/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/crypt/hash.h>
#include<stdlib.h>
#include<string.h>
#include<limits.h>
#include<mbedtls/md5.h>
#include<mbedtls/sha1.h>
#include<mbedtls/sha256.h>
#include<mbedtls/sha512.h>
#include<mbedtls/platform_util.h>
#include<kernel/crypt/simd.h>
#if defined(__aarch64__)
#include<asm/hwcap.h>
extern int ce_sha1_update(mbedtls_sha1_context*ctx,const unsigned char*data,size_t length);
extern int ce_sha1_finish(mbedtls_sha1_context*ctx,unsigned char*out);
extern int ce_sha256_update(mbedtls_sha256_context*ctx,const unsigned char*data,size_t length);
extern int ce_sha256_finish(mbedtls_sha256_context*ctx,unsigned char*out);
extern int ce_sha512_update(mbedtls_sha512_context*ctx,const unsigned char*data,size_t length);
extern int ce_sha512_finish(mbedtls_sha512_context*ctx,unsigned char*out);
#endif

struct crypto_hash{
	mutex lock;
	crypto_algorithm algorithm;
	uint64_t bytes;
	bool active,software;
	union{
		mbedtls_md5_context md5;
		mbedtls_sha1_context sha1;
		mbedtls_sha256_context sha256;
		mbedtls_sha512_context sha512;
	}context;
};

static bool hash_simd_begin(crypto_hash*hash){
#if defined(__aarch64__)
	uint64_t cap=0;
	if(hash->software)return false;
	switch(hash->algorithm){
		case CRYPTO_ALGORITHM_SHA1:cap=HWCAP_SHA1;break;
		case CRYPTO_ALGORITHM_SHA224:case CRYPTO_ALGORITHM_SHA256:cap=HWCAP_SHA2;break;
		case CRYPTO_ALGORITHM_SHA384:case CRYPTO_ALGORITHM_SHA512:cap=HWCAP_SHA512;break;
		default:return false;
	}
	return crypto_simd_begin(cap|HWCAP_ASIMD);
#else
	(void)hash;
	return false;
#endif
}

static int hash_update_chunk(crypto_hash*hash,const void*data,size_t length){
#if defined(__aarch64__)
	if(hash_simd_begin(hash)){
		int r;
		if(hash->algorithm==CRYPTO_ALGORITHM_SHA1)r=ce_sha1_update(&hash->context.sha1,data,length);
		else if(hash->algorithm==CRYPTO_ALGORITHM_SHA224||hash->algorithm==CRYPTO_ALGORITHM_SHA256)
			r=ce_sha256_update(&hash->context.sha256,data,length);
		else r=ce_sha512_update(&hash->context.sha512,data,length);
		crypto_simd_end();
		return r;
	}
#endif
	switch(hash->algorithm){
		case CRYPTO_ALGORITHM_MD5:return mbedtls_md5_update(&hash->context.md5,data,length);
		case CRYPTO_ALGORITHM_SHA1:return mbedtls_sha1_update(&hash->context.sha1,data,length);
		case CRYPTO_ALGORITHM_SHA224:case CRYPTO_ALGORITHM_SHA256:
			return mbedtls_sha256_update(&hash->context.sha256,data,length);
		case CRYPTO_ALGORITHM_SHA384:case CRYPTO_ALGORITHM_SHA512:
			return mbedtls_sha512_update(&hash->context.sha512,data,length);
		default:return -1;
	}
}

size_t crypto_hash_size(crypto_algorithm algorithm){
	switch(algorithm){
		case CRYPTO_ALGORITHM_MD5:return CRYPTO_MD5_DIGEST_SIZE;
		case CRYPTO_ALGORITHM_SHA1:return CRYPTO_SHA1_DIGEST_SIZE;
		case CRYPTO_ALGORITHM_SHA224:return CRYPTO_SHA224_DIGEST_SIZE;
		case CRYPTO_ALGORITHM_SHA256:return CRYPTO_SHA256_DIGEST_SIZE;
		case CRYPTO_ALGORITHM_SHA384:return CRYPTO_SHA384_DIGEST_SIZE;
		case CRYPTO_ALGORITHM_SHA512:return CRYPTO_SHA512_DIGEST_SIZE;
		default:return 0;
	}
}

crypto_hash*crypto_hash_create(crypto_algorithm algorithm){
	if(!crypto_hash_size(algorithm))EPRET(ENOTSUP);
	crypto_hash*hash=zalloc(sizeof(*hash));
	if(!hash)return NULL;
	mutex_init(&hash->lock,"crypto-hash");
	hash->algorithm=algorithm;
	int r;
	switch(algorithm){
		case CRYPTO_ALGORITHM_MD5:
			mbedtls_md5_init(&hash->context.md5);
			r=mbedtls_md5_starts(&hash->context.md5);
			break;
		case CRYPTO_ALGORITHM_SHA1:
			mbedtls_sha1_init(&hash->context.sha1);
			r=mbedtls_sha1_starts(&hash->context.sha1);
			break;
		case CRYPTO_ALGORITHM_SHA224:case CRYPTO_ALGORITHM_SHA256:
			mbedtls_sha256_init(&hash->context.sha256);
			r=mbedtls_sha256_starts(&hash->context.sha256,algorithm==CRYPTO_ALGORITHM_SHA224);
			break;
		case CRYPTO_ALGORITHM_SHA384:case CRYPTO_ALGORITHM_SHA512:
			mbedtls_sha512_init(&hash->context.sha512);
			r=mbedtls_sha512_starts(&hash->context.sha512,algorithm==CRYPTO_ALGORITHM_SHA384);
			break;
		default:r=-1;break;
	}
	if(r){
		crypto_hash_free(hash);
		EPRET(EIO);
	}
	hash->active=true;
	return hash;
}

crypto_hash*crypto_hash_clone(crypto_hash*source){
	if(!source)EPRET(EINVAL);
	mutex_lock_uninterruptible(&source->lock);
	crypto_hash*copy=NULL;
	if(!source->active)errno=EINVAL;
	else if((copy=crypto_hash_create(source->algorithm))){
		switch(source->algorithm){
			case CRYPTO_ALGORITHM_MD5:mbedtls_md5_clone(&copy->context.md5,&source->context.md5);break;
			case CRYPTO_ALGORITHM_SHA1:mbedtls_sha1_clone(&copy->context.sha1,&source->context.sha1);break;
			case CRYPTO_ALGORITHM_SHA224:case CRYPTO_ALGORITHM_SHA256:
				mbedtls_sha256_clone(&copy->context.sha256,&source->context.sha256);
				break;
			case CRYPTO_ALGORITHM_SHA384:case CRYPTO_ALGORITHM_SHA512:
				mbedtls_sha512_clone(&copy->context.sha512,&source->context.sha512);
				break;
			default:break;
		}
		copy->bytes=source->bytes;
		copy->software=source->software;
	}
	mutex_unlock(&source->lock);
	return copy;
}

int crypto_hash_update(crypto_hash*hash,const void*data,size_t length){
	if(!hash||(!data&&length))return EINVAL;
	mutex_lock_uninterruptible(&hash->lock);
	int error=EINVAL,r=-1;
	uint64_t maximum=UINT64_MAX/8;
	if(hash->algorithm==CRYPTO_ALGORITHM_SHA384||hash->algorithm==CRYPTO_ALGORITHM_SHA512)maximum=UINT64_MAX;
	if(!hash->active)goto done;
	if(length>maximum-hash->bytes){
		error=EOVERFLOW;
		goto done;
	}
	if(!length){
		error=0;
		goto done;
	}
	size_t left=length;
	while(left){
		size_t take=MIN(left,(size_t)4096);
		r=hash_update_chunk(hash,data,take);
		if(r)break;
		data=(const uint8_t*)data+take;
		left-=take;
	}
	if(!r){
		hash->bytes+=length;
		error=0;
	}else error=EIO;
done:
	mutex_unlock(&hash->lock);
	return error;
}

int crypto_hash_final(crypto_hash*hash,void*output,size_t capacity){
	if(!hash||!output)return EINVAL;
	mutex_lock_uninterruptible(&hash->lock);
	size_t size=crypto_hash_size(hash->algorithm);
	int error=EINVAL,r=-1;
	uint8_t digest[CRYPTO_SHA512_DIGEST_SIZE];
	if(!hash->active)goto done;
	if(capacity<size){
		error=EMSGSIZE;
		goto done;
	}
#if defined(__aarch64__)
	if(hash_simd_begin(hash)){
		if(hash->algorithm==CRYPTO_ALGORITHM_SHA1)r=ce_sha1_finish(&hash->context.sha1,digest);
		else if(hash->algorithm==CRYPTO_ALGORITHM_SHA224||hash->algorithm==CRYPTO_ALGORITHM_SHA256)
			r=ce_sha256_finish(&hash->context.sha256,digest);
		else r=ce_sha512_finish(&hash->context.sha512,digest);
		crypto_simd_end();
	}else
#endif
	switch(hash->algorithm){
		case CRYPTO_ALGORITHM_MD5:r=mbedtls_md5_finish(&hash->context.md5,digest);break;
		case CRYPTO_ALGORITHM_SHA1:r=mbedtls_sha1_finish(&hash->context.sha1,digest);break;
		case CRYPTO_ALGORITHM_SHA224:case CRYPTO_ALGORITHM_SHA256:r=mbedtls_sha256_finish(&hash->context.sha256,digest);break;
		case CRYPTO_ALGORITHM_SHA384:case CRYPTO_ALGORITHM_SHA512:r=mbedtls_sha512_finish(&hash->context.sha512,digest);break;
		default:break;
	}
	if(!r){
		memcpy(output,digest,size);
		hash->active=false;
		error=0;
	}else error=EIO;
done:
	mbedtls_platform_zeroize(digest,sizeof(digest));
	mutex_unlock(&hash->lock);
	return error;
}

void crypto_hash_free(crypto_hash*hash){
	if(!hash)return;
	mbedtls_platform_zeroize(&hash->context,sizeof(hash->context));
	free(hash);
}

int crypto_software_hash_submit(crypto_request*r){
	crypto_hash*hash=crypto_hash_create(r->algorithm);
	if(!hash)return errno?:ENOMEM;
	hash->software=true;
	int ret=crypto_hash_update(hash,r->src,r->length);
	if(!ret)ret=crypto_hash_final(hash,r->digest,r->digest_length);
	crypto_hash_free(hash);
	return ret;
}
