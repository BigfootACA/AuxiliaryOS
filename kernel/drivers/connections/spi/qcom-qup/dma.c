/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "qup-spi.h"

static dma_addr_t qup_spi_dma_map_default(
	qup_spi*d,void*cpu,size_t len,dma_direction dir
){
	return dma_map_single(d->dev,cpu,len,dir);
}

static void qup_spi_dma_unmap_default(
	qup_spi*d,dma_addr_t addr,size_t len,dma_direction dir
){
	dma_unmap_single(d->dev,addr,len,dir);
}

static dma_async_tx_descriptor*qup_spi_dma_prep_default(
	qup_spi*d,dma_chan*chan,const dma_sg*sg,unsigned count,
	dma_transfer_direction direction,unsigned flags
){
	(void)d;
	return dmaengine_prep_slave_sg(chan,sg,count,direction,flags);
}

static dma_cookie_t qup_spi_dma_submit_default(
	qup_spi*d,dma_async_tx_descriptor*desc
){
	(void)d;
	return dmaengine_submit(desc);
}

static void qup_spi_dma_issue_default(qup_spi*d,dma_chan*chan){
	(void)d;
	dma_async_issue_pending(chan);
}

static int qup_spi_dma_terminate_default(qup_spi*d,dma_chan*chan){
	(void)d;
	return dmaengine_terminate_all(chan);
}

static int qup_spi_dma_config_default(
	qup_spi*d,dma_chan*chan,const dma_slave_config*config
){
	(void)d;
	return dmaengine_slave_config(chan,config);
}

static int qup_spi_dma_free_default(
	qup_spi*d,dma_async_tx_descriptor*desc
){
	(void)d;
	return dmaengine_desc_free(desc);
}

static const qup_spi_dma_ops qup_spi_dma_default={
	.map=qup_spi_dma_map_default,
	.unmap=qup_spi_dma_unmap_default,
	.prep=qup_spi_dma_prep_default,
	.submit=qup_spi_dma_submit_default,
	.issue=qup_spi_dma_issue_default,
	.terminate=qup_spi_dma_terminate_default,
	.config=qup_spi_dma_config_default,
	.free_desc=qup_spi_dma_free_default,
};

static const qup_spi_dma_ops*qup_spi_dma_ops_get(qup_spi*d){
	return d&&d->dma_ops?d->dma_ops:&qup_spi_dma_default;
}

int qup_spi_bam_configure(qup_spi*d){
	const qup_spi_dma_ops*ops;
	dma_slave_config tx={0},rx={0};
	uint64_t base;
	int r;
	if(!d||!d->qup.dev||!d->qup.dev->res||!d->tx_channel||!d->rx_channel)
		return EINVAL;
	if(!(ops=qup_spi_dma_ops_get(d))||!ops->config)return ENODEV;
	base=d->qup.dev->res->real;
	if(base>UINT64_MAX-QUP_SPI_INPUT_FIFO)return EOVERFLOW;
	rx.direction=DMA_DEV_TO_MEM;
	rx.src_addr=base+QUP_SPI_INPUT_FIFO;
	rx.src_maxburst=d->in_block;
	tx.direction=DMA_MEM_TO_DEV;
	tx.dst_addr=base+QUP_SPI_OUTPUT_FIFO;
	tx.dst_maxburst=d->out_block;
	if((r=ops->config(d,d->rx_channel,&rx))!=0)return r;
	return ops->config(d,d->tx_channel,&tx);
}

int qup_spi_bam_init(qup_spi*d){
	of_phandle_args args;
	int r;
	if(!d||!d->dev)return EINVAL;
	if(d->dma_enabled)return 0;
	r=of_parse_phandle_with_args(
		&d->dev->of,"dmas","#dma-cells",0,&args);
	if(r==-FDT_ERR_NOTFOUND)return 0;
	if(r)return EINVAL;
	if(!d->tx_channel){
		d->tx_channel=dma_request_chan(d->dev,"tx");
		if(!d->tx_channel)return EPROBE_DEFER;
	}
	if(!d->rx_channel){
		d->rx_channel=dma_request_chan(d->dev,"rx");
		if(!d->rx_channel){
			dma_release_chan(d->tx_channel);
			d->tx_channel=NULL;
			return EPROBE_DEFER;
		}
	}
	if((r=qup_spi_bam_configure(d))!=0){
		dma_release_chan(d->rx_channel);
		dma_release_chan(d->tx_channel);
		d->rx_channel=d->tx_channel=NULL;
		return r;
	}
	d->dma_enabled=true;
	return 0;
}

static void qup_spi_dma_wait_retire(qup_spi*d,qup_spi_dma_wait*wait){
	uintn_t flags;
	if(!d||!wait)return;
	flags=spinlock_lock_irqsave(&d->state_lock);
	wait->active=false;
	wait->next=d->dma_stale;
	d->dma_stale=wait;
	spinlock_unlock_irqrestore(&d->state_lock,flags);
}

static void qup_spi_dma_wait_free_all(qup_spi*d){
	qup_spi_dma_wait*wait;
	if(!d)return;
	while((wait=d->dma_stale)){
		d->dma_stale=wait->next;
		free(wait);
	}
}

void qup_spi_bam_release(qup_spi*d){
	const qup_spi_dma_ops*ops;
	qup_spi_dma_wait*wait;
	if(!d)return;
	if((wait=d->dma_wait)){
		d->dma_wait=NULL;
		qup_spi_dma_wait_retire(d,wait);
	}
	ops=qup_spi_dma_ops_get(d);
	if(d->tx_channel&&ops->terminate)(void)ops->terminate(d,d->tx_channel);
	if(d->rx_channel&&ops->terminate)(void)ops->terminate(d,d->rx_channel);
	qup_spi_dma_wait_free_all(d);
	if(d->rx_channel)dma_release_chan(d->rx_channel);
	if(d->tx_channel)dma_release_chan(d->tx_channel);
	d->rx_channel=d->tx_channel=NULL;
	d->dma_enabled=false;
	d->use_dma=false;
}

bool qup_spi_bam_should_use(qup_spi*d,size_t length,unsigned bits){
	unsigned words;
	if(!d||!d->dma_enabled||!d->tx_channel||!d->rx_channel)return false;
	if(!d->tx_buf&&!d->rx_buf)return false;
	if(d->spi&&(d->spi->mode&SPI_LOOP))return false;
	words=qup_spi_word_count(length,bits);
	if(!words||words<=d->in_fifo/4U)return false;
	if(d->tx_buf&&
		((uintptr_t)d->tx_buf&(QUP_SPI_DMA_ALIGNMENT-1U)))return false;
	if(d->rx_buf&&
		((uintptr_t)d->rx_buf&(QUP_SPI_DMA_ALIGNMENT-1U)))return false;
	return true;
}

int qup_spi_select_transfer_mode(qup_spi*d,size_t length,unsigned bits){
	int r;
	if((r=qup_spi_select_mode(d,length,bits))!=0)return r;
	d->use_dma=false;
	if(!d->fifo_mode&&qup_spi_bam_should_use(d,length,bits)){
		d->mode=QUP_SPI_MODE_BAM;
		d->use_dma=true;
	}
	return 0;
}

void qup_spi_dma_plan_free(qup_spi*d,qup_spi_dma_plan*plan){
	const qup_spi_dma_ops*ops;
	if(!plan)return;
	ops=qup_spi_dma_ops_get(d);
	if(plan->tx.mapped&&ops->unmap)
		ops->unmap(d,plan->tx.addr,plan->tx.len,plan->tx.dir);
	if(plan->rx.mapped&&ops->unmap)
		ops->unmap(d,plan->rx.addr,plan->rx.len,plan->rx.dir);
	memzero(plan,sizeof(*plan));
}

static int qup_spi_dma_map_one(qup_spi*d,qup_spi_dma_buf*buf){
	const qup_spi_dma_ops*ops=qup_spi_dma_ops_get(d);
	if(!buf->cpu||!buf->len)return 0;
	if(!ops->map)return ENODEV;
	buf->addr=ops->map(d,buf->cpu,buf->len,buf->dir);
	if(buf->addr==UINT64_MAX)return EIO;
	buf->mapped=true;
	return 0;
}

int qup_spi_dma_map(
	qup_spi*d,void*tx,void*rx,size_t length,qup_spi_dma_plan*plan
){
	int r;
	if(!d||!length||!plan)return EINVAL;
	memzero(plan,sizeof(*plan));
	plan->tx=(qup_spi_dma_buf){
		.cpu=(void*)tx,.len=length,.dir=DMA_TO_DEVICE,
	};
	plan->rx=(qup_spi_dma_buf){
		.cpu=rx,.len=length,.dir=DMA_FROM_DEVICE,
	};
	if((r=qup_spi_dma_map_one(d,&plan->tx))!=0)goto fail;
	if((r=qup_spi_dma_map_one(d,&plan->rx))!=0)goto fail;
	plan->tx_sg.addr=plan->tx.addr;
	plan->tx_sg.len=plan->tx.len;
	plan->rx_sg.addr=plan->rx.addr;
	plan->rx_sg.len=plan->rx.len;
	return 0;
fail:
	qup_spi_dma_plan_free(d,plan);
	return r;
}

static void qup_spi_dma_done(void*arg){
	qup_spi_dma_wait*wait=arg;
	qup_spi*d;
	uintn_t flags;
	if(!wait||!(d=wait->d))return;
	flags=spinlock_lock_irqsave(&d->state_lock);
	if(wait->active&&wait->done<wait->expected){
		wait->done++;
		if(wait->done==wait->expected)complete(&wait->complete);
	}
	spinlock_unlock_irqrestore(&d->state_lock,flags);
}

static unsigned qup_spi_dma_remaining(uint64_t deadline){
	uint64_t now=timer_read_milliseconds();
	if(now>=deadline)return 0;
	return (unsigned)MIN(deadline-now,(uint64_t)UINT_MAX);
}

int qup_spi_dma_xfer(
	qup_spi*d,qup_spi_dma_plan*plan,uint64_t deadline
){
	const qup_spi_dma_ops*ops;
	dma_async_tx_descriptor*rxd=NULL,*txd=NULL;
	qup_spi_dma_wait*wait=NULL;
	unsigned timeout;
	uint32_t qup_error,spi_error;
	bool rx_submitted=false,tx_submitted=false;
	bool quiesced=true;
	int r=0,cleanup_r=0;
	if(!d||!plan)return EINVAL;
	if(!(ops=qup_spi_dma_ops_get(d))||!ops->prep||!ops->submit||
		!ops->issue)return EINVAL;
	if(!plan->tx.mapped&&!plan->rx.mapped)return EINVAL;
	if(!(wait=zalloc(sizeof(*wait))))return ENOMEM;
	wait->d=d;
	wait->expected=(plan->rx.mapped?1U:0U)+(plan->tx.mapped?1U:0U);
	wait->active=true;
	completion_init(&wait->complete,"qcom-qup-spi-dma");
	d->dma_wait=wait;
	if(plan->rx.mapped){
		rxd=ops->prep(d,d->rx_channel,&plan->rx_sg,1,
			DMA_DEV_TO_MEM,DMA_PREP_INTERRUPT);
		if(!rxd){
			r=EIO;
			goto out;
		}
		rxd->callback=qup_spi_dma_done;
		rxd->callback_param=wait;
	}
	if(plan->tx.mapped){
		txd=ops->prep(d,d->tx_channel,&plan->tx_sg,1,
			DMA_MEM_TO_DEV,DMA_PREP_INTERRUPT|DMA_PREP_FENCE);
		if(!txd){
			r=EIO;
			goto out;
		}
		txd->callback=qup_spi_dma_done;
		txd->callback_param=wait;
	}
	if((r=d->io->set_state(d,QUP_RUN_STATE,deadline))!=0)goto out;
	if(rxd){
		if(ops->submit(d,rxd)==DMA_COOKIE_INVALID){
			r=EIO;
			goto stop;
		}
		rx_submitted=true;
		ops->issue(d,d->rx_channel);
	}
	if(txd){
		if(ops->submit(d,txd)==DMA_COOKIE_INVALID){
			r=EIO;
			goto stop;
		}
		tx_submitted=true;
		ops->issue(d,d->tx_channel);
	}
	for(;;){
		timeout=qup_spi_dma_remaining(deadline);
		if(!timeout){
			r=ETIMEDOUT;
			break;
		}
		r=wait_for_completion_timeout(&wait->complete,timeout);
		if(r!=EINTR)break;
	}
	if(r)goto stop;
	qup_error=qup_spi_read(d,d->qup.variant->regs->error_flags)&
		QUP_SPI_QUP_ERROR_MASK;
	spi_error=qup_spi_read(d,QUP_SPI_ERROR_FLAGS)&QUP_SPI_ERROR_MASK;
	if(qup_error)qup_spi_write(d,d->qup.variant->regs->error_flags,qup_error);
	if(spi_error)qup_spi_write(d,QUP_SPI_ERROR_FLAGS,spi_error);
	if(qup_error||spi_error){
		r=EIO;
		goto stop;
	}
	d->tx_bytes=d->tx_expected;
	d->rx_bytes=d->rx_expected;
	goto out;
stop:
	if(d->tx_channel&&(!ops->terminate||ops->terminate(d,d->tx_channel)))quiesced=false;
	if(d->rx_channel&&(!ops->terminate||ops->terminate(d,d->rx_channel)))quiesced=false;
out:
	if(r&&rxd&&!rx_submitted){
		int cleanup=ops->free_desc?ops->free_desc(d,rxd):ENOTSUP;
		if(cleanup&&!cleanup_r)cleanup_r=cleanup;
	}
	if(r&&txd&&!tx_submitted){
		int cleanup=ops->free_desc?ops->free_desc(d,txd):ENOTSUP;
		if(cleanup&&!cleanup_r)cleanup_r=cleanup;
	}
	if(cleanup_r)r=cleanup_r;
	if(d->io&&d->io->set_state)
		(void)d->io->set_state(d,QUP_RESET_STATE,
			timer_read_milliseconds()+d->timeout_ms);
	d->dma_wait=NULL;
	if(r&&!quiesced)qup_spi_dma_wait_retire(d,wait);
	else free(wait);
	qup_spi_dma_plan_free(d,plan);
	return r;
}
