/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Rockchip DesignWare MMC request, DMA, PIO and interrupt handling. */

#include "dw-mmc-rockchip.h"

#define DWMMC_INT_SDIO BIT(24)

static void rk_dw_stop_dma(rk_dwmmc *d)
{
	uint32_t value;
	if(!d->using_dma)return;
	rk_dw_write(d,d->dma64?DWMMC_IDINTEN64:DWMMC_IDINTEN,0);
	value=rk_dw_read(d,DWMMC_BMOD);
	rk_dw_write(d,DWMMC_BMOD,(value&~(DWMMC_BMOD_ENABLE|DWMMC_BMOD_FIXED))|DWMMC_BMOD_RESET);
	value=rk_dw_read(d,DWMMC_CTRL);
	rk_dw_write(d,DWMMC_CTRL,(value&~(DWMMC_CTRL_USE_IDMAC|DWMMC_CTRL_DMA_ENABLE))|DWMMC_CTRL_DMA_RESET|DWMMC_CTRL_FIFO_RESET);
}

static void rk_dw_finish_locked(rk_dwmmc *d,int error)
{
	mmc_request *request=d->request;
	if(!request)return;
	rk_dw_write(d,DWMMC_INTMASK,d->sdio_imask);
	if(error)rk_dw_set_request_error(d,error);
	else rk_dw_read_response(d,request->cmd);
	if(d->mapped){
		rk_dw_stop_dma(d);
		dma_unmap_single(d->host.dev,d->data_dma,d->data_length,d->writing?DMA_TO_DEVICE:DMA_FROM_DEVICE);
		d->mapped=false;
	}
	d->request=NULL;
	d->interrupt_sum=0;
	d->idmac_sum=0;
	d->done_mask=0;
	d->dma_done=false;
}

static uint64_t rk_dw_fifo_read(rk_dwmmc *d)
{
	if(d->fifo_width==8)return mmio_read64(d->fifo);
	if(d->fifo_width==2)return mmio_read16(d->fifo);
	return mmio_read32(d->fifo);
}

static void rk_dw_fifo_write(rk_dwmmc *d,uint64_t value)
{
	if(d->fifo_width==8)mmio_write64(d->fifo,value);
	else if(d->fifo_width==2)mmio_write16(d->fifo,(uint16_t)value);
	else mmio_write32(d->fifo,(uint32_t)value);
}

static void rk_dw_pio(rk_dwmmc *d,bool final)
{
	mmc_data *data=d->request?d->request->data:NULL;
	uint8_t *buffer;
	size_t available;
	size_t remaining;
	if(!data||d->using_dma||d->pio_position>=d->data_length)return;
	buffer=data->buf;
	remaining=d->data_length-d->pio_position;
	if(d->writing){
		unsigned used=DWMMC_STATUS_FIFO(rk_dw_read(d,DWMMC_STATUS));
		available=(d->fifo_depth>used?d->fifo_depth-used:0)*d->fifo_width;
	}else{
		available=DWMMC_STATUS_FIFO(rk_dw_read(d,DWMMC_STATUS))*d->fifo_width;
		if(final)available=MAX(available,remaining);
	}
	available=MIN(available,remaining);
	while(available){
		unsigned bytes=(unsigned)MIN(available,(size_t)d->fifo_width);
		uint64_t word=0;
		if(!d->writing)word=rk_dw_fifo_read(d);
		for(unsigned i=0;i<bytes;i++){
			if(d->writing)word|=(uint64_t)buffer[d->pio_position+i]<<(i*8U);
			else buffer[d->pio_position+i]=(uint8_t)(word>>(i*8U));
		}
		if(d->writing)rk_dw_fifo_write(d,word);
		d->pio_position+=bytes;
		available-=bytes;
	}
}

bool rk_dw_irq(unsigned irq,void *arg)
{
	rk_dwmmc *d=arg;
	mmc_request *request;
	uint32_t status;
	uint32_t idstatus=0;
	bool done=false,sdio=false;
	(void)irq;
	if(!d||!d->base)return false;
	spinlock_lock(&d->lock);
	status=rk_dw_read(d,DWMMC_MINTSTS);
	if(d->using_dma)idstatus=rk_dw_read(d,d->dma64?DWMMC_IDSTS64:DWMMC_IDSTS);
	if(!status&&!idstatus){
		spinlock_unlock(&d->lock);
		return false;
	}
	rk_dw_write(d,DWMMC_RINTSTS,status);
	if(idstatus)rk_dw_write(d,d->dma64?DWMMC_IDSTS64:DWMMC_IDSTS,idstatus);
	sdio=(status&DWMMC_INT_SDIO)!=0;
	request=d->request;
	if(!request){
		spinlock_unlock(&d->lock);
		if(sdio)mmc_signal_sdio_irq(&d->host);
		return true;
	}
	d->interrupt_sum|=status;
	d->idmac_sum|=idstatus;
	if(idstatus&(d->writing?DWMMC_IDMAC_TI:DWMMC_IDMAC_RI))d->dma_done=true;
	if(!d->using_dma&&(status&(DWMMC_INT_RXDR|DWMMC_INT_TXDR)))rk_dw_pio(d,false);
	if(!d->using_dma&&(status&DWMMC_INT_DATA_OVER))rk_dw_pio(d,true);
	if((d->interrupt_sum&DWMMC_ALL_ERRORS)||(d->idmac_sum&DWMMC_IDMAC_ERRORS)){
		rk_dw_finish_locked(d,rk_dw_error(d->interrupt_sum,d->idmac_sum));
		done=true;
	}else if(
		(d->interrupt_sum&d->done_mask)&&(!d->using_dma||d->dma_done)&&
		(!request->data||d->pio_position==d->data_length||d->using_dma)
	){
		rk_dw_finish_locked(d,0);
		done=true;
	}
	spinlock_unlock(&d->lock);
	if(done&&request->done)request->done(request);
	if(sdio)mmc_signal_sdio_irq(&d->host);
	return true;
}

static int rk_dw_prepare_idmac(rk_dwmmc *d)
{
	dma_addr_t address=d->data_dma;
	size_t left=d->data_length;
	size_t offset=0;
	unsigned count=(unsigned)((left+DWMMC_DESC_BYTES-1U)/DWMMC_DESC_BYTES);
	if(!count||count>DWMMC_DESC_COUNT)return E2BIG;
	if((address&3U)||(left&3U))return EOVERFLOW;
	if(address>UINT64_MAX-(left-1U))return EOVERFLOW;
	if(!d->dma64&&(address>UINT32_MAX||d->descriptors_dma>UINT32_MAX||address+left-1U>UINT32_MAX))return EOVERFLOW;
	memzero(d->descriptors,DWMMC_DESC_COUNT*sizeof(rk_idmac64));
	for(unsigned i=0;i<count;i++){
		size_t length=MIN(left,(size_t)DWMMC_DESC_BYTES);
		dma_addr_t next;
		uint32_t control=DWMMC_DESC_OWN|DWMMC_DESC_CHAIN|DWMMC_DESC_DIC;
		if(!i)control|=DWMMC_DESC_FIRST;
		if(i==count-1U)control=(control&~(DWMMC_DESC_CHAIN|DWMMC_DESC_DIC))|DWMMC_DESC_LAST;
		if(d->dma64){
			rk_idmac64 *desc=&((rk_idmac64*)d->descriptors)[i];
			next=i==count-1U?0:d->descriptors_dma+(i+1U)*sizeof(*desc);
			desc->control=control;
			desc->size=(uint32_t)length&0x1fffU;
			desc->buffer_low=(uint32_t)(address+offset);
			desc->buffer_high=(uint32_t)((address+offset)>>32);
			desc->next_low=(uint32_t)next;
			desc->next_high=(uint32_t)(next>>32);
		}else{
			rk_idmac32 *desc=&((rk_idmac32*)d->descriptors)[i];
			next=i==count-1U?0:d->descriptors_dma+(i+1U)*sizeof(*desc);
			desc->control=control;
			desc->size=(uint32_t)length&0x1fffU;
			desc->buffer=(uint32_t)(address+offset);
			desc->next=(uint32_t)next;
		}
		offset+=length;
		left-=length;
	}
	d->descriptor_count=count;
	dma_sync_single_for_device(
		d->host.dev,
		d->descriptors_dma,
		count*(d->dma64?sizeof(rk_idmac64):sizeof(rk_idmac32)),
		DMA_TO_DEVICE
	);
	return 0;
}

static void rk_dw_start_idmac(rk_dwmmc *d)
{
	uint32_t ctrl;
	uint32_t status_reg;
	uint32_t enable_reg;
	(void)rk_dw_reset_bits(d,DWMMC_CTRL_DMA_RESET|DWMMC_CTRL_FIFO_RESET);
	rk_dw_write(d,DWMMC_BMOD,DWMMC_BMOD_RESET);
	status_reg=d->dma64?DWMMC_IDSTS64:DWMMC_IDSTS;
	enable_reg=d->dma64?DWMMC_IDINTEN64:DWMMC_IDINTEN;
	rk_dw_write(d,status_reg,DWMMC_IDMAC_CLEAR);
	rk_dw_write(d,enable_reg,DWMMC_IDMAC_ERRORS|DWMMC_IDMAC_NI|DWMMC_IDMAC_RI|DWMMC_IDMAC_TI);
	if(d->dma64){
		rk_dw_write(d,DWMMC_DBADDRL,(uint32_t)d->descriptors_dma);
		rk_dw_write(d,DWMMC_DBADDRU,(uint32_t)(d->descriptors_dma>>32));
	}else rk_dw_write(d,DWMMC_DBADDR,(uint32_t)d->descriptors_dma);
	ctrl=rk_dw_read(d,DWMMC_CTRL)|DWMMC_CTRL_USE_IDMAC|DWMMC_CTRL_DMA_ENABLE|DWMMC_CTRL_INT_ENABLE;
	rk_dw_write(d,DWMMC_CTRL,ctrl);
	rk_dw_write(d,DWMMC_BMOD,DWMMC_BMOD_ENABLE|DWMMC_BMOD_FIXED);
	rk_dw_write(d,DWMMC_PLDMND,1);
}

static int rk_dw_request(mmc_host *host,mmc_request *request)
{
	rk_dwmmc *d=container_of(host,rk_dwmmc,host);
	mmc_command *cmd;
	uint32_t value;
	uint32_t mask;
	uintn_t flags;
	int r=0;
	if(!request||!(cmd=request->cmd)||cmd->opcode>63U)return EINVAL;
	flags=spinlock_lock_irqsave(&d->lock);
	if(d->request){
		spinlock_unlock_irqrestore(&d->lock,flags);
		return EBUSY;
	}
	spinlock_unlock_irqrestore(&d->lock,flags);
	if((r=rk_dw_wait_idle(d)))return r;
	flags=spinlock_lock_irqsave(&d->lock);
	if(d->request||(rk_dw_read(d,DWMMC_STATUS)&DWMMC_STATUS_BUSY)){
		spinlock_unlock_irqrestore(&d->lock,flags);
		return EBUSY;
	}
	d->request=request;
	d->interrupt_sum=0;
	d->idmac_sum=0;
	d->using_dma=request->data&&d->descriptors!=NULL;
	d->mapped=false;
	d->dma_done=false;
	d->pio_position=0;
	d->data_length=0;
	cmd->error=0;
	if(request->data)request->data->error=0;
	if(request->stop)request->stop->error=0;
	rk_dw_write(d,DWMMC_RINTSTS,UINT32_MAX&~DWMMC_INT_SDIO);
	if(request->data){
		mmc_data *data=request->data;
		if(
			!data->buf||!data->blocks||!data->blksz||data->blksz>host->max_blk_size||data->blocks>host->max_blk_count||
			!(data->flags&(MMC_DATA_READ|MMC_DATA_WRITE))||(data->flags&(MMC_DATA_READ|MMC_DATA_WRITE))==(MMC_DATA_READ|MMC_DATA_WRITE)||
			(uint64_t)data->blocks>SIZE_MAX/data->blksz
		){
			r=EINVAL;
			goto fail;
		}
		d->data_length=data->blocks*data->blksz;
		if(d->data_length>host->max_req_size||d->data_length>UINT32_MAX){
			r=E2BIG;
			goto fail;
		}
		d->writing=!!(data->flags&MMC_DATA_WRITE);
		if(d->using_dma){
			d->data_dma=dma_map_single(host->dev,data->buf,d->data_length,d->writing?DMA_TO_DEVICE:DMA_FROM_DEVICE);
			if(d->data_dma==UINT64_MAX)d->using_dma=false;
			else{
				d->mapped=true;
				r=rk_dw_prepare_idmac(d);
				if(r){
					dma_unmap_single(host->dev,d->data_dma,d->data_length,d->writing?DMA_TO_DEVICE:DMA_FROM_DEVICE);
					d->mapped=false;
					if(r==EOVERFLOW)d->using_dma=false;
					else goto fail;
				}
			}
		}
		rk_dw_write(d,DWMMC_BLKSIZ,(uint32_t)data->blksz);
		rk_dw_write(d,DWMMC_BYTCNT,(uint32_t)d->data_length);
		if(d->using_dma)rk_dw_start_idmac(d);
	}
	value=DWMMC_CMD_START|DWMMC_CMD_USE_HOLD|DWMMC_CMD_PRV_WAIT|(cmd->opcode&0x3fU);
	if(cmd->opcode==0)value|=DWMMC_CMD_SEND_INIT;
	if(cmd->flags&MMC_RSP_PRESENT)value|=DWMMC_CMD_RESP_EXP;
	if(cmd->flags&MMC_RSP_136)value|=DWMMC_CMD_RESP_LONG;
	if(cmd->flags&MMC_RSP_CRC)value|=DWMMC_CMD_RESP_CRC;
	mask=DWMMC_ALL_ERRORS|DWMMC_INT_CMD_DONE;
	if(request->data){
		value|=DWMMC_CMD_DATA_EXP;
		if(d->writing)value|=DWMMC_CMD_DATA_WRITE;
		if(request->stop){
			value|=DWMMC_CMD_SEND_STOP;
			d->done_mask=DWMMC_INT_ACD;
			mask|=DWMMC_INT_ACD;
		}else{
			d->done_mask=DWMMC_INT_DATA_OVER;
			mask|=DWMMC_INT_DATA_OVER;
		}
		if(!d->using_dma)mask|=DWMMC_INT_RXDR|DWMMC_INT_TXDR;
	}else d->done_mask=DWMMC_INT_CMD_DONE;
	rk_dw_write(d,DWMMC_INTMASK,d->sdio_imask|mask);
	rk_dw_write(d,DWMMC_CMDARG,cmd->arg);
	rk_dw_write(d,DWMMC_CMD,value);
	spinlock_unlock_irqrestore(&d->lock,flags);
	return 0;
fail:
	d->request=NULL;
	spinlock_unlock_irqrestore(&d->lock,flags);
	return r;
}

const mmc_host_ops rk_dw_ops={
	.request=rk_dw_request,
	.set_ios=rk_dw_set_ios,
	.get_cd=rk_dw_get_cd,
	.get_ro=rk_dw_get_ro,
	.card_busy=rk_dw_card_busy,
	.hw_reset=rk_dw_hw_reset,
	.enable_sdio_irq=rk_dw_enable_sdio_irq,
	.set_signal_voltage=rk_dw_set_signal_voltage,
};
