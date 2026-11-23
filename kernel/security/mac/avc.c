/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <defines.h>
#include <kernel/core/irq.h>
#include <kernel/mm/page.h>
#include <kernel/soc/cpu.h>
#include "mac-private.h"

#define AVC_SLOTS 512U

struct avc_entry {
	uint32_t source,target,class_id;
	struct mac_access_decision decision;
};

struct avc_cpu {
	struct avc_entry *entries;
	uint64_t hits,misses;
} __attribute__((aligned(64)));

static struct avc_cpu caches[CPU_MAX_COUNT];

static struct avc_cpu *local_cache(void)
{
	struct cpu *cpu=cpu_get_current();
	return cpu&&cpu->index<CPU_MAX_COUNT?&caches[cpu->index]:NULL;
}

static unsigned slot(uint32_t source,uint32_t target,uint32_t class_id)
{
	uint32_t hash=source*0x9e3779b1U+target*0x85ebca77U+class_id*0xc2b2ae3dU;
	return (hash^(hash>>16))&(AVC_SLOTS-1);
}

int mac_avc_lookup(uint32_t source,uint32_t target,uint32_t class_id,struct mac_access_decision *out)
{
	unsigned index=slot(source,target,class_id);
	uintn_t flags=irq_save();
	struct avc_cpu *cache=local_cache();
	if(cache&&cache->entries){
		const struct avc_entry *e=&cache->entries[index];
		if(e->source==source&&e->target==target&&e->class_id==class_id&&
			e->decision.generation&&e->decision.generation==mac_avc_generation()){
			*out=e->decision;
			__atomic_add_fetch(&cache->hits,1,__ATOMIC_RELAXED);
			irq_restore(flags);
			return 0;
		}
	}
	if(cache)__atomic_add_fetch(&cache->misses,1,__ATOMIC_RELAXED);
	irq_restore(flags);

	int error=mac_compute_av(source,target,class_id,out);
	if(error)return error;
	flags=irq_save();
	cache=local_cache();
	if(cache&&!cache->entries){
		size_t size=AVC_SLOTS*sizeof(*cache->entries);
		struct avc_entry *entries=mm_slab_alloc_flags(size,0);
		if(entries)cache->entries=memset(entries,0,size);
	}
	if(cache&&cache->entries)
		cache->entries[index]=(struct avc_entry){source,target,class_id,*out};
	irq_restore(flags);
	return 0;
}

void mac_avc_stats(uint64_t *hits,uint64_t *misses)
{
	*hits=*misses=0;
	for(unsigned i=0;i<CPU_MAX_COUNT;i++){
		*hits+=__atomic_load_n(&caches[i].hits,__ATOMIC_RELAXED);
		*misses+=__atomic_load_n(&caches[i].misses,__ATOMIC_RELAXED);
	}
}
