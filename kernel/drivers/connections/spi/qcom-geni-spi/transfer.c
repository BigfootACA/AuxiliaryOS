/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"geni-spi.h"
#include<kernel/core/cmdline.h>
#include<kernel/mm/memory.h>

static bool geni_spi_dma_trace;
REGISTER_CMDLINE(geni_spi_dma_trace){
	.key="geni_spi_dma_trace=",.type=cmd_cb_bool,
	.target.boolean=&geni_spi_dma_trace,.val_len=sizeof(geni_spi_dma_trace),
};

static void geni_spi_map_failed(geni_spi*d,size_t size,dma_direction direction){
	static unsigned reports;
	int error=errno;
	if(__atomic_fetch_add(&reports,1U,__ATOMIC_RELAXED)<16U)
		dev_warn(d->dev,"SPI DMA map failed: direction %u length %zu errno %d (%s)",
			(unsigned)direction,size,error,strerror(error));
	errno=error;
}

static int geni_spi_prepare_internal(
	geni_spi*d,spi_device*spi,spi_transfer*transfer,unsigned bits,uint32_t speed
){
	device*dma_dev=geni_spi_dma_device(d);
	size_t words=geni_spi_word_count(transfer,bits);
	uint32_t command=0,params=0;
	geni_se_xfer_mode mode=GENI_SE_FIFO;
	unsigned index,divider;
	uintn_t flags;
	int r;
	if(!words||words>GENI_SPI_LENGTH_MASK)return ERANGE;
	if((r=geni_spi_config_word(d,bits,spi->mode))!=0)return r;
	if((r=geni_spi_clock_config(d,speed,&index,&divider))!=0)return r;
	if(transfer->len>=GENI_SPI_DMA_MIN){
		if(transfer->tx_buf){
			d->tx_dma=dma_map_single(dma_dev,(void*)transfer->tx_buf,transfer->len,DMA_TO_DEVICE);
			d->tx_mapped=d->tx_dma!=UINT64_MAX;
			if(!d->tx_mapped)geni_spi_map_failed(d,transfer->len,DMA_TO_DEVICE);
		}
		if(transfer->rx_buf){
			d->rx_dma=dma_map_single(dma_dev,transfer->rx_buf,transfer->len,DMA_FROM_DEVICE);
			d->rx_mapped=d->rx_dma!=UINT64_MAX;
			if(!d->rx_mapped)geni_spi_map_failed(d,transfer->len,DMA_FROM_DEVICE);
		}
		if(
			(!transfer->tx_buf||d->tx_mapped)&&
			(!transfer->rx_buf||d->rx_mapped)
		)mode=GENI_SE_DMA;
		else{
			if(d->tx_mapped)dma_unmap_single(dma_dev,d->tx_dma,transfer->len,DMA_TO_DEVICE);
			if(d->rx_mapped)dma_unmap_single(dma_dev,d->rx_dma,transfer->len,DMA_FROM_DEVICE);
			d->tx_mapped=d->rx_mapped=false;
		}
	}
	if((r=geni_se_select_mode(&d->se,mode))!=0){
		if(d->tx_mapped)dma_unmap_single(dma_dev,d->tx_dma,transfer->len,DMA_TO_DEVICE);
		if(d->rx_mapped)dma_unmap_single(dma_dev,d->rx_dma,transfer->len,DMA_FROM_DEVICE);
		d->tx_mapped=d->rx_mapped=false;
		return r;
	}
	if(transfer->tx_buf){
		command|=GENI_SPI_TX_ONLY;
		geni_spi_write(d,SE_SPI_TX_TRANS_LEN,(uint32_t)words);
	}
	if(transfer->rx_buf){
		command|=GENI_SPI_RX_ONLY;
		geni_spi_write(d,SE_SPI_RX_TRANS_LEN,(uint32_t)words);
	}
	if(transfer->next?!transfer->cs_change:transfer->cs_change)
		params|=GENI_SPI_FRAGMENTATION;
	flags=spinlock_lock_irqsave(&d->state_lock);
	d->current=transfer,d->active_mode=mode,d->error=0,d->busy=true;
	d->tx_remaining=transfer->tx_buf?transfer->len:0;
	d->rx_remaining=transfer->rx_buf?transfer->len:0;
	d->tx_dma_done=d->rx_dma_done=false;
	d->clock_index=index,d->clock_divider=divider,d->speed_hz=speed;
	geni_se_setup_m_cmd(&d->se,command,params);
	if(mode==GENI_SE_DMA){
		if(transfer->rx_buf)geni_se_rx_init_dma(&d->se,d->rx_dma,transfer->len);
		if(transfer->tx_buf)geni_se_tx_init_dma(&d->se,d->tx_dma,transfer->len);
	}else if(transfer->tx_buf){
		geni_spi_fill_tx_locked(d);
		if(d->tx_remaining)geni_spi_write(d,SE_GENI_TX_WATERMARK_REG,GENI_SPI_TX_WATERMARK);
	}else geni_spi_write(d,SE_GENI_TX_WATERMARK_REG,0);
	mem_barrier();
	spinlock_unlock_irqrestore(&d->state_lock,flags);
	return 0;
}

static int geni_spi_transfer_internal(
	geni_spi*d,spi_device*spi,spi_transfer*transfer,unsigned bits,uint32_t speed
){
	uintn_t flags;
	uint64_t timeout=geni_spi_timeout_ms(transfer,speed);
	bool use_irq=geni_spi_can_irq(d);
	int r;
	completion_reinit(&d->complete);
	r=geni_spi_prepare_internal(d,spi,transfer,bits,speed);
	if(r)return r;
	if(use_irq){
		do{
			r=wait_for_completion_timeout(&d->complete,timeout);
		}while(r==EINTR);
	}else r=geni_spi_wait_poll(d,timeout);
	flags=spinlock_lock_irqsave(&d->state_lock);
	if(r&&d->busy){
		d->error=r;
		spinlock_unlock_irqrestore(&d->state_lock,flags);
		geni_spi_abort(d);
		flags=spinlock_lock_irqsave(&d->state_lock);
	}
	if(!r)r=d->error;
	spinlock_unlock_irqrestore(&d->state_lock,flags);
	geni_spi_unmap_internal(d,r);
	d->current=NULL;
	return r;
}

static void geni_spi_gpi_callback(void*arg){
	geni_spi*d=arg;
	if(d)complete(&d->complete);
}

int geni_spi_gpi_free_buffers(geni_spi*d){
	device*owner=geni_spi_dma_device(d);
	int r;
	if(d->gpi_tx){
		r=dma_free_coherent_checked(owner,d->gpi_length,d->gpi_tx,d->tx_dma);
		if(r)return r;
		d->gpi_tx=NULL,d->tx_dma=UINT64_MAX;
	}
	if(d->gpi_rx){
		r=dma_free_coherent_checked(owner,d->gpi_length,d->gpi_rx,d->rx_dma);
		if(r)return r;
		d->gpi_rx=NULL,d->rx_dma=UINT64_MAX;
	}
	d->gpi_length=0;
	return 0;
}

int geni_spi_gpi_recover(geni_spi*d){
	int tx,rx=0;
	if(!d->gpi_active)return 0;
	tx=dmaengine_terminate_all(d->tx_channel);
	if(d->rx_channel&&!qcom_gpi_channels_paired(d->tx_channel,d->rx_channel))
		rx=dmaengine_terminate_all(d->rx_channel);
	if(tx||rx)return tx?:rx;
	d->gpi_active=false;
	return 0;
}

static int geni_spi_gpi_reserve_buffers(geni_spi*d,device*owner,size_t length){
	size_t capacity=length>GENI_SPI_GPI_MIN_BUFFER?length:GENI_SPI_GPI_MIN_BUFFER;
	int r;
	if(d->gpi_tx&&d->gpi_rx&&d->gpi_length>=length)return 0;
	if((r=geni_spi_gpi_free_buffers(d))!=0)return r;
	d->gpi_tx=dma_alloc_coherent(owner,capacity,&d->tx_dma);
	if(!d->gpi_tx)return errno?:ENOMEM;
	d->gpi_length=capacity;
	d->gpi_rx=dma_alloc_coherent(owner,capacity,&d->rx_dma);
	if(!d->gpi_rx){
		r=errno?:ENOMEM;
		int cleanup=geni_spi_gpi_free_buffers(d);
		return cleanup?:r;
	}
	return 0;
}

int geni_spi_gpi_alloc_buffers(geni_spi*d,spi_transfer*transfer){
	device*owner=geni_spi_dma_device(d);
	int r;
	if(!owner)return ENODEV;
	if(!transfer||!transfer->len)return EINVAL;
	if(d->gpi_active)return EBUSY;
	if((r=geni_spi_gpi_reserve_buffers(d,owner,transfer->len))!=0)return r;
	if(transfer->tx_buf)memcpy(d->gpi_tx,transfer->tx_buf,transfer->len);
	else memset(d->gpi_tx,0,transfer->len);
	if((r=dma_sync_coherent(owner,d->gpi_tx,d->tx_dma,transfer->len))!=0||
		(transfer->rx_buf&&(r=dma_sync_coherent(owner,d->gpi_rx,d->rx_dma,transfer->len))!=0))
		return r;
	d->gpi_active=true;
	return 0;
}

static int geni_spi_transfer_gpi(
	geni_spi*d,spi_device*spi,spi_transfer*transfer,unsigned bits,uint32_t speed
){
	dma_slave_config config={0};
	gpi_spi_config peripheral={0};
	dma_async_tx_descriptor*tx_desc=NULL,*rx_desc=NULL;
	dma_sg tx_sg={0},rx_sg={0};
	dma_status status=DMA_TX_UNKNOWN;
	dma_cookie_t tx_cookie=DMA_COOKIE_INVALID,rx_cookie=DMA_COOKIE_INVALID;
	device*dma_dev=geni_spi_dma_device(d);
	size_t words=geni_spi_word_count(transfer,bits);
	unsigned index,divider;
	bool retain=false;
	const char*stage="clock configuration";
	int r;
	if(!sched_can_block())return EAGAIN;
	if(!dma_dev)return ENODEV;
	if(!words||words>GENI_SPI_LENGTH_MASK)return ERANGE;
	if(__atomic_load_n(&d->handoff_draining,__ATOMIC_ACQUIRE))return ESHUTDOWN;
	if((r=geni_spi_gpi_recover(d))!=0)return r;
	r=geni_spi_clock_config(d,speed,&index,&divider);
	if(r)goto out;
	stage="payload allocation";
	if((r=geni_spi_gpi_alloc_buffers(d,transfer))!=0)goto out;
	peripheral.set_config=true;
	peripheral.loopback_en=!!(spi->mode&SPI_LOOP);
	peripheral.clock_pol_high=!!(spi->mode&SPI_CPOL);
	peripheral.data_pol_high=!!(spi->mode&SPI_CPHA);
	peripheral.pack_en=true;
	peripheral.word_len=(uint8_t)(bits-GENI_SPI_MIN_WORD_LEN);
	peripheral.fragmentation=transfer->next?!transfer->cs_change:
		transfer->cs_change;
	peripheral.cs=(uint8_t)spi->chip_select;
	peripheral.clk_div=divider,peripheral.clk_src=index;
	peripheral.rx_len=(uint32_t)words;
	if(transfer->tx_buf&&transfer->rx_buf)peripheral.cmd=SPI_DUPLEX;
	else if(transfer->tx_buf)peripheral.cmd=SPI_TX;
	else peripheral.cmd=SPI_RX;
	config.peripheral_config=&peripheral;
	config.peripheral_size=sizeof(peripheral);
	if(transfer->rx_buf){
		config.direction=DMA_DEV_TO_MEM;
		stage="RX configuration";
		if((r=dmaengine_slave_config(d->rx_channel,&config))!=0)goto out;
		rx_sg=(dma_sg){.addr=d->rx_dma,.len=transfer->len};
		stage="RX preparation";
		rx_desc=dmaengine_prep_slave_sg(
			d->rx_channel,&rx_sg,1,DMA_DEV_TO_MEM,
			DMA_PREP_INTERRUPT|DMA_CTRL_ACK
		);
		if(!rx_desc){
			r=EIO;
			goto out;
		}
	}
	if(geni_spi_dma_trace&&d->dma_traces++<8U)
		dev_debug(d->dev,"GPI DMA %s TX PA %#llx IOVA %#llx RX PA %#llx IOVA %#llx bytes %zu",
			dma_dev->id,(unsigned long long)mm_virt_to_phys((uintn_t)d->gpi_tx),
			(unsigned long long)d->tx_dma,
			(unsigned long long)(d->gpi_rx?mm_virt_to_phys((uintn_t)d->gpi_rx):UINTN_MAX),
			(unsigned long long)d->rx_dma,transfer->len);
	config.direction=DMA_MEM_TO_DEV;
	stage="TX configuration";
	if((r=dmaengine_slave_config(d->tx_channel,&config))!=0)goto out;
	tx_sg=(dma_sg){.addr=d->tx_dma,.len=transfer->len};
	stage="TX preparation";
	tx_desc=dmaengine_prep_slave_sg(
		d->tx_channel,&tx_sg,1,DMA_MEM_TO_DEV,
		DMA_PREP_INTERRUPT|DMA_CTRL_ACK
	);
	if(!tx_desc){
		r=EIO;
		goto out;
	}
	tx_desc->callback=geni_spi_gpi_callback,tx_desc->callback_param=d;
	stage="RX submission";
	if(rx_desc)rx_cookie=dmaengine_submit(rx_desc);
	if(rx_desc&&rx_cookie==DMA_COOKIE_INVALID){
		r=EIO;
		goto stop;
	}
	stage="TX submission";
	tx_cookie=dmaengine_submit(tx_desc);
	if(tx_cookie==DMA_COOKIE_INVALID){
		r=EIO;
		goto stop;
	}
	d->current=transfer,d->tx_cookie=tx_cookie,d->rx_cookie=rx_cookie;
	completion_reinit(&d->complete);
	if(rx_desc)dma_async_issue_pending(d->rx_channel);
	dma_async_issue_pending(d->tx_channel);
	stage="completion wait";
	do{
		r=wait_for_completion_timeout(&d->complete,geni_spi_timeout_ms(transfer,speed));
	}while(r==EINTR);
	if(!r){
		stage="TX status";
		status=dmaengine_tx_status(d->tx_channel,tx_cookie,NULL);
		if(status==DMA_TX_ERROR||status==DMA_TX_UNKNOWN)r=EIO;
	}
stop:
	if(r){
		int stopped=geni_spi_gpi_recover(d);
		retain=stopped!=0;
		if(retain)dev_error(d->dev,"GPI DMA cleanup failed (%d), retaining payload buffers",stopped);
	}
out:
	if(r)dev_warn(d->dev,"GPI SPI %s failed: %s (CS %u, %u Hz, %u bits, %zu bytes, status %u, TX/RX %llu/%llu)",
		stage,strerror(r),spi->chip_select,speed,bits,transfer->len,
		(unsigned)status,(unsigned long long)tx_cookie,(unsigned long long)rx_cookie);
	d->current=NULL;
	if(tx_desc&&tx_cookie==DMA_COOKIE_INVALID)
		(void)dmaengine_desc_free(tx_desc);
	if(rx_desc&&rx_cookie==DMA_COOKIE_INVALID)
		(void)dmaengine_desc_free(rx_desc);
	if(!retain){
		if(!r&&transfer->rx_buf)r=dma_sync_coherent(
			dma_dev,d->gpi_rx,d->rx_dma,transfer->len);
		if(!r&&transfer->rx_buf)memcpy(transfer->rx_buf,d->gpi_rx,transfer->len);
		d->gpi_active=false;
	}
	return r;
}

static int geni_spi_transfer_one(
	spi_controller*controller,spi_device*spi,spi_transfer*transfer
){
	geni_spi*d=controller?controller->data:NULL;
	uint32_t speed;
	unsigned bits;
	if(!d||!spi||!transfer)return EINVAL;
	if(!transfer->len)return 0;
	if(!transfer->tx_buf&&!transfer->rx_buf)return EINVAL;
	bits=transfer->bits_per_word?:spi->bits_per_word;
	speed=transfer->speed_hz?:spi->max_speed_hz;
	if(bits<GENI_SPI_MIN_WORD_LEN||bits>32U||!speed)return EINVAL;
	if(d->gpi_mode)return geni_spi_transfer_gpi(d,spi,transfer,bits,speed);
	return geni_spi_transfer_internal(d,spi,transfer,bits,speed);
}

const spi_controller_ops geni_spi_ops={
	.setup=geni_spi_setup,
	.prepare_message=geni_spi_prepare_message,
	.transfer_one=geni_spi_transfer_one,
};
