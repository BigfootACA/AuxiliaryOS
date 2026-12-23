/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"runtime-map.h"
#include<mmu.h>
#include<platform.h>
#include<reference/current_el.h>
#include<reference/tcr.h>
#include<kernel/mm/cache.h>
#include<errno.h>

/* Identity and virtual maps each need an L3 table for every 2 MiB runtime
 * span, plus their shared upper levels. */
#define PROBE_TABLE_ORDER 10U
#define PROBE_IDENTITY_END UINT64_C(0x100000000)

typedef struct probe_translation{
	mm_pinned_region*memory;
	size_t used;
	unsigned root_level;
	bool el2;
}probe_translation;

static mmu_table*next_table(probe_translation*map){
	if(map->used>=mm_pinned_size(map->memory)/PAGE_SIZE)return NULL;
	return mm_pinned_data(map->memory)+map->used++*PAGE_SIZE;
}

static mmu_table*child_table(probe_translation*map,table_desc*entry,unsigned level){
	uint64_t base=mm_pinned_phys(map->memory);
	if(entry->valid&&entry->type==TABLE_DESC_TABLE){
		uint64_t address=ADDR_FROM_PAGE(entry->page);
		if(address<base||address-base>=mm_pinned_size(map->memory))return NULL;
		return mm_pinned_data(map->memory)+(address-base);
	}
	mmu_table*child=next_table(map);
	if(!child)return NULL;
	if(entry->valid){
		if(!level||level>=3)return NULL;
		uint64_t physical=ADDR_FROM_PAGE(entry->block.page);
		for(unsigned i=0;i<ARRAY_SIZE(child->entry);i++){
			child->entry[i]=*entry;
			child->entry[i].block.page=ADDR_TO_PAGE(physical+i*MMU_BLOCK_SIZE(level+1));
			child->entry[i].type=level==2?TABLE_DESC_BLOCK_L3:TABLE_DESC_BLOCK;
		}
	}
	uint64_t physical=base+((uint8_t*)child-(uint8_t*)mm_pinned_data(map->memory));
	*entry=(table_desc){.valid=true,.type=TABLE_DESC_TABLE,.page=ADDR_TO_PAGE(physical)};
	return child;
}

static bool map_pages(probe_translation*map,const efi_memory_descriptor*descriptor,bool identity){
	uint64_t physical=descriptor->physical_start.uintn;
	uint64_t virtual=identity?physical:descriptor->virtual_start.uintn;
	for(size_t i=0;i<descriptor->pages;i++,physical+=PAGE_SIZE,virtual+=PAGE_SIZE){
		virt_addr_desc address={.address=virtual};
		mmu_table*table=mm_pinned_data(map->memory);
		for(unsigned level=map->root_level;level<3;level++){
			table=child_table(map,&table->entry[virt_level_index(address,level)],level);
			if(!table)return false;
		}
		table_desc entry={0};
		entry.valid=true;
		entry.type=TABLE_DESC_BLOCK_L3;
		entry.block.page=ADDR_TO_PAGE(physical);
		entry.block.mair_index=(descriptor->attribute&(EFI_MEMORY_UC|EFI_MEMORY_UCE|EFI_MEMORY_WC))?
			MAIR_INDEX_DEVICE:MAIR_INDEX_DEFAULT;
		entry.block.accessible=true;
		entry.block.shareable=true;
		entry.block.shareable_inner=true;
		entry.block.unwritable=(descriptor->attribute&EFI_MEMORY_RO)!=0;
		bool nx=(descriptor->attribute&EFI_MEMORY_XP)!=0;
		entry.block.priv_noexec=nx&&!map->el2;
		entry.block.unpriv_noexec=!map->el2||nx;
		table->entry[virt_level_index(address,3)]=entry;
	}
	return true;
}

/* One loader descriptor may join RX code with the RW/NX pages next to it. Like a
 * loader reading the MAT, take the permissions from the firmware's own ranges. */
static bool map_descriptor(probe_translation*map,const efi_retained_state*state,const efi_memory_descriptor*descriptor,bool identity){
	uint64_t start=descriptor->physical_start.uintn,bytes=descriptor->pages*PAGE_SIZE;
	size_t pages=0;
	for(size_t i=0;i<state->memory_count;i++){
		efi_memory_descriptor part=state->memory[i];
		if(part.physical_start.uintn<start||part.physical_start.uintn-start>=bytes)continue;
		part.virtual_start.uintn=descriptor->virtual_start.uintn+(part.physical_start.uintn-start);
		if(!map_pages(map,&part,false)||(identity&&!map_pages(map,&part,true)))return false;
		pages+=part.pages;
	}
	return pages==descriptor->pages;
}

/* The virtual windows of low memory start at 4 GiB, so its identity aliases must
 * end below them. Runtime device windows such as a high PCI ECAM may lie above:
 * accept those whose identity alias meets no virtual window. */
static bool identity_fits(const kexec_physical_probe*probe,const efi_memory_descriptor*descriptor){
	uint64_t start=descriptor->physical_start.uintn,end=start+descriptor->pages*PAGE_SIZE;
	if(end<=PROBE_IDENTITY_END)return true;
	if(descriptor->type!=efi_mmio)return false;
	for(size_t i=0;i<probe->runtime_count;i++){
		const efi_memory_descriptor*other=probe->runtime_map+i;
		uint64_t window=other->virtual_start.uintn;
		if(start<window+other->pages*PAGE_SIZE&&window<end)return false;
	}
	return true;
}

mm_pinned_region*kexec_probe_runtime_map(
	kexec_physical_probe*probe,const efi_retained_state*state,bool el2,bool identity,uint64_t*root,uint64_t*tcr_out
){
	if(!probe||!state||!probe->runtime_count||probe->runtime_count>ARRAY_SIZE(probe->runtime_map))EPRET(EINVAL);
	tcr_data tcr=arm_read_tcr_el1();
	tcr.r.l.EPD0=false;
	tcr.r.l.EPD1=true;
	unsigned t0sz=tcr.r.l.T0SZ;
	unsigned root_level=t0sz>16?(t0sz-16)/VIRT_ADDR_LEVEL:0;
	if(root_level>MMU_LAST_LEVEL)EPRET(EINVAL);
	probe_translation map={
		.memory=mm_pinned_alloc(PROBE_TABLE_ORDER),
		.root_level=root_level,
		.el2=el2,
	};
	if(!map.memory)return NULL;
	if(!next_table(&map)){
		mm_pinned_unref(map.memory);
		EPRET(ENOMEM);
	}
	for(size_t i=0;i<probe->runtime_count;i++){
		const efi_memory_descriptor*descriptor=probe->runtime_map+i;
		if(!identity_fits(probe,descriptor)){
			mm_pinned_unref(map.memory);
			EPRET(E2BIG);
		}
		if(!map_descriptor(&map,state,descriptor,identity)){
			mm_pinned_unref(map.memory);
			EPRET(E2BIG);
		}
	}
	/* Keep the continuation probe and its stack reachable while TTBR0 contains
	 * only the probe itself and the retained Runtime regions. */
	efi_memory_descriptor probe_memory={
		.type=efi_rs_data,
		.physical_start.uintn=probe->expected.pc,
		.pages=8,
	};
	if(!map_pages(&map,&probe_memory,true)){
		mm_pinned_unref(map.memory);
		EPRET(E2BIG);
	}
	efi_memory_descriptor uart_memory={
		.type=efi_mmio,
		.physical_start.uintn=probe->uart,
		.pages=1,
		.attribute=EFI_MEMORY_UC|EFI_MEMORY_XP,
	};
	if(!map_pages(&map,&uart_memory,true)){
		mm_pinned_unref(map.memory);
		EPRET(E2BIG);
	}
	if(!identity&&probe->trap_virtual&&probe->trap_physical){
		/* A stale physical wrapper target from a pre-SVAM cached stub must
		 * not succeed through an identity alias after the switch. Map that
		 * numeric page to a probe-owned trap slot instead. */
		efi_memory_descriptor trap={
			.type=efi_rs_code,
			.physical_start.uintn=probe->trap_physical,
			.virtual_start.uintn=probe->trap_virtual,
			.pages=1,
			.attribute=EFI_MEMORY_RUNTIME|EFI_MEMORY_RO,
		};
		if(!map_pages(&map,&trap,false)){
			mm_pinned_unref(map.memory);
			EPRET(E2BIG);
		}
	}
	if(tcr_out)*tcr_out=tcr.value;
	if(root)*root=mm_pinned_phys(map.memory);
	cache_wb_data(mm_pinned_data(map.memory),mm_pinned_size(map.memory));
	return map.memory;
}
