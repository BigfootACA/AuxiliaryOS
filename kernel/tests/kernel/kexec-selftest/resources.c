/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"kexec-test-private.h"

typedef enum kexec_resource_workload{
	KEXEC_TEST_RESOURCE_PAGES=385,
	KEXEC_TEST_RESOURCE_ORDER=9,
}kexec_resource_workload;

static void large_resource_tests(void){
	kexec_test_fixture fixture;
	if(!kexec_check(kexec_fixture_create(&fixture),"create a scalable retained-resource plan"))return;
	mm_pinned_region*memory=mm_pinned_alloc(KEXEC_TEST_RESOURCE_ORDER);
	if(!kexec_check(memory!=NULL,"allocate real backing for more than128 disjoint retained extents"))goto done;
	uint64_t base=mm_pinned_phys(memory);
	uint8_t*bytes=mm_pinned_data(memory);
	bool preserved=true;
	for(unsigned page=0;page<KEXEC_TEST_RESOURCE_PAGES;page++){
		bytes[(size_t)page*PAGE_SIZE]=(uint8_t)(page^0x5a);
		uint32_t permissions=KEXEC_MEMORY_READ;
		if(page&1U)permissions|=KEXEC_MEMORY_WRITE;
		preserved&=!kexec_plan_preserve(fixture.plan,memory,(size_t)page*PAGE_SIZE,PAGE_SIZE,permissions);
	}
	if(!kexec_check(preserved,"preserve385 real extents across multiple resource-vector growth boundaries"))goto release;
	kexec_check(
		fixture.plan->resource_count==KEXEC_TEST_RESOURCE_PAGES+1&&
		fixture.plan->preserved_bytes==(KEXEC_TEST_RESOURCE_PAGES+2U)*PAGE_SIZE,
		"expanded resource storage accounts every extent and the original entry/stack exactly once"
	);
	kexec_check(
		kexec_plan_covered(fixture.plan,base,KEXEC_TEST_RESOURCE_PAGES*PAGE_SIZE,KEXEC_MEMORY_READ)&&
		!kexec_plan_covered(fixture.plan,base,KEXEC_TEST_RESOURCE_PAGES*PAGE_SIZE,KEXEC_MEMORY_READ|KEXEC_MEMORY_WRITE),
		"expanded coverage joins adjacent readable extents without widening readonly permissions"
	);
	size_t count=fixture.plan->resource_count,retained_bytes=fixture.plan->preserved_bytes;
	kexec_check(
		kexec_plan_preserve(fixture.plan,memory,128U*PAGE_SIZE,PAGE_SIZE,KEXEC_MEMORY_READ)==EEXIST&&
		kexec_plan_stage(fixture.plan,base+256U*PAGE_SIZE,NULL,0,PAGE_SIZE,KEXEC_MEMORY_READ)==EEXIST&&
		kexec_plan_preserve(fixture.plan,memory,0,PAGE_SIZE,KEXEC_MEMORY_EXECUTE)==EINVAL&&
		fixture.plan->resource_count==count&&fixture.plan->preserved_bytes==retained_bytes,
		"failed overlap and permission checks beyond the old boundary preserve existing accounting"
	);
	kexec_test_backend backend={.prepare_error=ENOMEM};
	kexec_check(
		kexec_plan_prepare(fixture.plan,&kexec_test_ops,&backend)==ENOMEM&&
		kexec_plan_get_state(fixture.plan)==KEXEC_PLAN_BUILDING&&fixture.plan->resource_count==count,
		"failed backend preparation leaves all expanded retained resources available for retry"
	);
	backend.prepare_error=0;
	if(!kexec_check(!kexec_plan_prepare(fixture.plan,&kexec_test_ops,&backend),"prepare a continuation with385 extra retained ranges"))goto release;
	kexec_resource*stable=fixture.plan->resources;
	kexec_check(
		kexec_plan_preserve(fixture.plan,memory,KEXEC_TEST_RESOURCE_PAGES*PAGE_SIZE,PAGE_SIZE,KEXEC_MEMORY_READ)==EBUSY&&
		fixture.plan->resources==stable&&fixture.plan->resource_count==count,
		"prepared resource views are immutable and cannot trigger a late vector allocation"
	);
	mm_pinned_unref(memory);
	memory=NULL;
	mm_pinned_region*churn=mm_pinned_alloc(KEXEC_TEST_RESOURCE_ORDER);
	bool contents=true;
	for(unsigned page=0;page<KEXEC_TEST_RESOURCE_PAGES;page++){
		kexec_resource*resource=fixture.plan->resources+page+1;
		const uint8_t*retained=mm_pinned_data(resource->memory)+resource->offset;
		contents&=mm_pinned_phys(resource->memory)+resource->offset==base+(size_t)page*PAGE_SIZE&&
			*retained==(uint8_t)(page^0x5a);
	}
	kexec_check(contents,"every real resource pin retains its original bytes after creator release and allocator churn");
	mm_pinned_unref(churn);
	kexec_check(!kexec_plan_cancel(fixture.plan)&&fixture.plan->resource_count==count,"cancellation retains expanded pins until plan destruction");
release:
	mm_pinned_unref(memory);
done:
	kexec_fixture_destroy(&fixture);
}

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
	large_resource_tests();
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
		kexec_staged_segment*s=fixture.plan->segments+i;
		const uint8_t*bytes=mm_pinned_data(s->memory);
		resident+=mm_pinned_size(s->memory);
		for(size_t j=0;j<s->size;j++){
			if(!i&&j<sizeof(source))snapshot&=bytes[j]==0x5a;
			else zeros&=bytes[j]==0;
		}
	}
	kexec_check(snapshot&&zeros&&resident==3*PAGE_SIZE,"staging owns the snapshot and zeroes all BSS with exact resident accounting");
	kexec_check(((uint8_t*)mm_pinned_data(destination))[0]==0xc3,"staging leaves the live destination unchanged");
	const uint8_t*pending=kexec_plan_source(fixture.plan,base,sizeof(source),KEXEC_MEMORY_READ);
	kexec_check(
		pending&&pending[0]==0x5a&&pending!=(uint8_t*)mm_pinned_data(destination),
		"source inspection reads the immutable staged bytes instead of the live physical destination"
	);
	kexec_check(
		kexec_plan_source(fixture.plan,retained,PAGE_SIZE,KEXEC_MEMORY_READ)==mm_pinned_data(fixture.memory),
		"source inspection borrows the real backing of a retained range"
	);
	kexec_check(
		!kexec_plan_source(fixture.plan,base,sizeof(source),KEXEC_MEMORY_READ|KEXEC_MEMORY_EXECUTE)&&
		!kexec_plan_source(fixture.plan,base+3*PAGE_SIZE,1,KEXEC_MEMORY_READ),"source inspection rejects missing permissions and unowned destinations"
	);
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
