/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<time.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/log.h>
#include<kernel/mmio.h>
#include<kernel/kernel.h>
#include<kernel/spinlock.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/rtc.h>
#include<platform.h>

typedef struct pl031_state{
	void*base;
}pl031_state;

static int pl031_read(device*dev,timespec*time){
	pl031_state*state;
	if(unlikely(!dev||!(state=dev->data)||!state->base||!time))RET(EINVAL);
	time->tv_sec=(time_t)mmio_read32(state->base);
	time->tv_nsec=0;
	RET(0);
}

static int pl031_probe(device*dev){
	int r;
	pl031_state*state;
	if(unlikely(!dev||!dev->driver||!(state=dev->data)))RET(EINVAL);
	if(unlikely(!dev->res))RET(ENODEV);
	if(unlikely(dev->res->length<sizeof(uint32_t)))RET(ERANGE);
	state->base=(void*)(uintptr_t)dev->res->base;
	r=rtc_register(dev,pl031_read);
	if(unlikely(r!=0&&r!=EEXIST))return r;
	dev_info(
		dev,"ARM PL031 RTC at 0x%"FMT_H64" (0x%"FMT_HN")",
		dev->res->real,(uintn_t)state->base
	);
	RET(0);
}

static of_match pl031_of_match[]={
	{"arm,pl031",NULL},
	{NULL,NULL},
};

static struct driver pl031={
	.id        = "arm-pl031",
	.name      = "ARM PrimeCell PL031 RTC",
	.type      = DRIVER_GENERIC,
	.probe     = pl031_probe,
	.data_size = sizeof(pl031_state),
	.of        = pl031_of_match,
	.features  = {
		.mmio = true,
		.translatable = true,
	},
};

REGISTER_DRIVER(pl031);
