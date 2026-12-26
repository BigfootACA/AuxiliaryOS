/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Portable 128-bit integer helpers shared between kernel and userspace.
 *
 * On 64-bit targets with native __int128 (__SIZEOF_INT128__), every public
 * aux_* helper compiles inline to native 128-bit arithmetic with zero overhead.
 * On 32-bit targets without __int128, they dispatch to exact 64-bit software
 * arithmetic (the *_soft_* helpers, also exposed unconditionally for testing).
 */
#ifndef _INT128_H
#define _INT128_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef struct aux_u128_soft{
	uint64_t lo;
	uint64_t hi;
}aux_u128_soft_t;

static inline aux_u128_soft_t aux_u128_soft_from_u64(uint64_t value){
	aux_u128_soft_t r={value,0};
	return r;
}

static inline aux_u128_soft_t aux_u128_soft_mul64(uint64_t a,uint64_t b){
	uint32_t a0=(uint32_t)a,a1=(uint32_t)(a>>32);
	uint32_t b0=(uint32_t)b,b1=(uint32_t)(b>>32);
	uint64_t p00=(uint64_t)a0*b0;
	uint64_t p01=(uint64_t)a0*b1;
	uint64_t p10=(uint64_t)a1*b0;
	uint64_t p11=(uint64_t)a1*b1;
	uint64_t mid=(p00>>32)+(uint32_t)p01+(uint32_t)p10;
	aux_u128_soft_t r={
		(p00&UINT32_MAX)|(mid<<32),
		p11+(p01>>32)+(p10>>32)+(mid>>32),
	};
	return r;
}

static inline aux_u128_soft_t aux_u128_soft_add(
	aux_u128_soft_t a,aux_u128_soft_t b
){
	uint64_t lo=a.lo+b.lo;
	aux_u128_soft_t r={lo,a.hi+b.hi+(lo<a.lo?1ULL:0ULL)};
	return r;
}

static inline aux_u128_soft_t aux_u128_soft_shl(
	aux_u128_soft_t a,unsigned shift
){
	aux_u128_soft_t r={0,0};
	if(!shift)return a;
	if(shift>=128U)return r;
	if(shift>=64U){
		r.hi=a.lo<<(shift-64U);
		return r;
	}
	r.lo=a.lo<<shift;
	r.hi=(a.hi<<shift)|(a.lo>>(64U-shift));
	return r;
}

static inline int aux_u128_soft_cmp(aux_u128_soft_t a,aux_u128_soft_t b){
	if(a.hi!=b.hi)return a.hi<b.hi?-1:1;
	if(a.lo!=b.lo)return a.lo<b.lo?-1:1;
	return 0;
}

/*
 * Exact 128-by-64 unsigned division. Returns false if den == 0 or the
 * quotient exceeds UINT64_MAX (i.e. num.hi >= den).
 */
static inline bool aux_u128_soft_divmod_u64(
	aux_u128_soft_t num,uint64_t den,uint64_t*quot,uint64_t*rem
){
	uint64_t q=0,r=num.hi,lo=num.lo;
	if(!den||num.hi>=den)return false;
	for(unsigned i=0;i<64U;i++){
		uint64_t carry=r>>63;
		r=(r<<1)|(lo>>63);
		lo<<=1;
		q<<=1;
		if(carry||r>=den){
			r-=den;
			q|=1ULL;
		}
	}
	if(quot)*quot=q;
	if(rem)*rem=r;
	return true;
}

static inline bool aux_u128_soft_muldivmod_u64(
	uint64_t a,uint64_t b,uint64_t den,uint64_t*quot,uint64_t*rem
){
	return aux_u128_soft_divmod_u64(aux_u128_soft_mul64(a,b),den,quot,rem);
}

static inline uint64_t aux_u128_soft_muldiv_sat_u64(
	uint64_t a,uint64_t b,uint64_t den
){
	uint64_t q=0;
	if(!den)return 0;
	if(!aux_u128_soft_muldivmod_u64(a,b,den,&q,NULL))return UINT64_MAX;
	return q;
}

/*
 * Exact signed (a * b) / den truncated toward zero. Returns false on den == 0
 * or when the quotient falls outside [INT64_MIN, INT64_MAX].
 */
static inline bool aux_i128_soft_muldiv_checked_s64(
	int64_t a,int64_t b,int64_t den,int64_t*out
){
	bool neg;
	uint64_t ua,ub,ud,q=0;
	const uint64_t min_mag=(uint64_t)INT64_MAX+1ULL;
	if(!den||!out)return false;
	neg=(a<0)^(b<0)^(den<0);
	ua=a<0?(uint64_t)0-(uint64_t)a:(uint64_t)a;
	ub=b<0?(uint64_t)0-(uint64_t)b:(uint64_t)b;
	ud=den<0?(uint64_t)0-(uint64_t)den:(uint64_t)den;
	if(!aux_u128_soft_muldivmod_u64(ua,ub,ud,&q,NULL))return false;
	if(neg){
		if(q>min_mag)return false;
		*out=q==min_mag?INT64_MIN:-(int64_t)q;
	}else{
		if(q>(uint64_t)INT64_MAX)return false;
		*out=(int64_t)q;
	}
	return true;
}

#if defined(__SIZEOF_INT128__)

typedef unsigned __int128 aux_u128_t;

static inline aux_u128_t aux_u128_from_u64(uint64_t value){
	return (aux_u128_t)value;
}

static inline aux_u128_t aux_u128_mul64(uint64_t a,uint64_t b){
	return (aux_u128_t)a*(aux_u128_t)b;
}

static inline aux_u128_t aux_u128_add(aux_u128_t a,aux_u128_t b){
	return a+b;
}

static inline aux_u128_t aux_u128_shl(aux_u128_t a,unsigned shift){
	if(shift>=128U)return 0;
	return a<<shift;
}

static inline int aux_u128_cmp(aux_u128_t a,aux_u128_t b){
	return a<b?-1:(a>b?1:0);
}

static inline bool aux_u128_muldivmod_u64(
	uint64_t a,uint64_t b,uint64_t den,uint64_t*quot,uint64_t*rem
){
	aux_u128_t p,q;
	if(!den)return false;
	p=(aux_u128_t)a*(aux_u128_t)b;
	q=p/den;
	if(q>UINT64_MAX)return false;
	if(quot)*quot=(uint64_t)q;
	if(rem)*rem=(uint64_t)(p%den);
	return true;
}

static inline uint64_t aux_u128_muldiv_sat_u64(
	uint64_t a,uint64_t b,uint64_t den
){
	aux_u128_t q;
	if(!den)return 0;
	q=((aux_u128_t)a*(aux_u128_t)b)/den;
	return q>UINT64_MAX?UINT64_MAX:(uint64_t)q;
}

static inline bool aux_i128_muldiv_checked_s64(
	int64_t a,int64_t b,int64_t den,int64_t*out
){
	__int128 q;
	if(!den||!out)return false;
	q=((__int128)a*(__int128)b)/(__int128)den;
	if(q<INT64_MIN||q>INT64_MAX)return false;
	*out=(int64_t)q;
	return true;
}

#else

typedef aux_u128_soft_t aux_u128_t;

static inline aux_u128_t aux_u128_from_u64(uint64_t value){
	return aux_u128_soft_from_u64(value);
}

static inline aux_u128_t aux_u128_mul64(uint64_t a,uint64_t b){
	return aux_u128_soft_mul64(a,b);
}

static inline aux_u128_t aux_u128_add(aux_u128_t a,aux_u128_t b){
	return aux_u128_soft_add(a,b);
}

static inline aux_u128_t aux_u128_shl(aux_u128_t a,unsigned shift){
	return aux_u128_soft_shl(a,shift);
}

static inline int aux_u128_cmp(aux_u128_t a,aux_u128_t b){
	return aux_u128_soft_cmp(a,b);
}

static inline bool aux_u128_muldivmod_u64(
	uint64_t a,uint64_t b,uint64_t den,uint64_t*quot,uint64_t*rem
){
	return aux_u128_soft_muldivmod_u64(a,b,den,quot,rem);
}

static inline uint64_t aux_u128_muldiv_sat_u64(
	uint64_t a,uint64_t b,uint64_t den
){
	return aux_u128_soft_muldiv_sat_u64(a,b,den);
}

static inline bool aux_i128_muldiv_checked_s64(
	int64_t a,int64_t b,int64_t den,int64_t*out
){
	return aux_i128_soft_muldiv_checked_s64(a,b,den,out);
}

#endif

#ifdef __cplusplus
}
#endif

#endif
