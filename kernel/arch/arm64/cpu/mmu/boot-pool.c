/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "mmu"
#include"mmu-private.h"

static spinlock pool_lock=spinlock_initiator;
static uint8_t*pool_bitmap;
static uintn_t pool_base;
static size_t pool_pages,pool_online,pool_hint;

mmu_table*arm64_mmu_alloc_boot_table(void){
	mmu_table*table=NULL;
	uintn_t flags=spinlock_lock_irqsave(&pool_lock);
	for(size_t i=pool_hint;i<pool_online;i++){
		uint8_t bit=1U<<(i%8);
		if(pool_bitmap[i/8]&bit)continue;
		pool_bitmap[i/8]|=bit;
		pool_hint=i+1;
		table=(void*)(pool_base+i*PAGE_SIZE);
		break;
	}
	spinlock_unlock_irqrestore(&pool_lock,flags);
	return table;
}

bool arm64_mmu_free_boot_table(mmu_table*table){
	uintn_t address=(uintn_t)table;
	if(!pool_base||address<pool_base||address-pool_base>=pool_pages*PAGE_SIZE)return false;
	size_t index=(address-pool_base)/PAGE_SIZE;
	uintn_t flags=spinlock_lock_irqsave(&pool_lock);
	uint8_t bit=1U<<(index%8);
	if(!WARN_ON(!(pool_bitmap[index/8]&bit))){
		pool_bitmap[index/8]&=~bit;
		pool_hint=MIN(pool_hint,index);
	}
	spinlock_unlock_irqrestore(&pool_lock,flags);
	return true;
}

int mm_mmu_prepare_boot(size_t ram_size){
	if(pool_bitmap)return EALREADY;
	if(!ram_size||ram_size>SIZE_MAX-(SIZE_2MB-1))return ERANGE;
	/* One L3 table per RAM block. The ordinary allocator supplies any
	 * additional image, sparse-range and device tables once it is online. */
	size_t pages=round_up(ram_size,SIZE_2MB)/SIZE_2MB;
	if(pages>SIZE_MAX/PAGE_SIZE)return ERANGE;
	size_t bytes=pages*PAGE_SIZE;
	uint8_t*bitmap=mm_early_alloc(round_up(pages,8)/8,8);
	uintn_t physical=bitmap?mm_early_reserve_phys("page tables",bytes,PAGE_SIZE):0;
	if(!physical){
		if(bitmap)mm_early_free(bitmap);
		log_error("cannot reserve %"FMT_S" bytes of boot page tables for %"FMT_S" bytes of RAM",bytes,ram_size);
		return ENOMEM;
	}
	memset(bitmap,0xff,round_up(pages,8)/8);
	pool_bitmap=bitmap,pool_pages=pages;
	memory_map_flags mapping={.num=MEM_FLAG_RW};
	/* Admit each mapped piece before allocating the next piece's tables.
	 * This bootstraps even a pool larger than the static or early heaps. */
	for(size_t offset=0;offset<bytes;){
		size_t length=MIN(bytes-offset,SIZE_2MB);
		uintn_t address=mm_map_kernel_phy_block(physical+offset,length,MEM_KERNEL,mapping);
		if(!address){
			log_error("cannot map boot page tables at 0x%"FMT_HN": %s",physical+offset,strerr);
			return errno?:ENOMEM;
		}
		uintn_t flags=spinlock_lock_irqsave(&pool_lock);
		if(!offset)pool_base=address;
		for(size_t i=pool_online;i<(offset+length)/PAGE_SIZE;i++)pool_bitmap[i/8]&=~(1U<<(i%8));
		offset+=length;
		pool_online=offset/PAGE_SIZE;
		spinlock_unlock_irqrestore(&pool_lock,flags);
	}
	log_info("boot page table pool: %"FMT_S" bytes for %"FMT_S" bytes of RAM",bytes,ram_size);
	return 0;
}
