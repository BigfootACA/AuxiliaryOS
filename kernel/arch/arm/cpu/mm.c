/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARMv7-LPAE memory management
 */

#define TAG "mm"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdint.h>
#include<limits.h>
#include<platform.h>
#include<kernel/core/log.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/unusable.h>
#include<kernel/core/kernel.h>
#include<kernel/core/sections.h>
#include<mmu.h>

#define ARM_TTBCR_EPD0 BIT(7)
#define ARM_TTBR1_ROOT_OFFSET (2*sizeof(table_desc))

uintn_t mm_phys_to_virt(uintn_t phys){
	uintn_t kernel_phys,kernel_size;
	if(!arm_is_enabled_mmu())return phys;
	if((uintn_t)image_virt_start!=VIRT_KERNEL_START)return phys;
	kernel_phys=(uintn_t)image_phy_start;
	kernel_size=(uintn_t)&kernel_end-(uintn_t)&kernel_start;
	if(
		phys>=kernel_phys&&
		(uint64_t)phys<(uint64_t)kernel_phys+kernel_size
	)return VIRT_KERNEL_START+(phys-kernel_phys);
	if(phys>=VIRT_MEMORY_SIZE)return UINTN_MAX;
	return VIRT_MEMORY_START+phys;
}

uintn_t mm_virt_to_phys(uintn_t virt){
	uint8_t level=0;
	uint64_t phys;
	table_desc*desc;
	virt_addr_desc va={.address=virt};
	if(!arm_is_enabled_mmu())return virt;
	if(!(desc=mmu_lookup_map(virt,&level)))return UINTN_MAX;
	if(level<MMU_ROOT_LEVEL||level>MMU_LAST_LEVEL)return UINTN_MAX;
	phys=ADDR_FROM_PAGE(desc->page);
	for(uint8_t current=level;current<MMU_LAST_LEVEL;current++)
		phys+=(uint64_t)MMU_BLOCK_SIZE(current+1)*
			virt_level_index(va,current+1);
	phys+=va.blk_off;
	return phys<=UINTN_MAX?(uintn_t)phys:UINTN_MAX;
}

void arch_mmu_activate(mmu_table*root){
	uint32_t ttbcr;
	uintn_t phys;
	if(unlikely(!root))return;
	phys=mm_virt_to_phys((uintn_t)root);
	if(unlikely(phys==UINTN_MAX||phys%PAGE_SIZE))return;
	/* Address spaces currently use ASID 0 and flush on every switch. */
	arm_write_ttbr0((uint64_t)phys);
	ttbcr=arm_read_ttbcr();
	if(ttbcr&ARM_TTBCR_EPD0)arm_write_ttbcr(ttbcr&~ARM_TTBCR_EPD0);
	arm_inv_tlb_el1();
}

void arch_mmu_deactivate(void){
	uint32_t ttbcr=arm_read_ttbcr();
	if(!(ttbcr&ARM_TTBCR_EPD0))arm_write_ttbcr(ttbcr|ARM_TTBCR_EPD0);
	arm_write_ttbr0(0);
	arm_inv_tlb_el1();
}

bool platform_valid_address(uintn_t addr,size_t len,mode_t mode){
	uint64_t at=addr,end=(uint64_t)addr+len;
	if(end>(uint64_t)UINT32_MAX+1)return false;
	if(!arm_is_enabled_mmu())return true;
	while(at<end){
		uint8_t level=0;
		uint64_t block,next;
		table_desc*desc=mmu_lookup_map((uintn_t)at,&level);
		if(!desc||level<MMU_ROOT_LEVEL||level>MMU_LAST_LEVEL)return false;
		if(has_flag(mode,R_OK)&&!desc->block.accessible)return false;
		if(has_flag(mode,W_OK)&&desc->block.unwritable)return false;
		if(has_flag(mode,X_OK)&&(
			desc->block.priv_noexec||desc->block.unpriv_noexec
		))return false;
		block=MMU_BLOCK_SIZE(level);
		next=(at&~(block-1))+block;
		if(next<=at)return false;
		at=MIN(next,end);
	}
	return true;
}

static mmu_table*current_mmu_table(uintn_t virt){
	uint64_t raw=virt<VIRT_MEMORY_START?arm_read_ttbr0():arm_read_ttbr1();
	uintn_t phys=(uintn_t)(raw&PHY_ADDR_MAX),table;
	if(virt>=VIRT_MEMORY_START){
		if(phys<ARM_TTBR1_ROOT_OFFSET)return NULL;
		phys-=ARM_TTBR1_ROOT_OFFSET;
	}
	if(!phys)return NULL;
	table=mm_phys_to_virt(phys);
	return table==UINTN_MAX?NULL:(mmu_table*)table;
}

int mm_map_virt_to_phy(
	uintn_t virt,
	uintn_t phys,
	size_t len,
	mem_type type,
	memory_map_flags flags
){
	mmu_table*table=current_mmu_table(virt);
	uint64_t end=(uint64_t)virt+len;
	if(unlikely(
		end>(uint64_t)UINT32_MAX+1||
		(virt<VIRT_MEMORY_START&&end>VIRT_MEMORY_START)
	))RET(ERANGE);
	if(unlikely(!table))RET(ERANGE);
	if((mm_unusable_active()||type!=MEM_MMIO)&&mm_range_marked(phys,len)){
		log_warn("not mapping 0x%"FMT_HN"+0x%zx: it holds memory the old system kept",phys,len);
		RET(EACCES);
	}
	return mmu_map_virt_to_phy(table,virt,phys,len,type,flags);
}

int mm_unmap_virt(uintn_t virt,size_t len){
	mmu_table*table=current_mmu_table(virt);
	uint64_t end=(uint64_t)virt+len;
	if(unlikely(
		end>(uint64_t)UINT32_MAX+1||
		(virt<VIRT_MEMORY_START&&end>VIRT_MEMORY_START)
	))RET(ERANGE);
	if(unlikely(!table))RET(ERANGE);
	return mmu_unmap_virt(table,virt,len);
}

uintn_t mm_map_kernel_phy_block(
	uintn_t phys,
	size_t len,
	mem_type type,
	memory_map_flags flags
){
	uint64_t end,kernel_end_phys;
	uintn_t kernel_phys,kernel_size,virt;
	int r;
	errno=0;
	if(!arm_is_enabled_mmu())return phys;
	if(image_phy_start==image_virt_start)return phys;
	if(image_virt_start!=(void*)VIRT_KERNEL_START)return phys;
	if(unlikely(!len||phys%PAGE_SIZE||len%PAGE_SIZE))goto invalid;
	if(mm_phy_is_initialized()&&mm_phy_range_nomap(phys,len)){
		errno=EACCES;
		return 0;
	}
	end=(uint64_t)phys+len;
	if(unlikely(end>(uint64_t)UINT32_MAX+1))goto range;
	kernel_phys=(uintn_t)image_phy_start;
	kernel_size=(uintn_t)&kernel_end-(uintn_t)&kernel_start;
	kernel_end_phys=(uint64_t)kernel_phys+kernel_size;
	if(phys>=kernel_phys&&end<=kernel_end_phys)
		return VIRT_KERNEL_START+(phys-kernel_phys);
	if(end<=VIRT_MEMORY_SIZE){
		virt=VIRT_MEMORY_START+phys;
		r=mm_map_virt_to_phy(virt,phys,len,type,flags);
		if(unlikely(r!=0))errno=r;
		return r==0?virt:0;
	}
	range:
	errno=ERANGE;
	return 0;
	invalid:
	errno=EINVAL;
	return 0;
}
