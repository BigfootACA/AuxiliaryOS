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
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/irq.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/time/timer.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/storage/mmc.h>
#include<kernel/soc/dma.h>
#include<kernel/connections/gpio.h>
#include<kernel/soc/clock.h>
#include<kernel/power/regulator.h>
#include<kernel/soc/reset.h>
#include<platform.h>
#include "sunxi-mmc.h"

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
#define SDXC_HWRST 0x78U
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
#define SDXC_MASK_DATA0 BIT(31)
#define SDXC_WIDTH1 0
#define SDXC_WIDTH4 1
#define SDXC_WIDTH8 2
#define SDXC_RESP_EXPIRE BIT(6)
#define SDXC_LONG_RESPONSE BIT(7)
#define SDXC_CHECK_CRC BIT(8)
#define SDXC_DATA_EXPIRE BIT(9)
#define SDXC_WRITE BIT(10)
#define SDXC_SEND_AUTO_STOP BIT(12)
#define SDXC_WAIT_PRE_OVER BIT(13)
#define SDXC_SEND_INIT BIT(15)
#define SDXC_UPCLK_ONLY BIT(21)
#define SDXC_START BIT(31)
#define SDXC_RESP_ERROR BIT(1)
#define SDXC_COMMAND_DONE BIT(2)
#define SDXC_DATA_OVER BIT(3)
#define SDXC_RESP_CRC_ERROR BIT(6)
#define SDXC_DATA_CRC_ERROR BIT(7)
#define SDXC_RESP_TIMEOUT BIT(8)
#define SDXC_DATA_TIMEOUT BIT(9)
#define SDXC_FIFO_RUN_ERROR BIT(11)
#define SDXC_HARDWARE_LOCKED BIT(12)
#define SDXC_START_BIT_ERROR BIT(13)
#define SDXC_AUTO_COMMAND_DONE BIT(14)
#define SDXC_END_BIT_ERROR BIT(15)
#define SDXC_SDIO_INTERRUPT BIT(16)
#define SDXC_INTERRUPT_ERRORS (SDXC_RESP_ERROR|SDXC_RESP_CRC_ERROR|\
	SDXC_DATA_CRC_ERROR|SDXC_RESP_TIMEOUT|SDXC_DATA_TIMEOUT|\
	SDXC_FIFO_RUN_ERROR|SDXC_HARDWARE_LOCKED|SDXC_START_BIT_ERROR|\
	SDXC_END_BIT_ERROR)
#define SDXC_IDMA_TRANSMIT BIT(0)
#define SDXC_IDMA_RECEIVE BIT(1)
#define SDXC_IDMA_FATAL_BUS BIT(2)
#define SDXC_IDMA_DEST_INVALID BIT(4)
#define SDXC_IDMA_CARD_ERROR BIT(5)
#define SDXC_IDMA_NORMAL BIT(8)
#define SDXC_IDMA_ABNORMAL BIT(9)
#define SDXC_IDMA_HOST_ABORT BIT(10)
#define SDXC_IDMA_ERRORS (SDXC_IDMA_FATAL_BUS|SDXC_IDMA_DEST_INVALID|\
	SDXC_IDMA_CARD_ERROR|SDXC_IDMA_ABNORMAL|SDXC_IDMA_HOST_ABORT)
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
#define SDXC_CLOCK_TIMEOUT_MS 750U
#define SUNXI_IDMA_DESC_COUNT 16U
#define SDXC_SD_NTSR 0x5cU
#define SDXC_2X_TIMING_MODE BIT(31)
#define SDXC_SAMP_DL 0x144U
#define SDXC_CAL_DL_SW_EN BIT(7)
#define SDXC_CARD_DATA_BUSY BIT(9)

static inline uint32_t mmc_read(sunxi_mmc*d,unsigned off){
	return mmio_read32(d->base+off);
}

static inline void mmc_write(sunxi_mmc*d,unsigned off,uint32_t value){
	mmio_write32(d->base+off,value);
}

int sunxi_mmc_reset(sunxi_mmc*d){
	unsigned n=SDXC_TIMEOUT;
	mmc_write(d,SDXC_GCTRL,SDXC_SOFT_RESET|SDXC_FIFO_RESET|SDXC_DMA_RESET);
	while(n){
		if(!(mmc_read(d,SDXC_GCTRL)&(SDXC_SOFT_RESET|SDXC_FIFO_RESET|SDXC_DMA_RESET)))return 0;
		n--;
		cpu_relax();
	}
	return ETIMEDOUT;
}

static void sunxi_mmc_stop_idma(sunxi_mmc*d){
	uint32_t value;
	mmc_write(d,SDXC_IDIE,0);
	mmc_write(d,SDXC_DMAC,0);
	value=mmc_read(d,SDXC_GCTRL)|SDXC_DMA_RESET;
	mmc_write(d,SDXC_GCTRL,value);
	value=mmc_read(d,SDXC_GCTRL)&~SDXC_DMA_ENABLE;
	mmc_write(d,SDXC_GCTRL,value|SDXC_FIFO_RESET);
}

static int sunxi_mmc_error(sunxi_mmc*d){
	uint32_t status=d->int_sum;
	if(status&(SDXC_RESP_TIMEOUT|SDXC_DATA_TIMEOUT))return ETIMEDOUT;
	if(status&(SDXC_RESP_ERROR|SDXC_RESP_CRC_ERROR|SDXC_DATA_CRC_ERROR|\
		SDXC_START_BIT_ERROR|SDXC_END_BIT_ERROR))return EILSEQ;
	if((status&SDXC_INTERRUPT_ERRORS)||(d->idma_sum&SDXC_IDMA_ERRORS))return EIO;
	return 0;
}

static void sunxi_mmc_set_errors(sunxi_mmc*d,mmc_request*r,int error){
	uint32_t status=d->int_sum;
	bool data_error;
	if(status&SDXC_RESP_TIMEOUT)r->cmd->error=ETIMEDOUT;
	else if(status&(SDXC_RESP_ERROR|SDXC_RESP_CRC_ERROR))
		r->cmd->error=EILSEQ;
	data_error=(status&(SDXC_DATA_CRC_ERROR|SDXC_DATA_TIMEOUT|\
		SDXC_FIFO_RUN_ERROR|SDXC_HARDWARE_LOCKED|SDXC_START_BIT_ERROR|\
		SDXC_END_BIT_ERROR))||(d->idma_sum&SDXC_IDMA_ERRORS);
	if(r->data&&data_error){
		if(status&SDXC_DATA_TIMEOUT)r->data->error=ETIMEDOUT;
		else if(status&(SDXC_DATA_CRC_ERROR|SDXC_START_BIT_ERROR|\
			SDXC_END_BIT_ERROR))r->data->error=EILSEQ;
		else r->data->error=EIO;
	}
	if(!r->cmd->error&&(!r->data||!r->data->error))r->cmd->error=error;
	if(r->stop&&(r->data&&r->data->error))r->stop->error=error;
}

static void sunxi_mmc_finish_locked(sunxi_mmc*d,int error){
	mmc_request*r=d->request;
	if(!r)return;
	mmc_write(d,SDXC_IMASK,d->sdio_imask);
	if(error)sunxi_mmc_set_errors(d,r,error);
	else{
		if(r->cmd->flags&MMC_RSP_136){
			r->cmd->resp[0]=mmc_read(d,SDXC_RESP3);r->cmd->resp[1]=mmc_read(d,SDXC_RESP2);
			r->cmd->resp[2]=mmc_read(d,SDXC_RESP1);r->cmd->resp[3]=mmc_read(d,SDXC_RESP0);
		}else r->cmd->resp[0]=mmc_read(d,SDXC_RESP0);
	}
	if(d->mapped){
		sunxi_mmc_stop_idma(d);
		dma_unmap_single(
			d->host.dev,d->data_dma,d->data_len,d->writing?DMA_TO_DEVICE:DMA_FROM_DEVICE
		);
		d->mapped=false;
	}
	d->request=NULL,d->int_sum=0,d->idma_sum=0,d->done_mask=0;
	d->wait_dma=false;
}

bool sunxi_mmc_irq(unsigned irq,void*arg){
	sunxi_mmc*d=arg;
	mmc_request*r;
	uint32_t status,idstatus;
	bool done=false,sdio=false;
	(void)irq;
	if(unlikely(!d||!d->base))return false;
	spinlock_lock(&d->lock);
	status=mmc_read(d,SDXC_MISTA);
	idstatus=mmc_read(d,SDXC_IDST);
	if(!status&&!idstatus){
		spinlock_unlock(&d->lock);
		return false;
	}
	mmc_write(d,SDXC_RINTR,status);
	mmc_write(d,SDXC_IDST,idstatus);
	sdio=(status&SDXC_SDIO_INTERRUPT)!=0;
	r=d->request;
	if(!r){
		spinlock_unlock(&d->lock);
		if(sdio)mmc_signal_sdio_irq(&d->host);
		return true;
	}
	d->int_sum|=status,d->idma_sum|=idstatus;
	if(idstatus&SDXC_IDMA_RECEIVE)d->wait_dma=false;
	if(d->idma_sum&SDXC_IDMA_ERRORS){
		sunxi_mmc_finish_locked(d,sunxi_mmc_error(d)),done=true;
	}else if(
		(d->int_sum&SDXC_RESP_TIMEOUT)&&!(d->int_sum&SDXC_COMMAND_DONE)
	){
		/* The controller reports response timeout before command done. */
		mmc_write(d,SDXC_IMASK,d->sdio_imask|SDXC_COMMAND_DONE);
	}else if(d->int_sum&SDXC_INTERRUPT_ERRORS){
		sunxi_mmc_finish_locked(d,sunxi_mmc_error(d)),done=true;
	}else if((d->int_sum&d->done_mask)&&!d->wait_dma){
		sunxi_mmc_finish_locked(d,0),done=true;
	}
	spinlock_unlock(&d->lock);
	if(done&&r->done)r->done(r);
	if(sdio)mmc_signal_sdio_irq(&d->host);
	return true;
}

static int sunxi_mmc_prepare_idma(sunxi_mmc*d){
	uint64_t segment_size;
	dma_addr_t address=d->data_dma,next;
	size_t left=d->data_len,offset=0;
	unsigned count,i;
	uint32_t value;
	bool invalid;
	if(unlikely(d->cfg->idma_size_bits>=32||d->cfg->desc_shift>=32))
		RET(EINVAL);
	segment_size=1ULL<<d->cfg->idma_size_bits;
	count=(unsigned)((left+segment_size-1)/segment_size);
	if(unlikely(!count||count>SUNXI_IDMA_DESC_COUNT))RET(E2BIG);
	invalid=(address&((1U<<d->cfg->desc_shift)-1))||(address&3U)||(d->data_len&3U);
	if(unlikely(invalid))RET(EINVAL);
	invalid=address>UINT64_MAX-(d->data_len-1)||((address+d->data_len-1)>>d->cfg->desc_shift)>UINT32_MAX;
	if(unlikely(invalid))RET(EOVERFLOW);
	invalid=d->desc_dma>UINT64_MAX-(sizeof(*d->desc)*count-1)||
		((d->desc_dma+sizeof(*d->desc)*count-1)>>d->cfg->desc_shift)>
		UINT32_MAX||(d->desc_dma&((1U<<d->cfg->desc_shift)-1));
	if(unlikely(invalid))RET(EOVERFLOW);
	for(i=0;i<count;i++){
		size_t length=left>segment_size?(size_t)segment_size:left;
		value=SDXC_DESC_CHAIN|SDXC_DESC_OWN|SDXC_DESC_DIC;
		if(!i)value|=SDXC_DESC_FIRST;
		next=d->desc_dma+(i+1)*sizeof(*d->desc);
		if(i==count-1)value|=SDXC_DESC_LAST|SDXC_DESC_END_RING,
			value&=~SDXC_DESC_DIC,next=0;
		d->desc[i]=(sunxi_idma_desc){
			.config=value,
			.size=length==segment_size?0:(uint32_t)length,
			.buf=(uint32_t)((address+offset)>>d->cfg->desc_shift),
			.next=(uint32_t)(next>>d->cfg->desc_shift),
		};
		offset+=length,left-=length;
	}
	dma_sync_single_for_device(
		d->host.dev,d->desc_dma,count*sizeof(*d->desc),DMA_TO_DEVICE
	);
	return 0;
}

static void sunxi_mmc_start_idma(sunxi_mmc*d){
	uint32_t value=mmc_read(d,SDXC_GCTRL)|SDXC_DMA_ENABLE;
	mmc_write(d,SDXC_GCTRL,value);
	mmc_write(d,SDXC_GCTRL,value|SDXC_DMA_RESET);
	mmc_write(d,SDXC_DMAC,SDXC_IDMAC_SOFT_RESET);
	mmc_write(
		d,SDXC_IDIE,SDXC_IDMA_ERRORS|(d->writing?0:SDXC_IDMA_RECEIVE)
	);
	mmc_write(d,SDXC_DMAC,SDXC_IDMAC_FIX_BURST|SDXC_IDMAC_ON);
}

static int sunxi_mmc_request(mmc_host*host,mmc_request*r){
	sunxi_mmc*d=container_of(host,sunxi_mmc,host);
	mmc_command*c;
	uint32_t cmd,mask;
	uintn_t flags;
	int error;
	bool invalid;
	if(unlikely(!d||!r||!(c=r->cmd)))RET(EINVAL);
	flags=spinlock_lock_irqsave(&d->lock);
	if(d->request){
		spinlock_unlock_irqrestore(&d->lock,flags);
		RET(EBUSY);
	}
	d->request=r,d->data_len=0,d->mapped=false,d->int_sum=0,d->idma_sum=0;
	d->wait_dma=false;
	c->error=0;
	if(r->data)r->data->error=0;
	if(r->stop)r->stop->error=0;
	mmc_write(d,SDXC_RINTR,UINT32_MAX&~SDXC_SDIO_INTERRUPT);
	mmc_write(d,SDXC_IDST,UINT32_MAX);
	if(r->data){
		invalid=!r->data->buf||!r->data->blksz||!r->data->blocks||
			r->data->blksz>host->max_blk_size||
			r->data->blocks>host->max_blk_count||
			!(r->data->flags&(MMC_DATA_READ|MMC_DATA_WRITE))||
			(r->data->flags&(MMC_DATA_READ|MMC_DATA_WRITE))==
				(MMC_DATA_READ|MMC_DATA_WRITE);
		if(invalid){
			d->request=NULL;
			spinlock_unlock_irqrestore(&d->lock,flags);RET(EINVAL);
		}
		if((uint64_t)r->data->blocks>SIZE_MAX/r->data->blksz){
			d->request=NULL;
			spinlock_unlock_irqrestore(&d->lock,flags);RET(EOVERFLOW);
		}
		d->data_len=r->data->blocks*r->data->blksz;
		if(d->data_len>host->max_req_size||d->data_len>UINT32_MAX){
			d->request=NULL;
			spinlock_unlock_irqrestore(&d->lock,flags);RET(E2BIG);
		}
		d->writing=(r->data->flags&MMC_DATA_WRITE)!=0;
		d->data_dma=dma_map_single(
			host->dev,r->data->buf,d->data_len,d->writing?DMA_TO_DEVICE:DMA_FROM_DEVICE
		);
		if(d->data_dma==UINT64_MAX){
			d->request=NULL;
			spinlock_unlock_irqrestore(&d->lock,flags);RET(EFAULT);
		}
		d->mapped=true;
		if((error=sunxi_mmc_prepare_idma(d))!=0){
			dma_unmap_single(
				host->dev,d->data_dma,d->data_len,d->writing?DMA_TO_DEVICE:DMA_FROM_DEVICE
			);
			d->mapped=false,d->request=NULL;
			spinlock_unlock_irqrestore(&d->lock,flags);return error;
		}
		mmc_write(d,SDXC_BLKSZ,(uint32_t)r->data->blksz);
		mmc_write(d,SDXC_BCNTR,(uint32_t)d->data_len);
		mmc_write(d,SDXC_DLBA,(uint32_t)(d->desc_dma>>d->cfg->desc_shift));
		d->wait_dma=!d->writing;
		sunxi_mmc_start_idma(d);
	}
	cmd=SDXC_START|(c->opcode&0x3fU);
	if(c->opcode==0)cmd|=SDXC_SEND_INIT;
	if(c->flags&MMC_RSP_PRESENT){
		cmd|=SDXC_RESP_EXPIRE;
		if(c->flags&MMC_RSP_136)cmd|=SDXC_LONG_RESPONSE;
		if(c->flags&MMC_RSP_CRC)cmd|=SDXC_CHECK_CRC;
	}
	mask=SDXC_INTERRUPT_ERRORS;
	if(r->data){
		cmd|=SDXC_DATA_EXPIRE|SDXC_WAIT_PRE_OVER;
		if(d->writing)cmd|=SDXC_WRITE;
		if(r->stop)cmd|=SDXC_SEND_AUTO_STOP,
			d->done_mask=SDXC_AUTO_COMMAND_DONE;
		else d->done_mask=SDXC_DATA_OVER;
	}else d->done_mask=SDXC_COMMAND_DONE;
	mask|=d->done_mask;
	mmc_write(d,SDXC_IMASK,d->sdio_imask|mask);
	mmc_write(d,SDXC_CARG,c->arg);
	mmc_write(d,SDXC_CMDR,cmd);
	spinlock_unlock_irqrestore(&d->lock,flags);
	return 0;
}

static int sunxi_mmc_get_cd(mmc_host*host){
	sunxi_mmc*d=container_of(host,sunxi_mmc,host);
	if(d->non_removable||d->broken_cd)return 1;
	if(d->cd_gpio)return gpiod_get_value(d->cd_gpio);
	return !!(mmc_read(d,SDXC_STAS)&BIT(8));
}

static int sunxi_mmc_get_ro(mmc_host*host){
	sunxi_mmc*d=container_of(host,sunxi_mmc,host);
	if(d->disable_wp||!d->wp_gpio)return 0;
	return gpiod_get_value(d->wp_gpio);
}

static int sunxi_mmc_card_busy(mmc_host*host){
	sunxi_mmc*d=container_of(host,sunxi_mmc,host);
	return !!(mmc_read(d,SDXC_STAS)&SDXC_CARD_DATA_BUSY);
}

static int sunxi_mmc_hw_reset(mmc_host*host){
	sunxi_mmc*d=container_of(host,sunxi_mmc,host);
	mmc_write(d,SDXC_HWRST,0);
	usleep(10);
	mmc_write(d,SDXC_HWRST,1);
	usleep(300);
	return 0;
}

static int sunxi_mmc_enable_sdio_irq(mmc_host*host,bool enable){
	sunxi_mmc*d=container_of(host,sunxi_mmc,host);
	uint32_t mask;
	uintn_t flags=spinlock_lock_irqsave(&d->lock);
	d->sdio_imask=enable?SDXC_SDIO_INTERRUPT:0;
	mask=mmc_read(d,SDXC_IMASK);
	if(enable)mask|=SDXC_SDIO_INTERRUPT;
	else mask&=~SDXC_SDIO_INTERRUPT;
	mmc_write(d,SDXC_IMASK,mask);
	spinlock_unlock_irqrestore(&d->lock,flags);
	return 0;
}

const mmc_host_ops sunxi_mmc_ops={
	.request=sunxi_mmc_request,
	.set_ios=sunxi_mmc_set_ios,
	.get_cd=sunxi_mmc_get_cd,
	.get_ro=sunxi_mmc_get_ro,
	.card_busy=sunxi_mmc_card_busy,
	.hw_reset=sunxi_mmc_hw_reset,
	.enable_sdio_irq=sunxi_mmc_enable_sdio_irq,
	.set_signal_voltage=sunxi_mmc_set_signal_voltage,
};
