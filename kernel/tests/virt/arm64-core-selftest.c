/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Run real guests through the engine-neutral API, including root updates. */

#define TAG "virt-core-test"
#include<kernel/virt/vm.h>
#include<arch/arm64/native-virt.h>
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include<kernel/mm/cache.h>
#include<kernel/mm/page.h>
#include<kernel/soc/cpu.h>
#include<kernel/task/task-api.h>
#include<kernel/task/handoff.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include<errno.h>
#include<platform.h>
#include<stdlib.h>
#include<string.h>

#define CORE_CODE UINT64_C(0x30000000)
#define CORE_DATA (CORE_CODE+PAGE_SIZE)
#define CORE_HOLE UINT64_C(0x31000000)
#define CORE_BUDGET 10000

extern char native_fixture_start[],native_fixture_end[];
extern char native_fixture_basic[],native_fixture_load[],native_fixture_store[];
extern char native_fixture_counter[],native_fixture_signal_loop[];

static unsigned passed,failed;

typedef struct core_fixture{
	virt_vm*vm;
	virt_vcpu*vcpu;
	mm_pinned_region*ram;
	mm_pinned_region*replacement;
	arm64_native_state state;
}core_fixture;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static uint64_t generation(virt_vm*vm){
	virt_memory_view*view=virt_vm_memory(vm);
	uint64_t result=virt_memory_view_generation(view);
	virt_memory_view_unref(view);
	return result;
}

static void initial_state(arm64_native_state*state,char*entry){
	memzero(state,sizeof(*state));
	state->pc=CORE_CODE+(entry-native_fixture_start);
	state->pstate=ARM64_NATIVE_PSTATE_EL1H|0x3c0;
	state->sp_el0=CORE_DATA+PAGE_SIZE-32;
	state->sp_el1=CORE_DATA+PAGE_SIZE;
	state->sys[NATIVE_SCTLR]=UINT64_C(0x30d00800);
	state->sys[NATIVE_CPACR]=UINT64_C(3)<<20;
	state->x[0]=CORE_DATA;
}

static int run_guest(virt_vcpu*vcpu,virt_exit*exit){
	for(unsigned i=0;i<64;i++){
		int result=virt_vcpu_run(vcpu,CORE_BUDGET,exit);
		if(result||exit->reason!=VIRT_EXIT_INTERRUPT)return result;
	}
	return ETIMEDOUT;
}

static bool run_for(core_fixture*f,char*entry,virt_exit_reason reason,uint64_t target,uint64_t value){
	initial_state(&f->state,entry);
	f->state.x[1]=target;
	f->state.x[2]=value;
	f->state.x[3]=7;
	virt_exit exit={0};
	if(virt_vcpu_set_state(f->vcpu,&f->state,sizeof(f->state)))return false;
	int result=run_guest(f->vcpu,&exit);
	if(result||exit.reason!=reason){
		log_error("guest result %d exit %u expected %u",result,exit.reason,reason);
		return false;
	}
	return exit.memory_generation==generation(f->vm)&&!virt_vcpu_get_state(f->vcpu,&f->state,sizeof(f->state));
}

static int setup_fixture(core_fixture*f){
	int result=ENOMEM;
	f->ram=mm_pinned_alloc(2);
	f->replacement=mm_pinned_alloc(0);
	f->vm=virt_vm_create(VIRT_ENGINE_AUTO,32);
	if(!f->ram||!f->replacement||!f->vm)return errno?:ENOMEM;
	/* Existing vCPUs must receive every later root, not just new vCPUs. */
	f->vcpu=virt_vcpu_create(f->vm,0);
	if(!f->vcpu)return errno?:ENOMEM;
	memcpy(mm_pinned_data(f->ram),native_fixture_start,native_fixture_end-native_fixture_start);
	virt_memory_slot code={.address=CORE_CODE,.size=PAGE_SIZE,.access=VIRT_MEMORY_READ|VIRT_MEMORY_EXECUTE,.backing=f->ram};
	virt_memory_slot data={
		.address=CORE_DATA,
		.size=PAGE_SIZE,
		.offset=PAGE_SIZE,
		.access=VIRT_MEMORY_READ|VIRT_MEMORY_WRITE,
		.backing=f->ram,
	};
	if((result=virt_vm_update_slot(f->vm,0,&code)))return result;
	return virt_vm_update_slot(f->vm,1,&data);
}

static void memory_tests(core_fixture*f){
	uint64_t*original=(void*)((uint8_t*)mm_pinned_data(f->ram)+PAGE_SIZE);
	uint64_t*replacement=mm_pinned_data(f->replacement);
	check(run_for(f,native_fixture_basic,VIRT_EXIT_HVC,0,35)&&original[0]==4&&original[1]==42,"generic API enters real EL1 and observes guest RAM writes");
	check(f->state.x[12]==35&&f->state.q[8][0]==UINT64_C(0x5a5a5a5a5a5a5a5a),"generic register operations preserve GPR and SIMD banks");
	virt_memory_view*old=virt_vm_memory(f->vm);
	uint64_t before=virt_memory_view_generation(old);
	check(!virt_vm_invalidate_start(f->vm)&&!virt_vm_invalidate_start(f->vm),"nest two admission and hardware root retirement transactions");
	check(virt_vm_rearm_memory(f->vm,old)==EAGAIN,"rearm cannot reopen memory while an invalidation is active");
	virt_vm_invalidate_end(f->vm);
	check(virt_vm_rearm_memory(f->vm,old)==EAGAIN,"ending one nested invalidation does not restore admission");
	virt_vm_invalidate_end(f->vm);
	check(!virt_vm_rearm_memory(f->vm,old)&&generation(f->vm)==before,"explicit rearm preserves the immutable memory generation");
	check(run_for(f,native_fixture_basic,VIRT_EXIT_HVC,0,35)&&original[1]==42,"the existing vCPU executes against restored hardware tables");
	virt_memory_slot data={.address=CORE_DATA,.size=PAGE_SIZE,.access=VIRT_MEMORY_READ|VIRT_MEMORY_WRITE,.backing=f->replacement};
	check(!virt_vm_update_slot(f->vm,1,&data)&&generation(f->vm)==before+1,"replace live data backing and publish exactly one new generation");
	check(virt_vm_rearm_memory(f->vm,old)==EAGAIN,"stale immutable view cannot reopen different physical backing");
	check(run_for(f,native_fixture_basic,VIRT_EXIT_HVC,0,73)&&replacement[0]==4&&replacement[1]==80,"existing vCPU executes against new physical backing");
	check(original[1]==42,"replaced root never writes to the retired guest data page");
	uintn_t physical=0;
	check(
		!virt_memory_translate(old,CORE_DATA,8,VIRT_MEMORY_READ,&physical)&&physical==mm_pinned_phys(f->ram)+PAGE_SIZE,
		"retained readers keep the complete previous view after root replacement"
	);
	data.address=CORE_CODE;
	before=generation(f->vm);
	check(virt_vm_update_slot(f->vm,1,&data)==EEXIST&&generation(f->vm)==before,"invalid update preserves root publication and generation");
	check(run_for(f,native_fixture_load,VIRT_EXIT_HVC,CORE_DATA+8,0)&&f->state.x[2]==80,"failed update leaves actual hardware translations intact");
	data.address=CORE_DATA;
	data.access=VIRT_MEMORY_READ;
	check(!virt_vm_update_slot(f->vm,1,&data),"replace a writable slot with read-only rights");
	check(run_for(f,native_fixture_store,VIRT_EXIT_FAULT,CORE_DATA+8,9)&&replacement[1]==80,"old writable TLB entries cannot survive a rights downgrade");
	check(run_for(f,native_fixture_load,VIRT_EXIT_HVC,CORE_DATA+8,0)&&f->state.x[2]==80,"read access survives the rights downgrade");
	check(!virt_vm_update_slot(f->vm,1,NULL),"remove a slot from an already-created vCPU");
	check(run_for(f,native_fixture_load,VIRT_EXIT_MMIO,CORE_DATA,0),"deleted RAM generates a real Stage-2 MMIO exit");
	check(run_for(f,native_fixture_load,VIRT_EXIT_MMIO,CORE_HOLE,0),"ordinary holes also return generic MMIO exits");
	data.access=VIRT_MEMORY_READ|VIRT_MEMORY_WRITE;
	check(!virt_vm_update_slot(f->vm,1,&data),"reinstall guest RAM after deletion");
	virt_memory_view_unref(old);
}

typedef struct core_worker{
	virt_vcpu*vcpu;
	unsigned*ready;
	uint64_t cpu;
	virt_exit exit;
	uint64_t*signals;
	unsigned index;
	bool done;
}core_worker;

static int run_worker(void*argument){
	core_worker*worker=argument;
	__atomic_add_fetch(worker->ready,1,__ATOMIC_RELEASE);
	selftest_wait_while(__atomic_load_n(worker->ready,__ATOMIC_ACQUIRE)<2){
		task_yield();
	}
	uintn_t flags=irq_save();
	worker->cpu=cpu_get_current()->index;
	int result=0;
	for(unsigned attempt=0;attempt<64;attempt++){
		result=run_guest(worker->vcpu,&worker->exit);
		if(result||worker->exit.reason!=VIRT_EXIT_TIMESLICE)break;
		cache_inv_data(worker->signals,PAGE_SIZE);
		if(worker->signals[worker->index]==worker->index+1)break;
	}
	irq_restore(flags);
	__atomic_store_n(&worker->done,true,__ATOMIC_RELEASE);
	return result;
}

static void quiescence_test(core_fixture*f){
	unsigned online=0,cpus[2];
	for(unsigned i=0;i<ARRAY_SIZE(cpus_virt_map)&&online<2;i++)
		if(cpus_virt_map[i]&&cpus_virt_map[i]->status==CPU_RUNNING)cpus[online++]=i;
	if(online<2)return;
	virt_vcpu*other=virt_vcpu_create(f->vm,1);
	if(!check(other!=NULL,"create another generic vCPU sharing the same VM"))return;
	uint64_t*signals=mm_pinned_data(f->replacement);
	signals[0]=signals[1]=0;
	cache_wb_inv_data(signals,PAGE_SIZE);
	unsigned ready=0;
	core_worker workers[2]={
		{.vcpu=f->vcpu,.ready=&ready,.signals=signals,.index=0},
		{.vcpu=other,.ready=&ready,.signals=signals,.index=1},
	};
	task*children[2]={0};
	for(unsigned i=0;i<ARRAY_SIZE(workers);i++){
		initial_state(&f->state,native_fixture_signal_loop);
		f->state.x[0]=CORE_DATA+i*8;
		f->state.x[2]=i+1;
		check(!virt_vcpu_set_state(workers[i].vcpu,&f->state,sizeof(f->state)),"initialize a real shared-memory guest worker");
		children[i]=task_create_kernel_ex("virt-core-cpu",run_worker,&workers[i],TASK_PRIORITY_DEFAULT,false);
		if(children[i]&&(task_bind_cpu(children[i],cpus[i])||task_start(children[i])))task_free(children[i]),children[i]=NULL;
		check(children[i]!=NULL,"start a generic guest execution worker");
	}
	if(!children[0]||!children[1])__atomic_store_n(&ready,2,__ATOMIC_RELEASE);
	bool seen=false;
	selftest_wait_while(children[0]&&children[1]){
		cache_inv_data(signals,PAGE_SIZE);
		if(signals[0]==1&&signals[1]==2){
			seen=true;
			break;
		}
		if(__atomic_load_n(&workers[0].done,__ATOMIC_ACQUIRE)&&
		   __atomic_load_n(&workers[1].done,__ATOMIC_ACQUIRE))break;
		task_msleep(1);
	}
	check(seen,"both real guests write to shared RAM before their masked loops");
	uint64_t before=generation(f->vm);
	virt_memory_slot data={
		.address=CORE_DATA,
		.size=PAGE_SIZE,
		.offset=PAGE_SIZE,
		.access=VIRT_MEMORY_READ|VIRT_MEMORY_WRITE,
		.backing=f->ram,
	};
	check(!virt_vm_update_slot(f->vm,1,&data),"memory update quiesces bounded guest entries before replacing their shared root");
	check(generation(f->vm)==before+1,"quiescent update publishes one complete generation");
	for(unsigned i=0;i<ARRAY_SIZE(children);i++)if(children[i]){
		int result=-1;
		check(
			!task_join(children[i],&result)&&!result&&workers[i].exit.reason==VIRT_EXIT_TIMESLICE,
			"masked generic guest returns and joins after its deadline"
		);
		check(workers[i].exit.memory_generation==before,"in-flight exit identifies the generation it actually executed");
	}
	if(children[0]&&children[1])check(workers[0].cpu!=workers[1].cpu,"shared-root generic vCPUs execute on different host PEs");
	check(run_for(f,native_fixture_basic,VIRT_EXIT_HVC,0,10),"vCPU can enter the replacement root after concurrent execution drains");
	virt_vcpu_unref(other);
}

static void lifetime_test(core_fixture*f){
	virt_memory_slot data={
		.address=CORE_DATA,.size=PAGE_SIZE,.offset=PAGE_SIZE,
		.access=VIRT_MEMORY_READ|VIRT_MEMORY_WRITE,.backing=f->ram,
	};
	check(!virt_vm_update_slot(f->vm,1,&data),"publish the owned data backing before testing creator release");
	virt_vcpu_stop(f->vcpu);
	virt_exit exit={0};
	check(!virt_vcpu_run(f->vcpu,CORE_BUDGET,&exit)&&exit.reason==VIRT_EXIT_CANCELLED,"vCPU stop is sticky before reentry");
	check(run_for(f,native_fixture_counter,VIRT_EXIT_HVC,0,0),"explicit state reset restarts an individually stopped vCPU");
	virt_vcpu*duplicate=virt_vcpu_create(f->vm,0);
	check(!duplicate&&errno==EEXIST,"VM rejects duplicate live vCPU IDs");
	virt_vcpu_unref(duplicate);
	check(virt_vcpu_get_state(f->vcpu,&f->state,sizeof(f->state)-1)==EINVAL,"state API requires the engine's complete register-bank size");
	check(virt_vcpu_run(f->vcpu,0,&exit)==EINVAL,"generic entry rejects an unbounded zero budget");
	/* A vCPU retains its VM, so this borrowed pointer remains valid while
	 * we own that vCPU even after the direct VM/RAM creator tokens are gone. */
	virt_vm*borrowed=f->vm;
	uint64_t expected=((uint64_t*)mm_pinned_data(f->ram))[PAGE_SIZE/8+1];
	virt_vm_unref(f->vm);
	f->vm=NULL;
	mm_pinned_unref(f->ram);
	f->ram=NULL;
	mm_pinned_unref(f->replacement);
	f->replacement=NULL;
	initial_state(&f->state,native_fixture_load);
	f->state.x[1]=CORE_DATA+8;
	check(!virt_vcpu_set_state(f->vcpu,&f->state,sizeof(f->state)),"reset registers after direct VM and RAM owner references are released");
	check(
		!run_guest(f->vcpu,&exit)&&exit.reason==VIRT_EXIT_HVC&&
		!virt_vcpu_get_state(f->vcpu,&f->state,sizeof(f->state))&&f->state.x[2]==expected,
		"surviving vCPU really executes retained code and reads retained guest RAM"
	);
	check(!virt_vm_stop(borrowed),"VM stop cancels every member vCPU");
	check(!virt_vcpu_run(f->vcpu,CORE_BUDGET,&exit)&&exit.reason==VIRT_EXIT_CANCELLED,"terminal VM stop prevents further execution");
	check(virt_vm_update_slot(borrowed,1,NULL)==ESHUTDOWN,"stopped VM cannot publish another memory root");
	virt_memory_view*stopped=virt_vm_memory(borrowed);
	check(virt_vm_rearm_memory(borrowed,stopped)==ESHUTDOWN,"rearming retained memory cannot restart a terminal VM");
	virt_memory_view_unref(stopped);
	check(virt_vcpu_set_state(f->vcpu,&f->state,sizeof(f->state))==ESHUTDOWN,"individual register reset cannot restart a stopped VM");
	check(!virt_vcpu_get_state(f->vcpu,&f->state,sizeof(f->state)),"vCPU ownership survives release of the creator's VM reference");
	check(!virt_vcpu_run(f->vcpu,CORE_BUDGET,&exit)&&exit.reason==VIRT_EXIT_CANCELLED,"surviving vCPU still observes the VM's terminal state");
}

static int core_selftest(void){
	virt_engine_info info={0};
	virt_engine_kind kind=arm64_native_engine_kind();
	int result=virt_engine_query(kind,&info);
	if(result==ENOTSUP||result==ENODEV)return ENOTSUP;
	passed=failed=0;
	if(!check(!result,"discover the callable native engine through the provider registry"))return result;
	check(info.architecture==VIRT_ARCH_ARM64&&info.state_size==sizeof(arm64_native_state),"provider describes its actual architecture and state ABI");
	virt_engine_kind other=kind==VIRT_ENGINE_ARM64_VHE?VIRT_ENGINE_ARM64_NVHE:VIRT_ENGINE_ARM64_VHE;
	check(virt_engine_query(other,&info)==ENOTSUP,"an unavailable host mode does not advertise compatibility");
	core_fixture*f=zalloc(sizeof(*f));
	if(!f)return ENOMEM;
	result=setup_fixture(f);
	if(check(!result,"create generic VM and existing vCPU before publishing executable guest memory")){
		memory_tests(f);
		quiescence_test(f);
		lifetime_test(f);
	}
	virt_vcpu_unref(f->vcpu);
	virt_vm_unref(f->vm);
	mm_pinned_unref(f->replacement);
	mm_pinned_unref(f->ram);
	free(f);
	log_info("virt core self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(virt_core,"virt-core","generic VM lifecycle and actual shared-root execution",core_selftest,SELFTEST_ALLOW_ENOTSUP);
