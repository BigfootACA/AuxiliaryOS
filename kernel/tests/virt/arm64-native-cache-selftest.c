/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "native-cache-test"
#include<arch/arm64/native-virt.h>
#include<arch/arm64/hyp.h>
#include<kernel/mm/memory.h>
#include<kernel/soc/cpu.h>
#include<kernel/task/task-api.h>
#include<kernel/task/handoff.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<errno.h>
#include<limits.h>
#include<string.h>

#define CACHE_RAM UINT64_C(0x10000000)
#define CACHE_RAM_ORDER 9U
#define CACHE_RAM_SIZE ((size_t)PAGE_SIZE<<CACHE_RAM_ORDER)
#define CACHE_SCTLR UINT64_C(0x30d01805)
#define CACHE_BUDGET_US 10000U
#define CACHE_RUN_ATTEMPTS 64U
#define CACHE_S1_BLOCK UINT64_C(0x701)

enum cache_exception{
	CACHE_DATA_ABORT_LOWER=0x24,
};

extern char native_cache_probe_start[],native_cache_probe_end[],native_cache_patch[],native_cache_poc_only[];
extern char native_cache_setway[];

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

typedef struct cache_worker{
	arm64_native_vcpu*vcpu;
	unsigned cpu;
	uint64_t value;
}cache_worker;

static int run_until_exit(arm64_native_vcpu*vcpu,unsigned flags,arm64_native_exit*exit){
	for(unsigned attempt=0;attempt<CACHE_RUN_ATTEMPTS;attempt++){
		int result=arm64_native_vcpu_run_flags(vcpu,CACHE_BUDGET_US,flags,exit);
		if(result)return result;
		if(exit->reason!=NATIVE_EXIT_INTERRUPT&&exit->reason!=NATIVE_EXIT_TIMESLICE)return 0;
	}
	return ETIMEDOUT;
}

static int run_guest(void*argument){
	cache_worker*worker=argument;
	arm64_native_state state;
	int result=arm64_native_vcpu_get_state(worker->vcpu,&state);
	if(result)return result;
	state.pc=CACHE_RAM;
	if((result=arm64_native_vcpu_set_state(worker->vcpu,&state)))return result;
	worker->cpu=cpu_get_current()->index;
	arm64_native_exit exit={0};
	result=run_until_exit(worker->vcpu,0,&exit);
	if(result)return result;
	if(exit.reason!=NATIVE_EXIT_HVC||(exit.esr&UINT16_MAX)!=HYP_HVC_IMM)return EIO;
	if((result=arm64_native_vcpu_get_state(worker->vcpu,&state)))return result;
	worker->value=state.x[19];
	return 0;
}

static bool run_on_cpu(arm64_native_vcpu*vcpu,unsigned cpu,uint64_t expected,uint64_t*payload){
	*payload=0;
	cache_worker worker={.vcpu=vcpu,.cpu=UINT_MAX};
	task*child=task_create_kernel_ex("native-cache",run_guest,&worker,TASK_PRIORITY_DEFAULT,false);
	if(!check(child!=NULL,"create an owned cache execution worker"))return false;
	int result=task_bind_cpu(child,cpu);
	if(!result)result=task_start(child);
	if(result){
		task_free(child);
		check(false,"start the cache worker on its requested PE");
		return false;
	}
	int status=-1;
	if(!check(!task_join(child,&status)&&!status,"join real cached S1 execution without a guest exception"))return false;
	return check(
		worker.cpu==cpu&&worker.value==expected&&*payload==expected,
		"the requested PE completes native PoC maintenance and exposes its current owned payload"
	);
}

static unsigned secondary_cpu(void){
	for(unsigned id=1;id<ARRAY_SIZE(cpus_virt_map);id++)
		if(cpus_virt_map[id]&&cpus_virt_map[id]->status==CPU_RUNNING)return id;
	return 0;
}

static bool run_setway(arm64_native_vcpu*vcpu,arm64_native_state*state){
	arm64_native_exit exit={0};
	return !arm64_native_vcpu_set_state(vcpu,state)&&
		!run_until_exit(vcpu,VIRT_RUN_ARM64_NATIVE_POU,&exit)&&exit.reason==NATIVE_EXIT_SYSREG&&
		!arm64_native_vcpu_get_state(vcpu,state);
}

static void check_setway(arm64_native_vm*vm,arm64_native_vcpu*vcpu,virt_memory_view*view,arm64_native_state state){
	state.pc=CACHE_RAM+(native_cache_setway-native_cache_probe_start);
	unsigned int first=arm64_native_vcpu_test_setway_flushes(vcpu);
	if(!check(run_setway(vcpu,&state)&&arm64_native_vcpu_test_setway_flushes(vcpu)==first+1,
		"first trapped set/way retires guest backing"))return;
	state.pc+=4;
	if(!check(run_setway(vcpu,&state),"the next set/way still traps after the frontend advances PC"))return;
	check(arm64_native_vcpu_test_setway_flushes(vcpu)==first+1,"reflected PC does not repeat set/way retirement");
	unsigned int scans=arm64_native_vcpu_test_setway_flushes(vcpu);
	state.sys[NATIVE_SCTLR]^=UINT64_C(1)<<12;
	check(run_setway(vcpu,&state)&&arm64_native_vcpu_test_setway_flushes(vcpu)==scans+1,
		"a changed cache control rearms set/way retirement");
	scans=arm64_native_vcpu_test_setway_flushes(vcpu);
	check(!arm64_native_vm_replace_memory(vm,view)&&run_setway(vcpu,&state)&&
		arm64_native_vcpu_test_setway_flushes(vcpu)==scans+1,"republishing the memory view rearms set/way retirement");
}

static int native_cache_selftest(void){
	unsigned bits;
	int result=arm64_native_probe(&bits);
	if(result)return result;
	passed=failed=0;
	mm_pinned_region*ram=mm_pinned_alloc(CACHE_RAM_ORDER);
	virt_memory*memory=virt_memory_create(32);
	virt_memory_view*view=NULL;
	arm64_native_vm*vm=NULL;
	arm64_native_vcpu*vcpu=NULL;
	if(!check(ram&&memory,"allocate independent large executable guest RAM"))goto done;
	size_t code_size=native_cache_probe_end-native_cache_probe_start;
	if(!check(code_size<=PAGE_SIZE,"the real instruction probe fits its owned code page"))goto done;
	void*data=mm_pinned_data(ram);
	memcpy(data,native_cache_probe_start,code_size);
	uint64_t*root=data+CACHE_RAM_SIZE-2*PAGE_SIZE;
	uint64_t*middle=data+CACHE_RAM_SIZE-PAGE_SIZE;
	root[0]=(CACHE_RAM+CACHE_RAM_SIZE-PAGE_SIZE)|3;
	middle[(CACHE_RAM>>21)&511]=CACHE_RAM|CACHE_S1_BLOCK;
	virt_memory_slot slot={
		.address=CACHE_RAM,
		.size=CACHE_RAM_SIZE,
		.access=VIRT_MEMORY_READ|VIRT_MEMORY_WRITE|VIRT_MEMORY_EXECUTE,
		.backing=ram,
	};
	if(!check(!virt_memory_set_slot(memory,0,&slot),"publish the complete large executable mapping"))goto done;
	view=virt_memory_acquire(memory);
	vm=arm64_native_vm_create(view);
	if(vm)vcpu=arm64_native_vcpu_create(vm,0);
	if(!check(vm&&vcpu,"create an owned VM and shared native vCPU"))goto done;
	arm64_native_state state={0};
	state.x[0]=CACHE_RAM+PAGE_SIZE;
	state.pc=CACHE_RAM;
	state.pstate=ARM64_NATIVE_PSTATE_EL1H|0x3c0;
	state.sp_el1=CACHE_RAM+CACHE_RAM_SIZE-2*PAGE_SIZE;
	state.sys[NATIVE_CPACR]=UINT64_C(3)<<20;
	state.sys[NATIVE_SCTLR]=CACHE_SCTLR;
	state.sys[NATIVE_TTBR0]=CACHE_RAM+CACHE_RAM_SIZE-2*PAGE_SIZE;
	state.sys[NATIVE_TCR]=32|(UINT64_C(1)<<23);
	state.sys[NATIVE_MAIR]=0xff;
	if(!check(!arm64_native_vcpu_set_state(vcpu,&state),"enable real cached S1 code and data accesses"))goto done;
	unsigned ap=secondary_cpu();
	uint64_t*payload=data+PAGE_SIZE;
	log_debug("native cache execution CPUs: BSP0 AP%u",ap);
	if(!run_on_cpu(vcpu,0,17,payload)||!run_on_cpu(vcpu,ap,17,payload))goto done;
	memcpy(data,native_cache_patch,sizeof(uint32_t));
	if(!check(!arm64_native_vm_replace_memory(vm,view),"replace the root after host code writes without toggling SCTLR"))goto done;
	if(!run_on_cpu(vcpu,0,29,payload)||!run_on_cpu(vcpu,ap,29,payload))goto done;
	uint64_t denied=CACHE_RAM+CACHE_RAM_SIZE;
	middle[(denied>>21)&511]=denied|CACHE_S1_BLOCK;
	state.pc=CACHE_RAM+(native_cache_poc_only-native_cache_probe_start);
	state.x[0]=denied;
	if(!check(!arm64_native_vm_replace_memory(vm,view),"publish a valid S1 mapping outside the owned Stage2 slot"))goto done;
	if(!check(!arm64_native_vcpu_set_state(vcpu,&state),"request PoC maintenance and readback on unowned backing"))goto done;
	arm64_native_exit exit={0};
	result=run_until_exit(vcpu,0,&exit);
	/* Maintenance may fault first; implementations without cache data
	 * effects still have to reject the following actual memory read. */
	check(
		!result&&(exit.reason==NATIVE_EXIT_MMIO||exit.reason==NATIVE_EXIT_FAULT)&&
		((exit.esr>>26)&63)==CACHE_DATA_ABORT_LOWER,
		"PoC maintenance does not grant access to unowned Stage2 backing"
	);
	virt_engine_info info;
	if(!virt_engine_query(arm64_native_engine_kind(),&info)&&(info.features&VIRT_ENGINE_ARM64_NATIVE_POU))
		check_setway(vm,vcpu,view,state);
done:
	arm64_native_vcpu_unref(vcpu);
	arm64_native_vm_unref(vm);
	virt_memory_view_unref(view);
	virt_memory_unref(memory);
	mm_pinned_unref(ram);
	log_info("ARM64 native cache self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(virt_native_cache,"virt-native-cache","large cached guest code refresh across PEs",native_cache_selftest,SELFTEST_ALLOW_ENOTSUP);
