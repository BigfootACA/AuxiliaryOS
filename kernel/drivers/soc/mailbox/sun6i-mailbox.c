/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Allwinner sun6i/sun8i message box controller. */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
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
#include<kernel/soc/clock.h>

#define SUN6I_MBOX_CHANNELS       8U
#define MBOX_CTRL(n)              (0x0000U+4U*((n)/4U))
#define MBOX_CTRL_RX(n)           BIT(0U+8U*((n)%4U))
#define MBOX_CTRL_TX(n)           BIT(4U+8U*((n)%4U))
#define MBOX_REMOTE_IRQ_STAT      0x0050U
#define MBOX_LOCAL_IRQ_EN         0x0060U
#define MBOX_LOCAL_IRQ_STAT       0x0070U
#define MBOX_RX_IRQ(n)             BIT(0U+2U*(n))
#define MBOX_RX_IRQ_MASK           0x5555U
#define MBOX_FIFO_STAT(n)          (0x0100U+4U*(n))
#define MBOX_MSG_STAT(n)           (0x0140U+4U*(n))
#define MBOX_MSG_DATA(n)           (0x0180U+4U*(n))
#define MBOX_MSG_STAT_HAS_DATA     BIT(0)

typedef struct sun6i_mbox sun6i_mbox;
struct sun6i_mbox{
	uint8_t*base;
	unsigned irq;
	irq_type irq_type;
	clk*clock;
	spinlock reg_lock;
	mbox_chan chans[SUN6I_MBOX_CHANNELS];
	mbox_controller controller;
};

static inline uint32_t mbox_read(sun6i_mbox*d,unsigned off){
	return mmio_read32(d->base+off);
}
static inline void mbox_write(sun6i_mbox*d,unsigned off,uint32_t value){
	mmio_write32(d->base+off,value);
}
static sun6i_mbox*mbox_from_chan(mbox_chan*chan){
	return chan&&chan->controller?(sun6i_mbox*)chan->controller->con_priv:NULL;
}
static unsigned mbox_chan_number(mbox_chan*chan){
	return chan?chan->index:SUN6I_MBOX_CHANNELS;
}

static bool sun6i_mbox_has_data(mbox_chan*chan){
	sun6i_mbox*d=mbox_from_chan(chan);
	unsigned n=mbox_chan_number(chan);
	return d&&n<SUN6I_MBOX_CHANNELS&&
		(mbox_read(d,MBOX_MSG_STAT(n))&MBOX_MSG_STAT_HAS_DATA);
}

static int sun6i_mbox_startup(mbox_chan*chan){
	sun6i_mbox*d=mbox_from_chan(chan);
	unsigned n=mbox_chan_number(chan);
	uint32_t value;
	if(!d||n>=SUN6I_MBOX_CHANNELS)return EINVAL;
	/* Firmware owns the channel direction.  Flush data before enabling RX. */
	if(mbox_read(d,MBOX_CTRL(n))&MBOX_CTRL_RX(n)){
		while(sun6i_mbox_has_data(chan))(void)mbox_read(d,MBOX_MSG_DATA(n));
		mbox_write(d,MBOX_LOCAL_IRQ_STAT,MBOX_RX_IRQ(n));
		spinlock_lock(&d->reg_lock);
		value=mbox_read(d,MBOX_LOCAL_IRQ_EN)|MBOX_RX_IRQ(n);
		mbox_write(d,MBOX_LOCAL_IRQ_EN,value);
		spinlock_unlock(&d->reg_lock);
	}
	return 0;
}

static void sun6i_mbox_shutdown(mbox_chan*chan){
	sun6i_mbox*d=mbox_from_chan(chan);
	unsigned n=mbox_chan_number(chan);
	uint32_t value;
	if(!d||n>=SUN6I_MBOX_CHANNELS)return;
	if(mbox_read(d,MBOX_CTRL(n))&MBOX_CTRL_RX(n)){
		spinlock_lock(&d->reg_lock);
		value=mbox_read(d,MBOX_LOCAL_IRQ_EN)&~MBOX_RX_IRQ(n);
		mbox_write(d,MBOX_LOCAL_IRQ_EN,value);
		spinlock_unlock(&d->reg_lock);
		while(sun6i_mbox_has_data(chan))(void)mbox_read(d,MBOX_MSG_DATA(n));
		mbox_write(d,MBOX_LOCAL_IRQ_STAT,MBOX_RX_IRQ(n));
	}
}

static int sun6i_mbox_send(
	mbox_chan*chan,const void*message,size_t length,uint64_t cookie
){
	sun6i_mbox*d=mbox_from_chan(chan);
	unsigned n=mbox_chan_number(chan);
	uint32_t value;
	(void)cookie;
	if(!d||n>=SUN6I_MBOX_CHANNELS||!message||length<sizeof(uint32_t))
		return EINVAL;
	if(!(mbox_read(d,MBOX_CTRL(n))&MBOX_CTRL_TX(n)))return EIO;
	memcpy(&value,message,sizeof(value));
	mbox_write(d,MBOX_MSG_DATA(n),value);
	return 0;
}

static bool sun6i_mbox_tx_done(mbox_chan*chan){
	sun6i_mbox*d=mbox_from_chan(chan);
	unsigned n=mbox_chan_number(chan);
	if(!d||n>=SUN6I_MBOX_CHANNELS)return false;
	return !(mbox_read(d,MBOX_REMOTE_IRQ_STAT)&MBOX_RX_IRQ(n));
}

static int sun6i_mbox_peek(
	mbox_chan*chan,void*message,size_t length,size_t*received
){
	sun6i_mbox*d=mbox_from_chan(chan);
	unsigned n=mbox_chan_number(chan);
	uint32_t value;
	if(received)*received=0;
	if(!d||n>=SUN6I_MBOX_CHANNELS||!message||length<sizeof(value))return EINVAL;
	if(!sun6i_mbox_has_data(chan))return EAGAIN;
	value=mbox_read(d,MBOX_MSG_DATA(n));
	memcpy(message,&value,sizeof(value));
	if(received)*received=sizeof(value);
	return 0;
}

static const mbox_chan_ops sun6i_mbox_ops={
	.startup=sun6i_mbox_startup,
	.shutdown=sun6i_mbox_shutdown,
	.send_data=sun6i_mbox_send,
	.last_tx_done=sun6i_mbox_tx_done,
	.peek_data=sun6i_mbox_peek,
};

static mbox_chan*sun6i_mbox_xlate(
	mbox_controller*controller,const uint32_t*args,unsigned count
){
	if(!controller||!args||count!=1||args[0]>=controller->num_chans)return NULL;
	return &controller->chans[args[0]];
}

static bool sun6i_mbox_irq(unsigned irq,void*arg){
	sun6i_mbox*d=arg;
	uint32_t status;
	unsigned n;
	bool handled=false;
	(void)irq;
	if(!d||!d->base)return false;
	status=mbox_read(d,MBOX_LOCAL_IRQ_EN)&mbox_read(d,MBOX_LOCAL_IRQ_STAT);
	if(!(status&MBOX_RX_IRQ_MASK))return false;
	for(n=0;n<SUN6I_MBOX_CHANNELS;n++)if(status&MBOX_RX_IRQ(n)){
		mbox_chan*chan=&d->chans[n];
		while(sun6i_mbox_has_data(chan)){
			uint32_t value=mbox_read(d,MBOX_MSG_DATA(n));
			(void)mbox_chan_received_data(chan,&value,sizeof(value));
			handled=true;
		}
		mbox_write(d,MBOX_LOCAL_IRQ_STAT,MBOX_RX_IRQ(n));
	}
	return handled;
}

static int sun6i_mbox_probe(device*dev){
	sun6i_mbox*d;
	unsigned irq,i;
	irq_type type;
	int r;
	if(unlikely(!dev||!(d=dev->data)||!dev->res||dev->res->length<0x1a0))
		RET(ENODEV);
	if((r=of_irq_get(&dev->of,0,&irq,&type))!=0)return r;
	d->base=(uint8_t*)(uintptr_t)dev->res->base,d->irq=irq,d->irq_type=type;
	d->clock=clk_get(dev,NULL);
	if(!d->clock)return errno?:EPROBE_DEFER;
	if((r=clk_prepare_enable(d->clock))!=0){
		clk_put(d->clock);
		return r;
	}
	spinlock_init(&d->reg_lock);
	mbox_write(d,MBOX_LOCAL_IRQ_EN,0);
	for(i=0;i<SUN6I_MBOX_CHANNELS;i++){
		d->chans[i]=(mbox_chan){.dev=dev,.name=dev->id,.index=i};
	}
	d->controller=(mbox_controller){
		.name=dev->id,
		.dev=dev,
		.chans=d->chans,
		.num_chans=SUN6I_MBOX_CHANNELS,
		.ops=&sun6i_mbox_ops,
		.of_xlate=sun6i_mbox_xlate,
		.con_priv=d,
	};
	if((r=mbox_controller_register(&d->controller))!=0)goto fail_clock;
	if((r=irq_register(irq,sun6i_mbox_irq,d,"sun6i-msgbox"))!=0){
		mbox_controller_unregister(&d->controller);goto fail_clock;
	}
	if((r=irq_set_type(irq,type))!=0){
		irq_unregister_handler(irq,sun6i_mbox_irq,d);
		mbox_controller_unregister(&d->controller);goto fail_clock;
	}
	dev_info(dev,"Allwinner message box with %u channels",SUN6I_MBOX_CHANNELS);
	return 0;
fail_clock:
	clk_disable_unprepare(d->clock);clk_put(d->clock);
	return r;
}

static of_match sun6i_mbox_of_match[]={
	{"allwinner,sun8i-h3-msgbox",NULL},
	{"allwinner,sun6i-a31-msgbox",NULL},
	{NULL,NULL},
};
static driver sun6i_mbox_driver={
	.id="sun6i-msgbox",
	.name="Allwinner sun6i message box",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(sun6i_mbox),
	.probe=sun6i_mbox_probe,
	.of=sun6i_mbox_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};
REGISTER_DRIVER(sun6i_mbox_driver);
