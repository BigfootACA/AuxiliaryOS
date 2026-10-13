/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"pl330.h"

static int pl330_remove(device*dev){
	pl330*d=dev?dev->data:NULL;
	uintn_t flags;
	bool busy=false;
	int r;
	if(unlikely(!d))return EINVAL;
	flags=spinlock_lock_irqsave(&d->lock);
	for(unsigned i=0;i<d->channel_count;i++)
		if(d->channel_state[i].active||d->channel_state[i].pending_head){
			busy=true;
			break;
		}
	if(busy){
		d->recovery_blocked=false;
		pl330_wake_worker_locked(d);
	}
	spinlock_unlock_irqrestore(&d->lock,flags);
	if(busy)return EBUSY;
	if(d->engine.registered&&(r=dma_unregister_device(&d->engine))!=0)return r;
	return pl330_release_resources(d);
}

static of_match pl330_of_match[]={
	{"arm,pl330",NULL},
	{NULL,NULL},
};

static driver pl330_driver={
	.id="pl330-dma",
	.name="ARM PL330 DMA Controller",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(pl330),
	.of=pl330_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
	.probe=pl330_probe,
	.remove=pl330_remove,
};

REGISTER_DRIVER(pl330_driver);
