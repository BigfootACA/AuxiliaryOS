/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "mmu"
#include"mmu-private.h"
#include<kernel/mm/unusable.h>
#include<kernel/mm/page.h>

/*
 * The boot page-table pool: one L3 table per 2 MiB of RAM. Its pages come
 * in pieces: one normally, after a kexec handover whose unusable pages leave
 * no run long enough one per usable run of a reserved stretch. Piece i holds
 * pool pages first..first+pages; pieces ascend in both index and address.
 */
typedef struct pool_piece{
	uintn_t base;	/* physical */
	uintn_t virt;	/* once mapped */
	size_t first;
	size_t pages;
}pool_piece;

static spinlock pool_lock=spinlock_initiator;
static uint8_t*pool_bitmap;
static pool_piece pool_one,*pool_pieces=&pool_one;
static size_t pool_piece_count,pool_pieces_mapped;
static size_t pool_pages,pool_online,pool_hint;

/*
 * The last mapped piece whose key (first index, or virtual base) is at most
 * value. Mapped pieces come first and ascend in both.
 */
static const pool_piece*pool_find(uintn_t value,bool by_virt){
	size_t low=0,high=__atomic_load_n(&pool_pieces_mapped,__ATOMIC_ACQUIRE);
	while(low<high){
		size_t mid=low+(high-low)/2;
		uintn_t key=by_virt?pool_pieces[mid].virt:pool_pieces[mid].first;
		if(key<=value)low=mid+1;
		else high=mid;
	}
	return low?&pool_pieces[low-1]:NULL;
}

static uintn_t pool_address(size_t index){
	const pool_piece*piece=pool_find(index,false);
	if(!piece||index-piece->first>=piece->pages)return 0;
	return piece->virt+(index-piece->first)*PAGE_SIZE;
}

static bool pool_index(uintn_t address,size_t*index){
	const pool_piece*piece=pool_find(address,true);
	if(!piece||(address-piece->virt)/PAGE_SIZE>=piece->pages)return false;
	*index=piece->first+(address-piece->virt)/PAGE_SIZE;
	return true;
}

mmu_table*arm64_mmu_alloc_boot_table(void){
	mmu_table*table=NULL;
	uintn_t flags=spinlock_lock_irqsave(&pool_lock);
	for(size_t i=pool_hint;i<pool_online;i++){
		uint8_t bit=1U<<(i%8);
		if(pool_bitmap[i/8]&bit)continue;
		pool_bitmap[i/8]|=bit;
		pool_hint=i+1;
		table=(void*)pool_address(i);
		break;
	}
	spinlock_unlock_irqrestore(&pool_lock,flags);
	return table;
}

bool arm64_mmu_free_boot_table(mmu_table*table){
	size_t index;
	if(!pool_piece_count||!pool_index((uintn_t)table,&index))return false;
	uintn_t flags=spinlock_lock_irqsave(&pool_lock);
	uint8_t bit=1U<<(index%8);
	if(!WARN_ON(!(pool_bitmap[index/8]&bit))){
		pool_bitmap[index/8]&=~bit;
		pool_hint=MIN(pool_hint,index);
	}
	spinlock_unlock_irqrestore(&pool_lock,flags);
	return true;
}

/* Map a reserved piece and bring its pages online, 2 MiB at a time. */
static int pool_online_piece(pool_piece*piece){
	memory_map_flags mapping={.num=MEM_FLAG_RW};
	size_t bytes=piece->pages*PAGE_SIZE;
	uintn_t physical=piece->base;
	/* Admit each mapped part before allocating the next part's tables.
	 * This bootstraps even a pool larger than the static or early heaps. */
	for(size_t offset=0;offset<bytes;){
		size_t length=MIN(bytes-offset,SIZE_2MB);
		uintn_t address=mm_map_kernel_phy_block(physical+offset,length,MEM_KERNEL,mapping);
		if(!address){
			log_error("cannot map boot page tables at 0x%"FMT_HN": %s",physical+offset,strerr);
			return errno?:ENOMEM;
		}
		uintn_t flags=spinlock_lock_irqsave(&pool_lock);
		if(!offset){
			piece->virt=address;
			__atomic_store_n(&pool_pieces_mapped,pool_pieces_mapped+1,__ATOMIC_RELEASE);
		}
		for(size_t i=pool_online;i<piece->first+(offset+length)/PAGE_SIZE;i++)
			pool_bitmap[i/8]&=~(1U<<(i%8));
		offset+=length;
		pool_online=piece->first+offset/PAGE_SIZE;
		spinlock_unlock_irqrestore(&pool_lock,flags);
	}
	return 0;
}

int mm_mmu_prepare_boot(size_t ram_size){
	if(pool_bitmap)return EALREADY;
	if(!ram_size||ram_size>SIZE_MAX-(SIZE_2MB-1))return ERANGE;
	/* One L3 table per RAM block. The ordinary allocator supplies any
	 * additional image, sparse-range and device tables once it is online. */
	size_t pages=round_up(ram_size,SIZE_2MB)/SIZE_2MB;
	/* The page array may need tables of its own, too, if no run holds it. */
	if(mm_unusable_active())pages+=ram_size/PAGE_SIZE*sizeof(page)/SIZE_2MB+4;
	if(pages>SIZE_MAX/PAGE_SIZE)return ERANGE;
	size_t bytes=pages*PAGE_SIZE,placed=0;
	uint8_t*bitmap=mm_early_alloc(round_up(pages,8)/8,8);
	if(!bitmap)return ENOMEM;
	memset(bitmap,0xff,round_up(pages,8)/8);
	pool_bitmap=bitmap,pool_pages=pages;
	/* one piece if a run holds it, else one per usable run of a stretch */
	uintn_t physical=mm_early_try_reserve_phys("page tables",bytes,PAGE_SIZE),end;
	size_t span=0,count=0,run;
	if(physical){
		pool_one=(pool_piece){.base=physical,.first=0,.pages=pages};
		pool_piece_count=1;
		int r=pool_online_piece(&pool_one);
		if(!r)log_info("boot page table pool: %"FMT_S" bytes for %"FMT_S" bytes of RAM",bytes,ram_size);
		return r;
	}
	if(!(physical=mm_early_reserve_stretch("page tables",bytes,PAGE_SIZE,&span))){
		log_error("cannot reserve %"FMT_S" bytes of boot page tables for %"FMT_S" bytes of RAM",bytes,ram_size);
		return ENOMEM;
	}
	end=physical+span;
	for(uintn_t at=physical;(run=mm_usable_next(&at,end));at+=run)count++;
	if(!(pool_pieces=mm_early_alloc(count*sizeof(*pool_pieces),8))){
		pool_pieces=&pool_one;
		return ENOMEM;
	}
	for(uintn_t at=physical;placed<bytes&&(run=mm_usable_next(&at,end));at+=run){
		size_t take=MIN(run,bytes-placed);
		pool_piece*piece=&pool_pieces[pool_piece_count];
		*piece=(pool_piece){.base=at,.first=placed/PAGE_SIZE,.pages=take/PAGE_SIZE};
		pool_piece_count++;
		int r=pool_online_piece(piece);
		if(r)return r;
		placed+=take;
	}
	if(placed<bytes)return ENOMEM;
	log_info("boot page table pool: %"FMT_S" bytes for %"FMT_S" bytes of RAM in %"FMT_S" pieces",
		bytes,ram_size,pool_piece_count);
	return 0;
}
