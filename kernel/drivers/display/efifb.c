/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Simple Framebuffer video console
 *
 */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<errno.h>
#include<stdbool.h>
#include<limits.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/log.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/video/color.h>
#include<kernel/video/screen.h>
#include<kernel/driver/display.h>

boot_screen efi_screen={.phys_base=0};

static int efifb_probe(device*dev){
	screen*scr;
	size_t bits,bytes,min_stride,required;
	device_mem*mem;
	if(unlikely(!dev||!dev->driver||!(scr=dev->data)))RET(EINVAL);
	if(unlikely(!efi_screen.phys_base))RET(ENXIO);
	bits=color_format_bits(efi_screen.format);
	if(unlikely(bits==0))RET(ENOTSUP);
	if(unlikely(bits%8))RET(ENOTSUP);
	if(unlikely(efi_screen.width<=0||efi_screen.height<=0))
		e_dev_err(EINVAL,dev,"invalid framebuffer size");
	bytes=bits/8;
	if(unlikely(efi_screen.width>SIZE_MAX/bytes))
		e_dev_err(EOVERFLOW,dev,"framebuffer stride overflow");
	min_stride=(size_t)efi_screen.width*bytes;
	if(efi_screen.stride<min_stride)
		e_dev_err(EINVAL,dev,"framebuffer stride too small");
	if(unlikely(efi_screen.height>SIZE_MAX/efi_screen.stride))
		e_dev_err(EOVERFLOW,dev,"framebuffer size overflow");
	required=efi_screen.stride*efi_screen.height;
	if(required>efi_screen.phys_len)
		e_dev_err(EINVAL,dev,"framebuffer region too small");
	if(!(mem=device_mem_add_locked(dev,efi_screen.phys_base,efi_screen.phys_len)))
		e_dev_err(errno?:EFAULT,dev,"add framebuffer device memory failed: %s",strerr);
	dev_info(
		dev,"EFI framebuffer %"FMT_U32"x%"FMT_U32" at 0x%"FMT_H64" (0x%"FMT_HN")",
		efi_screen.width,efi_screen.height,mem->real,(uintn_t)mem->base
	);
	scr->buffer=(void*)(uintptr_t)mem->base;
	scr->buffer_size=required;
	scr->stride=efi_screen.stride,scr->format=efi_screen.format;
	scr->width=efi_screen.width,scr->height=efi_screen.height;
	RET(screen_clear(scr));
}

static driver efifb={
	.id        = "efifb",
	.name      = "EFI framebuffer",
	.type      = DRIVER_DISPLAY,
	.probe     = efifb_probe,
	.data_size = sizeof(screen),
	.features  = {
		.mmio = true,
		.early = true,
		.console = true,
		.translatable = true,
	},
};

REGISTER_DRIVER(efifb);
