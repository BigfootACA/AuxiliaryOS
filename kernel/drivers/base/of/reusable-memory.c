/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Reusable reserved-memory pools. Linux hands a "reusable" pool to the page
 * allocator and lets a device take contiguous blocks back from it (CMA).
 * AuxOS has no CMA, so the boot keeps every pool reserved; once the first
 * probe round is over, a pool no driver claimed (of_reserved_memory_claim())
 * and no still-probing device names in its memory-region goes to the
 * allocator as ordinary RAM. Only the part of a pool that is RAM this boot
 * was given (/memory or the kexec hotplug list) and that no other
 * reservation covers is released. What drivers keep counts in the total
 * memory as used, as Linux counts a CMA pool.
 */

#define TAG "of-reusable"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/driver.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/initdata.h>
#include<kernel/core/sections.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/hotplug.h>

#define HOTPLUG_PROP "auxiliaryos,hotplug-memory"

typedef struct reusable_span{
	uint64_t base;
	uint64_t end;
}reusable_span;

typedef struct reusable_set{
	reusable_span*spans;
	size_t count;
	size_t capacity;
}reusable_set;

static int set_add(reusable_set*set,uint64_t base,uint64_t end){
	reusable_span*grown;
	if(base>=end)return 0;
	if(set->count==set->capacity){
		size_t capacity=set->capacity?set->capacity*2:64;
		grown=realloc(set->spans,capacity*sizeof(*grown));
		if(!grown)return ENOMEM;
		set->spans=grown;
		set->capacity=capacity;
	}
	set->spans[set->count].base=base;
	set->spans[set->count].end=end;
	set->count++;
	return 0;
}

/* The RAM this boot was given: /memory and the kexec hotplug list. */
static int given_ram(fdt tree,reusable_set*ram){
	const fdt64_t*cells;
	uint64_t base;
	uint64_t size;
	int chosen;
	int len;
	int r;
	for(int i=0;fdt_get_memory(tree,i,&base,&size);i++)
		if(size&&(r=set_add(ram,base,base+size)))return r;
	chosen=fdt_path_offset(tree,"/chosen");
	cells=chosen<0?NULL:fdt_getprop(tree,chosen,HOTPLUG_PROP,&len);
	for(int i=0;cells&&i<len/16;i++){
		base=fdt64_to_cpu(cells[i*2]);
		size=fdt64_to_cpu(cells[i*2+1]);
		if(size&&(r=set_add(ram,base,base+size)))return r;
	}
	return 0;
}

/* Pools drivers claimed through of_reserved_memory_claim(). */
#define CLAIMS_MAX 64U
static int claims[CLAIMS_MAX];
static unsigned claim_count;
static spinlock claim_lock=spinlock_initiator;

void of_reserved_memory_claim(of_node*pool){
	fdt tree=pool?of_node_get_fdt(pool):NULL;
	if(!tree||tree!=fdt_address||pool->node<0)return;
	spinlock_lock(&claim_lock);
	bool known=false;
	for(unsigned i=0;i<claim_count;i++)
		if(claims[i]==pool->node)known=true;
	if(!known&&claim_count<CLAIMS_MAX)claims[claim_count++]=pool->node;
	else if(!known)log_warn("too many reserved-memory claims, %s kept anyway",fdt_get_name(tree,pool->node,NULL));
	spinlock_unlock(&claim_lock);
}

static bool pool_claimed(int pool){
	bool claimed=false;
	spinlock_lock(&claim_lock);
	for(unsigned i=0;i<claim_count;i++)
		if(claims[i]==pool)claimed=true;
	/* a full table can no longer tell: keep every pool */
	if(claim_count>=CLAIMS_MAX)claimed=true;
	spinlock_unlock(&claim_lock);
	return claimed;
}

/*
 * Whether a driver uses the pool or may still: it claimed it, or an enabled
 * node naming it in memory-region has a driver that has not finished
 * binding (probing, waiting, or not tried yet). A driver that bound and did
 * not claim the pool does not use it.
 */
static bool pool_in_use(fdt tree,int pool,uint32_t phandle){
	int node;
	int len;
	if(pool_claimed(pool))return true;
	for(node=fdt_next_node(tree,-1,NULL);phandle&&node>=0;node=fdt_next_node(tree,node,NULL)){
		const fdt32_t*cells=fdt_getprop(tree,node,"memory-region",&len);
		of_match*match=NULL;
		bool named=false;
		device*dev;
		for(int i=0;cells&&i<len/4;i++)
			if(fdt32_to_cpu(cells[i])==phandle)named=true;
		if(!named||!fdt_is_enabled(tree,node))continue;
		dev=device_find_by_node(tree,node);
		if(dev&&dev->driver&&dev->status==DEVICE_STARTED)continue;
		if(dev&&dev->status==DEVICE_FAILED)continue;
		if((dev&&dev->driver)||driver_find_by_node(tree,node,&match))return true;
	}
	return false;
}

/* Whether another reservation covers part of [base,end); gives its end. */
static bool other_reservation(fdt tree,int pool,int rsv,uint64_t base,uint64_t end,uint64_t*at,uint64_t*stop){
	memory_map item;
	bool found=false;
	int node;
	for(int i=0;i<fdt_num_mem_rsv(tree);i++){
		uint64_t addr;
		uint64_t size;
		if(fdt_get_mem_rsv(tree,i,&addr,&size)<0||!size)continue;
		if(addr>=end||addr+size<=base)continue;
		if(!found||addr<*at)*at=addr,*stop=addr+size;
		found=true;
	}
	fdt_for_each_subnode(node,tree,rsv){
		if(node==pool)continue;
		for(int i=0;mm_fdt_reserved_map(tree,node,i,&item);i++){
			if(item.base>=end||item.base+item.size<=base)continue;
			if(!found||item.base<*at)*at=item.base,*stop=item.base+item.size;
			found=true;
		}
	}
	return found;
}

/* The pieces of [base,end) that are given RAM and no other reservation's. */
static int pool_pieces(fdt tree,int pool,int rsv,const reusable_set*ram,uint64_t base,uint64_t end,reusable_set*out){
	int r;
	for(size_t i=0;i<ram->count;i++){
		uint64_t from=MAX(base,ram->spans[i].base);
		uint64_t to=MIN(end,ram->spans[i].end);
		while(from<to){
			uint64_t at=0;
			uint64_t stop=0;
			if(!other_reservation(tree,pool,rsv,from,to,&at,&stop)){
				if((r=set_add(out,from,to)))return r;
				break;
			}
			if(at>from&&(r=set_add(out,from,at)))return r;
			from=MAX(from,stop);
		}
	}
	return 0;
}

/* a few dozen pieces at most: an insertion sort by address */
static void sort_parts(mm_page_hotplug_part*parts,size_t count){
	for(size_t i=1;i<count;i++){
		mm_page_hotplug_part part=parts[i];
		size_t j=i;
		while(j&&parts[j-1].phys>part.phys){
			parts[j]=parts[j-1];
			j--;
		}
		parts[j]=part;
	}
}

/* Pages of given RAM inside reusable pools drivers keep. */
static size_t held_pages;

size_t of_reserved_memory_held_pages(void){
	return __atomic_load_n(&held_pages,__ATOMIC_RELAXED);
}

static void reclaim_reusable_pools(void){
	reusable_set ram={0};
	reusable_set pieces={0};
	mm_page_hotplug_part*parts=NULL;
	size_t count=0;
	size_t pools=0;
	size_t added=0;
	fdt tree=fdt_address;
	int rsv;
	int pool;
	if(!tree||fdt_check_header(tree)||(rsv=fdt_path_offset(tree,"/reserved-memory"))<0)return;
	if(given_ram(tree,&ram))goto out;
	fdt_for_each_subnode(pool,tree,rsv){
		memory_map item;
		uint32_t phandle;
		size_t first=pieces.count;
		if(!fdt_getprop(tree,pool,"reusable",NULL)||fdt_getprop(tree,pool,"no-map",NULL))continue;
		phandle=fdt_get_phandle(tree,pool);
		if(pool_in_use(tree,pool,phandle)){
			reusable_set kept={0};
			/* RAM a driver holds: in MemTotal and used, as Linux counts a CMA pool */
			for(int i=0;mm_fdt_reserved_map(tree,pool,i,&item);i++)
				(void)pool_pieces(tree,pool,rsv,&ram,item.base,item.base+item.size,&kept);
			for(size_t i=0;i<kept.count;i++)
				held_pages+=(size_t)((kept.spans[i].end-kept.spans[i].base)>>PAGE_SIZE_BITS);
			free(kept.spans);
			continue;
		}
		for(int i=0;mm_fdt_reserved_map(tree,pool,i,&item);i++)
			if(pool_pieces(tree,pool,rsv,&ram,item.base,item.base+item.size,&pieces))goto out;
		if(pieces.count>first)pools++;
		log_debug("reusable pool %s: %"FMT_S" pieces nothing holds",fdt_get_name(tree,pool,NULL),pieces.count-first);
	}
	if(!pieces.count||!(parts=malloc(pieces.count*sizeof(*parts))))goto out;
	for(size_t i=0;i<pieces.count;i++){
		uint64_t base=round_up(pieces.spans[i].base,PAGE_SIZE);
		uint64_t end=round_down(pieces.spans[i].end,PAGE_SIZE);
		if(base>=end||end>VIRT_MEMORY_SIZE)continue;
		if(mm_phy_release_reserved((uintn_t)base,(size_t)(end-base)))continue;
		parts[count].phys=(uintn_t)base;
		parts[count].len=(size_t)(end-base);
		count++;
	}
	sort_parts(parts,count);
	added=mm_hotplug_add_parts(parts,count,NULL);
	log_debug("reusable pools: %"FMT_S" bytes from %"FMT_S" pools nothing holds",added,pools);
out:
	free(parts);
	free(pieces.spans);
	free(ram.spans);
}
REGISTER_PROBE_INIT(reclaim_reusable_pools);
