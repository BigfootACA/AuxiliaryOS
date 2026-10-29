/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_ARCH_ARM64_CACHE_POLICY_H
#define KERNEL_ARCH_ARM64_CACHE_POLICY_H

#define CTR_IMINLINE 0xfUL
#define CTR_DMINLINE (0xfUL<<16)
#define CTR_IDC      (1UL<<28)
#define CTR_DIC      (1UL<<29)
#define ICACHE_ALIASING (1UL<<63)

static inline bool arm64_icache_aliasing(uintn_t ctr){
	/* Like Linux, assume every non-PIPT policy can alias. */
	return ((ctr>>14)&3U)!=3U;
}

static inline uintn_t arm64_cache_type_fold(uintn_t sys,uintn_t own){
	uintn_t aliases=(sys&ICACHE_ALIASING)|(arm64_icache_aliasing(own)?ICACHE_ALIASING:0);
	if(!sys)return own|aliases;
	if((own&CTR_IMINLINE)<(sys&CTR_IMINLINE))sys=(sys&~CTR_IMINLINE)|(own&CTR_IMINLINE);
	if((own&CTR_DMINLINE)<(sys&CTR_DMINLINE))sys=(sys&~CTR_DMINLINE)|(own&CTR_DMINLINE);
	return (sys&(own|~(CTR_IDC|CTR_DIC)))|aliases;
}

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
