/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"kexec-test-private.h"

static void invalid_target_tests(kexec_test_fixture*fixture){
	kexec_target saved=fixture->plan->target;
	kexec_test_backend backend={0};
	fixture->plan->target.sp--;
	kexec_check(kexec_plan_prepare(fixture->plan,&kexec_test_ops,&backend)==EINVAL,"unaligned physical continuation stack fails preflight");
	fixture->plan->target=saved;
	fixture->plan->target.pc++;
	kexec_check(kexec_plan_prepare(fixture->plan,&kexec_test_ops,&backend)==EFAULT,"unaligned executable entry fails before backend callbacks");
	fixture->plan->target=saved;
	fixture->plan->target.condition=1;
	kexec_check(kexec_plan_prepare(fixture->plan,&kexec_test_ops,&backend)==EINVAL,"continuation condition field accepts NZCV only");
	fixture->plan->target=saved;
	fixture->plan->resources[0].permissions=KEXEC_MEMORY_READ|KEXEC_MEMORY_WRITE;
	kexec_check(kexec_plan_prepare(fixture->plan,&kexec_test_ops,&backend)==EFAULT,"entry must have an explicitly preserved execute permission");
	fixture->plan->resources[0].permissions=KEXEC_MEMORY_READ|KEXEC_MEMORY_EXECUTE;
	kexec_check(kexec_plan_prepare(fixture->plan,&kexec_test_ops,&backend)==EFAULT,"continuation stack must have explicitly preserved write permission");
	fixture->plan->resources[0].permissions|=KEXEC_MEMORY_WRITE;
	kexec_check(!backend.prepared&&!backend.released,"invalid targets never allocate or quiesce backend resources");
}

void kexec_test_resources(void){
	kexec_test_fixture fixture;
	if(!kexec_check(kexec_fixture_create(&fixture),"create real pinned code and stack backing"))return;
	mm_pinned_region*destination=mm_pinned_alloc(2);
	if(!kexec_check(destination!=NULL,"retain a real relocation destination during tests"))goto done;
	uint64_t base=mm_pinned_phys(destination),retained=mm_pinned_phys(fixture.memory);
	uint8_t source[64];
	memset(source,0x5a,sizeof(source));
	memset(mm_pinned_data(destination),0xc3,mm_pinned_size(destination));
	kexec_check(kexec_plan_get_state(fixture.plan)==KEXEC_PLAN_BUILDING,"new plan begins in its mutable building state");
	kexec_check(kexec_plan_preserve(fixture.plan,fixture.memory,0,PAGE_SIZE,KEXEC_MEMORY_READ)==EEXIST,"reject duplicate or overlapping retained resources");
	kexec_check(kexec_plan_preserve(fixture.plan,fixture.memory,1,PAGE_SIZE,KEXEC_MEMORY_READ)==EINVAL,"preserved ranges must be page aligned");
	kexec_check(kexec_plan_preserve(fixture.plan,fixture.memory,2*PAGE_SIZE,PAGE_SIZE,KEXEC_MEMORY_READ)==EINVAL,"reject preserved ranges outside owned backing");
	kexec_check(
		kexec_plan_stage(fixture.plan,retained,source,sizeof(source),PAGE_SIZE,KEXEC_MEMORY_READ)==EEXIST,
		"staged writes cannot overwrite retained entry or stack"
	);
	kexec_check(kexec_plan_stage(fixture.plan,0,source,sizeof(source),PAGE_SIZE,KEXEC_MEMORY_READ)==EFAULT,"staging rejects an address outside physical RAM");
	kexec_check(kexec_plan_stage(fixture.plan,base+1,source,sizeof(source),PAGE_SIZE,KEXEC_MEMORY_READ)==EINVAL,"staged destinations must be page aligned");
	kexec_check(kexec_plan_stage(fixture.plan,base,source,sizeof(source),PAGE_SIZE,KEXEC_MEMORY_EXECUTE)==EINVAL,"staged executable memory must also be readable");
	int error=kexec_plan_stage(fixture.plan,base,source,sizeof(source),3*PAGE_SIZE,KEXEC_MEMORY_READ|KEXEC_MEMORY_WRITE);
	if(!kexec_check(!error,"snapshot source bytes and reserve a three-page zero-filled extent"))goto done;
	memset(source,0,sizeof(source));
	kexec_check(fixture.plan->segment_count==2&&fixture.plan->staged_bytes==3*PAGE_SIZE,"split non-power-of-two staging without hidden buddy-page overhead");
	size_t resident=0;
	bool snapshot=true,zeros=true;
	for(size_t i=0;i<fixture.plan->segment_count;i++){
		kexec_segment*s=fixture.plan->segments+i;
		const uint8_t*bytes=mm_pinned_data(s->memory);
		resident+=mm_pinned_size(s->memory);
		for(size_t j=0;j<s->size;j++){
			if(!i&&j<sizeof(source))snapshot&=bytes[j]==0x5a;
			else zeros&=bytes[j]==0;
		}
	}
	kexec_check(snapshot&&zeros&&resident==3*PAGE_SIZE,"staging owns the snapshot and zeroes all BSS with exact resident accounting");
	kexec_check(((uint8_t*)mm_pinned_data(destination))[0]==0xc3,"staging leaves the live destination unchanged");
	kexec_check(kexec_plan_stage(fixture.plan,base+PAGE_SIZE,NULL,0,PAGE_SIZE,KEXEC_MEMORY_READ)==EEXIST,"reject overlapping staged targets");
	kexec_check(
		kexec_plan_preserve(fixture.plan,destination,0,PAGE_SIZE,KEXEC_MEMORY_READ)==EEXIST,
		"retained resources cannot overlap an existing relocation target"
	);
	size_t count=SIZE_MAX;
	kexec_check(!kexec_plan_moves(fixture.plan,&count)&&!count,"move views remain unavailable before preparation");
	invalid_target_tests(&fixture);
	kexec_test_backend backend={0};
	if(kexec_check(!kexec_plan_prepare(fixture.plan,&kexec_test_ops,&backend),"prepare a valid staged continuation")){
		kexec_check(backend.views_valid,"preparation callback can read the final immutable move list");
		kexec_check(kexec_plan_stage(fixture.plan,base+3*PAGE_SIZE,NULL,0,PAGE_SIZE,KEXEC_MEMORY_READ)==EBUSY,"ready plans reject further resource mutation");
	}
	/* Drop the creator reference and allocate other memory before reading the pin. */
	mm_pinned_unref(fixture.memory);
	fixture.memory=NULL;
	mm_pinned_region*churn=mm_pinned_alloc(1);
	kexec_check(mm_pinned_phys(fixture.plan->resources[0].memory)==retained,"the plan retains physical code and stack after creator release");
	mm_pinned_unref(churn);
done:
	mm_pinned_unref(destination);
	kexec_fixture_destroy(&fixture);
	kexec_check(!kexec_range_valid(PHY_ADDR_MAX,2)&&!kexec_range_valid(1,0),"physical range validation rejects overflow and empty spans");
	kexec_target invalid={.kind=(kexec_entry_kind)-1,.level=KEXEC_LEVEL_EL1};
	kexec_plan*bad=kexec_plan_create(&invalid);
	kexec_check(!bad&&errno==EINVAL,"entry kinds use named supported values only");
	if(bad)kexec_plan_destroy(bad);
}
