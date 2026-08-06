/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Qualcomm MSM reboot and power-off driver
 *
 */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<errno.h>
#include<limits.h>
#include<stdbool.h>
#include<stddef.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/log.h>
#include<kernel/mmio.h>
#include<kernel/kernel.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/reboot.h>
#include<platform.h>

struct msm_pshold_ctx{
	device*dev;
	void*io;
};

static void msm_pshold_reboot(kern_reboot_notify_data*d){
	struct msm_pshold_ctx*ctx=d->data;
	switch(d->mode){
		case REBOOT_REBOOT_COLD:
		case REBOOT_REBOOT_WARM:
		case REBOOT_POWER_OFF:break;
		default:return;
	}
	dev_info(ctx->dev,"request reboot...");
	mmio_write32(ctx->io,0);
	mem_barrier();
	sleep(1);
}

static int msm_pshold_probe(device*dev){
	struct msm_pshold_ctx*ctx;
	if(unlikely(!dev||!dev->driver||!(ctx=dev->data)))RET(EINVAL);
	if(unlikely(!dev->res||dev->res->length<=0))RET(ENODEV);
	if(unlikely(dev->res->length<sizeof(uint32_t)))RET(ERANGE);
	ctx->io=(void*)(uintptr_t)dev->res->base,ctx->dev=dev;
	kern_reboot_notify_register(
		REBOOT_PRIO_ACTION,
		msm_pshold_reboot,ctx
	);
	dev_info(
		dev,"%s at 0x%"FMT_H64" (0x%"FMT_HN")",
		dev->driver->name,dev->res->real,(uintn_t)ctx->io
	);
	RET(0);
}

static of_match msm_pshold_of_match[]={
	{"qcom,pshold",NULL},
	{NULL,NULL},
};

static struct driver msm_pshold={
	.id        = "msm-pshold",
	.name      = "Qualcomm MSM reboot and power-off driver",
	.type      = DRIVER_GENERIC,
	.probe     = msm_pshold_probe,
	.data_size = sizeof(struct msm_pshold_ctx),
	.of        = msm_pshold_of_match,
	.features  = {
		.mmio = true,
		.translatable = true,
	},
};

REGISTER_DRIVER(msm_pshold);
