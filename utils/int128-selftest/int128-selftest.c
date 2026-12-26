/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Host 64-bit randomized differential selftest comparing every software
 * 128-bit helper in include/int128.h against native __uint128_t / __int128.
 */
#include<inttypes.h>
#include<limits.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<int128.h>

#if !defined(__SIZEOF_INT128__)
#error "int128-selftest must be compiled on a 64-bit host with __int128"
#endif

static uint64_t prng_state=UINT64_C(0x9e3779b97f4a7c15);

static uint64_t next_u64(void){
	uint64_t x=prng_state;
	x^=x<<13;
	x^=x>>7;
	x^=x<<17;
	prng_state=x;
	return x;
}

static aux_u128_t to_native(aux_u128_soft_t s){
	return ((aux_u128_t)s.hi<<64)|(aux_u128_t)s.lo;
}

static aux_u128_soft_t from_native(aux_u128_t v){
	aux_u128_soft_t s={(uint64_t)v,(uint64_t)(v>>64)};
	return s;
}

static void fail(const char*msg,uint64_t a,uint64_t b,uint64_t c){
	fprintf(stderr,"FAIL: %s (a=0x%016"PRIx64" b=0x%016"PRIx64" c=0x%016"PRIx64")\n",
		msg,a,b,c);
	exit(1);
}

static void check_unsigned_case(uint64_t a,uint64_t b,uint64_t d){
	aux_u128_soft_t sm=aux_u128_soft_mul64(a,b);
	aux_u128_t nm=aux_u128_mul64(a,b);
	if(to_native(sm)!=nm)fail("mul64 mismatch",a,b,d);

	aux_u128_soft_t sm2=aux_u128_soft_mul64(b,d);
	aux_u128_t nm2=aux_u128_mul64(b,d);
	if(to_native(aux_u128_soft_add(sm,sm2))!=aux_u128_add(nm,nm2))
		fail("add mismatch",a,b,d);

	int sc=aux_u128_soft_cmp(sm,sm2);
	int nc=aux_u128_cmp(nm,nm2);
	if(sc!=nc)fail("cmp mismatch",a,b,d);

	unsigned sh=(unsigned)(d%131U);
	if(to_native(aux_u128_soft_shl(sm,sh))!=aux_u128_shl(nm,sh))
		fail("shl mismatch",a,b,sh);

	uint64_t sq=0,sr=0,nq=0,nr=0;
	bool sok=aux_u128_soft_muldivmod_u64(a,b,d,&sq,&sr);
	bool nok=aux_u128_muldivmod_u64(a,b,d,&nq,&nr);
	if(sok!=nok||(sok&&(sq!=nq||sr!=nr)))
		fail("muldivmod_u64 mismatch",a,b,d);

	uint64_t ssat=aux_u128_soft_muldiv_sat_u64(a,b,d);
	uint64_t nsat=aux_u128_muldiv_sat_u64(a,b,d);
	if(ssat!=nsat)fail("muldiv_sat_u64 mismatch",a,b,d);
}

static void check_signed_case(int64_t a,int64_t b,int64_t d){
	int64_t so=0,no=0;
	bool sok=aux_i128_soft_muldiv_checked_s64(a,b,d,&so);
	bool nok=aux_i128_muldiv_checked_s64(a,b,d,&no);
	if(sok!=nok||(sok&&so!=no))
		fail("muldiv_checked_s64 mismatch",(uint64_t)a,(uint64_t)b,(uint64_t)d);
}

int main(void){
	static const uint64_t u_edges[]={
		0ULL,1ULL,2ULL,3ULL,7ULL,1000ULL,
		0x7fffffffULL,0x80000000ULL,0xffffffffULL,0x100000000ULL,
		0x7fffffffffffffffULL,0x8000000000000000ULL,
		0xfffffffffffffffeULL,0xffffffffffffffffULL,
	};
	static const int64_t s_edges[]={
		0LL,1LL,-1LL,2LL,-2LL,160LL,-160LL,1000LL,-1000LL,
		INT32_MAX,INT32_MIN,
		INT64_MAX,INT64_MAX-1LL,INT64_MIN,INT64_MIN+1LL,
	};
	size_t un=sizeof(u_edges)/sizeof(u_edges[0]);
	size_t sn=sizeof(s_edges)/sizeof(s_edges[0]);

	for(size_t i=0;i<un;i++)
		for(size_t j=0;j<un;j++)
			for(size_t k=0;k<un;k++)
				check_unsigned_case(u_edges[i],u_edges[j],u_edges[k]);

	for(size_t i=0;i<sn;i++)
		for(size_t j=0;j<sn;j++)
			for(size_t k=0;k<sn;k++)
				check_signed_case(s_edges[i],s_edges[j],s_edges[k]);

	/* Exhaustive shift counts on tricky bit patterns */
	aux_u128_t sample=((aux_u128_t)UINT64_C(0x80000001deadbeef)<<64)|
		UINT64_C(0xcafebabe00000001);
	for(unsigned sh=0;sh<=132U;sh++){
		if(to_native(aux_u128_soft_shl(from_native(sample),sh))!=
			aux_u128_shl(sample,sh))
			fail("exhaustive shl mismatch",(uint64_t)(sample>>64),(uint64_t)sample,sh);
	}

	/* 200,000 randomized differential cases (full range + biased small/high divisors) */
	for(unsigned iter=0;iter<200000U;iter++){
		uint64_t a=next_u64(),b=next_u64(),d=next_u64();
		if((iter&3U)==1U)d=(d&0xffffULL)+1ULL;
		else if((iter&3U)==2U)d|=UINT64_C(1)<<63;
		else if((iter&3U)==3U)a&=0xffffffffULL,b&=0xffffffffULL;
		check_unsigned_case(a,b,d);
		check_signed_case((int64_t)a,(int64_t)b,(int64_t)d);
	}

	printf("int128-selftest: PASS (%zu unsigned edge + %zu signed edge + 200000 randomized pairs)\n",
		un*un*un,sn*sn*sn);
	return 0;
}
