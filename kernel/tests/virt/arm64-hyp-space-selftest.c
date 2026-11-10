/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "hyp-space-test"
#include<arch/arm64/hyp-space.h>
#include<arch/arm64/virt-stage2.h>
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/page.h>
#include<kernel/soc/cpu.h>
#include<kernel/task/task-api.h>
#include<kernel/task/handoff.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include<errno.h>
#include<platform.h>
#include<reference/esr.h>

#define HYP_ENABLED_MASK (UINT64_C(1)|(UINT64_C(1)<<2)|(UINT64_C(1)<<12))
#define PAR_ADDRESS_MASK UINT64_C(0x0000fffffffff000)

extern char hyp_vector_table[];
extern char _hyp_rodata_start[];
extern hyp_context hyp_last_context;

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static bool at(arm64_hyp_space*space,uint64_t address,bool write,uint64_t physical,bool fault){
	hyp_call_data data={.req={.id=HYP_CALL_STAGE1_AT}};
	data.req.arg[0]=address;
	data.req.arg[1]=write;
	if(arm64_hyp_space_call(space,&data)||data.res.error)return false;
	if(fault)return !!(data.res.arg0&1);
	return !(data.res.arg0&1)&&(data.res.arg0&PAR_ADDRESS_MASK)==physical;
}

static bool guarded_read(arm64_hyp_space*space,uint64_t address,uint64_t expected,bool fault){
	hyp_call_data call={.req={.id=HYP_CALL_GUARDED_READ}};
	call.req.arg[0]=address;
	if(arm64_hyp_space_call(space,&call))return false;
	if(!fault)return !call.res.error&&call.res.arg0==expected&&!call.res.arg1&&!call.res.arg2&&!call.res.arg3;
	return call.res.error==EFAULT&&!call.res.arg0&&((call.res.arg1>>26)&63)==ESR_EC_CUR_EL_DATA_ABRT&&
		call.res.arg2==address&&!call.res.arg3;
}

static void raw_rejection(arm64_hyp_space*space,uint64_t mailbox,uint64_t context,size_t size,int expected){
	hyp_call_data data={.req={.id=HYP_CALL_SCOPED}};
	data.req.arg[0]=arm64_hyp_space_root(space);
	data.req.arg[1]=arm64_hyp_space_control(space);
	data.req.arg[2]=mailbox;
	data.req.arg[3]=context;
	data.req.arg[4]=size;
	uintn_t flags=irq_save();
	bool returned=hyp_call(&data)!=NULL;
	irq_restore(flags);
	check(returned&&data.res.error==expected,"malformed scoped transport is rejected without dereferencing foreign memory");
}

typedef struct space_worker{
	arm64_hyp_space*space;
	uint64_t own;
	uint64_t foreign;
	unsigned*ready;
	uint64_t cpu;
}space_worker;

static int concurrent_worker(void*argument){
	space_worker*worker=argument;
	__atomic_add_fetch(worker->ready,1,__ATOMIC_RELEASE);
	selftest_wait_while(__atomic_load_n(worker->ready,__ATOMIC_ACQUIRE)<2){
		task_yield();
	}
	uintn_t flags=irq_save();
	worker->cpu=cpu_get_current()->index;
	int result=0;
	for(unsigned i=0;i<32;i++){
		hyp_call_data info={.req={.id=HYP_CALL_INFO}};
		if(arm64_hyp_space_call(worker->space,&info)||info.res.error||(info.res.arg3&HYP_ENABLED_MASK)!=HYP_ENABLED_MASK)result=EIO;
		if(!at(worker->space,worker->own,false,worker->own,false)||!at(worker->space,worker->foreign,false,0,true))result=EFAULT;
		if(!guarded_read(worker->space,worker->foreign,0,true))result=EFAULT;
		if(result)break;
	}
	irq_restore(flags);
	return result;
}

static void concurrent_test(arm64_hyp_space*space,mm_pinned_region*own,mm_pinned_region*foreign){
	unsigned online=0,ready=0,cpus[2];
	for(unsigned i=0;i<ARRAY_SIZE(cpus_virt_map)&&online<2;i++)
		if(cpus_virt_map[i]&&cpus_virt_map[i]->status==CPU_RUNNING)cpus[online++]=i;
	if(online<2)return;
	arm64_hyp_space*other=arm64_hyp_space_create(foreign);
	if(!check(other!=NULL,"create an independent context space for another PE"))return;
	space_worker workers[2]={
		{.space=space,.own=mm_pinned_phys(own),.foreign=mm_pinned_phys(foreign),.ready=&ready},
		{.space=other,.own=mm_pinned_phys(foreign),.foreign=mm_pinned_phys(own),.ready=&ready},
	};
	task*children[2]={0};
	for(unsigned i=0;i<ARRAY_SIZE(children);i++){
		children[i]=task_create_kernel_ex("hyp-space-cpu",concurrent_worker,&workers[i],TASK_PRIORITY_DEFAULT,false);
		if(children[i]&&(task_bind_cpu(children[i],cpus[i])||task_start(children[i])))task_free(children[i]),children[i]=NULL;
		check(children[i]!=NULL,"start a private-space worker");
	}
	if(!children[0]||!children[1])__atomic_store_n(&ready,2,__ATOMIC_RELEASE);
	for(unsigned i=0;i<ARRAY_SIZE(children);i++)if(children[i]){
		int result=-1;
		check(!task_join(children[i],&result)&&!result,"simultaneous private spaces finish and join without cross-space translations");
	}
	if(children[0]&&children[1])check(workers[0].cpu!=workers[1].cpu,"independent spaces execute on distinct PEs with local IRQs masked");
	arm64_hyp_space_unref(other);
}

static int hyp_space_selftest(void){
	if(!hyp_is_available())return ENOTSUP;
	passed=failed=0;
	mm_pinned_region*context=mm_pinned_alloc(1),*foreign=mm_pinned_alloc(0);
	arm64_hyp_space*space=NULL,*empty=NULL;
	virt_memory*memory=NULL;
	virt_memory_view*view=NULL;
	arm64_stage2*stage2=NULL;
	uintn_t physical=0;
	if(!check(context&&foreign,"allocate owned and unauthorized physical context pages"))goto done;
	space=arm64_hyp_space_create(context);
	if(!check(space!=NULL,"build a closed EL2 space from monitor and owned pinned memory"))goto done;
	uint64_t own=mm_pinned_phys(context),unowned=mm_pinned_phys(foreign);
	uint64_t code=mm_virt_to_phys((uintn_t)hyp_vector_table);
	uint64_t host=mm_virt_to_phys((uintn_t)check),host_data=mm_virt_to_phys((uintn_t)&passed);
	uint64_t data=mm_virt_to_phys((uintn_t)&hyp_last_context);
	uint64_t rodata=mm_virt_to_phys((uintn_t)_hyp_rodata_start);
	check(
		!arm64_hyp_space_lookup(space,code,VIRT_MEMORY_READ|VIRT_MEMORY_EXECUTE,&physical)&&physical==code,
		"monitor code is readable and executable in its own translation regime"
	);
	check(arm64_hyp_space_lookup(space,code,VIRT_MEMORY_WRITE,&physical)==EACCES,"monitor code is read-only");
	check(!arm64_hyp_space_lookup(space,own,VIRT_MEMORY_READ|VIRT_MEMORY_WRITE,&physical)&&physical==own,"owned context is readable and writable");
	check(arm64_hyp_space_lookup(space,own,VIRT_MEMORY_EXECUTE,&physical)==EACCES,"owned context is execute-never");
	check(arm64_hyp_space_lookup(space,data,VIRT_MEMORY_EXECUTE,&physical)==EACCES,"monitor stacks and data are execute-never");
	check(!arm64_hyp_space_lookup(space,rodata,VIRT_MEMORY_READ,&physical)&&physical==rodata,"exception tables are readable in the private space");
	check(arm64_hyp_space_lookup(space,rodata,VIRT_MEMORY_WRITE,&physical)==EACCES,"exception tables are immutable");
	check(arm64_hyp_space_lookup(space,rodata,VIRT_MEMORY_EXECUTE,&physical)==EACCES,"exception tables are execute-never");
	check(arm64_hyp_space_lookup(space,host,VIRT_MEMORY_READ,&physical)==EFAULT,"ordinary host text is absent");
	check(arm64_hyp_space_lookup(space,host_data,VIRT_MEMORY_READ,&physical)==EFAULT,"ordinary host data is absent");
	check(arm64_hyp_space_lookup(space,unowned,VIRT_MEMORY_READ,&physical)==EFAULT,"foreign pinned memory is absent");
	check(
		arm64_hyp_space_lookup(space,arm64_hyp_space_root(space),VIRT_MEMORY_READ,&physical)==EFAULT,
		"private EL2 translation tables are not exposed through their own mappings"
	);
	hyp_info before={0},after={0};
	check(!hyp_get_info(&before),"capture the host execution mode before changing private roots");
	hyp_call_data info={.req={.id=HYP_CALL_INFO}};
	check(
		!arm64_hyp_space_call(space,&info)&&!info.res.error&&info.res.arg0==HYP_ABI_VERSION,
		"coherent shared command and response carry a real INFO call"
	);
	check((info.res.arg3&HYP_ENABLED_MASK)==HYP_ENABLED_MASK,"EL2 really executes with private MMU, instruction cache and data cache enabled");
	check(at(space,code,false,code,false)&&at(space,code,true,0,true),"actual EL2 AT checks readable code and denies code writes");
	check(at(space,own,false,own,false)&&at(space,own,true,own,false),"actual EL2 AT permits its owned context");
	check(at(space,data,false,data,false)&&at(space,data,true,data,false),"actual EL2 AT permits dedicated monitor data");
	check(at(space,host,false,0,true)&&at(space,host_data,true,0,true),"actual EL2 AT denies ordinary host text/data");
	check(at(space,unowned,false,0,true)&&at(space,arm64_hyp_space_root(space),true,0,true),"actual EL2 AT denies foreign backing and its own table pages");
	*(uint64_t*)mm_pinned_data(context)=UINT64_C(0x123456789abcdef0);
	check(guarded_read(space,own,UINT64_C(0x123456789abcdef0),false),"a guarded EL2 load reads its actual owned backing");
	check(
		guarded_read(space,unowned,0,true)&&guarded_read(space,host,0,true)&&guarded_read(space,0,0,true),
		"actual EL2 Data Aborts on foreign, host and zero addresses recover without losing the surrounding scope"
	);
	check(
		at(space,rodata,false,rodata,false)&&at(space,rodata,true,0,true),
		"actual EL2 translation permits exception-table reads and denies writes"
	);
	hyp_call_data unaligned={.req={.id=HYP_CALL_GUARDED_READ}};
	unaligned.req.arg[0]=own+1;
	check(!arm64_hyp_space_call(space,&unaligned)&&unaligned.res.error==EINVAL,"guarded word reads reject misaligned input");
	hyp_call_data unscoped={.req={.id=HYP_CALL_GUARDED_READ}};
	unscoped.req.arg[0]=host;
	check(hyp_call(&unscoped)&&unscoped.res.error==EPERM,"guarded reads cannot expose physical memory outside a private scope");
	for(unsigned i=0;i<16;i++){
		hyp_call_data call={.req={.id=i%2?HYP_CALL_INFO:HYP_CALL_NOP}};
		bool success=!arm64_hyp_space_call(space,&call)&&!call.res.error;
		if(i%2)success=success&&call.res.arg0==HYP_ABI_VERSION;
		else success=success&&!call.res.arg0&&!call.res.arg1;
		check(success,"successive dirty command/response cache lines never reuse an earlier request");
	}
	hyp_call_data denied={.req={.id=HYP_CALL_JUMP}};
	check(!arm64_hyp_space_call(space,&denied)&&denied.res.error==EPERM,"scoped calls cannot perform a nonreturning jump");
	denied.req.id=HYP_CALL_SCOPED;
	check(!arm64_hyp_space_call(space,&denied)&&denied.res.error==EPERM,"scoped calls cannot recursively replace their execution root");
	raw_rejection(space,unowned,0,0,EFAULT);
	raw_rejection(space,code&~(PAGE_SIZE-1),0,0,EFAULT);
	raw_rejection(space,unowned+1,0,0,EINVAL);
	raw_rejection(space,own,unowned,PAGE_SIZE,EFAULT);
	raw_rejection(space,own,0,HYP_SCOPE_CONTEXT_MAX+PAGE_SIZE,EINVAL);
	check(!hyp_get_info(&after)&&before.hcr==after.hcr&&before.sctlr==after.sctlr,"successful and rejected scopes restore legacy monitor state exactly");
	empty=arm64_hyp_space_create(NULL);
	if(check(empty!=NULL,"a command-only execution space needs no CPU context")){
		check(at(empty,own,false,0,true),"a different immutable root never inherits another space's context translation");
		check(at(space,own,false,own,false),"returning to the original space reinstates its owned translation");
	}
	memory=virt_memory_create(32);
	virt_memory_slot slot={.address=0x10000000,.size=PAGE_SIZE,.access=VIRT_MEMORY_READ,.backing=context};
	if(check(memory&&!virt_memory_set_slot(memory,0,&slot),"prepare an independent Stage-2 view inside the EL2 scope")){
		view=virt_memory_acquire(memory);
		stage2=arm64_stage2_create(view);
		if(check(stage2!=NULL,"prepare actual Stage-2 tables while retaining the EL2 context")){
			hyp_call_data call={.req={.id=HYP_CALL_STAGE2_AT}};
			call.req.arg[0]=arm64_stage2_root(stage2);
			call.req.arg[1]=arm64_stage2_control(stage2);
			call.req.arg[2]=slot.address;
			check(
				!arm64_hyp_space_call(space,&call)&&!call.res.error&&!(call.res.arg0&1),
				"Stage-2 translations execute under the private EL2 Stage-1 root"
			);
			call.req.arg[3]=1;
			check(
				!arm64_hyp_space_call(space,&call)&&!call.res.error&&(call.res.arg0&1),
				"a Stage-2 permission fault leaves the private EL2 root intact"
			);
		}
	}
	concurrent_test(space,context,foreign);
	arm64_stage2_unref(stage2);
	stage2=NULL;
	virt_memory_view_unref(view);
	view=NULL;
	virt_memory_unref(memory);
	memory=NULL;
	mm_pinned_unref(context);
	context=NULL;
	check(page_ref_read(phys_to_page(own))>0,"only the private-space ownership keeps the physical CPU context allocated");
	check(at(space,own,true,own,false),"private space retains CPU backing after the caller releases its token");
	arm64_hyp_space_unref(arm64_hyp_space_ref(space));
done:
	arm64_stage2_unref(stage2);
	virt_memory_view_unref(view);
	virt_memory_unref(memory);
	arm64_hyp_space_unref(empty);
	arm64_hyp_space_unref(space);
	mm_pinned_unref(context);
	mm_pinned_unref(foreign);
	log_info("EL2 private space self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(hyp_space,"virt-hyp-space","closed coherent EL2 execution spaces",hyp_space_selftest,SELFTEST_ALLOW_ENOTSUP);
