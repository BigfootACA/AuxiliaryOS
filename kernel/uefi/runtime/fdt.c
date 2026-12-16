//
// Created by bigfoot on 2023/6/17.
//

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<limits.h>
#include<errno.h>
#include<libfdt.h>
#include<efi/efi_spec.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/firmware/efi-rt.h>
#include<kernel/mm/memory.h>
#include<kernel/core/sections.h>
#include<crc.h>

enum compact_map_result {
	COMPACT_MAP_OK,
	COMPACT_MAP_INVALID,
	COMPACT_MAP_FULL,
};

static efi_memory_descriptor compact_map[MEM_MAP_MAX];

static bool efi_memory_descriptors_adjacent(
	const efi_memory_descriptor*last,const efi_memory_descriptor*d)
{
	uint64_t span;
	if(last->type != d->type || last->attribute != d->attribute)
		return false;
	if(last->pages > UINT64_MAX / PAGE_SIZE)
		return false;
	span = last->pages * PAGE_SIZE;
	if(last->physical_start.uintn > UINT64_MAX - span ||
		last->physical_start.uintn + span != d->physical_start.uintn)
		return false;
	if(!last->virtual_start.uintn && !d->virtual_start.uintn)
		return true;
	if(!last->virtual_start.uintn || !d->virtual_start.uintn ||
		span > UINT64_MAX - last->virtual_start.uintn)
		return false;
	return last->virtual_start.uintn + span == d->virtual_start.uintn;
}

static enum compact_map_result compact_memory_map(efi_boot_mem_map *map)
{
	efi_memory_descriptor *d;
	size_t count = 0;

	FOREACH_MAP(d, map) {
		if (!d->pages)
			continue;
		if (count) {
			efi_memory_descriptor *last = &compact_map[count - 1];

			if (efi_memory_descriptors_adjacent(last, d)) {
				if (d->pages > UINT64_MAX - last->pages)
					return COMPACT_MAP_INVALID;
				last->pages += d->pages;
				continue;
			}
		}
		if (count >= ARRAY_SIZE(compact_map))
			return COMPACT_MAP_FULL;
		compact_map[count++] = *d;
	}
	if (!count)
		return COMPACT_MAP_INVALID;
	map->map = compact_map;
	map->map_size = count * sizeof(*compact_map);
	map->desc_size = sizeof(*compact_map);
	return COMPACT_MAP_OK;
}

static bool import_memory_map(int chosen, bool stopped, bool *capacity_failure)
{
	uint64_t address=0;
	uint32_t size=0,stride=0,version=0,expected=0;
	efi_boot_mem_map map={0};
	*capacity_failure = false;
	if(fdt_getprop_u64(fdt_address,chosen,"linux,uefi-mmap-start",0,&address)||
		fdt_getprop_u32(fdt_address,chosen,"linux,uefi-mmap-size",0,&size)||
		fdt_getprop_u32(fdt_address,chosen,"linux,uefi-mmap-desc-size",0,&stride)||
		fdt_getprop_u32(fdt_address,chosen,"linux,uefi-mmap-desc-ver",0,&version))return false;
	if(!address||address>UINTN_MAX||address%_Alignof(efi_memory_descriptor)||
		!size||size>UINTN_MAX-address||address>PHY_ADDR_MAX||size-1>PHY_ADDR_MAX-address||
		stride<sizeof(efi_memory_descriptor)||stride%_Alignof(efi_memory_descriptor)||
		!stride || size % stride || version != 1) {
		log_warn("rejecting EFI memory map layout: size %u, stride %u, count %u",
			size, stride, stride ? size / stride : 0);
		return false;
	}
	map = (efi_boot_mem_map) {
		.map = (void *)(uintn_t)address,
		.map_size = size,
		.desc_size = stride,
		.desc_ver = version,
	};
	/* Bound every descriptor walk before mapping untrusted handoff memory. */
	if (!efi_boot_mem_map_layout_valid(&map)) {
		log_warn("rejecting EFI memory map layout: size %u, stride %u, count %u",
			size, stride, stride ? size / stride : 0);
		return false;
	}
	/*
	 * An active-DMA handoff makes the physical map strict before this
	 * function runs. Check the existing entries before reserving the map
	 * itself; otherwise a full table panics inside the reservation helper
	 * before the compacted-map capacity check can decline the handoff.
	 */
	memory_map reservation;
	memzero(&reservation,sizeof(reservation));
	strlcpy(reservation.name,"uefi-map",sizeof(reservation.name));
	reservation.type=MEM_FIRMWARE;
	reservation.base=round_down(address,PAGE_SIZE);
	reservation.size=round_up(address+size,PAGE_SIZE)-reservation.base;
	reservation.flags.num=MEM_FLAG_READABLE;
	if (mm_phy_map_try_insert_live(&reservation)) {
		*capacity_failure = true;
		log_warn("EFI memory map reservation would exceed %u entries",
			MEM_MAP_MAX);
		return false;
	}
	int reserved=mm_add_phy_mem_ptr_simple("uefi-map",MEM_FIRMWARE,
		(void*)(uintn_t)address,size,MEM_FLAG_READABLE);
	if (reserved) {
		if (reserved == ENOSPC) {
			*capacity_failure = true;
			log_warn("cannot reserve EFI memory map: physical map full");
		} else {
			PANIC_IF(!stopped,
				"PCI DMA not stopped: cannot reserve EFI memory map (%d)",
				reserved);
			log_warn("cannot reserve EFI memory map (%d)", reserved);
		}
		return false;
	}
	uintn_t virt=mm_map_kernel_phy_mem((uintn_t)address,size,MEM_FIRMWARE,
		(memory_map_flags){.num=MEM_FLAG_RO});
	if(!virt){log_warn("remap EFI memory map failed");return false;}
	map.map=(void*)virt,map.map_size=size,map.desc_size=stride,map.desc_ver=version;
	bool populated=false;
	efi_memory_descriptor*d,*previous;
	FOREACH_MAP(d,&map){
		if(!d->pages)continue;
		populated=true;
		uint64_t base=d->physical_start.uintn;
		if(base%PAGE_SIZE||base>PHY_ADDR_MAX||d->pages>(PHY_ADDR_MAX-base+1)/PAGE_SIZE)return false;
		uint64_t end=base+d->pages*PAGE_SIZE;
		for(previous=map.map;previous<d;previous=(void*)previous+stride){
			uint64_t low=previous->physical_start.uintn;
			if(previous->pages&&low<end&&base<low+previous->pages*PAGE_SIZE)return false;
		}
	}
	if(!populated)return false;
	if(fdt_getprop_u32(fdt_address,chosen,"auxiliaryos,uefi-mmap-crc32",0,&expected)==0){
		uint32_t actual=crc32(map.map,map.map_size);
		log_debug("firmware memory map checksum: expected 0x%08x, imported 0x%08x",expected,actual);
		if(actual!=expected){
			log_warn("firmware memory map changed across the boot handoff");
			if(!stopped)return false;
		}
	}
	enum compact_map_result compact = compact_memory_map(&map);

	if (compact == COMPACT_MAP_FULL) {
		*capacity_failure = true;
		log_warn("EFI memory map exceeds %u physical ranges; ignoring handoff",
			MEM_MAP_MAX);
		return false;
	}
	if (compact != COMPACT_MAP_OK)
		return false;
	efi_rt.map=map;
	return true;
}

static bool fdt_has_ram_source(void)
{
	uint64_t base, size;

	for (int i = 0; fdt_get_memory(fdt_address, i, &base, &size); i++)
		if (size)
			return true;
	return false;
}

static bool efi_handoff_expected(int chosen)
{
	return fdt_getprop(fdt_address,chosen,"linux,uefi-system-table",NULL)||
		fdt_getprop(fdt_address,chosen,"linux,uefi-mmap-start",NULL)||
		fdt_getprop(fdt_address,chosen,"auxiliaryos,pci-dma-stopped",NULL);
}

void efi_runtime_prepare(void){
	int chosen;
	memzero(&efi_rt,sizeof(efi_rt));
	if(unlikely(!fdt_address))return;
	chosen=fdt_path_offset(fdt_address,"/chosen");
	if(unlikely(chosen<0))return;
	efi_rt.map_expected=efi_handoff_expected(chosen);
}

static memory_map efi_capacity_extra[2];
static size_t efi_capacity_extra_count;

void efi_runtime_clear_handoff(bool capacity_failed)
{
	efi_rt.st=NULL;
	efi_rt.rt=NULL;
	efi_rt.map_valid=false;
	efi_rt.map.map=NULL;
	efi_rt.map.map_size=0;
	efi_rt.map.desc_size=0;
	efi_rt.map_expected=false;
	efi_rt.map_capacity_failed=capacity_failed;
}

bool efi_runtime_get_capacity_extra(const memory_map**extra,size_t*count)
{
	if(!extra||!count)return false;
	*extra=efi_capacity_extra;
	*count=efi_capacity_extra_count;
	return true;
}

static bool efi_capacity_range(memory_map*item,const char*name,
	uintn_t base,uint64_t size,uint32_t flags)
{
	uint64_t end;
	if(!item||size>UINT64_MAX-base)return false;
	end=(uint64_t)base+size;
	if(end>UINT64_MAX-(PAGE_SIZE-1U))return false;
	memzero(item,sizeof(*item));
	strlcpy(item->name,name,sizeof(item->name));
	item->type=MEM_FIRMWARE,item->flags.num=flags;
	item->base=round_down(base,PAGE_SIZE);
	item->size=round_up(end,PAGE_SIZE)-item->base;
	return true;
}

void efi_runtime_fill_fdt(void){
	int r,chosen;
	uintn_t virt;
	uintn_t st_phys;
	uint64_t u64=0;
	bool capacity_failure = false;
	efi_system_table*st;
	efi_runtime_services*rt;
	efi_capacity_extra_count=0;
	if(unlikely(!fdt_address))return;
	r=fdt_path_offset(fdt_address,"/chosen");
	if(unlikely(r<0))return;
	chosen=r;
	uint32_t stopped=0,functions=0,disabled=0;
	efi_rt.map_expected=efi_handoff_expected(chosen);
	if(!efi_rt.map_expected)return;
	(void)fdt_getprop_u32(fdt_address,chosen,"auxiliaryos,pci-dma-stopped",0,&stopped);
	if(stopped!=1)mm_phy_map_require_complete();
	if(!fdt_getprop_u32(fdt_address,chosen,"auxiliaryos,pci-dma-stopped",0,&stopped)&&stopped==1&&
		!fdt_getprop_u32(fdt_address,chosen,"auxiliaryos,pci-dma-functions",0,&functions)&&
		!fdt_getprop_u32(fdt_address,chosen,"auxiliaryos,pci-dma-disabled",0,&disabled))
		log_info("PCI DMA stopped after EBS: %u functions, %u masters disabled",
			functions, disabled);
	else{
		uint32_t failures=0;
		(void)fdt_getprop_u32(fdt_address,chosen,"auxiliaryos,pci-dma-failures",0,&failures);
		log_warn("PCI DMA handoff incomplete (flags %#x): reserving EFI loader and boot-services memory",failures);
	}
	efi_rt.map_valid = import_memory_map(chosen, stopped == 1,
		&capacity_failure);
	efi_rt.map_capacity_failed = false;
	if (capacity_failure) {
		if (stopped != 1){
			efi_runtime_clear_handoff(true);
			panic("EFI memory map exceeds physical ranges while DMA is active");
		}
		if (!fdt_has_ram_source()){
			efi_runtime_clear_handoff(true);
			panic("EFI memory map exceeds %u physical ranges; no alternate RAM source",
				MEM_MAP_MAX);
		}
		efi_runtime_clear_handoff(true);
		return;
	}
	if (!efi_rt.map_valid) {
		if (stopped == 1 && !fdt_has_ram_source())
			panic("EFI memory map unavailable; no alternate RAM source");
		efi_runtime_clear_handoff(false);
		return;
	}
	if(unlikely(fdt_getprop_u64(fdt_address,chosen,"linux,uefi-system-table",0,&u64)<0))return;
	st_phys=(uintn_t)u64;
	st=(void*)(uintptr_t)st_phys;
	if(unlikely(!st_phys))return;
	virt=mm_map_kernel_phy_mem(st_phys,sizeof(efi_system_table),MEM_FIRMWARE,
		(memory_map_flags){.num=MEM_FLAG_READABLE});
	rt=NULL;
	if(likely(virt!=0)){
		st=(void*)virt;
		rt=st->runtime_services;
	}
	if(!efi_capacity_range(&efi_capacity_extra[0],"uefi-st",st_phys,
		sizeof(efi_system_table),MEM_FLAG_READABLE)){
		efi_capacity_extra_count=0;
		return;
	}
	efi_capacity_extra_count=1;
	if(rt){
		if(!efi_capacity_range(&efi_capacity_extra[1],"uefi-rt",(uintn_t)rt,
			sizeof(efi_runtime_services),MEM_FLAG_READABLE)){
			efi_capacity_extra_count=0;
			return;
		}
		efi_capacity_extra_count=2;
	}
	st=(void*)(uintptr_t)st_phys;
	virt=mm_map_kernel_phy_mem(
		st_phys,sizeof(efi_system_table),MEM_FIRMWARE,
		(memory_map_flags){.num=MEM_FLAG_READABLE}
	);
	if(likely(virt!=0))st=(void*)virt,rt=st->runtime_services;
	else{
		rt=NULL;
		EDONE(log_warn("remap EFI system table failed"));
	}
	if(unlikely(!efi_check_st(st)))
		EDONE(log_warn("invalid EFI system table, skip efi runtime"));
	if(!rt)EDONE(log_warn("missing EFI runtime services table"));
	virt=mm_map_kernel_phy_mem(
		(uintn_t)rt,sizeof(efi_runtime_services),MEM_FIRMWARE,
		(memory_map_flags){.num=MEM_FLAG_RO}
	);
	if(likely(virt!=0))rt=(void*)virt;
	else EDONE(log_warn("remap EFI runtime services table failed"));
	if(unlikely(!efi_check_rt(rt)))
		EDONE(log_warn("invalid EFI runtime services, skip efi runtime"));
	efi_rt.st=st,efi_rt.rt=rt;
	return;
	done:
	efi_rt.st=NULL,efi_rt.rt=NULL;
}
