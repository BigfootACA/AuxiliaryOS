/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * A small exact-page swap backend backed by the compressed RAM block device.
 *
 * This is intentionally bounded and allocation-free: it provides real
 * anonymous-page eviction without recursing into a filesystem or block layer
 * while the machine is already short of memory. The fixed fallback remains
 * available when the optional block backend cannot be initialized.
 *
 */

#define TAG "swap"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/initdata.h>
#include<kernel/core/kernel.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/context.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/swap.h>
#ifdef CONFIG_ZRAM
#include<kernel/storage/zram.h>
#endif
#include<kernel/task/cgroup.h>

#define MM_SWAP_SLOTS 256
#define MM_FILE_CACHE_SLOTS 512

struct swap_slot{
	mm_struct*mm;
	uintn_t va;
	cgroup*cg;
	enum cgroup_memory_kind kind;
	bool used;
};

static struct swap_slot swap_slots[MM_SWAP_SLOTS];
/* The store when there is no compressed device; allocated once at boot. */
static uint8_t(*swap_data)[PAGE_SIZE];
#ifdef CONFIG_ZRAM
static zram_device*swap_zram;
#endif
static size_t swap_used=0;
static spinlock swap_lock=spinlock_initiator;

/* Reclaim cannot allocate, so the store has to exist before anything is evicted. */
static void mm_swap_init(void){
	uint8_t(*data)[PAGE_SIZE];
#ifdef CONFIG_ZRAM
	int r=zram_create("zram0",makedev(ZRAM_MAJOR,0),MM_SWAP_SLOTS*PAGE_SIZE,&swap_zram);
	if(!r)return;
	log_warn("create compressed swap device failed: %s",strerror(r));
#endif
	if(!(data=vzalloc(MM_SWAP_SLOTS*sizeof(*data)))){
		log_warn("swap disabled: %s",strerror(errno));
		return;
	}
	spinlock_lock(&swap_lock);
	__atomic_store_n(&swap_data,data,__ATOMIC_RELEASE);
	spinlock_unlock(&swap_lock);
}
REGISTER_TASK_INIT(mm_swap_init);

static bool swap_has_store(void){
#ifdef CONFIG_ZRAM
	if(swap_zram)return true;
#endif
	return __atomic_load_n(&swap_data,__ATOMIC_ACQUIRE)!=NULL;
}

struct file_cache_slot{
	void*owner;
	size_t index;
	cgroup*cg;
	void(*owner_put)(void*);
	bool used;
};

static struct file_cache_slot file_cache_slots[MM_FILE_CACHE_SLOTS];
/* Allocated once at boot. Without it the store counts as full and pages stay resident. */
static uint8_t(*file_cache_data)[PAGE_SIZE];

static void mm_file_cache_init(void){
	uint8_t(*data)[PAGE_SIZE]=vzalloc(MM_FILE_CACHE_SLOTS*sizeof(*data));
	if(!data){
		log_warn("file cache disabled: %s",strerror(errno));
		return;
	}
	spinlock_lock(&swap_lock);
	file_cache_data=data;
	spinlock_unlock(&swap_lock);
}
REGISTER_TASK_INIT(mm_file_cache_init);

static int find_slot_locked(mm_struct*mm,uintn_t va){
	unsigned i;
	for(i=0;i<MM_SWAP_SLOTS;i++)
		if(swap_slots[i].used&&swap_slots[i].mm==mm&&swap_slots[i].va==va)
			return (int)i;
	return -1;
}

static int find_free_locked(void){
	unsigned i;
	if(!swap_has_store())return -1;
	for(i=0;i<MM_SWAP_SLOTS;i++)if(!swap_slots[i].used)return (int)i;
	return -1;
}

static int file_cache_find_locked(void*owner,size_t index){
	for(unsigned i=0;i<MM_FILE_CACHE_SLOTS;i++)
		if(file_cache_slots[i].used&&file_cache_slots[i].owner==owner&&
			file_cache_slots[i].index==index)return (int)i;
	return -1;
}

int mm_file_cache_store(
	void*owner,size_t index,const void*data,cgroup*cg,
	void(*owner_put)(void*)
){
	int slot=-1;
	cgroup*target;
	if(!owner||!data)return EINVAL;
	target=cgroup_memory_store_target(cg);
	spinlock_lock(&swap_lock);
	slot=file_cache_find_locked(owner,index);
	if(slot>=0){
		spinlock_unlock(&swap_lock);
		cgroup_put(target);
		return EEXIST;
	}
	if(file_cache_data)for(unsigned i=0;i<MM_FILE_CACHE_SLOTS;i++)
		if(!file_cache_slots[i].used){slot=(int)i;break;}
	if(slot<0){
		spinlock_unlock(&swap_lock);
		cgroup_put(target);
		return ENOSPC;
	}
	if(!file_cache_slots[slot].used){
		file_cache_slots[slot].owner=owner;
		file_cache_slots[slot].index=index;
		file_cache_slots[slot].cg=target;
		file_cache_slots[slot].owner_put=owner_put;
		file_cache_slots[slot].used=true;
	}
	/* The slot owns the live target reference. */
	target=NULL;
	memcpy(file_cache_data[slot],data,PAGE_SIZE);
	spinlock_unlock(&swap_lock);
	cgroup_put(target);
	return 0;
}

bool mm_file_cache_peek(void*owner,size_t index,cgroup**origin){
	int slot;
	if(origin)*origin=NULL;
	if(!owner)return false;
	spinlock_lock(&swap_lock);
	slot=file_cache_find_locked(owner,index);
	if(slot>=0&&origin&&file_cache_slots[slot].cg)
		*origin=cgroup_get(file_cache_slots[slot].cg);
	spinlock_unlock(&swap_lock);
	return slot>=0;
}

bool mm_file_cache_take(void*owner,size_t index,void*data){
	int slot;
	cgroup*cg;
	void(*owner_put)(void*)=NULL;
	if(!owner||!data)return false;
	spinlock_lock(&swap_lock);
	slot=file_cache_find_locked(owner,index);
	if(slot<0){
		spinlock_unlock(&swap_lock);
		return false;
	}
	memcpy(data,file_cache_data[slot],PAGE_SIZE);
	cg=file_cache_slots[slot].cg;
	owner_put=file_cache_slots[slot].owner_put;
	memzero(&file_cache_slots[slot],sizeof(file_cache_slots[slot]));
	spinlock_unlock(&swap_lock);
	cgroup_put(cg);
	if(owner_put)owner_put(owner);
	return true;
}

void mm_file_cache_zero_tail(void*owner,size_t index,size_t from){
	int slot;
	if(!owner||from>=PAGE_SIZE)return;
	spinlock_lock(&swap_lock);
	slot=file_cache_find_locked(owner,index);
	if(slot>=0)memzero(file_cache_data[slot]+from,PAGE_SIZE-from);
	spinlock_unlock(&swap_lock);
}

void mm_file_cache_discard(void*owner,size_t index){
	int slot;
	cgroup*cg=NULL;
	void(*owner_put)(void*)=NULL;
	if(!owner)return;
	spinlock_lock(&swap_lock);
	slot=file_cache_find_locked(owner,index);
	if(slot>=0){
		cg=file_cache_slots[slot].cg;
		owner_put=file_cache_slots[slot].owner_put;
		memzero(&file_cache_slots[slot],sizeof(file_cache_slots[slot]));
	}
	spinlock_unlock(&swap_lock);
	cgroup_put(cg);
	if(owner_put)owner_put(owner);
}

void mm_file_cache_discard_owner(void*owner){
	if(!owner)return;
	for(;;){
		cgroup*cg=NULL;
		void(*owner_put)(void*)=NULL;
		bool found=false;
		spinlock_lock(&swap_lock);
		for(unsigned i=0;i<MM_FILE_CACHE_SLOTS;i++)
			if(file_cache_slots[i].used&&file_cache_slots[i].owner==owner){
				cg=file_cache_slots[i].cg;
				owner_put=file_cache_slots[i].owner_put;
				memzero(&file_cache_slots[i],sizeof(file_cache_slots[i]));
				found=true;
				break;
			}
		spinlock_unlock(&swap_lock);
		if(!found)break;
		cgroup_put(cg);
		if(owner_put)owner_put(owner);
	}
}

void mm_file_cache_reparent_cgroup(cgroup*from,cgroup*to){
	unsigned i;
	if(!from||!to||from==to)return;
	for(i=0;i<MM_FILE_CACHE_SLOTS;i++){
		bool moved=false;
		spinlock_lock(&swap_lock);
		if(file_cache_slots[i].used&&file_cache_slots[i].cg==from){
			cgroup_get(to);
			file_cache_slots[i].cg=to;
			moved=true;
		}
		spinlock_unlock(&swap_lock);
		if(moved)cgroup_put(from);
	}
}

size_t mm_swap_capacity(void){
#ifdef CONFIG_ZRAM
	if(swap_zram)return zram_pages(swap_zram);
#endif
	return swap_has_store()?MM_SWAP_SLOTS:0;
}

size_t mm_swap_used(void){
	size_t n;
	spinlock_lock(&swap_lock);
	n=swap_used;
	spinlock_unlock(&swap_lock);
	return n;
}

bool mm_swap_contains(mm_struct*mm,uintn_t va){
	bool found;
	if(unlikely(!mm))return false;
	va=round_down(va,PAGE_SIZE);
	spinlock_lock(&swap_lock);
	found=find_slot_locked(mm,va)>=0;
	spinlock_unlock(&swap_lock);
	return found;
}

int mm_swap_store_cgroup_kind(
	mm_struct*mm,uintn_t va,const void*data,cgroup*cg,
	enum cgroup_memory_kind kind
){
	int slot;
	cgroup*target;
	if(unlikely(!mm||!data))RET(EINVAL);
	target=cgroup_memory_store_target(cg);
	va=round_down(va,PAGE_SIZE);
	spinlock_lock(&swap_lock);
	if(find_slot_locked(mm,va)>=0){
		spinlock_unlock(&swap_lock);
		cgroup_put(target);
		RET(EEXIST);
	}
	if((slot=find_free_locked())<0){
		spinlock_unlock(&swap_lock);
		cgroup_put(target);
		RET(ENOSPC);
	}
#ifdef CONFIG_ZRAM
	if(swap_zram){
		if(zram_store_page(swap_zram,(size_t)slot,data)!=0){
			spinlock_unlock(&swap_lock);
			cgroup_put(target);
			RET(ENOSPC);
		}
	}else
#endif
	/* The slot owns the live target reference. */
	memcpy(swap_data[slot],data,PAGE_SIZE);
	swap_slots[slot].mm=mm;
	swap_slots[slot].va=va;
	swap_slots[slot].cg=target;
	swap_slots[slot].kind=kind;
	swap_slots[slot].used=true;
	swap_used++;
	spinlock_unlock(&swap_lock);
	return 0;
}

int mm_swap_store_cgroup(
	mm_struct*mm,uintn_t va,const void*data,cgroup*cg
){
	return mm_swap_store_cgroup_kind(
		mm,va,data,cg,CGROUP_MEMORY_ANON
	);
}

int mm_swap_store(mm_struct*mm,uintn_t va,const void*data){
	return mm_swap_store_cgroup(mm,va,data,NULL);
}

int mm_swap_read(mm_struct*mm,uintn_t va,void*data){
	int slot;
	if(unlikely(!mm||!data))RET(EINVAL);
	va=round_down(va,PAGE_SIZE);
	spinlock_lock(&swap_lock);
	if((slot=find_slot_locked(mm,va))<0){
		spinlock_unlock(&swap_lock);
		RET(ENOENT);
	}
#ifdef CONFIG_ZRAM
	if(swap_zram){
		int r=zram_read_page(swap_zram,(size_t)slot,data);
		if(r){
			spinlock_unlock(&swap_lock);
			return r;
		}
	}else
#endif
	memcpy(data,swap_data[slot],PAGE_SIZE);
	spinlock_unlock(&swap_lock);
	return 0;
}

cgroup*mm_swap_origin(mm_struct*mm,uintn_t va){
	return mm_swap_origin_kind(mm,va,NULL);
}

cgroup*mm_swap_origin_kind(
	mm_struct*mm,uintn_t va,enum cgroup_memory_kind*kind
){
	int slot;
	cgroup*cg=NULL;
	if(kind)*kind=CGROUP_MEMORY_ANON;
	if(unlikely(!mm))return NULL;
	va=round_down(va,PAGE_SIZE);
	spinlock_lock(&swap_lock);
	if((slot=find_slot_locked(mm,va))>=0){
		if(kind)*kind=swap_slots[slot].kind;
		if(swap_slots[slot].cg)cg=cgroup_get(swap_slots[slot].cg);
	}
	spinlock_unlock(&swap_lock);
	return cg;
}

bool mm_swap_discard(mm_struct*mm,uintn_t va){
	int slot;
	cgroup*cg=NULL;
	if(unlikely(!mm))return false;
	va=round_down(va,PAGE_SIZE);
	spinlock_lock(&swap_lock);
	if((slot=find_slot_locked(mm,va))<0){
		spinlock_unlock(&swap_lock);
		return false;
	}
#ifdef CONFIG_ZRAM
	if(swap_zram)zram_discard_page(swap_zram,(size_t)slot);
#endif
	cg=swap_slots[slot].cg;
	memzero(&swap_slots[slot],sizeof(swap_slots[slot]));
	if(swap_used>0)swap_used--;
	spinlock_unlock(&swap_lock);
	cgroup_put(cg);
	return true;
}

size_t mm_swap_discard_range(mm_struct*mm,uintn_t start,uintn_t end){
	size_t discarded=0;
	unsigned i;
	cgroup*dropped[MM_SWAP_SLOTS];
	size_t ndropped=0;
	if(unlikely(!mm||start>=end))return 0;
	spinlock_lock(&swap_lock);
	for(i=0;i<MM_SWAP_SLOTS;i++){
		if(!swap_slots[i].used||swap_slots[i].mm!=mm)continue;
		if(swap_slots[i].va<start||swap_slots[i].va>=end)continue;
		#ifdef CONFIG_ZRAM
		if(swap_zram)zram_discard_page(swap_zram,i);
		#endif
		dropped[ndropped++]=swap_slots[i].cg;
		memzero(&swap_slots[i],sizeof(swap_slots[i]));
		if(swap_used>0)swap_used--;
		discarded++;
	}
	spinlock_unlock(&swap_lock);
	for(i=0;i<ndropped;i++)cgroup_put(dropped[i]);
	return discarded;
}

void mm_swap_drop_mm(mm_struct*mm){
	if(mm)(void)mm_swap_discard_range(mm,VIRT_USER_START,VIRT_USER_END);
}

int mm_swap_clone_page(mm_struct*src,mm_struct*dst,uintn_t va){
	int from,to;
	if(unlikely(!src||!dst))RET(EINVAL);
	va=round_down(va,PAGE_SIZE);
	spinlock_lock(&swap_lock);
	if((from=find_slot_locked(src,va))<0){
		spinlock_unlock(&swap_lock);
		return 0;
	}
	if((to=find_free_locked())<0){
		spinlock_unlock(&swap_lock);
		RET(ENOSPC);
	}
	#ifdef CONFIG_ZRAM
	if(swap_zram){
		if(zram_clone_page(swap_zram,(size_t)from,(size_t)to)!=0){
			spinlock_unlock(&swap_lock);
			RET(ENOSPC);
		}
	}else
#endif
	memcpy(swap_data[to],swap_data[from],PAGE_SIZE);
	if(swap_slots[from].cg)cgroup_get(swap_slots[from].cg);
	swap_slots[to].mm=dst;
	swap_slots[to].va=va;
	swap_slots[to].cg=swap_slots[from].cg;
	swap_slots[to].kind=swap_slots[from].kind;
	swap_slots[to].used=true;
	swap_used++;
	spinlock_unlock(&swap_lock);
	return 1;
}

int mm_swap_clone_range(mm_struct*src,mm_struct*dst,uintn_t start,uintn_t end){
	int copied=0;
	if(unlikely(!src||!dst))return -EINVAL;
	spinlock_lock(&swap_lock);
	for(unsigned i=0;i<MM_SWAP_SLOTS;i++){
		int to;
		// the slots the copies take are dst's, never src's, so none is copied twice
		if(!swap_slots[i].used||swap_slots[i].mm!=src||swap_slots[i].va<start||swap_slots[i].va>=end)continue;
		if((to=find_free_locked())<0){
			spinlock_unlock(&swap_lock);
			return -ENOSPC;
		}
		#ifdef CONFIG_ZRAM
		if(swap_zram){
			if(zram_clone_page(swap_zram,i,(size_t)to)!=0){
				spinlock_unlock(&swap_lock);
				return -ENOSPC;
			}
		}else
		#endif
		memcpy(swap_data[to],swap_data[i],PAGE_SIZE);
		if(swap_slots[i].cg)cgroup_get(swap_slots[i].cg);
		swap_slots[to].mm=dst;
		swap_slots[to].va=swap_slots[i].va;
		swap_slots[to].cg=swap_slots[i].cg;
		swap_slots[to].kind=swap_slots[i].kind;
		swap_slots[to].used=true;
		swap_used++;
		copied++;
	}
	spinlock_unlock(&swap_lock);
	return copied;
}

void mm_swap_reparent_cgroup(cgroup*from,cgroup*to){
	unsigned i;
	if(!from||!to||from==to)return;
	for(i=0;i<MM_SWAP_SLOTS;i++){
		bool moved=false;
		spinlock_lock(&swap_lock);
		if(swap_slots[i].used&&swap_slots[i].cg==from){
			cgroup_get(to);
			swap_slots[i].cg=to;
			moved=true;
		}
		spinlock_unlock(&swap_lock);
		if(moved)cgroup_put(from);
	}
}

bool mm_swap_move(mm_struct*mm,uintn_t from,uintn_t to){
	int slot;
	if(unlikely(!mm))return false;
	from=round_down(from,PAGE_SIZE),to=round_down(to,PAGE_SIZE);
	spinlock_lock(&swap_lock);
	if(find_slot_locked(mm,to)>=0||(slot=find_slot_locked(mm,from))<0){
		spinlock_unlock(&swap_lock);
		return false;
	}
	swap_slots[slot].va=to;
	spinlock_unlock(&swap_lock);
	return true;
}
