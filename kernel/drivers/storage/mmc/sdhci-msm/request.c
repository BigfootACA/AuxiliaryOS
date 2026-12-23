/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm SDCC command, PIO, ADMA, and host interrupt handling. */

#include "sdhci-msm.h"

static void qcom_worker_begin(qcom_sdhci *sdhci)
{
	uintn_t flags=spinlock_lock_irqsave(&sdhci->lock);
	sdhci->worker_running=true;
	spinlock_unlock_irqrestore(&sdhci->lock,flags);
}

static void qcom_worker_end(qcom_sdhci *sdhci)
{
	uintn_t flags=spinlock_lock_irqsave(&sdhci->lock);
	sdhci->worker_running=false;
	spinlock_unlock_irqrestore(&sdhci->lock,flags);
	complete(&sdhci->worker_idle);
}

static uint16_t qcom_command_value(const mmc_command *cmd,bool data)
{
	uint16_t value=(uint16_t)((cmd->opcode&0x3fU)<<8);
	if(!(cmd->flags&MMC_RSP_PRESENT))value|=SDHCI_CMD_RESP_NONE;
	else if(cmd->flags&MMC_RSP_136)value|=SDHCI_CMD_RESP_LONG;
	else if(cmd->flags&MMC_RSP_BUSY)value|=SDHCI_CMD_RESP_BUSY;
	else value|=SDHCI_CMD_RESP_SHORT;
	if(cmd->flags&MMC_RSP_CRC)value|=SDHCI_CMD_CRC;
	if(cmd->flags&MMC_RSP_OPCODE)value|=SDHCI_CMD_INDEX;
	if(data)value|=SDHCI_CMD_DATA;
	return value;
}

static void qcom_read_response(qcom_sdhci *sdhci,mmc_command *cmd)
{
	if(!cmd||!(cmd->flags&MMC_RSP_PRESENT))return;
	if(cmd->flags&MMC_RSP_136){
		uint32_t r0=qcom_read32(sdhci,SDHCI_RESPONSE+0U);
		uint32_t r1=qcom_read32(sdhci,SDHCI_RESPONSE+4U);
		uint32_t r2=qcom_read32(sdhci,SDHCI_RESPONSE+8U);
		uint32_t r3=qcom_read32(sdhci,SDHCI_RESPONSE+12U);
		cmd->resp[0]=(r3<<8)|(r2>>24);
		cmd->resp[1]=(r2<<8)|(r1>>24);
		cmd->resp[2]=(r1<<8)|(r0>>24);
		cmd->resp[3]=r0<<8;
	}else cmd->resp[0]=qcom_read32(sdhci,SDHCI_RESPONSE);
}

static int qcom_status_error(uint32_t status)
{
	if(status&(SDHCI_INT_TIMEOUT|SDHCI_INT_DATA_TIMEOUT))return ETIMEDOUT;
	if(status&(SDHCI_INT_CRC|SDHCI_INT_END_BIT|SDHCI_INT_INDEX|SDHCI_INT_DATA_CRC|SDHCI_INT_DATA_END_BIT))return EILSEQ;
	return EIO;
}

static void qcom_set_request_error(qcom_sdhci *sdhci,int error)
{
	mmc_request *request=sdhci->request;
	uint32_t status=sdhci->status_sum;
	if(!request)return;
	if(status&(SDHCI_INT_TIMEOUT|SDHCI_INT_CRC|SDHCI_INT_END_BIT|SDHCI_INT_INDEX))request->cmd->error=qcom_status_error(status);
	if(request->data&&(status&(SDHCI_INT_DATA_TIMEOUT|SDHCI_INT_DATA_CRC|SDHCI_INT_DATA_END_BIT|SDHCI_INT_ADMA_ERROR|SDHCI_INT_BUS_POWER)))
		request->data->error=qcom_status_error(status);
	if(request->stop&&(status&SDHCI_INT_AUTO_CMD_ERR))request->stop->error=qcom_status_error(status);
	if(!request->cmd->error&&(!request->data||!request->data->error)&&(!request->stop||!request->stop->error))request->cmd->error=error;
}

static void qcom_finish_locked(qcom_sdhci *sdhci,int error)
{
	mmc_request *request=sdhci->request;
	if(!request)return;
	qcom_write32(sdhci,SDHCI_SIGNAL_ENABLE,sdhci->sdio_irq_enabled?SDHCI_INT_CARD_INT:0);
	if(error){
		qcom_set_request_error(sdhci,error);
		sdhci->reset_pending=!sdhci->preparing;
	}else qcom_read_response(sdhci,request->cmd);
	sdhci->preparing=false;
	sdhci->finishing=true;
	(void)queue_work(sdhci->request_wq,&sdhci->complete_work);
}

int qcom_sdhci_quiesce(qcom_sdhci *sdhci)
{
	mmc_request *request;
	dma_addr_t dma;
	size_t length;
	bool mapped,writing,reset,was_failed;
	uintn_t flags;
	int r;
	if(!sdhci)return EINVAL;
	flags=spinlock_lock_irqsave(&sdhci->lock);
	if(sdhci->quiescing){
		spinlock_unlock_irqrestore(&sdhci->lock,flags);
		return EBUSY;
	}
	if(sdhci->failed&&!sdhci->reset_pending){
		spinlock_unlock_irqrestore(&sdhci->lock,flags);
		return ENODEV;
	}
	request=sdhci->request;
	if(!request){
		spinlock_unlock_irqrestore(&sdhci->lock,flags);
		return 0;
	}
	if(!sdhci->finishing){
		spinlock_unlock_irqrestore(&sdhci->lock,flags);
		return EBUSY;
	}
	sdhci->quiescing=true;
	mapped=sdhci->mapped,dma=sdhci->data_dma,length=sdhci->data_length,writing=sdhci->writing;
	reset=sdhci->reset_pending;
	was_failed=sdhci->failed;
	spinlock_unlock_irqrestore(&sdhci->lock,flags);
	/* IOMMU map/unmap may sleep; the request stays owned until completion. */
	if(reset){
		r=qcom_sdhci_reset_controller(sdhci,SDHCI_RESET_CMD|SDHCI_RESET_DATA);
		if(r){
			log_error("sdhci-msm: reset failed: %s; marking host failed",strerror(r));
			flags=spinlock_lock_irqsave(&sdhci->lock);
			sdhci->failed=true;
			spinlock_unlock_irqrestore(&sdhci->lock,flags);
			flags=spinlock_lock_irqsave(&sdhci->host.lock);
			sdhci->host.removing=true;
			spinlock_unlock_irqrestore(&sdhci->host.lock,flags);
			flags=spinlock_lock_irqsave(&sdhci->lock);
			sdhci->quiescing=false;
			spinlock_unlock_irqrestore(&sdhci->lock,flags);
			return was_failed?ENODEV:r;
		}
	}
	if(mapped)dma_unmap_single(sdhci->dev,dma,length,writing?DMA_TO_DEVICE:DMA_FROM_DEVICE);
	flags=spinlock_lock_irqsave(&sdhci->lock);
	sdhci->request=NULL;
	sdhci->finishing=false;
	sdhci->reset_pending=false;
	sdhci->mapped=false;
	sdhci->status_sum=0;
	sdhci->done_mask=0;
	sdhci->descriptor_count=0;
	sdhci->quiescing=false;
	sdhci->cancel_request=false;
	spinlock_unlock_irqrestore(&sdhci->lock,flags);
	if(reset){
		flags=spinlock_lock_irqsave(&sdhci->lock);
		sdhci->failed=false;
		spinlock_unlock_irqrestore(&sdhci->lock,flags);
		if(was_failed){
			flags=spinlock_lock_irqsave(&sdhci->host.lock);
			sdhci->host.removing=false;
			spinlock_unlock_irqrestore(&sdhci->host.lock,flags);
		}
	}
	if(request->done)request->done(request);
	return 0;
}

static void qcom_complete_work(work_struct *work)
{
	qcom_sdhci *sdhci=container_of_work(work,qcom_sdhci,complete_work);
	qcom_worker_begin(sdhci);
	(void)qcom_sdhci_quiesce(sdhci);
	qcom_worker_end(sdhci);
}

static void qcom_pio(qcom_sdhci *sdhci)
{
	mmc_data *data=sdhci->request?sdhci->request->data:NULL;
	uint8_t *buffer;
	size_t left;
	if(!data||sdhci->using_dma||sdhci->pio_position>=sdhci->data_length)return;
	buffer=data->buf;
	left=sdhci->data_length-sdhci->pio_position;
	while(left){
		uint32_t state=qcom_read32(sdhci,SDHCI_PRESENT_STATE);
		uint32_t word=0;
		unsigned bytes;
		if(sdhci->writing){
			if(!(state&SDHCI_SPACE_AVAILABLE))break;
		}else if(!(state&SDHCI_DATA_AVAILABLE))break;
		bytes=(unsigned)MIN(left,(size_t)4);
		if(!sdhci->writing)word=qcom_read32(sdhci,SDHCI_BUFFER);
		for(unsigned i=0;i<bytes;i++){
			if(sdhci->writing)word|=(uint32_t)buffer[sdhci->pio_position+i]<<(i*8U);
			else buffer[sdhci->pio_position+i]=(uint8_t)(word>>(i*8U));
		}
		if(sdhci->writing)qcom_write32(sdhci,SDHCI_BUFFER,word);
		sdhci->pio_position+=bytes;
		left-=bytes;
	}
}

bool qcom_sdhci_hc_irq(unsigned irq,void *arg)
{
	qcom_sdhci *sdhci=arg;
	mmc_request *request;
	uint32_t status;
	bool sdio_irq;
	(void)irq;
	if(!sdhci||!sdhci->base)return false;
	spinlock_lock(&sdhci->lock);
	status=qcom_read32(sdhci,SDHCI_INT_STATUS);
	if(!(status&SDHCI_INT_HANDLED_MASK)){
		spinlock_unlock(&sdhci->lock);
		return false;
	}
	qcom_write32(sdhci,SDHCI_INT_STATUS,status&SDHCI_INT_HANDLED_MASK);
	if(sdhci->cqe_initialized&&sdhci->cqe.enabled&&
	   (status&(SDHCI_INT_CQE|SDHCI_CQE_INT_ERR_MASK))){
		(void)qcom_sdhci_cqe_irq(sdhci,status);
		qcom_write32(sdhci,SDHCI_INT_STATUS,
			     SDHCI_INT_CQE|SDHCI_CQE_INT_ERR_MASK);
	}
	sdio_irq=sdhci->sdio_irq_enabled&&!!(status&SDHCI_INT_CARD_INT);
	request=sdhci->request;
	if(!request||sdhci->preparing||sdhci->finishing){
		spinlock_unlock(&sdhci->lock);
		if(sdio_irq)mmc_signal_sdio_irq(&sdhci->host);
		return true;
	}
	sdhci->status_sum|=status&SDHCI_INT_REQUEST_MASK;
	if(!sdhci->using_dma&&(status&(SDHCI_INT_SPACE_AVAIL|SDHCI_INT_DATA_AVAIL)))qcom_pio(sdhci);
	if(!sdhci->using_dma&&(status&SDHCI_INT_DATA_END))qcom_pio(sdhci);
	if(status&SDHCI_INT_RESPONSE)qcom_read_response(sdhci,request->cmd);
	if(sdhci->status_sum&SDHCI_INT_ERROR_MASK){
		qcom_finish_locked(sdhci,qcom_status_error(sdhci->status_sum));
	}else if(sdhci->status_sum&sdhci->done_mask){
		if(!request->data||sdhci->using_dma||sdhci->pio_position==sdhci->data_length){
			qcom_finish_locked(sdhci,0);
		}
	}
	spinlock_unlock(&sdhci->lock);
	if(sdio_irq)mmc_signal_sdio_irq(&sdhci->host);
	return true;
}

static void qcom_adma_write(qcom_sdhci *sdhci,unsigned index,dma_addr_t address,size_t length,bool end)
{
	uint8_t *raw=(uint8_t *)sdhci->adma+index*sdhci->descriptor_size;
	qcom_adma_desc *descriptor=(qcom_adma_desc *)raw;
	descriptor->command=BIT(0)|BIT(5)|(end?BIT(1):0);
	descriptor->length=length==QCOM_SDCC_ADMA_MAX?0:(uint16_t)length;
	descriptor->address_low=(uint32_t)address;
	if(sdhci->adma64)descriptor->address_high=(uint32_t)(address>>32);
}

static int qcom_prepare_adma(qcom_sdhci *sdhci)
{
	dma_addr_t address=sdhci->data_dma;
	size_t left=sdhci->data_length;
	unsigned count=0;
	if(address&3U)return EOVERFLOW;
	if(address>UINT64_MAX-(left-1U))return EOVERFLOW;
	if(!sdhci->adma64&&(address>UINT32_MAX||address+left-1U>UINT32_MAX||sdhci->adma_dma>UINT32_MAX))return EOVERFLOW;
	memzero(sdhci->adma,QCOM_SDCC_ADMA_DESCS*sizeof(*sdhci->adma));
	while(left){
		size_t length=MIN(left,(size_t)QCOM_SDCC_ADMA_MAX);
		size_t boundary=QCOM_SDCC_ADMA_BOUNDARY-((size_t)address&(QCOM_SDCC_ADMA_BOUNDARY-1U));
		if(length>boundary)length=boundary;
		if(count>=QCOM_SDCC_ADMA_DESCS)return E2BIG;
		qcom_adma_write(sdhci,count++,address,length,length==left);
		address+=length;
		left-=length;
	}
	sdhci->descriptor_count=count;
	dma_sync_single_for_device(sdhci->dev,sdhci->adma_dma,count*sdhci->descriptor_size,DMA_TO_DEVICE);
	qcom_write32(sdhci,SDHCI_ADMA_ADDRESS,(uint32_t)sdhci->adma_dma);
	if(sdhci->adma64)qcom_write32(sdhci,SDHCI_ADMA_ADDRESS_HI,(uint32_t)(sdhci->adma_dma>>32));
	return 0;
}

static void qcom_prepare_work(work_struct *work)
{
	qcom_sdhci *sdhci=container_of_work(work,qcom_sdhci,prepare_work);
	mmc_host *host=&sdhci->host;
	mmc_request *request;
	mmc_command *cmd;
	uint32_t interrupts=SDHCI_INT_ERROR_MASK|SDHCI_INT_RESPONSE;
	uint32_t combined;
	uint16_t transfer=0;
	uint16_t command;
	uintn_t flags;
	int r=0;
	qcom_worker_begin(sdhci);
	flags=spinlock_lock_irqsave(&sdhci->lock);
	request=sdhci->request;
	if(!request||!sdhci->preparing||!request->cmd){
		spinlock_unlock_irqrestore(&sdhci->lock,flags);
		qcom_worker_end(sdhci);
		return;
	}
	if(sdhci->cancel_request){
		qcom_finish_locked(sdhci,ETIMEDOUT);
		spinlock_unlock_irqrestore(&sdhci->lock,flags);
		qcom_worker_end(sdhci);
		return;
	}
	cmd=request->cmd;
	spinlock_unlock_irqrestore(&sdhci->lock,flags);
	cmd->error=0;
	if(request->data)request->data->error=0;
	if(request->stop)request->stop->error=0;
	if(request->data){
		mmc_data *data=request->data;
		if(
			!data->buf||!data->blocks||!data->blksz||data->blksz>host->max_blk_size||data->blocks>host->max_blk_count||data->blocks>0xffffU||
			!(data->flags&(MMC_DATA_READ|MMC_DATA_WRITE))||(data->flags&(MMC_DATA_READ|MMC_DATA_WRITE))==(MMC_DATA_READ|MMC_DATA_WRITE)||
			(uint64_t)data->blocks>SIZE_MAX/data->blksz
		){
			r=EINVAL;
			goto fail;
		}
		sdhci->data_length=data->blocks*data->blksz;
		if(sdhci->data_length>host->max_req_size){
			r=E2BIG;
			goto fail;
		}
		sdhci->writing=!!(data->flags&MMC_DATA_WRITE);
		if(sdhci->using_dma){
			sdhci->data_dma=dma_map_single(sdhci->dev,data->buf,sdhci->data_length,sdhci->writing?DMA_TO_DEVICE:DMA_FROM_DEVICE);
			if(sdhci->data_dma==UINT64_MAX)sdhci->using_dma=false;
			else{
				sdhci->mapped=true;
				r=qcom_prepare_adma(sdhci);
				if(r){
					dma_unmap_single(sdhci->dev,sdhci->data_dma,sdhci->data_length,sdhci->writing?DMA_TO_DEVICE:DMA_FROM_DEVICE);
					sdhci->mapped=false;
					if(r==EOVERFLOW)sdhci->using_dma=false;
					else goto fail;
				}
			}
		}
		qcom_write32(sdhci,SDHCI_BLOCK_SIZE,((uint32_t)data->blocks<<16)|((uint32_t)data->blksz&0xfffU));
		transfer=SDHCI_TRNS_BLK_CNT_EN;
		if(sdhci->using_dma)transfer|=SDHCI_TRNS_DMA;
		if(!sdhci->writing)transfer|=SDHCI_TRNS_READ;
		if(data->blocks>1)transfer|=SDHCI_TRNS_MULTI;
		if(request->stop&&data->blocks>1)transfer|=SDHCI_TRNS_AUTO_CMD12;
		sdhci->done_mask=SDHCI_INT_DATA_END;
		interrupts|=SDHCI_INT_DATA_END;
		if(!sdhci->using_dma)interrupts|=sdhci->writing?SDHCI_INT_SPACE_AVAIL:SDHCI_INT_DATA_AVAIL;
	}else if(cmd->flags&MMC_RSP_BUSY){
		sdhci->done_mask=SDHCI_INT_DATA_END;
		interrupts|=SDHCI_INT_DATA_END;
	}else sdhci->done_mask=SDHCI_INT_RESPONSE;
	command=qcom_command_value(cmd,request->data!=NULL);
	flags=spinlock_lock_irqsave(&sdhci->lock);
	if(sdhci->request!=request||!sdhci->preparing){
		spinlock_unlock_irqrestore(&sdhci->lock,flags);
		qcom_worker_end(sdhci);
		return;
	}
	if(sdhci->cancel_request){
		qcom_finish_locked(sdhci,ETIMEDOUT);
		spinlock_unlock_irqrestore(&sdhci->lock,flags);
		qcom_worker_end(sdhci);
		return;
	}
	sdhci->preparing=false;
	if(sdhci->sdio_irq_enabled)interrupts|=SDHCI_INT_CARD_INT;
	qcom_write32(sdhci,SDHCI_INT_ENABLE,interrupts);
	qcom_write32(sdhci,SDHCI_SIGNAL_ENABLE,interrupts);
	qcom_write32(sdhci,SDHCI_ARGUMENT,cmd->arg);
	combined=(uint32_t)transfer|((uint32_t)command<<16);
	qcom_write32(sdhci,SDHCI_TRANSFER_MODE,combined);
	spinlock_unlock_irqrestore(&sdhci->lock,flags);
	qcom_worker_end(sdhci);
	return;
	fail:
	flags=spinlock_lock_irqsave(&sdhci->lock);
	if(sdhci->request==request&&sdhci->preparing)qcom_finish_locked(sdhci,r);
	spinlock_unlock_irqrestore(&sdhci->lock,flags);
	qcom_worker_end(sdhci);
}

int qcom_sdhci_init_work(qcom_sdhci *sdhci)
{
	INIT_WORK(&sdhci->prepare_work,qcom_prepare_work);
	INIT_WORK(&sdhci->complete_work,qcom_complete_work);
	completion_init(&sdhci->worker_idle,"sdhci-msm-worker");
	sdhci->worker_running=false;
	sdhci->request_wq=alloc_ordered_workqueue(
		"sdhci-msm",WQ_HIGHPRI|WQ_FREEZE_LATE);
	return sdhci->request_wq?0:(errno?:ENOMEM);
}

int qcom_sdhci_request(mmc_host *host,mmc_request *request)
{
	qcom_sdhci *sdhci=container_of(host,qcom_sdhci,host);
	uint32_t state;
	uintn_t flags;
	if(!request||!request->cmd||request->cmd->opcode>63U||!sdhci->request_wq)return EINVAL;
	flags=spinlock_lock_irqsave(&sdhci->lock);
	state=qcom_read32(sdhci,SDHCI_PRESENT_STATE);
	if(sdhci->request||(state&(SDHCI_CMD_INHIBIT|(request->data?SDHCI_DATA_INHIBIT:0)))){
		spinlock_unlock_irqrestore(&sdhci->lock,flags);
		return EBUSY;
	}
	sdhci->request=request;
	sdhci->preparing=true;
	sdhci->finishing=false;
	sdhci->reset_pending=false;
	sdhci->cancel_request=false;
	sdhci->status_sum=0;
	sdhci->using_dma=sdhci->adma!=NULL;
	sdhci->mapped=false;
	sdhci->pio_position=0;
	sdhci->data_length=0;
	qcom_write32(sdhci,SDHCI_SIGNAL_ENABLE,sdhci->sdio_irq_enabled?SDHCI_INT_CARD_INT:0);
	qcom_write32(sdhci,SDHCI_INT_STATUS,SDHCI_INT_REQUEST_MASK);
	if(!queue_work(sdhci->request_wq,&sdhci->prepare_work)){
		sdhci->request=NULL,sdhci->preparing=false;
		spinlock_unlock_irqrestore(&sdhci->lock,flags);
		return EBUSY;
	}
	spinlock_unlock_irqrestore(&sdhci->lock,flags);
	return 0;
}

static int qcom_sdhci_cancel_request(mmc_host *host,mmc_request *request)
{
	qcom_sdhci *sdhci=container_of(host,qcom_sdhci,host);
	uintn_t flags;
	if(!sdhci||!request)return EINVAL;
	flags=spinlock_lock_irqsave(&sdhci->lock);
	if(sdhci->request!=request){
		spinlock_unlock_irqrestore(&sdhci->lock,flags);
		return ENOENT;
	}
	if(sdhci->preparing)sdhci->cancel_request=true;
	else if(!sdhci->finishing)qcom_finish_locked(sdhci,ETIMEDOUT);
	spinlock_unlock_irqrestore(&sdhci->lock,flags);
	return 0;
}

int qcom_sdhci_card_busy(mmc_host *host)
{
	qcom_sdhci *sdhci=container_of(host,qcom_sdhci,host);
	return !(qcom_read32(sdhci,SDHCI_PRESENT_STATE)&SDHCI_DATA_0_LVL_MASK);
}

int qcom_sdhci_enable_sdio_irq(mmc_host *host,bool enable)
{
	qcom_sdhci *sdhci=container_of(host,qcom_sdhci,host);
	uint32_t interrupt_enable;
	uint32_t signal_enable;
	uintn_t flags=spinlock_lock_irqsave(&sdhci->lock);
	interrupt_enable=qcom_read32(sdhci,SDHCI_INT_ENABLE);
	signal_enable=qcom_read32(sdhci,SDHCI_SIGNAL_ENABLE);
	if(enable){
		interrupt_enable|=SDHCI_INT_CARD_INT;
		signal_enable|=SDHCI_INT_CARD_INT;
	}else{
		interrupt_enable&=~SDHCI_INT_CARD_INT;
		signal_enable&=~SDHCI_INT_CARD_INT;
	}
	sdhci->sdio_irq_enabled=enable;
	qcom_write32(sdhci,SDHCI_INT_ENABLE,interrupt_enable);
	qcom_write32(sdhci,SDHCI_SIGNAL_ENABLE,signal_enable);
	spinlock_unlock_irqrestore(&sdhci->lock,flags);
	return 0;
}

const mmc_host_ops qcom_sdhci_mmc_ops={
	.request=qcom_sdhci_request,
	.cancel_request=qcom_sdhci_cancel_request,
	.set_ios=qcom_sdhci_set_ios,
	.get_cd=qcom_sdhci_get_cd,
	.get_ro=qcom_sdhci_get_ro,
	.card_busy=qcom_sdhci_card_busy,
	.enable_sdio_irq=qcom_sdhci_enable_sdio_irq,
	.set_signal_voltage=qcom_sdhci_set_signal_voltage,
	.set_timing=qcom_sdhci_set_timing,
	.execute_tuning=qcom_sdhci_execute_tuning,
	.crypto_prepare=qcom_sdhci_crypto_prepare,
	.crypto_finish=qcom_sdhci_crypto_finish,
	.crypto_profile=qcom_sdhci_crypto_profile,
};

int qcom_sdhci_setup_adma(qcom_sdhci *sdhci)
{
	uint8_t control;
	if(!(sdhci->caps&SDHCI_CAN_DO_ADMA2))return 0;
	sdhci->adma64=qcom_sdhci_use_adma64(sdhci);
	sdhci->descriptor_size=sdhci->adma64?12U:8U;
	sdhci->adma=dma_alloc_coherent(sdhci->dev,QCOM_SDCC_ADMA_DESCS*sizeof(*sdhci->adma),&sdhci->adma_dma);
	if(!sdhci->adma){
		errno=0;
		return 0;
	}
	control=qcom_read8(sdhci,SDHCI_HOST_CONTROL);
	control&=~(BIT(3)|BIT(4));
	control|=sdhci->adma64?SDHCI_CTRL_ADMA64:SDHCI_CTRL_ADMA32;
	qcom_write8(sdhci,SDHCI_HOST_CONTROL,control);
	return 0;
}

bool qcom_sdhci_use_adma64(const qcom_sdhci *sdhci)
{
	if(!sdhci||!sdhci->variant||sdhci->variant->broken_64bit_dma)return false;
	return !!(sdhci->caps&SDHCI_CAN_64BIT);
}
