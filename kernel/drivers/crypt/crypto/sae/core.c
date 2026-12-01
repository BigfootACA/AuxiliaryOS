/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "crypto-sae"
#include<defines.h>
#include<kernel/core/log.h>
#include<kernel/crypt/sae.h>
#include<kernel/crypt/rsn.h>
#include<kernel/crypt/hwrng.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#define MBEDTLS_ALLOW_PRIVATE_ACCESS
#include<mbedtls/ecp.h>
#include<mbedtls/dhm.h>

struct crypto_sae{
	mbedtls_ecp_group group;
	mbedtls_ecp_point pwe,element,peer;
	mbedtls_mpi random,scalar,remote;
	crypto_algorithm hash;
	size_t bytes,hash_len;
	unsigned phase;
	unsigned confirm_rejects;
	uint16_t peer_confirm;
	bool ffc;
	uint8_t commit[770],peer_commit[770],confirm[50],kck[48],pmk[32],pmkid[16];
};

static int sae_rng(void*priv,unsigned char*out,size_t length){
	(void)priv;
	return hwrng_read_random(out,length,false)?-1:0;
}

static int sae_mod(crypto_sae*s,mbedtls_mpi*n){return mbedtls_mpi_mod_mpi(n,n,&s->group.P);}
static size_t sae_commit_len(crypto_sae*s){return 2+(s->ffc?2:3)*s->bytes;}

static int sae_ffc_hunt(crypto_sae*s,const uint8_t*addresses,const void*password,size_t length){
	uint8_t input[256],seed[32],prime[384],candidate[384];
	mbedtls_mpi x,v,exponent;
	mbedtls_mpi_init(&x);mbedtls_mpi_init(&v);mbedtls_mpi_init(&exponent);
	int r=mbedtls_mpi_write_binary(&s->group.P,prime,s->bytes);
	if(!r)r=mbedtls_mpi_lset(&exponent,2);
	bool found=false;
	memcpy(input,password,length);
	for(unsigned count=1;!r&&count<=40;count++){
		input[length]=count;
		r=crypto_hmac(CRYPTO_ALGORITHM_HMAC_SHA256,addresses,12,input,length+1,seed,sizeof(seed));
		if(!r)r=crypto_rsn_kdf(CRYPTO_ALGORITHM_HMAC_SHA256,seed,32,"SAE Hunting and Pecking",prime,s->bytes,candidate,s->bytes);
		if(!r)r=mbedtls_mpi_read_binary(&x,candidate,s->bytes);
		bool below=!r&&mbedtls_mpi_cmp_mpi(&x,&s->group.P)<0;
		if(!r)r=mbedtls_mpi_exp_mod(&v,&x,&exponent,&s->group.P,NULL);
		bool valid=below&&!r&&mbedtls_mpi_cmp_int(&v,1)>0;
		if(!r)r=mbedtls_mpi_safe_cond_assign(&s->pwe.X,&v,valid&&!found);
		found|=valid;
	}
	mbedtls_mpi_free(&x);mbedtls_mpi_free(&v);mbedtls_mpi_free(&exponent);
	crypto_memzero(input,sizeof(input));crypto_memzero(seed,sizeof(seed));crypto_memzero(candidate,sizeof(candidate));
	return r?r:found?0:EKEYREJECTED;
}

static int sae_curve(crypto_sae*s,const mbedtls_mpi*x,mbedtls_mpi*y){
	mbedtls_mpi t;
	mbedtls_mpi_init(&t);
	int r=mbedtls_mpi_mul_mpi(y,x,x);
	if(!r)r=mbedtls_mpi_sub_int(y,y,3);
	if(!r)r=mbedtls_mpi_mul_mpi(y,y,x);
	if(!r)r=mbedtls_mpi_add_mpi(y,y,&s->group.B);
	if(!r)r=sae_mod(s,y);
	mbedtls_mpi_free(&t);
	return r;
}

static int sae_sqrt(crypto_sae*s,const mbedtls_mpi*v,mbedtls_mpi*root,bool*valid){
	mbedtls_mpi exponent,check;
	mbedtls_mpi_init(&exponent);mbedtls_mpi_init(&check);
	int r=mbedtls_mpi_add_int(&exponent,&s->group.P,1);
	if(!r)r=mbedtls_mpi_shift_r(&exponent,2);
	if(!r)r=mbedtls_mpi_exp_mod(root,v,&exponent,&s->group.P,NULL);
	if(!r)r=mbedtls_mpi_mul_mpi(&check,root,root);
	if(!r)r=sae_mod(s,&check);
	*valid=!r&&!mbedtls_mpi_cmp_mpi(&check,v);
	mbedtls_mpi_free(&exponent);mbedtls_mpi_free(&check);
	return r;
}

static int sae_sign(crypto_sae*s,mbedtls_mpi*y,unsigned sign){
	mbedtls_mpi neg;
	mbedtls_mpi_init(&neg);
	int r=mbedtls_mpi_sub_mpi(&neg,&s->group.P,y);
	if(!r)r=mbedtls_mpi_safe_cond_assign(y,&neg,mbedtls_mpi_get_bit(y,0)!=sign);
	mbedtls_mpi_free(&neg);
	return r;
}

static int sae_hunt(crypto_sae*s,const uint8_t*addresses,const void*password,size_t length){
	uint8_t input[256],seed[32],prime[48],candidate[48];
	mbedtls_mpi x,y,v;
	mbedtls_mpi_init(&x);mbedtls_mpi_init(&y);mbedtls_mpi_init(&v);
	bool found=false;
	int r=mbedtls_mpi_write_binary(&s->group.P,prime,s->bytes);
	memcpy(input,password,length);
	/* Fixed work also after the first valid candidate. */
	for(unsigned count=1;!r&&count<=40;count++){
		input[length]=count;
		r=crypto_hmac(CRYPTO_ALGORITHM_HMAC_SHA256,addresses,12,input,length+1,seed,sizeof(seed));
		if(!r)r=crypto_rsn_kdf(CRYPTO_ALGORITHM_HMAC_SHA256,seed,32,"SAE Hunting and Pecking",
			prime,s->bytes,candidate,s->bytes);
		if(!r)r=mbedtls_mpi_read_binary(&x,candidate,s->bytes);
		bool below=!r&&mbedtls_mpi_cmp_mpi(&x,&s->group.P)<0,valid=false;
		if(!r)r=sae_curve(s,&x,&v);
		if(!r)r=sae_sqrt(s,&v,&y,&valid);
		if(!r)r=sae_sign(s,&y,seed[31]&1);
		unsigned take=below&&valid&&!found;
		if(!r)r=mbedtls_mpi_safe_cond_assign(&s->pwe.X,&x,take);
		if(!r)r=mbedtls_mpi_safe_cond_assign(&s->pwe.Y,&y,take);
		found|=below&&valid;
	}
	if(!r)r=mbedtls_mpi_lset(&s->pwe.Z,1);
	if(!r&&!found)r=EKEYREJECTED;
	mbedtls_mpi_free(&x);mbedtls_mpi_free(&y);mbedtls_mpi_free(&v);
	crypto_memzero(input,sizeof(input));crypto_memzero(seed,sizeof(seed));crypto_memzero(candidate,sizeof(candidate));
	return r;
}

/* Simplified SWU for the two supported NIST curves (RFC 9380, F.2). */
static int sae_map(crypto_sae*s,const mbedtls_mpi*u,mbedtls_ecp_point*p){
	mbedtls_mpi z,t,d,a,c,x1,x2,v1,v2,y1,y2;
	mbedtls_mpi*vars[]={&z,&t,&d,&a,&c,&x1,&x2,&v1,&v2,&y1,&y2};
	for(size_t i=0;i<ARRAY_SIZE(vars);i++)mbedtls_mpi_init(vars[i]);
	int r=mbedtls_mpi_sub_int(&z,&s->group.P,s->bytes==32?10:12);
	if(!r)r=mbedtls_mpi_sub_int(&a,&s->group.P,3);
	if(!r)r=mbedtls_mpi_mul_mpi(&t,u,u);
	if(!r)r=mbedtls_mpi_mul_mpi(&t,&t,&z);
	if(!r)r=sae_mod(s,&t);
	if(!r)r=mbedtls_mpi_mul_mpi(&d,&t,&t);
	if(!r)r=mbedtls_mpi_add_mpi(&d,&d,&t);
	if(!r)r=sae_mod(s,&d);
	bool zero=!mbedtls_mpi_cmp_int(&d,0);
	if(!r)r=mbedtls_mpi_lset(&c,1);
	if(!r)r=mbedtls_mpi_safe_cond_assign(&d,&c,zero);
	if(!r)r=mbedtls_mpi_inv_mod(&d,&d,&s->group.P);
	if(!r)r=mbedtls_mpi_add_int(&d,&d,1);
	if(!r)r=mbedtls_mpi_inv_mod(&c,&a,&s->group.P);
	if(!r)r=mbedtls_mpi_mul_mpi(&c,&c,&s->group.B);
	if(!r)r=sae_mod(s,&c);
	if(!r)r=mbedtls_mpi_sub_mpi(&c,&s->group.P,&c);
	if(!r)r=mbedtls_mpi_mul_mpi(&x1,&c,&d);
	if(!r)r=sae_mod(s,&x1);
	if(!r)r=mbedtls_mpi_mul_mpi(&d,&z,&a);
	if(!r)r=sae_mod(s,&d);
	if(!r)r=mbedtls_mpi_inv_mod(&d,&d,&s->group.P);
	if(!r)r=mbedtls_mpi_mul_mpi(&d,&d,&s->group.B);
	if(!r)r=sae_mod(s,&d);
	if(!r)r=mbedtls_mpi_safe_cond_assign(&x1,&d,zero);
	if(!r)r=mbedtls_mpi_mul_mpi(&x2,&t,&x1);
	if(!r)r=sae_mod(s,&x2);
	if(!r)r=sae_curve(s,&x1,&v1);
	if(!r)r=sae_curve(s,&x2,&v2);
	bool valid=false,second=false;
	if(!r)r=sae_sqrt(s,&v1,&y1,&valid);
	if(!r)r=sae_sqrt(s,&v2,&y2,&second);
	if(!r&&!valid&&!second)r=EKEYREJECTED;
	if(!r)r=mbedtls_mpi_safe_cond_assign(&x1,&x2,!valid);
	if(!r)r=mbedtls_mpi_safe_cond_assign(&y1,&y2,!valid);
	if(!r)r=sae_sign(s,&y1,mbedtls_mpi_get_bit(u,0));
	if(!r)r=mbedtls_mpi_copy(&p->X,&x1);
	if(!r)r=mbedtls_mpi_copy(&p->Y,&y1);
	if(!r)r=mbedtls_mpi_lset(&p->Z,1);
	for(size_t i=0;i<ARRAY_SIZE(vars);i++)mbedtls_mpi_free(vars[i]);
	return r;
}

static int sae_h2e(crypto_sae*s,const uint8_t*addresses,const void*password,size_t length,
	const void*ssid,size_t ssid_len){
	uint8_t seed[48],value[72],zeros[48]={0};
	mbedtls_mpi u,one;
	mbedtls_ecp_point a,b,pt;
	mbedtls_mpi_init(&u);mbedtls_mpi_init(&one);
	mbedtls_ecp_point_init(&a);mbedtls_ecp_point_init(&b);mbedtls_ecp_point_init(&pt);
	int r=crypto_hmac(s->hash,ssid,ssid_len,password,length,seed,sizeof(seed));
	for(unsigned i=0;!r&&i<2;i++){
		const char*label=i?"SAE Hash to Element u2 P2":"SAE Hash to Element u1 P1";
		r=crypto_hkdf_expand(s->hash,seed,s->hash_len,label,strlen(label),value,s->bytes*3/2);
		if(!r)r=mbedtls_mpi_read_binary(&u,value,s->bytes*3/2);
		if(!r)r=sae_mod(s,&u);
		if(!r)r=sae_map(s,&u,i?&b:&a);
	}
	if(!r)r=mbedtls_mpi_lset(&one,1);
	if(!r)r=mbedtls_ecp_muladd(&s->group,&pt,&one,&a,&one,&b);
	if(!r)r=crypto_hmac(s->hash,zeros,s->hash_len,addresses,12,seed,sizeof(seed));
	if(!r)r=mbedtls_mpi_read_binary(&u,seed,s->hash_len);
	if(!r)r=mbedtls_mpi_sub_int(&one,&s->group.N,1);
	if(!r)r=mbedtls_mpi_mod_mpi(&u,&u,&one);
	if(!r)r=mbedtls_mpi_add_int(&u,&u,1);
	if(!r)r=mbedtls_ecp_mul(&s->group,&s->pwe,&u,&pt,sae_rng,NULL);
	mbedtls_mpi_free(&u);mbedtls_mpi_free(&one);
	mbedtls_ecp_point_free(&a);mbedtls_ecp_point_free(&b);mbedtls_ecp_point_free(&pt);
	crypto_memzero(seed,sizeof(seed));crypto_memzero(value,sizeof(value));
	return r;
}

int crypto_sae_map(unsigned group,const uint8_t*field,size_t length,uint8_t*point){
	if((group!=19&&group!=20)||!field||!point||length!=(group==19?32:48))return EINVAL;
	crypto_sae*s=calloc(1,sizeof(*s));
	if(!s)return ENOMEM;
	mbedtls_mpi u;
	mbedtls_mpi_init(&u);mbedtls_ecp_group_init(&s->group);mbedtls_ecp_point_init(&s->pwe);
	s->bytes=length;
	int r=mbedtls_ecp_group_load(&s->group,group==19?MBEDTLS_ECP_DP_SECP256R1:MBEDTLS_ECP_DP_SECP384R1);
	if(!r)r=mbedtls_mpi_read_binary(&u,field,length);
	if(!r&&mbedtls_mpi_cmp_mpi(&u,&s->group.P)>=0)r=EINVAL;
	if(!r)r=sae_map(s,&u,&s->pwe);
	if(!r)r=mbedtls_mpi_write_binary(&s->pwe.X,point,length);
	if(!r)r=mbedtls_mpi_write_binary(&s->pwe.Y,point+length,length);
	mbedtls_mpi_free(&u);crypto_sae_free(s);
	return r?EKEYREJECTED:0;
}

static int sae_write_commit(crypto_sae*s,const mbedtls_mpi*mask){
	int r;
	if(s->ffc){
		r=mbedtls_mpi_exp_mod(&s->element.X,&s->pwe.X,mask,&s->group.P,NULL);
		if(!r)r=mbedtls_mpi_inv_mod(&s->element.X,&s->element.X,&s->group.P);
	}else{
		r=mbedtls_ecp_mul(&s->group,&s->element,mask,&s->pwe,sae_rng,NULL);
		if(!r)r=mbedtls_mpi_sub_mpi(&s->element.Y,&s->group.P,&s->element.Y);
	}
	if(!r)r=mbedtls_mpi_write_binary(&s->scalar,s->commit+2,s->bytes);
	if(!r)r=mbedtls_mpi_write_binary(&s->element.X,s->commit+2+s->bytes,s->bytes);
	if(!r&&!s->ffc)r=mbedtls_mpi_write_binary(&s->element.Y,s->commit+2+2*s->bytes,s->bytes);
	return r;
}

crypto_sae*crypto_sae_create_group(const uint8_t own[6],const uint8_t peer[6],
	const void*password,size_t length,unsigned group,bool h2e,const void*ssid,size_t ssid_len){
	if(!own||!peer||!password||!length||length>255||!memcmp(own,peer,6)||
		(group!=15&&group!=19&&group!=20)||(h2e&&(group==15||!ssid||!ssid_len||ssid_len>32))){errno=EINVAL;return NULL;}
	crypto_sae*s=calloc(1,sizeof(*s));
	if(!s)return NULL;
	mbedtls_mpi mask;
	mbedtls_mpi_init(&mask);mbedtls_mpi_init(&s->random);mbedtls_mpi_init(&s->scalar);mbedtls_mpi_init(&s->remote);
	mbedtls_ecp_group_init(&s->group);mbedtls_ecp_point_init(&s->pwe);
	mbedtls_ecp_point_init(&s->element);mbedtls_ecp_point_init(&s->peer);
	s->ffc=group==15;s->bytes=s->ffc?384:group==19?32:48;s->hash_len=h2e&&group==20?48:32;
	s->hash=s->hash_len==48?CRYPTO_ALGORITHM_HMAC_SHA384:CRYPTO_ALGORITHM_HMAC_SHA256;
	uint8_t addresses[12];
	bool higher=memcmp(own,peer,6)>0;
	memcpy(addresses,higher?own:peer,6);memcpy(addresses+6,higher?peer:own,6);
	int r;
	if(s->ffc){
		static const uint8_t prime[]=MBEDTLS_DHM_RFC3526_MODP_3072_P_BIN;
		r=mbedtls_mpi_read_binary(&s->group.P,prime,sizeof(prime));
		if(!r)r=mbedtls_mpi_sub_int(&s->group.N,&s->group.P,1);
		if(!r)r=mbedtls_mpi_shift_r(&s->group.N,1);
		if(!r)r=sae_ffc_hunt(s,addresses,password,length);
	}else{
		r=mbedtls_ecp_group_load(&s->group,group==19?MBEDTLS_ECP_DP_SECP256R1:MBEDTLS_ECP_DP_SECP384R1);
		if(!r)r=h2e?sae_h2e(s,addresses,password,length,ssid,ssid_len):sae_hunt(s,addresses,password,length);
		if(!r)r=mbedtls_ecp_check_pubkey(&s->group,&s->pwe);
	}
	do{
		if(!r)r=mbedtls_mpi_random(&s->random,2,&s->group.N,sae_rng,NULL);
		if(!r)r=mbedtls_mpi_random(&mask,2,&s->group.N,sae_rng,NULL);
		if(!r)r=mbedtls_mpi_add_mpi(&s->scalar,&s->random,&mask);
		if(!r)r=mbedtls_mpi_mod_mpi(&s->scalar,&s->scalar,&s->group.N);
	}while(!r&&mbedtls_mpi_cmp_int(&s->scalar,1)<=0);
	s->commit[0]=group;
	if(!r)r=sae_write_commit(s,&mask);
	mbedtls_mpi_free(&mask);
	if(r){crypto_sae_free(s);errno=EKEYREJECTED;return NULL;}
	s->phase=1;
	return s;
}

crypto_sae*crypto_sae_create(const uint8_t own[6],const uint8_t peer[6],const void*password,size_t length){
	return crypto_sae_create_group(own,peer,password,length,19,false,NULL,0);
}

int crypto_sae_commit(crypto_sae*s,uint8_t*out,size_t capacity,size_t*length){
	if(!s||!out||!length)return EINVAL;
	*length=sae_commit_len(s);
	if(capacity<*length)return EMSGSIZE;
	memcpy(out,s->commit,*length);
	return 0;
}

static int sae_digest(crypto_sae*s,const uint8_t*counter,bool peer,uint8_t*out){
	uint8_t data[1538];
	size_t n=sae_commit_len(s)-2;
	memcpy(data,counter,2);
	memcpy(data+2,(peer?s->peer_commit:s->commit)+2,n);
	memcpy(data+2+n,(peer?s->commit:s->peer_commit)+2,n);
	int r=crypto_hmac(s->hash,s->kck,s->hash_len,data,2+2*n,out,s->hash_len);
	crypto_memzero(data,sizeof(data));
	return r;
}

int crypto_sae_process(crypto_sae*s,const uint8_t*commit,size_t length,
	uint8_t*out,size_t capacity,size_t*out_len){
	if(!s||!commit||!out||!out_len||length!=sae_commit_len(s)||
		commit[0]!=s->commit[0]||commit[1])return EINVAL;
	if(capacity<2+s->hash_len)return EMSGSIZE;
	if(crypto_equal(commit,s->commit,length))return EKEYREJECTED;
	if(s->phase>=2){
		if(!crypto_equal(commit,s->peer_commit,length))return EALREADY;
		memcpy(out,s->confirm,*out_len=2+s->hash_len);
		return 0;
	}
	mbedtls_mpi sum,one;
	mbedtls_ecp_point p,q;
	mbedtls_mpi_init(&sum);mbedtls_mpi_init(&one);
	mbedtls_ecp_point_init(&p);mbedtls_ecp_point_init(&q);
	uint8_t secret[384],seed[48],keys[80],context[384],zero[48]={0};
	int r=mbedtls_mpi_read_binary(&s->remote,commit+2,s->bytes);
	if(!r&&(mbedtls_mpi_cmp_int(&s->remote,1)<=0||mbedtls_mpi_cmp_mpi(&s->remote,&s->group.N)>=0))r=EKEYREJECTED;
	if(!r)r=mbedtls_mpi_read_binary(&s->peer.X,commit+2+s->bytes,s->bytes);
	if(s->ffc){
		if(!r)r=mbedtls_mpi_sub_int(&one,&s->group.P,1);
		if(!r&&(mbedtls_mpi_cmp_int(&s->peer.X,1)<=0||mbedtls_mpi_cmp_mpi(&s->peer.X,&one)>=0||
			!mbedtls_mpi_cmp_mpi(&s->peer.X,&s->element.X)))r=EKEYREJECTED;
		if(!r)r=mbedtls_mpi_exp_mod(&q.X,&s->peer.X,&s->group.N,&s->group.P,NULL);
		if(!r&&mbedtls_mpi_cmp_int(&q.X,1))r=EKEYREJECTED;
		if(!r)r=mbedtls_mpi_exp_mod(&p.X,&s->pwe.X,&s->remote,&s->group.P,NULL);
		if(!r)r=mbedtls_mpi_mul_mpi(&p.X,&p.X,&s->peer.X);
		if(!r)r=sae_mod(s,&p.X);
		if(!r)r=mbedtls_mpi_exp_mod(&p.X,&p.X,&s->random,&s->group.P,NULL);
		if(!r&&mbedtls_mpi_cmp_int(&p.X,1)<=0)r=EKEYREJECTED;
	}else{
		if(!r)r=mbedtls_mpi_read_binary(&s->peer.Y,commit+2+2*s->bytes,s->bytes);
		if(!r)r=mbedtls_mpi_lset(&s->peer.Z,1);
		if(!r)r=mbedtls_ecp_check_pubkey(&s->group,&s->peer);
		if(!r&&!mbedtls_ecp_point_cmp(&s->peer,&s->element))r=EKEYREJECTED;
		if(!r)r=mbedtls_ecp_mul(&s->group,&p,&s->remote,&s->pwe,sae_rng,NULL);
		if(!r)r=mbedtls_mpi_lset(&one,1);
		if(!r)r=mbedtls_ecp_muladd(&s->group,&q,&one,&p,&one,&s->peer);
		if(!r)r=mbedtls_ecp_check_pubkey(&s->group,&q);
		if(!r)r=mbedtls_ecp_mul(&s->group,&p,&s->random,&q,sae_rng,NULL);
	}
	if(!r)r=mbedtls_mpi_write_binary(&p.X,secret,s->bytes);
	if(!r)r=crypto_hmac(s->hash,zero,s->hash_len,secret,s->bytes,seed,sizeof(seed));
	if(!r)r=mbedtls_mpi_add_mpi(&sum,&s->scalar,&s->remote);
	if(!r)r=mbedtls_mpi_mod_mpi(&sum,&sum,&s->group.N);
	if(!r)r=mbedtls_mpi_write_binary(&sum,context,s->bytes);
	if(!r)r=crypto_rsn_kdf(s->hash,seed,s->hash_len,"SAE KCK and PMK",context,s->bytes,keys,s->hash_len+32);
	if(!r){
		memcpy(s->kck,keys,s->hash_len);memcpy(s->pmk,keys+s->hash_len,32);memcpy(s->pmkid,context,16);
		memcpy(s->peer_commit,commit,length);s->confirm[0]=1;
		r=sae_digest(s,s->confirm,false,s->confirm+2);
	}
	if(!r){s->phase=2;memcpy(out,s->confirm,*out_len=2+s->hash_len);}
	mbedtls_mpi_free(&sum);mbedtls_mpi_free(&one);mbedtls_ecp_point_free(&p);mbedtls_ecp_point_free(&q);
	crypto_memzero(secret,sizeof(secret));crypto_memzero(seed,sizeof(seed));
	crypto_memzero(keys,sizeof(keys));crypto_memzero(context,sizeof(context));
	return r?EKEYREJECTED:0;
}

int crypto_sae_confirm(crypto_sae*s,const uint8_t*confirm,size_t length,uint8_t pmk[32]){
	uint8_t expected[48];
	if(!s||!confirm||!pmk)return EINVAL;
	if((s->phase!=2&&s->phase!=3)||length!=2+s->hash_len){
		if(s->confirm_rejects++<4)log_debug("SAE confirm rejected: phase %u length %zu expected %zu",
			s->phase,length,2+s->hash_len);
		return EINVAL;
	}
	uint16_t counter=confirm[0]|confirm[1]<<8;
	if(s->phase==3&&counter<=s->peer_confirm)return EALREADY;
	int r=sae_digest(s,confirm,true,expected);
	if(r&&s->confirm_rejects++<4)log_debug("SAE confirm digest failed: counter %u status %d",counter,r);
	if(!r&&!crypto_equal(expected,confirm+2,s->hash_len))r=EKEYREJECTED;
	crypto_memzero(expected,sizeof(expected));
	if(r)return r;
	memcpy(pmk,s->pmk,32);s->phase=3;s->peer_confirm=counter;
	mbedtls_mpi_free(&s->random);
	return 0;
}

int crypto_sae_pmkid(crypto_sae*s,uint8_t pmkid[16]){
	if(!s||s->phase!=3||!pmkid)return EINVAL;
	memcpy(pmkid,s->pmkid,16);
	return 0;
}

int crypto_sae_known_answer(void){
	/* IEEE 802.11-2020 J.10 numerical test data. */
	static const uint8_t own[]={0x4d,0x3f,0x2f,0xff,0xe3,0x87},peer[]={0xa5,0xd8,0xaa,0x95,0x8e,0x3c};
	static const uint8_t random[]={0x99,0x24,0x65,0xfd,0x3d,0xaa,0x3c,0x60,
		0xaa,0x65,0x65,0xb7,0xf6,0x2a,0x2a,0x7f,0x2e,0x12,0xdd,0x12,
		0xf1,0x98,0xfa,0xf4,0xfb,0xed,0x89,0xd7,0xff,0x1a,0xce,0x94};
	static const uint8_t masking[]={0x95,0x07,0xa9,0x0f,0x77,0x7a,0x04,0x4d,
		0x6a,0x08,0x30,0xb9,0x1e,0xa3,0xd5,0xdd,0x70,0xbe,0xce,0x44,
		0xe1,0xac,0xff,0xb8,0x69,0x83,0xb5,0xe1,0xbf,0x9f,0xb3,0x22};
	static const uint8_t local[]=
		"\x13\x00\x2e\x2c\x0f\x0d\xb5\x24\x40\xad\x14\x6d\x96\x71\x14\xce"
		"\x00\x5c\xe1\xea\xb0\xaa\x2c\x2e\x5c\x28\x71\xb7\x74\xf6\xc2\x57"
		"\x5c\x65\xd5\xad\x9e\x00\x82\x97\x07\xaa\x36\xba\x8b\x85\x97\x38"
		"\xfc\x96\x1d\x08\x24\x35\x05\xf4\x7c\x03\x53\x76\xd7\xac\x4b\xc8"
		"\xd7\xb9\x50\x83\xbf\x43\x82\x7d\x0f\xc3\x1e\xd7\x78\xdd\x36\x71"
		"\xfd\x21\xa4\x6d\x10\x91\xd6\x4b\x6f\x9a\x1e\x12\x72\x62\x13\x25\xdb\xe1";
	static const uint8_t remote[]=
		"\x13\x00\x59\x1b\x96\xf3\x39\x7f\xb9\x45\x10\x08\x48\xe7\xb5\x50"
		"\x54\x3b\x67\x20\xd8\x83\x37\xee\x93\xfc\x49\xfd\x6d\xf7\xe0\x8b"
		"\x52\x23\xe7\x1b\x9b\xb0\x48\xd3\x87\x3f\x20\x55\x69\x53\xa9\x6c"
		"\x91\x53\x6f\xd8\xee\x6c\xa9\xb4\xa6\x8a\x14\x8b\x05\x6a\x90\x9b"
		"\xe0\x3e\x83\xae\x20\x8f\x60\xf8\xef\x55\x37\x85\x80\x74\xdb\x06"
		"\x68\x70\x32\x39\x98\x62\x99\x9b\x51\x1e\x0a\x15\x52\xa5\xfe\xa3\x17\xc2";
	static const uint8_t kck[]=
		"\x1e\x73\x3f\x6d\x9b\xd5\x32\x56\x28\x73\x04\x33\x88\x31\xb0\x9a"
		"\x39\x40\x6d\x12\x10\x17\x07\x3a\x5c\x30\xdb\x36\xf3\x6c\xb8\x1a";
	static const uint8_t pmk[]=
		"\x4e\x4d\xfa\xb1\xa2\xdd\x8a\xc1\xa9\x17\x90\xf9\x53\xfa\xaa\x45"
		"\x2a\xe5\xc6\x87\x3a\xb7\x5b\x63\x60\x5b\xa6\x63\xf8\xa7\xfe\x59";
	static const uint8_t id[]="\x87\x47\xa6\x00\xee\xa3\xf9\xf2\x24\x75\xdf\x58\xca\x1e\x54\x98";
	static const uint8_t confirm[]="\x01\x00"
		"\xe6\x32\xb0\xce\x42\xc2\x2f\x54\xb2\x66\x0b\x02\xd0\x34\xcc\xb2"
		"\x0f\x93\x24\x65\x28\xf4\x0f\x4f\x7f\xce\x40\xfd\x83\x21\x66\xa7";
	static const uint8_t confirm_zero[]="\x00\x00"
		"\x4a\xf3\x70\xec\x9f\xa0\xb9\x2f\xd6\x5a\x51\xa1\x64\xbd\xb2\xd1"
		"\x9c\x86\x14\x9f\x71\xd6\x01\x44\x88\x08\x12\x18\xec\xbe\xe8\xbd";
	static const uint8_t confirm_max[]="\xff\xff"
		"\x7a\x91\xd7\x80\x0c\x15\x93\x27\xf2\x0f\xe4\xe7\xdb\xa7\x24\xb8"
		"\x2d\x9c\x39\xa4\xcd\x4a\xa3\xf9\xe4\x63\x7f\xc1\xbe\xfb\xcd\x64";
	crypto_sae*s=crypto_sae_create(own,peer,"mekmitasdigoat",14);
	if(!s)return errno?:ENOMEM;
	mbedtls_mpi mask;
	mbedtls_mpi_init(&mask);
	uint8_t output[98],key[32],pmkid[16];size_t length=0;
	int r=mbedtls_mpi_read_binary(&s->random,random,sizeof(random));
	if(!r)r=mbedtls_mpi_read_binary(&mask,masking,sizeof(masking));
	if(!r)r=mbedtls_mpi_add_mpi(&s->scalar,&s->random,&mask);
	if(!r)r=mbedtls_mpi_mod_mpi(&s->scalar,&s->scalar,&s->group.N);
	if(!r)r=sae_write_commit(s,&mask);
	if(!r&&!crypto_equal(s->commit,local,sizeof(local)-1))r=EKEYREJECTED;
	if(!r)r=crypto_sae_process(s,remote,sizeof(remote)-1,output,sizeof(output),&length);
	if(!r&&!crypto_equal(s->kck,kck,32))r=EKEYREJECTED;
	if(!r)r=crypto_sae_confirm(s,confirm_zero,sizeof(confirm_zero)-1,key);
	if(!r&&crypto_sae_confirm(s,confirm_zero,sizeof(confirm_zero)-1,key)!=EALREADY)r=EKEYREJECTED;
	if(!r)r=crypto_sae_confirm(s,confirm,sizeof(confirm)-1,key);
	if(!r)r=crypto_sae_confirm(s,confirm_max,sizeof(confirm_max)-1,key);
	if(!r&&crypto_sae_confirm(s,confirm,sizeof(confirm)-1,key)!=EALREADY)r=EKEYREJECTED;
	if(!r)r=crypto_sae_pmkid(s,pmkid);
	if(!r&&(!crypto_equal(key,pmk,32)||!crypto_equal(pmkid,id,16)))r=EKEYREJECTED;
	mbedtls_mpi_free(&mask);crypto_sae_free(s);
	crypto_memzero(output,sizeof(output));crypto_memzero(key,sizeof(key));
	return r?EKEYREJECTED:0;
}

void crypto_sae_free(crypto_sae*s){
	if(!s)return;
	mbedtls_ecp_group_free(&s->group);mbedtls_ecp_point_free(&s->pwe);
	mbedtls_ecp_point_free(&s->element);mbedtls_ecp_point_free(&s->peer);
	mbedtls_mpi_free(&s->random);mbedtls_mpi_free(&s->scalar);mbedtls_mpi_free(&s->remote);
	crypto_memzero(s,sizeof(*s));free(s);
}
