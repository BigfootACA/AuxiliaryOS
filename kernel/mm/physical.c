/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Generate physical memory map and initialize
 *
 */

#define TAG "mm"
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<limits.h>
#include<errno.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stddef.h>
#include<string.h>
#include<libfdt.h>
#include<list.h>
#include<kernel/kernel.h>
#include<kernel/sections.h>
#include<kernel/spinlock.h>
#include<kernel/driver.h>
#include<kernel/memory.h>
#include<kernel/log.h>

typedef struct phy_memory_map_entry{
	list list;
	memory_map entry;
}phy_memory_map_entry;

list*phy_mem_maps=NULL;
bool mem_map_initialized=false;
static spinlock map_lock=spinlock_initiator;

bool mm_get_phy_map_item(memory_map*item,mem_type type,size_t id){
	list*l;
	size_t i=0;
	if(unlikely(!item))return false;
	spinlock_lock(&map_lock);
	if(unlikely(((l=list_first(phy_mem_maps)))))do{
		container_val(map,l,phy_memory_map_entry,list);
		if(type!=MEM_UNKNOWN&&map->entry.type!=type)continue;
		if(i++!=id)continue;
		memcpy(item,&map->entry,sizeof(memory_map));
		spinlock_unlock(&map_lock);
		return true;
	}while((l=list_next(l)));
	spinlock_unlock(&map_lock);
	return false;
}

bool mm_lookup_phy_map_item(memory_map*item,uintn_t base){
	list*l;
	spinlock_lock(&map_lock);
	if(unlikely(((l=list_first(phy_mem_maps)))))do{
		container_val(map,l,phy_memory_map_entry,list);
		// we are looking for the entry that contains base
		if(base<map->entry.base)continue;
		if(base>=map->entry.base+map->entry.size)continue;
		if(item)memcpy(item,&map->entry,sizeof(memory_map));
		spinlock_unlock(&map_lock);
		return true;
	}while((l=list_next(l)));
	spinlock_unlock(&map_lock);
	return false;
}

size_t mm_get_phy_map_count(void){
	spinlock_lock(&map_lock);
	int r=list_count(phy_mem_maps);
	spinlock_unlock(&map_lock);
	return likely(r>0)?(size_t)r:0;
}

size_t mm_get_phy_type_size(mem_type type){
	list*l;
	size_t cnt=0;
	spinlock_lock(&map_lock);
	if((likely((l=list_first(phy_mem_maps)))))do{
		container_val(map,l,phy_memory_map_entry,list);
		if(type==MEM_UNKNOWN||map->entry.type==type)
			cnt+=map->entry.size;
	}while((l=list_next(l)));
	spinlock_unlock(&map_lock);
	return cnt;
}

static bool map_sort(list*l1,list*l2){
	if(unlikely(!l1||!l2))return false;
	container_val(m1,l1,phy_memory_map_entry,list);
	container_val(m2,l2,phy_memory_map_entry,list);
	if(m1->entry.base!=m2->entry.base)
		return m1->entry.base>m2->entry.base;
	if(m1->entry.type!=m2->entry.type)
		return m1->entry.type>m2->entry.type;
	if(m1->entry.size!=m2->entry.size)
		return m1->entry.size>m2->entry.size;
	return false;
}

static int raw_add(memory_map*item){
	phy_memory_map_entry*ent;
	ent=zalloc(sizeof(phy_memory_map_entry));
	if(unlikely(!ent))RET(ENOSPC);
	memcpy(&ent->entry,item,sizeof(memory_map));
	list_obj_add(&phy_mem_maps,&ent->list);
	return 0;
}

static size_t mm_strip_empty(void){
	list*l,*n;
	size_t cnt=0;
	if(unlikely((l=list_first(phy_mem_maps))))do{
		n=list_next(l);
		container_val(e,l,phy_memory_map_entry,list);
		if(e->entry.size!=0)continue;
		list_obj_strip(&phy_mem_maps,l);
		free(e);
		cnt++;
	}while((l=n));
	return cnt;
}

struct addr_dsc{
	phy_memory_map_entry*e;
	memory_map*m;
	uint64_t start,end,size;
};

static void load_dsc(struct addr_dsc*d,phy_memory_map_entry*e){
	memzero(d,sizeof(struct addr_dsc));
	if(unlikely(!e))return;
	d->e=e;
	d->m=&e->entry;
	d->start=d->m->base;
	d->size=d->m->size;
	d->end=d->start+d->size;
}

static bool mm_mem_split(void){
	list*l,*n,*p;
	memory_map ins;
	struct addr_dsc prev,cur,next;
	if(unlikely((l=list_first(phy_mem_maps))))do{
		if(!(p=list_prev(l)))continue;
		load_dsc(&prev,container_of(p,phy_memory_map_entry,list));
		load_dsc(&cur,container_of(l,phy_memory_map_entry,list));
		if(unlikely(!cur.e||!prev.e))continue;
		if(cur.start<prev.start)continue;
		if(cur.start>=prev.end)continue;
		prev.m->size=cur.start-prev.start;
		if(cur.end<prev.end){
			memcpy(&ins,prev.m,sizeof(ins));
			ins.base=cur.end;
			ins.size=prev.size-prev.m->size-cur.size;
			raw_add(&ins);
		}else if((n=list_next(l)))do{
			load_dsc(&next,container_of(n,phy_memory_map_entry,list));
			/*
			 * cur.end==next.start means the two ranges are merely
			 * adjacent, not overlapping. Treating that as an overlap
			 * used to clip next down to a zero size, after which
			 * mm_strip_empty() deleted the whole entry.
			 */
			if(cur.end<=next.start)break;
			if(cur.end>next.end)continue;
			// keep the tail of next, which starts where cur ends
			next.m->size=next.end-cur.end;
			next.m->base=cur.end;
			break;
		}while((n=list_next(n)));
		return true;
	}while((l=list_next(l)));
	return false;
}

static bool mm_mem_merge(void){
	list*l,*p;
	struct addr_dsc prev,cur;
	if(unlikely((l=list_first(phy_mem_maps))))do{
		if(!(p=list_prev(l)))continue;
		load_dsc(&prev,container_of(p,phy_memory_map_entry,list));
		load_dsc(&cur,container_of(l,phy_memory_map_entry,list));
		if(!cur.e||!prev.e)continue;
		if(cur.m->type==MEM_HEAP)continue;
		if(strncmp(
			cur.m->name,prev.m->name,
			sizeof(cur.m->name)-1
		)!=0)continue;
		if(cur.m->type!=prev.m->type)continue;
		if(cur.m->flags.num!=prev.m->flags.num)continue;
		if(cur.start!=prev.end)continue;
		prev.m->size+=cur.size;
		list_obj_strip(&phy_mem_maps,l);
		free(cur.e);
		return true;
	}while((l=list_next(l)));
	return false;
}

void mm_phy_map_sort(void){
	bool changed=false;
	spinlock_lock(&map_lock);
	do{
		changed=false;
		if(mm_strip_empty()>0)changed=true;
		if(list_sort(phy_mem_maps,map_sort)>0)changed=true;
		if(mm_mem_split())changed=true;
		if(mm_mem_merge())changed=true;
	}while(changed);
	spinlock_unlock(&map_lock);
}

int mm_add_phy_mem(memory_map*item){
	int r;
	if(unlikely(!item))RET(EINVAL);
	if(unlikely(item->size<=0))RET(EINVAL);
	if(unlikely(item->base%PAGE_SIZE!=0))RET(EINVAL);
	if(unlikely(item->size%PAGE_SIZE!=0))RET(EINVAL);
	if(unlikely(!item->name[0]))RET(EINVAL);
	if(unlikely(item->type<=MEM_UNKNOWN))RET(EINVAL);
	if(unlikely(item->type>=MEM_LAST))RET(EINVAL);
	if(WARN_ON(item->base>PHY_ADDR_MAX))RET(EINVAL);
	// also catches a size that wraps or runs off the top of the address space
	if(WARN_ON(item->size>PHY_ADDR_MAX-item->base))RET(EINVAL);
	spinlock_lock(&map_lock);
	r=raw_add(item);
	spinlock_unlock(&map_lock);
	if(likely(r==0)){
		if(mem_map_initialized)mm_mmu_update(item);
		mm_phy_map_sort();
	}
	return r;
}

int mm_add_device_mem_locked(device*dev,device_mem*mem){
	int r;
	memory_map item;
	/*
	 * The physical map is keyed by physical addresses, so look it up with
	 * mem->real. mem->base is the virtual alias device_add_mem() installed.
	 */
	if(
		mm_lookup_phy_map_item(&item,mem->real)&&
		(item.type==MEM_MMIO)&&
		(mem->real+mem->length<=item.base+item.size)
	)RET(EEXIST);
	r=mm_add_phy_mem_simple(
		dev->id,MEM_MMIO,
		mem->real,mem->length,
		MEM_FLAG_RW
	);
	log_verbose(
		"reserve mmio device %s "
		"memory 0x%"FMT_H64" - 0x%"FMT_H64,
		dev->id,mem->real,mem->real+mem->length
	);
	if(unlikely(r!=0))log_verbose("reserve failed: %s",strerror(r));
	return r;
}
spinlock_lock_func(
	mm_add_device_mem,int,(device*dev,device_mem*mem),
	(dev,mem),&dev->lock,dev&&dev->driver,SETERR(EINVAL)
)

int mm_add_device_locked(device*dev){
	int r,e=0;
	device_mem*mem;
	if(unlikely(!dev||!dev->driver))RET(EINVAL);
	if(likely((mem=dev->res)))do{
		if((r=mm_add_device_mem_locked(dev,mem))!=0)e=r;
	}while((mem=mem->next));
	RET(e);
}
spinlock_lock_func(
	mm_add_device,int,(device*dev),
	(dev),&dev->lock,dev&&dev->driver,SETERR(EINVAL)
)

static void mm_add_devices(void){
	list_ext*l;
	if(unlikely((l=list_first_ext(drv_devices))))do{
		LIST_DATA_DECLARE(dev,l,device*);
		mm_add_device(dev);
	}while((l=list_next_ext(l)));
}

void mm_phy_init(void){
	if(mem_map_initialized)return;
	mm_scan_memory_fdt();
	mm_scan_memory_uefi();
	mm_add_phy_mem_ptr_simple(
		"kernel",MEM_KERNEL,image_phy_start,
		(uintn_t)&kernel_end-(uintn_t)&kernel_start,
		MEM_FLAG_RWX
	);
	if(fdt_phy_address)mm_add_phy_mem_ptr_simple(
		"fdt",MEM_KERNEL,fdt_phy_address,
		fdt_totalsize(fdt_address),
		MEM_FLAG_READABLE
	);
	mm_add_devices();
	mm_add_phy_mem_range_simple("nullptr",MEM_RESERVED,0,PAGE_SIZE,0);
	mm_print_phy_map();
	PANIC_IF(
		mm_get_phy_type_size(MEM_AVAILABLE)<MIN_MEMORY,
		"Physical memory too small to run kernel"
	);
	mem_map_initialized=true;
}

bool mm_phy_is_initialized(void){
	return mem_map_initialized;
}

const char*mm_phy_mem_type_to_str(mem_type type,const char*def){
	switch(type){
		case MEM_MMIO:      return "mmio";
		case MEM_HEAP:      return "heap";
		case MEM_RESERVED:  return "resv";
		case MEM_AVAILABLE: return "avail";
		case MEM_KERNEL:    return "kern";
		case MEM_FIRMWARE:  return "firm";
		default:return def;
	}
}
