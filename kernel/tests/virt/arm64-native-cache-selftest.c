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

extern char native_cache_probe_start[],native_cache_probe_end[],native_cache_patch[];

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

static int run_guest(void*argument){
	cache_worker*worker=argument;
	arm64_native_state state;
	int result=arm64_native_vcpu_get_state(worker->vcpu,&state);
	if(result)return result;
	state.pc=CACHE_RAM;
	if((result=arm64_native_vcpu_set_state(worker->vcpu,&state)))return result;
	worker->cpu=cpu_get_current()->index;
	for(unsigned attempt=0;attempt<64;attempt++){
		arm64_native_exit exit={0};
		if((result=arm64_native_vcpu_run(worker->vcpu,CACHE_BUDGET_US,&exit)))return result;
		if(exit.reason==NATIVE_EXIT_INTERRUPT||exit.reason==NATIVE_EXIT_TIMESLICE)continue;
		if(exit.reason!=NATIVE_EXIT_HVC||(exit.esr&UINT16_MAX)!=HYP_HVC_IMM)return EIO;
		if((result=arm64_native_vcpu_get_state(worker->vcpu,&state)))return result;
		worker->value=state.x[19];
		return 0;
	}
	return ETIMEDOUT;
}

static bool run_on_cpu(arm64_native_vcpu*vcpu,unsigned cpu,uint64_t expected){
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
	return check(worker.cpu==cpu&&worker.value==expected,"the requested PE executes the current instruction bytes");
}

static unsigned secondary_cpu(void){
	for(unsigned id=1;id<ARRAY_SIZE(cpus_virt_map);id++)
		if(cpus_virt_map[id]&&cpus_virt_map[id]->status==CPU_RUNNING)return id;
	return 0;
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
	middle[(CACHE_RAM>>21)&511]=CACHE_RAM|UINT64_C(0x701);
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
	log_info("native cache execution CPUs: BSP0 AP%u",ap);
	if(!run_on_cpu(vcpu,0,17)||!run_on_cpu(vcpu,ap,17))goto done;
	memcpy(data,native_cache_patch,sizeof(uint32_t));
	if(!check(!arm64_native_vm_replace_memory(vm,view),"replace the root after host code writes without toggling SCTLR"))goto done;
	if(!run_on_cpu(vcpu,0,29)||!run_on_cpu(vcpu,ap,29))goto done;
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
