/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/tests/selftest.h>
#include"kexec-test-private.h"
#include<kernel/mm/inventory-capture.h>
#include<kernel/soc/cpu.h>
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>
#include<platform.h>

static int backend_prepare(kexec_plan*plan,void*context){
	kexec_test_backend*backend=context;
	backend->prepared++;
	size_t count=SIZE_MAX;
	backend->views_valid=kexec_plan_target(plan)&&kexec_plan_moves(plan,&count)&&count!=SIZE_MAX;
	backend->reentrant=kexec_plan_cancel(plan)==EBUSY&&kexec_plan_destroy(plan)==EBUSY;
	if(backend->entered)complete(backend->entered);
	if(backend->resume)while(wait_for_completion(backend->resume)==EINTR){
	}
	return backend->prepare_error;
}

static int backend_quiesce(kexec_plan*plan,void*context){
	kexec_test_backend*backend=context;
	backend->quiesced++;
	backend->reentrant&=kexec_plan_cancel(plan)==EBUSY&&kexec_plan_quiesce(plan)==EBUSY;
	return backend->quiesce_error;
}

static void backend_rollback(kexec_plan*plan,void*context){
	kexec_test_backend*backend=context;
	backend->rolled_back++;
	backend->reentrant&=kexec_plan_cancel(plan)==EBUSY;
}

static void backend_release(kexec_plan*plan,void*context){
	kexec_test_backend*backend=context;
	backend->released++;
	backend->reentrant&=kexec_plan_cancel(plan)==EBUSY;
}

static void backend_commit(kexec_plan*plan,void*context){
	(void)plan;
	(void)context;
	panic("test-only backend must never perform a machine handoff");
}

const kexec_backend_ops kexec_test_ops={
	.name="kexec-test-only",
	.capabilities=KEXEC_BACKEND_ARM64_IMAGE|KEXEC_BACKEND_ARM64_CONTINUATION|KEXEC_BACKEND_EL1|KEXEC_BACKEND_EL2|
		KEXEC_BACKEND_STOP_CPUS|KEXEC_BACKEND_STOP_DMA|KEXEC_BACKEND_STOP_TASKS|KEXEC_BACKEND_STOP_IRQS|KEXEC_BACKEND_MMU_OFF,
	.prepare=backend_prepare,
	.quiesce=backend_quiesce,
	.rollback=backend_rollback,
	.release=backend_release,
	.commit=backend_commit,
};

void kexec_test_transactions(void){
	kexec_test_fixture fixture;
	if(!kexec_check(kexec_fixture_create(&fixture),"create a plan for rollback and arbitration tests"))return;
	kexec_test_backend backend={.prepare_error=ENOMEM};
	kexec_check(kexec_plan_prepare(fixture.plan,NULL,NULL)==ENOTSUP,"no backend fails before machine state changes");
	kexec_backend_ops incomplete=kexec_test_ops;
	incomplete.capabilities&=~KEXEC_BACKEND_STOP_DMA;
	kexec_check(kexec_plan_prepare(fixture.plan,&incomplete,&backend)==ENOTSUP,"reject a backend lacking DMA shutdown capability");
	incomplete=kexec_test_ops;
	incomplete.rollback=NULL;
	kexec_check(kexec_plan_prepare(fixture.plan,&incomplete,&backend)==ENOTSUP,"reversible quiesce requires a rollback implementation");
	kexec_check(!backend.prepared&&!backend.quiesced&&!backend.released,"capability and callback checks have no backend side effects");
	kexec_check(kexec_plan_quiesce(fixture.plan)==EBUSY,"quiescing requires a successfully prepared plan");
	kexec_check(kexec_plan_prepare(fixture.plan,&kexec_test_ops,&backend)==ENOMEM,"propagate allocation-only preparation failure");
	kexec_check(
		backend.prepared==1&&backend.released==1&&!backend.rolled_back&&!backend.quiesced,
		"partial preparation releases resources without hardware rollback"
	);
	kexec_check(
		kexec_plan_get_state(fixture.plan)==KEXEC_PLAN_BUILDING&&!fixture.plan->active,
		"failed preparation returns to building and releases global arbitration"
	);
	size_t count=SIZE_MAX;
	kexec_check(!kexec_plan_moves(fixture.plan,&count)&&!count,"failed preparation invalidates borrowed move views");
	backend.prepare_error=0;
	backend.quiesce_error=EIO;
	kexec_check(!kexec_plan_prepare(fixture.plan,&kexec_test_ops,&backend),"retry preparation after resource failure");
	kexec_target refreshed=*kexec_plan_target(fixture.plan);
	refreshed.registers[0]=UINT64_C(0x123456789abcde00);
	kexec_check(
		!kexec_plan_update_target(fixture.plan,&refreshed)&&fixture.plan->target.registers[0]==refreshed.registers[0],
		"a prepared continuation can accept freshly captured registers without new allocation"
	);
	refreshed.pc=UINT64_C(0xdead0000);
	kexec_check(
		kexec_plan_update_target(fixture.plan,&refreshed)==EFAULT&&fixture.plan->target.pc!=refreshed.pc,
		"an invalid refreshed entry leaves the original prepared target intact"
	);
	refreshed=*kexec_plan_target(fixture.plan);
	refreshed.level=KEXEC_LEVEL_EL2;
	kexec_check(kexec_plan_update_target(fixture.plan,&refreshed)==EINVAL,"a prepared backend cannot silently change exception level");
	kexec_check(kexec_plan_quiesce(fixture.plan)==EIO,"propagate partial hardware quiesce failure");
	kexec_check(backend.rolled_back==1&&backend.released==2&&backend.quiesced==1,"rollback partial quiesce before releasing backend resources");
	kexec_check(kexec_plan_get_state(fixture.plan)==KEXEC_PLAN_BUILDING&&!fixture.plan->active,"quiesce failure permits retry and another machine request");
	backend.quiesce_error=0;
	kexec_check(
		!kexec_plan_prepare(fixture.plan,&kexec_test_ops,&backend)&&!kexec_plan_quiesce(fixture.plan),
		"prepare and reversibly quiesce a valid continuation"
	);
	kexec_check(kexec_plan_get_state(fixture.plan)==KEXEC_PLAN_QUIESCED&&fixture.plan->active,"quiesced request retains exclusive machine ownership");
	kexec_check(!kexec_plan_cancel(fixture.plan),"cancel reversibly quiesced request");
	kexec_check(backend.rolled_back==2&&backend.released==3,"successful quiesce cancellation rolls back once before release");
	kexec_check(backend.reentrant&&backend.views_valid,"callbacks run without core locks and reject nested mutation safely");
	kexec_check(!kexec_plan_cancel(fixture.plan)&&backend.released==3&&backend.rolled_back==2,"repeated cancellation is idempotent");
	kexec_check(kexec_plan_prepare(fixture.plan,&kexec_test_ops,&backend)==EBUSY,"cancelled requests cannot be reused accidentally");
	kexec_fixture_destroy(&fixture);
}

typedef struct concurrent_request{
	kexec_plan*plan;
	kexec_test_backend backend;
	completion entered;
	completion resume;
	int result;
}concurrent_request;

static int prepare_worker(void*context){
	concurrent_request*request=context;
	request->result=kexec_plan_prepare(request->plan,&kexec_test_ops,&request->backend);
	return 0;
}

void kexec_test_concurrent(void){
	kexec_test_fixture first={0},second={0};
	concurrent_request request={.result=EINPROGRESS};
	task*worker=NULL;
	if(!kexec_check(kexec_fixture_create(&first)&&kexec_fixture_create(&second),"create independent competing handoff requests"))goto done;
	completion_init(&request.entered,"kexec-test-entered");
	completion_init(&request.resume,"kexec-test-resume");
	request.plan=first.plan;
	request.backend.entered=&request.entered;
	request.backend.resume=&request.resume;
	worker=task_create_kernel_ex("kexec-prepare-test",prepare_worker,&request,TASK_PRIORITY_DEFAULT,false);
	if(!kexec_check(worker!=NULL,"create real competing kernel preparation thread"))goto done;
	if(!kexec_check(!task_start(worker),"start competing kernel preparation thread")){
		task_free(worker);
		worker=NULL;
		goto done;
	}
	bool entered=!selftest_wait_completion(&request.entered);
	kexec_check(entered,"preparation suspends inside a backend callback with IRQs and scheduling available");
	kexec_test_backend rival={0};
	if(entered){
		kexec_check(kexec_plan_cancel(first.plan)==EBUSY,"another thread cannot cancel an in-flight preparation");
		kexec_check(kexec_plan_prepare(second.plan,&kexec_test_ops,&rival)==EBUSY&&!rival.prepared,"only one whole-machine request can prepare at a time");
	}
	complete(&request.resume);
	kexec_check(!task_join(worker,NULL)&&!request.result,"suspended preparation resumes without lock dependency");
	worker=NULL;
	kexec_check(!kexec_plan_cancel(first.plan),"release first request's global reservation");
	kexec_check(!kexec_plan_prepare(second.plan,&kexec_test_ops,&rival),"competing request can prepare after the first cancellation");
done:
	kexec_fixture_destroy(&first);
	kexec_fixture_destroy(&second);
}

typedef struct inventory_holder{
	kexec_test_backend backend;
	bool held;
}inventory_holder;

/* Hold the inventory across the backend's quiesce, as an allocation on another CPU may. */
static int hold_inventory(void*context){
	inventory_holder*holder=context;
	mm_inventory_capture_guard guard;
	while(!mm_inventory_capture_begin(&guard))task_yield();
	__atomic_store_n(&holder->held,true,__ATOMIC_RELEASE);
	uint64_t deadline=timer_read_milliseconds()+2000;
	while(!__atomic_load_n(&holder->backend.quiesced,__ATOMIC_ACQUIRE)&&timer_read_milliseconds()<deadline)cpu_relax();
	deadline=timer_read_milliseconds()+10;
	while(timer_read_milliseconds()<deadline)cpu_relax();
	mm_inventory_capture_end(&guard);
	return 0;
}

void kexec_test_inventory_contention(void){
	kexec_test_fixture fixture={0};
	inventory_holder holder={0};
	cpumask_t saved,local,remote;
	cpu*current=cpu_get_current(),*other=NULL;
	task*worker=NULL;
	for(size_t i=0;i<CPU_MAX_COUNT&&!other;i++){
		cpu*c=cpus_virt_map[i];
		if(c&&c!=current&&c->status==CPU_RUNNING)other=c;
	}
	if(!other){
		log_debug("kexec inventory contention test skipped without SMP");
		return;
	}
	cpumask_zero(&local);
	cpumask_set(&local,(unsigned)current->index);
	cpumask_zero(&remote);
	cpumask_set(&remote,(unsigned)other->index);
	if(!kexec_check(!sched_task_get_affinity(task_current(),&saved)&&!sched_task_set_affinity(task_current(),&local),
		"keep the quiescing task away from the inventory holder"))return;
	if(!kexec_check(kexec_fixture_create(&fixture),"create a plan for the inventory contention test"))goto done;
	kexec_plan_track_physical_reservation_generation(fixture.plan,mm_phy_reservation_generation());
	if(!kexec_check(!kexec_plan_prepare(fixture.plan,&kexec_test_ops,&holder.backend),"prepare the inventory contention plan"))goto done;
	worker=task_create_kernel_ex("kexec-inventory",hold_inventory,&holder,TASK_PRIORITY_DEFAULT,false);
	if(!kexec_check(worker&&!sched_task_set_affinity(worker,&remote)&&!task_start(worker),"start the inventory holder")){
		if(worker)task_free(worker);
		goto done;
	}
	while(!__atomic_load_n(&holder.held,__ATOMIC_ACQUIRE))task_yield();
	int error=kexec_plan_quiesce(fixture.plan);
	kexec_check(!task_join(worker,NULL),"join the inventory holder");
	kexec_check(!error,"quiesce waits out another CPU's hold on the memory inventory");
done:
	kexec_fixture_destroy(&fixture);
	(void)sched_task_set_affinity(task_current(),&saved);
}

static bool stage_synthetic_target(kexec_plan*plan,uint64_t target){
	mm_pinned_region*destination=mm_pinned_alloc(0);
	uint8_t source='R';
	if(!destination)return false;
	int error=kexec_plan_stage(plan,mm_pinned_phys(destination),&source,1,PAGE_SIZE,
		KEXEC_MEMORY_READ|KEXEC_MEMORY_WRITE);
	mm_pinned_unref(destination);
	if(error||plan->segment_count!=1)return false;
	plan->segments[0].target=target;
	return true;
}

void kexec_test_reservation_commit(void){
	const uint64_t sealed=UINT64_C(0x10000000000);
	const uint64_t existing=UINT64_C(0x20000000000);
	const uint64_t unrelated=UINT64_C(0x30000000000);
	kexec_test_fixture first={0},second={0};
	kexec_test_backend first_backend={0},second_backend={0};
	if(!kexec_check(
		kexec_fixture_create(&first)&&kexec_fixture_create(&second),
		"create commit reservation fixtures"
	))goto done;
	if(!kexec_check(
		stage_synthetic_target(first.plan,sealed),
		"stage the first synthetic reservation target"
	))goto done;
	kexec_plan_track_reserved_generation(first.plan,kexec_reserved_generation());
	if(!kexec_check(!kexec_plan_prepare(first.plan,&kexec_test_ops,&first_backend),
		"prepare the first reservation race plan"))goto done;
	kexec_check(!kexec_plan_quiesce(first.plan),"quiesce a plan before sealing its targets");
	kexec_check(
		kexec_reserve_physical(unrelated,PAGE_SIZE)==EBUSY,
		"a tracked sealed plan blocks every new reservation"
	);
	kexec_check(
		kexec_reserve_physical(sealed,PAGE_SIZE)==EBUSY,
		"a quiesced plan rejects a newly overlapping reservation"
	);
	kexec_check(!kexec_plan_cancel(first.plan),"cancel unseals quiesced reservation targets");
	if(!kexec_check(stage_synthetic_target(second.plan,existing),
		"stage the second synthetic reservation target"))goto done;
	kexec_check(!kexec_reserve_physical(existing,PAGE_SIZE),"reserve an already staged destination");
	if(!kexec_check(!kexec_plan_prepare(second.plan,&kexec_test_ops,&second_backend),
		"prepare the second reservation race plan"))goto done;
	kexec_check(
		kexec_plan_quiesce(second.plan)==EADDRINUSE&&
		kexec_plan_get_state(second.plan)==KEXEC_PLAN_BUILDING&&
		second_backend.rolled_back==1&&second_backend.released==1,
		"quiesce rejects an overlapping reservation and rolls the backend back"
	);
done:
	kexec_fixture_destroy(&first);
	kexec_fixture_destroy(&second);
}
