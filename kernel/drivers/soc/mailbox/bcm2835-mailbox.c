/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Broadcom BCM2835 firmware mailbox controller. */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/mailbox.h>

#define BCM_MBOX_MAIL0_RD  0x00U
#define BCM_MBOX_MAIL0_STA 0x18U
#define BCM_MBOX_MAIL0_CNF 0x1cU
#define BCM_MBOX_MAIL1_WRT 0x20U
#define BCM_MBOX_MAIL1_STA 0x38U
#define BCM_MBOX_EMPTY     BIT(30)
#define BCM_MBOX_FULL      BIT(31)
#define BCM_MBOX_RX_IRQ_EN BIT(0)

typedef struct bcm2835_mbox bcm2835_mbox;
struct bcm2835_mbox{
	uint8_t*base;
	unsigned irq;
	irq_type irq_type;
	spinlock reg_lock;
	mbox_chan chan;
	mbox_controller controller;
};

static inline uint32_t bcm_mbox_read(bcm2835_mbox*d,unsigned off){
	return mmio_read32(d->base+off);
}
static inline void bcm_mbox_write(bcm2835_mbox*d,unsigned off,uint32_t value){
	mmio_write32(d->base+off,value);
}
static bcm2835_mbox*bcm_mbox_from_chan(mbox_chan*chan){
	return chan&&chan->controller?(bcm2835_mbox*)chan->controller->con_priv:NULL;
}
static int bcm_mbox_startup(mbox_chan*chan){
	bcm2835_mbox*d=bcm_mbox_from_chan(chan);
	if(!d)return EINVAL;
	bcm_mbox_write(d,BCM_MBOX_MAIL0_CNF,BCM_MBOX_RX_IRQ_EN);
	return 0;
}
static void bcm_mbox_shutdown(mbox_chan*chan){
	bcm2835_mbox*d=bcm_mbox_from_chan(chan);
	if(d)bcm_mbox_write(d,BCM_MBOX_MAIL0_CNF,0);
}
static int bcm_mbox_send(
	mbox_chan*chan,const void*message,size_t length,uint64_t cookie
){
	bcm2835_mbox*d=bcm_mbox_from_chan(chan);
	uint32_t value;
	(void)cookie;
	if(!d||!message||length<sizeof(value))return EINVAL;
	memcpy(&value,message,sizeof(value));
	spinlock_lock(&d->reg_lock);
	if(bcm_mbox_read(d,BCM_MBOX_MAIL1_STA)&BCM_MBOX_FULL){
		spinlock_unlock(&d->reg_lock);
		return EBUSY;
	}
	bcm_mbox_write(d,BCM_MBOX_MAIL1_WRT,value);
	spinlock_unlock(&d->reg_lock);
	return 0;
}
static bool bcm_mbox_tx_done(mbox_chan*chan){
	bcm2835_mbox*d=bcm_mbox_from_chan(chan);
	return d&&!(bcm_mbox_read(d,BCM_MBOX_MAIL1_STA)&BCM_MBOX_FULL);
}
static const mbox_chan_ops bcm_mbox_ops={
	.startup=bcm_mbox_startup,
	.shutdown=bcm_mbox_shutdown,
	.send_data=bcm_mbox_send,
	.last_tx_done=bcm_mbox_tx_done,
};
static mbox_chan*bcm_mbox_xlate(
	mbox_controller*controller,const uint32_t*args,unsigned count
){
	(void)args;
	return controller&&count==0?&controller->chans[0]:NULL;
}
static bool bcm_mbox_irq(unsigned irq,void*arg){
	bcm2835_mbox*d=arg;
	bool handled=false;
	(void)irq;
	if(!d||!d->base)return false;
	while(!(bcm_mbox_read(d,BCM_MBOX_MAIL0_STA)&BCM_MBOX_EMPTY)){
		uint32_t value=bcm_mbox_read(d,BCM_MBOX_MAIL0_RD);
		(void)mbox_chan_received_data(&d->chan,&value,sizeof(value));
		handled=true;
	}
	return handled;
}
static int bcm_mbox_probe(device*dev){
	bcm2835_mbox*d;
	unsigned irq;
	irq_type type;
	int r;
	if(unlikely(!dev||!(d=dev->data)||!dev->res||dev->res->length<0x40))
		RET(ENODEV);
	if((r=of_irq_get(&dev->of,0,&irq,&type))!=0)return r;
	d->base=(uint8_t*)(uintptr_t)dev->res->base,d->irq=irq,d->irq_type=type;
	spinlock_init(&d->reg_lock);
	d->chan=(mbox_chan){.dev=dev,.name=dev->id,.index=0};
	d->controller=(mbox_controller){
		.name=dev->id,
		.dev=dev,
		.chans=&d->chan,
		.num_chans=1,
		.ops=&bcm_mbox_ops,
		.of_xlate=bcm_mbox_xlate,
		.con_priv=d,
	};
	bcm_mbox_write(d,BCM_MBOX_MAIL0_CNF,0);
	if((r=mbox_controller_register(&d->controller))!=0)return r;
	if((r=irq_register(irq,bcm_mbox_irq,d,"bcm2835-mbox"))!=0){
		mbox_controller_unregister(&d->controller);return r;
	}
	if((r=irq_set_type(irq,type))!=0){
		irq_unregister_handler(irq,bcm_mbox_irq,d);
		mbox_controller_unregister(&d->controller);return r;
	}
	dev_info(dev,"BCM2835 firmware mailbox enabled");
	return 0;
}
static of_match bcm_mbox_of_match[]={
	{"brcm,bcm2835-mbox",NULL},
	{NULL,NULL},
};
static driver bcm_mbox_driver={
	.id="bcm2835-mbox",
	.name="Broadcom BCM2835 mailbox",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(bcm2835_mbox),
	.probe=bcm_mbox_probe,
	.of=bcm_mbox_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};
REGISTER_DRIVER(bcm_mbox_driver);
