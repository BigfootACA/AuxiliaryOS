/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM64 Memory Management
 *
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
#include<kernel/log.h>
#include<kernel/memory.h>
#include<kernel/kernel.h>
#include<kernel/sections.h>
#include<mmu.h>
#include<reference/current_el.h>
#include<reference/tcr.h>
#include<reference/ttbr.h>
#include<reference/sctlr.h>
#include<arch/arm64/mmu-upper.h>

uintn_t mm_phys_to_virt(uintn_t phys){
	if(!arm_is_enabled_mmu())return phys;
	if((uintn_t)image_virt_start!=VIRT_KERNEL_START)return phys;
	size_t pks=(uint64_t)image_phy_start;
	size_t kl=(size_t)&kernel_end-(size_t)&kernel_start;
	if(phys>=pks&&phys<pks+kl)return VIRT_KERNEL_START-pks+phys;
	if(phys>PHY_ADDR_MAX)return UINTN_MAX;
	// phys==VIRT_MEMORY_SIZE would land one page past the linear window
	if(phys>=VIRT_MEMORY_SIZE)return UINTN_MAX;
	return phys+VIRT_MEMORY_START;
}

uintn_t mm_virt_to_phys(uintn_t virt){
	if(virt<=PHY_ADDR_MAX){
		if((uintn_t)image_virt_start!=VIRT_KERNEL_START)return virt;
		return UINT64_MAX;
	}
	if(arm_is_enabled_mmu()){
		uint8_t lvl=0;
		table_desc*desc;
		virt_addr_desc va={.address=virt};
		if(!(desc=mmu_lookup_map(virt,&lvl)))return UINT64_MAX;
		uintn_t phys=ADDR_FROM_PAGE(desc->page);
		for(uint8_t l=lvl;l<3;l++)
			phys+=MMU_BLOCK_SIZE(l+1)*virt_level_index(va,l+1);
		return phys+va.blk_off;
	}
	if(virt>=VIRT_KERNEL_START&&virt<VIRT_KERNEL_END){
		size_t pks=(uint64_t)image_phy_start;
		size_t kl=(size_t)&kernel_end-(size_t)&kernel_start;
		size_t off=virt-VIRT_KERNEL_START;
		if(off<kl)return off+pks;
	}
	if(virt>=VIRT_MEMORY_START&&virt<VIRT_MEMORY_END)
		return virt-VIRT_MEMORY_START;
	return UINTN_MAX;
}

void arch_mmu_activate(mmu_table*root){
	ttbr_data ttbr={.value=0};
	tcr_data tcr;
	uintn_t phys;
	if(unlikely(!root))return;
	if(unlikely((phys=mm_virt_to_phys((uintn_t)root))==UINTN_MAX))return;
	/* All address spaces currently share ASID 0 and flush on every switch. */
	ttbr.BADDR=phys>>1;
	arm_write_ttbr0_el1(ttbr);
	mmu_table*upper=arm64_mmu_upper_root_for(root);
	if(upper&&arm_get_mmu_table_el1(1)!=upper)arm_set_mmu_table1_el1(upper);
	tcr=arm_read_tcr_el1();
	if(tcr.r.l.EPD0){
		tcr.r.l.EPD0=false;
		arm_write_tcr_el1(tcr);
	}
	arm_inv_tlb_el1();
}

void arch_mmu_deactivate(void){
	ttbr_data ttbr={.value=0};
	tcr_data tcr=arm_read_tcr_el1();
	mmu_table*upper=arm64_mmu_kernel_root();
	if(upper&&arm_get_mmu_table_el1(1)!=upper)arm_set_mmu_table1_el1(upper);
	if(!tcr.r.l.EPD0){
		tcr.r.l.EPD0=true;
		arm_write_tcr_el1(tcr);
	}
	arm_write_ttbr0_el1(ttbr);
	arm_inv_tlb_el1();
}

bool platform_valid_address(
	uintn_t addr,
	size_t len,
	mode_t mode cdecl_attr_unused
){
	size_t kl=(size_t)&kernel_end-(size_t)&kernel_start;
	if(arm_is_enabled_mmu()){
		size_t block;
		table_desc*desc;
		virt_addr_desc va={.address=addr};
		len+=va.blk_off,va.blk_off=0;
		len=round_up(len,PAGE_SIZE);
		while(len>=PAGE_SIZE){
			uint8_t lvl=0;
			if(!(desc=mmu_lookup_map(va.address,&lvl))||lvl<=0||lvl>3)return false;
			if(has_flag(mode,R_OK)&&!desc->block.accessible)return false;
			if(has_flag(mode,W_OK)&&desc->block.unwritable)return false;
			if(has_flag(mode,X_OK)&&desc->block.priv_noexec)return false;
			block=MMU_BLOCK_SIZE(lvl),len-=block,va.address+=block;
		}
		return len==0;
	}
	if(addr>=VIRT_KERNEL_START&&addr+len<VIRT_KERNEL_START+kl)
		return true;
	if(addr>=VIRT_MEMORY_START&&addr+len<VIRT_MEMORY_END)
		return true;
	return false;
}

int mm_map_virt_to_phy(
	uintn_t virt,
	uintn_t phys,
	size_t len,
	mem_type type,
	memory_map_flags flags
){
	virt_addr_desc va={.address=virt};
	mmu_table*tbl=va.ttbr_sel?arm64_mmu_kernel_root():arm_get_mmu_table_el1(0);
	if(unlikely(!tbl))RET(ERANGE);
	return mmu_map_virt_to_phy(tbl,virt,phys,len,type,flags);
}

int mm_unmap_virt(uintn_t virt,size_t len){
	virt_addr_desc va={.address=virt};
	mmu_table*tbl=va.ttbr_sel?arm64_mmu_kernel_root():arm_get_mmu_table_el1(0);
	if(unlikely(!tbl))RET(ERANGE);
	return mmu_unmap_virt(tbl,virt,len);
}

uintn_t mm_map_kernel_phy_block(
	uintn_t phys,
	size_t len,
	mem_type type,
	memory_map_flags flags
){
	errno=0;
	if(!arm_is_enabled_mmu())return phys;
	if(image_phy_start==image_virt_start)return phys;
	if(image_virt_start!=(void*)VIRT_KERNEL_START)return phys;
	if(unlikely(len<=0))goto inv;
	if(unlikely(phys>PHY_ADDR_MAX))goto inv;
	if(unlikely(phys%PAGE_SIZE!=0))goto inv;
	if(unlikely(len%PAGE_SIZE!=0))goto inv;
	uintn_t pks=(uintn_t)image_phy_start;
	uintn_t vks=(uintn_t)image_virt_start;
	uintn_t kl=(uintn_t)&kernel_end-(uintn_t)&kernel_start;
	// a block that ends exactly at kernel_end is still the kernel alias
	if(phys>=pks&&phys+len<=pks+kl)
		return vks+(phys-pks);
	if(phys+len<=VIRT_MEMORY_SIZE){
		uintn_t virt=phys+VIRT_MEMORY_START;
		int r=mm_map_virt_to_phy(virt,phys,len,type,flags);
		if(r!=0)errno=r;
		return r==0?virt:0;
	}
	errno=ERANGE;
	return 0;
	inv:errno=EINVAL;
	return 0;
}
