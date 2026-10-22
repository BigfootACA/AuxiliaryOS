/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * A small exact-page swap backend reserved in the kernel image.
 *
 * This is intentionally bounded and allocation-free: it provides real
 * anonymous-page eviction without recursing into a filesystem or block layer
 * while the machine is already short of memory. A future disk backend can
 * replace the storage operations without changing VMA/PTE semantics.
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
#include<kernel/core/kernel.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/context.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/swap.h>

#define MM_SWAP_SLOTS 256

struct swap_slot{
	mm_struct*mm;
	uintn_t va;
	bool used;
};

static struct swap_slot swap_slots[MM_SWAP_SLOTS];
static uint8_t swap_data[MM_SWAP_SLOTS][PAGE_SIZE] cdecl_attr(aligned(PAGE_SIZE));
static size_t swap_used=0;
static spinlock swap_lock=spinlock_initiator;

static int find_slot_locked(mm_struct*mm,uintn_t va){
	unsigned i;
	for(i=0;i<MM_SWAP_SLOTS;i++)
		if(swap_slots[i].used&&swap_slots[i].mm==mm&&swap_slots[i].va==va)
			return (int)i;
	return -1;
}

static int find_free_locked(void){
	unsigned i;
	for(i=0;i<MM_SWAP_SLOTS;i++)if(!swap_slots[i].used)return (int)i;
	return -1;
}

size_t mm_swap_capacity(void){
	return MM_SWAP_SLOTS;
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

int mm_swap_store(mm_struct*mm,uintn_t va,const void*data){
	int slot;
	if(unlikely(!mm||!data))RET(EINVAL);
	va=round_down(va,PAGE_SIZE);
	spinlock_lock(&swap_lock);
	if(find_slot_locked(mm,va)>=0){
		spinlock_unlock(&swap_lock);
		RET(EEXIST);
	}
	if((slot=find_free_locked())<0){
		spinlock_unlock(&swap_lock);
		RET(ENOSPC);
	}
	memcpy(swap_data[slot],data,PAGE_SIZE);
	swap_slots[slot].mm=mm;
	swap_slots[slot].va=va;
	swap_slots[slot].used=true;
	swap_used++;
	spinlock_unlock(&swap_lock);
	return 0;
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
	memcpy(data,swap_data[slot],PAGE_SIZE);
	spinlock_unlock(&swap_lock);
	return 0;
}

bool mm_swap_discard(mm_struct*mm,uintn_t va){
	int slot;
	if(unlikely(!mm))return false;
	va=round_down(va,PAGE_SIZE);
	spinlock_lock(&swap_lock);
	if((slot=find_slot_locked(mm,va))<0){
		spinlock_unlock(&swap_lock);
		return false;
	}
	memzero(&swap_slots[slot],sizeof(swap_slots[slot]));
	if(swap_used>0)swap_used--;
	spinlock_unlock(&swap_lock);
	return true;
}

size_t mm_swap_discard_range(mm_struct*mm,uintn_t start,uintn_t end){
	size_t discarded=0;
	unsigned i;
	if(unlikely(!mm||start>=end))return 0;
	spinlock_lock(&swap_lock);
	for(i=0;i<MM_SWAP_SLOTS;i++){
		if(!swap_slots[i].used||swap_slots[i].mm!=mm)continue;
		if(swap_slots[i].va<start||swap_slots[i].va>=end)continue;
		memzero(&swap_slots[i],sizeof(swap_slots[i]));
		if(swap_used>0)swap_used--;
		discarded++;
	}
	spinlock_unlock(&swap_lock);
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
	memcpy(swap_data[to],swap_data[from],PAGE_SIZE);
	swap_slots[to].mm=dst;
	swap_slots[to].va=va;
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
		memcpy(swap_data[to],swap_data[i],PAGE_SIZE);
		swap_slots[to].mm=dst;
		swap_slots[to].va=swap_slots[i].va;
		swap_slots[to].used=true;
		swap_used++;
		copied++;
	}
	spinlock_unlock(&swap_lock);
	return copied;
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
