/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "qup-spi.h"

static uint32_t qup_spi_mmio_read(qup_spi*d,unsigned reg){
	return qup_read(&d->qup,reg);
}

static void qup_spi_mmio_write(qup_spi*d,unsigned reg,uint32_t value){
	qup_write(&d->qup,reg,value);
}

static int qup_spi_mmio_set_state(qup_spi*d,uint32_t state,uint64_t deadline){
	return qup_set_state(&d->qup,state,deadline);
}

static int qup_spi_mmio_reset(qup_spi*d,uint64_t deadline){
	return qup_reset(&d->qup,deadline);
}

const qup_spi_io qup_spi_mmio_io={
	.read=qup_spi_mmio_read,
	.write=qup_spi_mmio_write,
	.set_state=qup_spi_mmio_set_state,
	.reset=qup_spi_mmio_reset,
};

uint32_t qup_spi_read(qup_spi*d,unsigned reg){
	if(!d||!d->io||!d->io->read)return 0;
	return d->io->read(d,reg);
}

void qup_spi_write(qup_spi*d,unsigned reg,uint32_t value){
	if(d&&d->io&&d->io->write)d->io->write(d,reg,value);
}

unsigned qup_spi_word_size(unsigned bits){
	if(bits<QUP_SPI_MIN_BPW||bits>QUP_SPI_MAX_BPW)return 0;
	return (bits+7U)/8U;
}

unsigned qup_spi_word_count(size_t length,unsigned bits){
	unsigned size=qup_spi_word_size(bits);
	if(!size||!length||length%size)return 0;
	return (unsigned)(length/size);
}

int qup_spi_select_mode(qup_spi*d,size_t length,unsigned bits){
	unsigned words;
	if(!d||!d->in_fifo)return EINVAL;
	words=qup_spi_word_count(length,bits);
	if(!words)return EINVAL;
	d->w_size=qup_spi_word_size(bits);
	d->n_words=words;
	d->fifo_mode=words<=d->in_fifo/4U;
	d->mode=d->fifo_mode?QUP_SPI_MODE_FIFO:QUP_SPI_MODE_BLOCK;
	return 0;
}

int qup_spi_apply_speed(qup_spi*d,uint32_t speed){
	int64_t rounded;
	uint64_t actual;
	int r;
	if(!d||!speed||speed>QUP_SPI_MAX_RATE)return EINVAL;
	if(!d->qup.core_clk){
		d->speed_hz=speed;
		return 0;
	}
	rounded=clk_round_rate(d->qup.core_clk,speed);
	if(rounded<=0)rounded=speed;
	if((r=clk_set_rate(d->qup.core_clk,(uint64_t)rounded))!=0)return r;
	actual=clk_get_rate(d->qup.core_clk);
	if(!actual||actual>UINT32_MAX)return EIO;
	d->speed_hz=(uint32_t)actual;
	return qup_set_bandwidth(&d->qup,d->speed_hz,8U);
}

int qup_spi_configure(qup_spi*d,spi_device*spi){
	uint32_t config,iomode,control;
	if(!d||!spi)return EINVAL;
	if(d->fifo_mode){
		qup_spi_write(d,0x208U,d->n_words);
		qup_spi_write(d,0x150U,d->n_words);
		qup_spi_write(d,0x200U,0);
		qup_spi_write(d,0x100U,0);
	}else if(d->mode==QUP_SPI_MODE_BAM){
		qup_spi_write(d,0x200U,d->n_words);
		qup_spi_write(d,0x100U,d->n_words);
		qup_spi_write(d,0x208U,0);
		qup_spi_write(d,0x150U,0);
		qup_spi_write(d,0x200U,d->tx_buf?0:d->n_words);
		qup_spi_write(d,0x100U,0);
	}else{
		qup_spi_write(d,0x200U,d->n_words);
		qup_spi_write(d,0x100U,d->n_words);
		qup_spi_write(d,0x208U,0);
		qup_spi_write(d,0x150U,0);
	}
	iomode=qup_spi_read(d,d->qup.variant->regs->io_mode);
	iomode&=~(QUP_SPI_MODE_MASK|QUP_SPI_INPUT_MODE_MASK|
		QUP_SPI_UNPACK_EN|QUP_SPI_PACK_EN);
	if(d->mode==QUP_SPI_MODE_BAM)iomode|=QUP_SPI_UNPACK_EN|QUP_SPI_PACK_EN;
	iomode|=d->mode<<QUP_SPI_MODE_SHIFT_OUTPUT;
	iomode|=d->mode<<QUP_SPI_MODE_SHIFT_INPUT;
	qup_spi_write(d,d->qup.variant->regs->io_mode,iomode);
	control=qup_spi_read(d,QUP_SPI_IO_CONTROL);
	control&=~(QUP_SPI_IO_CLK_IDLE_HIGH|QUP_SPI_IO_CS_SELECT_MASK|
		QUP_SPI_IO_CS_N_POLARITY_0);
	if(spi->mode&SPI_CPOL)control|=QUP_SPI_IO_CLK_IDLE_HIGH;
	control|=QUP_SPI_IO_CS_SELECT(spi->chip_select);
	if(spi->mode&SPI_CS_HIGH)control|=QUP_SPI_IO_CS_N_POLARITY_0;
	d->io_control=control;
	qup_spi_write(d,QUP_SPI_IO_CONTROL,control);
	config=qup_spi_read(d,QUP_SPI_CONFIG);
	config&=~(QUP_SPI_CONFIG_LOOPBACK|QUP_SPI_CONFIG_INPUT_FIRST|
		QUP_SPI_CONFIG_HS_MODE);
	if(spi->mode&SPI_LOOP)config|=QUP_SPI_CONFIG_LOOPBACK;
	if(!(spi->mode&SPI_CPHA))config|=QUP_SPI_CONFIG_INPUT_FIRST;
	if(d->speed_hz>=QUP_SPI_HS_MIN_RATE&&!(spi->mode&SPI_LOOP))
		config|=QUP_SPI_CONFIG_HS_MODE;
	qup_spi_write(d,QUP_SPI_CONFIG,config);
	config=qup_spi_read(d,d->qup.variant->regs->config);
	config&=~(QUP_SPI_CONFIG_NO_INPUT|QUP_SPI_CONFIG_NO_OUTPUT|
		QUP_SPI_CONFIG_N_MASK);
	if(d->mode==QUP_SPI_MODE_BAM){
		if(!d->tx_buf)config|=QUP_SPI_CONFIG_NO_OUTPUT;
		if(!d->rx_buf)config|=QUP_SPI_CONFIG_NO_INPUT;
	}
	config|=((d->bits_per_word-1U)&QUP_SPI_CONFIG_N_MASK);
	config|=QUP_SPI_CONFIG_SPI_MODE;
	qup_spi_write(d,d->qup.variant->regs->config,config);
	qup_spi_write(d,d->qup.variant->regs->operational_mask,
		d->mode==QUP_SPI_MODE_BAM?QUP_SPI_BAM_IRQ_MASK:0);
	return 0;
}

static void qup_spi_read_fifo_locked(qup_spi*d,unsigned words){
	while(words--){
		uint32_t word=qup_spi_read(d,0x218U);
		unsigned bytes;
		if(d->rx_bytes>=d->rx_expected)break;
		bytes=MIN(d->rx_expected-d->rx_bytes,d->w_size);
		for(unsigned i=0;i<bytes;i++){
			unsigned shift=8U*(d->w_size-i-1U);
			if(d->rx_buf)d->rx_buf[d->rx_bytes]=(uint8_t)(word>>shift);
			d->rx_bytes++;
		}
	}
}

static void qup_spi_read_locked(qup_spi*d){
	unsigned remainder;
	unsigned words_per_block=d->in_block/4U;
	unsigned words;
	uint32_t flags;
	remainder=(d->rx_expected-d->rx_bytes+d->w_size-1U)/d->w_size;
	do{
		qup_spi_write(d,d->qup.variant->regs->operational,
			QUP_SPI_OP_IN_SERVICE);
		if(!remainder)break;
		if(d->mode==QUP_SPI_MODE_BLOCK)
			words=MIN(remainder,words_per_block);
		else{
			flags=qup_spi_read(d,d->qup.variant->regs->operational);
			if(!(flags&QUP_SPI_OP_IN_FIFO_NOT_EMPTY))break;
			words=1;
		}
		qup_spi_read_fifo_locked(d,words);
		remainder-=MIN(remainder,words);
		if(d->mode==QUP_SPI_MODE_BLOCK){
			flags=qup_spi_read(d,d->qup.variant->regs->operational);
			if(!(flags&QUP_SPI_OP_IN_BLOCK_READ_REQ))break;
		}
	}while(remainder);
}

static void qup_spi_write_fifo_locked(qup_spi*d,unsigned words){
	while(words--){
		uint32_t word=0;
		unsigned bytes;
		if(d->tx_bytes>=d->tx_expected)break;
		bytes=MIN(d->tx_expected-d->tx_bytes,d->w_size);
		for(unsigned i=0;i<bytes;i++){
			unsigned shift=8U*(3U-i);
			uint32_t data=d->tx_buf?d->tx_buf[d->tx_bytes+i]:0;
			word|=data<<shift;
		}
		d->tx_bytes+=bytes;
		qup_spi_write(d,0x110U,word);
	}
}

static void qup_spi_write_locked(qup_spi*d){
	unsigned remainder;
	unsigned words_per_block=d->out_block/4U;
	unsigned words;
	uint32_t flags;
	remainder=(d->tx_expected-d->tx_bytes+d->w_size-1U)/d->w_size;
	do{
		qup_spi_write(d,d->qup.variant->regs->operational,
			QUP_SPI_OP_OUT_SERVICE);
		if(!remainder)return;
		if(d->mode==QUP_SPI_MODE_BLOCK)
			words=MIN(remainder,words_per_block);
		else{
			flags=qup_spi_read(d,d->qup.variant->regs->operational);
			if(flags&QUP_SPI_OP_OUT_FIFO_FULL)break;
			words=1;
		}
		qup_spi_write_fifo_locked(d,words);
		remainder-=MIN(remainder,words);
		if(d->mode==QUP_SPI_MODE_BLOCK){
			flags=qup_spi_read(d,d->qup.variant->regs->operational);
			if(!(flags&QUP_SPI_OP_OUT_BLOCK_WRITE_REQ))break;
		}
	}while(remainder);
}

static bool qup_spi_data_pending(qup_spi*d){
	return d->tx_bytes<d->tx_expected||d->rx_bytes<d->rx_expected;
}

static bool qup_spi_service_locked(qup_spi*d){
	uint32_t operational,qup_error,spi_error;
	operational=qup_spi_read(d,d->qup.variant->regs->operational);
	qup_error=qup_spi_read(d,d->qup.variant->regs->error_flags);
	spi_error=qup_spi_read(d,QUP_SPI_ERROR_FLAGS);
	qup_error&=QUP_SPI_QUP_ERROR_MASK;
	spi_error&=QUP_SPI_ERROR_MASK;
	if(qup_error)qup_spi_write(d,d->qup.variant->regs->error_flags,qup_error);
	if(spi_error)qup_spi_write(d,QUP_SPI_ERROR_FLAGS,spi_error);
	if(qup_error||spi_error){
		d->error=EIO;
		d->done=true;
		return true;
	}
	if(operational&QUP_SPI_OP_IN_SERVICE)qup_spi_read_locked(d);
	if(operational&QUP_SPI_OP_OUT_SERVICE)qup_spi_write_locked(d);
	if(!qup_spi_data_pending(d))d->done=true;
	return d->done;
}

int qup_spi_setup(spi_device*spi){
	qup_spi*d;
	unsigned bits;
	if(!spi||!spi->controller||!(d=spi->controller->data))return EINVAL;
	bits=spi->bits_per_word?:8U;
	if(bits<QUP_SPI_MIN_BPW||bits>QUP_SPI_MAX_BPW)return ENOTSUP;
	if(!spi->max_speed_hz||spi->max_speed_hz>d->controller.max_speed_hz)
		return EINVAL;
	if(spi->mode&~(SPI_CPOL|SPI_CPHA|SPI_CS_HIGH|SPI_LOOP))return ENOTSUP;
	if((spi->mode&SPI_CS_HIGH)&&spi->chip_select)return ENOTSUP;
	return 0;
}

int qup_spi_prepare_message(spi_controller*ctlr,spi_message*message){
	qup_spi*d;
	uint32_t control;
	if(!ctlr||!(d=ctlr->data)||!message||!message->spi)return EINVAL;
	d->spi=message->spi;
	control=qup_spi_read(d,QUP_SPI_IO_CONTROL);
	control&=~(QUP_SPI_IO_CS_SELECT_MASK|QUP_SPI_IO_CS_N_POLARITY_0);
	control|=QUP_SPI_IO_CS_SELECT(message->spi->chip_select);
	if(message->spi->mode&SPI_CS_HIGH)control|=QUP_SPI_IO_CS_N_POLARITY_0;
	d->io_control=control;
	qup_spi_write(d,QUP_SPI_IO_CONTROL,control);
	return 0;
}

void qup_spi_set_cs(spi_device*spi,bool active){
	qup_spi*d;
	uint32_t control;
	bool force;
	if(!spi||!spi->controller||!(d=spi->controller->data)||!d->io)return;
	force=(spi->mode&SPI_CS_HIGH)?active:!active;
	control=qup_spi_read(d,QUP_SPI_IO_CONTROL);
	if(force)control|=QUP_SPI_IO_FORCE_CS;
	else control&=~QUP_SPI_IO_FORCE_CS;
	d->io_control=control;
	qup_spi_write(d,QUP_SPI_IO_CONTROL,control);
}

bool qup_spi_irq_handler(unsigned irq,void*arg){
	qup_spi*d=arg;
	uintn_t flags;
	bool handled;
	(void)irq;
	if(!d||!d->io)return false;
	flags=spinlock_lock_irqsave(&d->state_lock);
	handled=qup_spi_service_locked(d);
	spinlock_unlock_irqrestore(&d->state_lock,flags);
	return handled;
}

static int qup_spi_wait(qup_spi*d,uint64_t deadline){
	unsigned spins=QUP_SPI_POLL_SPINS;
	bool can_block=sched_can_block();
	uintn_t flags;
	for(;;){
		flags=spinlock_lock_irqsave(&d->state_lock);
		qup_spi_service_locked(d);
		spinlock_unlock_irqrestore(&d->state_lock,flags);
		if(d->done)return d->error;
		if(timer_read_milliseconds()>=deadline)return ETIMEDOUT;
		if(can_block)task_msleep(1);
		else if(!--spins)return ETIMEDOUT;
		else cpu_relax();
	}
}

int qup_spi_transfer_one(
	spi_controller*controller,spi_device*spi,spi_transfer*transfer
){
	qup_spi*d;
	qup_spi_dma_plan plan={0};
	uint32_t speed;
	unsigned bits,words,chunk,offset=0;
	uint64_t deadline;
	int r;
	if(!controller||!(d=controller->data)||!spi||!transfer)return EINVAL;
	if(!transfer->len)return 0;
	if(!transfer->tx_buf&&!transfer->rx_buf)return EINVAL;
	if(!d->io||!d->io->reset||!d->io->set_state)return ENODEV;
	bits=transfer->bits_per_word?:spi->bits_per_word;
	speed=transfer->speed_hz?:spi->max_speed_hz;
	if(bits<QUP_SPI_MIN_BPW||bits>QUP_SPI_MAX_BPW||!speed)return EINVAL;
	if(controller->max_speed_hz&&speed>controller->max_speed_hz)return EINVAL;
	if(controller->min_speed_hz&&speed<controller->min_speed_hz)return EINVAL;
	if((spi->mode&SPI_CS_HIGH)&&spi->chip_select)return ENOTSUP;
	if((spi->mode&SPI_LOOP)&&transfer->len>d->in_fifo)return EIO;
	words=qup_spi_word_count(transfer->len,bits);
	if(!words)return EINVAL;
	d->spi=spi;
	d->bits_per_word=bits;
	d->w_size=qup_spi_word_size(bits);
	if((r=qup_spi_apply_speed(d,speed))!=0)return r;
	while(offset<words){
		chunk=MIN(words-offset,QUP_SPI_MAX_XFER/d->w_size);
		deadline=timer_read_milliseconds()+d->timeout_ms;
		d->tx_bytes=d->rx_bytes=0;
		d->tx_expected=d->rx_expected=chunk*d->w_size;
		d->tx_buf=transfer->tx_buf?
			(const uint8_t*)transfer->tx_buf+(size_t)offset*d->w_size:NULL;
		d->rx_buf=transfer->rx_buf?
			(uint8_t*)transfer->rx_buf+(size_t)offset*d->w_size:NULL;
		if((r=qup_spi_select_transfer_mode(
			d,(size_t)chunk*d->w_size,bits))!=0)return r;
		if(d->use_dma&&qup_spi_dma_map(d,(void*)d->tx_buf,d->rx_buf,
			(size_t)chunk*d->w_size,&plan)!=0){
			d->use_dma=false;
			d->mode=QUP_SPI_MODE_BLOCK;
		}
		d->done=false;
		d->error=0;
		if((r=d->io->reset(d,deadline))!=0)goto fail;
		if((r=qup_spi_configure(d,spi))!=0)goto fail;
		if(d->use_dma){
			r=qup_spi_dma_xfer(d,&plan,deadline);
			qup_spi_dma_plan_free(d,&plan);
		}else{
			if((r=d->io->set_state(d,QUP_RUN_STATE,deadline))!=0)
				goto fail;
			if((r=d->io->set_state(d,QUP_PAUSE_STATE,deadline))!=0)
				goto fail;
			if(d->fifo_mode)qup_spi_write_locked(d);
			if((r=d->io->set_state(d,QUP_RUN_STATE,deadline))!=0)
				goto fail;
			r=qup_spi_wait(d,deadline);
			(void)d->io->set_state(d,QUP_RESET_STATE,
				timer_read_milliseconds()+d->timeout_ms);
		}
		if(r)return r;
		offset+=chunk;
	}
	return 0;
fail:
	qup_spi_dma_plan_free(d,&plan);
	return r;
}
