/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm QSPI v1 host controller, adapted from Linux spi-qcom-qspi.c. */

#include"qcom-qspi.h"

static inline uint32_t qspi_read(qcom_qspi*qspi,unsigned offset){
	return mmio_read32(qspi->base+offset);
}

void qspi_write(qcom_qspi*qspi,unsigned offset,uint32_t value){
	mmio_write32(qspi->base+offset,value);
}

unsigned qspi_buswidth_mode(unsigned width){
	switch(width){
		case SPI_NBITS_SINGLE:return QSPI_SDR_1BIT;
		case SPI_NBITS_DUAL:return QSPI_SDR_2BIT;
		case SPI_NBITS_QUAD:return QSPI_SDR_4BIT;
		default:return 0;
	}
}

int qspi_alias_id(of_node*node){
	fdt tree=of_node_get_fdt(node);
	char target[512];
	int aliases,property;
	if(
		!tree||fdt_get_path(tree,node->node,target,sizeof(target))<0||
		(aliases=fdt_path_offset(tree,"/aliases"))<0
	)return -1;
	for(
		property=fdt_first_property_offset(tree,aliases);property>=0;
		property=fdt_next_property_offset(tree,property)
	){
		const char*name=NULL;
		const char*value;
		int length,id=0;
		value=fdt_getprop_by_offset(tree,property,&name,&length);
		if(!value||!name||length<=0||strncmp(name,"spi",3)||strcmp(value,target)||!name[3])continue;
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

int qspi_vote_path(icc_path*path,uint32_t bandwidth){
	if(path)return icc_set_bw(path,bandwidth,bandwidth);
	return 0;
}

static int qspi_set_speed(qcom_qspi*qspi,uint32_t speed){
	uint32_t bandwidth,old_bandwidth;
	int r;
	if(!speed||speed>QSPI_MAX_SPEED_HZ)return EINVAL;
	if(qspi->speed_hz==speed)return 0;
	if((r=clk_set_rate(qspi->core_clock,(uint64_t)speed*4U))!=0)return r;
	bandwidth=MAX((speed+999U)/1000U,1U);
	old_bandwidth=qspi->speed_hz?MAX((qspi->speed_hz+999U)/1000U,1U):1U;
	if((r=qspi_vote_path(qspi->config_path,bandwidth))!=0)return r;
	if((r=qspi_vote_path(qspi->memory_path,bandwidth))!=0){
		(void)qspi_vote_path(qspi->config_path,old_bandwidth);
		return r;
	}
	qspi->speed_hz=speed;
	return 0;
}

int qspi_config_message(qcom_qspi*qspi,spi_device*spi){
	uintn_t flags;
	uint32_t config;
	if(unlikely(!qspi||!spi||spi->chip_select>=QSPI_NUM_CS))return EINVAL;
	flags=spinlock_lock_irqsave(&qspi->state_lock);
	config=qspi_read(qspi,QSPI_MSTR_CONFIG);
	config&=~(QSPI_CHIP_SELECT_NUM|QSPI_MODE_MASK|QSPI_DMA_ENABLE|
		QSPI_TX_DATA_DELAY_MASK|QSPI_TX_DATA_OE_DELAY_MASK);
	if(spi->chip_select)config|=QSPI_CHIP_SELECT_NUM;
	config|=QSPI_FB_CLK_EN|QSPI_PIN_WPN|QSPI_PIN_HOLDN|QSPI_SBL_EN|
		QSPI_FULL_CYCLE_MODE;
	config|=(spi->mode&(SPI_CPHA|SPI_CPOL))<<QSPI_MODE_SHIFT;
	config|=1U<<QSPI_TX_DATA_DELAY_SHIFT;
	config|=1U<<QSPI_TX_DATA_OE_DELAY_SHIFT;
	qspi_write(qspi,QSPI_MSTR_CONFIG,config);
	spinlock_unlock_irqrestore(&qspi->state_lock,flags);
	return 0;
}

static void qspi_finish_locked(qcom_qspi*qspi,int status,bool*wake){
	qspi_write(qspi,QSPI_MSTR_INT_EN,0);
	qspi->transfer_status=status;
	__atomic_store_n(&qspi->active,false,__ATOMIC_RELEASE);
	*wake=true;
}

static bool qspi_drain_read_locked(qcom_qspi*qspi){
	uint32_t fifo_status=qspi_read(qspi,QSPI_RD_FIFO_STATUS);
	size_t available;
	if(!(fifo_status&QSPI_FIFO_READY))return false;
	available=(fifo_status&QSPI_WR_COUNTS_MASK)>>QSPI_WR_COUNTS_SHIFT;
	available=MIN(available,qspi->remaining);
	while(available){
		uint32_t value=qspi_read(qspi,QSPI_RD_FIFO);
		unsigned bytes=(unsigned)MIN(available,(size_t)QSPI_BYTES_PER_WORD);
		for(unsigned i=0;i<bytes;i++)qspi->rx[i]=(uint8_t)(value>>(i*8U));
		qspi->rx+=bytes,qspi->remaining-=bytes,available-=bytes;
	}
	return true;
}

static bool qspi_fill_write_locked(qcom_qspi*qspi){
	size_t available=qspi_read(qspi,QSPI_PIO_XFER_STATUS)>>QSPI_WR_FIFO_BYTES_SHIFT;
	bool progress=false;
	while(available>=QSPI_BYTES_PER_WORD&&qspi->remaining>=QSPI_BYTES_PER_WORD){
		uint32_t value=(uint32_t)qspi->tx[0]|((uint32_t)qspi->tx[1]<<8)|((uint32_t)qspi->tx[2]<<16)|((uint32_t)qspi->tx[3]<<24);
		qspi_write(qspi,QSPI_PIO_DATAOUT_4B,value);
		qspi->tx+=QSPI_BYTES_PER_WORD;
		qspi->remaining-=QSPI_BYTES_PER_WORD;
		available-=QSPI_BYTES_PER_WORD,progress=true;
	}
	if(qspi->remaining<QSPI_BYTES_PER_WORD)while(available&&qspi->remaining){
		qspi_write(qspi,QSPI_PIO_DATAOUT_1B,*qspi->tx++);
		qspi->remaining--,available--,progress=true;
	}
	return progress;
}

static bool qspi_service_locked(qcom_qspi*qspi,bool*wake){
	uint32_t raw=qspi_read(qspi,QSPI_MSTR_INT_STATUS);
	uint32_t status;
	bool handled;
	*wake=false;
	if(!raw)return false;
	qspi_write(qspi,QSPI_MSTR_INT_STATUS,raw);
	status=raw&qspi_read(qspi,QSPI_MSTR_INT_EN);
	handled=!!status;
	if(!handled||!__atomic_load_n(&qspi->active,__ATOMIC_ACQUIRE))return handled;
	if(status&QSPI_ERROR_IRQS){
		qspi_finish_locked(qspi,EIO,wake);
		return true;
	}
	if(qspi->dma_active){
		if(status&QSPI_DMA_CHAIN_DONE){
			qspi->remaining=0;
			qspi_finish_locked(qspi,0,wake);
		}
		return true;
	}
	if(qspi->write){
		if(status&QSPI_WR_FIFO_EMPTY)(void)qspi_fill_write_locked(qspi);
	}else if(status&QSPI_RESP_FIFO_RDY)(void)qspi_drain_read_locked(qspi);
	if(!qspi->remaining)qspi_finish_locked(qspi,0,wake);
	return true;
}

bool qspi_irq_handler(unsigned irq,void*arg){
	qcom_qspi*qspi=arg;
	uintn_t flags;
	bool handled,wake;
	(void)irq;
	if(!qspi||!qspi->base)return false;
	flags=spinlock_lock_irqsave(&qspi->state_lock);
	handled=qspi_service_locked(qspi,&wake);
	spinlock_unlock_irqrestore(&qspi->state_lock,flags);
	if(wake)complete(&qspi->complete);
	return handled;
}

static bool qspi_can_irq(qcom_qspi*qspi){
	int r;
	if(
		!qspi->irq_claimed||!irq_is_ready()||!irq_enabled()||
		!sched_is_enabled()||!timer_is_initialized()
	)return false;
	if(!qspi->irq_armed){
		if((r=irq_set_type(qspi->irq,qspi->irq_type))!=0)return false;
		irq_enable(qspi->irq),qspi->irq_armed=true;
	}
	return true;
}

static uint64_t qspi_timeout_ms(size_t length,unsigned width,uint32_t speed){
	uint64_t bits,milliseconds;
	if(!speed||!width||length>UINT64_MAX/8U)return 1000U;
	bits=(uint64_t)length*8U;
	milliseconds=(bits*1000U+(uint64_t)speed*width-1U)/((uint64_t)speed*width);
	return MAX(milliseconds*4U+100U,1000U);
}

static int qspi_wait_poll(qcom_qspi*qspi,uint64_t timeout,size_t length){
	uint64_t deadline=timer_is_initialized()?
		timer_read_milliseconds()+timeout:0;
	uint64_t spins=QSPI_POLL_SPINS+MIN((uint64_t)length*1024U,(uint64_t)UINT32_MAX);
	while(__atomic_load_n(&qspi->active,__ATOMIC_ACQUIRE)){
		(void)qspi_irq_handler(0,qspi);
		if(deadline){
			if(timer_read_milliseconds()>=deadline)return ETIMEDOUT;
		}else if(!--spins)return ETIMEDOUT;
		cpu_relax();
	}
	return 0;
}

static void qspi_abort_locked(qcom_qspi*qspi,int status,bool*wake){
	uint32_t config;
	qspi_write(qspi,QSPI_MSTR_INT_EN,0);
	qspi_write(qspi,QSPI_MSTR_INT_STATUS,QSPI_ALL_IRQS);
	config=qspi_read(qspi,QSPI_MSTR_CONFIG)&~QSPI_DMA_ENABLE;
	qspi_write(qspi,QSPI_MSTR_CONFIG,config);
	qspi_finish_locked(qspi,status,wake);
}

static int qspi_start_pio_locked(
	qcom_qspi*qspi,unsigned width,bool last,size_t length
){
	uint32_t config,control;
	unsigned mode=qspi_buswidth_mode(width);
	if(!mode||!length||length>QSPI_MAX_REQUEST)return EINVAL;
	config=qspi_read(qspi,QSPI_MSTR_CONFIG)&~QSPI_DMA_ENABLE;
	qspi_write(qspi,QSPI_MSTR_CONFIG,config);
	config=qspi_read(qspi,QSPI_PIO_XFER_CFG);
	config&=~(QSPI_TRANSFER_DIRECTION|QSPI_MULTI_IO_MODE_MASK|
		QSPI_TRANSFER_FRAGMENT);
	if(qspi->write)config|=QSPI_TRANSFER_DIRECTION;
	config|=(uint32_t)mode<<QSPI_MULTI_IO_MODE_SHIFT;
	if(!last)config|=QSPI_TRANSFER_FRAGMENT;
	qspi_write(qspi,QSPI_PIO_XFER_CFG,config);
	control=qspi_read(qspi,QSPI_PIO_XFER_CTRL)&~QSPI_REQUEST_COUNT_MASK;
	control|=(uint32_t)length;
	qspi_write(qspi,QSPI_MSTR_INT_STATUS,QSPI_ALL_IRQS);
	qspi_write(qspi,QSPI_MSTR_INT_EN,QSPI_ERROR_IRQS|(qspi->write?QSPI_WR_FIFO_EMPTY:QSPI_RESP_FIFO_RDY));
	qspi_write(qspi,QSPI_PIO_XFER_CTRL,control);
	return 0;
}

static int qspi_start_dma_locked(
	qcom_qspi*qspi,unsigned width,bool last,size_t length,dma_addr_t data_dma
){
	uint32_t config;
	unsigned mode=qspi_buswidth_mode(width);
	if(!mode||!length||length>QSPI_MAX_REQUEST||data_dma>UINT32_MAX||!qspi->dma_available)return EINVAL;
	qspi->dma_desc->data_address=(uint32_t)data_dma;
	qspi->dma_desc->next_descriptor=0;
	qspi->dma_desc->control=(qspi->write?1U:0U)|((uint32_t)mode<<1)|
		(last?0:BIT(8))|((uint32_t)length<<16);
	mem_barrier();
	config=qspi_read(qspi,QSPI_MSTR_CONFIG)|QSPI_DMA_ENABLE;
	qspi_write(qspi,QSPI_MSTR_CONFIG,config);
	qspi_write(qspi,QSPI_MSTR_INT_STATUS,QSPI_ALL_IRQS);
	qspi_write(qspi,QSPI_MSTR_INT_EN,QSPI_ERROR_IRQS|QSPI_DMA_CHAIN_DONE);
	qspi->dma_active=true;
	qspi_write(qspi,QSPI_NEXT_DMA_DESC_ADDR,(uint32_t)qspi->dma_desc_address);
	return 0;
}

int qspi_transfer_chunk(
	qcom_qspi*qspi,const void*tx,void*rx,size_t length,unsigned width,uint32_t speed,bool last
){
	dma_addr_t dma=UINT64_MAX;
	dma_direction direction=tx?DMA_TO_DEVICE:DMA_FROM_DEVICE;
	void*buffer=tx?(void*)tx:rx;
	uint64_t timeout=qspi_timeout_ms(length,width,speed);
	uintn_t flags;
	bool use_dma=false,use_irq,wake=false;
	int r;
	if(unlikely(!length||length>QSPI_MAX_REQUEST||(!tx&&!rx)||(tx&&rx)))return EINVAL;
	if((r=qspi_set_speed(qspi,speed))!=0)return r;
	if(qspi->dma_available&&length>QSPI_DMA_THRESHOLD&&(tx||!(length&(QSPI_BYTES_PER_WORD-1U)))){
		dma=dma_map_single(qspi->dev,buffer,length,direction);
		if(dma!=UINT64_MAX&&dma<=UINT32_MAX&&!(dma&(QSPI_DMA_ALIGNMENT-1U)))use_dma=true;
		else if(dma!=UINT64_MAX){
			dma_unmap_single(qspi->dev,dma,length,direction);
			dma=UINT64_MAX;
		}
	}
	use_irq=qspi_can_irq(qspi);
	completion_reinit(&qspi->complete);
	flags=spinlock_lock_irqsave(&qspi->state_lock);
	qspi->tx=tx,qspi->rx=rx,qspi->remaining=length;
	qspi->write=!!tx,qspi->transfer_status=0,qspi->dma_active=false;
	__atomic_store_n(&qspi->active,true,__ATOMIC_RELEASE);
	if(use_dma)r=qspi_start_dma_locked(qspi,width,last,length,dma);
	else r=qspi_start_pio_locked(qspi,width,last,length);
	if(r)qspi_abort_locked(qspi,r,&wake);
	spinlock_unlock_irqrestore(&qspi->state_lock,flags);
	if(wake)complete(&qspi->complete);
	if(!r){
		if(use_irq){
			do{
				r=wait_for_completion_timeout(&qspi->complete,timeout);
			}while(r==EINTR);
		}else r=qspi_wait_poll(qspi,timeout,length);
		flags=spinlock_lock_irqsave(&qspi->state_lock);
		if(r&&__atomic_load_n(&qspi->active,__ATOMIC_ACQUIRE))
			qspi_abort_locked(qspi,r,&wake);
		if(!r)r=qspi->transfer_status;
		qspi->dma_active=false;
		spinlock_unlock_irqrestore(&qspi->state_lock,flags);
		if(wake&&use_irq)complete(&qspi->complete);
	}
	if(dma!=UINT64_MAX)dma_unmap_single(qspi->dev,dma,length,direction);
	return r;
}
