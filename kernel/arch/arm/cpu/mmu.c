/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARMv7-LPAE MMU initialization
 */

#define TAG "mmu"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdint.h>
#include<string.h>
#include<limits.h>
#include<platform.h>
#include<readable.h>
#include<kernel/core/log.h>
#include<kernel/mm/cache.h>
#include<kernel/mm/memory.h>
#include<kernel/core/kernel.h>
#include<kernel/core/sections.h>
#include<mmu.h>

#define ARM_LPAE_TTBCR U(0xB5013501)
#define ARM_LPAE_MAIR0 U(0xBB4400FF)
#define ARM_LPAE_MAIR1 U(0x000000FF)
#define ARM_TTBCR_EPD0 BIT(7)
#define ARM_SCTLR_M    BIT(0)
#define ARM_SCTLR_C    BIT(2)
#define ARM_SCTLR_I    BIT(12)

/* ID_MMFR0.VMSA == 5 is the first encoding with long descriptors. */
#define ARM_ID_MMFR0_VMSA_MASK U(0xf)
#define ARM_ID_MMFR0_VMSA_LPAE U(5)

mmu_table*mmu_linear_table=NULL;
mmu_table*mmu_virtual_table=NULL;

void mm_mmu_update(memory_map*item){
	int r;
	uintn_t linear;
	bool expected_highmem;
	if(unlikely(!item))return;
	if(unlikely(
		item->base>UINTN_MAX||item->size>SIZE_MAX||
		item->size>(uint64_t)UINTN_MAX+1-item->base
	)){
		log_error("physical map entry 0x%"FMT_H64" is outside ARM32",item->base);
		return;
	}
	if(item->flags.bits.nomap){
		linear=mm_phys_to_virt((uintn_t)item->base);
		size_t size=linear==UINTN_MAX?0:(size_t)MIN(item->size,VIRT_MEMORY_SIZE-item->base);
		r=size?mmu_unmap_virt_sparse((void*)mm_phys_to_virt((uintn_t)mmu_virtual_table),linear,size):0;
		if(!r)r=mmu_unmap_virt_sparse((void*)mm_phys_to_virt((uintn_t)mmu_linear_table),(uintn_t)item->base,(size_t)item->size);
		PANIC_IF(r,"cannot exclude no-map range 0x%"FMT_H64": %s",item->base,strerror(r));
		return;
	}
	linear=mm_map_kernel_phy_block(
		(uintn_t)item->base,(size_t)item->size,item->type,item->flags
	);
	expected_highmem=item->type==MEM_AVAILABLE&&(
		item->base>=VIRT_MEMORY_SIZE||
		item->size>VIRT_MEMORY_SIZE-item->base
	);
	if(linear==0&&!expected_highmem)log_error(
		"map 0x%"FMT_H64" failed: %s",item->base,strerr
	);
	linear=mm_phys_to_virt((uintn_t)mmu_linear_table);
	if(linear==UINTN_MAX)return;
	r=mmu_map_virt_to_phy(
		(mmu_table*)linear,item->base,item->base,
		(size_t)item->size,item->type,item->flags
	);
	if(r!=0)log_error(
		"map linear 0x%"FMT_H64" failed: %s",
		item->base,strerror(r)
	);
}

void mm_mmu_init(void){
	char buff[32];
	size_t id,cnt=0;
	memory_map item;
	log_debug(
		"cpu physical address %u bits (%s)",(unsigned)PHY_ADDR_BITS,
		readable_int(buff,ULL(1)<<PHY_ADDR_BITS)
	);
	for(id=0;mm_get_phy_map_item(&item,MEM_UNKNOWN,id);id++){
		mm_mmu_update(&item);
		cnt++;
	}
	PANIC_IF(cnt==0,"No any MMU entry updated");
	log_debug("updated %"FMT_S" entires",cnt);
}

static void disable_mmu_cache(void){
	uint32_t sctlr;
	arm_data_sync_barrier();
	sctlr=arm_read_sctlr();
	sctlr&=~(ARM_SCTLR_M|ARM_SCTLR_C|ARM_SCTLR_I);
	arm_write_sctlr(sctlr);
	arm_data_sync_barrier();
	arm_ins_sync_barrier();
}

static void enable_mmu_cache(void){
	uint32_t sctlr=arm_read_sctlr();
	arm_inv_tlb_el1();
	sctlr|=ARM_SCTLR_M|ARM_SCTLR_C|ARM_SCTLR_I;
	arm_write_sctlr(sctlr);
	arm_data_sync_barrier();
	arm_ins_sync_barrier();
}

int mmu_early_init_table(void){
	int r;
	size_t size;
	uintn_t start,root0_phys,root1_phys;
	mmu_table*root0=NULL,*root1=NULL;
	memory_map_flags flags={.num=MEM_FLAG_RWX};
	if((arm_read_id_mmfr0()&ARM_ID_MMFR0_VMSA_MASK)<ARM_ID_MMFR0_VMSA_LPAE)
		RET(ENOTSUP);
	start=(uintn_t)image_phy_start;
	size=(uintn_t)&kernel_end-(uintn_t)&kernel_start;
	if(unlikely(
		!size||start%PAGE_SIZE||
		(uint64_t)start+size>VIRT_MEMORY_START||
		(uint64_t)VIRT_KERNEL_START+size>(uint64_t)UINT32_MAX+1
	))RET(ERANGE);
	/* Preserve the first relocation pass and the live setup stack. */
	cache_wb_data((void*)start,size);
	disable_mmu_cache();
	arm_write_ttbcr(ARM_LPAE_TTBCR);
	arm_write_mair0(ARM_LPAE_MAIR0);
	arm_write_mair1(ARM_LPAE_MAIR1);
	if(unlikely(!(root0=mmu_alloc_tbl())))RET(ENOMEM);
	if(unlikely(!(root1=mmu_alloc_tbl()))){
		mmu_free_tbl(root0);
		RET(ENOMEM);
	}
	r=mmu_map_virt_to_phy(root0,start,start,size,MEM_KERNEL,flags);
	if(unlikely(r!=0))goto fail;
	r=mmu_map_virt_to_phy(
		root1,VIRT_KERNEL_START,start,size,MEM_KERNEL,flags
	);
	if(unlikely(r!=0))goto fail;
	root0_phys=(uintn_t)root0;
	root1_phys=(uintn_t)root1;
	if(unlikely(
		root0_phys%PAGE_SIZE||root1_phys%PAGE_SIZE||
		root1_phys>UINTN_MAX-2*sizeof(table_desc)
	)){
		r=ERANGE;
		goto fail;
	}
	mmu_linear_table=root0;
	mmu_virtual_table=root1;
	cache_wb_data(&mmu_tbl,mmu_tbl_size);
	arm_data_sync_barrier();
	arm_write_ttbr0((uint64_t)root0_phys);
	/* TTBR1 covers 0x80000000 onward, so its L1 walk starts at entry 2. */
	arm_write_ttbr1((uint64_t)root1_phys+2*sizeof(table_desc));
	arm_inv_tlb_el1();
	enable_mmu_cache();
	RET(0);

	fail:
	mmu_free_tbl_rec(root1,MMU_ROOT_LEVEL);
	mmu_free_tbl_rec(root0,MMU_ROOT_LEVEL);
	return r;
}

int mmu_early_init_post_table(void){
	uint32_t ttbcr=arm_read_ttbcr();
	if(!(ttbcr&ARM_TTBCR_EPD0))arm_write_ttbcr(ttbcr|ARM_TTBCR_EPD0);
	arm_write_ttbr0(0);
	arm_inv_tlb_el1();
	return 0;
}
