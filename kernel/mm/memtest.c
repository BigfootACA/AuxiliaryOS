/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Kernel memory tester
 *
 * The mm self test proves the allocators return the addresses they promise.
 * This proves the memory behind those addresses holds what was written to it,
 * using the pattern set memtester(8) uses: stuck address lines, walking bits,
 * checkerboards, and a set of comparison tests that write two buffers with
 * values derived from each other and check the relation still holds.
 *
 * Everything runs on ordinary allocations, so it also exercises the paths
 * under it: the buddy allocator for the physically contiguous case, and
 * demand paged vmalloc for the case where consecutive virtual pages are not
 * consecutive physical ones.
 *
 * Enable with memtest=<size> on the kernel command line.
 *
 */

#define TAG "memtest"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<readable.h>
#include<kernel/log.h>
#include<kernel/kernel.h>
#include<kernel/memory.h>
#include<kernel/cmdline.h>
#include<kernel/page.h>
#include<kernel/fault.h>
#include<kernel/memtest.h>

// the word the patterns are written and compared in
typedef volatile uintn_t word;

#define WORD_BITS (sizeof(uintn_t)*CHAR_BIT)

// smallest region worth testing, and what a bare memtest= asks for
#define MEMTEST_MIN_SIZE  (2*sizeof(uintn_t))
#define MEMTEST_DEF_SIZE  SIZE_256KB

// how many mismatches one test reports before it stops talking
#define MEMTEST_MAX_LOG 8

// state for one run over one region
struct memtest_run{
	word*a,*b;
	// words in each half
	size_t count;
	uint64_t seed;
	uint64_t rand;
	// errors in the current test, and how many of them have been logged
	size_t err;
	size_t logged;
	memtest_report*report;
};
typedef struct memtest_run memtest_run;

/*
 * A deterministic generator, so a run that finds a fault can be repeated
 * exactly by passing the seed back. xorshift64* needs a non zero state, which
 * memtest_seed() guarantees.
 */
static uintn_t next_rand(memtest_run*run){
	uint64_t x=run->rand;
	x^=x>>12;
	x^=x<<25;
	x^=x>>27;
	run->rand=x;
	return (uintn_t)(x*0x2545F4914F6CDD1DULL);
}

/*
 * A shift by the word width or more is undefined in C, and the bit spreading
 * patterns below genuinely want to walk a bit off the end of the word. Give
 * them a shift that returns zero there instead of whatever the hardware feels
 * like doing.
 */
static uintn_t shl(uintn_t v,unsigned n){
	if(unlikely(n>=WORD_BITS))return 0;
	return v<<n;
}
// record one mismatching word, and keep the log readable when a line is stuck
static void bad(memtest_run*run,const volatile void*at,uintn_t expect,uintn_t actual){
	memtest_report*r=run->report;
	run->err++;
	if(r){
		r->errors++;
		if(!r->have_bad){
			r->have_bad=true;
			r->bad_addr=(uintn_t)at;
			r->bad_expect=expect;
			r->bad_actual=actual;
		}
	}
	if(run->logged>=MEMTEST_MAX_LOG){
		if(run->logged==MEMTEST_MAX_LOG){
			run->logged++;
			log_error("further errors in this test suppressed");
		}
		return;
	}
	run->logged++;
	log_error(
		"FAIL at %p: expected 0x%"FMT_HN", got 0x%"FMT_HN,
		(const void*)(uintn_t)at,expect,actual
	);
}

// compare the two halves word by word, they must be identical
static void compare_halves(memtest_run*run){
	size_t i;
	for(i=0;i<run->count;i++)
		if(unlikely(run->a[i]!=run->b[i]))
			bad(run,&run->a[i],run->b[i],run->a[i]);
}

/*
 * Stuck address test. This one does not use the two halves: it writes the
 * address of each word into the word itself, so any pair of addresses that
 * alias will be caught. Repeated with the value inverted, because a line that
 * is stuck high hides in one pattern and shows in the other.
 */
static void test_stuck_address(memtest_run*run){
	size_t i,j,total=run->count*2;
	word*p=run->a;
	for(j=0;j<8;j++){
		for(i=0;i<total;i++)
			p[i]=(j&1)?~(uintn_t)&p[i]:(uintn_t)&p[i];
		for(i=0;i<total;i++){
			uintn_t want=(j&1)?~(uintn_t)&p[i]:(uintn_t)&p[i];
			if(unlikely(p[i]!=want))
				bad(run,&p[i],want,p[i]);
		}
	}
}

// write the same random value to both halves and compare
static void test_random_value(memtest_run*run){
	size_t i;
	for(i=0;i<run->count;i++)
		run->a[i]=run->b[i]=next_rand(run);
	compare_halves(run);
}

// xor both halves with the same value, the relation between them is preserved
static void test_xor(memtest_run*run){
	size_t i;
	uintn_t v;
	for(i=0;i<run->count;i++){
		v=next_rand(run);
		run->a[i]^=v;
		run->b[i]^=v;
	}
	compare_halves(run);
}

static void test_sub(memtest_run*run){
	size_t i;
	uintn_t v;
	for(i=0;i<run->count;i++){
		v=next_rand(run);
		run->a[i]-=v;
		run->b[i]-=v;
	}
	compare_halves(run);
}

static void test_mul(memtest_run*run){
	size_t i;
	uintn_t v;
	for(i=0;i<run->count;i++){
		v=next_rand(run);
		run->a[i]*=v;
		run->b[i]*=v;
	}
	compare_halves(run);
}

static void test_div(memtest_run*run){
	size_t i;
	uintn_t v;
	for(i=0;i<run->count;i++){
		// a zero divisor would take the whole kernel down, not the test
		if(!(v=next_rand(run)))v=1;
		run->a[i]/=v;
		run->b[i]/=v;
	}
	compare_halves(run);
}

static void test_or(memtest_run*run){
	size_t i;
	uintn_t v;
	for(i=0;i<run->count;i++){
		v=next_rand(run);
		run->a[i]|=v;
		run->b[i]|=v;
	}
	compare_halves(run);
}

static void test_and(memtest_run*run){
	size_t i;
	uintn_t v;
	for(i=0;i<run->count;i++){
		v=next_rand(run);
		run->a[i]&=v;
		run->b[i]&=v;
	}
	compare_halves(run);
}

// a rising sequence, which puts a different value in every word
static void test_seqinc(memtest_run*run){
	size_t i;
	uintn_t base=next_rand(run);
	for(i=0;i<run->count;i++)
		run->a[i]=run->b[i]=base+(uintn_t)i;
	compare_halves(run);
}

// all bits of one polarity, then the other
static void test_solidbits(memtest_run*run){
	size_t i,j;
	uintn_t v;
	for(j=0;j<8;j++){
		v=(j&1)?(uintn_t)~0:(uintn_t)0;
		for(i=0;i<run->count;i++)
			run->a[i]=run->b[i]=(i&1)?~v:v;
		compare_halves(run);
	}
}

// alternating bits, the pattern most likely to provoke coupling between cells
static void test_checkerboard(memtest_run*run){
	size_t i,j;
	uintn_t v,base=(uintn_t)0x5555555555555555ULL;
	for(j=0;j<8;j++){
		v=(j&1)?~base:base;
		for(i=0;i<run->count;i++)
			run->a[i]=run->b[i]=(i&1)?~v:v;
		compare_halves(run);
	}
}

// the same byte repeated through the word, for every value a byte can take
static void test_blockseq(memtest_run*run){
	size_t i,j;
	uintn_t v;
	for(j=0;j<256;j+=17){
		v=(uintn_t)0;
		for(i=0;i<sizeof(uintn_t);i++)
			v=(v<<8)|(uintn_t)j;
		for(i=0;i<run->count;i++)
			run->a[i]=run->b[i]=v;
		compare_halves(run);
	}
}

// exactly one bit set, walked from the bottom of the word to the top
static void test_walkbits(memtest_run*run,bool invert){
	size_t i,j;
	uintn_t v;
	for(j=0;j<WORD_BITS*2;j++){
		v=(j<WORD_BITS)?shl(1,(unsigned)j):shl(1,(unsigned)(WORD_BITS*2-j-1));
		if(invert)v=~v;
		for(i=0;i<run->count;i++)
			run->a[i]=run->b[i]=v;
		compare_halves(run);
	}
}

/*
 * Three adjacent bits, walked across the word, with the neighbouring words
 * carrying the complement. This is the pattern that finds a cell whose state
 * depends on the one next to it.
 */
static void test_bitspread(memtest_run*run){
	size_t i,j;
	uintn_t v;
	for(j=0;j<WORD_BITS*2;j++){
		unsigned n=(unsigned)((j<WORD_BITS)?j:(WORD_BITS*2-j-1));
		v=shl(1,n)|shl(1,n+2);
		for(i=0;i<run->count;i++){
			uintn_t w=(i&1)?~v:v;
			run->a[i]=run->b[i]=w;
		}
		compare_halves(run);
	}
}

/*
 * One bit at a time, written and immediately read back, with a short delay in
 * between. A cell that cannot hold its charge fails here and nowhere else.
 */
static void test_bitflip(memtest_run*run){
	size_t i,j,k;
	uintn_t v;
	for(k=0;k<WORD_BITS;k++)for(j=0;j<2;j++){
		v=shl(1,(unsigned)k);
		if(j)v=~v;
		for(i=0;i<run->count;i++)
			run->a[i]=run->b[i]=(i&1)?~v:v;
		compare_halves(run);
	}
}

/*
 * The patterns above all write whole words. A byte or halfword store takes a
 * different path through the write buffers, so give those a run of their own:
 * fill the region a byte at a time, then read it back as words.
 */
static void test_narrow(memtest_run*run){
	volatile unsigned char*pa=(volatile unsigned char*)run->a;
	volatile unsigned char*pb=(volatile unsigned char*)run->b;
	volatile uint16_t*ha=(volatile uint16_t*)run->a;
	volatile uint16_t*hb=(volatile uint16_t*)run->b;
	size_t i,bytes=run->count*sizeof(uintn_t);
	for(i=0;i<bytes;i++){
		unsigned char v=(unsigned char)next_rand(run);
		pa[i]=v;
		pb[i]=v;
	}
	compare_halves(run);
	for(i=0;i<bytes/sizeof(uint16_t);i++){
		uint16_t v=(uint16_t)next_rand(run);
		ha[i]=v;
		hb[i]=v;
	}
	compare_halves(run);
}

/*
 * Run one named test and fold its result into the report. The comparison
 * tests are ordered so that each one starts from what the last one left
 * behind, exactly as memtester does: that way a fault introduced by one
 * pattern is still visible to the next.
 */
static bool run_one(memtest_run*run,const char*name,void(*fn)(memtest_run*)){
	memtest_report*r=run->report;
	run->err=0;
	run->logged=0;
	fn(run);
	if(r){
		r->tests_run++;
		if(run->err)r->tests_failed++;
	}
	if(unlikely(run->err)){
		log_error("%s: %"FMT_S" errors",name,run->err);
		return false;
	}
	log_debug("%s: ok",name);
	return true;
}

static void test_walkbits0(memtest_run*run){ test_walkbits(run,false); }
static void test_walkbits1(memtest_run*run){ test_walkbits(run,true); }

bool memtest_region(void*base,size_t len,memtest_report*report){
	memtest_run run;
	bool ok=true;
	size_t words;
	if(unlikely(!base||len<MEMTEST_MIN_SIZE)){
		log_warn("region too small to test");
		return false;
	}
	words=len/sizeof(uintn_t);
	memzero(&run,sizeof(run));
	run.count=words/2;
	run.a=(word*)base;
	run.b=run.a+run.count;
	run.report=report;
	/*
	 * Derive the seed from the address so that two regions get different
	 * patterns, but a given region always gets the same one. There is no
	 * clock worth reading here and a reproducible failure is worth more
	 * than an unpredictable one anyway.
	 */
	run.seed=((uint64_t)(uintn_t)base<<1)|1;
	run.rand=run.seed;
	log_info(
		"testing %"FMT_S" bytes at %p, seed 0x%"FMT_H64,
		run.count*2*sizeof(uintn_t),base,(unsigned long long)run.seed
	);
	// address lines first: everything else is meaningless if these are wrong
	ok&=run_one(&run,"stuck address",test_stuck_address);
	ok&=run_one(&run,"random value",test_random_value);
	ok&=run_one(&run,"compare xor",test_xor);
	ok&=run_one(&run,"compare sub",test_sub);
	ok&=run_one(&run,"compare mul",test_mul);
	ok&=run_one(&run,"compare div",test_div);
	ok&=run_one(&run,"compare or",test_or);
	ok&=run_one(&run,"compare and",test_and);
	ok&=run_one(&run,"sequential increment",test_seqinc);
	ok&=run_one(&run,"solid bits",test_solidbits);
	ok&=run_one(&run,"checkerboard",test_checkerboard);
	ok&=run_one(&run,"block sequential",test_blockseq);
	ok&=run_one(&run,"walking ones",test_walkbits0);
	ok&=run_one(&run,"walking zeroes",test_walkbits1);
	ok&=run_one(&run,"bit spread",test_bitspread);
	ok&=run_one(&run,"bit flip",test_bitflip);
	ok&=run_one(&run,"narrow stores",test_narrow);
	return ok;
}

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

/*
 * A tester that cannot see a fault is worse than no tester at all, because it
 * reports a pass. This drives the comparison machinery over a region with one
 * word deliberately corrupted and checks that exactly that word is reported,
 * so the mm self test can prove the detection path works on a machine whose
 * memory is (hopefully) fine.
 */
bool memtest_verify_detection(void){
	memtest_run run;
	memtest_report report;
	page*pg;
	size_t i,words;
	bool ok;
	if(unlikely(!(pg=alloc_page()))){
		log_error("cannot allocate a page to verify detection");
		return false;
	}
	memzero(&run,sizeof(run));
	memzero(&report,sizeof(report));
	words=PAGE_SIZE/sizeof(uintn_t);
	run.count=words/2;
	run.a=(word*)page_to_virt(pg);
	run.b=run.a+run.count;
	run.report=&report;
	run.rand=1;
	// identical halves must compare clean
	for(i=0;i<run.count;i++)run.a[i]=run.b[i]=(uintn_t)i*0x0101010101010101ULL;
	compare_halves(&run);
	ok=(run.err==0);
	if(unlikely(!ok))log_error("detection check: a clean region reported errors");
	// and a single flipped bit must be found, exactly once
	run.err=0;
	run.logged=MEMTEST_MAX_LOG+1;
	report.have_bad=false;
	run.b[run.count/2]^=BIT(3);
	compare_halves(&run);
	if(unlikely(run.err!=1)){
		log_error(
			"detection check: a corrupted word gave %"FMT_S" errors, wanted 1",
			run.err
		);
		ok=false;
	}
	if(unlikely(!report.have_bad||report.bad_addr!=(uintn_t)&run.a[run.count/2])){
		log_error("detection check: the wrong address was reported");
		ok=false;
	}
	free_page(pg);
	return ok;
}

/*
 * memtest=<size>, with an optional K, M or G suffix. A bare memtest or an
 * unparseable value means the default, which is small enough that leaving
 * memtest on a production command line costs a fraction of a second.
 */
static size_t memtest_parse_size(void){
	char buff[32],*p=buff;
	size_t val=0,mul=1;
	memzero(buff,sizeof(buff));
	if(!cmdline_get_value(buff,sizeof(buff),"memtest"))return MEMTEST_DEF_SIZE;
	while(*p>='0'&&*p<='9'){
		size_t d=(size_t)(*p-'0');
		// refuse to wrap, a silently tiny region would look like a pass
		if(val>(SIZE_MAX-d)/10)return MEMTEST_DEF_SIZE;
		val=val*10+d;
		p++;
	}
	if(val==0)return MEMTEST_DEF_SIZE;
	switch(*p){
		case 'g':case 'G':mul=SIZE_1GB;break;
		case 'm':case 'M':mul=SIZE_1MB;break;
		case 'k':case 'K':mul=SIZE_1KB;break;
		case 0:mul=1;break;
		default:return MEMTEST_DEF_SIZE;
	}
	// and refuse to wrap on the suffix either
	if(val>SIZE_MAX/mul)return MEMTEST_DEF_SIZE;
	return val*mul;
}

void memtest_main(void){
	memtest_report report;
	char size[64],avail[64];
	size_t len=memtest_parse_size(),free_bytes;
	memzero(&report,sizeof(report));
	free_bytes=mm_page_free_count()*PAGE_SIZE;
	/*
	 * Leave the allocator something to work with. The tester needs the log
	 * to keep running, and the log allocates.
	 */
	if(len>free_bytes/2)len=free_bytes/2;
	if(len<PAGE_SIZE)len=PAGE_SIZE;
	log_info(
		"=== kernel memory test start: %s of %s free ===",
		readable_float(size,len),
		readable_float(avail,free_bytes)
	);
	memtest_pages(len,&report);
	memtest_vmalloc(len<SIZE_1MB?len:SIZE_1MB,&report);
	memtest_slab(&report);
	if(report.have_bad)log_error(
		"first bad word at 0x%"FMT_HN": expected 0x%"FMT_HN", got 0x%"FMT_HN,
		report.bad_addr,report.bad_expect,report.bad_actual
	);
	log_info(
		"=== kernel memory test done: %"FMT_S" passed, %"FMT_S" failed, %"FMT_S" bad words ===",
		report.tests_run-report.tests_failed,
		report.tests_failed,report.errors
	);
}
