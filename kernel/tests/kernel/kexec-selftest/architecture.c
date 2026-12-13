/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"kexec-test-private.h"
#include"../../../kexec/arm64/handoff-private.h"
#include<kernel/soc/cpu-power.h>
#include<reference/sctlr.h>
#include<kernel/mm/arm64-stage1.h>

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

static void el2_format_tests(void){
	kexec_execution_level level;
	kexec_check(!kexec_arm64_preferred_level(&level),"query the physical privilege level from the actual environment");
	kexec_check(level==(kexec_arm64_owns_el2()?KEXEC_LEVEL_EL2:KEXEC_LEVEL_EL1),"an external hypervisor never grants physical EL2");
	kexec_arm64_mmu pending={0};
	kexec_arm64_el2_registers converted={0};
	kexec_check(
		!kexec_arm64_el2_format(&pending,false,&converted)&&converted.hcr==KEXEC_ARM64_HCR_RW&&
		converted.sctlr==KEXEC_ARM64_SCTLR_EL2_MMU_OFF,
		"untranslated EL2 entry disables Stage2 and all old guest traps"
	);
	pending=(kexec_arm64_mmu){
		.apply=true,
		.sctlr=KEXEC_ARM64_SCTLR_MMU_OFF|UINT64_C(0x100d),
		.ttbr0=UINT64_C(0x1234000001234000),
		.tcr=UINT64_C(32)|(UINT64_C(5)<<32)|(UINT64_C(1)<<37),
	};
	kexec_check(
		!kexec_arm64_el2_format(&pending,false,&converted)&&converted.ttbr0==UINT64_C(0x1234000)&&
		(converted.tcr&63)==32&&((converted.tcr>>16)&7)==5&&(converted.tcr&(UINT64_C(1)<<20)),
		"translate EL1 PS/TBI fields to their EL2 positions without retaining an ASID"
	);
	kexec_arm64_el2_registers before=converted;
	pending.ttbr1=UINT64_C(0x9876000);
	kexec_check(
		kexec_arm64_el2_format(&pending,false,&converted)==ENOTSUP&&!memcmp(&before,&converted,sizeof(before)),
		"a non-VHE handoff rejects an active upper range without changing the accepted state"
	);
	kexec_check(
		!kexec_arm64_el2_format(&pending,true,&converted)&&converted.ttbr0==pending.ttbr0&&converted.tcr==pending.tcr&&
		converted.sctlr==pending.sctlr&&(converted.hcr&(KEXEC_ARM64_HCR_E2H|KEXEC_ARM64_HCR_TGE))==
		(KEXEC_ARM64_HCR_E2H|KEXEC_ARM64_HCR_TGE),
		"VHE handoff retains the complete two-range register interpretation"
	);
	pending.sctlr|=UINT64_C(1)<<25;
	kexec_check(kexec_arm64_el2_format(&pending,true,&converted)==ENOTSUP,"reject a non-UEFI endian regime before irreversible entry");
}

static void el2_table_tests(kexec_plan*plan){
	mm_pinned_region*memory=mm_pinned_alloc(1);
	if(!kexec_check(memory!=NULL,"allocate real source tables for EL2 compatibility checks"))return;
	uint64_t*table=mm_pinned_data(memory);
	kexec_arm64_mmu mmu={.apply=true,.sctlr=KEXEC_ARM64_SCTLR_MMU_ENABLE,.ttbr0=mm_pinned_phys(memory),.tcr=39};
	kexec_check(kexec_arm64_el2_tables(plan,&mmu)==EFAULT,"refuse to read a table without a preserved ownership token");
	kexec_arm64_el2_registers selected={.hcr=UINT64_MAX},before=selected;
	kexec_check(
		kexec_arm64_el2_select(plan,&mmu,true,&selected)==EFAULT&&!memcmp(&before,&selected,sizeof(before)),
		"VHE availability cannot bypass missing table ownership or publish a partial regime"
	);
	if(kexec_check(
		!kexec_plan_preserve(plan,memory,0,2*PAGE_SIZE,KEXEC_MEMORY_READ),
		"preserve the actual table backing before validating descriptors"
	)){
		table[0]=UINT64_C(1)|(UINT64_C(1)<<53);
		kexec_check(kexec_arm64_el2_tables(plan,&mmu)==ENOTSUP,"reject an EL1-only PXN policy instead of enabling EL2 execution");
		kexec_check(
			!kexec_arm64_el2_select(plan,&mmu,true,&selected)&&(selected.hcr&KEXEC_ARM64_HCR_E2H),
			"retain VHE when distinct EL1 execution permissions require its descriptor interpretation"
		);
		table[0]|=UINT64_C(1)<<54;
		kexec_check(!kexec_arm64_el2_tables(plan,&mmu),"matching privileged/unprivileged XN remains non-executable at EL2");
		kexec_check(
			!kexec_arm64_el2_select(plan,&mmu,true,&selected)&&selected.hcr==KEXEC_ARM64_HCR_RW&&
			selected.ttbr0==mmu.ttbr0,
			"a VHE-capable CPU keeps independent EL1 and EL2 banks for compatible single-range tables"
		);
		mmu.ttbr1=mmu.ttbr0;
		before=selected;
		kexec_check(
			kexec_arm64_el2_select(plan,&mmu,false,&selected)==ENOTSUP&&!memcmp(&before,&selected,sizeof(before)),
			"an active upper range remains rejected without VHE and leaves the accepted regime intact"
		);
		kexec_check(
			!kexec_arm64_el2_select(plan,&mmu,true,&selected)&&(selected.hcr&KEXEC_ARM64_HCR_E2H)&&selected.tcr==mmu.tcr,
			"a real active upper range still selects the two-range VHE regime"
		);
		mmu.ttbr1=0;
		table[0]=mmu.ttbr0|UINT64_C(3)|(UINT64_C(1)<<59);
		kexec_check(kexec_arm64_el2_tables(plan,&mmu)==ENOTSUP,"hierarchical execution permissions require compatible EL2 interpretation");
		uint64_t*child=(void*)table+PAGE_SIZE;
		child[0]=UINT64_C(3)|(UINT64_C(1)<<53)|(UINT64_C(1)<<54);
		table[0]=(mmu.ttbr0+PAGE_SIZE)|UINT64_C(3);
		mmu.ttbr0|=UINT64_C(1);
		kexec_check(!kexec_arm64_el2_tables(plan,&mmu),"nested tables strip descriptor attributes and root CnP before aligned atomic reads");
	}
	mm_pinned_unref(memory);
}

static uint64_t*map_test_page(mm_pinned_region*memory,unsigned*next,uint64_t address,uint64_t physical){
	uint64_t base=mm_pinned_phys(memory);
	uint64_t*table=mm_pinned_data(memory);
	for(unsigned level=0;level<3;level++){
		uint64_t*entry=table+((address>>(39-9*level))&511U);
		if(!*entry){
			if((size_t)*next*PAGE_SIZE>=mm_pinned_size(memory))return NULL;
			*entry=(base+(size_t)(*next)++*PAGE_SIZE)|UINT64_C(3);
		}
		table=mm_pinned_data(memory)+(size_t)((*entry&UINT64_C(0x0000fffffffff000))-base);
	}
	uint64_t*leaf=table+((address>>12)&511U);
	*leaf=physical|UINT64_C(3)|(UINT64_C(1)<<10)|(UINT64_C(3)<<8);
	return leaf;
}

static void el2_translation_tests(void){
	kexec_test_fixture fixture;
	if(!kexec_check(kexec_fixture_create(&fixture),"create retained EL2 translation-validation resources"))return;
	mm_pinned_region*tables=mm_pinned_alloc(3),*bridge=mm_pinned_alloc(KEXEC_ARM64_ORDER),*destination=mm_pinned_alloc(0);
	if(!kexec_check(tables&&bridge&&destination,"allocate real page tables and an independent transition island"))goto done;
	if(!kexec_check(
		!kexec_plan_preserve(fixture.plan,tables,0,mm_pinned_size(tables),KEXEC_MEMORY_READ),
		"retain every descriptor page before inspecting the future EL2 regime"
	))goto done;
	const kexec_target*target=kexec_plan_target(fixture.plan);
	uint64_t pc=target->pc,sp=target->sp-PAGE_SIZE,island=mm_pinned_phys(bridge);
	unsigned next=1;
	uint64_t*code=map_test_page(tables,&next,pc,pc);
	uint64_t*stack=map_test_page(tables,&next,sp,sp);
	uint64_t*transition=map_test_page(tables,&next,island,island);
	uint64_t*control=map_test_page(tables,&next,island+KEXEC_ARM64_DATA_OFFSET,island+KEXEC_ARM64_DATA_OFFSET);
	if(!kexec_check(code&&stack&&transition&&control,"build independent executable, writable-stack and transition mappings"))goto done;
	kexec_arm64_handoff handoff={.plan=fixture.plan,.memory=bridge};
	kexec_arm64_mmu mmu={
		.apply=true,
		.sctlr=ARM64_STAGE1_SCTLR_RES1|ARM64_STAGE1_SCTLR_M,
		.ttbr0=mm_pinned_phys(tables),
		.tcr=16|ARM64_STAGE1_TCR_EPD1|(UINT64_C(5)<<32),
		.mair=UINT64_C(0xff),
	};
	kexec_arm64_el2_registers selected;
	if(!kexec_check(!kexec_arm64_el2_select(fixture.plan,&mmu,false,&selected),"select the real ordinary EL2 register format"))goto done;
	kexec_check(!kexec_arm64_el2_validate(&handoff,&mmu,&selected),"validate PC, SP and both transition pages in the actual EL2 regime");
	selected.tcr|=ARM64_STAGE1_TCR_EL2_HA;
	kexec_check(
		kexec_arm64_el2_validate(&handoff,&mmu,&selected)==ENOTSUP,
		"EL2 validation rejects hardware descriptor updates that its software walk cannot reproduce"
	);
	selected.tcr&=~ARM64_STAGE1_TCR_EL2_HA;
	*code|=UINT64_C(1)<<54;
	kexec_check(kexec_arm64_el2_validate(&handoff,&mmu,&selected)==EFAULT,"EL2 validation refuses an execute-never continuation");
	*code&=~(UINT64_C(1)<<54);
	*stack|=UINT64_C(1)<<7;
	kexec_check(kexec_arm64_el2_validate(&handoff,&mmu,&selected)==EFAULT,"EL2 validation refuses a read-only continuation stack");
	*stack&=~(UINT64_C(1)<<7);
	*transition|=UINT64_C(1)<<54;
	kexec_check(kexec_arm64_el2_validate(&handoff,&mmu,&selected)==EFAULT,"EL2 validation refuses an unfetchable transition island");
	*transition&=~(UINT64_C(1)<<54);
	uint64_t saved=*control;
	*control=0;
	kexec_check(kexec_arm64_el2_validate(&handoff,&mmu,&selected)==EFAULT,"EL2 validation requires the final register-load record to remain readable");
	*control=saved;
	saved=*code;
	*code=(*code&~UINT64_C(0x0000fffffffff000))|sp;
	kexec_check(
		kexec_arm64_el2_validate(&handoff,&mmu,&selected)==EFAULT,
		"a valid executable mapping to different owned physical bytes cannot replace the checked continuation"
	);
	*code=saved|(UINT64_C(1)<<53);
	kexec_check(!kexec_arm64_el2_validate(&handoff,&mmu,&selected),"ordinary EL2 validation ignores EL1-only PXN");
	kexec_arm64_el2_registers vhe;
	kexec_check(
		!kexec_arm64_el2_format(&mmu,true,&vhe)&&kexec_arm64_el2_validate(&handoff,&mmu,&vhe)==EFAULT,
		"VHE validation retains the EL1-style privileged execute permission"
	);
	*code=saved;
	kexec_check(!kexec_arm64_el2_validate(&handoff,&mmu,&vhe),"the same identity mapping works in the VHE two-range regime");
	uint64_t staged=mm_pinned_phys(destination);
	if(kexec_check(
		!kexec_plan_stage(fixture.plan,staged,mm_pinned_data(tables),PAGE_SIZE,PAGE_SIZE,KEXEC_MEMORY_READ),
		"stage a future root at a physical destination with unrelated current contents"
	)){
		memset(mm_pinned_data(destination),0xff,PAGE_SIZE);
		mmu.ttbr0=staged;
		kexec_check(
			!kexec_arm64_el2_select(fixture.plan,&mmu,false,&selected)&&!kexec_arm64_el2_validate(&handoff,&mmu,&selected),
			"both compatibility selection and EL2 walks inspect relocated source tables rather than stale destination bytes"
		);
	}
done:
	mm_pinned_unref(destination);
	mm_pinned_unref(bridge);
	mm_pinned_unref(tables);
	kexec_fixture_destroy(&fixture);
}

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
	el2_format_tests();
	kexec_test_el2_roots();
	el2_translation_tests();
	kexec_test_cpu_preparation();
	unavailable_control_test();
	kexec_test_fixture fixture;
	if(!kexec_check(kexec_fixture_create(&fixture),"create real ARM64 physical preparation resources"))return;
	el2_table_tests(fixture.plan);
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
	uint64_t vectors=mm_pinned_phys(handoff->memory)+KEXEC_ARM64_VECTOR_OFFSET;
	uint64_t host=arm_read_sctlr_el1().value;
	kexec_check(
		!pending.vbar&&!kexec_arm64_set_mmu(handoff,&pending)&&handoff->mmu.ttbr0==pending.ttbr0&&
		handoff->mmu.vbar==vectors&&
		arm_read_sctlr_el1().value==host,
		"saving deferred MMU state defaults VBAR and cannot modify hardware before machine commit"
	);
	pending.vbar=UINT64_C(0x98765000);
	kexec_check(
		!kexec_arm64_set_mmu(handoff,&pending)&&handoff->mmu.vbar==pending.vbar,
		"an explicit handoff VBAR is preserved"
	);
	kexec_arm64_mmu supplied=pending;
	supplied.vbar=UINT64_C(0x1234800);
	kexec_check(
		!kexec_arm64_set_mmu(handoff,&supplied)&&handoff->mmu.vbar==supplied.vbar,
		"preserve a caller-provided EL1 vector base"
	);
	pending.vbar=0;
	kexec_check(
		!kexec_arm64_set_mmu(handoff,&pending)&&handoff->mmu.vbar==vectors,
		"an empty replacement snapshot drops the previous EL1 vector base"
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
