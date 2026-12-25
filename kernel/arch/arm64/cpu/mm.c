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
#include<kernel/core/log.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/unusable.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/core/sections.h>
#include<mmu.h>
#include<reference/current_el.h>
#include<reference/tcr.h>
#include<reference/ttbr.h>
#include<reference/sctlr.h>
#include<arch/arm64/mmu-upper.h>

bool mm_arch_exec_implies_read(void)
{
	uint64_t mmfr1;
	unsigned int pan_feature;

	asm volatile("mrs %0, id_aa64mmfr1_el1" : "=r" (mmfr1));
	pan_feature = (unsigned int)(mmfr1 >> 20) & 15U;
	/* Without FEAT_EPAN, executable user mappings are also readable. */
	return pan_feature < 2U || pan_feature == 15U;
}

uintn_t mm_phys_to_virt(uintn_t phys){
	if(unlikely(!arm_is_enabled_mmu()))return phys;
	if((uintn_t)image_virt_start!=VIRT_KERNEL_START)return phys;
	size_t pks=(uint64_t)image_phy_start;
	size_t kl=(size_t)&kernel_end-(size_t)&kernel_start;
	if(phys>=pks&&phys<pks+kl)return VIRT_KERNEL_START-pks+phys;
	if(unlikely(phys>PHY_ADDR_MAX))return UINTN_MAX;
	if(unlikely(phys>=VIRT_MEMORY_SIZE))return UINTN_MAX;
	return phys+VIRT_MEMORY_START;
}

uintn_t mm_virt_to_phys(uintn_t virt){
	if(unlikely(virt<=PHY_ADDR_MAX)){
		if((uintn_t)image_virt_start!=VIRT_KERNEL_START)return virt;
		return UINTN_MAX;
	}
	if(likely(arm_is_enabled_mmu())){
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

bool mm_virt_is_normal(const void*address,size_t size){
	uintn_t virt=(uintn_t)address;
	if(unlikely(!address||!size||virt>UINTN_MAX-size))return false;
	if(!arm_is_enabled_mmu())return true;
	while(size){
		uint8_t level=0;
		table_desc*desc=mmu_lookup_map(virt,&level);
		if(unlikely(!desc||!desc->valid))return false;
		if(desc->type==TABLE_DESC_TABLE&&level<3)return false;
		switch(desc->block.mair_index){
			case MAIR_INDEX_DEFAULT:
			case MAIR_INDEX_NON_CACHE:
			case MAIR_INDEX_WRITE_THROUGH:
			case MAIR_INDEX_WRITE_BACK:break;
			default:return false;
		}
		size_t block=MMU_BLOCK_SIZE(level);
		size_t span=block-(virt&(block-1));
		if(span>size)span=size;
		virt+=span,size-=span;
	}
	return true;
}

void arch_mmu_activate(mmu_table*root){
	ttbr_data ttbr={.value=0};
	tcr_data tcr;
	uintn_t phys;
	if(unlikely(!root))return;
	phys=mm_virt_to_phys((uintn_t)root);
	if(unlikely(phys==UINTN_MAX))return;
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
	if(len&&len-1>UINTN_MAX-addr)return false;
	if(likely(arm_is_enabled_mmu())){
		size_t block;
		table_desc*desc;
		while(len){
			uint8_t lvl=0;
			if(!(desc=mmu_lookup_map(addr,&lvl))||lvl<=0||lvl>3)return false;
			if(has_flag(mode,R_OK)&&!desc->block.accessible)return false;
			if(has_flag(mode,W_OK)&&desc->block.unwritable)return false;
			if(has_flag(mode,X_OK)&&desc->block.priv_noexec)return false;
			block=MMU_BLOCK_SIZE(lvl);
			block=MIN(len,block-(addr&(block-1)));
			len-=block;
			if(len)addr+=block;
		}
		return true;
	}
	if(addr>=VIRT_KERNEL_START&&addr<VIRT_KERNEL_START+kl&&len<=VIRT_KERNEL_START+kl-addr)
		return true;
	if(addr>=VIRT_MEMORY_START&&addr<VIRT_MEMORY_END&&len<=VIRT_MEMORY_END-addr)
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
	/*
	 * Every kernel mapping of a physical range ends here. A kexec
	 * handover's marked pages belong to the old system: no mapping may
	 * cover one, as Linux keeps ioremap()/memremap() off RAM and memblock
	 * nomap memory out of the linear map. The physical map's own linear
	 * map (mm_mmu_update()) maps only the unmarked runs of an entry; any
	 * other request that covers a marked page is refused whole, so no
	 * mapping ever has a hole and unmapping stays strict.
	 */
	/*
	 * A refused handover has no trustworthy RAM bitmap, so every non-empty
	 * range is marked by mm_range_marked().  Device registers are different:
	 * they are not RAM owned by the old system, and the early serial device
	 * must remain mappable so the fatal handover error can be reported.
	 */
	bool reclaim=false;
	if(type==MEM_RESERVED){
		memory_map item;
		uint64_t end=phys+len;
		if(end>=phys&&mm_lookup_phy_map_item(&item,phys)&&item.type==MEM_RESERVED&&
			!strcmp(item.name,"fmreclaim")&&phys>=item.base&&end<=item.base+item.size)
			reclaim=true;
	}
	if(!reclaim&&(mm_unusable_active()||type!=MEM_MMIO)&&mm_range_marked(phys,len)){
		log_warn("not mapping 0x%"FMT_HN"+0x%zx: it holds memory the old system kept",phys,len);
		RET(EACCES);
	}
	return mmu_map_virt_to_phy(tbl,virt,phys,len,type,flags);
}

int mm_map_marked(uintn_t virt,uintn_t phys,size_t len,mem_type type,memory_map_flags flags){
	virt_addr_desc va={.address=virt};
	mmu_table*tbl=va.ttbr_sel?arm64_mmu_kernel_root():arm_get_mmu_table_el1(0);
	if(unlikely(!tbl||!mm_unusable_active()||!len||phys%PAGE_SIZE||len%PAGE_SIZE||len>UINTN_MAX-phys))RET(EINVAL);
	for(size_t off=0;off<len;off+=PAGE_SIZE)
		if(!mm_range_marked(phys+off,PAGE_SIZE))RET(EACCES);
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
	if(unlikely(!arm_is_enabled_mmu()))return phys;
	if(unlikely(image_phy_start==image_virt_start))return phys;
	if(unlikely(image_virt_start!=(void*)VIRT_KERNEL_START))return phys;
	if(unlikely(len<=0))goto inv;
	if(unlikely(phys>PHY_ADDR_MAX))goto inv;
	if(unlikely(phys%PAGE_SIZE!=0))goto inv;
	if(unlikely(len%PAGE_SIZE!=0))goto inv;
	if(mm_phy_is_initialized()&&mm_phy_range_nomap(phys,len)){
		errno=EACCES;
		return 0;
	}
	uintn_t pks=(uintn_t)image_phy_start;
	uintn_t vks=(uintn_t)image_virt_start;
	uintn_t kl=(uintn_t)&kernel_end-(uintn_t)&kernel_start;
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
