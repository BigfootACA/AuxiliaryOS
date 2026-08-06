/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Allwinner sun7i/sun8i SD/MMC host with the integrated IDMA engine. */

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
#include<kernel/task.h>
#include<kernel/sync.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/mmc.h>
#include<kernel/dma.h>
#include<kernel/driver/clock.h>
#include<platform.h>

#define SDXC_GCTRL 0x00U
#define SDXC_CLKCR 0x04U
#define SDXC_TMOUT 0x08U
#define SDXC_WIDTH 0x0cU
#define SDXC_BLKSZ 0x10U
#define SDXC_BCNTR 0x14U
#define SDXC_CMDR  0x18U
#define SDXC_CARG  0x1cU
#define SDXC_RESP0 0x20U
#define SDXC_RESP1 0x24U
#define SDXC_RESP2 0x28U
#define SDXC_RESP3 0x2cU
#define SDXC_IMASK 0x30U
#define SDXC_MISTA 0x34U
#define SDXC_RINTR 0x38U
#define SDXC_STAS  0x3cU
#define SDXC_FTRGL 0x40U
#define SDXC_FUNS  0x44U
#define SDXC_DMAC  0x80U
#define SDXC_DLBA  0x84U
#define SDXC_IDST  0x88U
#define SDXC_IDIE  0x8cU

#define SDXC_SOFT_RESET BIT(0)
#define SDXC_FIFO_RESET BIT(1)
#define SDXC_DMA_RESET BIT(2)
#define SDXC_INT_ENABLE BIT(4)
#define SDXC_DMA_ENABLE BIT(5)
#define SDXC_CARD_CLOCK_ON BIT(16)
#define SDXC_LOW_POWER_ON BIT(17)
#define SDXC_WIDTH1 0
#define SDXC_WIDTH4 1
#define SDXC_WIDTH8 2
#define SDXC_RESP_EXPIRE BIT(6)
#define SDXC_LONG_RESPONSE BIT(7)
#define SDXC_CHECK_CRC BIT(8)
#define SDXC_DATA_EXPIRE BIT(9)
#define SDXC_WRITE BIT(10)
#define SDXC_WAIT_PRE_OVER BIT(13)
#define SDXC_SEND_INIT BIT(15)
#define SDXC_START BIT(31)
#define SDXC_RESP_ERROR BIT(1)
#define SDXC_COMMAND_DONE BIT(2)
#define SDXC_DATA_OVER BIT(3)
#define SDXC_RESP_CRC_ERROR BIT(6)
#define SDXC_DATA_CRC_ERROR BIT(7)
#define SDXC_RESP_TIMEOUT BIT(8)
#define SDXC_DATA_TIMEOUT BIT(9)
#define SDXC_FIFO_RUN_ERROR BIT(11)
#define SDXC_START_BIT_ERROR BIT(13)
#define SDXC_END_BIT_ERROR BIT(15)
#define SDXC_INTERRUPT_ERRORS (SDXC_RESP_ERROR|SDXC_RESP_CRC_ERROR|\
	SDXC_DATA_CRC_ERROR|SDXC_RESP_TIMEOUT|SDXC_DATA_TIMEOUT|\
	SDXC_FIFO_RUN_ERROR|SDXC_START_BIT_ERROR|SDXC_END_BIT_ERROR)
#define SDXC_IDMA_TRANSMIT BIT(0)
#define SDXC_IDMA_RECEIVE BIT(1)
#define SDXC_IDMA_NORMAL BIT(8)
#define SDXC_IDMAC_SOFT_RESET BIT(0)
#define SDXC_IDMAC_FIX_BURST BIT(1)
#define SDXC_IDMAC_ON BIT(7)
#define SDXC_DESC_DIC BIT(1)
#define SDXC_DESC_LAST BIT(2)
#define SDXC_DESC_FIRST BIT(3)
#define SDXC_DESC_CHAIN BIT(4)
#define SDXC_DESC_END_RING BIT(5)
#define SDXC_DESC_OWN BIT(31)
#define SDXC_DESC_FIFO_SIZE 16U
#define SDXC_TIMEOUT 1000000U

typedef struct sunxi_mmc sunxi_mmc;
typedef struct sunxi_mmc_cfg sunxi_mmc_cfg;
typedef struct sunxi_idma_desc sunxi_idma_desc;

struct sunxi_mmc_cfg{unsigned idma_size_bits;unsigned desc_shift;};
struct sunxi_idma_desc{uint32_t config,size,buf,next;};
struct sunxi_mmc{
	uint8_t*base;
	unsigned irq;
	irq_type irq_type;
	clk*ahb,*mmc,*output,*sample;
	uint64_t clock_rate;
	sunxi_mmc_cfg const*cfg;
	sunxi_idma_desc*desc;
	dma_addr_t desc_dma,data_dma;
	mmc_request*request;
	size_t data_len;
	bool mapped,writing;
	spinlock lock;
	mmc_host host;
};

static inline uint32_t mmc_read(sunxi_mmc*d,unsigned off){return mmio_read32(d->base+off);}
static inline void mmc_write(sunxi_mmc*d,unsigned off,uint32_t value){mmio_write32(d->base+off,value);}

static int sunxi_mmc_reset(sunxi_mmc*d){
	unsigned n=SDXC_TIMEOUT;
	mmc_write(d,SDXC_GCTRL,SDXC_SOFT_RESET|SDXC_FIFO_RESET|SDXC_DMA_RESET);
	while(n--&&mmc_read(d,SDXC_GCTRL)&(SDXC_SOFT_RESET|SDXC_FIFO_RESET|SDXC_DMA_RESET))cpu_relax();
	return n?0:ETIMEDOUT;
}

static void sunxi_mmc_finish_locked(sunxi_mmc*d,int error){
	mmc_request*r=d->request;
	uint32_t status;
	if(!r)return;
	status=mmc_read(d,SDXC_RINTR);
	mmc_write(d,SDXC_RINTR,status);
	mmc_write(d,SDXC_IMASK,0);
	mmc_write(d,SDXC_IDIE,0);
	if(error){r->cmd->error=error;if(r->data)r->data->error=error;if(r->stop)r->stop->error=error;}
	else{
		if(r->cmd->flags&MMC_RSP_136){
			r->cmd->resp[0]=mmc_read(d,SDXC_RESP3);r->cmd->resp[1]=mmc_read(d,SDXC_RESP2);
			r->cmd->resp[2]=mmc_read(d,SDXC_RESP1);r->cmd->resp[3]=mmc_read(d,SDXC_RESP0);
		}else r->cmd->resp[0]=mmc_read(d,SDXC_RESP0);
	}
	if(d->mapped){
		dma_sync_single_for_cpu(d->host.dev,d->data_dma,d->data_len,
			d->writing?DMA_TO_DEVICE:DMA_FROM_DEVICE);
		dma_unmap_single(d->host.dev,d->data_dma,d->data_len,
			d->writing?DMA_TO_DEVICE:DMA_FROM_DEVICE);
		d->mapped=false;
	}
	d->request=NULL;
}

static bool sunxi_mmc_irq(unsigned irq,void*arg){
	sunxi_mmc*d=arg;
	mmc_request*r;
	uint32_t status,idstatus;
	bool done=false;
	(void)irq;
	if(unlikely(!d||!d->base))return false;
	spinlock_lock(&d->lock);
	r=d->request;
	if(!r){spinlock_unlock(&d->lock);return false;}
	status=mmc_read(d,SDXC_MISTA);
	idstatus=mmc_read(d,SDXC_IDST);
	if(!status&&!idstatus){spinlock_unlock(&d->lock);return false;}
	if(status&SDXC_INTERRUPT_ERRORS)sunxi_mmc_finish_locked(d,ETIMEDOUT),done=true;
	else if(r->data&&(status&SDXC_DATA_OVER)&&
		(!d->mapped||idstatus&SDXC_IDMA_NORMAL))
		sunxi_mmc_finish_locked(d,0),done=true;
	else if(!r->data&&(status&SDXC_COMMAND_DONE))
		sunxi_mmc_finish_locked(d,0),done=true;
	mmc_write(d,SDXC_RINTR,status);
	mmc_write(d,SDXC_IDST,idstatus);
	spinlock_unlock(&d->lock);
	if(done&&r->done)r->done(r);
	return true;
}

static int sunxi_mmc_request(mmc_host*host,mmc_request*r){
	sunxi_mmc*d=container_of(host,sunxi_mmc,host);
	mmc_command*c;
	uint32_t cmd,mask;
	if(unlikely(!d||!r||!(c=r->cmd)))RET(EINVAL);
	spinlock_lock(&d->lock);
	if(d->request){spinlock_unlock(&d->lock);RET(EBUSY);}
	d->request=r,d->data_len=0,d->mapped=false;
	if(r->data){
		if(!r->data->buf||r->data->blksz>4096||r->data->blocks>host->max_blk_count){
			d->request=NULL;spinlock_unlock(&d->lock);RET(EINVAL);
		}
		if((uint64_t)r->data->blocks>SIZE_MAX/r->data->blksz){
			d->request=NULL;spinlock_unlock(&d->lock);RET(EOVERFLOW);
		}
		d->data_len=r->data->blocks*r->data->blksz;
		d->writing=(r->data->flags&MMC_DATA_WRITE)!=0;
		d->data_dma=dma_map_single(host->dev,r->data->buf,d->data_len,
			d->writing?DMA_TO_DEVICE:DMA_FROM_DEVICE);
		if(d->data_dma==UINT64_MAX){d->request=NULL;spinlock_unlock(&d->lock);RET(EFAULT);}
		d->mapped=true;
		d->desc->config=SDXC_DESC_CHAIN|SDXC_DESC_FIRST|SDXC_DESC_LAST|SDXC_DESC_END_RING|SDXC_DESC_OWN;
		d->desc->size=(uint32_t)d->data_len;
		d->desc->buf=(uint32_t)d->data_dma;
		d->desc->next=0;
		dma_sync_single_for_device(host->dev,d->desc_dma,sizeof(*d->desc),DMA_TO_DEVICE);
		mmc_write(d,SDXC_BLKSZ,(uint32_t)r->data->blksz);
		mmc_write(d,SDXC_BCNTR,(uint32_t)d->data_len);
		mmc_write(d,SDXC_DLBA,(uint32_t)(d->desc_dma>>d->cfg->desc_shift));
		mmc_write(d,SDXC_DMAC,SDXC_IDMAC_SOFT_RESET);
		mmc_write(d,SDXC_DMAC,SDXC_IDMAC_FIX_BURST|SDXC_IDMAC_ON);
		mmc_write(d,SDXC_IDIE,SDXC_IDMA_TRANSMIT|SDXC_IDMA_RECEIVE);
	}
	cmd=SDXC_START|(c->opcode&0x3fU);
	if(c->opcode==0)cmd|=SDXC_SEND_INIT;
	if(c->flags&MMC_RSP_PRESENT){cmd|=SDXC_RESP_EXPIRE;if(c->flags&MMC_RSP_136)cmd|=SDXC_LONG_RESPONSE;if(c->flags&MMC_RSP_CRC)cmd|=SDXC_CHECK_CRC;}
	mask=SDXC_INTERRUPT_ERRORS|SDXC_COMMAND_DONE;
	if(r->data){cmd|=SDXC_DATA_EXPIRE|SDXC_WAIT_PRE_OVER;if(d->writing)cmd|=SDXC_WRITE;mask|=SDXC_DATA_OVER;}
	mmc_write(d,SDXC_RINTR,UINT32_MAX);
	mmc_write(d,SDXC_IMASK,mask);
	mmc_write(d,SDXC_CARG,c->arg);
	mmc_write(d,SDXC_CMDR,cmd);
	spinlock_unlock(&d->lock);
	return 0;
}

static int sunxi_mmc_set_ios(mmc_host*host,unsigned clock,unsigned width,bool power){
	sunxi_mmc*d=container_of(host,sunxi_mmc,host);
	uint32_t value,div=1;
	if(!power||!clock){
		value=mmc_read(d,SDXC_CLKCR)&~(SDXC_CARD_CLOCK_ON|SDXC_LOW_POWER_ON);
		mmc_write(d,SDXC_CLKCR,value);return 0;
	}
	if(width==8)value=SDXC_WIDTH8;else if(width==4)value=SDXC_WIDTH4;else value=SDXC_WIDTH1;
	mmc_write(d,SDXC_WIDTH,value);
	if(d->clock_rate>clock)div=(uint32_t)(d->clock_rate/(clock*2U));
	if(div>255)div=255;
	if(!div)div=1;
	value=(mmc_read(d,SDXC_CLKCR)&~0xffU)|(div-1)|SDXC_CARD_CLOCK_ON|SDXC_LOW_POWER_ON;
	mmc_write(d,SDXC_CLKCR,value);
	return 0;
}
static int sunxi_mmc_get_cd(mmc_host*host){
	sunxi_mmc*d=container_of(host,sunxi_mmc,host);
	return !!(mmc_read(d,SDXC_STAS)&BIT(8));
}
static int sunxi_mmc_get_ro(mmc_host*host){(void)host;return 0;}
static const mmc_host_ops sunxi_mmc_ops={
	.request=sunxi_mmc_request,.set_ios=sunxi_mmc_set_ios,
	.get_cd=sunxi_mmc_get_cd,.get_ro=sunxi_mmc_get_ro,
};

static const sunxi_mmc_cfg sun7i_cfg={.idma_size_bits=16,.desc_shift=0};
static of_match sunxi_mmc_of_match[]={
	{"allwinner,sun7i-a20-mmc",&sun7i_cfg},
	{"allwinner,sun4i-a10-mmc",&sun7i_cfg},
	{NULL,NULL},
};

static int sunxi_mmc_probe(device*dev){
	sunxi_mmc*d;
	unsigned irq;
	irq_type type;
	int r;
	if(unlikely(!dev||!(d=dev->data)||!dev->res||dev->res->length<0x100))RET(ENODEV);
	d->cfg=dev->of.match?(sunxi_mmc_cfg*)dev->of.match->data:NULL;
	if(!d->cfg)RET(ENODEV);
	if((r=of_irq_get(&dev->of,0,&irq,&type))!=0)return r;
	d->base=(uint8_t*)(uintptr_t)dev->res->base,d->irq=irq,d->irq_type=type;
	d->ahb=clk_get(dev,"ahb");d->mmc=clk_get(dev,"mmc");
	d->output=clk_get(dev,"output");d->sample=clk_get(dev,"sample");
	if(!d->ahb||!d->mmc||!d->output||!d->sample)return errno?:EPROBE_DEFER;
	if((r=clk_prepare_enable(d->ahb))!=0)return r;
	if((r=clk_prepare_enable(d->mmc))!=0)return r;
	if((r=clk_prepare_enable(d->output))!=0)return r;
	if((r=clk_prepare_enable(d->sample))!=0)return r;
	d->clock_rate=clk_get_rate(d->mmc)?:24000000;
	spinlock_init(&d->lock);
	if((r=sunxi_mmc_reset(d))!=0)return r;
	d->desc=dma_alloc_coherent(dev,sizeof(*d->desc),&d->desc_dma);
	if(!d->desc)return ENOMEM;
	d->host=(mmc_host){.name=dev->id,.dev=dev,.ops=&sunxi_mmc_ops,
		.f_min=400000,.f_max=52000000,.max_req_size=1U<<20,
		.max_blk_size=4096,.max_blk_count=8192,.bus_width=4};
	if((r=mmc_add_host(&d->host))!=0)return r;
	if((r=irq_register(irq,sunxi_mmc_irq,d,"sunxi-mmc"))!=0)return r;
	if((r=irq_set_type(irq,type))!=0)return r;
	mmc_write(d,SDXC_TMOUT,UINT32_MAX);
	mmc_write(d,SDXC_FTRGL,0x20070008);
	mmc_write(d,SDXC_GCTRL,SDXC_INT_ENABLE);
	dev_info(dev,"Allwinner SD/MMC host at 0x%"FMT_HN,(uintn_t)d->base);
	return 0;
}

static driver sunxi_mmc_driver={
	.id="sunxi-mmc",.name="Allwinner sunxi SD/MMC host",.type=DRIVER_GENERIC,
	.data_size=sizeof(sunxi_mmc),.probe=sunxi_mmc_probe,.of=sunxi_mmc_of_match,
	.features={.mmio=true,.translatable=true,.irq=true},
};
REGISTER_DRIVER(sunxi_mmc_driver);
