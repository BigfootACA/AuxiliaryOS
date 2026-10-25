/* SPDX-License-Identifier: GPL-2.0-only */
#include<kernel/crypt/rsn.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

bool crypto_equal(const void*a,const void*b,size_t length){
	const uint8_t*x=a,*y=b;
	uint8_t diff=0;
	for(size_t i=0;i<length;i++)diff|=x[i]^y[i];
	return !diff;
}

static size_t rsn_hash_size(crypto_algorithm alg){
	if(alg==CRYPTO_ALGORITHM_HMAC_SHA1)return 20;
	if(alg==CRYPTO_ALGORITHM_HMAC_SHA256)return 32;
	if(alg==CRYPTO_ALGORITHM_HMAC_SHA384)return 48;
	return 0;
}

int crypto_rsn_kdf(crypto_algorithm alg,const void*key,size_t key_len,
	const char*label,const void*context,size_t context_len,void*out,size_t length){
	uint8_t input[512],digest[48],*dst=out;
	size_t size=rsn_hash_size(alg),n=label?strlen(label):0,pos=0;
	bool legacy=alg==CRYPTO_ALGORITHM_HMAC_SHA1;
	int r=0;
	if(!size||!key||!out||!label||(!context&&context_len)||length>8191||(legacy&&length>5120)||
		n>sizeof(input)-4||context_len>sizeof(input)-4-n)return EINVAL;
	if(legacy){memcpy(input,label,n+1);memcpy(input+n+1,context,context_len);}
	else{
		memcpy(input+2,label,n);memcpy(input+2+n,context,context_len);
		input[2+n+context_len]=length*8;input[3+n+context_len]=(length*8)>>8;
	}
	for(unsigned block=legacy?0:1;pos<length;block++){
		if(legacy)input[n+1+context_len]=block;
		else{input[0]=block;input[1]=block>>8;}
		r=crypto_hmac(alg,key,key_len,input,n+context_len+(legacy?2:4),digest,sizeof(digest));
		if(r)break;
		size_t take=MIN(length-pos,size);
		memcpy(dst+pos,digest,take);pos+=take;
	}
	if(r)crypto_memzero(out,length);
	crypto_memzero(input,sizeof(input));crypto_memzero(digest,sizeof(digest));
	return r;
}

int crypto_hkdf_expand(crypto_algorithm alg,const void*key,size_t key_len,
	const void*info,size_t info_len,void*out,size_t length){
	uint8_t input[512],digest[48],*dst=out;
	size_t size=rsn_hash_size(alg),pos=0,prev=0;
	int r=0;
	if(!size||!key||!out||(!info&&info_len)||info_len>sizeof(input)-49||length>255*size)return EINVAL;
	for(unsigned block=1;pos<length;block++){
		memcpy(input,digest,prev);memcpy(input+prev,info,info_len);input[prev+info_len]=block;
		r=crypto_hmac(alg,key,key_len,input,prev+info_len+1,digest,sizeof(digest));
		if(r)break;
		size_t take=MIN(length-pos,size);
		memcpy(dst+pos,digest,take);pos+=take;prev=size;
	}
	if(r)crypto_memzero(out,length);
	crypto_memzero(input,sizeof(input));crypto_memzero(digest,sizeof(digest));
	return r;
}
