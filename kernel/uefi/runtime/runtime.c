//
// Created by bigfoot on 2023/6/17.
//

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<limits.h>
#include<efi/efi_spec.h>
#include<efi/efi_string.h>
#include<kernel/core/log.h>
#include<kernel/firmware/efi-rt.h>
#include<kernel/firmware/table.h>
#include<kernel/mm/memory.h>
#include<kernel/core/driver.h>
#include<kernel/video/color.h>
#include<kernel/interaction/display/display.h>

efi_runtime efi_rt;

static void efi_show_ver(void){
	char*buff;
	uintn_t virt;
	log_verb(
		"UEFI system table: 0x%"FMT_HN" (0x%"FMT_HN")",
		mm_virt_to_phys((uintn_t)efi_rt.st),(uintn_t)efi_rt.st
	);
	log_verb(
		"UEFI runtime services: 0x%"FMT_HN" (0x%"FMT_HN")",
		mm_virt_to_phys((uintn_t)efi_rt.rt),(uintn_t)efi_rt.rt
	);
	virt=mm_map_kernel_phy_mem(
		(uintn_t)efi_rt.st->firmware_vendor,PAGE_SIZE,MEM_FIRMWARE,
		(memory_map_flags){.num=MEM_FLAG_RO}
	);
	if(likely(virt!=0&&(buff=ustr2astra((char16*)virt)))){
		log_info("UEFI firmware: %s 0x%08x",buff,efi_rt.st->firmware_revision);
		free(buff);
	}
}

extern boot_screen efi_screen;

static int efifb_initialize(void){
	int r;
	device*dev;
	const driver*drv;
	if(unlikely(!efi_screen.phys_base))RET(ENXIO);
	if(unlikely(!(drv=driver_find_by_id("efifb"))))
		e_log_error(errno?:ENOTSUP,"no efifb driver found");
	if(!(dev=device_create_by_driver(drv)))
		e_log_error(errno?:ENOTSUP,"create efifb device failed: %s",strerr);
	strncpy(dev->id,"efifb",sizeof(dev->id)-1);
	if(unlikely((r=device_register(drv_system,dev))!=0))
		e_log_error(r,"register efifb failed: %s",strerror(r));
	if(unlikely((r=driver_call_probe(dev))!=0))
		e_log_warn(r,"probe efifb failed: %s",strerror(r));
	RET(0);
}

void efi_runtime_init(void){
	memzero(&efi_rt,sizeof(efi_rt));
	efi_runtime_fill_fdt();
	firmware_tables_preserve_boot();
	if(!efi_rt.st)return;
	efi_show_ver();
	efifb_initialize();
}
