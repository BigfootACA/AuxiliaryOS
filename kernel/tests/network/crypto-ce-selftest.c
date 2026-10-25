/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "crypto-ce-test"
#include<kernel/crypt/hash.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<stdlib.h>
#include<string.h>
#include"../fixtures/hash-vectors.h"

extern int crypto_software_aes_submit(crypto_request*r);
extern int crypto_software_hash_submit(crypto_request*r);
static unsigned checks,failures;

static void check(bool ok,const char*name){
	checks++;
	if(!ok){failures++;log_error("FAIL: %s",name);}
}

static void hash_vectors_test(const uint8_t*data){
	static const crypto_algorithm algorithms[]={CRYPTO_ALGORITHM_MD5,CRYPTO_ALGORITHM_SHA1,
		CRYPTO_ALGORITHM_SHA224,CRYPTO_ALGORITHM_SHA256,CRYPTO_ALGORITHM_SHA384,CRYPTO_ALGORITHM_SHA512};
	static const size_t lengths[]={0,1,15,16,17,55,56,63,64,65,111,112,127,128,129,8193};
	uint8_t fast[64],slow[64];
	for(unsigned a=0;a<ARRAY_SIZE(algorithms);a++){
		size_t size=crypto_hash_size(algorithms[a]);
		crypto_request r={.algorithm=algorithms[a],.src="abc",.length=3,.digest=fast,.digest_length=size};
		check(!crypto_submit(&r)&&hash_matches(fast,hash_vectors[a].abc,size),"FIPS abc digest");
		for(unsigned i=0;i<ARRAY_SIZE(lengths);i++){
			r.src=data;r.length=lengths[i];r.digest=slow;
			int ret=crypto_software_hash_submit(&r);
			r.digest=fast;
			check(!ret&&!crypto_submit(&r)&&!memcmp(fast,slow,size),"SHA CE/scalar boundary vector");
		}
	}
}

static void aes_vectors_test(const uint8_t*data){
	static const crypto_algorithm modes[]={CRYPTO_ALGORITHM_AES_ECB,CRYPTO_ALGORITHM_AES_CBC,
		CRYPTO_ALGORITHM_AES_CTR,CRYPTO_ALGORITHM_AES_CMAC,CRYPTO_ALGORITHM_AES_GCM};
	static const size_t lengths[]={0,1,15,16,17,64,65,144};
	uint8_t key[32],iv[16],iv2[16],fast[144],slow[144],tag[16],tag2[16];
	for(unsigned i=0;i<sizeof(key);i++)key[i]=(uint8_t)i;
	for(unsigned m=0;m<ARRAY_SIZE(modes);m++)for(size_t k=16;k<=32;k+=8)
		for(unsigned l=0;l<ARRAY_SIZE(lengths);l++){
			size_t length=lengths[l];
			if((modes[m]==CRYPTO_ALGORITHM_AES_ECB||modes[m]==CRYPTO_ALGORITHM_AES_CBC)&&length%16)continue;
			memset(iv,0x42,sizeof(iv));memcpy(iv2,iv,sizeof(iv));
			crypto_request r={.algorithm=modes[m],.encrypt=true,.key=key,.key_length=k,
				.src=data,.dst=slow,.length=length,.iv=iv,.iv_length=16};
			if(modes[m]==CRYPTO_ALGORITHM_AES_ECB){r.iv=NULL;r.iv_length=0;}
			if(modes[m]==CRYPTO_ALGORITHM_AES_CMAC){r.dst=NULL;r.iv=NULL;r.iv_length=0;r.digest=slow;r.digest_length=16;}
			if(modes[m]==CRYPTO_ALGORITHM_AES_GCM){
				r.iv_length=(l&1)?12:16;r.associated_data=data+256;r.associated_data_length=23;r.tag=tag;r.tag_length=16;
			}
			int ret=crypto_software_aes_submit(&r);
			r.dst=modes[m]==CRYPTO_ALGORITHM_AES_CMAC?NULL:fast;
			r.digest=modes[m]==CRYPTO_ALGORITHM_AES_CMAC?fast:NULL;
			if(r.iv)r.iv=iv2;
			if(r.tag)r.tag=tag2;
			check(!ret&&!crypto_submit(&r)&&!memcmp(fast,slow,modes[m]==CRYPTO_ALGORITHM_AES_CMAC?16:length)&&
				(!r.tag||!memcmp(tag,tag2,16)),"AES CE/scalar encrypt key/length matrix");
			if(modes[m]==CRYPTO_ALGORITHM_AES_CMAC)continue;
			memset(iv2,0x42,sizeof(iv2));r.encrypt=false;r.src=fast;r.dst=fast;
			check(!crypto_submit(&r)&&!memcmp(fast,data,length),"AES decrypt in place");
			if(modes[m]==CRYPTO_ALGORITHM_AES_GCM){
				memcpy(fast,slow,length);tag2[0]^=1;
				check(crypto_submit(&r)==EBADMSG,"GCM corrupt tag rejected");
				bool zero=true;
				for(size_t i=0;i<length;i++)if(fast[i])zero=false;
				check(zero,"GCM rejected plaintext erased");
			}
		}
	static const uint8_t cipher[]={0x03,0x88,0xda,0xce,0x60,0xb6,0xa3,0x92,0xf3,0x28,0xc2,0xb9,0x71,0xb2,0xfe,0x78};
	static const uint8_t mac[]={0xab,0x6e,0x47,0xd4,0x2c,0xec,0x13,0xbd,0xf5,0x3a,0x67,0xb2,0x12,0x57,0xbd,0xdf};
	memset(key,0,sizeof(key));memset(iv,0,sizeof(iv));memset(slow,0,16);
	crypto_request r={.algorithm=CRYPTO_ALGORITHM_AES_GCM,.encrypt=true,.key=key,.key_length=16,
		.iv=iv,.iv_length=12,.src=slow,.dst=fast,.length=16,.tag=tag,.tag_length=16};
	check(!crypto_submit(&r)&&!memcmp(fast,cipher,16)&&!memcmp(tag,mac,16),"NIST GCM zero vector");
}

static int crypto_ce_selftest(void){
	checks=failures=0;
	uint8_t*data=malloc(8193);
	if(!data)return ENOMEM;
	for(size_t i=0;i<8193;i++)data[i]=(uint8_t)(i*37+11);
	hash_vectors_test(data);
	aes_vectors_test(data);
	crypto_memzero(data,8193);free(data);
	log_info("crypto CE/scalar: %u checks, %u failures",checks,failures);
	return failures?EIO:0;
}
REGISTER_DRIVER_SELFTEST(crypto_ce,"crypto-ce","ARM crypto and scalar vectors",crypto_ce_selftest,SELFTEST_DEFAULT);
