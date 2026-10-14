/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"kexec-test-private.h"

static void execute_moves(kexec_plan*plan){
	for(size_t i=0;i<plan->move_count;i++){
		const kexec_move*move=plan->moves+i;
		memmove((void*)mm_phys_to_virt(move->destination),(void*)mm_phys_to_virt(move->source),move->size);
	}
}

static bool filled(mm_pinned_region*memory,uint8_t expected){
	const uint8_t*data=mm_pinned_data(memory);
	for(size_t i=0;i<mm_pinned_size(memory);i++)if(data[i]!=expected)return false;
	return true;
}

static void dependency_test(bool cycle,bool downstream){
	kexec_test_fixture fixture;
	if(!kexec_check(kexec_fixture_create(&fixture),"create isolated move dependency plan"))return;
	mm_pinned_region*a=mm_pinned_alloc(0),*b=mm_pinned_alloc(downstream?1:0),*c=mm_pinned_alloc(downstream?1:0),*d=mm_pinned_alloc(0);
	if(!kexec_check(a&&b&&c&&d,"allocate real independent source and destination buffers"))goto done;
	memset(mm_pinned_data(a),0x11,PAGE_SIZE);
	memset(mm_pinned_data(b),0x22,mm_pinned_size(b));
	memset(mm_pinned_data(c),0x33,mm_pinned_size(c));
	memset(mm_pinned_data(d),0x44,PAGE_SIZE);
	uint32_t permissions=KEXEC_MEMORY_READ|KEXEC_MEMORY_WRITE;
	/* Internal construction makes physical dependency graphs deterministic. */
	if(downstream){
		/* All destinations are disjoint and page aligned. The first source has
		 * no incoming dependency, although its destination is blocked by a cycle. */
		fixture.plan->segments[0]=(kexec_staged_segment){mm_pinned_ref(d),mm_pinned_phys(b)+PAGE_SIZE,PAGE_SIZE,permissions};
		fixture.plan->segments[1]=(kexec_staged_segment){mm_pinned_ref(b),mm_pinned_phys(c),2*PAGE_SIZE,permissions};
		fixture.plan->segments[2]=(kexec_staged_segment){mm_pinned_ref(c),mm_pinned_phys(b),PAGE_SIZE,permissions};
		fixture.plan->segment_count=3;
	}else{
		fixture.plan->segments[0]=(kexec_staged_segment){mm_pinned_ref(a),mm_pinned_phys(b),PAGE_SIZE,permissions};
		fixture.plan->segments[1]=(kexec_staged_segment){mm_pinned_ref(b),mm_pinned_phys(cycle?a:c),PAGE_SIZE,permissions};
		fixture.plan->segment_count=2;
	}
	kexec_test_backend backend={0};
	if(!kexec_check(!kexec_plan_prepare(fixture.plan,&kexec_test_ops,&backend),"order source dependencies and resolve cycles before quiescing"))goto done;
	kexec_check(filled(a,0x11)&&filled(b,0x22)&&filled(c,0x33)&&filled(d,0x44),"move planning never writes a live destination");
	kexec_check(fixture.plan->move_count==fixture.plan->segment_count,"every staged segment appears exactly once in the move plan");
	execute_moves(fixture.plan);
	if(downstream){
		const uint8_t*data=mm_pinned_data(b);
		bool pages=true;
		for(size_t i=0;i<2*PAGE_SIZE;i++)pages&=data[i]==(i<PAGE_SIZE?0x33:0x44);
		kexec_check(pages&&filled(c,0x22),"a downstream first segment cannot prevent an independent cycle from being resolved");
	}else if(cycle)kexec_check(filled(a,0x22)&&filled(b,0x11),"cycle scratch preserves both original full-page payloads");
	else kexec_check(filled(b,0x11)&&filled(c,0x22),"copy the dependent original source before overwriting it");
done:
	kexec_fixture_destroy(&fixture);
	mm_pinned_unref(a);
	mm_pinned_unref(b);
	mm_pinned_unref(c);
	mm_pinned_unref(d);
}

void kexec_test_moves(void){
	dependency_test(false,false);
	dependency_test(true,false);
	dependency_test(true,true);
}
