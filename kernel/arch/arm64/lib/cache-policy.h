/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_ARCH_ARM64_CACHE_POLICY_H
#define KERNEL_ARCH_ARM64_CACHE_POLICY_H

#define CTR_IMINLINE 0xfUL
#define CTR_DMINLINE (0xfUL<<16)
#define CTR_IDC      (1UL<<28)
#define CTR_DIC      (1UL<<29)
#define CTR_L1IP      (3UL<<14)
#define CTR_L1IP_VIPT (2UL<<14)
#define CTR_ERG_SHIFT 20
#define CTR_CWG_SHIFT 24
#define DCZID_DZP     (1UL<<4)

/* Software bits above the 32 of CTR_EL0 that programs are given. */
#define CACHE_ZVA_SHIFT 48
#define CACHE_ZVA_BLOCK (0xfUL<<CACHE_ZVA_SHIFT)
#define CACHE_ZVA_OFF   (1UL<<52)
#define CACHE_PUBLISHED (1UL<<62)
#define ICACHE_ALIASING (1UL<<63)

static inline bool arm64_icache_aliasing(uintn_t ctr){
	/* Like Linux, assume every non-PIPT policy can alias. */
	return ((ctr>>14)&3U)!=3U;
}

static inline uintn_t arm64_cache_type_own(uintn_t ctr,uintn_t dczid){
	return (uint32_t)ctr|(dczid&DCZID_DZP?CACHE_ZVA_OFF:(dczid&0xfUL)<<CACHE_ZVA_SHIFT);
}

/* The larger is safe for both, and zero, which says nothing, for all. */
static inline uintn_t arm64_cache_granule_fold(uintn_t sys,uintn_t own,unsigned shift){
	uintn_t mask=0xfUL<<shift;
	if(!(sys&mask)||!(own&mask))return sys&~mask;
	return (own&mask)>(sys&mask)?(sys&~mask)|(own&mask):sys;
}

static inline uintn_t arm64_cache_type_fold(uintn_t sys,uintn_t own){
	uintn_t aliases=(sys&ICACHE_ALIASING)|(arm64_icache_aliasing(own)?ICACHE_ALIASING:0);
	if(!sys)return own|aliases;
	if((own&CTR_IMINLINE)<(sys&CTR_IMINLINE))sys=(sys&~CTR_IMINLINE)|(own&CTR_IMINLINE);
	if((own&CTR_DMINLINE)<(sys&CTR_DMINLINE))sys=(sys&~CTR_DMINLINE)|(own&CTR_DMINLINE);
	sys=arm64_cache_granule_fold(sys,own,CTR_ERG_SHIFT);
	sys=arm64_cache_granule_fold(sys,own,CTR_CWG_SHIFT);
	if((sys^own)&CTR_L1IP)sys=(sys&~CTR_L1IP)|CTR_L1IP_VIPT;
	/* A program that moves between blocks of two sizes clears too much or too little. */
	if((sys^own)&(CACHE_ZVA_BLOCK|CACHE_ZVA_OFF))sys|=CACHE_ZVA_OFF;
	return (sys&(own|~(CTR_IDC|CTR_DIC)))|aliases;
}

/* Programs keep what they read: a CPU that would weaken it cannot join any more. */
static inline bool arm64_cache_type_joins(uintn_t sys,uintn_t own){
	return !(sys&CACHE_PUBLISHED)||arm64_cache_type_fold(sys,own)==sys;
}

/* CTR_EL0 is read from a CPU only while it has the value of the system. */
static inline bool arm64_cache_type_direct(uintn_t sys,uintn_t own){return (uint32_t)sys==(uint32_t)own;}

typedef enum arm64_icache_op{
	ARM64_ICACHE_NONE,ARM64_ICACHE_VA,ARM64_ICACHE_ALL,
}arm64_icache_op;

static inline arm64_icache_op arm64_icache_invalidation(uintn_t type){
	if(type&ICACHE_ALIASING)return ARM64_ICACHE_ALL;
	return type&CTR_DIC?ARM64_ICACHE_NONE:ARM64_ICACHE_VA;
}

static inline uint64_t arm64_icache_way_size(uint64_t ccsidr,bool wide){
	uint64_t sets=wide?((ccsidr>>32)&0xffffffU):((ccsidr>>13)&0x7fffU);
	return (sets+1U)*(16ULL<<(ccsidr&7U));
}

#endif
