/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "gic-v3"
#include"gic-v3-internal.h"
#include<kernel/core/of.h>

static int gic_boot_reserve(uint64_t base,size_t size){
	uint64_t image=(uintn_t)image_phy_start;
	size_t image_size=(uintn_t)&kernel_end-(uintn_t)&kernel_start;
	int r;
	if(!base||base>UINTN_MAX||size>UINTN_MAX-base)return EINVAL;
	if(base<image+image_size&&image<base+size)return EBUSY;
	r=mm_add_phy_mem_simple("gic-lpi",MEM_RESERVED,base,size,MEM_FLAG_RW);
	/* Redistributors share one property table: the first of them reserved it. */
	return r==EEXIST?0:r;
}

void gic_v3_preserve_boot_tables(void){
	fdt tree=fdt_address;
	int node;
	if(!tree)return;
	/* Reserve before heap metadata can overwrite tables left enabled by kexec. */
	for(node=fdt_next_node(tree,-1,NULL);node>=0;node=fdt_next_node(tree,node,NULL)){
		uint64_t stride=0,base,length;
		uint32_t regions=1;
		bool enabled=true;
		int parent;
		if(fdt_node_check_compatible(tree,node,"arm,gic-v3")&&
		   fdt_node_check_compatible(tree,node,"arm,gic-v4"))continue;
		for(int ancestor=node;ancestor>=0;ancestor=of_parent_offset(tree,ancestor))
			if(!fdt_is_enabled(tree,ancestor)){enabled=false;break;}
		if(!enabled)continue;
		parent=of_parent_offset(tree,node);
		if(fdt_getprop_u32(tree,node,"#redistributor-regions",0,&regions)<0)regions=1;
		(void)fdt_getprop_u64(tree,node,"redistributor-stride",0,&stride);
		if(!regions||regions>16||(stride&&(stride<0x20000||stride%SIZE_64KB)))continue;
		for(unsigned region=0;region<regions;region++){
			uintn_t mapped;
			if(!fdt_get_reg_with_parent(tree,node,parent,(int)region+1,&base,&length))break;
			if(base>UINTN_MAX||length>UINTN_MAX-base)continue;
			mapped=mm_map_kernel_phy_mem((uintn_t)base,(size_t)length,MEM_MMIO,(memory_map_flags){.num=MEM_FLAG_RW});
			PANIC_IF(!mapped,"cannot map GIC redistributors before memory initialization");
			for(uint64_t offset=0;offset<length&&length-offset>=SIZE_64KB;){
				uint8_t*rdist=(void*)(mapped+offset);
				uint64_t typer=mmio_read64(rdist+GICR_TYPER);
				uint64_t step=stride?stride:(typer&GICR_TYPER_VLPIS?0x40000U:0x20000U);
				if(mmio_read32(rdist+GICR_CTLR)&GICR_CTLR_ENABLE_LPIS){
					uint64_t property=mmio_read64(rdist+GICR_PROPBASER);
					unsigned bits=(property&0x1fU)+1;
					uint64_t pending=mmio_read64(rdist+GICR_PENDBASER);
					PANIC_IF(bits<14||bits>16,"unsupported inherited GIC LPI ID width: %u",bits);
					int r=gic_boot_reserve(property&UINT64_C(0x000ffffffffff000),SIZE_64KB);
					if(!r)r=gic_boot_reserve(pending&UINT64_C(0x000fffffffff0000),SIZE_64KB);
					PANIC_IF(r,"cannot reserve inherited GIC LPI tables: %s",strerror(r));
				}
				if((typer&GICR_TYPER_LAST)||step>length-offset)break;
				offset+=step;
			}
		}
	}
}
