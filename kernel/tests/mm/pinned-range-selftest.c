/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "pinned-range-test"
#include<kernel/mm/page-range.h>
#include<kernel/mm/pinned-range.h>
#include<kernel/mm/page.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/memory.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<errno.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static mm_page_range_request exact(uintn_t address,size_t pages){
	return (mm_page_range_request){
		.pages=pages,
		.minimum=address,
		.maximum=address+pages*PAGE_SIZE-1,
		.alignment_pages=1,
		.policy=MM_PAGE_RANGE_EXACT,
	};
}

static bool range_owned(uintn_t physical,size_t pages){
	for(size_t i=0;i<pages;i++){
		page*p=phys_to_page(physical+i*PAGE_SIZE);
		if(!p||p->flags!=(PAGE_FLAG_HEAD|PAGE_FLAG_RANGE)||page_ref_read(p)!=1)return false;
	}
	return true;
}

static bool range_free(uintn_t physical,size_t pages){
	for(size_t i=0;i<pages;i++){
		page*p=phys_to_page(physical+i*PAGE_SIZE);
		if(!p||!(p->flags&(PAGE_FLAG_FREE|PAGE_FLAG_FREE_TAIL)))return false;
	}
	return true;
}

static void split_tests(void){
	page*block=alloc_pages(4);
	if(!check(block!=NULL,"obtain a known physical buddy interval"))return;
	uintn_t base=page_to_phys(block);
	mm_page_range_request request=exact(base+3*PAGE_SIZE,7);
	check(!mm_page_range_alloc(&request),"an ordinary kernel allocation cannot be acquired as a free range");
	free_pages(block,4);
	mm_page_range*middle=mm_page_range_alloc(&request),*prefix=NULL,*suffix=NULL,*alias=NULL;
	if(!check(middle&&mm_page_range_phys(middle)==request.minimum&&mm_page_range_pages(middle)==7,
		"claim an unaligned seven-page subrange from a larger buddy block"))goto done;
	check(range_owned(request.minimum,7),"every acquired page has explicit range ownership");
	check(range_free(base,3)&&range_free(base+10*PAGE_SIZE,6),"splitting leaves both unused physical sides free");
	check(!mm_page_range_alloc(&request),"an overlapping range never acquires pages twice");
	request=exact(base,3);
	prefix=mm_page_range_alloc(&request);
	request=exact(base+10*PAGE_SIZE,6);
	suffix=mm_page_range_alloc(&request);
	check(prefix&&suffix,"both split remainders remain available for exact acquisition");
	alias=mm_page_range_ref(middle);
	check(alias==middle,"retain the same immutable ownership token");
	mm_page_range_unref(middle);
	middle=NULL;
	check(range_owned(base+3*PAGE_SIZE,7),"a retained token keeps the middle run allocated");
	mm_page_range_unref(alias);
	alias=NULL;
	check(range_free(base+3*PAGE_SIZE,7),"last reference releases the exact middle run");
	check(range_owned(base,3)&&range_owned(base+10*PAGE_SIZE,6),"middle release preserves adjacent live range tokens");
done:
	mm_page_range_unref(alias);
	mm_page_range_unref(middle);
	mm_page_range_unref(prefix);
	mm_page_range_unref(suffix);
	check(range_free(base,16),"all split pages return to normal buddy ownership");
}

static void policy_tests(void){
	page*block=alloc_pages(4);
	if(!check(block!=NULL,"obtain a bounded address-policy fixture"))return;
	uintn_t base=page_to_phys(block);
	free_pages(block,4);
	mm_page_range_request request={
		.pages=2,
		.minimum=base+PAGE_SIZE,
		.maximum=base+7*PAGE_SIZE-1,
		.alignment_pages=2,
		.policy=MM_PAGE_RANGE_FIRST,
	};
	mm_page_range*range=mm_page_range_alloc(&request);
	check(range&&mm_page_range_phys(range)==base+2*PAGE_SIZE,"first-fit obeys lower bounds and physical page alignment");
	mm_page_range_unref(range);
	request.policy=MM_PAGE_RANGE_LAST;
	range=mm_page_range_alloc(&request);
	check(range&&mm_page_range_phys(range)==base+4*PAGE_SIZE,"last-fit uses the highest aligned run below an inclusive bound");
	mm_page_range_unref(range);
	request=exact(base+PAGE_SIZE,1);
	request.minimum++;
	check(!mm_page_range_alloc(&request)&&errno==EINVAL,"exact acquisition rejects a byte-misaligned physical address");
	request=exact(base,1);
	request.alignment_pages=3;
	check(!mm_page_range_alloc(&request)&&errno==EINVAL,"reject non-power-of-two page alignment");
	request=exact(base,1);
	request.maximum=base;
	check(!mm_page_range_alloc(&request)&&errno==EINVAL,"the inclusive bound must contain every byte of the requested pages");
	request=exact(base,1);
	request.pages=SIZE_MAX;
	check(!mm_page_range_alloc(&request)&&errno==EINVAL,"reject a page count that overflows physical byte length");
	request=exact(base,1);
	request.policy=MM_PAGE_RANGE_POLICY_COUNT;
	check(!mm_page_range_alloc(&request)&&errno==EINVAL,"reject invalid range policy values");
	check(!mm_page_range_alloc(NULL)&&errno==EINVAL,"reject a missing range request");
	check(range_free(base,16),"rejected requests leave the bounded interval available");
}

static void large_pinned_tests(void){
	mm_page_range_request request={
		.pages=(UL(1)<<(MAX_ORDER-1))+3,
		.minimum=PAGE_SIZE,
		.maximum=UINTN_MAX,
		.alignment_pages=1,
		.policy=MM_PAGE_RANGE_FIRST,
	};
	mm_pinned_region*region=mm_pinned_alloc_range(&request);
	mm_struct*parent=NULL,*child=NULL;
	uintn_t physical=region?mm_pinned_phys(region):0;
	size_t size=request.pages*PAGE_SIZE;
	uint64_t first=UINT64_C(0x123456789abcdef0),last=UINT64_C(0xfedcba9876543210),value=0;
	if(!check(region&&mm_pinned_size(region)==size,"pinned backing spans multiple maximum-order buddy blocks with an exact page count"))goto done;
	check(range_owned(physical,request.pages),"a large pinned run owns every page across former buddy boundaries");
	uint8_t*data=mm_pinned_data(region);
	bool zero=true;
	for(size_t offset=0;offset<size;offset+=PAGE_SIZE)if(data[offset])zero=false;
	check(zero,"new range-backed pinned memory is initialized before publication");
	if(!check((parent=mm_new())!=NULL,"create an address space for large pinned mappings"))goto done;
	if(!check(!mm_map_pinned(parent,physical,region,0,size,VM_READ|VM_WRITE),"map the whole large backing with a physical identity view"))goto done;
	check(!mm_copy_to_user(parent,physical,&first,sizeof(first))&&
		!mm_copy_to_user(parent,physical+size-sizeof(last),&last,sizeof(last)),"write both ends of the same contiguous identity allocation");
	child=mm_clone(parent);
	if(!check(child!=NULL,"clone a range-backed pinned VMA without changing physical addresses"))goto done;
	mm_unref(parent);
	parent=NULL;
	mm_pinned_unref(region);
	region=NULL;
	check(!mm_copy_from_user(child,&value,physical,sizeof(value))&&value==first,"child VMA retains the first page after parent and creator release");
	check(!mm_copy_from_user(child,&value,physical+size-sizeof(value),sizeof(value))&&value==last,
		"child VMA retains the final page beyond the normal buddy allocation ceiling");
done:
	mm_unref(child);
	mm_unref(parent);
	mm_pinned_unref(region);
	if(physical)check(range_free(physical,request.pages),"last pinned/VMA reference returns the entire large allocation to the buddy allocator");
}

static int pinned_range_selftest(void){
	passed=failed=0;
	split_tests();
	policy_tests();
	large_pinned_tests();
	log_info("pinned range self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(pinned_range,"pinned-range","arbitrary contiguous physical ownership",pinned_range_selftest,SELFTEST_DEFAULT);
