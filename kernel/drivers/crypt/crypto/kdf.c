/* SPDX-License-Identifier: GPL-2.0-only */
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/initdata.h>
#include<kernel/crypt/hash.h>

static size_t digest_size(crypto_algorithm algorithm){
	switch(algorithm){
	case CRYPTO_ALGORITHM_SHA1:case CRYPTO_ALGORITHM_HMAC_SHA1:return CRYPTO_SHA1_DIGEST_SIZE;
	case CRYPTO_ALGORITHM_SHA256:case CRYPTO_ALGORITHM_HMAC_SHA256:return CRYPTO_SHA256_DIGEST_SIZE;
	case CRYPTO_ALGORITHM_SHA384:case CRYPTO_ALGORITHM_HMAC_SHA384:return CRYPTO_SHA384_DIGEST_SIZE;
	case CRYPTO_ALGORITHM_SHA512:case CRYPTO_ALGORITHM_HMAC_SHA512:return CRYPTO_SHA512_DIGEST_SIZE;
	default:return 0;
	}
}

static crypto_algorithm hash_algorithm(crypto_algorithm algorithm){
	switch(algorithm){
	case CRYPTO_ALGORITHM_HMAC_SHA1:return CRYPTO_ALGORITHM_SHA1;
	case CRYPTO_ALGORITHM_HMAC_SHA256:return CRYPTO_ALGORITHM_SHA256;
	case CRYPTO_ALGORITHM_HMAC_SHA384:return CRYPTO_ALGORITHM_SHA384;
	case CRYPTO_ALGORITHM_HMAC_SHA512:return CRYPTO_ALGORITHM_SHA512;
	default:return algorithm;
	}
}

int crypto_hmac(crypto_algorithm algorithm,const void*key,size_t key_len,const void*data,
	size_t data_len,void*digest,size_t digest_len){
	crypto_hash*h=NULL,*outer=NULL;
	int ret=0;
	uint8_t ipad[CRYPTO_HASH_BLOCK_SIZE_128],opad[CRYPTO_HASH_BLOCK_SIZE_128],tmp[CRYPTO_SHA512_DIGEST_SIZE];
	size_t block=hash_algorithm(algorithm)>=CRYPTO_ALGORITHM_SHA384?128:64,size=digest_size(algorithm);
	if(!key||(!data&&data_len)||!digest||!size||digest_len<size||block>sizeof(ipad))return EINVAL;
	memset(ipad,0x36,block);memset(opad,0x5c,block);
	if(key_len>block){
		crypto_hash*k=crypto_hash_create(hash_algorithm(algorithm));
		if(!k){ret=ENOMEM;goto out;}
		ret=crypto_hash_update(k,key,key_len);
		if(!ret)ret=crypto_hash_final(k,tmp,sizeof(tmp));
		if(ret){crypto_hash_free(k);goto out;}
		crypto_hash_free(k);key=tmp;key_len=size;
	}
	for(size_t i=0;i<key_len;i++)ipad[i]=((const uint8_t*)key)[i]^0x36,opad[i]=((const uint8_t*)key)[i]^0x5c;
	h=crypto_hash_create(hash_algorithm(algorithm));
	outer=crypto_hash_create(hash_algorithm(algorithm));
	if(!h||!outer){ret=ENOMEM;goto out;}
	if(crypto_hash_update(h,ipad,block)||crypto_hash_update(h,data,data_len)||crypto_hash_final(h,tmp,sizeof(tmp))||
		crypto_hash_update(outer,opad,block)||crypto_hash_update(outer,tmp,size)||crypto_hash_final(outer,digest,digest_len))ret=EIO;
out:
	crypto_hash_free(h);crypto_hash_free(outer);
	crypto_memzero(tmp,sizeof(tmp));crypto_memzero(ipad,sizeof(ipad));crypto_memzero(opad,sizeof(opad));
	return ret;
}

int crypto_pbkdf2(crypto_algorithm algorithm,const void*password,size_t password_len,const void*salt,
	size_t salt_len,unsigned iterations,void*output,size_t output_len){
	uint8_t u[CRYPTO_SHA512_DIGEST_SIZE],t[CRYPTO_SHA512_DIGEST_SIZE],*out=output,block[4];
	size_t size=digest_size(algorithm);
	size_t original=output_len;
	int ret=0;
	if(!password||!salt||!output||!iterations||!size||(uint64_t)output_len>(uint64_t)size*UINT32_MAX||salt_len>SIZE_MAX-4)return EINVAL;
	uint8_t*msg=malloc(salt_len+4);
	if(!msg)return ENOMEM;
	memcpy(msg,salt,salt_len);
	for(uint32_t n=1;output_len; n++){
		block[0]=n>>24;block[1]=n>>16;block[2]=n>>8;block[3]=n;memcpy(msg+salt_len,block,4);
		ret=crypto_hmac(algorithm,password,password_len,msg,salt_len+4,u,size);
		if(ret)goto out;
		memcpy(t,u,size);
		for(unsigned i=1;i<iterations;i++){
			ret=crypto_hmac(algorithm,password,password_len,u,size,u,size);
			if(ret)goto out;
			for(size_t j=0;j<size;j++)t[j]^=u[j];
		}
		size_t take=output_len<size?output_len:size;memcpy(out,t,take);out+=take;output_len-=take;
	}
out:
	crypto_memzero(msg,salt_len+4);free(msg);
	crypto_memzero(u,sizeof(u));crypto_memzero(t,sizeof(t));crypto_memzero(block,sizeof(block));
	if(ret)crypto_memzero(output,original);
	return ret;
}

int crypto_software_hmac_submit(crypto_request*r){
	if(!r)return EINVAL;
	return crypto_hmac(r->algorithm,r->auth_key,r->auth_key_length,r->src,r->length,
		r->digest,r->digest_length);
}

static int software_hmac_submit(crypto_provider*p,crypto_request*r){
	(void)p;
	if(crypto_hash_size(r->algorithm)){
		crypto_hash*h=crypto_hash_create(r->algorithm);int error;
		if(!h)return ENOMEM;
		error=crypto_hash_update(h,r->src,r->length);
		if(!error)error=crypto_hash_final(h,r->digest,r->digest_length);
		crypto_hash_free(h);return error;
	}
	return crypto_software_hmac_submit(r);
}

static bool software_hmac_supports(crypto_provider*p,crypto_algorithm algorithm){
	(void)p;
	return crypto_hash_size(algorithm)||(algorithm>=CRYPTO_ALGORITHM_HMAC_SHA1&&algorithm<=CRYPTO_ALGORITHM_HMAC_SHA512);
}

static const crypto_provider_ops software_hmac_ops={
	.supports=software_hmac_supports,.submit=software_hmac_submit,
};

static crypto_provider software_hmac_provider={
	.name="software-hmac",.ops=&software_hmac_ops,.priority=1,
};

static void software_hmac_init(void){crypto_provider_register(&software_hmac_provider);}
KERNEL_CONSTRUCTOR(software_hmac_init);
