/* SPDX-License-Identifier: GPL-2.0-only */
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/bluetooth/crypto.h>
#include<kernel/crypt/crypto.h>
#include<kernel/crypt/ecdh.h>
#include<kernel/crypt/hwrng.h>

struct bt_ecc{uint8_t secret[32];};

void bt_crypto_zero(void*data,size_t len){
	crypto_memzero(data,len);
}

bool bt_crypto_equal(const void*a,const void*b,size_t len){
	const uint8_t*x=a,*y=b;
	uint8_t diff=0;
	for(size_t i=0;i<len;i++)diff|=x[i]^y[i];
	return !diff;
}

static void reverse(uint8_t*out,const uint8_t*in,unsigned size){
	for(unsigned i=0;i<size;i++)out[i]=in[size-1-i];
}

int smp_e(const uint8_t key[16],uint8_t data[16]){
	uint8_t k[16],block[16],out[16];
	crypto_request request;
	reverse(k,key,16);reverse(block,data,16);
	request=(crypto_request){.algorithm=CRYPTO_ALGORITHM_AES_ECB,.encrypt=true,.key=k,
		.key_length=16,.src=block,.dst=out,.length=16};
	int result=crypto_submit(&request);
	if(!result)reverse(data,out,16);
	bt_crypto_zero(k,sizeof(k));bt_crypto_zero(block,sizeof(block));bt_crypto_zero(out,sizeof(out));
	return result;
}

static int smp_cmac(const uint8_t key[16],const uint8_t*data,unsigned len,uint8_t out[16]){
	uint8_t k[16],msg[80],mac[16];
	crypto_request request;
	if(len>sizeof(msg))return EINVAL;
	reverse(k,key,16);reverse(msg,data,len);
	request=(crypto_request){.algorithm=CRYPTO_ALGORITHM_AES_CMAC,.key=k,.key_length=16,
		.src=msg,.length=len,.digest=mac,.digest_length=sizeof(mac)};
	int result=crypto_submit(&request);
	if(!result)reverse(out,mac,16);
	bt_crypto_zero(k,sizeof(k));bt_crypto_zero(msg,sizeof(msg));bt_crypto_zero(mac,sizeof(mac));
	return result;
}

int smp_c1(const uint8_t key[16],const uint8_t random[16],const uint8_t preq[7],const uint8_t pres[7],
	uint8_t iat,const bdaddr_t*ia,uint8_t rat,const bdaddr_t*ra,uint8_t out[16]){
	uint8_t p1[16]={iat,rat},p2[16]={0};
	memcpy(p1+2,preq,7);memcpy(p1+9,pres,7);
	memcpy(p2,ra,6);memcpy(p2+6,ia,6);
	for(unsigned i=0;i<16;i++)out[i]=random[i]^p1[i];
	int r=smp_e(key,out);
	if(!r){for(unsigned i=0;i<16;i++)out[i]^=p2[i];r=smp_e(key,out);}
	return r;
}

int smp_s1(const uint8_t key[16],const uint8_t r1[16],const uint8_t r2[16],uint8_t out[16]){
	memcpy(out,r2,8);memcpy(out+8,r1,8);
	return smp_e(key,out);
}

int smp_f4(const uint8_t u[32],const uint8_t v[32],const uint8_t x[16],uint8_t z,uint8_t out[16]){
	uint8_t msg[65]={z};
	memcpy(msg+1,v,32);memcpy(msg+33,u,32);
	return smp_cmac(x,msg,sizeof(msg),out);
}

int smp_f5(const uint8_t w[32],const uint8_t n1[16],const uint8_t n2[16],const uint8_t a1[7],const uint8_t a2[7],
	uint8_t mac[16],uint8_t ltk[16]){
	const uint8_t salt[]={0xbe,0x83,0x60,0x5a,0xdb,0x0b,0x37,0x60,0x38,0xa5,0xf5,0xaa,0x91,0x83,0x88,0x6c};
	uint8_t msg[53]={0,1},t[16];
	int r=smp_cmac(salt,w,32,t);
	memcpy(msg+2,a2,7);memcpy(msg+9,a1,7);memcpy(msg+16,n2,16);memcpy(msg+32,n1,16);
	memcpy(msg+48,"eltb",4);
	if(!r)r=smp_cmac(t,msg,sizeof(msg),mac);
	msg[52]=1;
	if(!r)r=smp_cmac(t,msg,sizeof(msg),ltk);
	bt_crypto_zero(t,sizeof(t));
	return r;
}

int smp_f6(const uint8_t w[16],const uint8_t n1[16],const uint8_t n2[16],const uint8_t r[16],const uint8_t io[3],
	const uint8_t a1[7],const uint8_t a2[7],uint8_t out[16]){
	uint8_t msg[65];
	memcpy(msg,a2,7);memcpy(msg+7,a1,7);memcpy(msg+14,io,3);memcpy(msg+17,r,16);
	memcpy(msg+33,n2,16);memcpy(msg+49,n1,16);
	return smp_cmac(w,msg,sizeof(msg),out);
}

int smp_g2(const uint8_t u[32],const uint8_t v[32],const uint8_t x[16],const uint8_t y[16],uint32_t*value){
	uint8_t msg[80],out[16];
	memcpy(msg,y,16);memcpy(msg+16,v,32);memcpy(msg+48,u,32);
	int r=smp_cmac(x,msg,sizeof(msg),out);
	if(!r)*value=bt_get_le32(out)%1000000;
	return r;
}

struct bt_ecc*bt_ecc_create(uint8_t public_key[64]){
	struct bt_ecc*ecc=zalloc(sizeof(*ecc));
	uint8_t point[65];size_t len=0;
	if(!ecc){errno=ENOMEM;return NULL;}
	if(hwrng_read_random(ecc->secret,sizeof(ecc->secret),false)||
		crypto_ecdh_public(CRYPTO_ECDH_P256,ecc->secret,32,point,sizeof(point),&len)||len!=65){
		bt_crypto_zero(ecc,sizeof(*ecc));free(ecc);errno=EIO;return NULL;
	}
	reverse(public_key,point+1,32);reverse(public_key+32,point+33,32);
	bt_crypto_zero(point,sizeof(point));
	return ecc;
}

int bt_ecc_dhkey(struct bt_ecc*ecc,const uint8_t peer[64],uint8_t key[32]){
	if(!ecc||!peer||!key)return EINVAL;
	uint8_t point[65]={4},secret[32];size_t len=0;
	reverse(point+1,peer,32);reverse(point+33,peer+32,32);
	int r=crypto_ecdh_compute(CRYPTO_ECDH_P256,ecc->secret,32,point,sizeof(point),secret,sizeof(secret),&len);
	if(!r&&len!=32)r=EIO;
	if(!r)reverse(key,secret,32);
	bt_crypto_zero(secret,sizeof(secret));
	return r;
}

void bt_ecc_free(struct bt_ecc*ecc){
	if(!ecc)return;
	bt_crypto_zero(ecc,sizeof(*ecc));free(ecc);
}
