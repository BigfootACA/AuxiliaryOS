/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"kexec-test-private.h"
#include"../../../kexec/arm64/handoff-private.h"
#include<kernel/soc/cpu-power.h>
#include<reference/sctlr.h>

typedef struct architecture_fixture{
	kexec_arm64_handoff*handoff;
	bool rejected_invalid;
	int allocation_error;
}architecture_fixture;

static int architecture_prepare(kexec_plan*plan,void*context){
	architecture_fixture*fixture=context;
	fixture->rejected_invalid=!kexec_plan_control_alloc(plan,MAX_ORDER)&&errno==EINVAL;
	int error=kexec_arm64_prepare(plan,&fixture->handoff);
	return error?:fixture->allocation_error;
}

static void architecture_release(kexec_plan*plan,void*context){
	(void)plan;
	architecture_fixture*fixture=context;
	kexec_arm64_release(fixture->handoff);
	fixture->handoff=NULL;
}

static int architecture_quiesce(kexec_plan*plan,void*context){
	(void)plan;
	(void)context;
	return 0;
}

static void architecture_rollback(kexec_plan*plan,void*context){
	(void)plan;
	(void)context;
}

static bool valid_identity(kexec_arm64_handoff*handoff){
	uint64_t base=mm_pinned_phys(handoff->memory);
	mmu_table*root=mm_pinned_data(handoff->memory)+KEXEC_ARM64_TABLE_OFFSET;
	for(unsigned offset=0;offset<KEXEC_ARM64_MEMORY_SIZE;offset+=PAGE_SIZE){
		uint8_t level=0;
		table_desc*entry=mmu_lookup_map_in(root,base+offset,&level);
		bool execute=offset==0||offset==KEXEC_ARM64_VECTOR_OFFSET;
		if(!entry||!entry->valid||level!=3||ADDR_FROM_PAGE(entry->page)!=base+offset)return false;
		if(entry->block.priv_noexec==execute||entry->block.unwritable!=execute||!entry->block.unpriv_noexec)return false;
	}
	uint8_t level=0;
	return !mmu_lookup_map_in(root,base-PAGE_SIZE,&level)&&!mmu_lookup_map_in(root,base+KEXEC_ARM64_MEMORY_SIZE,&level);
}

extern void kexec_test_cpu_preparation(void);

static void unavailable_control_test(void){
	kexec_plan*blocked=zalloc(sizeof(*blocked));
	if(!kexec_check(blocked!=NULL,"prepare exclusion ranges for the control allocation failure case"))return;
	memory_map range;
	for(size_t i=0;mm_get_phy_map_item(&range,MEM_UNKNOWN,i);i++){
		if(range.type!=MEM_KERNEL&&range.type!=MEM_HEAP&&range.type!=MEM_AVAILABLE)continue;
		if(blocked->segment_count==KEXEC_SEGMENT_LIMIT)break;
		blocked->segments[blocked->segment_count++]=(kexec_staged_segment){.target=range.base,.size=range.size};
	}
	mm_pinned_region*memory=kexec_alloc_outside_targets(blocked,0);
	kexec_check(!memory&&errno==ENOMEM,"refuse relocation control memory when every RAM bank would be overwritten");
	mm_pinned_unref(memory);
	free(blocked);
	memory=mm_pinned_alloc(0);
	kexec_check(memory!=NULL,"failed exclusion search returns rejected candidates to the allocator");
	mm_pinned_unref(memory);
}

void kexec_test_architecture(void){
	kexec_test_cpu_preparation();
	unavailable_control_test();
	kexec_test_fixture fixture;
	if(!kexec_check(kexec_fixture_create(&fixture),"create real ARM64 physical preparation resources"))return;
	mm_pinned_region*destination=mm_pinned_alloc(0);
	if(!kexec_check(destination!=NULL,"reserve a real staged physical destination"))goto done;
	uint64_t base=mm_pinned_phys(destination);
	uint32_t marker=UINT32_C(0x12345678);
	kexec_check(!kexec_plan_control_alloc(fixture.plan,0)&&errno==EBUSY,"control allocations require an in-flight backend preparation");
	int error=kexec_plan_stage(fixture.plan,base,&marker,sizeof(marker),PAGE_SIZE,KEXEC_MEMORY_READ|KEXEC_MEMORY_WRITE);
	if(!kexec_check(!error,"stage data for an immutable architecture control snapshot"))goto done;
	kexec_backend_ops ops=kexec_test_ops;
	ops.prepare=architecture_prepare;
	ops.release=architecture_release;
	ops.rollback=architecture_rollback;
	ops.quiesce=NULL;
	architecture_fixture architecture={.allocation_error=ENOMEM};
	kexec_check(
		kexec_plan_prepare(fixture.plan,&ops,&architecture)==ENOTSUP&&!architecture.handoff,
		"architecture component alone is not a complete shutdown backend"
	);
	ops.quiesce=architecture_quiesce;
	kexec_check(
		kexec_plan_prepare(fixture.plan,&ops,&architecture)==ENOMEM&&!architecture.handoff,
		"failed backend preparation releases its physical control block"
	);
	kexec_check(kexec_plan_get_state(fixture.plan)==KEXEC_PLAN_BUILDING,"physical preparation failure remains retryable");
	architecture.allocation_error=0;
	bool prepared=!kexec_plan_prepare(fixture.plan,&ops,&architecture)&&architecture.handoff;
	if(!kexec_check(prepared,"prepare the full retained ARM64 code/control/table/stack block"))goto done;
	kexec_arm64_handoff*handoff=architecture.handoff;
	kexec_check(kexec_arm64_memory(handoff)==handoff->memory,"borrow the retained transition island for final mapping validation");
	kexec_arm64_mmu pending={.apply=true,.sctlr=KEXEC_ARM64_SCTLR_MMU_OFF,.ttbr0=UINT64_C(0x1234000)};
	uint64_t host=arm_read_sctlr_el1().value;
	kexec_check(
		!kexec_arm64_set_mmu(handoff,&pending)&&handoff->mmu.ttbr0==pending.ttbr0&&arm_read_sctlr_el1().value==host,
		"saving deferred MMU state cannot modify hardware before machine commit"
	);
	kexec_check(
		kexec_arm64_set_mmu(NULL,&pending)==EINVAL&&kexec_arm64_set_mmu(handoff,NULL)==EINVAL,
		"reject incomplete architecture MMU snapshots"
	);
	kexec_target original=*kexec_plan_target(fixture.plan),translated=original;
	translated.translated=true;
	translated.physical_pc=translated.pc;
	translated.physical_sp=translated.sp;
	translated.pc+=UINT64_C(1)<<40;
	translated.sp+=UINT64_C(1)<<40;
	kexec_check(
		kexec_plan_update_target(fixture.plan,&translated)==ENOTSUP,
		"translated continuations require a backend that restores the MMU"
	);
	ops.capabilities|=KEXEC_BACKEND_ARM64_MMU;
	translated.physical_pc=UINT64_C(0x1234000);
	kexec_check(
		kexec_plan_update_target(fixture.plan,&translated)==EFAULT,
		"virtual entry addresses cannot bypass physical retained-resource validation"
	);
	translated.physical_pc=original.pc;
	kexec_check(!kexec_plan_update_target(fixture.plan,&translated),"validate translated PC and stack against their preserved physical backing");
	kexec_check(kexec_arm64_set_mmu(handoff,&pending)==EINVAL,"an MMU-off snapshot cannot return to a translated continuation");
	kexec_check(!kexec_plan_update_target(fixture.plan,&original),"restore the untranslated test continuation");
	kexec_arm64_control*control=mm_pinned_data(handoff->memory)+KEXEC_ARM64_DATA_OFFSET;
	kexec_check(architecture.rejected_invalid,"invalid buddy order is rejected before allocating control memory");
	kexec_check(mm_pinned_size(handoff->memory)==KEXEC_ARM64_MEMORY_SIZE,"physical entry block has a bounded complete allocation");
	kexec_check(
		!kexec_ranges_overlap(base,PAGE_SIZE,mm_pinned_phys(handoff->memory),KEXEC_ARM64_MEMORY_SIZE),
		"identity root, code, context and stack survive every destination write"
	);
	kexec_check(valid_identity(handoff),"identity root maps only retained pages with code read-only and data non-executable");
	kexec_check(
		!memcmp(&control->target,kexec_plan_target(fixture.plan),sizeof(control->target)),
		"copy the complete guest continuation into physical storage"
	);
	size_t count=0;
	const kexec_move*moves=kexec_plan_moves(fixture.plan,&count);
	kexec_check(
		control->move_count==count&&count==1&&!memcmp(control->moves,moves,count*sizeof(*moves)),
		"copy ordered source moves without borrowing the host plan after MMU-off"
	);
	size_t code_size=kexec_arm64_trampoline_end-kexec_arm64_trampoline_start;
	kexec_check(
		!memcmp(mm_pinned_data(handoff->memory),kexec_arm64_trampoline_start,code_size),
		"copied entry code is an exact position-independent instruction snapshot"
	);
	kexec_check(!kexec_plan_cancel(fixture.plan)&&!architecture.handoff,"cancelling a ready plan releases its architecture backing");
done:
	mm_pinned_unref(destination);
	kexec_fixture_destroy(&fixture);
}

void kexec_test_cpu_preparation(void){
	cpu_shutdown_plan*plan=cpu_shutdown_prepare();
	sched_handoff*handoff=sched_handoff_prepare();
	size_t count=0;
	for(size_t i=1;i<ARRAY_SIZE(cpus_virt_map);i++)if(cpus_virt_map[i]&&cpus_virt_map[i]->status==CPU_RUNNING)count++;
	if(!kexec_check(plan&&handoff,"prepare immutable CPU shutdown snapshots and an inactive scheduler token"))goto done;
	kexec_check(cpu_shutdown_count(plan)==count,"capture every currently running secondary CPU");
	kexec_check(!cpu_shutdown_arm(plan,handoff),"arm a prepared CPU_OFF callback without stopping any CPU");
	kexec_check(cpu_shutdown_destroy(plan)==EBUSY,"retain callback data while its scheduler token can still be activated");
	kexec_check(cpu_shutdown_execute(plan,1000)!=0,"a prepared token cannot issue irreversible CPU_OFF operations");
	bool running=true;
	for(size_t i=1;i<ARRAY_SIZE(cpus_virt_map);i++)if(cpus_virt_map[i])running&=cpus_virt_map[i]->status==CPU_RUNNING;
	kexec_check(running,"preparation and premature-execute rejection leave APs running");
done:
	if(handoff)(void)sched_handoff_cancel(handoff);
	if(plan)kexec_check(!cpu_shutdown_destroy(plan),"release CPU snapshots after cancellation");
	if(handoff)kexec_check(!sched_handoff_destroy(handoff),"release the cancelled shutdown callback owner");
}
