/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "smp-crypto-test"
#include<string.h>
#include<kernel/bluetooth/crypto.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/crypt/hwrng.h>
#include<kernel/crypt/crypto.h>
#include<kernel/task/task-api.h>
#include<limits.h>

static unsigned passed,failed;
struct vector_scope{task*owner;const char*provider;};

static void check(bool ok,const char*text){if(ok)passed++;else failed++,log_error("FAIL: %s",text);}

static uint8_t nibble(char c){return c<='9'?c-'0':c-'a'+10;}
static void hex(uint8_t*out,const char*in,unsigned len){for(unsigned i=0;i<len;i++)out[i]=(nibble(in[2*i])<<4)|nibble(in[2*i+1]);}

static bool equal_hex(const uint8_t*data,const char*text,unsigned len){
	uint8_t expected[32];
	hex(expected,text,len);
	return bt_crypto_equal(data,expected,len);
}

static void vectors(void){
	uint8_t key[16]={0},r[16],out[16],preq[]={1,1,0,0,16,7,7},pres[]={2,3,0,0,8,0,5};
	bdaddr_t ia={{0xa6,0xa5,0xa4,0xa3,0xa2,0xa1}},ra={{0xb6,0xb5,0xb4,0xb3,0xb2,0xb1}};
	hex(r,"e02e70c64e2788630e6fad5621d58357",16);
	check(!smp_c1(key,r,preq,pres,1,&ia,0,&ra,out)&&equal_hex(out,"863bf1bec54da7d2ea888987ef3f1e1e",16),
		"Linux SMP c1 specification vector");
	uint8_t r1[16]={0},r2[16]={0};
	hex(r1,"8877665544332211",8);hex(r2,"00ffeeddccbbaa99",8);
	check(!smp_s1(key,r1,r2,out)&&equal_hex(out,"62a06d79ae16425b9bf4b0e8f0e11f9a",16),"Linux SMP s1 specification vector");
	uint8_t u[32],v[32],x[16],y[16],w[32],mac[16],ltk[16];
	hex(u,"e69d350e480103ccdbfdf4ac1191f4efb9a5f9e9a7832c5e2cbe97f2d203b020",32);
	hex(v,"fdc57ff449dd4f6bfb7c9df1c29acb592ae7d4eefbfc0a909abbf6323d8b1855",32);
	hex(x,"abae2b71ecb2ffff3e7377d15484cbd5",16);
	hex(y,"cfc43dfff78365216e5fa725cce7e8a6",16);
	check(!smp_f4(u,v,x,0,out)&&equal_hex(out,"2d8774a9bea1edf11cbda907f116c9f2",16),"Linux SMP f4 specification vector");
	hex(w,"98a6bf73f3348d86f166f8b4136b79999b7d390aa610103405adc857a33402ec",32);
	uint8_t a1[]={0xce,0xbf,0x37,0x37,0x12,0x56,0},a2[]={0xc1,0xcf,0x2d,0x70,0x13,0xa7,0};
	check(!smp_f5(w,x,y,a1,a2,mac,ltk)&&equal_hex(mac,"206e63ce206a3ffd024a08a176f16529",16)&&
		equal_hex(ltk,"380a7594b522059823cdd76911798669",16),"Linux SMP f5 MacKey and LTK vectors");
	hex(r,"c80f2d0cd242da0854bb53b43b34a312",16);
	uint8_t io[]={2,1,1};
	check(!smp_f6(mac,x,y,r,io,a1,a2,out)&&equal_hex(out,"618f95da090b6cd2c5e8d09c9873c4e3",16),"Linux SMP f6 specification vector");
	uint32_t value=0;
	check(!smp_g2(u,v,x,y,&value)&&value==0x2f9ed5baU%1000000,"Linux SMP g2 numeric comparison vector");
	check(bt_crypto_equal(x,x,16)&&!bt_crypto_equal(x,y,16),"constant-work key comparison distinguishes different secrets");
	bt_crypto_zero(out,sizeof(out));
	check(equal_hex(out,"00000000000000000000000000000000",16),"secret zeroization writes every byte");
	if(hwrng_raw_quality_ready(0)){
		uint8_t pa[64],pb[64],sa[32],sb[32];
		struct bt_ecc*a=bt_ecc_create(pa),*b=bt_ecc_create(pb);
		check(a&&b,"generate independent P-256 key pairs from the kernel RNG");
		if(a&&b){
			check(!bt_ecc_dhkey(a,pb,sa)&&!bt_ecc_dhkey(b,pa,sb)&&bt_crypto_equal(sa,sb,32),
				"validated P-256 ECDH produces the same shared secret at both peers");
			memset(pb,0,sizeof(pb));
			check(bt_ecc_dhkey(a,pb,sb)==EKEYREJECTED,"invalid P-256 public points are rejected");
		}
		bt_ecc_free(a);bt_ecc_free(b);bt_crypto_zero(sa,32);bt_crypto_zero(sb,32);
	}else check(false,"kernel cryptographic RNG is ready");
}

static bool supports(crypto_provider*p,crypto_algorithm algorithm){
	(void)p;
	return algorithm==CRYPTO_ALGORITHM_AES_ECB||algorithm==CRYPTO_ALGORITHM_AES_CMAC;
}

static int submit(crypto_provider*p,crypto_request*r){
	struct vector_scope*scope=p->private;
	return crypto_submit_provider(scope->provider,r);
}

static bool accepts(crypto_provider*p,const crypto_request*r){
	struct vector_scope*scope=p->private;
	(void)r;
	return task_current()==scope->owner;
}

static int smp_crypto_selftest(void){
	char names[32][64];unsigned tested=0;
	static const crypto_provider_ops ops={.supports=supports,.accepts=accepts,.submit=submit};
	struct vector_scope scope={.owner=task_current()};
	crypto_provider probe={.name="crypto-vector-test",.ops=&ops,.priority=UINT_MAX};
	uint8_t key[16]={0},out[16];
	passed=failed=0;
	unsigned count=crypto_provider_names(names,ARRAY_SIZE(names));
	check(count<ARRAY_SIZE(names),"provider enumeration fits the vector run");
	for(unsigned i=0;i<count;i++){
		crypto_request r={.algorithm=CRYPTO_ALGORITHM_AES_CMAC,.key=key,.key_length=16,.digest=out,.digest_length=16};
		int ret=crypto_submit_provider(names[i],&r);
		if(ret==ENOTSUP)continue;
		check(!ret,"provider accepts AES CMAC");
		if(ret)continue;
		scope.provider=names[i];probe.private=&scope;
		if(crypto_provider_register(&probe)){check(false,"register vector dispatch");continue;}
		unsigned before=failed;
		vectors();tested++;
		check(!crypto_provider_unregister(&probe),"release vector dispatch");
		log_info("SMP vectors provider %s: %s",names[i],failed==before?"PASS":"FAIL");
	}
	check(tested!=0,"at least one AES provider tested");
	log_info("SMP crypto self test done: %u passed, %u failed (%u providers)",passed,failed,tested);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(smp_crypto,"smp-crypto","Bluetooth pairing crypto vectors",smp_crypto_selftest,SELFTEST_DEFAULT);
