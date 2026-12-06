/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "crypto-ce-test"
#include<kernel/crypt/hash.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<stdlib.h>
#include<string.h>
#include"../fixtures/hash-vectors.h"
#if defined(__x86_64__)
#include<arch/x86_64/platform.h>
#endif

extern int crypto_software_aes_submit(crypto_request*r);
extern int crypto_software_hash_submit(crypto_request*r);
extern void crypto_software_aes_xts_cache_flush(void);
#if defined(__aarch64__)
extern int crypto_arm64_aes_submit(crypto_request*r);
#elif defined(__x86_64__)
extern int crypto_x86_aes_submit(crypto_request*r);
#endif
static unsigned checks,failures;

static void check(bool ok,const char*name){
	checks++;
	if(!ok){failures++;log_error("FAIL: %s",name);}
}

#if defined(__aarch64__)||defined(__x86_64__)
static int xts_direct_submit(crypto_request*r){
#if defined(__aarch64__)
	return crypto_arm64_aes_submit(r);
#elif defined(__x86_64__)
	return crypto_x86_aes_submit(r);
#else
	(void)r;
	return ENOTSUP;
#endif
}
#endif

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
	static const uint8_t xts_key[32]={0};
	static const uint8_t xts_expected[32]={
		0x91,0x7c,0xf6,0x9e,0xbd,0x68,0xb2,0xec,
		0x9b,0x9f,0xe9,0xa3,0xea,0xdd,0xa6,0x92,
		0xcd,0x43,0xd2,0xf5,0x95,0x98,0xed,0x85,
		0x8c,0x02,0xc2,0x65,0x2f,0xbf,0x92,0x2e,
	};
	uint8_t xts_iv[16]={0},xts_plain[32]={0},xts_fast[32],xts_slow[32];
	crypto_request xts={.algorithm=CRYPTO_ALGORITHM_AES_XTS,.encrypt=true,
		.key=xts_key,.key_length=sizeof(xts_key),.iv=xts_iv,.iv_length=16,
		.src=xts_plain,.dst=xts_slow,.length=sizeof(xts_plain)};
	check(!crypto_software_aes_submit(&xts)&&!memcmp(xts_slow,xts_expected,32),
		"IEEE 1619 XTS vector scalar");
	xts.dst=xts_fast;
	check(!crypto_submit(&xts)&&!memcmp(xts_fast,xts_expected,32),
		"IEEE 1619 XTS vector selected provider");
	xts.encrypt=false;xts.src=xts_fast;xts.dst=xts_fast;
	check(!crypto_submit(&xts)&&!memcmp(xts_fast,xts_plain,32),
		"IEEE 1619 XTS decrypt selected provider");
}

typedef struct xts_vector{
	const uint8_t*key;
	size_t key_length;
	const uint8_t*iv;
	const uint8_t*plain;
	const uint8_t*expected;
	size_t length;
}xts_vector;

static bool xts_request_equal(const crypto_request*a,const crypto_request*b){
	return a->algorithm==b->algorithm&&a->encrypt==b->encrypt&&a->key==b->key&&
		a->key_length==b->key_length&&a->auth_key==b->auth_key&&
		a->auth_key_length==b->auth_key_length&&a->iv==b->iv&&
		a->iv_length==b->iv_length&&a->src==b->src&&a->dst==b->dst&&
		a->length==b->length&&a->associated_data==b->associated_data&&
		a->associated_data_length==b->associated_data_length&&a->tag==b->tag&&
		a->tag_length==b->tag_length&&a->output_length==b->output_length&&
		a->digest==b->digest&&a->digest_length==b->digest_length;
}

static bool xts_enotsup_probe_supports(crypto_provider*p,crypto_algorithm algorithm){
	(void)p;
	return algorithm==CRYPTO_ALGORITHM_AES_XTS;
}

static int xts_enotsup_encrypt_submit(crypto_provider*p,crypto_request*r){
	(void)p;
	r->encrypt=false;r->src=NULL;r->dst=NULL;
	return ENOTSUP;
}

static int xts_enotsup_decrypt_submit(crypto_provider*p,crypto_request*r){
	(void)p;
	if(!r->encrypt){r->encrypt=true;r->src=NULL;r->dst=NULL;return ENOTSUP;}
	return crypto_software_aes_submit(r);
}

static const crypto_provider_ops xts_enotsup_encrypt_ops={
	.supports=xts_enotsup_probe_supports,.submit=xts_enotsup_encrypt_submit,
};

static const crypto_provider_ops xts_enotsup_decrypt_ops={
	.supports=xts_enotsup_probe_supports,.submit=xts_enotsup_decrypt_submit,
};

static crypto_provider xts_enotsup_encrypt_probe={
	.name="xts-enotsup-encrypt",.ops=&xts_enotsup_encrypt_ops,.priority=100,
};

static crypto_provider xts_enotsup_decrypt_probe={
	.name="xts-enotsup-decrypt",.ops=&xts_enotsup_decrypt_ops,.priority=100,
};

static void xts_provider_vectors_test(void){
	static const uint8_t key1[32]={0},iv1[16]={0},plain1[32]={0};
	static const uint8_t expected1[32]={
		0x91,0x7c,0xf6,0x9e,0xbd,0x68,0xb2,0xec,
		0x9b,0x9f,0xe9,0xa3,0xea,0xdd,0xa6,0x92,
		0xcd,0x43,0xd2,0xf5,0x95,0x98,0xed,0x85,
		0x8c,0x02,0xc2,0x65,0x2f,0xbf,0x92,0x2e};
	static const uint8_t key2[32]={
		0x11,0x11,0x11,0x11,0x11,0x11,0x11,0x11,
		0x11,0x11,0x11,0x11,0x11,0x11,0x11,0x11,
		0x22,0x22,0x22,0x22,0x22,0x22,0x22,0x22,
		0x22,0x22,0x22,0x22,0x22,0x22,0x22,0x22};
	static const uint8_t key3[32]={
		0xff,0xfe,0xfd,0xfc,0xfb,0xfa,0xf9,0xf8,
		0xf7,0xf6,0xf5,0xf4,0xf3,0xf2,0xf1,0xf0,
		0x22,0x22,0x22,0x22,0x22,0x22,0x22,0x22,
		0x22,0x22,0x22,0x22,0x22,0x22,0x22,0x22};
	static const uint8_t key10[64]={
		0x27,0x18,0x28,0x18,0x28,0x45,0x90,0x45,
		0x23,0x53,0x60,0x28,0x74,0x71,0x35,0x26,
		0x62,0x49,0x77,0x57,0x24,0x70,0x93,0x69,
		0x99,0x59,0x57,0x49,0x66,0x96,0x76,0x27,
		0x31,0x41,0x59,0x26,0x53,0x58,0x97,0x93,
		0x23,0x84,0x62,0x64,0x33,0x83,0x27,0x95,
		0x02,0x88,0x41,0x97,0x16,0x93,0x99,0x37,
		0x51,0x05,0x82,0x09,0x74,0x94,0x45,0x92};
	static const uint8_t iv2[16]={0x33,0x33,0x33,0x33,0x33};
	static const uint8_t iv10[16]={0xff};
	static const uint8_t plain44[32]={
		0x44,0x44,0x44,0x44,0x44,0x44,0x44,0x44,
		0x44,0x44,0x44,0x44,0x44,0x44,0x44,0x44,
		0x44,0x44,0x44,0x44,0x44,0x44,0x44,0x44,
		0x44,0x44,0x44,0x44,0x44,0x44,0x44,0x44};
	static const uint8_t plain10[32]={
		0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,
		0x08,0x09,0x0a,0x0b,0x0c,0x0d,0x0e,0x0f,
		0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17,
		0x18,0x19,0x1a,0x1b,0x1c,0x1d,0x1e,0x1f};
	static const uint8_t expected2[32]={
		0xc4,0x54,0x18,0x5e,0x6a,0x16,0x93,0x6e,
		0x39,0x33,0x40,0x38,0xac,0xef,0x83,0x8b,
		0xfb,0x18,0x6f,0xff,0x74,0x80,0xad,0xc4,
		0x28,0x93,0x82,0xec,0xd6,0xd3,0x94,0xf0};
	static const uint8_t expected3[32]={
		0xaf,0x85,0x33,0x6b,0x59,0x7a,0xfc,0x1a,
		0x90,0x0b,0x2e,0xb2,0x1e,0xc9,0x49,0xd2,
		0x92,0xdf,0x4c,0x04,0x7e,0x0b,0x21,0x53,
		0x21,0x86,0xa5,0x97,0x1a,0x22,0x7a,0x89};
	static const uint8_t expected10[32]={
		0x1c,0x3b,0x3a,0x10,0x2f,0x77,0x03,0x86,
		0xe4,0x83,0x6c,0x99,0xe3,0x70,0xcf,0x9b,
		0xea,0x00,0x80,0x3f,0x5e,0x48,0x23,0x57,
		0xa4,0xae,0x12,0xd4,0x14,0xa3,0xe6,0x3b};
	static const xts_vector vectors[]={
		{key1,sizeof(key1),iv1,plain1,expected1,32},
		{key2,sizeof(key2),iv2,plain44,expected2,32},
		{key3,sizeof(key3),iv2,plain44,expected3,32},
		{key10,sizeof(key10),iv10,plain10,expected10,32}};
	char names[32][64];
	unsigned count=crypto_provider_names(names,ARRAY_SIZE(names));
	check(!crypto_provider_register(&xts_enotsup_encrypt_probe),
		"XTS ENOTSUP encrypt probe registers");
	check(!crypto_provider_register(&xts_enotsup_decrypt_probe),
		"XTS ENOTSUP decrypt probe registers");
	for(unsigned v=0;v<ARRAY_SIZE(vectors);v++){
		uint8_t scalar[32],out[32],recovered[32];
		crypto_request r={.algorithm=CRYPTO_ALGORITHM_AES_XTS,.encrypt=true,
			.key=vectors[v].key,.key_length=vectors[v].key_length,.iv=(uint8_t*)vectors[v].iv,
			.iv_length=16,.src=vectors[v].plain,.dst=scalar,.length=vectors[v].length};
		check(!crypto_software_aes_submit(&r)&&!memcmp(scalar,vectors[v].expected,r.length),
			"IEEE 1619 multi-vector scalar");
		crypto_request original=r;
		r.dst=out;original.dst=out;memset(out,0xa5,sizeof(out));
		check(!crypto_submit(&r)&&!memcmp(out,vectors[v].expected,r.length)&&
			xts_request_equal(&r,&original),
			"XTS ENOTSUP fallback preserves request and output");
		r.encrypt=false;r.src=out;r.dst=recovered;original=r;
		check(!crypto_submit(&r)&&!memcmp(recovered,vectors[v].plain,r.length)&&
			xts_request_equal(&r,&original),
			"XTS decrypt fallback preserves request and output");
		for(unsigned p=0;p<count;p++){
			r.encrypt=true;r.src=vectors[v].plain;r.dst=out;original=r;
			memset(out,0xa5,sizeof(out));
			int encrypt_ret=crypto_submit_provider(names[p],&r);
			if(encrypt_ret==ENOTSUP){
				check(xts_request_equal(&r,&original),
					"XTS named ENOTSUP preserves request state");
				continue;
			}
			check(!encrypt_ret&&!memcmp(out,vectors[v].expected,r.length),
			"XTS provider matches IEEE 1619 vector");
			r.encrypt=false;r.src=out;r.dst=recovered;original=r;
			int decrypt_ret=crypto_submit_provider(names[p],&r);
			if(decrypt_ret==ENOTSUP){
				check(xts_request_equal(&r,&original),
					"XTS named ENOTSUP preserves request state");
				continue;
			}
			check(!decrypt_ret&&!memcmp(recovered,vectors[v].plain,r.length),
			"XTS provider decrypts IEEE 1619 vector");
			r.encrypt=true;r.src=vectors[v].plain;
		}
	}
	crypto_provider_unregister(&xts_enotsup_decrypt_probe);
	crypto_provider_unregister(&xts_enotsup_encrypt_probe);
	crypto_software_aes_xts_cache_flush();
}

static void xts_invalid_request_test(void){
	uint8_t key[64]={0},iv[16]={0},plain[32]={0},dst[32];
	crypto_request r={.algorithm=CRYPTO_ALGORITHM_AES_XTS,.encrypt=true,
		.key=key,.key_length=32,.iv=iv,.iv_length=16,.src=plain,.dst=dst,.length=17};
	memset(dst,0xa5,sizeof(dst));
	check(crypto_submit_provider("software-aes",&r)==EINVAL&&dst[0]==0xa5,
		"software provider rejects CTS length");
#if defined(__aarch64__)||defined(__x86_64__)
	for(unsigned direct=0;direct<2;direct++){
		memset(dst,0xa5,sizeof(dst));
		int ret=direct?xts_direct_submit(&r):crypto_software_aes_submit(&r);
		check(ret==EINVAL&&dst[0]==0xa5,"XTS direct entries reject CTS length");
	}
	r.length=0;
	for(unsigned direct=0;direct<2;direct++){
		memset(dst,0xa5,sizeof(dst));
		int ret=direct?xts_direct_submit(&r):crypto_software_aes_submit(&r);
		check(ret==EINVAL&&dst[0]==0xa5,"XTS direct entries reject empty units");
	}
#endif
	r.length=32;r.key_length=48;
	check(crypto_submit_provider("software-aes",&r)==EINVAL,"XTS rejects AES-192 key size");
}

static void xts_data_unit_contract_test(void){
	static const uint8_t key[32]={0};
	uint8_t iv[16]={0},next[16]={1},plain[32]={0},scalar[32],selected[32];
	crypto_request r={.algorithm=CRYPTO_ALGORITHM_AES_XTS,.encrypt=true,.key=key,
		.key_length=sizeof(key),.iv=iv,.iv_length=sizeof(iv),.src=plain,
		.dst=scalar,.length=sizeof(plain)};
	check(!crypto_software_aes_submit(&r),"XTS data unit zero DUN accepted");
	r.iv=next;r.dst=selected;
	check(!crypto_software_aes_submit(&r),"XTS next DUN starts a fresh data unit");
	r.dst=scalar;
	check(!crypto_submit(&r)&&!crypto_memneq(scalar,selected,sizeof(scalar)),
		"selected provider matches scalar at incremented DUN");
	check(iv[0]==0&&next[0]==1&&next[1]==0,
		"DUN increments in little-endian data-unit order");
}

static bool xts_lifecycle_probe_supports(crypto_provider*p,crypto_algorithm algorithm){
	(void)p;
	(void)algorithm;
	return false;
}

static int xts_lifecycle_probe_submit(crypto_provider*p,crypto_request*r){
	(void)p;
	(void)r;
	return ENOTSUP;
}

static const crypto_provider_ops xts_lifecycle_probe_ops={
	.supports=xts_lifecycle_probe_supports,.submit=xts_lifecycle_probe_submit,
};

static crypto_provider xts_lifecycle_probe={
	.name="xts-lifecycle-probe",.ops=&xts_lifecycle_probe_ops,.priority=0,
};

static void xts_cache_lifecycle_test(void){
	static const uint8_t key[32]={0};
	static const uint8_t iv[16]={0};
	static const uint8_t plain[32]={0};
	uint8_t first[32],second[32];
	crypto_request r={.algorithm=CRYPTO_ALGORITHM_AES_XTS,.encrypt=true,
		.key=key,.key_length=sizeof(key),.iv=(uint8_t*)iv,.iv_length=16,
		.src=plain,.dst=first,.length=sizeof(first)};
	check(!crypto_software_aes_submit(&r),"cache lifecycle populates software XTS");
	check(!crypto_provider_register(&xts_lifecycle_probe),
		"cache lifecycle probe registers");
	check(!crypto_provider_unregister(&xts_lifecycle_probe),
		"provider removal flushes software XTS cache");
	r.dst=second;
	check(!crypto_software_aes_submit(&r)&&!crypto_memneq(first,second,sizeof(first)),
		"software XTS rebuilds after provider removal flush");
	crypto_software_aes_xts_cache_flush();
}

#if defined(__x86_64__)
static void xts_x86_irq_masked_preemption_test(void){
	static const uint8_t key[32]={0};
	static uint8_t plain[4096],expected[4096],out[4096];
	crypto_request r={.algorithm=CRYPTO_ALGORITHM_AES_XTS,.encrypt=true,
		.key=key,.key_length=sizeof(key),.iv=(uint8_t[16]){0},.iv_length=16,
		.src=plain,.dst=expected,.length=sizeof(plain)};
	if(!x86_cpu_has_aes())return;
	check(!crypto_software_aes_submit(&r),"x86 AES-NI reference vector");
	for(unsigned i=0;i<64;i++){
		uintn_t irq_state=irq_save();
		r.dst=out;
		int ret=crypto_x86_aes_submit(&r);
		irq_restore(irq_state);
		check(!ret&&!crypto_memneq(out,expected,sizeof(out)),
			"AES-NI XTS remains stable with IRQs masked and task rescheduling");
		task_yield();
	}
}
#endif

static int crypto_ce_selftest(void){
	checks=failures=0;
	uint8_t*data=malloc(8193);
	if(!data)return ENOMEM;
	for(size_t i=0;i<8193;i++)data[i]=(uint8_t)(i*37+11);
	hash_vectors_test(data);
	aes_vectors_test(data);
	xts_provider_vectors_test();
	xts_invalid_request_test();
	xts_data_unit_contract_test();
	xts_cache_lifecycle_test();
#if defined(__x86_64__)
	xts_x86_irq_masked_preemption_test();
#endif
	crypto_memzero(data,8193);free(data);
	log_info("crypto CE/scalar: %u checks, %u failures",checks,failures);
	return failures?EIO:0;
}
REGISTER_DRIVER_SELFTEST(crypto_ce,"crypto-ce","ARM crypto and scalar vectors",crypto_ce_selftest,SELFTEST_DEFAULT);
