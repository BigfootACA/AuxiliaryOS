/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Synopsys DesignWare Cores Mobile Storage Host Controller host operations. */

#include "dwcmshc.h"

#include <limits.h>
#include <kernel/task/task.h>

#define SDHCI_BLOCK_SIZE 0x04U
#define SDHCI_ARGUMENT 0x08U
#define SDHCI_TRANSFER_MODE 0x0cU
#define SDHCI_RESPONSE 0x10U
#define SDHCI_BUFFER 0x20U
#define SDHCI_PRESENT_STATE 0x24U
#define SDHCI_HOST_CONTROL 0x28U
#define SDHCI_CLOCK_CONTROL 0x2cU
#define SDHCI_INT_STATUS 0x30U
#define SDHCI_INT_ENABLE 0x34U
#define SDHCI_SIGNAL_ENABLE 0x38U
#define SDHCI_HOST_CONTROL2 0x3eU
#define SDHCI_ADMA_ADDRESS 0x58U
#define SDHCI_ADMA_ADDRESS_HI 0x5cU

#define SDHCI_CMD_INHIBIT BIT(0)
#define SDHCI_DATA_INHIBIT BIT(1)
#define SDHCI_SPACE_AVAILABLE BIT(10)
#define SDHCI_DATA_AVAILABLE BIT(11)
#define SDHCI_CARD_PRESENT BIT(16)
#define SDHCI_WRITE_PROTECT BIT(19)
#define SDHCI_CTRL_4BITBUS BIT(1)
#define SDHCI_CTRL_8BITBUS BIT(5)
#define SDHCI_RESET_CMD BIT(1)
#define SDHCI_RESET_DATA BIT(2)
#define SDHCI_TRNS_DMA BIT(0)
#define SDHCI_TRNS_BLK_CNT_EN BIT(1)
#define SDHCI_TRNS_AUTO_CMD12 BIT(2)
#define SDHCI_TRNS_READ BIT(4)
#define SDHCI_TRNS_MULTI BIT(5)
#define SDHCI_CMD_CRC BIT(3)
#define SDHCI_CMD_INDEX BIT(4)
#define SDHCI_CMD_DATA BIT(5)
#define SDHCI_CMD_RESP_NONE 0U
#define SDHCI_CMD_RESP_LONG 1U
#define SDHCI_CMD_RESP_SHORT 2U
#define SDHCI_CMD_RESP_BUSY 3U
#define SDHCI_INT_RESPONSE BIT(0)
#define SDHCI_INT_DATA_END BIT(1)
#define SDHCI_INT_DMA_END BIT(3)
#define SDHCI_INT_SPACE_AVAIL BIT(4)
#define SDHCI_INT_DATA_AVAIL BIT(5)
#define SDHCI_INT_CARD_INT BIT(8)
#define SDHCI_INT_TIMEOUT BIT(16)
#define SDHCI_INT_CRC BIT(17)
#define SDHCI_INT_END_BIT BIT(18)
#define SDHCI_INT_INDEX BIT(19)
#define SDHCI_INT_DATA_TIMEOUT BIT(20)
#define SDHCI_INT_DATA_CRC BIT(21)
#define SDHCI_INT_DATA_END_BIT BIT(22)
#define SDHCI_INT_BUS_POWER BIT(23)
#define SDHCI_INT_AUTO_CMD_ERR BIT(24)
#define SDHCI_INT_ADMA_ERROR BIT(25)
#define SDHCI_INT_ERROR_MASK 0xffff8000U
#define SDHCI_INT_REQUEST_MASK (SDHCI_INT_RESPONSE|SDHCI_INT_DATA_END|SDHCI_INT_DMA_END|SDHCI_INT_SPACE_AVAIL|SDHCI_INT_DATA_AVAIL|SDHCI_INT_ERROR_MASK)
#define SDHCI_CTRL_VDD_180 BIT(3)

#define DWCMSHC_HOST_CTRL3 0x08U
#define DWCMSHC_EMMC_ATCTRL 0x40U
#define DWCMSHC_DLL_CTRL 0x800U
#define DWCMSHC_DLL_RXCLK 0x804U
#define DWCMSHC_DLL_TXCLK 0x808U
#define DWCMSHC_DLL_STRBIN 0x80cU
#define DWCMSHC_DLL_CMDOUT 0x810U
#define DWCMSHC_DLL_STATUS0 0x840U
#define DWCMSHC_DLL_START BIT(0)
#define DWCMSHC_DLL_LOCKED BIT(8)
#define DWCMSHC_DLL_TIMEOUT BIT(9)
#define DWCMSHC_DLL_BYPASS BIT(24)
#define DWCMSHC_DLL_DLYENA BIT(27)
#define DWCMSHC_DLL_RXCLK_SHIFT 29U
#define DWCMSHC_DLL_START_SHIFT 16U
#define DWCMSHC_DLL_INC_SHIFT 8U
#define DWCMSHC_RXCLK_ORI_GATE BIT(31)
#define DWCMSHC_TAP_FROM_SW BIT(24)
#define DWCMSHC_STRBIN_DELAY_SEL BIT(26)
#define DWCMSHC_STRBIN_DELAY (0x16U<<16)
#define DWCMSHC_ADMA_VALID BIT(0)
#define DWCMSHC_ADMA_END BIT(1)
#define DWCMSHC_ADMA_TRAN BIT(5)
#define DWCMSHC_BOUNDARY (128U*1024U*1024U)

int dwc_rockchip_dll(dwcmshc *d,unsigned clock)
{
	uint32_t value;
	uint32_t status;
	unsigned tries=500000U;
	int r;

	dwc_write16(d,SDHCI_CLOCK_CONTROL,0);
	if(!clock)return 0;
	if(clock<=400000U)clock=375000U;
	if((r=clk_set_rate(d->clocks[0],clock)))dev_warn(d->host.dev,"unable to set core clock to %u Hz (%d)",clock,r);
	value=dwc_read32(d,d->vendor_area1+DWCMSHC_HOST_CTRL3);
	value=(value&~BIT(0))|BIT(4);
	dwc_write32(d,d->vendor_area1+DWCMSHC_HOST_CTRL3,value);
	if(clock<=52000000U){
		dwc_write32(d,DWCMSHC_DLL_CTRL,DWCMSHC_DLL_BYPASS|DWCMSHC_DLL_START);
		dwc_write32(d,DWCMSHC_DLL_RXCLK,DWCMSHC_RXCLK_ORI_GATE);
		dwc_write32(d,DWCMSHC_DLL_TXCLK,0);
		dwc_write32(d,DWCMSHC_DLL_CMDOUT,0);
		dwc_write32(d,DWCMSHC_DLL_STRBIN,DWCMSHC_DLL_DLYENA|DWCMSHC_STRBIN_DELAY_SEL|DWCMSHC_STRBIN_DELAY);
		return dwc_enable_clock_control(d,0);
	}
	dwc_write32(d,DWCMSHC_DLL_CTRL,BIT(1));
	usleep(1);
	dwc_write32(d,DWCMSHC_DLL_CTRL,0);
	value=DWCMSHC_DLL_DLYENA;
	if(d->cfg->revision==0)value|=1U<<DWCMSHC_DLL_RXCLK_SHIFT;
	dwc_write32(d,DWCMSHC_DLL_RXCLK,value);
	dwc_write32(d,DWCMSHC_DLL_CTRL,(5U<<DWCMSHC_DLL_START_SHIFT)|(2U<<DWCMSHC_DLL_INC_SHIFT)|DWCMSHC_DLL_START);
	while(tries){
		status=dwc_read32(d,DWCMSHC_DLL_STATUS0);
		if((status&DWCMSHC_DLL_LOCKED)&&!(status&DWCMSHC_DLL_TIMEOUT))break;
		tries--;
		cpu_relax();
	}
	if(!tries)dev_warn(d->host.dev,"Rockchip eMMC DLL lock timeout");
	dwc_write32(d,d->vendor_area1+DWCMSHC_EMMC_ATCTRL,BIT(16)|(3U<<17)|(3U<<19));
	value=DWCMSHC_DLL_DLYENA|DWCMSHC_TAP_FROM_SW|(1U<<DWCMSHC_DLL_RXCLK_SHIFT)|d->txclk_tapnum;
	dwc_write32(d,DWCMSHC_DLL_TXCLK,value);
	dwc_write32(d,DWCMSHC_DLL_STRBIN,DWCMSHC_DLL_DLYENA|DWCMSHC_TAP_FROM_SW|4U);
	return dwc_enable_clock_control(d,0);
}

int dwc_set_ios(mmc_host *host,unsigned clock,unsigned width,bool power)
{
	dwcmshc *d=container_of(host,dwcmshc,host);
	uint8_t control;
	uint16_t control2;
	int r;

	if(d->phy_powered){
		phy_power_off(d->external_phy);
		d->phy_powered=false;
	}
	if((r=dwc_set_power(d,power)))return r;
	control=dwc_read8(d,SDHCI_HOST_CONTROL);
	control&=~(SDHCI_CTRL_4BITBUS|SDHCI_CTRL_8BITBUS);
	if(width==8)control|=SDHCI_CTRL_8BITBUS;
	else if(width==4)control|=SDHCI_CTRL_4BITBUS;
	dwc_write8(d,SDHCI_HOST_CONTROL,control);
	control2=dwc_read16(d,SDHCI_HOST_CONTROL2);
	if(d->fixed_1v8)control2|=SDHCI_CTRL_VDD_180;
	else control2&=~SDHCI_CTRL_VDD_180;
	dwc_write16(d,SDHCI_HOST_CONTROL2,control2);
	if(!power)clock=0;
	if(d->cfg->rockchip)r=dwc_rockchip_dll(d,clock);
	else{
		if(d->cfg->type==DWCMSHC_EIC7700&&clock)(void)clk_set_rate(d->clocks[0],clock);
		r=dwc_generic_set_clock(d,clock);
	}
	if(r)return r;
	if(power&&clock&&d->external_phy){
		if((r=phy_power_on(d->external_phy)))return r;
		d->phy_powered=true;
	}
	return 0;
}

int dwc_get_cd(mmc_host *host)
{
	dwcmshc *d=container_of(host,dwcmshc,host);

	if(d->non_removable||d->broken_cd)return 1;
	if(d->cd_gpio)return gpiod_get_value(d->cd_gpio);
	return !!(dwc_read32(d,SDHCI_PRESENT_STATE)&SDHCI_CARD_PRESENT);
}

int dwc_get_ro(mmc_host *host)
{
	dwcmshc *d=container_of(host,dwcmshc,host);

	if(d->disable_wp)return 0;
	if(d->wp_gpio)return gpiod_get_value(d->wp_gpio);
	return !(dwc_read32(d,SDHCI_PRESENT_STATE)&SDHCI_WRITE_PROTECT);
}

static uint16_t dwc_command_value(const mmc_command *cmd,bool data)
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

static void dwc_read_response(dwcmshc *d,mmc_command *cmd)
{
	if(!cmd||!(cmd->flags&MMC_RSP_PRESENT))return;
	if(cmd->flags&MMC_RSP_136){
		uint32_t r0=dwc_read32(d,SDHCI_RESPONSE+0U);
		uint32_t r1=dwc_read32(d,SDHCI_RESPONSE+4U);
		uint32_t r2=dwc_read32(d,SDHCI_RESPONSE+8U);
		uint32_t r3=dwc_read32(d,SDHCI_RESPONSE+12U);

		cmd->resp[0]=(r3<<8)|(r2>>24);
		cmd->resp[1]=(r2<<8)|(r1>>24);
		cmd->resp[2]=(r1<<8)|(r0>>24);
		cmd->resp[3]=r0<<8;
	}else cmd->resp[0]=dwc_read32(d,SDHCI_RESPONSE);
}

static int dwc_status_error(uint32_t status)
{
	if(status&(SDHCI_INT_TIMEOUT|SDHCI_INT_DATA_TIMEOUT))return ETIMEDOUT;
	if(status&(SDHCI_INT_CRC|SDHCI_INT_END_BIT|SDHCI_INT_INDEX|SDHCI_INT_DATA_CRC|SDHCI_INT_DATA_END_BIT))return EILSEQ;
	return EIO;
}

static void dwc_set_request_error(dwcmshc *d,int error)
{
	mmc_request *r=d->request;
	uint32_t status=d->status_sum;

	if(!r)return;
	if(status&(SDHCI_INT_TIMEOUT|SDHCI_INT_CRC|SDHCI_INT_END_BIT|SDHCI_INT_INDEX))r->cmd->error=dwc_status_error(status);
	if(r->data&&(status&(SDHCI_INT_DATA_TIMEOUT|SDHCI_INT_DATA_CRC|SDHCI_INT_DATA_END_BIT|SDHCI_INT_ADMA_ERROR|SDHCI_INT_BUS_POWER)))
		r->data->error=dwc_status_error(status);
	if(r->stop&&(status&SDHCI_INT_AUTO_CMD_ERR))r->stop->error=dwc_status_error(status);
	if(!r->cmd->error&&(!r->data||!r->data->error)&&(!r->stop||!r->stop->error))r->cmd->error=error;
}

static void dwc_finish_locked(dwcmshc *d,int error)
{
	mmc_request *r=d->request;

	if(!r)return;
	dwc_write32(d,SDHCI_SIGNAL_ENABLE,d->sdio_irq_mask);
	if(error){
		dwc_set_request_error(d,error);
		(void)dwc_reset_controller(d,SDHCI_RESET_CMD|SDHCI_RESET_DATA);
	}else dwc_read_response(d,r->cmd);
	if(d->mapped){
		dma_unmap_single(d->host.dev,d->data_dma,d->data_length,d->writing?DMA_TO_DEVICE:DMA_FROM_DEVICE);
		d->mapped=false;
	}
	d->request=NULL;
	d->status_sum=0;
	d->done_mask=0;
	d->descriptor_count=0;
}

static void dwc_pio(dwcmshc *d)
{
	mmc_data *data=d->request?d->request->data:NULL;
	uint8_t *buffer;
	size_t left;

	if(!data||d->using_dma||d->pio_position>=d->data_length)return;
	buffer=data->buf;
	left=d->data_length-d->pio_position;
	while(left){
		uint32_t state=dwc_read32(d,SDHCI_PRESENT_STATE);
		uint32_t word=0;
		unsigned bytes;

		if(d->writing){
			if(!(state&SDHCI_SPACE_AVAILABLE))break;
		}else if(!(state&SDHCI_DATA_AVAILABLE))break;
		bytes=(unsigned)MIN(left,(size_t)4);
		if(!d->writing)word=dwc_read32(d,SDHCI_BUFFER);
		for(unsigned i=0;i<bytes;i++){
			if(d->writing)word|=(uint32_t)buffer[d->pio_position+i]<<(i*8U);
			else buffer[d->pio_position+i]=(uint8_t)(word>>(i*8U));
		}
		if(d->writing)dwc_write32(d,SDHCI_BUFFER,word);
		d->pio_position+=bytes;
		left-=bytes;
	}
}

bool dwc_irq(unsigned irq,void *arg)
{
	dwcmshc *d=arg;
	mmc_request *request;
	uint32_t status;
	bool done=false,sdio=false;

	(void)irq;
	if(!d||!d->base)return false;
	spinlock_lock(&d->lock);
	status=dwc_read32(d,SDHCI_INT_STATUS);
	if(!(status&(SDHCI_INT_REQUEST_MASK|SDHCI_INT_CARD_INT))){
		spinlock_unlock(&d->lock);
		return false;
	}
	dwc_write32(d,SDHCI_INT_STATUS,status);
	sdio=(status&SDHCI_INT_CARD_INT)!=0;
	request=d->request;
	if(!request){
		spinlock_unlock(&d->lock);
		if(sdio)mmc_signal_sdio_irq(&d->host);
		return true;
	}
	d->status_sum|=status;
	if(!d->using_dma&&(status&(SDHCI_INT_SPACE_AVAIL|SDHCI_INT_DATA_AVAIL)))dwc_pio(d);
	if(!d->using_dma&&(status&SDHCI_INT_DATA_END))dwc_pio(d);
	if(status&SDHCI_INT_RESPONSE)dwc_read_response(d,request->cmd);
	if(d->status_sum&SDHCI_INT_ERROR_MASK){
		dwc_finish_locked(d,dwc_status_error(d->status_sum));
		done=true;
	}else if(d->status_sum&d->done_mask){
		if(!request->data||d->using_dma||d->pio_position==d->data_length){
			dwc_finish_locked(d,0);
			done=true;
		}
	}
	spinlock_unlock(&d->lock);
	if(done&&request->done)request->done(request);
	if(sdio)mmc_signal_sdio_irq(&d->host);
	return true;
}

static void dwc_adma_write(dwcmshc *d,unsigned index,dma_addr_t address,size_t length,bool end)
{
	uint8_t *raw=(uint8_t *)d->adma+index*d->descriptor_size;
	dwcmshc_adma_desc *desc=(dwcmshc_adma_desc *)raw;

	desc->command=DWCMSHC_ADMA_VALID|DWCMSHC_ADMA_TRAN|(end?DWCMSHC_ADMA_END:0);
	desc->length=length==DWCMSHC_ADMA_MAX?0:(uint16_t)length;
	desc->address_low=(uint32_t)address;
	if(d->adma64)desc->address_high=(uint32_t)(address>>32);
	if(d->v4_mode)desc->reserved=0;
}

static int dwc_prepare_adma(dwcmshc *d)
{
	dma_addr_t address=d->data_dma;
	size_t left=d->data_length;
	unsigned count=0;

	if(address&3U)return EOVERFLOW;
	if(address>UINT64_MAX-(left-1U))return EOVERFLOW;
	if(!d->adma64&&(address>UINT32_MAX||address+left-1U>UINT32_MAX||d->adma_dma>UINT32_MAX))
		return EOVERFLOW;
	memzero(d->adma,DWCMSHC_ADMA_DESCS*sizeof(*d->adma));
	while(left){
		size_t length=MIN(left,(size_t)DWCMSHC_ADMA_MAX);
		size_t boundary=DWCMSHC_BOUNDARY-((size_t)address&(DWCMSHC_BOUNDARY-1U));

		if(length>boundary)length=boundary;
		if(count>=DWCMSHC_ADMA_DESCS)return E2BIG;
		dwc_adma_write(d,count++,address,length,length==left);
		address+=length;
		left-=length;
	}
	d->descriptor_count=count;
	dma_sync_single_for_device(d->host.dev,d->adma_dma,count*d->descriptor_size,DMA_TO_DEVICE);
	dwc_write32(d,SDHCI_ADMA_ADDRESS,(uint32_t)d->adma_dma);
	if(d->adma64)dwc_write32(d,SDHCI_ADMA_ADDRESS_HI,(uint32_t)(d->adma_dma>>32));
	return 0;
}

static int dwc_request(mmc_host *host,mmc_request *request)
{
	dwcmshc *d=container_of(host,dwcmshc,host);
	mmc_command *cmd;
	uint32_t state;
	uint32_t interrupts=SDHCI_INT_ERROR_MASK|SDHCI_INT_RESPONSE;
	uint32_t combined;
	uint16_t transfer=0;
	uint16_t command;
	uintn_t flags;
	int r=0;

	if(!request||!(cmd=request->cmd)||cmd->opcode>63U)return EINVAL;
	flags=spinlock_lock_irqsave(&d->lock);
	if(d->request){
		spinlock_unlock_irqrestore(&d->lock,flags);
		return EBUSY;
	}
	state=dwc_read32(d,SDHCI_PRESENT_STATE);
	if(state&(SDHCI_CMD_INHIBIT|(request->data?SDHCI_DATA_INHIBIT:0))){
		spinlock_unlock_irqrestore(&d->lock,flags);
		return EBUSY;
	}
	d->request=request;
	d->status_sum=0;
	d->using_dma=d->adma!=NULL;
	d->mapped=false;
	d->pio_position=0;
	d->data_length=0;
	cmd->error=0;
	if(request->data)request->data->error=0;
	if(request->stop)request->stop->error=0;
	dwc_write32(d,SDHCI_INT_STATUS,UINT32_MAX&~SDHCI_INT_CARD_INT);
	if(request->data){
		mmc_data *data=request->data;

		if(
			!data->buf||!data->blocks||!data->blksz||data->blksz>host->max_blk_size||
			data->blocks>host->max_blk_count||data->blocks>0xffffU||
			!(data->flags&(MMC_DATA_READ|MMC_DATA_WRITE))||
			(data->flags&(MMC_DATA_READ|MMC_DATA_WRITE))==(MMC_DATA_READ|MMC_DATA_WRITE)||
			(uint64_t)data->blocks>SIZE_MAX/data->blksz
		){
			r=EINVAL;
			goto fail;
		}
		d->data_length=data->blocks*data->blksz;
		if(d->data_length>host->max_req_size){
			r=E2BIG;
			goto fail;
		}
		d->writing=!!(data->flags&MMC_DATA_WRITE);
		if(d->using_dma){
			d->data_dma=dma_map_single(host->dev,data->buf,d->data_length,d->writing?DMA_TO_DEVICE:DMA_FROM_DEVICE);
			if(d->data_dma==UINT64_MAX)d->using_dma=false;
			else{
				d->mapped=true;
				r=dwc_prepare_adma(d);
				if(r){
					dma_unmap_single(host->dev,d->data_dma,d->data_length,d->writing?DMA_TO_DEVICE:DMA_FROM_DEVICE);
					d->mapped=false;
					if(r==EOVERFLOW)d->using_dma=false;
					else goto fail;
				}
			}
		}
		dwc_write32(d,SDHCI_BLOCK_SIZE,((uint32_t)data->blocks<<16)|((uint32_t)data->blksz&0xfffU));
		transfer=SDHCI_TRNS_BLK_CNT_EN;
		if(d->using_dma)transfer|=SDHCI_TRNS_DMA;
		if(!d->writing)transfer|=SDHCI_TRNS_READ;
		if(data->blocks>1)transfer|=SDHCI_TRNS_MULTI;
		if(request->stop&&data->blocks>1)transfer|=SDHCI_TRNS_AUTO_CMD12;
		d->done_mask=SDHCI_INT_DATA_END;
		interrupts|=SDHCI_INT_DATA_END;
		if(!d->using_dma)interrupts|=d->writing?SDHCI_INT_SPACE_AVAIL:SDHCI_INT_DATA_AVAIL;
	}else if(cmd->flags&MMC_RSP_BUSY){
		d->done_mask=SDHCI_INT_DATA_END;
		interrupts|=SDHCI_INT_DATA_END;
	}else d->done_mask=SDHCI_INT_RESPONSE;
	command=dwc_command_value(cmd,request->data!=NULL);
	interrupts|=d->sdio_irq_mask;
	dwc_write32(d,SDHCI_INT_ENABLE,interrupts);
	dwc_write32(d,SDHCI_SIGNAL_ENABLE,interrupts);
	dwc_write32(d,SDHCI_ARGUMENT,cmd->arg);
	combined=(uint32_t)transfer|((uint32_t)command<<16);
	dwc_write32(d,SDHCI_TRANSFER_MODE,combined);
	spinlock_unlock_irqrestore(&d->lock,flags);
	return 0;
fail:
	d->request=NULL;
	spinlock_unlock_irqrestore(&d->lock,flags);
	return r;
}

const mmc_host_ops dwc_ops={
	.request=dwc_request,
	.set_ios=dwc_set_ios,
	.get_cd=dwc_get_cd,
	.get_ro=dwc_get_ro,
	.card_busy=dwc_card_busy,
	.enable_sdio_irq=dwc_enable_sdio_irq,
	.set_signal_voltage=dwc_set_signal_voltage,
};
