/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_ARCH_ARM64_CACHE_RANGE_H
#define KERNEL_ARCH_ARM64_CACHE_RANGE_H

static inline bool arm64_cache_range_bounds(const void*addr,size_t len,uintn_t line,uintn_t*first,uintn_t*end){
	uintn_t start=(uintn_t)addr,limit;
	if(!len||len>UINTPTR_MAX-start)return false;
	limit=start+len;
	if(limit&(line-1U)){
		if(limit>UINTPTR_MAX-(line-1U))return false;
		limit=(limit+line-1U)&~(line-1U);
	}
	*first=start&~(line-1U),*end=limit;
	return *first<*end;
}

typedef void(*arm64_cache_range_op)(uintn_t,uintn_t,uintn_t,bool);
static inline void arm64_cache_batch(const cache_range*ranges,size_t count,uintn_t line,
	arm64_cache_range_op apply,void(*complete)(void)){
	for(size_t i=0;i<count;i++){
		uintn_t first,end;
		if(arm64_cache_range_bounds(ranges[i].addr,ranges[i].len,line,&first,&end))
			apply(first,end,line,false);
	}
	complete();
}

#endif
