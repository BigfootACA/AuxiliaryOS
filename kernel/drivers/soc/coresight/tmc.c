/* SPDX-License-Identifier: GPL-2.0-only */

#define TAG "coresight-tmc"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<list.h>
#include<kernel/core/fdt.h>
#include<kernel/core/irq.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/dma.h>
#include<kernel/bus/amba.h>
#include<kernel/soc/coresight.h>

#define TMC_RSZ 0x004U
#define TMC_STS 0x00cU
#define TMC_RRD 0x010U
#define TMC_RRP 0x014U
#define TMC_RWP 0x018U
#define TMC_TRG 0x01cU
#define TMC_CTL 0x020U
#define TMC_MODE 0x028U
#define TMC_BUFWM 0x034U
#define TMC_RRPHI 0x038U
#define TMC_RWPHI 0x03cU
#define TMC_AXICTL 0x110U
#define TMC_DBALO 0x118U
#define TMC_DBAHI 0x11cU
#define TMC_FFCR 0x304U
#define TMC_DEVID 0xfc8U

#define TMC_STS_FULL BIT(0)
#define TMC_STS_READY BIT(2)
#define TMC_STS_MEMERR BIT(5)
#define TMC_CTL_CAPTURE BIT(0)
#define TMC_FFCR_FORMAT BIT(0)
#define TMC_FFCR_TRIGGER BIT(1)
#define TMC_FFCR_FLUSH_INPUT BIT(4)
#define TMC_FFCR_FLUSH_TRIGGER BIT(5)
#define TMC_FFCR_MANUAL_FLUSH BIT(6)
#define TMC_FFCR_TRIGGER_INPUT BIT(8)
#define TMC_FFCR_STOP_ON_FLUSH BIT(12)

#define TMC_DEFAULT_BUFFER (1024U*1024U)
#define TMC_MAX_BUFFER (64U*1024U*1024U)

typedef enum tmc_config_type{
	TMC_ETB=0,
	TMC_ETR=1,
	TMC_ETF=2,
}tmc_config_type;

typedef enum tmc_active_mode{
	TMC_DISABLED,
	TMC_CIRCULAR,
	TMC_FIFO,
}tmc_active_mode;

typedef struct coresight_tmc{
	device*dev;
	amba_device amba;
	coresight_device*csdev;
	spinlock lock;
	void*buffer;
	dma_addr_t dma;
	size_t buffer_size;
	size_t data_offset;
	size_t data_length;
	unsigned sink_refs;
	unsigned link_refs;
	unsigned max_burst;
	tmc_config_type config;
	tmc_active_mode mode;
	bool amba_ready;
	bool dma_buffer;
	bool save_restore;
}coresight_tmc;

static const amba_id tmc_ids[]={
	{.id=0x000bb961U,.mask=0x000fffffU},
	{.id=0x000bb9e8U,.mask=0x000fffffU},
	{.id=0x000bb9e9U,.mask=0x000fffffU},
	{.id=0x000bb9eaU,.mask=0x000fffffU},
};

static uint64_t tmc_read_pointer(
	coresight_tmc*tmc,unsigned low,unsigned high
){
	uint64_t value=mmio_read32(tmc->amba.base+low);
	return value|((uint64_t)mmio_read32(tmc->amba.base+high)<<32);
}

static void tmc_write_pointer(
	coresight_tmc*tmc,unsigned low,unsigned high,uint64_t value
){
	mmio_write32(tmc->amba.base+low,(uint32_t)value);
	mmio_write32(tmc->amba.base+high,(uint32_t)(value>>32));
}

static int tmc_wait_ready(coresight_tmc*tmc){
	return coresight_wait_bits(tmc->amba.base,TMC_STS,TMC_STS_READY,TMC_STS_READY);
}

static void tmc_flush_stop(coresight_tmc*tmc){
	uint32_t value=mmio_read32(tmc->amba.base+TMC_FFCR);
	value|=TMC_FFCR_STOP_ON_FLUSH|TMC_FFCR_MANUAL_FLUSH;
	mmio_write32(tmc->amba.base+TMC_FFCR,value);
	if(coresight_wait_bits(tmc->amba.base,TMC_FFCR,TMC_FFCR_MANUAL_FLUSH,0)!=0)
		dev_warn(tmc->dev,"manual TMC flush timed out");
	if(tmc_wait_ready(tmc)!=0)dev_warn(tmc->dev,"TMC did not become ready");
}

static int tmc_start(coresight_tmc*tmc,tmc_active_mode mode){
	uint32_t axictl,ffcr,status;
	int r;
	if((r=amba_device_power_get(&tmc->amba))!=0)return r;
	if((r=coresight_claim_device(tmc->csdev))!=0){
		(void)amba_device_power_put(&tmc->amba);
		return r;
	}
	coresight_unlock(tmc->amba.base);
	if((r=tmc_wait_ready(tmc))!=0)goto fail;
	tmc->data_offset=tmc->data_length=0;
	if(mode==TMC_FIFO){
		mmio_write32(tmc->amba.base+TMC_MODE,2U);
		mmio_write32(tmc->amba.base+TMC_FFCR,TMC_FFCR_FORMAT|TMC_FFCR_TRIGGER);
		mmio_write32(tmc->amba.base+TMC_BUFWM,0);
	}else{
		if(tmc->config==TMC_ETR){
			memzero(tmc->buffer,tmc->buffer_size);
			mmio_write32(tmc->amba.base+TMC_RSZ,(uint32_t)(tmc->buffer_size/4U));
			axictl=mmio_read32(tmc->amba.base+TMC_AXICTL);
			axictl&=~0x000f0fbfU;
			axictl|=BIT(1)|(0xfU<<2)|
				((tmc->max_burst&0xfU)<<8);
			if((tmc->amba.periphid&0x000fffffU)==0x000bb9e8U)
				axictl|=0xfU<<16;
			mmio_write32(tmc->amba.base+TMC_AXICTL,axictl);
			tmc_write_pointer(tmc,TMC_DBALO,TMC_DBAHI,tmc->dma);
			if(tmc->save_restore){
				tmc_write_pointer(tmc,TMC_RRP,TMC_RRPHI,tmc->dma);
				tmc_write_pointer(tmc,TMC_RWP,TMC_RWPHI,tmc->dma);
				status=mmio_read32(tmc->amba.base+TMC_STS)&
					~TMC_STS_FULL;
				mmio_write32(tmc->amba.base+TMC_STS,status);
			}
		}
		mmio_write32(tmc->amba.base+TMC_MODE,0U);
		ffcr=TMC_FFCR_FORMAT|TMC_FFCR_TRIGGER|
			TMC_FFCR_FLUSH_INPUT|TMC_FFCR_FLUSH_TRIGGER|
			TMC_FFCR_TRIGGER_INPUT;
		mmio_write32(tmc->amba.base+TMC_FFCR,ffcr);
		mmio_write32(tmc->amba.base+TMC_TRG,0);
	}
	mmio_write32(tmc->amba.base+TMC_CTL,TMC_CTL_CAPTURE);
	coresight_lock(tmc->amba.base);
	tmc->mode=mode;
	return 0;

	fail:
	coresight_lock(tmc->amba.base);
	coresight_disclaim_device(tmc->csdev);
	amba_device_power_put(&tmc->amba);
	return r;
}

static void tmc_sync_etr(coresight_tmc*tmc){
	uint64_t rrp=tmc_read_pointer(tmc,TMC_RRP,TMC_RRPHI);
	uint64_t rwp=tmc_read_pointer(tmc,TMC_RWP,TMC_RWPHI);
	uint32_t status=mmio_read32(tmc->amba.base+TMC_STS);
	uint64_t start=tmc->dma,end=start+tmc->buffer_size;
	if(status&TMC_STS_MEMERR){
		tmc->data_offset=tmc->data_length=0;
		return;
	}
	if(status&TMC_STS_FULL){
		tmc->data_offset=rrp>=start&&rrp<end?(size_t)(rrp-start):0;
		tmc->data_length=tmc->buffer_size;
	}else if(rwp>=start&&rwp<=end){
		tmc->data_offset=0;
		tmc->data_length=(size_t)(rwp-start);
	}else tmc->data_offset=tmc->data_length=0;
}

static void tmc_dump_internal(coresight_tmc*tmc){
	uint32_t value;
	uint8_t*output=tmc->buffer;
	tmc->data_offset=tmc->data_length=0;
	while(tmc->data_length+sizeof(value)<=tmc->buffer_size){
		value=mmio_read32(tmc->amba.base+TMC_RRD);
		if(value==UINT32_MAX)break;
		memcpy(output+tmc->data_length,&value,sizeof(value));
		tmc->data_length+=sizeof(value);
	}
}

static void tmc_stop(coresight_tmc*tmc){
	coresight_unlock(tmc->amba.base);
	tmc_flush_stop(tmc);
	if(tmc->mode==TMC_CIRCULAR){
		if(tmc->config==TMC_ETR)tmc_sync_etr(tmc);
		else tmc_dump_internal(tmc);
	}
	mmio_write32(tmc->amba.base+TMC_CTL,0);
	coresight_lock(tmc->amba.base);
	coresight_disclaim_device(tmc->csdev);
	tmc->mode=TMC_DISABLED;
	(void)amba_device_power_put(&tmc->amba);
}

static int tmc_sink_enable(coresight_device*csdev,unsigned in_port){
	coresight_tmc*tmc=coresight_get_private(csdev);
	int r=0;
	(void)in_port;
	if(unlikely(!tmc))return EINVAL;
	spinlock_lock(&tmc->lock);
	if(tmc->link_refs){
		r=EBUSY;
		goto done;
	}
	if(tmc->sink_refs==UINT_MAX){
		r=EOVERFLOW;
		goto done;
	}
	if(tmc->sink_refs++==0&&(r=tmc_start(tmc,TMC_CIRCULAR))!=0)
		tmc->sink_refs--;
	done:
	spinlock_unlock(&tmc->lock);
	return r;
}

static int tmc_sink_disable(coresight_device*csdev,unsigned in_port){
	coresight_tmc*tmc=coresight_get_private(csdev);
	(void)in_port;
	if(unlikely(!tmc))return EINVAL;
	spinlock_lock(&tmc->lock);
	if(!tmc->sink_refs){
		spinlock_unlock(&tmc->lock);
		return EINVAL;
	}
	if(--tmc->sink_refs==0)tmc_stop(tmc);
	spinlock_unlock(&tmc->lock);
	return 0;
}

static int tmc_link_enable(
	coresight_device*csdev,unsigned in_port,unsigned out_port
){
	coresight_tmc*tmc=coresight_get_private(csdev);
	int r=0;
	(void)in_port,(void)out_port;
	if(unlikely(!tmc||tmc->config!=TMC_ETF))return EINVAL;
	spinlock_lock(&tmc->lock);
	if(tmc->sink_refs){
		r=EBUSY;
		goto done;
	}
	if(tmc->link_refs==UINT_MAX){
		r=EOVERFLOW;
		goto done;
	}
	if(tmc->link_refs++==0&&(r=tmc_start(tmc,TMC_FIFO))!=0)
		tmc->link_refs--;
	done:
	spinlock_unlock(&tmc->lock);
	return r;
}

static int tmc_link_disable(
	coresight_device*csdev,unsigned in_port,unsigned out_port
){
	coresight_tmc*tmc=coresight_get_private(csdev);
	(void)in_port,(void)out_port;
	if(unlikely(!tmc||tmc->config!=TMC_ETF))return EINVAL;
	spinlock_lock(&tmc->lock);
	if(!tmc->link_refs){
		spinlock_unlock(&tmc->lock);
		return EINVAL;
	}
	if(--tmc->link_refs==0)tmc_stop(tmc);
	spinlock_unlock(&tmc->lock);
	return 0;
}

static size_t tmc_sink_read(
	coresight_device*csdev,size_t offset,void*buffer,size_t length
){
	coresight_tmc*tmc=coresight_get_private(csdev);
	size_t available,first,position;
	if(unlikely(!tmc||(!buffer&&length))){
		SETERR(EINVAL);
		return 0;
	}
	spinlock_lock(&tmc->lock);
	if(tmc->sink_refs||offset>=tmc->data_length){
		spinlock_unlock(&tmc->lock);
		if(tmc->sink_refs)SETERR(EBUSY);
		return 0;
	}
	available=MIN(length,tmc->data_length-offset);
	position=(tmc->data_offset+offset)%tmc->buffer_size;
	first=MIN(available,tmc->buffer_size-position);
	memcpy(buffer,(uint8_t*)tmc->buffer+position,first);
	if(first<available)memcpy((uint8_t*)buffer+first,tmc->buffer,available-first);
	spinlock_unlock(&tmc->lock);
	return available;
}

static const coresight_ops tmc_sink_ops={
	.sink_enable=tmc_sink_enable,
	.sink_disable=tmc_sink_disable,
	.sink_read=tmc_sink_read,
};
static const coresight_ops tmc_linksink_ops={
	.link_enable=tmc_link_enable,
	.link_disable=tmc_link_disable,
	.sink_enable=tmc_sink_enable,
	.sink_disable=tmc_sink_disable,
	.sink_read=tmc_sink_read,
};

static int tmc_probe(device*dev){
	coresight_tmc*tmc;
	coresight_desc desc;
	uint32_t devid,size=0,burst=15;
	int r;
	if(unlikely(!dev||!(tmc=dev->data)))return EINVAL;
	memzero(tmc,sizeof(*tmc));
	tmc->dev=dev,tmc->dma=UINT64_MAX;
	spinlock_init(&tmc->lock);
	if((r=amba_device_init(&tmc->amba,dev,tmc_ids,ARRAY_SIZE(tmc_ids)))!=0)return r;
	tmc->amba_ready=true;
	coresight_disclaim(tmc->amba.base);
	tmc->save_restore=(tmc->amba.periphid&0x000fffffU)==0x000bb9e8U;
	devid=mmio_read32(tmc->amba.base+TMC_DEVID);
	tmc->config=(tmc_config_type)((devid>>6)&3U);
	if(tmc->config>TMC_ETF){
		r=ENODEV;
		goto fail;
	}
	if(tmc->config==TMC_ETR){
		if(of_read_u32(&dev->of,"arm,buffer-size",&size)!=0)
			size=TMC_DEFAULT_BUFFER;
		if(!size||size>TMC_MAX_BUFFER||(size&3U)){
			r=EINVAL;
			goto fail;
		}
		if(of_read_u32(&dev->of,"arm,max-burst-size",&burst)!=0||burst>15U)
			burst=15U;
		tmc->max_burst=burst,tmc->buffer_size=size;
		tmc->buffer=dma_alloc_coherent(dev,tmc->buffer_size,&tmc->dma);
		if(!tmc->buffer){
			r=ENOMEM;
			goto fail;
		}
		tmc->dma_buffer=true;
	}else{
		tmc->buffer_size=(size_t)mmio_read32(tmc->amba.base+TMC_RSZ)*4U;
		if(!tmc->buffer_size||tmc->buffer_size>TMC_MAX_BUFFER){
			r=EINVAL;
			goto fail;
		}
		if(!(tmc->buffer=zalloc(tmc->buffer_size))){
			r=ENOMEM;
			goto fail;
		}
	}
	desc=(coresight_desc){.dev=dev,.amba=&tmc->amba,
		.type=tmc->config==TMC_ETF?CORESIGHT_DEV_LINKSINK:
		CORESIGHT_DEV_SINK,
		.ops=tmc->config==TMC_ETF?&tmc_linksink_ops:&tmc_sink_ops,
		.private=tmc};
	if(!(tmc->csdev=coresight_register(&desc))){
		r=errno?:ENOMEM;
		goto fail;
	}
	amba_device_power_put(&tmc->amba);
	dev_info(
		dev,"TMC %s buffer size %u bytes",
		tmc->config==TMC_ETR?"ETR":tmc->config==TMC_ETF?"ETF":"ETB",(unsigned)tmc->buffer_size
	);
	return 0;

	fail:
	if(tmc->buffer){
		if(tmc->dma_buffer)dma_free_coherent(dev,tmc->buffer_size,tmc->buffer,tmc->dma);
		else free(tmc->buffer);
		tmc->buffer=NULL;
	}
	if(tmc->amba_ready){
		(void)amba_device_cleanup(&tmc->amba);
		tmc->amba_ready=false;
	}
	return r;
}

static int tmc_remove(device*dev){
	coresight_tmc*tmc=dev?dev->data:NULL;
	int r;
	if(unlikely(!tmc))return EINVAL;
	if(tmc->csdev){
		if((r=coresight_unregister(tmc->csdev))!=0)return r;
		tmc->csdev=NULL;
	}
	if(tmc->amba_ready){
		if((r=amba_device_cleanup(&tmc->amba))!=0)return r;
		tmc->amba_ready=false;
	}
	if(tmc->buffer){
		if(tmc->dma_buffer)dma_free_coherent(dev,tmc->buffer_size,tmc->buffer,tmc->dma);
		else free(tmc->buffer);
		tmc->buffer=NULL;
	}
	return 0;
}

static of_match tmc_matches[]={
	{.compatible="arm,coresight-tmc"},
	{NULL,NULL},
};

static driver coresight_tmc_driver={
	.id="coresight-tmc",
	.name="Arm CoreSight trace memory controller",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(coresight_tmc),
	.of=tmc_matches,
	.probe=tmc_probe,
	.remove=tmc_remove,
	.features={
		.mmio=true,
		.translatable=true,
	},
};
REGISTER_DRIVER(coresight_tmc_driver);
