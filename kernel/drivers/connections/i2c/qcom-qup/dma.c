/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "qup-i2c.h"

/* No smaller than any data cache line these controllers sit behind. */
#define QUP_I2C_BAM_TAIL_ALLOC 128U

static dma_addr_t qup_i2c_dma_map(
	qup_i2c*d,void*cpu,size_t len,dma_direction dir
){
	return dma_map_single(d->dev,cpu,len,dir);
}

static void qup_i2c_dma_unmap(
	qup_i2c*d,dma_addr_t addr,size_t len,dma_direction dir
){
	dma_unmap_single(d->dev,addr,len,dir);
}

static dma_async_tx_descriptor*qup_i2c_dma_prep(
	qup_i2c*d,dma_chan*chan,const dma_sg*sg,unsigned count,
	dma_transfer_direction direction,unsigned flags
){
	(void)d;
	return dmaengine_prep_slave_sg(chan,sg,count,direction,flags);
}

static dma_cookie_t qup_i2c_dma_submit(
	qup_i2c*d,dma_async_tx_descriptor*desc
){
	(void)d;
	return dmaengine_submit(desc);
}

static void qup_i2c_dma_issue(qup_i2c*d,dma_chan*chan){
	(void)d;
	dma_async_issue_pending(chan);
}

static int qup_i2c_dma_terminate(qup_i2c*d,dma_chan*chan){
	(void)d;
	return dmaengine_terminate_all(chan);
}

static int qup_i2c_dma_free_desc(qup_i2c*controller,dma_async_tx_descriptor*desc){
	(void)controller;
	return dmaengine_desc_free(desc);
}

static const qup_i2c_dma_ops qup_i2c_dma_default={
	.map=qup_i2c_dma_map,
	.unmap=qup_i2c_dma_unmap,
	.prep=qup_i2c_dma_prep,
	.submit=qup_i2c_dma_submit,
	.issue=qup_i2c_dma_issue,
	.terminate=qup_i2c_dma_terminate,
	.free_desc=qup_i2c_dma_free_desc,
};

static const qup_i2c_dma_ops*qup_i2c_dma_ops_get(qup_i2c*d){
	return d&&d->dma_ops?d->dma_ops:&qup_i2c_dma_default;
}

int qup_i2c_bam_init(qup_i2c*d){
	of_phandle_args args;
	int r;
	if(!d||!d->dev)return EINVAL;
	if(d->dma_enabled)return 0;
	r=of_parse_phandle_with_args(
		&d->dev->of,"dmas","#dma-cells",0,&args);
	if(r==ENOENT)return 0;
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
	d->dma_enabled=true;
	return 0;
}

void qup_i2c_bam_release(qup_i2c*d){
	if(!d)return;
	if(d->rx_channel)dma_release_chan(d->rx_channel);
	if(d->tx_channel)dma_release_chan(d->tx_channel);
	d->rx_channel=NULL;
	d->tx_channel=NULL;
	d->dma_enabled=false;
}

bool qup_i2c_bam_should_use(qup_i2c*d,i2c_msg*msgs,int count){
	size_t total=0;
	if(!d||!d->dma_enabled||!d->tx_channel||!d->rx_channel||!msgs||count<=0)
		return false;
	for(int i=0;i<count;i++){
		if(msgs[i].flags&I2C_M_RECV_LEN)return false;
		total+=msgs[i].len;
	}
	return total>MAX(d->out_fifo,d->in_fifo);
}

static void qup_i2c_bam_add(
	qup_i2c_dma_buf*bufs,unsigned*count,void*cpu,size_t len,
	dma_direction dir
){
	bufs[*count].cpu=cpu;
	bufs[*count].len=len;
	bufs[*count].dir=dir;
	(*count)++;
}

void qup_i2c_bam_plan_free(qup_i2c*d,qup_i2c_bam_plan*plan,bool unmap){
	const qup_i2c_dma_ops*ops=qup_i2c_dma_ops_get(d);
	if(!plan)return;
	if(unmap&&ops&&ops->unmap){
		for(unsigned i=0;i<plan->tx_count;i++)
			if(plan->tx[i].mapped)
				ops->unmap(d,plan->tx[i].addr,plan->tx[i].len,
					plan->tx[i].dir);
		for(unsigned i=0;i<plan->rx_count;i++)
			if(plan->rx[i].mapped)
				ops->unmap(d,plan->rx[i].addr,plan->rx[i].len,
					plan->rx[i].dir);
	}
	free(plan->tx);
	free(plan->rx);
	free(plan->tx_sg);
	free(plan->rx_sg);
	free(plan->tags);
	free(plan->rx_scratch);
	free(plan->tail);
	free(plan->rx_tail);
	memzero(plan,sizeof(*plan));
}

static int qup_i2c_bam_map_plan(qup_i2c*d,qup_i2c_bam_plan*plan){
	const qup_i2c_dma_ops*ops=qup_i2c_dma_ops_get(d);
	if(!ops||!ops->map||!ops->unmap)return ENODEV;
	for(unsigned i=0;i<plan->tx_count;i++){
		plan->tx[i].addr=ops->map(
			d,plan->tx[i].cpu,plan->tx[i].len,plan->tx[i].dir);
		if(plan->tx[i].addr==UINT64_MAX)return EIO;
		plan->tx[i].mapped=true;
		plan->tx_sg[i]=(dma_sg){
			.addr=plan->tx[i].addr,.len=plan->tx[i].len,
		};
	}
	for(unsigned i=0;i<plan->rx_count;i++){
		plan->rx[i].addr=ops->map(
			d,plan->rx[i].cpu,plan->rx[i].len,plan->rx[i].dir);
		if(plan->rx[i].addr==UINT64_MAX)return EIO;
		plan->rx[i].mapped=true;
		plan->rx_sg[i]=(dma_sg){
			.addr=plan->rx[i].addr,.len=plan->rx[i].len,
		};
	}
	return 0;
}

int qup_i2c_bam_plan_build(
	qup_i2c*d,i2c_msg*msgs,int count,qup_i2c_bam_plan*plan
){
	unsigned tag_size=0,rx_scratch=0,tx_count=0,rx_count=0;
	unsigned tag_pos=0,scratch_pos=0,tx_pos=0,rx_pos=0;
	bool have_rx=false;
	int r;
	if(!d||!msgs||count<=0||!plan)return EINVAL;
	memzero(plan,sizeof(*plan));
	for(int i=0;i<count;i++){
		i2c_msg*msg=&msgs[i];
		unsigned blocks;
		if(!msg->len)return EINVAL;
		blocks=(msg->len+QUP_I2C_BAM_READ_LIMIT-1U)/
			QUP_I2C_BAM_READ_LIMIT;
		tag_size+=blocks*QUP_I2C_MAX_TAGS;
		if(msg->flags&I2C_M_RD){
			tx_count+=blocks;
			rx_count+=blocks*2U;
			rx_scratch+=blocks*2U;
			have_rx=true;
		}else tx_count+=blocks*2U;
	}
	tx_count++;
	if(have_rx)rx_count++;
	plan->tx_count=tx_count;
	plan->rx_count=rx_count;
	plan->tags=zalloc(tag_size?tag_size:1U);
	plan->rx_scratch=zalloc(rx_scratch?rx_scratch:1U);
	plan->tx=zalloc((tx_count?tx_count:1U)*sizeof(*plan->tx));
	plan->rx=zalloc((rx_count?rx_count:1U)*sizeof(*plan->rx));
	plan->tx_sg=zalloc((tx_count?tx_count:1U)*sizeof(*plan->tx_sg));
	plan->rx_sg=zalloc((rx_count?rx_count:1U)*sizeof(*plan->rx_sg));
	/* A cache line each, shared with nothing that is written while they are mapped. */
	plan->tail=zalloc(QUP_I2C_BAM_TAIL_ALLOC);
	plan->rx_tail=zalloc(QUP_I2C_BAM_TAIL_ALLOC);
	if(!plan->tags||!plan->rx_scratch||!plan->tx||!plan->rx||
		!plan->tx_sg||!plan->rx_sg||!plan->tail||!plan->rx_tail){
		r=ENOMEM;
		goto fail;
	}
	for(int i=0;i<count;i++){
		i2c_msg*msg=&msgs[i];
		unsigned blocks=(msg->len+QUP_I2C_BAM_READ_LIMIT-1U)/
			QUP_I2C_BAM_READ_LIMIT;
		for(unsigned pos=0;pos<blocks;pos++){
			unsigned length;
			int tags=qup_i2c_build_tags_bam(
				msg,pos,blocks,i==count-1&&pos==blocks-1,
				plan->tags+tag_pos,tag_size-tag_pos,&length);
			if(tags<0||(unsigned)tags>QUP_I2C_MAX_TAGS){
				r=tags>0?tags:EIO;
				goto fail;
			}
			qup_i2c_bam_add(plan->tx,&tx_pos,
				plan->tags+tag_pos,(unsigned)tags,
				DMA_TO_DEVICE);
			tag_pos+=(unsigned)tags;
			if(msg->flags&I2C_M_RD){
				qup_i2c_bam_add(plan->rx,&rx_pos,
					plan->rx_scratch+scratch_pos,2,
					DMA_FROM_DEVICE);
				scratch_pos+=2;
				qup_i2c_bam_add(plan->rx,&rx_pos,
					msg->buf+pos*QUP_I2C_BAM_READ_LIMIT,
					length,DMA_FROM_DEVICE);
			}else qup_i2c_bam_add(plan->tx,&tx_pos,
				msg->buf+pos*QUP_I2C_BAM_READ_LIMIT,
				length,DMA_TO_DEVICE);
		}
	}
	if(have_rx){
		plan->tail[0]=QUP_I2C_BAM_INPUT_EOT;
		plan->tail[1]=QUP_I2C_BAM_FLUSH_STOP;
		qup_i2c_bam_add(plan->tx,&tx_pos,plan->tail,2,DMA_TO_DEVICE);
		qup_i2c_bam_add(plan->rx,&rx_pos,plan->rx_tail,1,
			DMA_FROM_DEVICE);
	}else{
		plan->tail[0]=QUP_I2C_BAM_FLUSH_STOP;
		qup_i2c_bam_add(plan->tx,&tx_pos,plan->tail,1,DMA_TO_DEVICE);
	}
	if(tx_pos!=tx_count||rx_pos!=rx_count){
		r=EINVAL;
		goto fail;
	}
	if((r=qup_i2c_bam_map_plan(d,plan))!=0)goto fail;
	return 0;
fail:
	qup_i2c_bam_plan_free(d,plan,true);
	return r;
}

static void qup_i2c_bam_cb(void*arg){
	qup_i2c*d=arg;
	if(d)complete(&d->complete);
}

int qup_i2c_bam_xfer(qup_i2c*d,i2c_msg*msgs,int count){
	const qup_i2c_dma_ops*ops=qup_i2c_dma_ops_get(d);
	qup_i2c_bam_plan plan;
	dma_async_tx_descriptor*rxd=NULL,*txd=NULL;
	dma_cookie_t cookie;
	uint64_t deadline;
	bool rx_armed=false;
	bool rx_submitted=false,tx_submitted=false;
	int r;
	if(!d||!msgs||count<=0||!ops||!ops->prep||!ops->submit||!ops->issue||
		!ops->free_desc)
		return EINVAL;
	if((r=qup_i2c_bam_plan_build(d,msgs,count,&plan))!=0)return r;
	d->use_dma=true;
	d->msg=msgs;
	d->msg_count=(unsigned)count;
	d->bus_err=d->qup_err=0;
	d->last_error=0;
	qup_i2c_write(d,QUP_I2C_MX_INPUT_CNT,0);
	qup_i2c_write(d,QUP_I2C_MX_OUTPUT_CNT,0);
	qup_i2c_write(d,QUP_I2C_IO_MODE,QUP_I2C_REPACK_EN|QUP_I2C_BAM_MODE);
	qup_i2c_write(d,QUP_I2C_OPERATIONAL_MASK,QUP_I2C_BAM_IRQ_MASK);
	completion_reinit(&d->complete);
	if((r=d->io->set_state(d,QUP_RUN_STATE,deadline=
		timer_read_milliseconds()+d->adapter.timeout_ms))!=0)goto out;
	qup_i2c_write(d,QUP_I2C_CLK_CTL,d->clk_ctl);
	if(plan.rx_count){
		rxd=ops->prep(d,d->rx_channel,plan.rx_sg,plan.rx_count,
			DMA_DEV_TO_MEM,DMA_PREP_INTERRUPT);
		if(!rxd){
			r=EIO;
			goto stop;
		}
		rxd->callback=qup_i2c_bam_cb;
		rxd->callback_param=d;
		cookie=ops->submit(d,rxd);
		if(cookie==DMA_COOKIE_INVALID){
			r=EIO;
			goto stop;
		}
		rx_submitted=true;
		ops->issue(d,d->rx_channel);
		rx_armed=true;
	}
	txd=ops->prep(d,d->tx_channel,plan.tx_sg,plan.tx_count,
		DMA_MEM_TO_DEV,DMA_PREP_INTERRUPT|DMA_PREP_FENCE);
	if(!txd){
		r=EIO;
		goto stop;
	}
	if(!rx_armed){
		txd->callback=qup_i2c_bam_cb;
		txd->callback_param=d;
	}
	cookie=ops->submit(d,txd);
	if(cookie==DMA_COOKIE_INVALID){
		r=EIO;
		goto stop;
	}
	tx_submitted=true;
	ops->issue(d,d->tx_channel);
	do{
		r=wait_for_completion_timeout(&d->complete,d->adapter.timeout_ms);
	}while(r==EINTR);
	if(r||d->last_error||d->bus_err||d->qup_err)goto stop;
	goto out;
stop:
	if(d->tx_channel&&ops->terminate)
		(void)ops->terminate(d,d->tx_channel);
	if(plan.rx_count&&d->rx_channel&&ops->terminate)
		(void)ops->terminate(d,d->rx_channel);
	(void)d->io->set_state(d,QUP_RESET_STATE,
		timer_read_milliseconds()+d->adapter.timeout_ms);
	if(d->last_error)r=d->last_error;
	else if(d->bus_err&QUP_I2C_STATUS_NACK)r=ENXIO;
	else if(!r)r=EIO;
out:
	if(rxd&&!rx_submitted)(void)ops->free_desc(d,rxd);
	if(txd&&!tx_submitted)(void)ops->free_desc(d,txd);
	d->msg=NULL;
	d->msg_count=0;
	d->use_dma=false;
	qup_i2c_bam_plan_free(d,&plan,true);
	return r;
}
