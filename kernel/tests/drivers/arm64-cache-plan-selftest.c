/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/mm/cache.h>
#include<kernel/tests/selftest.h>
#include"../../arch/arm64/lib/cache-range.h"

static unsigned passed,failed,calls,completions;
static struct cache_call{
	uintn_t first,end,line;
	unsigned op;
	bool complete;
}trace[8];

static void check(bool good,const char*name){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",name);}
}
static void record(uintn_t first,uintn_t end,uintn_t line,bool complete,unsigned op){
	check(!completions,"range operations precede the final completion");
	if(calls<ARRAY_SIZE(trace))trace[calls]=(struct cache_call){first,end,line,op,complete};
	calls++;
}
static void clean(uintn_t first,uintn_t end,uintn_t line,bool complete){record(first,end,line,complete,0);}
static void invalidate(uintn_t first,uintn_t end,uintn_t line,bool complete){record(first,end,line,complete,1);}
static void flush(uintn_t first,uintn_t end,uintn_t line,bool complete){record(first,end,line,complete,2);}
static void complete(void){
	check(!completions,"batch completion is emitted only once");
	completions++;
}

static int cache_plan_selftest(void){
	passed=failed=0;
	arm64_cache_range_op operations[]={clean,invalidate,flush};
	cache_range ranges[]={{(void*)65U,1},{(void*)63U,66},{(void*)192U,64},
		{(void*)129U,0},{(void*)(UINTPTR_MAX-1U),4},{(void*)(UINTPTR_MAX-127U),1}};
	for(unsigned op=0;op<ARRAY_SIZE(operations);op++)for(uintn_t line=16;line<=128;line*=2){
		calls=completions=0;
		arm64_cache_batch(ranges,ARRAY_SIZE(ranges),line,operations[op],complete);
		unsigned expected=line<=64?4U:3U;
		check(calls==expected&&completions==1,"every nonempty batch has one final completion");
		check(trace[0].first==(65U&~(line-1U))&&trace[0].end==round_up(66U,line)&&
			trace[1].first==(63U&~(line-1U))&&trace[1].end==round_up(129U,line)&&
			trace[2].first==(192U&~(line-1U))&&trace[2].end==256U,
			"unaligned and partial extents cover exactly their boundary lines");
		check(calls!=4U||(trace[3].first==UINTPTR_MAX-127U&&
			trace[3].end==UINTPTR_MAX-127U+line),"only representable rounded ends reach the operation");
		bool deferred=true;
		for(unsigned i=0;i<calls;i++)if(trace[i].op!=op||trace[i].line!=line||trace[i].complete)deferred=false;
		check(deferred,"clean, invalidate and flush all defer per-range completion");
		calls=completions=0;
		arm64_cache_batch(NULL,0,line,operations[op],complete);
		check(!calls&&completions==1,"empty batches still complete once");
		calls=completions=0;
		arm64_cache_batch(ranges+3,2,line,operations[op],complete);
		check(!calls&&completions==1,"zero-length and wrapped ranges are skipped and complete once");
	}
	uint8_t buffer[512] __attribute__((aligned(128)));
	memset(buffer,0xa5,sizeof(buffer));
	cache_range owned[]={{buffer+1,1},{buffer+63,66},{buffer+256,64},
		{buffer+400,0},{(void*)(UINTPTR_MAX-1U),4},{(void*)(UINTPTR_MAX-1U),1}};
	cache_wb_ranges(owned,ARRAY_SIZE(owned));
	cache_wb_inv_ranges(owned,ARRAY_SIZE(owned));
	cache_inv_ranges(owned,ARRAY_SIZE(owned));
	cache_wb_ranges(NULL,0);cache_wb_inv_ranges(NULL,0);cache_inv_ranges(NULL,0);
	bool intact=true;
	for(size_t i=0;i<sizeof(buffer);i++)if(buffer[i]!=0xa5)intact=false;
	check(intact,"ordinary EL1 executes all batch APIs and preserves owned memory");
	log_info("ARM64 cache batch planner self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(arm64_cache_plan,"arm64-cache-plan","ARM64 cache batch planner",cache_plan_selftest,SELFTEST_DEFAULT);
