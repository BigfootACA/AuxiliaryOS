/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "mmu"
#include"mmu-private.h"

/*
 * The boot page-table pool: one L3 table per 2 MiB of RAM. Its pages come
 * in pieces: one normally, several after a kexec handover whose unusable
 * pages leave no run long enough. Piece i holds pool pages first..first+pages.
 */
#define POOL_PIECES 64U
typedef struct pool_piece{
	uintn_t base;
	size_t first;
	size_t pages;
}pool_piece;

static spinlock pool_lock=spinlock_initiator;
static uint8_t*pool_bitmap;
static pool_piece pool_pieces[POOL_PIECES];
static unsigned pool_piece_count;
static size_t pool_pages,pool_online,pool_hint;

static uintn_t pool_address(size_t index){
	for(unsigned i=0;i<pool_piece_count;i++)
		if(index>=pool_pieces[i].first&&index-pool_pieces[i].first<pool_pieces[i].pages)
			return pool_pieces[i].base+(index-pool_pieces[i].first)*PAGE_SIZE;
	return 0;
}

static bool pool_index(uintn_t address,size_t*index){
	for(unsigned i=0;i<pool_piece_count;i++)
		if(address>=pool_pieces[i].base&&(address-pool_pieces[i].base)/PAGE_SIZE<pool_pieces[i].pages){
			*index=pool_pieces[i].first+(address-pool_pieces[i].base)/PAGE_SIZE;
			return true;
		}
	return false;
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
	uintn_t physical=piece->base;	/* becomes the piece's virtual base below */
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
		if(!offset)piece->base=address;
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
	if(pages>SIZE_MAX/PAGE_SIZE)return ERANGE;
	size_t bytes=pages*PAGE_SIZE,placed=0;
	uint8_t*bitmap=mm_early_alloc(round_up(pages,8)/8,8);
	if(!bitmap)return ENOMEM;
	memset(bitmap,0xff,round_up(pages,8)/8);
	pool_bitmap=bitmap,pool_pages=pages;
	/* one piece if a run holds it, else the largest runs first */
	while(placed<bytes){
		size_t take=MIN(bytes-placed,round_down(mm_early_largest_phys(PAGE_SIZE),PAGE_SIZE));
		uintn_t physical=take&&pool_piece_count<POOL_PIECES?
			mm_early_try_reserve_phys("page tables",take,PAGE_SIZE):0;
		if(!physical){
			log_error("cannot reserve %"FMT_S" bytes of boot page tables for %"FMT_S" bytes of RAM (%"FMT_S" placed in %u pieces)",
				bytes,ram_size,placed,pool_piece_count);
			return ENOMEM;
		}
		pool_piece*piece=&pool_pieces[pool_piece_count];
		*piece=(pool_piece){.base=physical,.first=placed/PAGE_SIZE,.pages=take/PAGE_SIZE};
		pool_piece_count++;
		int r=pool_online_piece(piece);
		if(r)return r;
		placed+=take;
	}
	if(pool_piece_count>1)
		log_info("boot page table pool: %"FMT_S" bytes for %"FMT_S" bytes of RAM in %u pieces",bytes,ram_size,pool_piece_count);
	else log_info("boot page table pool: %"FMT_S" bytes for %"FMT_S" bytes of RAM",bytes,ram_size);
	return 0;
}
