/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * EFI Framebuffer video console
 */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<errno.h>
#include<stdbool.h>
#include<limits.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/spinlock.h>
#include<kernel/video/area.h>
#include<kernel/video/color.h>
#include<kernel/video/screen.h>
#include<kernel/video/bootlogo.h>
#include<kernel/interaction/display/display.h>

typedef struct efifb_device{
	display_device display;
	display_mode mode;
}efifb_device;

boot_screen efi_screen={.phys_base=0};

static int efifb_probe(device*dev){
	int r;
	efifb_device*fb;
	size_t required;
	device_mem*mem;
	if(unlikely(!dev||!dev->driver||!(fb=dev->data)))RET(EINVAL);
	if(unlikely(!efi_screen.phys_base))RET(ENXIO);
	fb->mode=(display_mode){
		.id=0,
		/* Firmware scanout has no pulse source; the core grants on demand. */
		.refresh_millihz=0,
		.width=efi_screen.width,
		.height=efi_screen.height,
		.stride=efi_screen.stride,
		.format=efi_screen.format,
		.flags=DISPLAY_MODE_PREFERRED,
	};
	if((r=display_mode_required_size(&fb->mode,&required))!=0)
		e_dev_err(r,dev,"invalid framebuffer mode: %s",strerror(r));
	fb->mode.buffer_length=required;
	if(required>efi_screen.phys_len)
		e_dev_err(ENOSPC,dev,"framebuffer region too small");
	if(!(mem=device_mem_add_locked(dev,efi_screen.phys_base,efi_screen.phys_len)))
		e_dev_err(errno?:EFAULT,dev,"add framebuffer device memory failed: %s",strerr);
	dev_info(
		dev,"EFI framebuffer %"FMT_U32"x%"FMT_U32" at 0x%"FMT_H64" (0x%"FMT_HN")",
		efi_screen.width,efi_screen.height,mem->real,(uintn_t)mem->base
	);
	CHKRET(display_device_init(
		&fb->display,dev,(void*)(uintptr_t)mem->base,required,
		&fb->mode,1,0
	));
	/* The boot logo clears around itself; clearing first would blank the one the loader drew. */
	if(bootlogo_wanted())RET(0);
	RET(screen_clear(&fb->display.screen));
}

static const display_ops efifb_ops={0};

static display_driver efifb_driver={
	.driver = {
		.id        = "efifb",
		.name      = "EFI framebuffer",
		.type      = DRIVER_DISPLAY,
		.probe     = efifb_probe,
		.data_size = sizeof(efifb_device),
		.features  = {
			.mmio = true,
			.write_combine = true,
			.early = true,
			.console = true,
			.translatable = true,
		},
	},
	.ops = &efifb_ops,
};

REGISTER_DRIVER(efifb_driver);
