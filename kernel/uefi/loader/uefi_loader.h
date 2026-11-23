//
// Created by bigfoot on 2023/6/7.
//

#ifndef _EFISTUB_H
#define _EFISTUB_H
#include<errno.h>
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdlib.h>
#include<limits.h>
#include<stdbool.h>
#include<stddef.h>
#include<string.h>
#include<list.h>
#include<readable.h>
#include<kernel/core/log.h>
#include<kernel/core/fdt.h>
#include<kernel/core/boot.h>
#include<kernel/mm/cache.h>
#include<value.h>
#include<kernel/mm/memory.h>
#include<kernel/core/kernel.h>
#include<kernel/core/sections.h>
#include<kernel/mm/page.h>
#include<efi/efi_spec.h>
#include<efi/protocols/simple_filesystem.h>
#include<efi/protocols/device_path.h>
#include<efi/efi_string.h>
#include<kernel/firmware/efi-rt.h>
#include<kernel/storage/block-partition.h>
extern bool uefi_loader_proc_fdt(efi_system_table*st);
extern bool uefi_loader_fdt_file_fits(const void*fdt,size_t file_size);
extern bool uefi_loader_clear_fdt_reservations(fdt fdt,
	const efi_boot_mem_map *map);
extern bool uefi_loader_find_efifb(efi_system_table*st);
extern void uefi_loader_draw_logo(efi_system_table*st);
extern bool uefi_loader_prepare_fdt(fdt fdt,efi_system_table*st,efi_boot_mem_map*map);
extern efi_boot_mem_map*uefi_get_memory_map(efi_boot_services*bs);
extern efi_status uefi_loader_prepare_pci(efi_system_table*st);
extern bool uefi_loader_stop_pci(void);
extern void uefi_loader_save_network(efi_system_table*st);
// log every configuration table the firmware published, by name where known
extern void uefi_loader_dump_cfg_tables(efi_system_table*st);
extern efi_file_protocol*uefi_loader_get_root(void);
/*
 * Read a whole file from the volume the loader came from into pages taken
 * from firmware. Firmware memory rather than the kernel heap because at this
 * point the only allocator is the early pool over .setup.heap, which is a
 * hundred kilobytes, and because anything handed on to the kernel has to
 * outlive exit_boot_services. Returns NULL on any failure.
 */
extern void*uefi_loader_read_file(efi_system_table*st,const char*path,size_t*size);
/* Opens a file on the loader's volume, or else on the first volume that has it. */
extern efi_status uefi_loader_open_file(efi_system_table *st, char16 *path,
					efi_file_protocol **root, efi_file_protocol **file);
// load the initramfs and point the device tree at it
typedef struct uefi_initrd{
	void*data;
	size_t size;
	uintn_t pages;
}uefi_initrd;
extern efi_status uefi_loader_read_initrd(efi_system_table*st,uefi_initrd*initrd);
extern efi_status uefi_loader_load_initrd(efi_system_table*st,fdt fdt);
extern void efi_jump_kernel(void);
#if defined(__x86_64__)
extern int x86_smp_prepare(efi_system_table*st);
#endif
extern bool uefi_loader_parse_image(efi_handle hand,efi_system_table*st);
extern size_t uefi_loader_cmdline_line_length(const char*text,size_t size);
extern bool uefi_loader_boot_partition(blk_boot_partition*out);
extern bool uefi_loader_parse_boot_path(const efi_device_path_protocol*path,blk_boot_partition*out);
extern int uefi_loader_output_register(efi_simple_text_output_protocol*out,const char*name,log_level level);
#endif
