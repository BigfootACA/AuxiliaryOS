/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Allwinner Sun6i-compatible hardware spinlock provider
 */

#define TAG "sun6i-hwspinlock"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/log.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/driver/clock.h>
#include<kernel/hwspinlock.h>
#include<kernel/mmio.h>

#define SUN6I_SPINLOCK_SYSSTATUS 0x0000U
#define SUN6I_SPINLOCK_LOCK_BASE 0x0100U
#define SUN6I_SPINLOCK_NOTTAKEN  0U

struct sun6i_hwspinlock_data{
	uintn_t base;
	unsigned nlocks;
	clk*ahb;
	hwspinlock_device*bank;
};

static int sun6i_trylock(hwspinlock*lock){
	return lock&&lock->priv&&
		mmio_read32(lock->priv)==SUN6I_SPINLOCK_NOTTAKEN;
}

static void sun6i_unlock(hwspinlock*lock){
	if(lock&&lock->priv)mmio_write32(lock->priv,SUN6I_SPINLOCK_NOTTAKEN);
}

static const hwspinlock_ops sun6i_ops={
	.trylock=sun6i_trylock,.unlock=sun6i_unlock,
};

static int sun6i_hwspinlock_probe(device*dev){
	struct sun6i_hwspinlock_data*d;
	unsigned banks,i;
	int r;
	if(unlikely(!dev||!dev->data||!dev->res||!dev->res->length||
		!of_node_get_fdt(&dev->of)))RET(EINVAL);
	d=dev->data;
	if(dev->res->length<SUN6I_SPINLOCK_LOCK_BASE+sizeof(uint32_t))RET(EINVAL);
	d->base=dev->res->base;
	d->ahb=clk_get(dev,"ahb");
	if(!d->ahb&&errno==ENOENT)d->ahb=clk_get(dev,NULL);
	if(!d->ahb)return errno?:EPROBE_DEFER;
	if((r=clk_prepare_enable(d->ahb))!=0){
		clk_put(d->ahb);
		d->ahb=NULL;
		return r;
	}
	banks=mmio_read32((void*)(d->base+SUN6I_SPINLOCK_SYSSTATUS))>>28;
	if(banks<1||banks>4){
		dev_err(dev,"unsupported hardware spinlock setup %u",banks);
		r=EINVAL;
		goto fail_clock;
	}
	d->nlocks=1U<<(4+banks);
	if((uint64_t)SUN6I_SPINLOCK_LOCK_BASE+
		(uint64_t)d->nlocks*sizeof(uint32_t)>dev->res->length){
		r=EINVAL;
		goto fail_clock;
	}
	d->bank=zalloc(sizeof(*d->bank)+sizeof(hwspinlock)*d->nlocks);
	if(!d->bank){r=ENOMEM;goto fail_clock;}
	for(i=0;i<d->nlocks;i++)d->bank->lock[i].priv=(void*)(d->base+
		SUN6I_SPINLOCK_LOCK_BASE+i*sizeof(uint32_t));
	r=hwspin_lock_register(d->bank,dev,&sun6i_ops,0,d->nlocks);
	if(r){
		free(d->bank),d->bank=NULL;
		goto fail_clock;
	}
	dev_info(dev,"registered %u Allwinner hardware spinlocks",d->nlocks);
	return 0;
fail_clock:
	clk_disable_unprepare(d->ahb);
	clk_put(d->ahb),d->ahb=NULL;
	return r;
}

static of_match sun6i_hwspinlock_of_match[]={
	{"allwinner,sun6i-a31-hwspinlock",NULL},
	{NULL,NULL},
};

static driver sun6i_hwspinlock_driver={
	.id="sun6i-hwspinlock",
	.name="Allwinner Sun6i hardware spinlock",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(struct sun6i_hwspinlock_data),
	.probe=sun6i_hwspinlock_probe,
	.of=sun6i_hwspinlock_of_match,
	.features={.mmio=true,.translatable=true},
};

REGISTER_DRIVER(sun6i_hwspinlock_driver);
