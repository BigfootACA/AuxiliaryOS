/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/workingset.h>

#define WORKINGSET_WAYS 4
#define WORKINGSET_MAX_STRIPES 8

struct workingset_slot{
	uint64_t generation;
	uint64_t index;
	uint64_t eviction_age;
	uint64_t sequence;
	unsigned nid;
	bool used;
};

static uint64_t mix(uint64_t value){
	value^=value>>30;
	value*=UINT64_C(0xbf58476d1ce4e5b9);
	value^=value>>27;
	value*=UINT64_C(0x94d049bb133111eb);
	return value^(value>>31);
}

static size_t set_for(const workingset*ws,uint64_t generation,uint64_t index){
	return (size_t)mix(generation^mix(index+UINT64_C(0x9e3779b97f4a7c15)))&
		(ws->set_count-1);
}

static workingset_slot*slot_at(const workingset*ws,size_t set,size_t way){
	return &ws->slots[set*WORKINGSET_WAYS+way];
}

static uint64_t next_sequence(workingset*ws){
	uint64_t value;
	spinlock_lock(&ws->sequence_lock);
	if(ws->sequence!=UINT64_MAX)ws->sequence++;
	value=ws->sequence;
	spinlock_unlock(&ws->sequence_lock);
	return value;
}

static uint64_t next_generation(workingset*ws){
	uint64_t generation;
	spinlock_lock(&ws->generation_lock);
	if(ws->generation==UINT64_MAX)generation=0;
	else generation=++ws->generation;
	spinlock_unlock(&ws->generation_lock);
	return generation;
}

static void stat_inc(uint64_t*value){
	if(*value!=UINT64_MAX)(*value)++;
}

int workingset_init(workingset*ws,size_t capacity,size_t node_count){
	size_t requested_sets,sets=1,stripes;
	if(!ws||!node_count||capacity<WORKINGSET_WAYS)return EINVAL;
	requested_sets=capacity/WORKINGSET_WAYS;
	if(!requested_sets)return EINVAL;
	while(sets<=requested_sets/2){
		if(sets>SIZE_MAX/2)return EOVERFLOW;
		sets<<=1;
	}
	if(sets>SIZE_MAX/WORKINGSET_WAYS||
		sets*WORKINGSET_WAYS>SIZE_MAX/sizeof(workingset_slot)||
		sets>SIZE_MAX/sizeof(spinlock)||node_count>SIZE_MAX/sizeof(uint64_t))
		return EOVERFLOW;
	stripes=MIN(sets,(size_t)WORKINGSET_MAX_STRIPES);
	*ws=(workingset){0};
	ws->slots=mm_mem_alloc(sets*WORKINGSET_WAYS*sizeof(*ws->slots));
	ws->stripes=mm_mem_alloc(stripes*sizeof(*ws->stripes));
	ws->ages=mm_mem_alloc(node_count*sizeof(*ws->ages));
	if(!ws->slots||!ws->stripes||!ws->ages){
		workingset_destroy(ws);
		return ENOMEM;
	}
	memzero(ws->slots,sets*WORKINGSET_WAYS*sizeof(*ws->slots));
	memzero(ws->stripes,stripes*sizeof(*ws->stripes));
	memzero(ws->ages,node_count*sizeof(*ws->ages));
	ws->set_count=sets;
	ws->stripe_count=stripes;
	ws->node_count=node_count;
	ws->stats.shadow_slots_capacity=sets*WORKINGSET_WAYS;
	return 0;
}

void workingset_destroy(workingset*ws){
	if(!ws)return;
	if(ws->slots)mm_mem_free(ws->slots);
	if(ws->stripes)mm_mem_free(ws->stripes);
	if(ws->ages)mm_mem_free(ws->ages);
	*ws=(workingset){0};
}

int workingset_mapping_init(workingset_mapping*mapping,workingset*ws){
	uint64_t generation;
	if(!mapping||!ws||!ws->slots)return EINVAL;
	generation=next_generation(ws);
	if(!generation)return EOVERFLOW;
	*mapping=(workingset_mapping){
		.table=ws,.generation=generation,.discard_complete=false,
	};
	return 0;
}

void workingset_mapping_destroy(workingset_mapping*mapping){
	if(mapping)*mapping=(workingset_mapping){0};
}

uint64_t workingset_mapping_generation(const workingset_mapping*mapping){
	if(!mapping||!mapping->table)return 0;
	return mapping->generation;
}

int workingset_mapping_discard_complete(workingset_mapping*mapping,
	uint64_t generation){
	if(!mapping||!mapping->table||!mapping->generation||
		generation!=mapping->generation)return EINVAL;
	mapping->discard_complete=true;
	return 0;
}

uint64_t workingset_mapping_rotate(workingset_mapping*mapping){
	uint64_t generation;
	if(!mapping||!mapping->table||!mapping->generation||
		!mapping->discard_complete)return 0;
	generation=next_generation(mapping->table);
	if(!generation)return 0;
	mapping->generation=generation;
	mapping->discard_complete=false;
	return generation;
}

uint64_t workingset_age_advance(workingset*ws,unsigned nid,uint64_t amount){
	uint64_t age=0;
	if(!ws||!ws->ages||nid>=ws->node_count)return 0;
	spinlock_lock(&ws->age_lock);
	age=ws->ages[nid];
	if(age!=UINT64_MAX){
		if(amount>UINT64_MAX-age)age=UINT64_MAX;
		else age+=amount;
		ws->ages[nid]=age;
	}
	spinlock_unlock(&ws->age_lock);
	return age;
}

uint64_t workingset_age_read(workingset*ws,unsigned nid){
	uint64_t age=0;
	if(!ws||!ws->ages||nid>=ws->node_count)return 0;
	spinlock_lock(&ws->age_lock);
	age=ws->ages[nid];
	spinlock_unlock(&ws->age_lock);
	return age;
}

static uint64_t age_snapshot_and_advance(workingset*ws,unsigned nid){
	uint64_t age;
	spinlock_lock(&ws->age_lock);
	age=ws->ages[nid];
	if(age!=UINT64_MAX)ws->ages[nid]=age+1;
	spinlock_unlock(&ws->age_lock);
	return age;
}

int workingset_evict(workingset*ws,uint64_t generation,uint64_t index,
	unsigned nid,bool eligible,bool*recorded,uint64_t*eviction_age){
	uint64_t age;
	size_t set,way,empty=SIZE_MAX,victim=0;
	uint64_t oldest=UINT64_MAX;
	workingset_slot*slot;
	if(recorded)*recorded=false;
	if(eviction_age)*eviction_age=0;
	if(!ws||!ws->slots||!ws->stripes||nid>=ws->node_count)return EINVAL;
	age=age_snapshot_and_advance(ws,nid);
	if(eviction_age)*eviction_age=age;
	if(!eligible||!generation||age==UINT64_MAX)return 0;
	set=set_for(ws,generation,index);
	spinlock_lock(&ws->stripes[set%ws->stripe_count]);
	for(way=0;way<WORKINGSET_WAYS;way++){
		slot=slot_at(ws,set,way);
		if(slot->used&&slot->generation==generation&&slot->index==index){
			/* Keep the first eviction age until a demand refault consumes it. */
			spinlock_lock(&ws->stats_lock);
			stat_inc(&ws->stats.shadow_records_file);
			spinlock_unlock(&ws->stats_lock);
			if(recorded)*recorded=true;
			spinlock_unlock(&ws->stripes[set%ws->stripe_count]);
			return 0;
		}
		if(!slot->used&&empty==SIZE_MAX)empty=way;
		if(slot->used&&slot->sequence<oldest){
			oldest=slot->sequence;
			victim=way;
		}
	}
	if(empty!=SIZE_MAX)victim=empty;
	slot=slot_at(ws,set,victim);
	bool conflict=slot->used;
	*slot=(workingset_slot){
		.generation=generation,.index=index,.eviction_age=age,
		.sequence=next_sequence(ws),.nid=nid,.used=true,
	};
	spinlock_lock(&ws->stats_lock);
	stat_inc(&ws->stats.shadow_records_file);
	if(conflict)stat_inc(&ws->stats.shadow_conflict_drops);
	else ws->stats.shadow_slots_used++;
	spinlock_unlock(&ws->stats_lock);
	if(recorded)*recorded=true;
	spinlock_unlock(&ws->stripes[set%ws->stripe_count]);
	return 0;
}

int workingset_refault(workingset*ws,uint64_t generation,uint64_t index,
	unsigned nid,uint64_t age,size_t active_file_pages,bool*hit,bool*activate){
	size_t set,way;
	workingset_slot*slot;
	uint64_t eviction_age=0;
	unsigned eviction_nid=0;
	bool promote=false;
	if(hit)*hit=false;
	if(activate)*activate=false;
	if(!ws||!ws->slots||!ws->stripes||nid>=ws->node_count)return EINVAL;
	if(!generation)return 0;
	set=set_for(ws,generation,index);
	spinlock_lock(&ws->stripes[set%ws->stripe_count]);
	for(way=0;way<WORKINGSET_WAYS;way++){
		slot=slot_at(ws,set,way);
		if(!slot->used||slot->generation!=generation||slot->index!=index)continue;
		eviction_age=slot->eviction_age;
		eviction_nid=slot->nid;
		slot->used=false;
		if(age!=UINT64_MAX&&eviction_age!=UINT64_MAX&&age>eviction_age&&
			eviction_nid==nid&&active_file_pages&&
			age-eviction_age<=active_file_pages)promote=true;
		spinlock_lock(&ws->stats_lock);
		if(ws->stats.shadow_slots_used)ws->stats.shadow_slots_used--;
		stat_inc(&ws->stats.refault_file);
		if(promote)stat_inc(&ws->stats.activate_file);
		spinlock_unlock(&ws->stats_lock);
		spinlock_unlock(&ws->stripes[set%ws->stripe_count]);
		if(hit)*hit=true;
		if(activate)*activate=promote;
		return 0;
	}
	spinlock_unlock(&ws->stripes[set%ws->stripe_count]);
	return 0;
}

int workingset_stats_read(workingset*ws,workingset_stats*stats){
	if(!ws||!ws->slots||!stats)return EINVAL;
	spinlock_lock(&ws->stats_lock);
	*stats=ws->stats;
	spinlock_unlock(&ws->stats_lock);
	return 0;
}
