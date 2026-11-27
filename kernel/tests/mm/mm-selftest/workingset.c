/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "mm-selftest-private.h"
#include<kernel/mm/workingset.h>

static void test_workingset_shadow(void){
	workingset ws={};
	workingset small={};
	workingset lifecycle={};
	workingset_mapping mapping={};
	workingset_mapping peer={};
	workingset_mapping lifecycle_mapping={};
	workingset_stats stats;
	workingset_stats small_stats;
	uint64_t generation,eviction_age,refault_age;
	bool hit,activate,recorded;
	check(workingset_init(NULL,4,1)==EINVAL,
		"workingset rejects a missing table");
	check(workingset_init(&ws,3,1)==EINVAL,
		"workingset rejects a table smaller than one set");
	check(workingset_init(&ws,4,0)==EINVAL,
		"workingset rejects an empty node set");
	check(!workingset_init(&ws,8,2),
		"workingset allocates a bounded shadow table");
	if(!ws.slots){
		workingset_destroy(&ws);
		return;
	}
	check(!workingset_mapping_init(&mapping,&ws),
		"workingset publishes a mapping generation");
	check(!workingset_mapping_init(&peer,&ws),
		"workingset keeps a second mapping generation");
	generation=workingset_mapping_generation(&mapping);
	uint64_t peer_generation=workingset_mapping_generation(&peer);
	check(generation!=0&&peer_generation!=0&&generation!=peer_generation,
		"two active mappings receive distinct generations");
	check(!workingset_mapping_rotate(&mapping),
		"a mapping cannot rotate before its discard completes");
	uint64_t discard_generation=generation;
	check(!workingset_mapping_discard_complete(&mapping,discard_generation),
		"a mapping records its own discard completion");
	generation=workingset_mapping_rotate(&mapping);
	check(generation!=0&&generation!=peer_generation&&
		workingset_mapping_generation(&peer)==peer_generation,
		"one mapping rotates without changing its peer generation");
	check(workingset_mapping_discard_complete(&mapping,discard_generation)==EINVAL,
		"a late completion for an old generation is rejected");
	check(!workingset_mapping_rotate(&mapping),
		"a stale completion cannot authorize the next rotation");
	check(!workingset_evict(&ws,generation,6,0,true,&recorded,&eviction_age)&&
		recorded&&eviction_age==0&&workingset_age_read(&ws,0)==1,
		"eviction stores the age before advancing the clock");
	refault_age=workingset_age_read(&ws,0);
	check(!workingset_refault(&ws,generation,6,0,refault_age,4,
		&hit,&activate)&&hit&&activate,
		"an immediate refault observes a one-tick distance");
	check(!workingset_evict(&ws,generation,7,0,true,&recorded,&eviction_age)&&
		recorded&&eviction_age==1,"eligible eviction leaves a shadow");
	check(!workingset_refault(&ws,generation,7,0,eviction_age+1,4,
		&hit,&activate)&&hit&&activate,
		"a short same-node refault promotes the file page");
	check(!workingset_refault(&ws,generation,7,0,eviction_age+1,4,
		&hit,&activate)&&!hit&&!activate,
		"a shadow is consumed by one demand refault");
	check(!workingset_evict(&ws,generation,8,0,false,&recorded,&eviction_age)&&
		!recorded&&eviction_age==2,
		"an ineligible eviction advances age without a shadow");
	check(!workingset_refault(&ws,generation,8,0,eviction_age+1,4,
		&hit,&activate)&&!hit&&!activate,
		"a cold or failed fill cannot refault a shadow");
	check(!workingset_evict(&ws,generation,9,0,true,&recorded,&eviction_age)&&recorded,
		"a second eligible eviction records independently");
	check(!workingset_evict(&ws,generation,9,0,true,&recorded,&eviction_age)&&recorded&&
		eviction_age==4,
		"a repeated eviction keeps the existing shadow");
	check(!workingset_refault(&ws,generation,9,0,eviction_age,1,
		&hit,&activate)&&hit&&activate,
		"a repeated eviction preserves the shadow age");
	check(!workingset_evict(&ws,generation,12,0,true,&recorded,&eviction_age)&&recorded,
		"an active-window boundary fixture records its eviction");
	check(!workingset_refault(&ws,generation,12,0,eviction_age+1,0,
		&hit,&activate)&&hit&&!activate,
		"an empty active window consumes but does not promote");
	check(!workingset_evict(&ws,generation,10,0,true,&recorded,&eviction_age)&&recorded,
		"a cross-node fixture records its eviction");
	check(!workingset_refault(&ws,generation,10,1,eviction_age+1,4,
		&hit,&activate)&&hit&&!activate,
		"a different node cannot promote a refault");
	check(!workingset_refault(&ws,generation+1,10,0,eviction_age+1,4,
		&hit,&activate)&&!hit&&!activate,
		"a changed mapping generation cannot use an old shadow");
	check(!workingset_refault(&ws,generation,10,0,eviction_age,4,
		&hit,&activate)&&!hit&&!activate,
		"an already consumed shadow stays absent");
	check(!workingset_evict(&ws,generation,13,0,true,&recorded,&eviction_age)&&recorded,
		"a distance-boundary fixture records its eviction");
	check(!workingset_refault(&ws,generation,13,0,eviction_age+3,2,
		&hit,&activate)&&hit&&!activate,
		"a refault beyond the active window stays inactive");
	check(workingset_age_advance(&ws,0,UINT64_MAX)==UINT64_MAX,
		"node age saturates instead of wrapping");
	check(!workingset_evict(&ws,generation,11,0,true,&recorded,&eviction_age)&&
		!recorded&&eviction_age==UINT64_MAX,
		"a saturated age disables new shadows");
	check(!workingset_stats_read(&ws,&stats)&&
		stats.shadow_slots_used==0&&stats.shadow_slots_capacity==8&&
		stats.shadow_records_file==7&&
		stats.refault_file==6&&stats.activate_file==3,
		"workingset statistics report consumed shadows and promotions");
	check(workingset_refault(&ws,0,0,2,0,1,&hit,&activate)==EINVAL,
		"workingset rejects a node outside its configured range");
	check(workingset_stats_read(NULL,&stats)==EINVAL,
		"workingset rejects a missing statistics destination");
	check(!workingset_init(&lifecycle,4,1),
		"workingset creates a lifecycle fixture");
	if(lifecycle.slots){
		check(!workingset_mapping_init(&lifecycle_mapping,&lifecycle),
			"lifecycle fixture publishes a mapping generation");
		uint64_t old_generation=workingset_mapping_generation(&lifecycle_mapping);
		uint64_t new_generation;
		check(!workingset_evict(&lifecycle,old_generation,21,0,true,
			&recorded,&eviction_age)&&recorded,
			"lifecycle fixture leaves an old-generation shadow");
		check(!workingset_mapping_rotate(&lifecycle_mapping),
			"rotation before truncate or invalidate discard is rejected");
		check(!workingset_mapping_discard_complete(&lifecycle_mapping,
			old_generation),
			"discard completion authorizes generation rotation");
		new_generation=workingset_mapping_rotate(&lifecycle_mapping);
		check(new_generation!=0&&new_generation!=old_generation,
			"truncate or invalidate publishes a new generation after discard");
		check(!workingset_refault(&lifecycle,new_generation,21,0,
			workingset_age_read(&lifecycle,0),4,&hit,&activate)&&
			!hit&&!activate,
			"a post-discard generation cannot consume an old shadow");
	}
	check(!workingset_init(&small,4,1),
		"workingset creates a single-set collision fixture");
	if(small.slots){
		workingset_mapping small_mapping={};
		check(!workingset_mapping_init(&small_mapping,&small),
			"collision fixture publishes a mapping generation");
		uint64_t small_generation=workingset_mapping_generation(&small_mapping);
		uint64_t small_age;
		for(unsigned i=0;i<5;i++)
			check(!workingset_evict(&small,small_generation,i,0,true,
				&recorded,&eviction_age)&&recorded,
				"a collision fixture records eligible evictions");
		small_age=workingset_age_read(&small,0);
		check(!workingset_refault(&small,small_generation,0,0,small_age,1,&hit,&activate)&&
			!hit&&!activate,
			"a full set drops its oldest shadow");
		check(!workingset_refault(&small,small_generation,4,0,small_age,1,&hit,&activate)&&
			hit&&activate,
			"a full set retains the newest shadow");
		check(!workingset_stats_read(&small,&small_stats)&&
			small_stats.shadow_slots_capacity==4&&
			small_stats.shadow_conflict_drops==1,
			"collision accounting remains bounded");
		workingset_mapping_destroy(&small_mapping);
	}
	workingset_mapping_destroy(&lifecycle_mapping);
	workingset_mapping_destroy(&peer);
	workingset_mapping_destroy(&mapping);
	workingset_destroy(&small);
	workingset_destroy(&lifecycle);
	workingset_destroy(&ws);
}

void test_workingset(void){
	test_workingset_shadow();
}
