/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "qup-i2c.h"

static uint32_t qup_i2c_mmio_read(qup_i2c*d,unsigned reg){
	return qup_read(&d->qup,reg);
}

static void qup_i2c_mmio_write(qup_i2c*d,unsigned reg,uint32_t value){
	qup_write(&d->qup,reg,value);
}

static int qup_i2c_mmio_set_state(qup_i2c*d,uint32_t state,uint64_t deadline){
	return qup_set_state(&d->qup,state,deadline);
}

static int qup_i2c_mmio_reset(qup_i2c*d,uint64_t deadline){
	return qup_reset(&d->qup,deadline);
}

const qup_i2c_io qup_i2c_mmio_io={
	.read=qup_i2c_mmio_read,
	.write=qup_i2c_mmio_write,
	.set_state=qup_i2c_mmio_set_state,
	.reset=qup_i2c_mmio_reset,
};

uint32_t qup_i2c_read(qup_i2c*d,unsigned reg){
	if(!d||!d->io||!d->io->read)return 0;
	return d->io->read(d,reg);
}

void qup_i2c_write(qup_i2c*d,unsigned reg,uint32_t value){
	if(d&&d->io&&d->io->write)d->io->write(d,reg,value);
}

int qup_i2c_clock_control(uint64_t source,uint32_t bus,uint32_t*value){
	uint64_t ratio;
	uint32_t divider;
	if(!source||!bus||!value||bus>1000000U)return EINVAL;
	ratio=source/bus;
	if(ratio<6)return EINVAL;
	if(bus<=100000U){
		divider=(uint32_t)(ratio/2U)-3U;
		*value=(3U<<8)|(divider&0xffU);
	}else{
		divider=(uint32_t)(((ratio-6U)*2U)/3U);
		*value=((divider/2U)<<16)|(3U<<8)|(divider&0xffU);
	}
	return 0;
}

int qup_i2c_validate(i2c_msg*msgs,int count){
	const uint16_t unsupported=I2C_M_NO_RD_ACK|I2C_M_IGNORE_NAK|
		I2C_M_REV_DIR_ADDR|I2C_M_NOSTART|I2C_M_STOP;
	if(!msgs||count<=0)return EINVAL;
	for(int i=0;i<count;i++){
		i2c_msg*msg=&msgs[i];
		uint16_t limit=(msg->flags&I2C_M_TEN)?0x3ffU:0x7fU;
		if(msg->addr>limit||!msg->len||!msg->buf||(msg->flags&unsupported))
			return EINVAL;
		if((msg->flags&I2C_M_RECV_LEN)&&!(msg->flags&I2C_M_RD))
			return EINVAL;
	}
	return 0;
}

uint32_t qup_i2c_functionality(i2c_adapter*adapter){
	(void)adapter;
	return I2C_FUNC_I2C|I2C_FUNC_10BIT_ADDR|
		(I2C_FUNC_SMBUS_EMUL_ALL&~I2C_FUNC_SMBUS_QUICK);
}

int qup_i2c_select_mode(qup_i2c*d,i2c_msg*msgs,int count){
	unsigned max_tx=0,max_rx=0;
	if(!d||!msgs||count<=0)return EINVAL;
	if(d->out_fifo<=QUP_I2C_MAX_TAGS||d->in_fifo<=2)return EINVAL;
	for(int i=0;i<count;i++){
		if(msgs[i].flags&I2C_M_RD)max_rx=MAX(max_rx,(unsigned)msgs[i].len);
		else max_tx=MAX(max_tx,(unsigned)msgs[i].len);
	}
	d->blk.is_tx_blk_mode=max_tx>d->out_fifo-4U;
	d->blk.is_rx_blk_mode=max_rx>d->in_fifo-2U;
	return 0;
}

static void qup_i2c_fill_tx_locked(qup_i2c*d){
	while(d->tx_pos<d->tx_len&&d->blk.tx_fifo_free>=4U){
		uint32_t word=0;
		unsigned bytes=0;
		while(bytes<4U&&d->tx_pos<d->tx_len)
			word|=(uint32_t)d->tx_stream[d->tx_pos++]<<(bytes++*8U);
		qup_i2c_write(d,QUP_I2C_OUT_FIFO,word);
		d->blk.tx_fifo_free-=4U;
	}
}

static void qup_i2c_read_rx_locked(qup_i2c*d){
	qup_i2c_block*blk=&d->blk;
	if(!blk->rx_tags_fetched){
		blk->rx_fifo_data=qup_i2c_read(d,QUP_I2C_IN_FIFO);
		blk->rx_fifo_data>>=blk->rx_tag_len*8U;
		blk->rx_fifo_data_pos=blk->rx_tag_len;
		blk->fifo_available-=MIN(blk->fifo_available,blk->rx_tag_len);
		blk->rx_tags_fetched=true;
	}
	while(blk->cur_blk_len&&blk->fifo_available){
		if(!blk->rx_fifo_data_pos)blk->rx_fifo_data=qup_i2c_read(d,QUP_I2C_IN_FIFO);
		*blk->cur_data++=(uint8_t)blk->rx_fifo_data;
		blk->rx_fifo_data>>=8U;
		blk->rx_fifo_data_pos=(blk->rx_fifo_data_pos+1U)&3U;
		blk->cur_blk_len--;
		blk->fifo_available--;
	}
	if(!blk->cur_blk_len)blk->rx_bytes_read=true;
}

static bool qup_i2c_service_locked(qup_i2c*d){
	uint32_t status,error,operational;
	bool finished=false;
	if(!d->msg)return false;
	status=qup_i2c_read(d,QUP_I2C_STATUS);
	error=qup_i2c_read(d,QUP_I2C_ERROR_FLAGS);
	operational=qup_i2c_read(d,QUP_I2C_OPERATIONAL);
	status&=QUP_I2C_STATUS_ERROR_MASK;
	error&=QUP_I2C_QUP_ERROR_MASK;
	if(status||error){
		if(error)qup_i2c_write(d,QUP_I2C_ERROR_FLAGS,error);
		if(status)qup_i2c_write(d,QUP_I2C_STATUS,status);
		qup_i2c_write(d,QUP_I2C_STATE,QUP_RESET_STATE);
		d->bus_err=(int)status;
		d->qup_err=(int)error;
		d->last_error=(status&QUP_I2C_STATUS_NACK)?ENXIO:EIO;
		d->done=true;
		if(d->use_dma)complete(&d->complete);
		return true;
	}
	if(d->use_dma)return false;
	if(operational&QUP_I2C_OUT_SVC){
		qup_i2c_write(d,QUP_I2C_OPERATIONAL,QUP_I2C_OUT_SVC);
		if(operational&QUP_I2C_OUT_BLOCK_WRITE_REQ)
			d->blk.tx_fifo_free+=d->out_block;
		qup_i2c_fill_tx_locked(d);
	}
	if(operational&QUP_I2C_IN_SVC){
		qup_i2c_write(d,QUP_I2C_OPERATIONAL,QUP_I2C_IN_SVC);
		if(!d->blk.is_rx_blk_mode)
			d->blk.fifo_available+=d->in_fifo;
		else if(operational&QUP_I2C_IN_BLOCK_READ_REQ)
			d->blk.fifo_available+=d->in_block;
		qup_i2c_read_rx_locked(d);
	}
	if(d->blk.rx_bytes_read)finished=true;
	if(!(d->msg->flags&I2C_M_RD)&&(operational&QUP_I2C_MX_OUTPUT_DONE))
		finished=true;
	if(finished){
		d->done=true;
	}
	return finished;
}

static void qup_i2c_conf_count(qup_i2c*d){
	uint32_t config=QUP_I2C_MINI_CORE|QUP_I2C_N_VAL_V2;
	if(d->blk.is_tx_blk_mode)
		qup_i2c_write(d,QUP_I2C_MX_OUTPUT_CNT,
			d->config_run|d->blk.total_tx_len);
	else
		qup_i2c_write(d,QUP_I2C_MX_WRITE_CNT,
			d->config_run|d->blk.total_tx_len);
	if(d->blk.total_rx_len){
		if(d->blk.is_rx_blk_mode)
			qup_i2c_write(d,QUP_I2C_MX_INPUT_CNT,
				d->config_run|d->blk.total_rx_len);
		else
			qup_i2c_write(d,QUP_I2C_MX_READ_CNT,
				d->config_run|d->blk.total_rx_len);
	}else config|=QUP_I2C_NO_INPUT;
	qup_i2c_write(d,QUP_I2C_CONFIG,config);
}

static void qup_i2c_conf_mode(qup_i2c*d){
	uint32_t mode=QUP_I2C_REPACK_EN;
	if(d->blk.is_tx_blk_mode){
		mode|=QUP_I2C_OUTPUT_BLK_MODE;
		qup_i2c_write(d,QUP_I2C_MX_WRITE_CNT,0);
	}else qup_i2c_write(d,QUP_I2C_MX_OUTPUT_CNT,0);
	if(d->blk.is_rx_blk_mode){
		mode|=QUP_I2C_INPUT_BLK_MODE;
		qup_i2c_write(d,QUP_I2C_MX_READ_CNT,0);
	}else qup_i2c_write(d,QUP_I2C_MX_INPUT_CNT,0);
	qup_i2c_write(d,QUP_I2C_IO_MODE,mode);
}

static int qup_i2c_conf_xfer(
	qup_i2c*d,bool is_rx,bool is_first,bool change_pause
){
	uint64_t deadline=timer_read_milliseconds()+d->adapter.timeout_ms;
	unsigned spins=QUP_I2C_POLL_SPINS;
	bool can_block=sched_can_block();
	uintn_t flags;
	int r=0;
	(void)is_rx;
	d->config_run=is_first?0:QUP_I2C_MX_CONFIG_DURING_RUN;
	d->done=false;
	d->last_error=0;
	d->bus_err=d->qup_err=0;
	d->blk.tx_tags_sent=false;
	d->blk.rx_tags_fetched=false;
	d->blk.rx_bytes_read=false;
	d->blk.rx_fifo_data=0;
	d->blk.rx_fifo_data_pos=0;
	d->blk.fifo_available=0;
	qup_i2c_conf_count(d);
	if(is_first){
		if((r=d->io->set_state(d,QUP_RUN_STATE,deadline))!=0)return r;
		qup_i2c_write(d,QUP_I2C_CLK_CTL,d->clk_ctl);
		if((r=d->io->set_state(d,QUP_PAUSE_STATE,deadline))!=0)return r;
	}
	completion_reinit(&d->complete);
	d->blk.tx_fifo_free=d->blk.is_tx_blk_mode?0:d->out_fifo;
	if(!d->blk.is_tx_blk_mode)qup_i2c_fill_tx_locked(d);
	if((r=d->io->set_state(d,QUP_RUN_STATE,deadline))!=0)return r;
	for(;;){
		bool finished=false;
		flags=spinlock_lock_irqsave(&d->state_lock);
		finished=qup_i2c_service_locked(d);
		spinlock_unlock_irqrestore(&d->state_lock,flags);
		if(finished)break;
		if(timer_read_milliseconds()>=deadline){
			r=ETIMEDOUT;
			break;
		}
		if(can_block)task_msleep(1);
		else if(!--spins){
			r=ETIMEDOUT;
			break;
		}else cpu_relax();
	}
	if(r==ETIMEDOUT||d->last_error){
		(void)d->io->reset(d,timer_read_milliseconds()+d->adapter.timeout_ms);
		if(d->last_error)r=d->last_error;
	}
	if(r){
		d->done=false;
		return r;
	}
	if(change_pause&&(r=d->io->set_state(d,QUP_PAUSE_STATE,deadline))!=0)
		return r;
	return 0;
}

static int qup_i2c_wait_bus_idle(qup_i2c*d){
	uint64_t deadline=timer_read_milliseconds()+d->adapter.timeout_ms;
	while(qup_i2c_read(d,QUP_I2C_STATUS)&QUP_I2C_STATUS_BUS_ACTIVE){
		if(timer_read_milliseconds()>=deadline)return ETIMEDOUT;
		task_msleep(1);
	}
	return 0;
}

static int qup_i2c_xfer_msg(qup_i2c*d,i2c_msg*msg,unsigned msg_id,bool is_last){
	bool is_rx=!!(msg->flags&I2C_M_RD);
	unsigned limit=qup_i2c_block_limit(msg);
	unsigned count=(msg->len+limit-1U)/limit;
	uint8_t*msg_buf=msg->buf+(d->is_smbus_read?1U:0U);
	if(!limit||!count)return EINVAL;
	for(unsigned pos=0;pos<count;pos++){
		unsigned data_len=MIN((unsigned)msg->len-pos*limit,limit);
		unsigned tag_len;
		bool smbus_first=(msg->flags&I2C_M_RECV_LEN)&&
			!d->is_smbus_read&&msg->len==1;
		int r;
		d->blk.pos=pos;
		d->blk.count=count;
		d->blk.cur_data=msg_buf+pos*limit;
		d->blk.cur_blk_len=data_len;
		d->blk.rx_tag_len=is_rx?2U:0U;
		d->tx_pos=0;
		d->tx_len=0;
		if(smbus_first){
			int tags=qup_i2c_build_smbus_tags(
				msg,d->tx_stream,sizeof(d->tx_stream));
			if(tags<0||(unsigned)tags>QUP_I2C_MAX_TAGS)
				return tags>0?tags:EIO;
			tag_len=(unsigned)tags;
			d->tx_len=tag_len;
			d->blk.total_tx_len=tag_len;
			d->blk.total_rx_len=2U+1U;
		}else{
			int tags=qup_i2c_build_tags(
				msg,pos,count,is_last,d->is_smbus_read,
				d->tx_stream,sizeof(d->tx_stream),&data_len);
			if(tags<0||(unsigned)tags>QUP_I2C_MAX_TAGS)
				return tags>0?tags:EIO;
			tag_len=(unsigned)tags;
			d->tx_len=tag_len;
			d->blk.cur_blk_len=data_len;
			d->blk.total_tx_len=tag_len;
			d->blk.total_rx_len=is_rx?2U+data_len:0U;
			if(!is_rx){
				memcpy(d->tx_stream+tag_len,d->blk.cur_data,data_len);
				d->tx_len+=data_len;
				d->blk.total_tx_len+=data_len;
			}
		}
		d->blk.tx_tag_len=tag_len;
		r=qup_i2c_conf_xfer(
			d,is_rx,msg_id==0&&pos==0&&!d->is_smbus_read,
			!smbus_first&&(!is_last||pos<count-1)
		);
		if(r)return r;
		if(smbus_first){
			unsigned actual=msg->buf[0];
			if(actual>I2C_SMBUS_BLOCK_MAX||!actual)return EPROTO;
			msg->len=(uint16_t)actual;
			d->is_smbus_read=true;
			r=qup_i2c_xfer_msg(d,msg,msg_id,is_last);
			d->is_smbus_read=false;
			msg->len+=1;
			return r;
		}
	}
	return 0;
}

int qup_i2c_xfer(i2c_adapter*adapter,i2c_msg*msgs,int count,int*done){
	qup_i2c*d;
	uint64_t deadline;
	int r;
	if(!adapter||!(d=adapter->algo_data)||!done)return EINVAL;
	*done=0;
	if((r=qup_i2c_validate(msgs,count))!=0)return r;
	if(!d->io||!d->io->reset||!d->io->set_state)return ENODEV;
	deadline=timer_read_milliseconds()+d->adapter.timeout_ms;
	if((r=d->io->reset(d,deadline))!=0)return r;
	qup_i2c_write(d,QUP_I2C_CONFIG,QUP_I2C_MINI_CORE|QUP_I2C_N_VAL_V2);
	qup_i2c_write(d,QUP_I2C_MASTER_GEN,QUP_I2C_V2_TAGS_EN);
	if(qup_i2c_bam_should_use(d,msgs,count)){
		r=qup_i2c_bam_xfer(d,msgs,count);
		if(!r)r=qup_i2c_wait_bus_idle(d);
		if(!r)(void)d->io->set_state(d,QUP_RESET_STATE,
			timer_read_milliseconds()+d->adapter.timeout_ms);
		if(!r)*done=count;
		return r;
	}
	qup_i2c_write(d,QUP_I2C_OPERATIONAL_MASK,0);
	if((r=qup_i2c_select_mode(d,msgs,count))!=0)return r;
	qup_i2c_conf_mode(d);
	d->msg_count=(unsigned)count;
	for(int i=0;i<count;i++){
		d->msg=&msgs[i];
		d->msg_id=(unsigned)i;
		d->is_last=i==count-1;
		if((r=qup_i2c_xfer_msg(d,&msgs[i],(unsigned)i,d->is_last))!=0)
			break;
	}
	d->msg=NULL;
	if(!r&&(r=qup_i2c_wait_bus_idle(d))!=0){
		(void)d->io->reset(d,timer_read_milliseconds()+d->adapter.timeout_ms);
		return r;
	}
	if(!r)(void)d->io->set_state(d,QUP_RESET_STATE,
		timer_read_milliseconds()+d->adapter.timeout_ms);
	if(r)return r;
	*done=count;
	return 0;
}

bool qup_i2c_irq_handler(unsigned irq,void*arg){
	qup_i2c*d=arg;
	uintn_t flags;
	bool handled;
	(void)irq;
	if(!d||!d->io)return false;
	flags=spinlock_lock_irqsave(&d->state_lock);
	handled=qup_i2c_service_locked(d);
	spinlock_unlock_irqrestore(&d->state_lock,flags);
	return handled;
}
