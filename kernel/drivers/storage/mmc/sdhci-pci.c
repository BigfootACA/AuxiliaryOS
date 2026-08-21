/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Generic PCI SDHCI host, based on Linux drivers/mmc/host/sdhci-pci-core.c.
 *
 * The generic path deliberately uses the standard PIO interface.  Vendor
 * quirks and ADMA are left to dedicated variants; this keeps the QEMU
 * sdhci-pci device on the well-defined SDHCI register contract.
 */

#define TAG "sdhci-pci"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/irq.h>
#include<kernel/core/driver.h>
#include<kernel/core/initdata.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/spinlock.h>
#include<kernel/mm/mmio.h>
#include<kernel/pci/pci.h>
#include<kernel/storage/mmc.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>
#include<platform.h>

#define SDHCI_PCI_CLASS                 0x080500U
#define SDHCI_PCI_CLASS_MASK            0xffff00U
#define SDHCI_PCI_BAR                   0U
#define SDHCI_PCI_MIN_REGS              0x100U
#define SDHCI_PCI_DEFAULT_CLOCK         50000000U
#define SDHCI_PCI_MIN_CLOCK             400000U
#define SDHCI_PCI_MAX_REQUEST           (128U*1024U)
#define SDHCI_PCI_TIMEOUT_MS            4000U

#define SDHCI_BLOCK_SIZE                0x04U
#define SDHCI_BLOCK_COUNT               0x06U
#define SDHCI_ARGUMENT                  0x08U
#define SDHCI_TRANSFER_MODE             0x0cU
#define SDHCI_COMMAND                   0x0eU
#define SDHCI_RESPONSE                  0x10U
#define SDHCI_BUFFER                    0x20U
#define SDHCI_PRESENT_STATE             0x24U
#define SDHCI_HOST_CONTROL              0x28U
#define SDHCI_POWER_CONTROL             0x29U
#define SDHCI_CLOCK_CONTROL             0x2cU
#define SDHCI_TIMEOUT_CONTROL           0x2eU
#define SDHCI_SOFTWARE_RESET            0x2fU
#define SDHCI_INT_STATUS                0x30U
#define SDHCI_INT_ENABLE                0x34U
#define SDHCI_SIGNAL_ENABLE             0x38U
#define SDHCI_CAPABILITIES              0x40U
#define SDHCI_HOST_VERSION              0xfeU

#define SDHCI_CMD_INHIBIT               BIT(0)
#define SDHCI_DATA_INHIBIT              BIT(1)
#define SDHCI_SPACE_AVAILABLE           BIT(10)
#define SDHCI_DATA_AVAILABLE            BIT(11)
#define SDHCI_CARD_PRESENT              BIT(16)
#define SDHCI_WRITE_PROTECT             BIT(19)

#define SDHCI_CTRL_4BITBUS              BIT(1)
#define SDHCI_CTRL_8BITBUS              BIT(5)
#define SDHCI_POWER_ON                  BIT(0)
#define SDHCI_POWER_330                 0x0eU

#define SDHCI_CLOCK_INT_EN              BIT(0)
#define SDHCI_CLOCK_INT_STABLE          BIT(1)
#define SDHCI_CLOCK_CARD_EN             BIT(2)
#define SDHCI_RESET_ALL                 BIT(0)
#define SDHCI_RESET_CMD                 BIT(1)
#define SDHCI_RESET_DATA                BIT(2)

#define SDHCI_TRNS_DMA                 BIT(0)
#define SDHCI_TRNS_BLK_CNT_EN          BIT(1)
#define SDHCI_TRNS_AUTO_CMD12          BIT(2)
#define SDHCI_TRNS_READ                BIT(4)
#define SDHCI_TRNS_MULTI               BIT(5)

#define SDHCI_CMD_RESP_NONE             0U
#define SDHCI_CMD_RESP_LONG             1U
#define SDHCI_CMD_RESP_SHORT            2U
#define SDHCI_CMD_RESP_BUSY             3U
#define SDHCI_CMD_CRC                   BIT(3)
#define SDHCI_CMD_INDEX                 BIT(4)
#define SDHCI_CMD_DATA                  BIT(5)

#define SDHCI_INT_RESPONSE              BIT(0)
#define SDHCI_INT_DATA_END              BIT(1)
#define SDHCI_INT_SPACE_AVAIL           BIT(4)
#define SDHCI_INT_DATA_AVAIL            BIT(5)
#define SDHCI_INT_CARD_INSERT           BIT(6)
#define SDHCI_INT_CARD_REMOVE           BIT(7)
#define SDHCI_INT_CARD_INT              BIT(8)
#define SDHCI_INT_TIMEOUT               BIT(16)
#define SDHCI_INT_CRC                   BIT(17)
#define SDHCI_INT_END_BIT               BIT(18)
#define SDHCI_INT_INDEX                 BIT(19)
#define SDHCI_INT_DATA_TIMEOUT          BIT(20)
#define SDHCI_INT_DATA_CRC              BIT(21)
#define SDHCI_INT_DATA_END_BIT          BIT(22)
#define SDHCI_INT_BUS_POWER             BIT(23)
#define SDHCI_INT_AUTO_CMD_ERR          BIT(24)
#define SDHCI_INT_ADMA_ERROR            BIT(25)
#define SDHCI_INT_ERROR_MASK            0xffff8000U
#define SDHCI_INT_REQUEST_MASK          (SDHCI_INT_RESPONSE|SDHCI_INT_DATA_END|\
	SDHCI_INT_SPACE_AVAIL|SDHCI_INT_DATA_AVAIL|SDHCI_INT_ERROR_MASK)
#define SDHCI_INT_CARD_DETECT_MASK      (SDHCI_INT_CARD_INSERT|SDHCI_INT_CARD_REMOVE)
#define SDHCI_INT_CARD_MASK             (SDHCI_INT_CARD_DETECT_MASK|SDHCI_INT_CARD_INT)
#define SDHCI_INT_HANDLED_MASK          (SDHCI_INT_REQUEST_MASK|SDHCI_INT_CARD_MASK)

#define SDHCI_CAP_8BIT                  BIT(18)
#define SDHCI_CAP_ADMA2                 BIT(19)
#define SDHCI_CAP_VDD_330               BIT(24)
#define SDHCI_CAP_VDD_300               BIT(25)
#define SDHCI_CAP_VDD_180               BIT(26)
#define SDHCI_CAP_64BIT                 BIT(28)

typedef struct sdhci_pci_host sdhci_pci_host;

struct sdhci_pci_host{
	pci_dev*pdev;
	uint8_t*base;
	size_t mmio_size;
	mmc_host host;
	spinlock lock;
	mmc_request*request;
	size_t data_length;
	size_t pio_position;
	uint32_t status_sum;
	uint32_t clock_hz;
	uint8_t spec_version;
	unsigned irq;
	bool irq_registered;
	bool vectors_allocated;
	bool writing;
	bool sdio_irq_enabled;
};

static inline uint8_t sdhci_read8(sdhci_pci_host*host,unsigned offset){
	return mmio_read8(host->base+offset);
}

static inline uint16_t sdhci_read16(sdhci_pci_host*host,unsigned offset){
	return mmio_read16(host->base+offset);
}

static inline uint32_t sdhci_read32(sdhci_pci_host*host,unsigned offset){
	return mmio_read32(host->base+offset);
}

static inline void sdhci_write8(sdhci_pci_host*host,unsigned offset,uint8_t value){
	mmio_write8(host->base+offset,value);
}

static inline void sdhci_write16(sdhci_pci_host*host,unsigned offset,uint16_t value){
	mmio_write16(host->base+offset,value);
}

static inline void sdhci_write32(sdhci_pci_host*host,unsigned offset,uint32_t value){
	mmio_write32(host->base+offset,value);
}

static uint32_t sdhci_card_detect_mask(sdhci_pci_host*host){
	return sdhci_read32(host,SDHCI_PRESENT_STATE)&SDHCI_CARD_PRESENT?
		SDHCI_INT_CARD_REMOVE:SDHCI_INT_CARD_INSERT;
}

static void sdhci_update_card_detection_locked(sdhci_pci_host*host){
	uint32_t interrupt_enable=sdhci_read32(host,SDHCI_INT_ENABLE);
	uint32_t signal_enable=sdhci_read32(host,SDHCI_SIGNAL_ENABLE);
	uint32_t mask=sdhci_card_detect_mask(host);
	interrupt_enable=(interrupt_enable&~SDHCI_INT_CARD_DETECT_MASK)|mask;
	signal_enable=(signal_enable&~SDHCI_INT_CARD_DETECT_MASK)|mask;
	sdhci_write32(host,SDHCI_INT_ENABLE,interrupt_enable);
	sdhci_write32(host,SDHCI_SIGNAL_ENABLE,signal_enable);
}

static int sdhci_wait_reset(sdhci_pci_host*host,uint8_t mask){
	uint64_t deadline=timer_is_initialized()?
		timer_read_milliseconds()+SDHCI_PCI_TIMEOUT_MS:0;
	unsigned spins=1000000U;
	sdhci_write8(host,SDHCI_SOFTWARE_RESET,mask);
	while(sdhci_read8(host,SDHCI_SOFTWARE_RESET)&mask){
		if((deadline&&timer_read_milliseconds()>=deadline)||(!deadline&&!spins--))return ETIMEDOUT;
		cpu_relax();
	}
	return 0;
}

static int sdhci_status_error(uint32_t status){
	if(status&(SDHCI_INT_TIMEOUT|SDHCI_INT_DATA_TIMEOUT))return ETIMEDOUT;
	if(status&(SDHCI_INT_CRC|SDHCI_INT_END_BIT|SDHCI_INT_INDEX|SDHCI_INT_DATA_CRC|SDHCI_INT_DATA_END_BIT))return EILSEQ;
	return EIO;
}

static uint16_t sdhci_command_value(const mmc_command*command,bool data){
	uint16_t value=(uint16_t)((command->opcode&0x3fU)<<8U);
	if(!(command->flags&MMC_RSP_PRESENT))value|=SDHCI_CMD_RESP_NONE;
	else if(command->flags&MMC_RSP_136)value|=SDHCI_CMD_RESP_LONG;
	else if(command->flags&MMC_RSP_BUSY)value|=SDHCI_CMD_RESP_BUSY;
	else value|=SDHCI_CMD_RESP_SHORT;
	if(command->flags&MMC_RSP_CRC)value|=SDHCI_CMD_CRC;
	if(command->flags&MMC_RSP_OPCODE)value|=SDHCI_CMD_INDEX;
	if(data)value|=SDHCI_CMD_DATA;
	return value;
}

static void sdhci_read_response(sdhci_pci_host*host,mmc_command*command){
	if(!(command->flags&MMC_RSP_PRESENT))return;
	if(command->flags&MMC_RSP_136){
		uint32_t r0=sdhci_read32(host,SDHCI_RESPONSE+0U);
		uint32_t r1=sdhci_read32(host,SDHCI_RESPONSE+4U);
		uint32_t r2=sdhci_read32(host,SDHCI_RESPONSE+8U);
		uint32_t r3=sdhci_read32(host,SDHCI_RESPONSE+12U);
		command->resp[0]=(r3<<8U)|(r2>>24U);
		command->resp[1]=(r2<<8U)|(r1>>24U);
		command->resp[2]=(r1<<8U)|(r0>>24U);
		command->resp[3]=r0<<8U;
	}else command->resp[0]=sdhci_read32(host,SDHCI_RESPONSE);
}

static void sdhci_pio(sdhci_pci_host*host){
	mmc_request*request=host->request;
	mmc_data*data=request?request->data:NULL;
	uint8_t*buffer;
	if(!data||!data->buf||host->pio_position>=host->data_length)return;
	buffer=data->buf;
	while(host->pio_position<host->data_length){
		uint32_t state=sdhci_read32(host,SDHCI_PRESENT_STATE);
		uint32_t word=0;
		size_t left=host->data_length-host->pio_position;
		unsigned bytes=(unsigned)MIN(left,(size_t)4U);
		if(host->writing){
			if(!(state&SDHCI_SPACE_AVAILABLE))break;
			for(unsigned i=0;i<bytes;i++)word|=(uint32_t)buffer[host->pio_position+i]<<(i*8U);
			sdhci_write32(host,SDHCI_BUFFER,word);
		}else{
			if(!(state&SDHCI_DATA_AVAILABLE))break;
			word=sdhci_read32(host,SDHCI_BUFFER);
			for(unsigned i=0;i<bytes;i++)buffer[host->pio_position+i]=(uint8_t)(word>>(i*8U));
		}
		host->pio_position+=bytes;
	}
}

static void sdhci_complete_locked(sdhci_pci_host*host,int error,mmc_request**completed){
	mmc_request*request=host->request;
	if(!request)return;
	if(error){
		request->cmd->error=error;
		if(request->data)request->data->error=error;
		if(request->stop)request->stop->error=error;
		(void)sdhci_wait_reset(host,SDHCI_RESET_CMD|SDHCI_RESET_DATA);
	}else sdhci_read_response(host,request->cmd);
	host->request=NULL;
	host->data_length=0;
	host->pio_position=0;
	host->status_sum=0;
	*completed=request;
}

static bool sdhci_pci_irq(unsigned irq,void*argument){
	sdhci_pci_host*host=argument;
	mmc_request*completed=NULL;
	void(*done)(mmc_request*request)=NULL;
	uint32_t status;
	uint32_t required;
	bool sdio=false;
	(void)irq;
	if(unlikely(!host||!host->base))return false;
	spinlock_lock(&host->lock);
	status=sdhci_read32(host,SDHCI_INT_STATUS);
	if(!(status&SDHCI_INT_HANDLED_MASK)){
		spinlock_unlock(&host->lock);
		return false;
	}
	if(status&SDHCI_INT_CARD_DETECT_MASK)sdhci_update_card_detection_locked(host);
	sdhci_write32(host,SDHCI_INT_STATUS,status&SDHCI_INT_HANDLED_MASK);
	if(host->sdio_irq_enabled&&(status&SDHCI_INT_CARD_INT))sdio=true;
	if(host->request){
		host->status_sum|=status&SDHCI_INT_REQUEST_MASK;
		if(host->request->data)sdhci_pio(host);
		required=SDHCI_INT_RESPONSE;
		if(host->request->data||(host->request->cmd->flags&MMC_RSP_BUSY))required|=SDHCI_INT_DATA_END;
		if(host->status_sum&SDHCI_INT_ERROR_MASK)
			sdhci_complete_locked(host,sdhci_status_error(host->status_sum),&completed);
		else if((host->status_sum&required)==required&&
			(!host->request->data||host->pio_position==host->data_length))
			sdhci_complete_locked(host,0,&completed);
	}
	if(completed)done=completed->done;
	spinlock_unlock(&host->lock);
	if(sdio)mmc_signal_sdio_irq(&host->host);
	if(done)done(completed);
	return true;
}

static int sdhci_pci_request(mmc_host*mmc,mmc_request*request){
	sdhci_pci_host*host=container_of(mmc,sdhci_pci_host,host);
	mmc_command*command;
	uint32_t state;
	uint16_t transfer=0;
	uint16_t command_value;
	uint32_t interrupts=SDHCI_INT_ERROR_MASK|SDHCI_INT_RESPONSE;
	uintn_t flags;
	size_t length=0;
	if(unlikely(!host||!request||!(command=request->cmd)||command->opcode>63U))RET(EINVAL);
	if(request->data){
		if(!request->data->buf||!request->data->blocks||!request->data->blksz||
			request->data->blksz>host->host.max_blk_size||request->data->blocks>host->host.max_blk_count||
			request->data->blocks>UINT16_MAX||request->data->blocks>SIZE_MAX/request->data->blksz)RET(EINVAL);
		length=request->data->blocks*request->data->blksz;
		if(length>host->host.max_req_size)RET(E2BIG);
	}
	flags=spinlock_lock_irqsave(&host->lock);
	if(host->request){
		spinlock_unlock_irqrestore(&host->lock,flags);
		RET(EBUSY);
	}
	state=sdhci_read32(host,SDHCI_PRESENT_STATE);
	if(state&(SDHCI_CMD_INHIBIT|(request->data?SDHCI_DATA_INHIBIT:0))){
		spinlock_unlock_irqrestore(&host->lock,flags);
		RET(EBUSY);
	}
	host->request=request;
	host->data_length=length;
	host->pio_position=0;
	host->status_sum=0;
	host->writing=request->data&&!!(request->data->flags&MMC_DATA_WRITE);
	command->error=0;
	if(request->data)request->data->error=0;
	if(request->stop)request->stop->error=0;
	sdhci_write32(host,SDHCI_INT_STATUS,UINT32_MAX);
	if(request->data){
		sdhci_write16(host,SDHCI_BLOCK_SIZE,(uint16_t)(request->data->blksz&0x0fffU));
		sdhci_write16(host,SDHCI_BLOCK_COUNT,(uint16_t)request->data->blocks);
		sdhci_write8(host,SDHCI_TIMEOUT_CONTROL,0x0eU);
		transfer=SDHCI_TRNS_BLK_CNT_EN;
		if(!host->writing)transfer|=SDHCI_TRNS_READ;
		if(request->data->blocks>1)transfer|=SDHCI_TRNS_MULTI;
		if(request->stop&&request->data->blocks>1)transfer|=SDHCI_TRNS_AUTO_CMD12;
		interrupts|=SDHCI_INT_DATA_END|(
			host->writing?SDHCI_INT_SPACE_AVAIL:SDHCI_INT_DATA_AVAIL);
	}else if(command->flags&MMC_RSP_BUSY){
		interrupts|=SDHCI_INT_DATA_END;
	}
	interrupts|=sdhci_card_detect_mask(host);
	if(host->sdio_irq_enabled)interrupts|=SDHCI_INT_CARD_INT;
	command_value=sdhci_command_value(command,request->data!=NULL);
	sdhci_write32(host,SDHCI_INT_ENABLE,interrupts);
	sdhci_write32(host,SDHCI_SIGNAL_ENABLE,interrupts);
	sdhci_write32(host,SDHCI_ARGUMENT,command->arg);
	sdhci_write16(host,SDHCI_TRANSFER_MODE,transfer);
	sdhci_write16(host,SDHCI_COMMAND,command_value);
	spinlock_unlock_irqrestore(&host->lock,flags);
	return 0;
}

static int sdhci_pci_set_clock(sdhci_pci_host*host,unsigned clock){
	uint16_t control;
	unsigned divisor=1;
	unsigned encoded;
	unsigned spins=1000000U;
	uint64_t deadline;
	if(!clock){
		sdhci_write16(host,SDHCI_CLOCK_CONTROL,0);
		return 0;
	}
	if(host->spec_version>=2U){
		if(host->clock_hz>clock){
			divisor=2U;
			while(divisor<2046U&&host->clock_hz/divisor>clock)divisor+=2U;
		}
		encoded=divisor>>1U;
		control=(uint16_t)(((encoded&0xffU)<<8U)|
			(((encoded>>8U)&0x03U)<<6U)|SDHCI_CLOCK_INT_EN);
	}else{
		while(divisor<256U&&host->clock_hz/divisor>clock)divisor<<=1U;
		encoded=divisor>>1U;
		control=(uint16_t)((encoded&0xffU)<<8U)|SDHCI_CLOCK_INT_EN;
	}
	sdhci_write16(host,SDHCI_CLOCK_CONTROL,0);
	sdhci_write16(host,SDHCI_CLOCK_CONTROL,control);
	deadline=timer_is_initialized()?
		timer_read_milliseconds()+SDHCI_PCI_TIMEOUT_MS:0;
	while(!(sdhci_read16(host,SDHCI_CLOCK_CONTROL)&SDHCI_CLOCK_INT_STABLE)){
		if((deadline&&timer_read_milliseconds()>=deadline)||(!deadline&&!spins--))return ETIMEDOUT;
		cpu_relax();
	}
	sdhci_write16(host,SDHCI_CLOCK_CONTROL,control|SDHCI_CLOCK_CARD_EN);
	return 0;
}

static int sdhci_pci_set_ios(mmc_host*mmc,unsigned clock,unsigned width,bool power){
	sdhci_pci_host*host=container_of(mmc,sdhci_pci_host,host);
	uint8_t control;
	int r;
	if(!power){
		sdhci_write8(host,SDHCI_POWER_CONTROL,0);
		return sdhci_pci_set_clock(host,0);
	}
	control=sdhci_read8(host,SDHCI_HOST_CONTROL)&(uint8_t)~(SDHCI_CTRL_4BITBUS|SDHCI_CTRL_8BITBUS);
	if(width==8&&host->host.bus_width>=8)control|=SDHCI_CTRL_8BITBUS;
	else if(width>=4)control|=SDHCI_CTRL_4BITBUS;
	sdhci_write8(host,SDHCI_HOST_CONTROL,control);
	sdhci_write8(host,SDHCI_POWER_CONTROL,SDHCI_POWER_ON|SDHCI_POWER_330);
	if((r=sdhci_pci_set_clock(host,clock)))return r;
	return 0;
}

static int sdhci_pci_get_cd(mmc_host*mmc){
	sdhci_pci_host*host=container_of(mmc,sdhci_pci_host,host);
	return !!(sdhci_read32(host,SDHCI_PRESENT_STATE)&SDHCI_CARD_PRESENT);
}

static int sdhci_pci_get_ro(mmc_host*mmc){
	sdhci_pci_host*host=container_of(mmc,sdhci_pci_host,host);
	return !(sdhci_read32(host,SDHCI_PRESENT_STATE)&SDHCI_WRITE_PROTECT);
}

static int sdhci_pci_enable_sdio_irq(mmc_host*mmc,bool enable){
	sdhci_pci_host*host=container_of(mmc,sdhci_pci_host,host);
	uint32_t interrupt_enable;
	uint32_t signal_enable;
	uintn_t flags=spinlock_lock_irqsave(&host->lock);
	interrupt_enable=sdhci_read32(host,SDHCI_INT_ENABLE);
	signal_enable=sdhci_read32(host,SDHCI_SIGNAL_ENABLE);
	if(enable){
		interrupt_enable|=SDHCI_INT_CARD_INT;
		signal_enable|=SDHCI_INT_CARD_INT;
	}else{
		interrupt_enable&=~SDHCI_INT_CARD_INT;
		signal_enable&=~SDHCI_INT_CARD_INT;
	}
	host->sdio_irq_enabled=enable;
	sdhci_write32(host,SDHCI_INT_ENABLE,interrupt_enable);
	sdhci_write32(host,SDHCI_SIGNAL_ENABLE,signal_enable);
	spinlock_unlock_irqrestore(&host->lock,flags);
	return 0;
}

static const mmc_host_ops sdhci_pci_ops={
	.request=sdhci_pci_request,
	.set_ios=sdhci_pci_set_ios,
	.get_cd=sdhci_pci_get_cd,
	.get_ro=sdhci_pci_get_ro,
	.enable_sdio_irq=sdhci_pci_enable_sdio_irq,
};

static int sdhci_pci_probe(pci_dev*pdev,const struct pci_device_id*id){
	sdhci_pci_host*host;
	uint32_t capabilities;
	uint32_t card_detection;
	uint16_t version;
	unsigned max_block_size;
	int count,r;
	(void)id;
	if(unlikely(!pdev||!(pdev->resource[SDHCI_PCI_BAR].flags&PCI_RESOURCE_MEM)||
		pci_resource_len(pdev,SDHCI_PCI_BAR)<SDHCI_PCI_MIN_REGS))RET(ENODEV);
	if(unlikely(!irq_is_ready()))RET(EPROBE_DEFER);
	if(unlikely(!(host=zalloc(sizeof(*host)))))RET(ENOMEM);
	host->pdev=pdev,host->mmio_size=pci_resource_len(pdev,SDHCI_PCI_BAR);
	if((r=pci_enable_device(pdev))!=0)goto fail;
	if(!(host->base=pci_iomap(pdev,SDHCI_PCI_BAR))){r=EFAULT;goto disable;}
	version=sdhci_read16(host,SDHCI_HOST_VERSION);
	if(version==UINT16_MAX){r=ENODEV;goto disable;}
	host->spec_version=(uint8_t)(version&0xffU);
	capabilities=sdhci_read32(host,SDHCI_CAPABILITIES);
	host->clock_hz=((capabilities>>8U)&0xffU)*1000000U;
	if(!host->clock_hz)host->clock_hz=SDHCI_PCI_DEFAULT_CLOCK;
	max_block_size=512U<<((capabilities>>16U)&3U);
	if(max_block_size>2048U)max_block_size=2048U;
	if((r=sdhci_wait_reset(host,SDHCI_RESET_ALL))!=0)goto disable;
	sdhci_write32(host,SDHCI_INT_STATUS,UINT32_MAX);
	spinlock_init(&host->lock);
	count=pci_alloc_irq_vectors(pdev,1,1,PCI_IRQ_MSIX|PCI_IRQ_MSI|PCI_IRQ_LEGACY);
	if(count!=1){r=count<0?-count:ENOSPC;goto disable;}
	host->vectors_allocated=true;
	r=pci_irq_vector(pdev,0);
	if(r<0){r=-r;goto vectors;}
	host->irq=(unsigned)r;
	if((r=irq_register(host->irq,sdhci_pci_irq,host,"sdhci-pci"))!=0)goto vectors;
	host->irq_registered=true;
	host->host=(mmc_host){
		.name=pdev->name,
		.dev=pci_dma_device(pdev),
		.ops=&sdhci_pci_ops,
		.f_min=SDHCI_PCI_MIN_CLOCK,
		.f_max=host->clock_hz,
		.max_req_size=SDHCI_PCI_MAX_REQUEST,
		.max_blk_size=max_block_size,
		.max_blk_count=UINT16_MAX,
		.bus_width=capabilities&SDHCI_CAP_8BIT?8U:4U,
	};
	irq_enable(host->irq);
	card_detection=sdhci_card_detect_mask(host);
	sdhci_write32(host,SDHCI_INT_ENABLE,card_detection);
	sdhci_write32(host,SDHCI_SIGNAL_ENABLE,card_detection);
	if((r=mmc_add_host(&host->host))!=0)goto irq;
	pci_set_drvdata(pdev,host);
	dev_info(host->host.dev,"Generic PCI SDHCI v%u.%u at BAR%u, %u Hz, IRQ %u, PIO",
		(version>>8U)&0xffU,version&0xffU,SDHCI_PCI_BAR,host->clock_hz,host->irq);
	return 0;
irq:
	sdhci_write32(host,SDHCI_SIGNAL_ENABLE,0);
	sdhci_write32(host,SDHCI_INT_ENABLE,0);
	irq_disable(host->irq);
	(void)irq_unregister_handler(host->irq,sdhci_pci_irq,host);
	host->irq_registered=false;
vectors:
	if(host->vectors_allocated)pci_free_irq_vectors(pdev);
disable:
	pci_disable_device(pdev);
fail:
	free(host);
	return r;
}

static int sdhci_pci_quiesce(pci_dev*pdev){
	sdhci_pci_host*host=pci_get_drvdata(pdev);
	int r;
	if(!host)return 0;
	if(host->host.registered&&(r=mmc_remove_host(&host->host))!=0)return r;
	if(host->irq_registered){
		sdhci_write32(host,SDHCI_SIGNAL_ENABLE,0);
		sdhci_write32(host,SDHCI_INT_ENABLE,0);
		irq_disable(host->irq);
		if((r=irq_unregister_handler(host->irq,sdhci_pci_irq,host))!=0&&r!=ENOENT)return r;
		host->irq_registered=false;
	}
	return 0;
}

static void sdhci_pci_remove(pci_dev*pdev){
	sdhci_pci_host*host=pci_get_drvdata(pdev);
	int r;
	if(!host)return;
	if((r=sdhci_pci_quiesce(pdev))!=0){
		log_warn("%s: removal failed, retaining host: %s",pdev->name,strerror(r));
		return;
	}
	if(host->vectors_allocated)pci_free_irq_vectors(pdev);
	pci_set_drvdata(pdev,NULL);
	pci_disable_device(pdev);
	free(host);
}

static const struct pci_device_id sdhci_pci_ids[]={
	{
		.vendor=PCI_ANY_ID,
		.device=PCI_ANY_ID,
		.subvendor=PCI_ANY_ID,
		.subdevice=PCI_ANY_ID,
		.class=SDHCI_PCI_CLASS,
		.class_mask=SDHCI_PCI_CLASS_MASK,
	},
	{},
};

static pci_driver sdhci_pci_driver={
	.name="sdhci-pci",
	.id_table=sdhci_pci_ids,
	.probe=sdhci_pci_probe,
	.quiesce=sdhci_pci_quiesce,
	.remove=sdhci_pci_remove,
};

REGISTER_PCI_DRIVER(sdhci_pci_driver);
