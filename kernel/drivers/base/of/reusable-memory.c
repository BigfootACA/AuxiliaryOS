/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Reusable and unused dynamic reserved-memory pools. Linux hands a "reusable"
 * pool to the page allocator and lets a device take contiguous blocks back
 * from it (CMA). AuxOS has no CMA, so boot keeps every pool reserved; once
 * the first probe round is over, a reclaimable pool no driver claimed
 * (of_reserved_memory_claim()) and no active driver-backed consumer of the
 * pool (including the reserved-memory child itself) goes to the allocator as
 * ordinary RAM. Only the part of a pool that is RAM this boot was given
 * (/memory or the kexec hotplug list)
 * and that no other reservation covers is released. Reusable pools drivers
 * keep count in total memory as used, as Linux counts a CMA pool.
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
#include<kernel/mm/fault.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/hotplug.h>
#include<kernel/mm/unusable.h>
#include<kernel/time/timer.h>

/* the name mm gives a /reserved-memory reg in the physical map */
#define RESERVED_NAME "fdt-rsv-reg"

typedef struct reusable_span{
	uint64_t base;
	uint64_t end;
}reusable_span;

typedef struct reusable_set{
	reusable_span*spans;
	size_t count;
	size_t capacity;
}reusable_set;

typedef struct reclaim_pool{
	int node;
	uint32_t phandle;
	bool reusable;
	bool dynamic_flexible;
	bool transferred;
	bool in_use;
}reclaim_pool;

/* A span for each run of usable RAM: with RAM that scattered no free block need be large enough for the list. */
static int set_add(reusable_set*set,uint64_t base,uint64_t end){
	reusable_span*grown;
	if(base>=end)return 0;
	if(set->count==set->capacity){
		size_t capacity=set->capacity?set->capacity*2:PAGE_SIZE/sizeof(*grown);
		/* populated here: a page missing later would be a fault, not an error */
		grown=vzalloc(capacity*sizeof(*grown));
		if(!grown)return ENOMEM;
		if(set->spans){
			memcpy(grown,set->spans,set->count*sizeof(*grown));
			vfree(set->spans);
		}
		set->spans=grown;
		set->capacity=capacity;
	}
	set->spans[set->count].base=base;
	set->spans[set->count].end=end;
	set->count++;
	return 0;
}

static void set_free(reusable_set*set){
	if(set->spans)vfree(set->spans);
}

/*
 * The RAM this boot was given: /memory, less what a kexec handover marked
 * unusable (memory the old system still holds is no pool's to give back).
 */
static int given_ram(fdt tree,reusable_set*ram){
	uint64_t base;
	uint64_t size;
	int r;
	for(int i=0;fdt_get_memory(tree,i,&base,&size);i++){
		uintn_t at=(uintn_t)base;
		size_t run;
		if(!size)continue;
		for(;(run=mm_usable_next(&at,(uintn_t)(base+size)));at+=run)
			if((r=set_add(ram,at,at+run)))return r;
	}
	return 0;
}

/* Pools drivers claimed through of_reserved_memory_claim(). */
#define CLAIMS_MAX 64U
static int claims[CLAIMS_MAX];
static unsigned claim_count;
static spinlock claim_lock=spinlock_initiator;

/*
 * Exact set of pools given to the allocator, sized from the FDT reclaim scan:
 * their RAM is no longer the pool's, so a later claim is refused while pools
 * retained for pending drivers remain claimable regardless of pool count.
 */
static int*released;
static size_t released_count;
static size_t released_cap;

static bool pool_claimed_locked(int pool){
	for(unsigned i=0;i<claim_count;i++)
		if(claims[i]==pool)return true;
	/* a full table can no longer tell: keep every pool */
	return claim_count>=CLAIMS_MAX;
}

/*
 * A flexible dynamic allocation (no reg, and not a single fixed
 * alloc-ranges equal to size) was placed by AuxOS itself; firmware and
 * later guests know nothing of its address, so nothing uses it unless an
 * AuxOS driver claims or binds to it.
 */
static bool pool_dynamic_flexible(fdt tree,int pool){
	uint64_t start,length,size,alignment;
	if(fdt_getprop(tree,pool,"reg",NULL))return false;
	if(!fdt_get_reserved_alloc(tree,pool,0,&start,&length,&size,&alignment))return false;
	if(!fdt_get_reserved_alloc(tree,pool,1,NULL,NULL,NULL,NULL)&&
	   fdt_getprop(tree,pool,"alloc-ranges",NULL)&&length==size)
		return false;
	return true;
}

/*
 * A dynamic allocation the old system placed: the kexec loader adds its reg
 * and leaves the size that asked for it. What of it the old system had not
 * freed is marked unusable.
 */
static bool pool_pinned(fdt tree,int pool){
	return mm_unusable_active()&&fdt_getprop(tree,pool,"reg",NULL)&&fdt_getprop(tree,pool,"size",NULL);
}

static bool pool_reclaimable(fdt tree,int pool){
	if(fdt_getprop(tree,pool,"no-map",NULL))return false;
	return fdt_getprop(tree,pool,"reusable",NULL)||pool_dynamic_flexible(tree,pool)||pool_pinned(tree,pool);
}

/*
 * A reserved-memory child can be the device that consumes its own pool. Every
 * child with a compatible is a device: without a driver it is a describe-only
 * placeholder, which consumes nothing.
 */
static bool pool_has_consumer(fdt tree,int pool){
	const char*compatible;
	int length=0;
	device*dev;
	compatible=fdt_getprop(tree,pool,"compatible",&length);
	for(int offset=0;compatible&&offset<length;){
		size_t size=strnlen(compatible+offset,(size_t)(length-offset));
		if(size==(size_t)(length-offset))break;
		if(strcmp(compatible+offset,"shared-dma-pool"))return true;
		offset+=(int)size+1;
	}
	dev=device_find_by_node(tree,pool);
	return dev&&dev->driver&&!dev->driver->features.describe_only;
}

static bool pool_released_locked(int pool){
	for(size_t i=0;i<released_count;i++)
		if(released[i]==pool)return true;
	return false;
}

int of_reserved_memory_claim(of_node*pool){
	fdt tree=pool?of_node_get_fdt(pool):NULL;
	bool known;
	int r=0;
	/* only the boot tree's pools are ever given away */
	if(!tree||tree!=fdt_address||pool->node<0)return 0;
	spinlock_lock(&claim_lock);
	known=false;
	for(unsigned i=0;i<claim_count;i++)
		if(claims[i]==pool->node)known=true;
	if(!known&&pool_released_locked(pool->node))r=EBUSY;
	else if(!known&&claim_count<CLAIMS_MAX)claims[claim_count++]=pool->node;
	else if(!known)log_warn("too many reserved-memory claims, %s kept anyway",fdt_get_name(tree,pool->node,NULL));
	spinlock_unlock(&claim_lock);
	if(r)log_warn("reserved-memory %s went to the allocator before its driver came",fdt_get_name(tree,pool->node,NULL));
	return r;
}

static bool pool_claimed(int pool){
	bool claimed;
	spinlock_lock(&claim_lock);
	claimed=pool_claimed_locked(pool);
	spinlock_unlock(&claim_lock);
	return claimed;
}

/*
 * Decide to give a pool back under the claim lock, so a claim lands either
 * before (the pool is kept) or after (the claim is refused).
 */
static bool pool_give_back(int pool){
	bool give=false;
	spinlock_lock(&claim_lock);
	if(!pool_claimed_locked(pool)&&released_count<released_cap){
		give=true;
		released[released_count++]=pool;
	}
	spinlock_unlock(&claim_lock);
	return give;
}

static bool is_meta_node(fdt tree,int node){
	const char*name=fdt_get_name(tree,node,NULL);
	if(!name)return false;
	return !strcmp(name,"__symbols__")||!strcmp(name,"__fixups__")||
	       !strcmp(name,"__local_fixups__")||!strcmp(name,"aliases");
}

/*
 * A pool whose pages a kexec handover accounts for one by one: those the old
 * system had free or movable are no device's, whatever node names the pool,
 * and those a device or the firmware still held are marked and stay out. One
 * page in use says nothing about the others.
 */
static bool pool_transferred(fdt tree,int pool){
	memory_map item;
	return mm_unusable_active()&&
	       (!fdt_node_check_compatible(tree,pool,"shared-dma-pool")||pool_pinned(tree,pool))&&
	       !mm_fdt_reserved_map(tree,pool,0,&item)&&item.size&&
	       mm_unusable_same_range(item.base,item.base+item.size-1U)&&
	       mm_fdt_reserved_map(tree,pool,1,&item)==-FDT_ERR_NOTFOUND;
}

/*
 * Single O(N) pass over the boot FDT marking reclaimable pools still in use:
 * a pool is kept if an active node (all ancestors enabled, outside metadata
 * subtrees) names it in memory-region and either has a real driver not yet
 * finished probing, lives beneath an active non-bus driver (async sub-bus
 * consumer such as remoteproc/glink), or is an unmatched cold-boot fixed-reg
 * placeholder without kexec handover ownership.
 */
static void mark_pools_in_use(fdt tree,int rsv,reclaim_pool*list,size_t count){
	int depth=-1;
	int skip_depth=-1;
	int owner_depth=-1;
	bool any_pending=false;
	for(size_t i=0;i<count;i++)
		if(!list[i].in_use&&list[i].phandle){any_pending=true;break;}
	if(!any_pending)return;
	int node=fdt_next_node(tree,-1,&depth);
	for(;node>=0&&depth>=0;node=fdt_next_node(tree,node,&depth)){
		const fdt32_t*cells;
		int len=0;
		bool hits_pending=false;
		if(skip_depth>=0){
			if(depth>skip_depth)continue;
			skip_depth=-1;
		}
		if(owner_depth>=0&&depth<=owner_depth)owner_depth=-1;
		if(node==rsv||!fdt_is_enabled(tree,node)||
		   (depth==1&&is_meta_node(tree,node))){
			skip_depth=depth;
			continue;
		}
		if(owner_depth<0&&depth>0&&fdt_getprop(tree,node,"compatible",NULL)){
			device*owner=device_find_owner_by_node(tree,node);
			if(owner&&owner->driver&&!owner->driver->features.describe_only&&
			   owner->driver->type!=DRIVER_BUS&&owner->status!=DEVICE_FAILED)
				owner_depth=depth;
		}
		cells=fdt_getprop(tree,node,"memory-region",&len);
		if(!cells||len<4||(len%4)!=0)continue;
		for(int c=0;c<len/4&&!hits_pending;c++){
			uint32_t ph=fdt32_to_cpu(cells[c]);
			if(!ph||ph==UINT32_MAX)continue;
			for(size_t i=0;i<count;i++)
				if(!list[i].in_use&&list[i].phandle&&list[i].phandle==ph){
					hits_pending=true;
					break;
				}
		}
		if(!hits_pending)continue;
		device*dev=device_find_by_node(tree,node);
		of_match*match=NULL;
		bool placeholder=dev&&dev->driver&&dev->bus_unmatched&&
			dev->bus_unbound&&dev->driver->features.describe_only;
		bool finished=dev&&!placeholder&&
			((dev->driver&&dev->status==DEVICE_STARTED)||dev->status==DEVICE_FAILED);
		if(finished)continue;
		bool real_consumer=(dev&&dev->driver&&!placeholder)||
			driver_find_by_node(tree,node,&match)!=NULL||
			(owner_depth>=0&&depth>owner_depth);
		for(int c=0;c<len/4;c++){
			uint32_t ph=fdt32_to_cpu(cells[c]);
			if(!ph||ph==UINT32_MAX)continue;
			for(size_t i=0;i<count;i++){
				if(list[i].in_use||!list[i].phandle||list[i].phandle!=ph)continue;
				if(real_consumer)list[i].in_use=true;
				else if(placeholder&&!list[i].transferred&&!list[i].dynamic_flexible)
					list[i].in_use=true;
			}
		}
	}
	if(node<0&&node!=-FDT_ERR_NOTFOUND){
		for(size_t i=0;i<count;i++)list[i].in_use=true;
	}
}

/* Every reservation's spans, read from the FDT once for all pools. */
typedef struct reserved_span{
	int node;
	uint64_t base;
	uint64_t end;
}reserved_span;

typedef struct reserved_table{
	reserved_span*entries;
	size_t count;
	size_t capacity;
}reserved_table;

static int reserved_table_add(reserved_table*table,int node,uint64_t base,uint64_t end){
	reserved_span*grown;
	if(base>=end)return 0;
	if(table->count==table->capacity){
		size_t capacity=table->capacity?table->capacity*2:64;
		grown=realloc(table->entries,capacity*sizeof(*grown));
		if(!grown)return ENOMEM;
		table->entries=grown;
		table->capacity=capacity;
	}
	table->entries[table->count++]=(reserved_span){.node=node,.base=base,.end=end};
	return 0;
}

/* Whether another reservation covers part of [base,end); gives its end. */
static bool other_reservation(const reserved_table*reserved,int pool,uint64_t base,uint64_t end,uint64_t*at,uint64_t*stop){
	bool found=false;
	for(size_t i=0;i<reserved->count;i++){
		const reserved_span*entry=&reserved->entries[i];
		if(entry->node==pool)continue;
		if(entry->base>=end||entry->end<=base)continue;
		if(!found||entry->base<*at)*at=entry->base,*stop=entry->end;
		found=true;
	}
	return found;
}

/* The pieces of [base,end) that are given RAM and no other reservation's. */
static int pool_pieces(const reserved_table*reserved,int pool,const reusable_set*ram,uint64_t base,uint64_t end,reusable_set*out){
	int r;
	for(size_t i=0;i<ram->count;i++){
		uint64_t from=MAX(base,ram->spans[i].base);
		uint64_t to=MIN(end,ram->spans[i].end);
		while(from<to){
			uint64_t at=0;
			uint64_t stop=0;
			if(!other_reservation(reserved,pool,from,to,&at,&stop)){
				if((r=set_add(out,from,to)))return r;
				break;
			}
			if(at>from&&(r=set_add(out,from,at)))return r;
			from=MAX(from,stop);
		}
	}
	return 0;
}

#ifdef CONFIG_FULL_SELFTEST
static bool test_fail_add;

void of_reserved_memory_test_fail_add(bool fail){
	__atomic_store_n(&test_fail_add,fail,__ATOMIC_RELAXED);
}
#endif

/*
 * Give one page-aligned piece of a pool's reservation to the allocator, or
 * leave it reserved as it was: a piece the allocator cannot take whole
 * (no range, no descriptors, no mapping) is reserved again.
 */
int of_reserved_memory_release(uintn_t base,size_t len){
	mm_page_hotplug_part part={.phys=base,.len=len};
	memory_map_flags flags={.num=MEM_FLAG_RW};
	size_t added=0;
	int r;
	if((r=mm_phy_release_reserved(base,len,RESERVED_NAME))!=0)return r;
#ifdef CONFIG_FULL_SELFTEST
	if(!__atomic_load_n(&test_fail_add,__ATOMIC_RELAXED))
#endif
		added=mm_hotplug_add_parts(&part,1,NULL);
	if(added==len)return 0;
	r=mm_add_phy_mem_simple(RESERVED_NAME,MEM_RESERVED,base,len,flags.num);
	if(r)log_error("pool piece 0x%"FMT_HN" lost: neither reserved nor RAM: %s",base,strerror(r));
	return ENOSPC;
}

/* Whether one of the tree's /memory banks holds all of [base,end): the bitmap may cover RAM this boot was not given. */
static bool in_memory(fdt tree,uint64_t base,uint64_t end){
	uint64_t bank,size;
	for(int i=0;fdt_get_memory(tree,i,&bank,&size);i++)
		if(base>=bank&&end<=bank+size)return true;
	return false;
}

/*
 * Give a pool a kexec handover left in pieces back as one stretch: a range
 * and a physical map entry for each piece would run out on a fragmented one.
 * Gives the bytes added; at 0 the pool is reserved as it was.
 */
static size_t release_bank(uintn_t base,size_t len){
	memory_map_flags flags={.num=MEM_FLAG_RW};
	size_t added;
	int r;
	if(mm_phy_release_reserved(base,len,RESERVED_NAME))return 0;
	if((added=mm_hotplug_add_bank(base,len)))return added;
	r=mm_add_phy_mem_simple(RESERVED_NAME,MEM_RESERVED,base,len,flags.num);
	if(r)log_error("pool 0x%"FMT_HN" lost: neither reserved nor RAM: %s",base,strerror(r));
	return 0;
}

/* Pages of given RAM inside reusable pools drivers keep. */
static size_t held_pages;

size_t of_reserved_memory_held_pages(void){
	return __atomic_load_n(&held_pages,__ATOMIC_RELAXED);
}

static void reclaim_reusable_pools(void);

/* Once, after the first probe round; a selftest may run it first. */
void of_reserved_memory_reclaim(void){
	static bool done;
	if(__atomic_exchange_n(&done,true,__ATOMIC_ACQ_REL))return;
	reclaim_reusable_pools();
}

static void reclaim_reusable_pools(void){
	reusable_set ram={0};
	reusable_set pieces={0};
	reserved_table reserved={0};
	reclaim_pool*list=NULL;
	size_t list_count=0;
	size_t list_cap=0;
	size_t pools=0;
	size_t added=0;
	size_t refused_pools=0;
	size_t refused_bytes=0;
	bool whole=false;
	fdt tree=fdt_address;
	uint64_t t0=timer_read_milliseconds();
	int rsv;
	int pool;
	if(!tree||fdt_check_header(tree)||(rsv=fdt_path_offset(tree,"/reserved-memory"))<0)return;
	if(given_ram(tree,&ram))goto out;
	for(int i=0;i<fdt_num_mem_rsv(tree);i++){
		uint64_t addr,size;
		if(fdt_get_mem_rsv(tree,i,&addr,&size)<0||!size)continue;
		if(reserved_table_add(&reserved,-1,addr,addr+size))goto out;
	}
	fdt_for_each_subnode(pool,tree,rsv){
		reclaim_pool*grown;
		memory_map item;
		for(int i=0;!mm_fdt_reserved_map_with_parent(tree,rsv,pool,i,&item);i++)
			if(reserved_table_add(&reserved,pool,item.base,item.base+item.size))goto out;
		if(!pool_reclaimable(tree,pool))continue;
		if(list_count==list_cap){
			size_t cap=list_cap?list_cap*2:32;
			grown=realloc(list,cap*sizeof(*grown));
			if(!grown)goto out;
			list=grown;
			list_cap=cap;
		}
		list[list_count++]=(reclaim_pool){
			.node=pool,
			.phandle=fdt_get_phandle(tree,pool),
			.reusable=fdt_getprop(tree,pool,"reusable",NULL)!=NULL,
			.dynamic_flexible=pool_dynamic_flexible(tree,pool),
			.transferred=pool_transferred(tree,pool),
			.in_use=pool_claimed(pool)||pool_has_consumer(tree,pool),
		};
	}
	mark_pools_in_use(tree,rsv,list,list_count);
	if(list_count){
		int*rel_buf=calloc(list_count,sizeof(*rel_buf));
		if(!rel_buf)goto out;
		spinlock_lock(&claim_lock);
		released=rel_buf;
		released_cap=list_count;
		spinlock_unlock(&claim_lock);
	}
	for(size_t idx=0;idx<list_count;idx++){
		reclaim_pool*p=&list[idx];
		const char*name=fdt_get_name(tree,p->node,NULL);
		size_t pool_added=0,refused=0;
		bool placed=false;
		pieces.count=0;
		for(size_t j=0;j<reserved.count&&!placed;j++)placed=reserved.entries[j].node==p->node;
		if(!p->in_use&&!placed)continue;
		if(p->in_use||!pool_give_back(p->node)){
			if(p->reusable){
				reusable_set kept={0};
				size_t kept_bytes=0;
				/* RAM a driver holds: in MemTotal and used, as Linux counts a CMA pool */
				for(size_t j=0;j<reserved.count;j++)
					if(reserved.entries[j].node==p->node)
						(void)pool_pieces(&reserved,p->node,&ram,
							reserved.entries[j].base,reserved.entries[j].end,&kept);
				for(size_t i=0;i<kept.count;i++){
					size_t pages=(size_t)((kept.spans[i].end-kept.spans[i].base)>>PAGE_SIZE_BITS);
					held_pages+=pages;
					kept_bytes+=pages<<PAGE_SIZE_BITS;
				}
				set_free(&kept);
				log_debug("keep pool %s: %"FMT_S" bytes (reusable)",name,kept_bytes);
			}
			continue;
		}
		for(size_t j=0;j<reserved.count;j++){
			const reserved_span*entry=&reserved.entries[j];
			uint64_t base,end,at,stop;
			if(entry->node!=p->node)continue;
			base=round_up(entry->base,PAGE_SIZE),end=round_down(entry->end,PAGE_SIZE);
			if(mm_unusable_active()&&base<end&&end<=VIRT_MEMORY_SIZE&&in_memory(tree,base,end)&&
			   mm_unusable_same_range((uintn_t)base,(uintn_t)(end-1U))&&
			   !other_reservation(&reserved,p->node,base,end,&at,&stop)){
				size_t bank=release_bank((uintn_t)base,(size_t)(end-base));
				pool_added+=bank;
				if(bank)continue;
			}
			if(pool_pieces(&reserved,p->node,&ram,entry->base,entry->end,&pieces))goto out;
		}
		for(size_t i=0;i<pieces.count;i++){
			uint64_t base=round_up(pieces.spans[i].base,PAGE_SIZE);
			uint64_t end=round_down(pieces.spans[i].end,PAGE_SIZE);
			if(base>=end||end>VIRT_MEMORY_SIZE)continue;
			if(!of_reserved_memory_release((uintn_t)base,(size_t)(end-base)))
				pool_added+=(size_t)(end-base);
			else refused+=(size_t)(end-base);
		}
		if(refused)refused_pools++,refused_bytes+=refused;
		if(pool_added){
			pools++;
			added+=pool_added;
		}
		log_debug("reclaim pool %s: %"FMT_S" bytes (%"FMT_S" pieces, %s)",
			name,pool_added,pieces.count,p->reusable?"reusable":"dynamic");
	}
	log_debug("reusable pools: %"FMT_S" bytes from %"FMT_S" pools (%"FMT_S" bytes held) in %"FMT_U64" ms",
		added,pools,held_pages<<PAGE_SIZE_BITS,timer_read_milliseconds()-t0);
	if(refused_pools)log_warn("%"FMT_S" bytes of %"FMT_S" reusable pools could not be given back",refused_bytes,refused_pools);
	whole=true;
out:
	if(!whole)log_warn("out of memory: the rest of the reusable pools stay reserved (%"FMT_S" bytes given back)",added);
	free(list);
	free(reserved.entries);
	set_free(&pieces);
	set_free(&ram);
}
REGISTER_PROBE_INIT(of_reserved_memory_reclaim);
