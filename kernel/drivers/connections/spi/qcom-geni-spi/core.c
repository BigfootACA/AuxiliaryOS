/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Qualcomm GENI SPI controller, adapted from Linux spi-geni-qcom.c.
 */

#include"geni-spi.h"
#include<kernel/core/of.h>

uint32_t geni_spi_read(geni_spi*d,unsigned reg){
	return mmio_read32(d->se.base+reg);
}

void geni_spi_write(geni_spi*d,unsigned reg,uint32_t value){
	mmio_write32(d->se.base+reg,value);
}

bool geni_spi_has_property(geni_spi*d,const char*name){
	fdt tree=of_node_get_fdt(&d->dev->of);
	return tree&&fdt_getprop(tree,d->dev->of.node,name,NULL)!=NULL;
}

int geni_spi_alias_id(of_node*node){
	fdt tree=of_node_get_fdt(node);
	char target[512];
	int aliases,property;
	if(
		!tree||of_node_full_name(node,target,sizeof(target))<0||
		(aliases=of_path_offset(tree,"/aliases"))<0
	)return -1;
	for(
		property=fdt_first_property_offset(tree,aliases);property>=0;
		property=fdt_next_property_offset(tree,property)
	){
		const char*name=NULL;
		const char*value;
		int length,id=0;
		value=fdt_getprop_by_offset(tree,property,&name,&length);
		if(
			!value||!name||length<=0||strncmp(name,"spi",3)||
			strcmp(value,target)||!name[3]
		)continue;
		for(size_t i=3;name[i];i++){
			if(name[i]<'0'||name[i]>'9'){
				id=-1;
				break;
			}
			id=id*10+(name[i]-'0');
		}
		if(id>=0)return id;
	}
	return -1;
}

static unsigned geni_spi_round_pow2(unsigned value){
	if(value<=1U)return 1U;
	value--;
	for(unsigned shift=1U;shift<sizeof(value)*8U;shift<<=1U)
		value|=value>>shift;
	return value+1U;
}

size_t geni_spi_word_count(spi_transfer*transfer,unsigned bits){
	if(!(bits%GENI_SPI_MIN_WORD_LEN))
		return transfer->len*8U/bits;
	return transfer->len/(bits/8U+1U);
}

unsigned geni_spi_pack_words(unsigned fifo_width_bits,unsigned bits){
	if(!bits||fifo_width_bits%bits)return 1U;
	return fifo_width_bits/bits;
}

bool geni_spi_fragmentation(const spi_transfer*transfer){
	/* Keep CS asserted between chained transfers, or after a flagged last one. */
	return transfer->next?!transfer->cs_change:transfer->cs_change;
}

static unsigned geni_spi_fifo_bytes(geni_spi*d,unsigned bits){
	if(d->fifo_width_bits%bits)
		return geni_spi_round_pow2((bits+7U)/8U);
	return d->fifo_width_bits/8U;
}

int geni_spi_clock_config(
	geni_spi*d,uint32_t speed,unsigned*clock_index,unsigned*clock_divider
){
	uint64_t requested,source;
	unsigned index;
	int r;
	if(!speed||speed>GENI_SPI_MAX_SPEED||speed>UINT64_MAX/d->oversampling)return EINVAL;
	requested=(uint64_t)speed*d->oversampling;
	if((r=geni_se_clk_freq_match(&d->se,requested,&index,&source,false))!=0)
		return r;
	*clock_divider=(unsigned)((source+requested-1U)/requested);
	if(!*clock_divider||*clock_divider>0xfffU||index>CLK_SEL_MSK)
		return ERANGE;
	uint64_t previous=clk_get_rate(d->se.clock);
	if(source>previous&&(r=geni_se_icc_set_rate(&d->se,source))!=0)return r;
	if((r=clk_set_rate(d->se.clock,source))!=0)return r;
	if(source<previous&&(r=geni_se_icc_set_rate(&d->se,source))!=0)return r;
	geni_spi_write(d,SE_GENI_CLK_SEL,index&CLK_SEL_MSK);
	geni_spi_write(d,GENI_SER_M_CLK_CFG,((uint32_t)*clock_divider<<CLK_DIV_SHFT)|SER_CLK_EN);
	*clock_index=index;
	return 0;
}

int geni_spi_config_word(geni_spi*d,unsigned bits,uint32_t mode){
	unsigned packed=geni_spi_pack_words(d->fifo_width_bits,bits);
	int r=geni_se_config_packing(&d->se,bits,packed,!(mode&SPI_LSB_FIRST),true,true);
	/* Linux leaves the firmware packing unchanged for sub-byte modes. */
	if(r&&!(r==ERANGE&&bits<8U))return r;
	geni_spi_write(d,SE_SPI_WORD_LEN,(bits-GENI_SPI_MIN_WORD_LEN)&GENI_SPI_WORD_LEN_MASK);
	d->bits_per_word=bits;
	d->bytes_per_fifo_word=geni_spi_fifo_bytes(d,bits);
	return 0;
}

int geni_spi_gpi_config(
	geni_spi*d,spi_device*spi,spi_transfer*transfer,unsigned bits,
	unsigned clock_index,unsigned clock_divider,gpi_spi_config*peripheral
){
	size_t words=transfer?geni_spi_word_count(transfer,bits):0;
	if(!d||!spi||!transfer||!peripheral||!bits||!words||
		words>GENI_SPI_LENGTH_MASK)return ERANGE;
	*peripheral=(gpi_spi_config){
		.set_config=true,
		.loopback_en=!!(spi->mode&SPI_LOOP),
		.clock_pol_high=!!(spi->mode&SPI_CPOL),
		.data_pol_high=!!(spi->mode&SPI_CPHA),
		.pack_en=true,
		.word_len=(uint8_t)(bits-GENI_SPI_MIN_WORD_LEN),
		.fragmentation=geni_spi_fragmentation(transfer),
		.cs=(uint8_t)spi->chip_select,
		.clk_div=clock_divider,
		.clk_src=clock_index,
		.cmd=transfer->tx_buf?(transfer->rx_buf?SPI_DUPLEX:SPI_TX):SPI_RX,
	};
	/* Mainline asks GPI for an RX count on read-only transfers only. */
	if(peripheral->cmd==SPI_RX)peripheral->rx_len=(uint32_t)words;
	return 0;
}

int geni_spi_prepare_message(spi_controller*controller,spi_message*message){
	geni_spi*d=controller?controller->data:NULL;
	spi_device*spi=message?message->spi:NULL;
	uint32_t value;
	if(!d||!spi||spi->chip_select>=GENI_SPI_MAX_CS)return EINVAL;
	if(d->gpi_mode&&__atomic_load_n(&d->handoff_draining,__ATOMIC_ACQUIRE))return ESHUTDOWN;
	geni_spi_write(d,SE_SPI_LOOPBACK,(spi->mode&SPI_LOOP)?GENI_SPI_LOOPBACK:0);
	geni_spi_write(d,SE_SPI_DEMUX_SEL,spi->chip_select);
	geni_spi_write(d,SE_SPI_CPHA,(spi->mode&SPI_CPHA)?GENI_SPI_CPHA:0);
	geni_spi_write(d,SE_SPI_CPOL,(spi->mode&SPI_CPOL)?GENI_SPI_CPOL:0);
	value=geni_spi_read(d,SE_SPI_DEMUX_OUTPUT_INV);
	if(spi->mode&SPI_CS_HIGH)value|=BIT(spi->chip_select);
	else value&=~BIT(spi->chip_select);
	geni_spi_write(d,SE_SPI_DEMUX_OUTPUT_INV,value);
	d->last_mode=spi->mode,d->last_cs=(uint8_t)spi->chip_select;
	return 0;
}

int geni_spi_setup(spi_device*spi){
	if(!spi||!spi->controller||spi->chip_select>=GENI_SPI_MAX_CS)return EINVAL;
	if(spi->bits_per_word<GENI_SPI_MIN_WORD_LEN||spi->bits_per_word>32U)
		return ENOTSUP;
	if(spi->mode&~(SPI_CPOL|SPI_CPHA|SPI_LOOP|SPI_CS_HIGH))return ENOTSUP;
	return 0;
}

void geni_spi_fill_tx_locked(geni_spi*d){
	spi_transfer*transfer=d->current;
	const uint8_t*buffer;
	size_t maximum,offset;
	if(!transfer||!transfer->tx_buf){
		geni_spi_write(d,SE_GENI_TX_WATERMARK_REG,0);
		return;
	}
	maximum=(d->tx_fifo_depth-GENI_SPI_TX_WATERMARK)*d->bytes_per_fifo_word;
	maximum=MIN(maximum,d->tx_remaining);
	offset=transfer->len-d->tx_remaining;
	buffer=(const uint8_t*)transfer->tx_buf+offset;
	for(size_t consumed=0;consumed<maximum;){
		uint32_t value=0;
		unsigned bytes=(unsigned)MIN((size_t)d->bytes_per_fifo_word,maximum-consumed);
		for(unsigned i=0;i<bytes;i++)
			value|=(uint32_t)buffer[consumed++]<<(i*8U);
		geni_spi_write(d,SE_GENI_TX_FIFOn,value);
	}
	d->tx_remaining-=maximum;
	if(!d->tx_remaining)geni_spi_write(d,SE_GENI_TX_WATERMARK_REG,0);
}

static void geni_spi_drain_rx_locked(geni_spi*d,uint32_t fifo_status){
	spi_transfer*transfer=d->current;
	unsigned words=(unsigned)(fifo_status&RX_FIFO_WC_MSK);
	size_t available=(size_t)words*d->bytes_per_fifo_word;
	unsigned last=(fifo_status&RX_LAST_BYTE_VALID_MSK)>>
		RX_LAST_BYTE_VALID_SHFT;
	uint8_t*buffer=NULL;
	if((fifo_status&RX_LAST)&&last&&last<d->bytes_per_fifo_word)
		available-=d->bytes_per_fifo_word-last;
	available=MIN(available,d->rx_remaining);
	if(transfer&&transfer->rx_buf)
		buffer=(uint8_t*)transfer->rx_buf+transfer->len-d->rx_remaining;
	for(unsigned word=0;word<MIN(words,256U);word++){
		uint32_t value=geni_spi_read(d,SE_GENI_RX_FIFOn);
		size_t offset=(size_t)word*d->bytes_per_fifo_word;
		unsigned count=offset<available?(unsigned)MIN((size_t)d->bytes_per_fifo_word,available-offset):0;
		for(unsigned i=0;buffer&&i<count;i++)
			buffer[offset+i]=(uint8_t)(value>>(i*8U));
	}
	d->rx_remaining-=available;
}

static int geni_spi_status_error(uint32_t master,uint32_t tx,uint32_t rx){
	if(
		master&(M_CMD_OVERRUN_EN|M_ILLEGAL_CMD_EN|M_CMD_FAILURE_EN|
		M_RX_FIFO_RD_ERR_EN|M_RX_FIFO_WR_ERR_EN|
		M_TX_FIFO_RD_ERR_EN|M_TX_FIFO_WR_ERR_EN)
	)return EIO;
	if((tx&TX_SBE)||(rx&(RX_SBE|RX_DMA_PARITY_ERR)))return EIO;
	return 0;
}

static bool geni_spi_service_locked(geni_spi*d,bool*wake){
	uint32_t master=geni_spi_read(d,SE_GENI_M_IRQ_STATUS);
	uint32_t dma_tx=geni_spi_read(d,SE_DMA_TX_IRQ_STAT);
	uint32_t dma_rx=geni_spi_read(d,SE_DMA_RX_IRQ_STAT);
	bool handled=master||dma_tx||dma_rx;
	int error;
	*wake=false;
	if(!handled)return false;
	if(d->busy){
		if((error=geni_spi_status_error(master,dma_tx,dma_rx))!=0&&!d->error)
			d->error=error;
		if(d->active_mode==GENI_SE_FIFO){
			if(master&(M_RX_FIFO_WATERMARK_EN|M_RX_FIFO_LAST_EN))geni_spi_drain_rx_locked(d,geni_spi_read(d,SE_GENI_RX_FIFO_STATUS));
			if(master&M_TX_FIFO_WATERMARK_EN)geni_spi_fill_tx_locked(d);
		}else if(d->active_mode==GENI_SE_DMA){
			if(dma_tx&TX_DMA_DONE)d->tx_dma_done=true,d->tx_remaining=0;
			if(dma_rx&RX_DMA_DONE)d->rx_dma_done=true,d->rx_remaining=0;
		}
		if(master&M_CMD_ABORT_EN){
			if(!d->error)d->error=ETIMEDOUT;
			d->busy=false,*wake=true;
		}else if(d->active_mode==GENI_SE_DMA){
			bool tx_done=!d->current||!d->current->tx_buf||d->tx_dma_done;
			bool rx_done=!d->current||!d->current->rx_buf||d->rx_dma_done;
			if(tx_done&&rx_done)d->busy=false,*wake=true;
		}else if(master&M_CMD_DONE_EN){
			if((d->tx_remaining||d->rx_remaining)&&!d->error)d->error=EIO;
			d->busy=false,*wake=true;
		}
	}
	if(master)geni_spi_write(d,SE_GENI_M_IRQ_CLEAR,master);
	if(dma_tx)geni_spi_write(d,SE_DMA_TX_IRQ_CLR,dma_tx);
	if(dma_rx)geni_spi_write(d,SE_DMA_RX_IRQ_CLR,dma_rx);
	return true;
}

bool geni_spi_irq_handler(unsigned irq,void*arg){
	geni_spi*d=arg;
	uintn_t flags;
	bool handled,wake;
	(void)irq;
	if(!d||!d->se.base)return false;
	flags=spinlock_lock_irqsave(&d->state_lock);
	handled=geni_spi_service_locked(d,&wake);
	spinlock_unlock_irqrestore(&d->state_lock,flags);
	if(wake)complete(&d->complete);
	return handled;
}

bool geni_spi_can_irq(geni_spi*d){
	int r;
	if(!d->irq_claimed||!irq_is_ready()||!sched_can_block())return false;
	if(!d->irq_armed){
		if(d->irq_type!=IRQ_TYPE_NONE&&(r=irq_set_type(d->irq,d->irq_type))!=0)return false;
		irq_enable(d->irq),d->irq_armed=true;
	}
	return true;
}

uint64_t geni_spi_timeout_ms(spi_transfer*transfer,uint32_t speed){
	uint64_t bits,milliseconds;
	if(!speed||__builtin_mul_overflow((uint64_t)transfer->len,UINT64_C(8),&bits))return 1000U;
	milliseconds=(bits*1000U+speed-1U)/speed;
	return MAX(milliseconds*4U+100U,1000U);
}

int geni_spi_wait_poll(geni_spi*d,uint64_t timeout){
	uint64_t deadline=timer_is_initialized()?
		timer_read_milliseconds()+timeout:0;
	uint64_t spins=GENI_SPI_POLL_SPINS+MIN((uint64_t)d->current->len*1024U,(uint64_t)UINT32_MAX);
	while(__atomic_load_n(&d->busy,__ATOMIC_ACQUIRE)){
		(void)geni_spi_irq_handler(0,d);
		if(deadline){
			if(timer_read_milliseconds()>=deadline)return ETIMEDOUT;
		}else if(!--spins)return ETIMEDOUT;
		cpu_relax();
	}
	return 0;
}

void geni_spi_abort(geni_spi*d){
	uintn_t flags;
	uint64_t deadline=timer_is_initialized()?
		timer_read_milliseconds()+100U:0;
	unsigned spins=400000U;
	flags=spinlock_lock_irqsave(&d->state_lock);
	if(!d->busy){
		spinlock_unlock_irqrestore(&d->state_lock,flags);
		return;
	}
	geni_spi_write(d,SE_GENI_TX_WATERMARK_REG,0);
	geni_se_abort_m_cmd(&d->se);
	spinlock_unlock_irqrestore(&d->state_lock,flags);
	while(true){
		uint32_t status=geni_spi_read(d,SE_GENI_M_IRQ_STATUS);
		if(status&M_CMD_ABORT_EN){
			geni_spi_write(d,SE_GENI_M_IRQ_CLEAR,status);
			break;
		}
		if(
			(deadline&&timer_read_milliseconds()>=deadline)||
			(!deadline&&!--spins)
		)break;
		cpu_relax();
	}
	geni_spi_write(d,GENI_FORCE_DEFAULT_REG,FORCE_DEFAULT);
	flags=spinlock_lock_irqsave(&d->state_lock);
	d->busy=false;
	spinlock_unlock_irqrestore(&d->state_lock,flags);
}

static void geni_spi_reset_dma(geni_spi*d,bool read){
	unsigned status_reg=read?SE_DMA_RX_IRQ_STAT:SE_DMA_TX_IRQ_STAT;
	unsigned clear_reg=read?SE_DMA_RX_IRQ_CLR:SE_DMA_TX_IRQ_CLR;
	uint32_t done=read?RX_RESET_DONE:TX_RESET_DONE;
	uint64_t deadline=timer_is_initialized()?
		timer_read_milliseconds()+100U:0;
	unsigned spins=400000U;
	geni_spi_write(d,read?SE_DMA_RX_FSM_RST:SE_DMA_TX_FSM_RST,1);
	while(true){
		uint32_t status=geni_spi_read(d,status_reg);
		if(status&done){
			geni_spi_write(d,clear_reg,status);
			break;
		}
		if(
			(deadline&&timer_read_milliseconds()>=deadline)||
			(!deadline&&!--spins)
		)break;
		cpu_relax();
	}
}

device*geni_spi_dma_device(geni_spi*d){
	if(d->gpi_mode){
		device*provider=d->tx_channel&&d->tx_channel->device?d->tx_channel->device->dev:NULL;
		if(!provider||!d->gpi_se_data)return provider;
	}
	return geni_se_dma_device(&d->se);
}

void geni_spi_unmap_internal(geni_spi*d,int result){
	device*dma_dev=geni_spi_dma_device(d);
	if(d->tx_mapped){
		if(result)geni_spi_reset_dma(d,false);
		dma_unmap_single(dma_dev,d->tx_dma,d->current->len,DMA_TO_DEVICE);
	}
	if(d->rx_mapped){
		if(result)geni_spi_reset_dma(d,true);
		dma_unmap_single(dma_dev,d->rx_dma,d->current->len,DMA_FROM_DEVICE);
	}
	d->tx_mapped=d->rx_mapped=false;
	d->tx_dma=d->rx_dma=UINT64_MAX;
}
