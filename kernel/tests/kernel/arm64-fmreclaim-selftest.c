/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "fmreclaim-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/tlb.h>
#include<kernel/mm/unusable.h>
#include<kernel/tests/selftest.h>
#include"../../arch/arm64/cpu/fmreclaim-internal.h"

#define FAKE_BASE UINT64_C(0x90000000)
#define FAKE_PAGES 32U
#define WORDS (PAGE_SIZE/sizeof(uint64_t))

/* Memory behind the window: mapping copies it in, unmapping writes it back. */
static uint64_t*fake_memory;
static uint8_t*fake_window;
static uint64_t fake_mapped;
static unsigned fake_maps,fake_fail_map;
static enum{PAGE_FINE,PAGE_LENT,PAGE_READ_ONLY,PAGE_ODD}fake_page[FAKE_PAGES];
static bool fake_odd;
static unsigned passed,failed;

static void check(bool ok,const char*what){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",what);
}

static int fake_map(void*window,uint64_t phys,size_t len,bool device){
	(void)device;
	fake_maps++;
	if(fake_fail_map&&fake_maps==fake_fail_map)return ENOMEM;
	fake_mapped=phys;
	memcpy(window,(uint8_t*)fake_memory+(phys-FAKE_BASE),len);
	return 0;
}

static void fake_unmap(void*window,size_t len){
	memcpy((uint8_t*)fake_memory+(fake_mapped-FAKE_BASE),window,len);
}

static unsigned fake_index(const volatile uint64_t*addr){
	return (unsigned)((fake_mapped-FAKE_BASE+((uintptr_t)addr-(uintptr_t)fake_window))/PAGE_SIZE);
}

static int fake_read(const volatile uint64_t*addr,uint64_t*out){
	unsigned page=fake_index(addr);
	fake_odd=fake_page[page]==PAGE_ODD;
	if(fake_page[page]==PAGE_LENT||fake_odd)return 1;
	*out=*addr;
	return 0;
}

static int fake_write(volatile uint64_t*addr,uint64_t value){
	if(fake_page[fake_index(addr)]==PAGE_READ_ONLY)return 1;
	*addr=value;
	return 0;
}

static bool fake_expected(const volatile uint64_t*addr){
	(void)addr;
	return !fake_odd;
}

static void fake_clean(void*window,size_t len){
	(void)window;(void)len;
}

static const fmr_ops fake_ops={
	.map=fake_map,.unmap=fake_unmap,.read=fake_read,.write=fake_write,
	.expected_abort=fake_expected,.clean_invalidate=fake_clean,
};

static void put32(uint8_t*p,uint32_t v){
	p[0]=(uint8_t)(v>>24),p[1]=(uint8_t)(v>>16),p[2]=(uint8_t)(v>>8),p[3]=(uint8_t)v;
}

static void put64(uint8_t*p,uint64_t v){
	put32(p,(uint32_t)(v>>32)),put32(p+4,(uint32_t)v);
}

/* A list of count entries at base and len each; gives its length. */
static int make_list(uint8_t*list,uint32_t version,uint32_t count,uint64_t base,uint64_t len){
	put32(list,version),put32(list+4,count);
	for(uint32_t i=0;i<count;i++)put64(list+8+i*16,base+i*2U*PAGE_SIZE),put64(list+16+i*16,len);
	return (int)(8+count*16);
}

static void lists(void){
	uint8_t list[8+2*16];
	uint32_t count=7;
	int len;
	check(fmr_shared_check(NULL,0,&count)==ENOENT,"no list says nothing about shared memory");
	len=make_list(list,FMR_SHARED_VERSION,0,0,0);
	check(!fmr_shared_check(list,len,&count)&&!count,"an empty list says there is none");
	len=make_list(list,FMR_SHARED_VERSION+1,1,FAKE_BASE,PAGE_SIZE);
	check(fmr_shared_check(list,len,&count)==ENOENT,"a list of an unknown version is no list");
	len=make_list(list,FMR_SHARED_VERSION,2,FAKE_BASE,PAGE_SIZE);
	check(fmr_shared_check(list,7,&count)==EBADMSG&&fmr_shared_check(list,len-1,&count)==EBADMSG,
		"a list shorter than it says is damaged");
	check(!fmr_shared_check(list,len+64,&count)&&count==2,"room after the entries is allowed");
	put64(list+8+16,FAKE_BASE+PAGE_SIZE-1);
	check(fmr_shared_check(list,len,&count)==EBADMSG,"two entries that overlap make the list damaged");
	put64(list+8+16,FAKE_BASE+PAGE_SIZE);
	check(!fmr_shared_check(list,len,&count),"two that only touch do not");
	put64(list+8+16,FAKE_BASE),put64(list+16,0),put64(list+16+16,0);
	check(fmr_shared_check(list,len,&count)==EBADMSG,"nor may an address without a length come twice");
	make_list(list,FMR_SHARED_VERSION,1,UINT64_MAX-1,PAGE_SIZE);
	check(fmr_shared_check(list,len,&count)==EBADMSG,"an entry past the address space is damaged");
	make_list(list,FMR_SHARED_VERSION,1,FAKE_BASE+PAGE_SIZE+8,0);
	check(!fmr_shared_hit(list,1,FAKE_BASE,PAGE_SIZE)&&fmr_shared_hit(list,1,FAKE_BASE,2*PAGE_SIZE)&&
		!fmr_shared_hit(list,1,FAKE_BASE+2*PAGE_SIZE,PAGE_SIZE),"an address without a length hits the page it lies in");
	make_list(list,FMR_SHARED_VERSION,1,FAKE_BASE+PAGE_SIZE,3*PAGE_SIZE);
	check(!fmr_shared_hit(list,1,FAKE_BASE,PAGE_SIZE)&&fmr_shared_hit(list,1,FAKE_BASE+3*PAGE_SIZE,PAGE_SIZE)&&
		!fmr_shared_hit(list,1,FAKE_BASE+4*PAGE_SIZE,PAGE_SIZE),"an entry hits each page it covers and no other");
}

static void fresh(fmr_run*run,fmr_hole*holes,size_t count){
	*run=(fmr_run){.ops=&fake_ops,.window=fake_window,.holes=holes,.count=count};
	for(size_t i=0;i<FAKE_PAGES*WORDS;i++)fake_memory[i]=~(uint64_t)i;
	memzero(fake_page,sizeof(fake_page));
	fake_maps=fake_fail_map=0;
}

static bool is_pattern(unsigned page){
	for(size_t i=0;i<WORDS;i++)
		if(fake_memory[page*WORDS+i]!=fmr_pattern(FAKE_BASE+(uint64_t)page*PAGE_SIZE+i*8U))return false;
	return true;
}

static bool is_untouched(unsigned page){
	for(size_t i=0;i<WORDS;i++)
		if(fake_memory[page*WORDS+i]!=~(uint64_t)(page*WORDS+i))return false;
	return true;
}

#define HOLE(_page,_pages) {.base=FAKE_BASE+(_page)*PAGE_SIZE,.pages=(_pages),.state=FMR_UNTRIED}

static void outcomes(void){
	fmr_hole holes[]={HOLE(0,3),HOLE(4,2),HOLE(7,1),HOLE(9,4),HOLE(14,1)};
	uint8_t list[24];
	fmr_run run;
	fresh(&run,holes,ARRAY_SIZE(holes));
	fake_page[5]=PAGE_LENT,fake_page[7]=PAGE_READ_ONLY;
	make_list(list,FMR_SHARED_VERSION,1,FAKE_BASE+11*PAGE_SIZE+64,0);
	fmr_try(&run,list,1);
	check(!run.stopped&&holes[0].state==FMR_HELD&&is_pattern(0)&&is_pattern(1)&&is_pattern(2),
		"an accessible hole is held, with the pattern in every page");
	check(holes[1].state==FMR_LENT&&is_untouched(4)&&is_untouched(5),
		"one lent page keeps its whole hole out, and nothing in it changes");
	check(holes[2].state==FMR_READ_ONLY&&is_untouched(7),"a page we may only read is kept out");
	check(holes[3].state==FMR_SHARED&&is_untouched(9)&&is_untouched(11),"a listed hole is kept out whole");
	check(holes[4].state==FMR_HELD&&is_pattern(14)&&is_untouched(3)&&is_untouched(8)&&is_untouched(15),
		"the holes after it are tried, the pages between them left alone");
	check(!fmr_verify(&run)&&!run.changed,"an unchanged pattern is no change");
	fake_memory[1*WORDS+5]=0x1234,fake_memory[1*WORDS+9]=0x5678;
	check(fmr_verify(&run)==1&&run.changed==1&&holes[0].state==FMR_WRITTEN&&
		run.changes[0].phys==FAKE_BASE+PAGE_SIZE+5*8&&run.changes[0].value==0x1234,
		"a page someone wrote is found once, with its address and value");
	check(!fmr_verify(&run)&&run.changed==1&&holes[4].state==FMR_HELD,"and its hole stays out for good");
}

static void stops(void){
	fmr_hole holes[]={HOLE(0,1),HOLE(2,2),HOLE(5,1)};
	uint8_t list[8];
	fmr_run run;
	make_list(list,FMR_SHARED_VERSION,0,0,0);
	fresh(&run,holes,ARRAY_SIZE(holes));
	fake_page[3]=PAGE_ODD;
	fmr_try(&run,list,0);
	check(run.stopped&&holes[0].state==FMR_HELD&&holes[1].state==FMR_UNTRIED&&holes[2].state==FMR_UNTRIED&&
		is_untouched(2)&&is_untouched(3)&&is_untouched(5),"an abort of any other kind ends the run");
	for(size_t i=0;i<ARRAY_SIZE(holes);i++)holes[i].state=FMR_UNTRIED;
	fresh(&run,holes,ARRAY_SIZE(holes));
	fake_fail_map=2;	/* the first hole's pattern */
	fmr_try(&run,list,0);
	check(run.stopped&&holes[0].state==FMR_UNTRIED&&is_untouched(0),"a hole without its pattern is not held");
}

/* On a handover: the holes of this boot, and the run fmreclaim=1 made. */
static void handover(void){
	memory_map_flags flags={.num=MEM_FLAG_RW};
	fmr_run*run=fmr_measure_now();
	size_t count,held=0,shared=0,other=0;
	volatile uint64_t*page;
	fmr_hole*holes;
	bool marked=true;
	page=vmalloc(PAGE_SIZE);
	check(page!=NULL,"reserve a window");
	if(!page)return;
	check(mm_map_marked((uintn_t)page,mm_virt_to_phys((uintn_t)fake_memory)&~(uintn_t)(PAGE_SIZE-1),PAGE_SIZE,MEM_MMIO,flags),
		"a page of ours is never mapped as one the old system marked");
	if(!mm_unusable_active())goto out;
	count=fmr_find(fdt_address,NULL,0);
	holes=vmalloc(MAX(count,(size_t)1)*sizeof(*holes));
	check(count&&holes,"a handover has small holes");
	if(!count||!holes)goto out;
	count=MIN(count,fmr_find(fdt_address,holes,count));
	for(size_t i=0;i<count;i++)
		for(unsigned p=0;p<holes[i].pages;p++)marked&=mm_range_marked(holes[i].base+p*PAGE_SIZE,PAGE_SIZE);
	check(marked,"every page of a hole is one the old system marked");
	vfree(holes);
	check(run!=NULL,"fmreclaim=1 left its result");
	if(!run)goto out;
	for(size_t i=0;i<run->count;i++){
		held+=run->holes[i].state==FMR_HELD;
		shared+=run->holes[i].state==FMR_SHARED;
		other+=run->holes[i].state!=FMR_HELD&&run->holes[i].state!=FMR_SHARED;
	}
	check(!run->stopped&&held&&shared==1&&!other,"every hole but the listed one is accessible");
	check(!fmr_verify(run),"nobody wrote to them since");
	for(size_t i=0;i<run->count;i++){
		if(run->holes[i].state!=FMR_HELD)continue;
		flags.num|=MEM_FLAG_UNCACHED;
		check(!mm_map_marked((uintn_t)page,run->holes[i].base,PAGE_SIZE,MEM_RESERVED,flags),"map one held page");
		page[3]=0;
		mm_unmap_virt((uintn_t)page,PAGE_SIZE);
		arch_flush_tlb_all();
		check(fmr_verify(run)==1&&run->holes[i].state==FMR_WRITTEN,"a write to a held page is found");
		break;
	}
	check(mm_range_marked(run->holes[0].base,PAGE_SIZE),"measuring takes no page back");
out:
	vfree((void*)page);
}

static int fmreclaim_selftest(void){
	passed=failed=0;
	fake_memory=vmalloc(FAKE_PAGES*PAGE_SIZE);
	fake_window=vmalloc(FMR_HOLE_PAGES*PAGE_SIZE);
	if(!fake_memory||!fake_window)return ENOMEM;
	lists();
	outcomes();
	stops();
	handover();
	vfree(fake_memory),vfree(fake_window);
	log_info("fmreclaim probe: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(fmreclaim,"fmreclaim","small holes a kexec handover leaves",
	fmreclaim_selftest,SELFTEST_DEFAULT);
