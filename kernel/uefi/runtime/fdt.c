//
// Created by bigfoot on 2023/6/17.
//

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<limits.h>
#include<libfdt.h>
#include<efi/efi_spec.h>
#include<kernel/core/fdt.h>
#include<kernel/core/log.h>
#include<kernel/firmware/efi-rt.h>
#include<kernel/mm/memory.h>
#include<kernel/core/sections.h>
#include<crc.h>

void efi_runtime_fill_fdt(void){
	int r,chosen;
	uintn_t virt;
	uint32_t u32=0;
	uint64_t u64=0;
	efi_boot_mem_map map;
	efi_system_table*st;
	efi_runtime_services*rt;
	memzero(&map,sizeof(map));
	if(unlikely(!fdt_address))return;
	r=fdt_path_offset(fdt_address,"/chosen");
	if(unlikely(r<0))return;
	chosen=r;
	uint32_t stopped=0,functions=0,disabled=0;
	if(!fdt_getprop_u32(fdt_address,chosen,"auxiliaryos,pci-dma-stopped",0,&stopped)&&stopped==1&&
		!fdt_getprop_u32(fdt_address,chosen,"auxiliaryos,pci-dma-functions",0,&functions)&&
		!fdt_getprop_u32(fdt_address,chosen,"auxiliaryos,pci-dma-disabled",0,&disabled))
		log_info("PCI DMA quiesced before ExitBootServices, verified after: %u functions, %u bus masters disabled (TC0 best effort)",functions,disabled);
	else{
		uint32_t failures=0;
		(void)fdt_getprop_u32(fdt_address,chosen,"auxiliaryos,pci-dma-failures",0,&failures);
		log_warn("PCI DMA handoff incomplete (flags %#x): reserving EFI loader and boot-services memory",failures);
	}
	if(unlikely(fdt_getprop_u64(fdt_address,chosen,"linux,uefi-system-table",0,&u64)<0))return;
	st=(void*)(uintptr_t)u64;
	if(unlikely(fdt_getprop_u64(fdt_address,chosen,"linux,uefi-mmap-start",0,&u64)<0))return;
	map.map=(void*)(uintptr_t)u64;
	if(unlikely(fdt_getprop_u32(fdt_address,chosen,"linux,uefi-mmap-size",0,&u32)<0))return;
	map.map_size=u32;
	if(unlikely(fdt_getprop_u32(fdt_address,chosen,"linux,uefi-mmap-desc-size",0,&u32)<0))return;
	map.desc_size=u32;
	if(unlikely(fdt_getprop_u32(fdt_address,chosen,"linux,uefi-mmap-desc-ver",0,&u32)<0))return;
	map.desc_ver=u32;
	if(unlikely(!st||!map.map))return;
	mm_add_phy_mem_ptr_simple(
		"uefi-st",MEM_FIRMWARE,
		st,sizeof(efi_system_table),
		MEM_FLAG_READABLE
	);
	virt=mm_map_kernel_phy_mem(
		(uintn_t)st,sizeof(efi_system_table),MEM_FIRMWARE,
		(memory_map_flags){.num=MEM_FLAG_READABLE}
	);
	if(likely(virt!=0))st=(void*)virt,rt=st->runtime_services;
	else EDONE(log_warn("remap EFI system table failed"));
	mm_add_phy_mem_ptr_simple(
		"uefi-rt",MEM_FIRMWARE,
		rt,sizeof(efi_runtime_services),
		MEM_FLAG_READABLE
	);
	virt=mm_map_kernel_phy_mem(
		(uintn_t)rt,sizeof(efi_runtime_services),MEM_FIRMWARE,
		(memory_map_flags){.num=MEM_FLAG_RO}
	);
	if(likely(virt!=0))rt=(void*)virt;
	else EDONE(log_warn("remap EFI runtime services table failed"));
	mm_add_phy_mem_ptr_simple(
		"uefi-map",MEM_FIRMWARE,
		map.map,map.map_size,
		MEM_FLAG_READABLE
	);
	virt=mm_map_kernel_phy_mem(
		(uintn_t)map.map,map.map_size,MEM_FIRMWARE,
		(memory_map_flags){.num=MEM_FLAG_RO}
	);
	if(likely(virt!=0))map.map=(void*)virt;
	else EDONE(log_warn("remap EFI memory map failed"));
	if(unlikely(!efi_check_st(st)))
		EDONE(log_warn("invalid EFI system table, skip efi runtime"));
	if(unlikely(!efi_check_rt(rt)))
		EDONE(log_warn("invalid EFI runtime services, skip efi runtime"));
	if(unlikely(!map.map||map.desc_size<sizeof(efi_memory_descriptor)))
		EDONE(log_warn("invalid EFI memory map, skip efi runtime"));
	uint32_t expected=0;
	if(fdt_getprop_u32(fdt_address,chosen,"auxiliaryos,uefi-mmap-crc32",0,&expected)==0){
		uint32_t actual=crc32(map.map,map.map_size);
		log_debug("firmware memory map checksum: expected 0x%08x, imported 0x%08x",expected,actual);
		if(actual!=expected)log_warn("firmware memory map changed across the boot handoff");
	}
	memcpy(&efi_rt.map,&map,sizeof(map));
	efi_rt.st=st,efi_rt.rt=rt;
	return;
	done:
	memzero(&efi_rt,sizeof(efi_rt));
}
