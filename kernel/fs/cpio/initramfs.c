/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * initramfs: the root filesystem the bootloader handed us
 *
 * The device tree names the initrd through linux,initrd-start and
 * linux,initrd-end under /chosen, exactly as Linux expects. The region is
 * already reserved as MEM_KERNEL by mm_scan_memory_fdt(), so it survives the
 * transition to the page allocator and stays mapped.
 *
 */

#define TAG "initramfs"
#include<assert.h>
#include<errno.h>
#include<defines.h>
#include<limits.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include<readable.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/core/fdt.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/memory.h>
#include<kernel/core/sections.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/cpio.h>

bool initramfs_load(void){
	int r;
	void*phys=NULL;
	uintn_t virt;
	size_t size=0,count=0;
	char buff[32];
	file*root;
	memory_map_flags flags={.num=MEM_FLAG_READABLE};
	if(unlikely(!fdt_address))return false;
	if(!fdt_get_initrd(fdt_address,&phys,&size)){
		log_debug("no initrd in the device tree");
		return false;
	}
	if(unlikely(!phys||size==0))return false;
	log_info(
		"initrd at 0x%"FMT_HN" size %s (%"FMT_S" bytes)",
		(uintn_t)phys,readable_float(buff,size),size
	);
	/*
	 * The bootloader gives a physical address. Map it into the linear
	 * window before reading a single byte of it.
	 */
	virt=mm_map_kernel_phy_mem((uintn_t)phys,size,MEM_KERNEL,flags);
	if(unlikely(virt==0)){
		log_error("cannot map the initrd: %s",strerr);
		return false;
	}
	if(!cpio_is_valid((void*)virt,size)){
		log_error("the initrd is not an ASCII cpio (newc) archive");
		return false;
	}
	if(unlikely(!(root=filesystem_get_root()))){
		log_error("no filesystem root to mount on");
		return false;
	}
	/*
	 * Replace whatever is mounted at the root with a writable tmpfs. The
	 * archive is unpacked into that, so the root behaves like a real
	 * filesystem rather than the read only kifs image.
	 */
	if(root->fs&&unlikely((r=filesystem_replace_root(root))!=0)){
		log_error("cannot replace the kernel root: %s",strerror(r));
		return false;
	}
	if(unlikely((r=filesystem_mount(root,"tmpfs","rootfs",NULL,NULL))!=0)){
		log_error("cannot mount the root tmpfs: %s",strerror(r));
		return false;
	}
	if(unlikely((r=cpio_extract(root,(void*)virt,size,&count))!=0)){
		log_error("cannot unpack the initrd: %s",strerror(r));
		return false;
	}
	log_info("unpacked %"FMT_S" entries into the root filesystem",count);
	return true;
}
