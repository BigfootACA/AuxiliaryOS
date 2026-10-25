/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "rsn-test"
#include<kernel/crypt/rsn.h>
#include<kernel/crypt/sae.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<string.h>

static unsigned checks,failures;
static bool check(bool ok,const char*name){
	checks++;
	if(!ok){failures++;log_error("FAIL: %s",name);}
	return ok;
}

static bool hex(uint8_t*out,const char*str,size_t length){
	for(size_t i=0;i<length;i++){
		unsigned n=0;
		for(unsigned j=0;j<2;j++){
			char c=*str++;
			unsigned digit=c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:16;
			if(digit>15)return false;
			n=(n<<4)|digit;
		}
		out[i]=n;
	}
	return true;
}

static void rsn_vectors(void){
	uint8_t out[64],expected[64],key[32],context[76];
	memset(key,11,20);
	hex(expected,"bcd4c650b30b9684951829e0d75f9d54b862175ed9f00606e17d8da35402ffee7"
		"5df78c3d31e0f889f012120c0862beb67753e7439ae242edb8373698356cf5a",64);
	check(!crypto_rsn_kdf(CRYPTO_ALGORITHM_HMAC_SHA1,key,20,"prefix","Hi There",8,out,64)&&
		crypto_equal(out,expected,64),"802.11 Annex J PRF-512");
	hex(expected,"f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e",32);
	check(!crypto_pbkdf2(CRYPTO_ALGORITHM_HMAC_SHA1,"password",8,"IEEE",4,4096,out,32)&&
		crypto_equal(out,expected,32),"802.11 PSK to PMK known answer");
	static const struct{crypto_algorithm alg;const char*answer;}ptk[]={
		{CRYPTO_ALGORITHM_HMAC_SHA1,"e4498e7375804649bee63f3e89639568e2e43cea122829e4caf9a0d903a7c1ed4a7a2be58646bd0a7530f5b3ccce0e66"},
		{CRYPTO_ALGORITHM_HMAC_SHA256,"ca5d2b63205753bc5b26c31a135d1fb964f1ce5d87062246c4da6433d5422ca19065f6c58c3da70e0756992606528f4d"},
		{CRYPTO_ALGORITHM_HMAC_SHA384,"a5063143165673cbea025aae804b59af0ce208d0dba0d318f2f4f2c1e7fc35fa3bcf35d1298aabf94fce2db3ec15fff8"},
	};
	for(unsigned i=0;i<sizeof(key);i++)key[i]=i;
	for(unsigned i=0;i<sizeof(context);i++)context[i]=i;
	for(size_t i=0;i<ARRAY_SIZE(ptk);i++){
		hex(expected,ptk[i].answer,48);
		check(!crypto_rsn_kdf(ptk[i].alg,key,32,"Pairwise key expansion",context,76,out,48)&&
			crypto_equal(out,expected,48),"PTK KCK/KEK/TK independent known answer");
	}
	memset(key,11,22);
	hex(expected,"077709362c2e32df0ddc3f0dc47bba6390b6c73bb50f9c3122ec844ad7c2b3e5",32);
	uint8_t salt[13],info[10],prk[32];
	for(unsigned i=0;i<13;i++)salt[i]=i;
	for(unsigned i=0;i<10;i++)info[i]=0xf0+i;
	check(!crypto_hmac(CRYPTO_ALGORITHM_HMAC_SHA256,salt,13,key,22,prk,32)&&
		crypto_equal(prk,expected,32),"RFC 5869 extract");
	hex(expected,"3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865",42);
	check(!crypto_hkdf_expand(CRYPTO_ALGORITHM_HMAC_SHA256,prk,32,info,10,out,42)&&
		crypto_equal(out,expected,42),"RFC 5869 expand");
	crypto_memzero(prk,sizeof(prk));crypto_memzero(key,sizeof(key));crypto_memzero(out,sizeof(out));
}

static void wrap_vectors(void){
	uint8_t key[16],plain[16],cipher[24],out[24];
	hex(key,"000102030405060708090a0b0c0d0e0f",16);
	hex(plain,"00112233445566778899aabbccddeeff",16);
	hex(cipher,"1fa68b0a8112b447aef34bd8fb5a7b829d3e862371d2cfe5",24);
	crypto_request r={.algorithm=CRYPTO_ALGORITHM_AES_KW,.encrypt=true,.key=key,.key_length=16,
		.src=plain,.dst=out,.length=16,.output_length=24};
	check(!crypto_submit(&r)&&crypto_equal(out,cipher,24),"RFC 3394 section 4.1 wrap");
	r.encrypt=false;r.src=cipher;r.length=24;r.output_length=16;
	check(!crypto_submit(&r)&&crypto_equal(out,plain,16),"RFC 3394 section 4.1 unwrap");
	cipher[0]^=1;memset(out,0x5a,sizeof(out));
	check(crypto_submit(&r)!=0&&out[0]==0x5a,"corrupt wrapped key never releases plaintext");
	crypto_memzero(key,sizeof(key));crypto_memzero(out,sizeof(out));
}

static void map_vectors(void){
	static const struct{unsigned group;const char*u,*x,*y;}vectors[]={
		{19,"ad5342c66a6dd0ff080df1da0ea1c04b96e0330dd89406465eeba11582515009",
			"ab640a12220d3ff283510ff3f4b1953d09fad35795140b1c5d64f313967934d5",
			"dccb558863804a881d4fff3455716c836cef230e5209594ddd33d85c565b19b1"},
		{20,"25c8d7dc1acd4ee617766693f7f8829396065d1b447eedb155871feffd9c6653279ac7e5c46edb7010a0e4ff64c9f3b4",
			"e4717e29eef38d862bee4902a7d21b44efb58c464e3e1f0d03894d94de310f8ffc6de86786dd3e15a1541b18d4eb2846",
			"6b95a6e639822312298a47526bb77d9cd7bcf76244c991c8cd70075e2ee6e8b9a135c4a37e3c0768c7ca871c0ceb53d4"},
	};
	uint8_t u[48],expected[96],point[96];
	for(size_t i=0;i<ARRAY_SIZE(vectors);i++){
		size_t n=vectors[i].group==19?32:48;
		hex(u,vectors[i].u,n);hex(expected,vectors[i].x,n);hex(expected+n,vectors[i].y,n);
		check(!crypto_sae_map(vectors[i].group,u,n,point)&&crypto_equal(point,expected,2*n),"RFC 9380 J.1/J.2 SSWU coordinates");
	}
}

static int rsn_selftest(void){
	checks=failures=0;
	rsn_vectors();wrap_vectors();map_vectors();
	log_info("RSN: %u checks, %u failures",checks,failures);
	return failures?EIO:0;
}
REGISTER_DRIVER_SELFTEST(rsn,"rsn","RSN key hierarchy and rejection vectors",rsn_selftest,SELFTEST_DEFAULT);
