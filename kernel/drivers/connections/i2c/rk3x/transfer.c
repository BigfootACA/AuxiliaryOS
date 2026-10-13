/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#define TAG "rk3x-i2c"
#include"rk3x-i2c.h"

void rk_i2c_clean_pending(rk_i2c*d){
	rk_i2c_write(d,RK_I2C_IPD,RK_I2C_INT_ALL);
}

static void rk_i2c_start_locked(rk_i2c*d){
	uint32_t con=rk_i2c_read(d,RK_I2C_CON)&RK_I2C_CON_TUNING_MASK;
	rk_i2c_write(d,RK_I2C_IEN,RK_I2C_INT_START);
	con|=RK_I2C_CON_EN|RK_I2C_CON_MODE(d->mode)|RK_I2C_CON_START;
	if(!(d->msg->flags&I2C_M_IGNORE_NAK))con|=RK_I2C_CON_ACTACK;
	rk_i2c_write(d,RK_I2C_CON,con);
}

static void rk_i2c_stop_locked(rk_i2c*d,int error){
	uint32_t con;
	d->processed=0,d->error=error;
	if(d->last_group||error){
		d->state=RK_I2C_STOP;
		rk_i2c_write(d,RK_I2C_IEN,RK_I2C_INT_STOP);
		con=rk_i2c_read(d,RK_I2C_CON);
		rk_i2c_write(d,RK_I2C_CON,con|RK_I2C_CON_STOP);
	}else{
		d->msg=NULL,d->busy=false,d->state=RK_I2C_IDLE;
		con=rk_i2c_read(d,RK_I2C_CON)&RK_I2C_CON_TUNING_MASK;
		rk_i2c_write(d,RK_I2C_CON,con);
	}
}

static void rk_i2c_prepare_read_locked(rk_i2c*d){
	size_t length=d->msg->len-d->processed;
	uint32_t con=rk_i2c_read(d,RK_I2C_CON);
	if(length>RK_I2C_CHUNK){
		length=RK_I2C_CHUNK;
		con&=~RK_I2C_CON_LASTACK;
	}else con|=RK_I2C_CON_LASTACK;
	if(d->processed){
		con&=~RK_I2C_CON_MODE_MASK;
		con|=RK_I2C_CON_MODE(RK_I2C_MODE_RX);
	}
	rk_i2c_write(d,RK_I2C_CON,con);
	rk_i2c_write(d,RK_I2C_MRXCNT,(uint32_t)length);
}

static void rk_i2c_fill_write_locked(rk_i2c*d){
	unsigned count=0;
	for(unsigned word=0;word<8U;word++){
		uint32_t value=0;
		for(unsigned byte_index=0;byte_index<4U;byte_index++){
			uint8_t byte;
			if(d->processed==d->msg->len&&count)break;
			if(!d->processed&&!count)byte=(uint8_t)(d->address<<1);
			else byte=d->msg->buf[d->processed++];
			value|=(uint32_t)byte<<(byte_index*8U);
			count++;
		}
		rk_i2c_write(d,RK_I2C_TXBUFFER+word*4U,value);
		if(d->processed==d->msg->len)break;
	}
	rk_i2c_write(d,RK_I2C_MTXCNT,count);
}

static void rk_i2c_handle_start_locked(rk_i2c*d,uint32_t pending){
	uint32_t con;
	if(!(pending&RK_I2C_INT_START)){
		rk_i2c_clean_pending(d);
		rk_i2c_stop_locked(d,EIO);
		return;
	}
	rk_i2c_write(d,RK_I2C_IPD,RK_I2C_INT_START);
	con=rk_i2c_read(d,RK_I2C_CON)&~RK_I2C_CON_START;
	rk_i2c_write(d,RK_I2C_CON,con);
	if(d->mode==RK_I2C_MODE_TX){
		d->state=RK_I2C_WRITE;
		rk_i2c_write(d,RK_I2C_IEN,RK_I2C_INT_MBTF|RK_I2C_INT_NAKRCV);
		rk_i2c_fill_write_locked(d);
	}else{
		d->state=RK_I2C_READ;
		rk_i2c_write(d,RK_I2C_IEN,RK_I2C_INT_MBRF|RK_I2C_INT_NAKRCV);
		rk_i2c_prepare_read_locked(d);
	}
}

static void rk_i2c_handle_write_locked(rk_i2c*d,uint32_t pending){
	if(!(pending&RK_I2C_INT_MBTF)){
		rk_i2c_clean_pending(d);
		rk_i2c_stop_locked(d,EIO);
		return;
	}
	rk_i2c_write(d,RK_I2C_IPD,RK_I2C_INT_MBTF);
	if(d->processed==d->msg->len)rk_i2c_stop_locked(d,d->error);
	else rk_i2c_fill_write_locked(d);
}

static void rk_i2c_handle_read_locked(rk_i2c*d,uint32_t pending){
	size_t length;
	uint32_t value=0;
	if(!(pending&RK_I2C_INT_MBRF))return;
	rk_i2c_write(d,RK_I2C_IPD,RK_I2C_INT_MBRF|RK_I2C_INT_START);
	length=MIN((size_t)RK_I2C_CHUNK,d->msg->len-d->processed);
	for(size_t i=0;i<length;i++){
		if(!(i%4U))value=rk_i2c_read(d,RK_I2C_RXBUFFER+(unsigned)(i/4U)*4U);
		d->msg->buf[d->processed++]=(uint8_t)(value>>((i%4U)*8U));
	}
	if(d->processed==d->msg->len)rk_i2c_stop_locked(d,d->error);
	else rk_i2c_prepare_read_locked(d);
}

static void rk_i2c_handle_stop_locked(rk_i2c*d,uint32_t pending){
	uint32_t con;
	if(!(pending&RK_I2C_INT_STOP)){
		rk_i2c_clean_pending(d);
		d->error=d->error?:EIO;
	}else rk_i2c_write(d,RK_I2C_IPD,pending);
	con=rk_i2c_read(d,RK_I2C_CON)&~RK_I2C_CON_STOP;
	rk_i2c_write(d,RK_I2C_CON,con);
	d->msg=NULL,d->busy=false,d->state=RK_I2C_IDLE;
}

static bool rk_i2c_service_locked(rk_i2c*d){
	uint32_t pending=rk_i2c_read(d,RK_I2C_IPD)&RK_I2C_INT_ALL;
	if(!pending)return false;
	if(d->state==RK_I2C_IDLE){
		rk_i2c_write(d,RK_I2C_IPD,pending);
		return true;
	}
	if(pending&(RK_I2C_INT_BRF|RK_I2C_INT_BTF)){
		rk_i2c_write(d,RK_I2C_IPD,pending&(RK_I2C_INT_BRF|RK_I2C_INT_BTF));
		pending&=~(RK_I2C_INT_BRF|RK_I2C_INT_BTF);
	}
	if(pending&RK_I2C_INT_NAKRCV){
		bool ignore=d->msg&&(d->msg->flags&I2C_M_IGNORE_NAK);
		rk_i2c_write(d,RK_I2C_IPD,RK_I2C_INT_NAKRCV);
		pending&=~RK_I2C_INT_NAKRCV;
		if(!ignore){
			if(pending)rk_i2c_write(d,RK_I2C_IPD,pending);
			rk_i2c_stop_locked(d,ENXIO);
			return true;
		}
	}
	if(!pending)return true;
	switch(d->state){
		case RK_I2C_START:rk_i2c_handle_start_locked(d,pending);break;
		case RK_I2C_WRITE:rk_i2c_handle_write_locked(d,pending);break;
		case RK_I2C_READ:rk_i2c_handle_read_locked(d,pending);break;
		case RK_I2C_STOP:rk_i2c_handle_stop_locked(d,pending);break;
		case RK_I2C_IDLE:break;
	}
	return true;
}

bool rk_i2c_irq_handler(unsigned irq,void*arg){
	rk_i2c*d=arg;
	uintn_t flags;
	bool was_busy,handled,wake;
	(void)irq;
	if(unlikely(!d||!d->base))return false;
	flags=spinlock_lock_irqsave(&d->state_lock);
	was_busy=d->busy;
	handled=rk_i2c_service_locked(d);
	wake=was_busy&&!d->busy;
	spinlock_unlock_irqrestore(&d->state_lock,flags);
	if(wake)complete(&d->complete);
	return handled;
}

static bool rk_i2c_can_irq(rk_i2c*d){
	int r;
	if(!d->irq_claimed||!irq_is_ready()||!irq_enabled()||!sched_is_enabled()||!timer_is_initialized())return false;
	if(!d->irq_armed){
		if((r=irq_set_type(d->irq,d->irq_type))!=0)return false;
		irq_enable(d->irq);
		d->irq_armed=true;
	}
	return true;
}

static int rk_i2c_setup_group_locked(rk_i2c*d,i2c_msg*msgs,int count){
	uint32_t address=(uint32_t)(msgs[0].addr&0x7fU)<<1;
	int consumed=1;
	if(
		count>=2&&msgs[0].addr==msgs[1].addr&&msgs[0].len<4U&&
		!(msgs[0].flags&(I2C_M_RD|I2C_M_STOP))&&(msgs[1].flags&I2C_M_RD)
	){
		uint32_t reg_address=0;
		for(unsigned i=0;i<msgs[0].len;i++){
			reg_address|=(uint32_t)msgs[0].buf[i]<<(i*8U);
			reg_address|=RK_I2C_ADDR_VALID(i);
		}
		d->msg=&msgs[1],d->mode=RK_I2C_MODE_REGISTER_TX;
		rk_i2c_write(d,RK_I2C_MRXADDR,address|RK_I2C_ADDR_VALID(0));
		rk_i2c_write(d,RK_I2C_MRXRADDR,reg_address);
		consumed=2;
	}else{
		d->msg=&msgs[0];
		if(msgs[0].flags&I2C_M_RD){
			d->mode=RK_I2C_MODE_REGISTER_TX;
			rk_i2c_write(d,RK_I2C_MRXADDR,(address|1U)|RK_I2C_ADDR_VALID(0));
			rk_i2c_write(d,RK_I2C_MRXRADDR,0);
		}else d->mode=RK_I2C_MODE_TX;
	}
	d->address=(uint8_t)msgs[0].addr;
	d->processed=0,d->error=0,d->busy=true,d->state=RK_I2C_START;
	rk_i2c_clean_pending(d);
	return consumed;
}

static void rk_i2c_timeout_locked(rk_i2c*d){
	uint32_t con;
	rk_i2c_write(d,RK_I2C_IEN,0);
	con=rk_i2c_read(d,RK_I2C_CON)&RK_I2C_CON_TUNING_MASK;
	rk_i2c_write(d,RK_I2C_CON,con|RK_I2C_CON_EN|RK_I2C_CON_STOP);
	d->msg=NULL,d->busy=false,d->state=RK_I2C_IDLE,d->error=ETIMEDOUT;
}

static int rk_i2c_wait_poll(rk_i2c*d){
	uint64_t deadline=timer_is_initialized()?timer_read_milliseconds()+RK_I2C_TIMEOUT_MS:0;
	unsigned spins=RK_I2C_POLL_SPINS;
	while(__atomic_load_n(&d->busy,__ATOMIC_ACQUIRE)){
		(void)rk_i2c_irq_handler(0,d);
		if(deadline){
			if(timer_read_milliseconds()>=deadline)return ETIMEDOUT;
		}else if(!--spins)return ETIMEDOUT;
		cpu_relax();
	}
	return 0;
}

static int rk_i2c_validate(i2c_msg*msgs,int count){
	const uint16_t unsupported=I2C_M_TEN|I2C_M_RECV_LEN|I2C_M_NO_RD_ACK|I2C_M_REV_DIR_ADDR|I2C_M_NOSTART;
	if(!msgs||count<=0)return EINVAL;
	for(int i=0;i<count;i++)if(msgs[i].addr>0x7fU||(msgs[i].len&&!msgs[i].buf)||(msgs[i].flags&unsupported))return ENOTSUP;
	return 0;
}

static int rk_i2c_xfer(i2c_adapter*adapter,i2c_msg*msgs,int count,int*done){
	rk_i2c*d;
	uintn_t flags;
	bool use_irq;
	int offset=0,r,consumed;
	if(!adapter||!(d=adapter->algo_data)||!done)return EINVAL;
	*done=0;
	if((r=rk_i2c_validate(msgs,count))!=0)return r;
	flags=spinlock_lock_irqsave(&d->state_lock);
	r=rk_i2c_program_timings(d);
	spinlock_unlock_irqrestore(&d->state_lock,flags);
	if(r)return r;
	use_irq=rk_i2c_can_irq(d);
	while(offset<count){
		completion_reinit(&d->complete);
		flags=spinlock_lock_irqsave(&d->state_lock);
		consumed=rk_i2c_setup_group_locked(d,msgs+offset,count-offset);
		d->last_group=offset+consumed>=count||(msgs[offset+consumed-1].flags&I2C_M_STOP);
		rk_i2c_start_locked(d);
		spinlock_unlock_irqrestore(&d->state_lock,flags);
		if(use_irq){
			do{
				r=wait_for_completion_timeout(&d->complete,adapter->timeout_ms?:RK_I2C_TIMEOUT_MS);
			}while(r==EINTR);
		}else r=rk_i2c_wait_poll(d);
		flags=spinlock_lock_irqsave(&d->state_lock);
		if(r&&d->busy)rk_i2c_timeout_locked(d);
		if(!r)r=d->error;
		spinlock_unlock_irqrestore(&d->state_lock,flags);
		if(r)return r;
		offset+=consumed,*done=offset;
	}
	return 0;
}

static uint32_t rk_i2c_functionality(i2c_adapter*adapter){
	(void)adapter;
	return I2C_FUNC_I2C|I2C_FUNC_SMBUS_EMUL|I2C_FUNC_PROTOCOL_MANGLING;
}

const i2c_algorithm rk_i2c_algorithm={
	.master_xfer=rk_i2c_xfer,
	.functionality=rk_i2c_functionality,
};
