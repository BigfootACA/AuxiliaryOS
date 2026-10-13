/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "memtest-private.h"

/*
 * Physically contiguous memory, straight from the buddy allocator. A request
 * larger than the largest block is served in chunks, and a chunk that cannot
 * be allocated is retried one order smaller, so asking for more memory than
 * is free degrades instead of failing.
 */
bool memtest_pages(size_t len,memtest_report*report){
	bool ok=true;
	size_t done=0;
	unsigned order;
	if(unlikely(len<PAGE_SIZE))len=PAGE_SIZE;
	while(done<len){
		page*p=NULL;
		size_t want=len-done,chunk;
		// the largest order that fits in what is left, capped by the buddy
		for(order=0;order+1<MAX_ORDER;order++)
			if(((size_t)PAGE_SIZE<<(order+1))>want)break;
		for(;;){
			if((p=alloc_pages(order)))break;
			if(order==0)break;
			order--;
		}
		if(unlikely(!p)){
			log_warn(
				"out of pages after %"FMT_S" of %"FMT_S" bytes",
				done,len
			);
			break;
		}
		chunk=(size_t)PAGE_SIZE<<order;
		if(!memtest_region(page_to_virt(p),chunk,report))ok=false;
		free_pages(p,order);
		done+=chunk;
	}
	/*
	 * No free page accounting here on purpose: the logger allocates, and
	 * these tests log, so a page that moved is not evidence of a leak.
	 * mm_self_test() proves the buddy allocator conserves pages with no
	 * logging in the way.
	 */
	if(unlikely(done<len)){
		if(report){
			report->tests_run++;
			report->tests_failed++;
		}
		return false;
	}
	if(report)report->tests_run++;
	return ok;
}

/*
 * The same patterns over a vmalloc region. Consecutive virtual pages here are
 * backed by pages the buddy allocator picked independently, so a pattern that
 * walks across a page boundary is crossing into unrelated physical memory:
 * that is what makes this worth running in addition to memtest_pages().
 */
bool memtest_vmalloc(size_t len,memtest_report*report){
	void*p;
	bool ok;
	size_t before,after;
	if(unlikely(len<PAGE_SIZE))len=PAGE_SIZE;
	/*
	 * Compare populated bytes rather than free pages: mapping a fresh
	 * range also allocates the page tables that describe it, and those
	 * legitimately stay cached after the data pages have gone back.
	 */
	before=vmalloc_populated();
	if(unlikely(!(p=vmalloc(len)))){
		log_warn("cannot reserve %"FMT_S" bytes of vmalloc space",len);
		if(report){
			report->tests_run++;
			report->tests_failed++;
		}
		return false;
	}
	ok=memtest_region(p,len,report);
	vfree(p);
	after=vmalloc_populated();
	// every page the faults populated has to come back
	if(unlikely(after!=before)){
		log_error(
			"the vmalloc test leaked %"FMT_S" bytes",
			after-before
		);
		if(report){
			report->tests_run++;
			report->tests_failed++;
		}
		ok=false;
	}else if(report)report->tests_run++;
	return ok;
}

/*
 * Slab objects are small and share a page with their neighbours, so the
 * interesting question is not whether one object holds a pattern but whether
 * writing it disturbs the object next to it. Fill a whole batch, then read
 * the whole batch back.
 */
bool memtest_slab(memtest_report*report){
	static const size_t sizes[]={16,32,64,128,256,512,1024,2048};
	void*obj[32];
	size_t i,j,s,n=ARRAYLEN(obj);
	size_t errors=0;
	bool ok=true;
	for(s=0;s<ARRAYLEN(sizes);s++){
		size_t size=sizes[s];
		memzero(obj,sizeof(obj));
		for(i=0;i<n;i++){
			if(!(obj[i]=mm_mem_alloc(size))){
				// running out here is a result, not a crash
				n=i;
				break;
			}
			memset(obj[i],(int)(i+1),size);
		}
		for(i=0;i<n;i++)for(j=0;j<size;j++)
			if(unlikely(((unsigned char*)obj[i])[j]!=(unsigned char)(i+1)))
				errors++;
		for(i=0;i<n;i++)if(obj[i])mm_mem_free(obj[i]);
		n=ARRAYLEN(obj);
	}
	if(report){
		report->tests_run++;
		report->errors+=errors;
		if(errors)report->tests_failed++;
	}
	if(unlikely(errors)){
		log_error("slab objects overlap: %"FMT_S" bad bytes",errors);
		ok=false;
	}else log_debug("slab size classes: ok");
	return ok;
}
