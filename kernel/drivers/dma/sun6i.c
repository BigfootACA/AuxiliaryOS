/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Allwinner sun6i/sun8i DMAengine provider. */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/mmio.h>
#include<kernel/irq.h>
#include<kernel/log.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/dma.h>
#include<kernel/driver/clock.h>

#define DMA_IRQ_EN(n)       ((n)*4U)
#define DMA_IRQ_STAT(n)     ((n)*4U+0x10U)
#define DMA_STAT            0x30U
#define DMA_GATE            0x28U
#define DMA_GATE_ENABLE     BIT(2)
#define DMA_CHAN_BASE       0x100U
#define DMA_CHAN_STRIDE     0x40U
#define DMA_CHAN_ENABLE     0x00U
#define DMA_CHAN_LLI        0x08U
#define DMA_CHAN_CFG        0x0cU
#define DMA_CHAN_SRC        0x10U
#define DMA_CHAN_DST        0x14U
#define DMA_CHAN_CNT        0x18U
#define DMA_CHAN_START      BIT(0)
#define DMA_IRQ_QUEUE       BIT(2)
#define DMA_CHAN_COUNT      8U

typedef struct sun6i_dma_desc sun6i_dma_desc;
typedef struct sun6i_dma sun6i_dma;

struct sun6i_dma_desc{
	dma_async_tx_descriptor tx;
	dma_addr_t src,dst;
	size_t len;
};

struct sun6i_dma{
	uint8_t*base;
	unsigned irq;
	clk*clock;
	dma_device engine;
	dma_chan channels[DMA_CHAN_COUNT];
	sun6i_dma_desc*active[DMA_CHAN_COUNT];
	spinlock lock;
};

static inline uint32_t dma_read(sun6i_dma*d,unsigned off){
	return mmio_read32(d->base+off);
}
static inline void dma_write(sun6i_dma*d,unsigned off,uint32_t value){
	mmio_write32(d->base+off,value);
}
static inline void dma_chan_write(sun6i_dma*d,unsigned id,unsigned off,
	uint32_t value){
	dma_write(d,DMA_CHAN_BASE+id*DMA_CHAN_STRIDE+off,value);
}

static int sun6i_dma_alloc_chan(dma_chan*chan){
	return chan&&chan->device?0:EINVAL;
}
static void sun6i_dma_free_chan(dma_chan*chan){(void)chan;}

static dma_async_tx_descriptor*sun6i_dma_prep_memcpy(dma_chan*chan,
	dma_addr_t dst,dma_addr_t src,size_t len,unsigned flags){
	sun6i_dma_desc*desc;
	(void)flags;
	if(unlikely(!chan||!chan->device||!len||len>UINT32_MAX))return NULL;
	if(unlikely(!(desc=zalloc(sizeof(*desc)))))return NULL;
	desc->tx.chan=chan;
	desc->src=src,desc->dst=dst,desc->len=len;
	return &desc->tx;
}

static dma_cookie_t sun6i_dma_submit(dma_async_tx_descriptor*tx){
	dma_device*engine;
	sun6i_dma*d;
	dma_cookie_t cookie;
	if(unlikely(!tx||!(engine=tx->chan?tx->chan->device:NULL)))
		return DMA_COOKIE_INVALID;
	d=container_of(engine,sun6i_dma,engine);
	spinlock_lock(&engine->lock);
	cookie=engine->next_cookie++;
	if(!cookie)cookie=engine->next_cookie++;
	tx->cookie=cookie;
	if(tx->chan->id<DMA_CHAN_COUNT)d->active[tx->chan->id]=(sun6i_dma_desc*)tx;
	spinlock_unlock(&engine->lock);
	return cookie;
}

static void sun6i_dma_start(dma_chan*chan){
	sun6i_dma*d;
	sun6i_dma_desc*desc;
	unsigned id;
	uint32_t cfg;
	if(unlikely(!chan||!chan->device||chan->id>=DMA_CHAN_COUNT))return;
	d=container_of(chan->device,sun6i_dma,engine);
	id=chan->id;
	spinlock_lock(&d->lock);
	desc=d->active[id];
	if(!desc||!desc->tx.cookie){spinlock_unlock(&d->lock);return;}
	/* Linear source and destination, byte transfers.  The H3 hardware uses
	 * DRQ 1 for SDRAM; no peripheral request is involved for memcpy. */
	cfg=1U|(1U<<16);
	dma_chan_write(d,id,DMA_CHAN_ENABLE,0);
	dma_chan_write(d,id,DMA_CHAN_CFG,cfg);
	dma_chan_write(d,id,DMA_CHAN_SRC,(uint32_t)desc->src);
	dma_chan_write(d,id,DMA_CHAN_DST,(uint32_t)desc->dst);
	dma_chan_write(d,id,DMA_CHAN_CNT,(uint32_t)desc->len);
	dma_chan_write(d,id,DMA_CHAN_LLI,0);
	dma_write(d,DMA_IRQ_EN(0),dma_read(d,DMA_IRQ_EN(0))|
		(DMA_IRQ_QUEUE<<(id*4)));
	dma_chan_write(d,id,DMA_CHAN_ENABLE,DMA_CHAN_START);
	spinlock_unlock(&d->lock);
}

static void sun6i_dma_issue_pending(dma_chan*chan){sun6i_dma_start(chan);}

static int sun6i_dma_terminate(dma_chan*chan){
	sun6i_dma*d;
	sun6i_dma_desc*desc;
	unsigned id;
	if(unlikely(!chan||!chan->device||chan->id>=DMA_CHAN_COUNT))RET(EINVAL);
	d=container_of(chan->device,sun6i_dma,engine);
	id=chan->id;
	spinlock_lock(&d->lock);
	dma_chan_write(d,id,DMA_CHAN_ENABLE,0);
	desc=d->active[id],d->active[id]=NULL;
	spinlock_unlock(&d->lock);
	if(desc)free(desc);
	return 0;
}

static dma_device_ops sun6i_dma_ops={
	.alloc_chan_resources=sun6i_dma_alloc_chan,
	.free_chan_resources=sun6i_dma_free_chan,
	.prep_memcpy=sun6i_dma_prep_memcpy,
	.tx_submit=sun6i_dma_submit,
	.issue_pending=sun6i_dma_issue_pending,
	.terminate_all=sun6i_dma_terminate,
};

static bool sun6i_dma_irq(unsigned irq,void*arg){
	sun6i_dma*d=arg;
	uint32_t status,clear=0;
	unsigned i;
	(void)irq;
	if(unlikely(!d||!d->base))return false;
	status=dma_read(d,DMA_IRQ_STAT(0));
	if(!status)return false;
	for(i=0;i<DMA_CHAN_COUNT;i++)if(status&(DMA_IRQ_QUEUE<<(i*4))){
		sun6i_dma_desc*desc;
		spinlock_lock(&d->lock);
		dma_chan_write(d,i,DMA_CHAN_ENABLE,0);
		d->active[i]?(desc=d->active[i],d->active[i]=NULL):(desc=NULL);
		spinlock_unlock(&d->lock);
		clear|=DMA_IRQ_QUEUE<<(i*4);
		if(desc){
			if(desc->tx.callback)desc->tx.callback(desc->tx.callback_param);
			free(desc);
		}
	}
	dma_write(d,DMA_IRQ_STAT(0),clear);
	return true;
}

static int sun6i_dma_probe(device*dev){
	sun6i_dma*d;
	unsigned irq;
	irq_type type;
	int r;
	if(unlikely(!dev||!(d=dev->data)||!dev->res||dev->res->length<0x1000))
		RET(ENODEV);
	if((r=of_irq_get(&dev->of,0,&irq,&type))!=0)return r;
	d->base=(uint8_t*)(uintptr_t)dev->res->base;
	d->irq=irq;
	d->clock=clk_get(dev,NULL);
	if(!d->clock)return errno?:EPROBE_DEFER;
	if((r=clk_prepare_enable(d->clock))!=0)return r;
	spinlock_init(&d->lock);
	dma_write(d,DMA_GATE,dma_read(d,DMA_GATE)|DMA_GATE_ENABLE);
	dma_write(d,DMA_IRQ_EN(0),0);
	dma_write(d,DMA_IRQ_STAT(0),UINT32_MAX);
	d->engine=(dma_device){.name=dev->id,.dev=dev,.channels=d->channels,
		.channel_count=DMA_CHAN_COUNT,.ops=&sun6i_dma_ops};
	for(unsigned i=0;i<DMA_CHAN_COUNT;i++){
		d->channels[i].dev=dev;
		d->channels[i].name=(i<4)?"rx":"tx";
	}
	if((r=dma_register_device(&d->engine))!=0)return r;
	if((r=irq_register(irq,sun6i_dma_irq,d,"sun6i-dma"))!=0){
		dma_unregister_device(&d->engine);
		return r;
	}
	if((r=irq_set_type(irq,type))!=0){
		irq_unregister_handler(irq,sun6i_dma_irq,d);
		dma_unregister_device(&d->engine);
		return r;
	}
	dev_info(dev,"Allwinner DMA controller with %u channels",DMA_CHAN_COUNT);
	return 0;
}

static of_match sun6i_dma_of_match[]={
	{"allwinner,sun8i-h3-dma",NULL},
	{"allwinner,sun6i-a31-dma",NULL},
	{"allwinner,sun7i-a20-dma",NULL},
	{NULL,NULL},
};

static driver sun6i_dma_driver={
	.id="sun6i-dma",.name="Allwinner sun6i/sun8i DMA",
	.type=DRIVER_GENERIC,.data_size=sizeof(sun6i_dma),
	.probe=sun6i_dma_probe,.of=sun6i_dma_of_match,
	.features={.mmio=true,.translatable=true,.irq=true},
};

REGISTER_DRIVER(sun6i_dma_driver);
