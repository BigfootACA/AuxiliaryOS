/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Generic allocator for SRAM and other device-owned address spaces. */

#define TAG "genalloc"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/driver.h>
#include<kernel/mm/genalloc.h>

#define GEN_POOL_WORD_BITS (sizeof(unsigned long)*8U)

typedef struct gen_pool_chunk gen_pool_chunk;
struct gen_pool_chunk{
	gen_pool_chunk*next;
	uintptr_t virt;
	uint64_t phys;
	size_t size;
	size_t available;
	size_t bits;
	size_t words;
	unsigned long bitmap[];
};

struct gen_pool{
	spinlock lock;
	gen_pool_chunk*chunks;
	size_t granularity;
	size_t size;
	size_t available;
	device*provider;
	void*of_fdt;
	int of_node;
	char*name;
	gen_pool*registry_next;
	unsigned users;
	int min_alloc_order;
	bool registered;
	bool destroying;
};

static spinlock gen_pool_registry_lock=spinlock_initiator;
static gen_pool*gen_pool_registry;

static bool pool_name_equal(const char*left,const char*right){
	if(!left||!right)return left==right;
	return strcmp(left,right)==0;
}

static bool pool_discoverable(const gen_pool*pool){
	return pool&&pool->registered&&pool->provider&&
		pool->provider->status==DEVICE_STARTED&&
		!pool->provider->unregistering;
}

static bool range_end_uintptr(uintptr_t start,size_t size,uintptr_t*end){
	if(!size||start>UINTPTR_MAX-(size-1U))return false;
	if(end)*end=start+size-1U;
	return true;
}

static bool range_end_u64(uint64_t start,size_t size,uint64_t*end){
	if(!size||start>UINT64_MAX-(uint64_t)(size-1U))return false;
	if(end)*end=start+(uint64_t)size-1U;
	return true;
}

static bool ranges_overlap_uintptr(uintptr_t a,size_t as,uintptr_t b,size_t bs){
	uintptr_t ae,be;
	if(!range_end_uintptr(a,as,&ae)||!range_end_uintptr(b,bs,&be))return true;
	return a<=be&&b<=ae;
}

static bool ranges_overlap_u64(uint64_t a,size_t as,uint64_t b,size_t bs){
	uint64_t ae,be;
	if(!range_end_u64(a,as,&ae)||!range_end_u64(b,bs,&be))return true;
	return a<=be&&b<=ae;
}

static inline bool chunk_bit_test(const gen_pool_chunk*chunk,size_t bit){
	return (chunk->bitmap[bit/GEN_POOL_WORD_BITS]&
		(1UL<<(bit%GEN_POOL_WORD_BITS)))!=0;
}

static inline void chunk_bit_set(gen_pool_chunk*chunk,size_t bit){
	chunk->bitmap[bit/GEN_POOL_WORD_BITS]|=
		1UL<<(bit%GEN_POOL_WORD_BITS);
}

static inline void chunk_bit_clear(gen_pool_chunk*chunk,size_t bit){
	chunk->bitmap[bit/GEN_POOL_WORD_BITS]&=
		~(1UL<<(bit%GEN_POOL_WORD_BITS));
}

gen_pool*gen_pool_create(int min_alloc_order,int nid){
	gen_pool*pool;
	(void)nid;
	if(unlikely(min_alloc_order<0||(unsigned)min_alloc_order>=sizeof(size_t)*8U))EPRET(EINVAL);
	if(unlikely(!(pool=zalloc(sizeof(*pool)))))EPRET(ENOMEM);
	spinlock_init(&pool->lock);
	pool->min_alloc_order=min_alloc_order;
	pool->granularity=(size_t)1U<<(unsigned)min_alloc_order;
	pool->of_node=-1;
	errno=0;
	return pool;
}

int gen_pool_destroy(gen_pool*pool){
	gen_pool_chunk*chunk,*next;
	if(unlikely(!pool))RET(EINVAL);
	spinlock_lock(&gen_pool_registry_lock);
	if(pool->registered||pool->users||pool->destroying){
		spinlock_unlock(&gen_pool_registry_lock);
		RET(EBUSY);
	}
	spinlock_lock(&pool->lock);
	if(pool->available!=pool->size){
		spinlock_unlock(&pool->lock);
		spinlock_unlock(&gen_pool_registry_lock);
		RET(EBUSY);
	}
	pool->destroying=true;
	chunk=pool->chunks,pool->chunks=NULL;
	spinlock_unlock(&pool->lock);
	spinlock_unlock(&gen_pool_registry_lock);
	while(chunk){
		next=chunk->next;
		free(chunk);
		chunk=next;
	}
	free(pool->name);
	free(pool);
	return 0;
}

int gen_pool_add_virt(
	gen_pool*pool,uintptr_t virt,uint64_t phys,size_t size,int nid
){
	gen_pool_chunk*chunk,**at;
	size_t managed,bits,words,bytes;
	uintptr_t virt_end;
	uint64_t phys_end=0;
	bool invalid;
	(void)nid;
	if(unlikely(!pool||!size))RET(EINVAL);
	if(unlikely(pool->destroying))RET(ENODEV);
	managed=size&~(pool->granularity-1U);
	invalid=managed<pool->granularity||(virt&(pool->granularity-1U))!=0;
	if(!invalid)invalid=!range_end_uintptr(virt,managed,&virt_end);
	if(!invalid&&phys!=UINT64_MAX)invalid=!range_end_u64(phys,managed,&phys_end)||(phys&(pool->granularity-1U))!=0;
	if(unlikely(invalid))RET(EINVAL);
	bits=managed/pool->granularity;
	if(unlikely(bits>SIZE_MAX-(GEN_POOL_WORD_BITS-1U)))RET(EOVERFLOW);
	words=(bits+GEN_POOL_WORD_BITS-1U)/GEN_POOL_WORD_BITS;
	if(unlikely(words>=(SIZE_MAX-sizeof(*chunk))/sizeof(unsigned long)))
		RET(EOVERFLOW);
	bytes=sizeof(*chunk)+words*sizeof(unsigned long);
	if(unlikely(!(chunk=zalloc(bytes))))RET(ENOMEM);
	chunk->virt=virt,chunk->phys=phys,chunk->size=managed;
	chunk->available=managed,chunk->bits=bits,chunk->words=words;
	spinlock_lock(&pool->lock);
	if(unlikely(pool->destroying||pool->size>SIZE_MAX-managed)){
		spinlock_unlock(&pool->lock);
		free(chunk);
		RET(pool->destroying?ENODEV:EOVERFLOW);
	}
	for(at=&pool->chunks;*at&&(*at)->virt<virt;at=&(*at)->next){
		gen_pool_chunk*other=*at;
		if(
			ranges_overlap_uintptr(virt,managed,other->virt,other->size)||
			(phys!=UINT64_MAX&&other->phys!=UINT64_MAX&&ranges_overlap_u64(phys,managed,other->phys,other->size))
		){
			spinlock_unlock(&pool->lock);
			free(chunk);
			RET(EEXIST);
		}
	}
	for(gen_pool_chunk*other=*at;other;other=other->next)
		if(
			ranges_overlap_uintptr(virt,managed,other->virt,other->size)||
			(phys!=UINT64_MAX&&other->phys!=UINT64_MAX&&ranges_overlap_u64(phys,managed,other->phys,other->size))
		){
			spinlock_unlock(&pool->lock);
			free(chunk);
			RET(EEXIST);
		}
	chunk->next=*at,*at=chunk;
	pool->size+=managed,pool->available+=managed;
	spinlock_unlock(&pool->lock);
	return 0;
}

static size_t allocation_units(const gen_pool*pool,size_t size){
	if(!size||size>SIZE_MAX-(pool->granularity-1U))return 0;
	return (size+pool->granularity-1U)/pool->granularity;
}

uintptr_t gen_pool_alloc_align(gen_pool*pool,size_t size,size_t align){
	gen_pool_chunk*chunk;
	size_t units,i,j,bytes;
	uintptr_t result=0,address;
	if(unlikely(!pool||!size)){
		SETERR(EINVAL);
		return 0;
	}
	if(!align)align=pool->granularity;
	if(align<pool->granularity)align=pool->granularity;
	if(unlikely(!(units=allocation_units(pool,size)))){
		SETERR(EOVERFLOW);
		return 0;
	}
	bytes=units*pool->granularity;
	spinlock_lock(&pool->lock);
	if(pool->destroying){
		spinlock_unlock(&pool->lock);
		SETERR(ENODEV);
		return 0;
	}
	for(chunk=pool->chunks;chunk;chunk=chunk->next){
		if(chunk->available<bytes||units>chunk->bits)continue;
		for(i=0;i<=chunk->bits-units;){
			address=chunk->virt+i*pool->granularity;
			if(address%align){
				i++;
				continue;
			}
			for(j=0;j<units&&!chunk_bit_test(chunk,i+j);j++);
			if(j!=units){
				i+=j+1U;
				continue;
			}
			for(j=0;j<units;j++)chunk_bit_set(chunk,i+j);
			chunk->available-=bytes,pool->available-=bytes;
			result=address;
			goto done;
		}
	}
	SETERR(ENOSPC);
	done:
	spinlock_unlock(&pool->lock);
	return result;
}

uintptr_t gen_pool_alloc(gen_pool*pool,size_t size){
	return gen_pool_alloc_align(pool,size,pool?pool->granularity:0);
}

int gen_pool_free(gen_pool*pool,uintptr_t address,size_t size){
	gen_pool_chunk*chunk;
	uintptr_t end,chunk_end;
	size_t units,bytes,offset,first,i;
	if(unlikely(!pool||!size||!(units=allocation_units(pool,size))||!range_end_uintptr(address,units*pool->granularity,&end)))RET(EINVAL);
	bytes=units*pool->granularity;
	spinlock_lock(&pool->lock);
	for(chunk=pool->chunks;chunk;chunk=chunk->next){
		if(!range_end_uintptr(chunk->virt,chunk->size,&chunk_end))continue;
		if(address<chunk->virt||end>chunk_end)continue;
		offset=address-chunk->virt;
		if(offset%pool->granularity){
			spinlock_unlock(&pool->lock);
			RET(EINVAL);
		}
		first=offset/pool->granularity;
		for(i=0;i<units;i++)if(!chunk_bit_test(chunk,first+i)){
			spinlock_unlock(&pool->lock);
			RET(EINVAL);
		}
		for(i=0;i<units;i++)chunk_bit_clear(chunk,first+i);
		chunk->available+=bytes,pool->available+=bytes;
		spinlock_unlock(&pool->lock);
		return 0;
	}
	spinlock_unlock(&pool->lock);
	RET(ENOENT);
}

uint64_t gen_pool_virt_to_phys(gen_pool*pool,uintptr_t address){
	gen_pool_chunk*chunk;
	uint64_t result=UINT64_MAX;
	if(unlikely(!pool)){
		SETERR(EINVAL);
		return UINT64_MAX;
	}
	spinlock_lock(&pool->lock);
	for(chunk=pool->chunks;chunk;chunk=chunk->next)
		if(address>=chunk->virt&&address-chunk->virt<chunk->size){
			if(chunk->phys!=UINT64_MAX)
				result=chunk->phys+(uint64_t)(address-chunk->virt);
			break;
		}
	spinlock_unlock(&pool->lock);
	if(result==UINT64_MAX)SETERR(ENOENT);
	return result;
}

static void*gen_pool_dma_do_alloc(
	gen_pool*pool,size_t size,uint64_t*dma,size_t align,bool zero
){
	uintptr_t address;
	uint64_t physical;
	if(dma)*dma=UINT64_MAX;
	if(unlikely(!dma)){
		SETERR(EINVAL);
		return NULL;
	}
	address=gen_pool_alloc_align(pool,size,align);
	if(!address)return NULL;
	physical=gen_pool_virt_to_phys(pool,address);
	if(physical==UINT64_MAX){
		(void)gen_pool_free(pool,address,size);
		return NULL;
	}
	if(zero)memzero((void*)address,size);
	*dma=physical;
	return (void*)address;
}

void*gen_pool_dma_alloc_align(
	gen_pool*pool,size_t size,uint64_t*dma,size_t align
){
	return gen_pool_dma_do_alloc(pool,size,dma,align,false);
}

void*gen_pool_dma_alloc(gen_pool*pool,size_t size,uint64_t*dma){
	return gen_pool_dma_do_alloc(pool,size,dma,pool?pool->granularity:0,false);
}

void*gen_pool_dma_zalloc_align(
	gen_pool*pool,size_t size,uint64_t*dma,size_t align
){
	return gen_pool_dma_do_alloc(pool,size,dma,align,true);
}

void*gen_pool_dma_zalloc(gen_pool*pool,size_t size,uint64_t*dma){
	return gen_pool_dma_do_alloc(pool,size,dma,pool?pool->granularity:0,true);
}

size_t gen_pool_size(gen_pool*pool){
	size_t result=0;
	if(!pool)return 0;
	spinlock_lock(&pool->lock),result=pool->size,spinlock_unlock(&pool->lock);
	return result;
}

size_t gen_pool_avail(gen_pool*pool){
	size_t result=0;
	if(!pool)return 0;
	spinlock_lock(&pool->lock),result=pool->available,
		spinlock_unlock(&pool->lock);
	return result;
}

bool gen_pool_has_addr(gen_pool*pool,uintptr_t address,size_t size){
	gen_pool_chunk*chunk;
	uintptr_t end,chunk_end;
	bool found=false;
	if(!pool||!range_end_uintptr(address,size,&end))return false;
	spinlock_lock(&pool->lock);
	for(chunk=pool->chunks;chunk;chunk=chunk->next){
		if(!range_end_uintptr(chunk->virt,chunk->size,&chunk_end))continue;
		if(address>=chunk->virt&&end<=chunk_end){
			found=true;
			break;
		}
	}
	spinlock_unlock(&pool->lock);
	return found;
}

int gen_pool_register(
	gen_pool*pool,device*provider,of_node*node,const char*name
){
	gen_pool*it;
	char*copy=NULL;
	fdt tree;
	if(unlikely(!pool||!provider||!node||!(tree=of_node_get_fdt(node))||node->node<0))RET(EINVAL);
	if(name&&unlikely(!(copy=strdup(name))))RET(ENOMEM);
	spinlock_lock(&gen_pool_registry_lock);
	if(pool->registered||pool->destroying){
		spinlock_unlock(&gen_pool_registry_lock),free(copy);
		RET(pool->registered?EALREADY:ENODEV);
	}
	for(it=gen_pool_registry;it;it=it->registry_next)
		if((it->of_fdt==tree&&it->of_node==node->node)||(it->provider==provider&&pool_name_equal(it->name,name)))break;
	if(it){
		spinlock_unlock(&gen_pool_registry_lock);
		free(copy);
		RET(EEXIST);
	}
	free(pool->name),pool->name=copy;
	pool->provider=provider,pool->of_fdt=tree,pool->of_node=node->node;
	pool->registry_next=gen_pool_registry,gen_pool_registry=pool;
	pool->registered=true;
	spinlock_unlock(&gen_pool_registry_lock);
	return 0;
}

int gen_pool_unregister(gen_pool*pool){
	gen_pool**at;
	if(unlikely(!pool))RET(EINVAL);
	spinlock_lock(&gen_pool_registry_lock);
	for(at=&gen_pool_registry;*at&&*at!=pool;at=&(*at)->registry_next);
	if(!*at){
		spinlock_unlock(&gen_pool_registry_lock);
		RET(ENOENT);
	}
	if(pool->users){
		spinlock_unlock(&gen_pool_registry_lock);
		RET(EBUSY);
	}
	spinlock_lock(&pool->lock);
	if(pool->available!=pool->size){
		spinlock_unlock(&pool->lock);
		spinlock_unlock(&gen_pool_registry_lock);
		RET(EBUSY);
	}
	*at=pool->registry_next,pool->registry_next=NULL;
	pool->registered=false,pool->provider=NULL;
	pool->of_fdt=NULL,pool->of_node=-1;
	spinlock_unlock(&pool->lock);
	spinlock_unlock(&gen_pool_registry_lock);
	return 0;
}

gen_pool*gen_pool_get(device*provider,const char*name){
	gen_pool*pool;
	bool overflow=false;
	if(unlikely(!provider))EPRET(EINVAL);
	spinlock_lock(&gen_pool_registry_lock);
	for(pool=gen_pool_registry;pool;pool=pool->registry_next)
		if(pool_discoverable(pool)&&pool->provider==provider&&pool_name_equal(pool->name,name))break;
	if(pool&&pool->users==UINT_MAX)overflow=true,pool=NULL;
	else if(pool)pool->users++;
	spinlock_unlock(&gen_pool_registry_lock);
	if(!pool)SETERR(overflow?EOVERFLOW:EPROBE_DEFER);
	return pool;
}

gen_pool*of_gen_pool_get(of_node*consumer,const char*property,int index){
	of_phandle_args args;
	gen_pool*pool;
	bool overflow=false;
	fdt tree;
	int r;
	if(unlikely(!consumer||!property||index<0))EPRET(EINVAL);
	if((r=of_parse_phandle_with_fixed_args(
		consumer,property,0,index,&args
	))!=0)EPRET(r);
	tree=of_node_get_fdt(&args.node);
	spinlock_lock(&gen_pool_registry_lock);
	for(pool=gen_pool_registry;pool;pool=pool->registry_next)
		if(pool_discoverable(pool)&&pool->of_fdt==tree&&pool->of_node==args.node.node)break;
	if(pool&&pool->users==UINT_MAX)overflow=true,pool=NULL;
	else if(pool)pool->users++;
	spinlock_unlock(&gen_pool_registry_lock);
	if(!pool)SETERR(overflow?EOVERFLOW:EPROBE_DEFER);
	return pool;
}

void gen_pool_put(gen_pool*pool){
	if(!pool)return;
	spinlock_lock(&gen_pool_registry_lock);
	if(pool->users)pool->users--;
	else SETERR(EALREADY);
	spinlock_unlock(&gen_pool_registry_lock);
}
