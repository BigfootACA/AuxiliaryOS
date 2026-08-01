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
	uint32_t min_stride;
	device_mem*mem;
	if(unlikely(!dev||!dev->driver||!(scr=dev->data)))RET(EINVAL);
	if(unlikely(!efi_screen.phys_base))RET(ENXIO);
	uint32_t bits=color_format_bits(efi_screen.format);
	if(unlikely(bits==0))RET(ENOTSUP);
	if(unlikely(efi_screen.width<=0||efi_screen.height<=0))
		e_dev_err(EINVAL,dev,"invalid framebuffer size");
	min_stride=efi_screen.width*bits/8;
	if(efi_screen.stride<min_stride)
		e_dev_err(EINVAL,dev,"framebuffer stride too small");
	if(efi_screen.stride*efi_screen.height>efi_screen.phys_len)
		e_dev_err(EINVAL,dev,"framebuffer region too small");
	if(!(mem=device_mem_add_locked(dev,efi_screen.phys_base,efi_screen.phys_len)))
		e_dev_err(errno?:EFAULT,dev,"add framebuffer device memory failed: %s",strerr);
	dev_info(
		dev,"EFI framebuffer %"FMT_U32"x%"FMT_U32" at 0x%"FMT_H64" (0x%"FMT_HN")",
		efi_screen.width,efi_screen.height,mem->real,(uintn_t)mem->base
	);
	scr->buffer=(void*)(uintptr_t)mem->base;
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
