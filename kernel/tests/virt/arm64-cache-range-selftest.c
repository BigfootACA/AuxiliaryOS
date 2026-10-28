/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "cache-range-test"
#include<arch/arm64/native-virt.h>
#include<arch/arm64/hyp.h>
#include<kernel/core/log.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/cache.h>
#include<kernel/tests/selftest.h>
#include<errno.h>
#include<string.h>
#include"arm64-cache-range-contract.h"
#include"../../arch/arm64/lib/cache-range.h"

#define CACHE_RANGE_RAM UINT64_C(0x10000000)
#define CACHE_RANGE_ORDER 9U
#define CACHE_RANGE_SIZE ((size_t)PAGE_SIZE<<CACHE_RANGE_ORDER)
#define CACHE_RANGE_DATA (CACHE_RANGE_RAM+16*PAGE_SIZE)
#define CACHE_RANGE_SCTLR UINT64_C(0x30d01805)
#define CACHE_RANGE_PAGE UINT64_C(0x703)
#define CACHE_RANGE_PAGE_USER (UINT64_C(1)<<6)
#define CACHE_RANGE_PAGE_RO (UINT64_C(1)<<7)
#define CACHE_RANGE_PAGE_UXN (UINT64_C(1)<<54)
#define CACHE_RANGE_SENTINEL UINT64_C(0x1958195800000000)

extern char arm64_cache_wb_inv_range_start[],arm64_cache_wb_inv_range_end[];
extern char arm64_cache_wb_range_start[],arm64_cache_wb_range_end[];
extern char arm64_cache_inv_range_start[],arm64_cache_inv_range_end[];
extern char cache_range_vectors_start[],cache_range_vectors_end[],cache_range_vectors_exit[];

static unsigned passed,failed;

static bool check(bool result,const char*description){
	if(result)passed++;
	else failed++,log_error("FAIL: %s",description);
	return result;
}

static bool execute(
	arm64_native_vcpu*vcpu,const arm64_native_state*base,uint64_t*trace,uint64_t first,uint64_t end,uint64_t line
){
	arm64_native_state state=*base;
	state.x[0]=first;
	state.x[1]=end;
	state.x[2]=line;
	if(arm64_native_vcpu_set_state(vcpu,&state))return false;
	arm64_native_exit exit={0};
	int error=0;
	unsigned attempt;
	for(attempt=0;attempt<64;attempt++){
		error=arm64_native_vcpu_run(vcpu,10000,&exit);
		if(error||((exit.reason!=NATIVE_EXIT_INTERRUPT)&&(exit.reason!=NATIVE_EXIT_TIMESLICE)))break;
	}
	if(error||attempt==64||exit.reason!=NATIVE_EXIT_HVC||(exit.esr&UINT16_MAX)!=HYP_HVC_IMM){
		log_error("cache range execution: errno%d exit%u ESR0x%llx",error,exit.reason,(unsigned long long)exit.esr);
		return false;
	}
	if(arm64_native_vcpu_get_state(vcpu,&state))return false;
	uint64_t span=first<end?end-first:0,expected=span/line+(span%line!=0);
	if(expected>CACHE_RANGE_TRACE_MAX||state.x[21]!=expected){
		log_error("cache range operands: expected%llu observed%llu",(unsigned long long)expected,(unsigned long long)state.x[21]);
		return false;
	}
	for(size_t i=0;i<expected;i++)if(trace[i]!=first+i*line)return false;
	for(unsigned i=19;i<=29;i++)if(i!=21&&state.x[i]!=base->x[i])return false;
	return state.sp_el0==base->sp_el0&&state.q[8][0]==base->q[8][0]&&state.q[8][1]==base->q[8][1];
}

static int cache_range_selftest(void){
	unsigned bits;
	int error=arm64_native_probe(&bits);
	if(error)return error;
	passed=failed=0;
	mm_pinned_region*ram=mm_pinned_alloc(CACHE_RANGE_ORDER);
	virt_memory*memory=virt_memory_create(32);
	virt_memory_view*view=NULL;
	arm64_native_vm*vm=NULL;
	arm64_native_vcpu*vcpu=NULL;
	if(!check(ram&&memory,"allocate an owned VM for observing real cache-range instructions"))goto done;
	const struct{char*start,*end;uint32_t opcode;}helpers[]={
		{arm64_cache_wb_inv_range_start,arm64_cache_wb_inv_range_end,CACHE_RANGE_CIVAC_OPCODE},
		{arm64_cache_wb_range_start,arm64_cache_wb_range_end,CACHE_RANGE_CVAC_OPCODE},
		{arm64_cache_inv_range_start,arm64_cache_inv_range_end,CACHE_RANGE_IVAC_OPCODE},
	};
	size_t offsets[ARRAY_SIZE(helpers)],code=0;
	for(unsigned i=0;i<ARRAY_SIZE(helpers);i++){
		offsets[i]=code;
		code+=round_up(helpers[i].end-helpers[i].start,16);
	}
	size_t vectors=cache_range_vectors_end-cache_range_vectors_start;
	size_t exit_offset=round_up(code,16);
	if(!check(exit_offset+2*sizeof(uint32_t)<=PAGE_SIZE&&vectors<=PAGE_SIZE,"helper, EL0 return and controlled vectors fit owned code pages"))goto done;
	void*data=mm_pinned_data(ram);
	for(unsigned i=0;i<ARRAY_SIZE(helpers);i++)
		memcpy(data+offsets[i],helpers[i].start,helpers[i].end-helpers[i].start);
	memcpy(data+exit_offset,cache_range_vectors_exit,2*sizeof(uint32_t));
	memcpy(data+PAGE_SIZE,cache_range_vectors_start,vectors);
	uint64_t*root=data+CACHE_RANGE_SIZE-3*PAGE_SIZE;
	uint64_t*middle=data+CACHE_RANGE_SIZE-2*PAGE_SIZE,*leaves=data+CACHE_RANGE_SIZE-PAGE_SIZE;
	root[0]=(CACHE_RANGE_RAM+CACHE_RANGE_SIZE-2*PAGE_SIZE)|3;
	middle[(CACHE_RANGE_RAM>>21)&511]=(CACHE_RANGE_RAM+CACHE_RANGE_SIZE-PAGE_SIZE)|3;
	for(unsigned i=0;i<512;i++)leaves[i]=(CACHE_RANGE_RAM+i*PAGE_SIZE)|CACHE_RANGE_PAGE;
	/* Keep EL0 code readonly and the privileged vectors separately executable;
	 * the observer's records and EL1 stack are privileged writable data. */
	leaves[0]|=CACHE_RANGE_PAGE_USER|CACHE_RANGE_PAGE_RO;
	leaves[1]|=CACHE_RANGE_PAGE_RO|CACHE_RANGE_PAGE_UXN;
	leaves[5]|=CACHE_RANGE_PAGE_USER;
	virt_memory_slot slot={
		.address=CACHE_RANGE_RAM,
		.size=CACHE_RANGE_SIZE,
		.access=VIRT_MEMORY_READ|VIRT_MEMORY_WRITE|VIRT_MEMORY_EXECUTE,
		.backing=ram,
	};
	if(!check(!virt_memory_set_slot(memory,0,&slot),"publish only the fixture's owned RAM"))goto done;
	view=virt_memory_acquire(memory);
	vm=arm64_native_vm_create(view);
	if(vm)vcpu=arm64_native_vcpu_create(vm,0);
	if(!check(vm&&vcpu,"create the actual native execution context"))goto done;
	arm64_native_state base={0};
	base.pc=CACHE_RANGE_RAM;
	base.pstate=ARM64_NATIVE_PSTATE_EL0|0x3c0;
	base.sp_el0=CACHE_RANGE_RAM+6*PAGE_SIZE;
	base.sp_el1=CACHE_RANGE_RAM+7*PAGE_SIZE;
	base.sys[NATIVE_SCTLR]=CACHE_RANGE_SCTLR;
	base.sys[NATIVE_CPACR]=UINT64_C(3)<<20;
	base.sys[NATIVE_TCR]=32|(UINT64_C(1)<<23);
	base.sys[NATIVE_TTBR0]=CACHE_RANGE_RAM+CACHE_RANGE_SIZE-3*PAGE_SIZE;
	base.sys[NATIVE_MAIR]=0xff;
	base.sys[NATIVE_VBAR]=CACHE_RANGE_RAM+PAGE_SIZE;
	for(unsigned i=19;i<=29;i++)base.x[i]=CACHE_RANGE_SENTINEL+i;
	base.x[20]=CACHE_RANGE_RAM+2*PAGE_SIZE;
	base.x[21]=0;
	base.x[22]=CACHE_RANGE_RAM;
	base.x[23]=CACHE_RANGE_RAM+code;
	base.x[30]=CACHE_RANGE_RAM+exit_offset;
	base.q[8][0]=CACHE_RANGE_SENTINEL;
	base.q[8][1]=~CACHE_RANGE_SENTINEL;
	uint64_t*trace=data+2*PAGE_SIZE;
	const unsigned lines[]={16,32,64,128,256,4096};
	for(unsigned helper=0;helper<ARRAY_SIZE(helpers);helper++){
		base.pc=CACHE_RANGE_RAM+offsets[helper];
		base.x[22]=base.pc;
		base.x[23]=base.pc+(helpers[helper].end-helpers[helper].start);
		base.x[24]=helpers[helper].opcode;
		for(unsigned l=0;l<ARRAY_SIZE(lines);l++){
			uint64_t line=lines[l];
			const uint64_t lengths[]={0,1,line-1,line,7*line,7*line+1,8*line,8*line+1,16*line+13,2*PAGE_SIZE+1};
			const uint64_t offsets[]={0,1,line-1};
			for(unsigned o=0;o<ARRAY_SIZE(offsets);o++)for(unsigned n=0;n<ARRAY_SIZE(lengths);n++){
				uint64_t start=CACHE_RANGE_DATA+offsets[o],first=start&~(line-1);
				check(
					execute(vcpu,&base,trace,first,start+lengths[n],line),
					"real cache operands match the requested range and preserve the caller ABI"
				);
			}
			uint64_t first=UINT64_MAX&~(line-1);
			check(execute(vcpu,&base,trace,first,UINT64_MAX,line),"a final partial cache line terminates without pointer wraparound");
		}
		check(execute(vcpu,&base,trace,CACHE_RANGE_DATA,CACHE_RANGE_DATA-1,64),"an empty reverse extent emits no cache operation");
		base.x[3]=1;
		check(execute(vcpu,&base,trace,CACHE_RANGE_DATA,CACHE_RANGE_DATA+65,64),
			"the completing helper returns after its system barrier");
		base.x[3]=0;
	}
	uintn_t first,end;
	check(arm64_cache_range_bounds((void*)65U,1,64,&first,&end)&&first==64&&end==128,
		"an unaligned one-byte range covers its complete cache line");
	check(arm64_cache_range_bounds((void*)63U,66,64,&first,&end)&&first==0&&end==192,
		"a partial range includes both boundary lines");
	check(!arm64_cache_range_bounds((void*)65U,0,64,&first,&end)&&
		!arm64_cache_range_bounds((void*)(UINTPTR_MAX-1U),4,64,&first,&end)&&
		!arm64_cache_range_bounds((void*)(UINTPTR_MAX-63U),1,64,&first,&end),
		"zero lengths, wrapped extents and rounded-end overflow emit no cache operation");
	uint8_t*buffer=data+10*PAGE_SIZE;
	memset(buffer,0xa5,256);
	cache_range ranges[]={{buffer+1,1},{buffer+63,66},{buffer+129,0},
		{(void*)(UINTPTR_MAX-63U),1},{(void*)(UINTPTR_MAX-1U),4}};
	cache_wb_ranges(ranges,ARRAY_SIZE(ranges));
	cache_wb_inv_ranges(ranges,ARRAY_SIZE(ranges));
	cache_inv_ranges(ranges,ARRAY_SIZE(ranges));
	cache_wb_ranges(NULL,0),cache_wb_inv_ranges(NULL,0),cache_inv_ranges(NULL,0);
	bool intact=true;
	for(unsigned i=0;i<256;i++)if(buffer[i]!=0xa5)intact=false;
	check(intact,"all batch APIs preserve unaligned data and skip empty or overflowing ranges");
done:
	arm64_native_vcpu_unref(vcpu);
	arm64_native_vm_unref(vm);
	virt_memory_view_unref(view);
	virt_memory_unref(memory);
	mm_pinned_unref(ram);
	log_info("ARM64 cache range operand self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(virt_cache_range,"virt-cache-range","actual bounded ARM64 cache-range operands",cache_range_selftest,SELFTEST_ALLOW_ENOTSUP);
