/*
 * Marvell MV64xxx and Allwinner sun4i/sun6i I2C transfer engine.
 *
 * The controller uses the same state machine with two register layouts and
 * two interrupt-flag clear conventions.
 */

#include<errno.h>
#include<limits.h>
#include<kernel/time/timer.h>
#include<kernel/mm/mmio.h>
#include<platform.h>
#include"mv64xxx-i2c.h"

#define MV64XXX_CTL_ACK   BIT(2)
#define MV64XXX_CTL_IFLG  BIT(3)
#define MV64XXX_CTL_STOP  BIT(4)
#define MV64XXX_CTL_START BIT(5)
#define MV64XXX_CTL_EN    BIT(6)
#define MV64XXX_CTL_INTEN BIT(7)

#define MV64XXX_ST_START      0x08
#define MV64XXX_ST_RESTART    0x10
#define MV64XXX_ST_WADDR_ACK  0x18
#define MV64XXX_ST_WADDR_NAK  0x20
#define MV64XXX_ST_WDATA_ACK  0x28
#define MV64XXX_ST_WDATA_NAK  0x30
#define MV64XXX_ST_ARB_LOST   0x38
#define MV64XXX_ST_RADDR_ACK  0x40
#define MV64XXX_ST_RADDR_NAK  0x48
#define MV64XXX_ST_RDATA_ACK  0x50
#define MV64XXX_ST_RDATA_NAK  0x58
#define MV64XXX_ST_WADDR2_ACK 0xd0
#define MV64XXX_ST_WADDR2_NAK 0xd8
#define MV64XXX_ST_RADDR2_ACK 0xe0
#define MV64XXX_ST_RADDR2_NAK 0xe8

#define MV64XXX_I2C_TIMEOUT 1000000U

static inline uint32_t mv64xxx_read(mv64xxx_i2c*d,uint8_t reg){
	return mmio_read32(d->base+reg);
}

static inline void mv64xxx_write(mv64xxx_i2c*d,uint8_t reg,uint32_t value){
	mmio_write32(d->base+reg,value);
}

static uint32_t mv64xxx_ack_iflg(mv64xxx_i2c*d,uint32_t control){
	if(d->profile->irq_clear_inverted)return control|MV64XXX_CTL_IFLG;
	return control&~MV64XXX_CTL_IFLG;
}

static void mv64xxx_delay_repeated_start(mv64xxx_i2c*d){
	uint64_t frequency,start,ticks;
	if(!d->repeated_start_delay)return;
	if(!timer_is_initialized()){
		for(unsigned i=0;i<1000;i++)cpu_relax();
		return;
	}
	frequency=timer_read_freq();
	ticks=MAX((frequency+199999U)/200000U,1U);
	start=timer_read_tick();
	while(timer_read_tick()-start<ticks)cpu_relax();
}

static void mv64xxx_stop(mv64xxx_i2c*d){
	uint32_t control=mv64xxx_ack_iflg(d,MV64XXX_CTL_EN|MV64XXX_CTL_STOP);
	mv64xxx_write(d,d->profile->control,control);
	mv64xxx_delay_repeated_start(d);
}

void mv64xxx_i2c_quiesce(mv64xxx_i2c*d){
	if(!d||!d->base||!d->profile)return;
	mv64xxx_i2c_offload_quiesce(d);
	mv64xxx_stop(d);
}

static uint32_t mv64xxx_control(mv64xxx_i2c*d,bool interrupts){
	(void)d;
	return MV64XXX_CTL_EN|(interrupts?MV64XXX_CTL_INTEN:0);
}

static void mv64xxx_finish_locked(mv64xxx_i2c*d,int result){
	mv64xxx_stop(d);
	d->result=result;
	d->active=false;
}

static void mv64xxx_restart_locked(mv64xxx_i2c*d){
	uint32_t control=mv64xxx_control(d,true);
	d->completed++;
	d->current++;
	d->pos=0;
	d->ten_bit_restart=false;
	mv64xxx_write(d,d->profile->control,mv64xxx_ack_iflg(d,control));
	mv64xxx_write(d,d->profile->control,control|MV64XXX_CTL_START);
	mv64xxx_delay_repeated_start(d);
}

static void mv64xxx_start_current_locked(mv64xxx_i2c*d){
	d->pos=0;
	d->ten_bit_restart=false;
	mv64xxx_write(d,d->profile->control,mv64xxx_control(d,true)|MV64XXX_CTL_START);
}

static uint8_t mv64xxx_address_byte(i2c_msg*msg,bool read){
	if(msg->flags&I2C_M_TEN)return (uint8_t)(0xf0U|((msg->addr>>7)&0x06U)|read);
	return (uint8_t)((msg->addr<<1)|read);
}

bool mv64xxx_i2c_irq(unsigned irq,void*arg){
	mv64xxx_i2c*d=arg;
	uint32_t control,status,next_control;
	bool handled=true,wake=false;
	(void)irq;
	if(unlikely(!d||!d->base||!d->profile))return false;
	spinlock_lock(&d->state_lock);
	control=mv64xxx_read(d,d->profile->control);
	if(unlikely(!d->active)){
		if(control&MV64XXX_CTL_IFLG)
			mv64xxx_write(d,d->profile->control,mv64xxx_ack_iflg(d,MV64XXX_CTL_EN));
		else handled=false;
		goto out;
	}
	if(d->offload_active){
		handled=mv64xxx_i2c_offload_irq_locked(d);
		wake=handled;
		goto out;
	}
	if(!(control&MV64XXX_CTL_IFLG)){
		handled=false;
		goto out;
	}
	next_control=mv64xxx_control(d,true);
	status=mv64xxx_read(d,d->profile->status)&0xff;
	switch(status){
		case MV64XXX_ST_START:
		case MV64XXX_ST_RESTART:
			/* A 10-bit read sends the address as a write first and reads after the repeated start. */
			mv64xxx_write(
				d,d->profile->data,
				mv64xxx_address_byte(&d->msgs[d->current],
					(d->ten_bit_restart||!(d->msgs[d->current].flags&I2C_M_TEN))&&
					!!(d->msgs[d->current].flags&I2C_M_RD))
			);
			break;
		case MV64XXX_ST_WADDR_ACK:
			if((d->msgs[d->current].flags&I2C_M_TEN)&&!d->ten_bit_restart){
				mv64xxx_write(d,d->profile->data,d->msgs[d->current].addr&0xffU);
				break;
			}
			[[fallthrough]];
		case MV64XXX_ST_WADDR2_ACK:
			if((d->msgs[d->current].flags&I2C_M_TEN)&&(d->msgs[d->current].flags&I2C_M_RD)&&!d->ten_bit_restart){
				d->ten_bit_restart=true;
				mv64xxx_write(d,d->profile->control,mv64xxx_ack_iflg(d,next_control));
				mv64xxx_write(d,d->profile->control,next_control|MV64XXX_CTL_START);
				mv64xxx_delay_repeated_start(d);
				goto out;
			}
			[[fallthrough]];
		case MV64XXX_ST_WDATA_ACK:
			if(d->pos<d->msgs[d->current].len){
				mv64xxx_write(d,d->profile->data,d->msgs[d->current].buf[d->pos++]);
				break;
			}
			if(d->current+1<d->num_msgs){
				mv64xxx_restart_locked(d);
				goto out;
			}
			d->completed++;
			mv64xxx_finish_locked(d,0);
			wake=true;
			goto out;
		case MV64XXX_ST_RADDR_ACK:
		case MV64XXX_ST_RADDR2_ACK:
			if(!d->msgs[d->current].len){
				if(d->current+1<d->num_msgs){
					mv64xxx_restart_locked(d);
					goto out;
				}
				d->completed++;
				mv64xxx_finish_locked(d,0);
				wake=true;
				goto out;
			}
			if(d->msgs[d->current].len>1)next_control|=MV64XXX_CTL_ACK;
			break;
		case MV64XXX_ST_RDATA_ACK:
			if(d->pos+1>=d->msgs[d->current].len){
				mv64xxx_finish_locked(d,EIO);
				wake=true;
				goto out;
			}
			d->msgs[d->current].buf[d->pos++]=(uint8_t)mv64xxx_read(d,d->profile->data);
			if(d->pos+1<d->msgs[d->current].len)next_control|=MV64XXX_CTL_ACK;
			break;
		case MV64XXX_ST_RDATA_NAK:
			if(d->pos+1!=d->msgs[d->current].len){
				mv64xxx_finish_locked(d,EIO);
				wake=true;
				goto out;
			}
			d->msgs[d->current].buf[d->pos++]=(uint8_t)mv64xxx_read(d,d->profile->data);
			if(d->current+1<d->num_msgs){
				mv64xxx_restart_locked(d);
				goto out;
			}
			d->completed++;
			mv64xxx_finish_locked(d,0);
			wake=true;
			goto out;
		case MV64XXX_ST_WADDR_NAK:
		case MV64XXX_ST_WADDR2_NAK:
		case MV64XXX_ST_WDATA_NAK:
		case MV64XXX_ST_RADDR_NAK:
		case MV64XXX_ST_RADDR2_NAK:
			mv64xxx_finish_locked(d,ENXIO);
			wake=true;
			goto out;
		case MV64XXX_ST_ARB_LOST:
			mv64xxx_finish_locked(d,EAGAIN);
			wake=true;
			goto out;
		default:
			mv64xxx_finish_locked(d,EIO);
			wake=true;
			goto out;
	}
	mv64xxx_write(d,d->profile->control,mv64xxx_ack_iflg(d,next_control));
out:
	spinlock_unlock(&d->state_lock);
	if(wake)complete(&d->complete);
	return handled;
}

static int mv64xxx_program_clock(mv64xxx_i2c*d){
	uint32_t best=0,best_difference=UINT32_MAX;
	unsigned best_m=0,best_n=0;
	if(!d->input_hz)d->input_hz=24000000;
	if(!d->bus_hz)d->bus_hz=100000;
	for(unsigned n=0;n<8;n++)for(unsigned m=0;m<16;m++){
		uint32_t power=d->profile->clock_n_base_zero?(1U<<n):(2U<<n);
		uint32_t rate=d->input_hz/(10U*(m+1U)*power);
		uint32_t difference;
		if(rate>d->bus_hz)continue;
		difference=d->bus_hz-rate;
		if(!best||difference<best_difference){
			best=rate;
			best_difference=difference;
			best_m=m;
			best_n=n;
		}
	}
	if(!best)return ERANGE;
	mv64xxx_write(d,d->profile->clock,(best_m<<3)|best_n);
	return 0;
}

int mv64xxx_i2c_hw_init(mv64xxx_i2c*d){
	int r;
	if(!d||!d->base||!d->profile)return EINVAL;
	mv64xxx_write(d,d->profile->soft_reset,0);
	if((r=mv64xxx_program_clock(d))!=0)return r;
	mv64xxx_write(d,d->profile->address,0);
	mv64xxx_write(d,d->profile->extended_address,0);
	mv64xxx_i2c_offload_reset(d);
	mv64xxx_stop(d);
	d->hardware_initialized=true;
	return 0;
}

static int mv64xxx_wait_iflg(mv64xxx_i2c*d){
	unsigned count=MV64XXX_I2C_TIMEOUT;
	while(count--){
		if(mv64xxx_read(d,d->profile->control)&MV64XXX_CTL_IFLG)return 0;
		cpu_relax();
	}
	return ETIMEDOUT;
}

static int mv64xxx_message(mv64xxx_i2c*d,i2c_msg*msg,bool last){
	uint32_t control,status;
	bool ten_bit_restart=false;
	size_t pos=0;
	int r;
	if(!msg||msg->addr>((msg->flags&I2C_M_TEN)?0x3ff:0x7f)||(msg->len&&!msg->buf))return EINVAL;
	control=MV64XXX_CTL_EN|MV64XXX_CTL_START;
	if((msg->flags&I2C_M_RD)&&msg->len>1)control|=MV64XXX_CTL_ACK;
	mv64xxx_write(d,d->profile->control,control);
	for(;;){
		if((r=mv64xxx_wait_iflg(d))!=0){
			mv64xxx_stop(d);
			return r;
		}
		status=mv64xxx_read(d,d->profile->status)&0xff;
		switch(status){
			case MV64XXX_ST_START:
			case MV64XXX_ST_RESTART:
				mv64xxx_write(d,d->profile->data,
					mv64xxx_address_byte(msg,(ten_bit_restart||!(msg->flags&I2C_M_TEN))&&!!(msg->flags&I2C_M_RD)));
				control=MV64XXX_CTL_EN;
				break;
			case MV64XXX_ST_WADDR_ACK:
				if((msg->flags&I2C_M_TEN)&&!ten_bit_restart){
					mv64xxx_write(d,d->profile->data,msg->addr&0xffU);
					control=MV64XXX_CTL_EN;
					break;
				}
				[[fallthrough]];
			case MV64XXX_ST_WADDR2_ACK:
				if((msg->flags&I2C_M_TEN)&&(msg->flags&I2C_M_RD)&&!ten_bit_restart){
					ten_bit_restart=true;
					mv64xxx_write(d,d->profile->control,mv64xxx_ack_iflg(d,MV64XXX_CTL_EN));
					mv64xxx_write(d,d->profile->control,MV64XXX_CTL_EN|MV64XXX_CTL_START);
					mv64xxx_delay_repeated_start(d);
					continue;
				}
				[[fallthrough]];
			case MV64XXX_ST_WDATA_ACK:
				if(pos<msg->len){
					mv64xxx_write(d,d->profile->data,msg->buf[pos++]);
					control=MV64XXX_CTL_EN;
				}else{
					if(last)mv64xxx_stop(d);
					return 0;
				}
				break;
			case MV64XXX_ST_RADDR_ACK:
			case MV64XXX_ST_RADDR2_ACK:
				if(!msg->len){
					if(last)mv64xxx_stop(d);
					return 0;
				}
				control=MV64XXX_CTL_EN;
				if(msg->len>1)control|=MV64XXX_CTL_ACK;
				break;
			case MV64XXX_ST_RDATA_ACK:
				if(pos+1>=msg->len){
					mv64xxx_stop(d);
					return EIO;
				}
				msg->buf[pos++]=(uint8_t)mv64xxx_read(d,d->profile->data);
				control=MV64XXX_CTL_EN;
				if(pos+1<msg->len)control|=MV64XXX_CTL_ACK;
				break;
			case MV64XXX_ST_RDATA_NAK:
				if(pos+1!=msg->len){
					mv64xxx_stop(d);
					return EIO;
				}
				msg->buf[pos++]=(uint8_t)mv64xxx_read(d,d->profile->data);
				if(last)mv64xxx_stop(d);
				return 0;
			case MV64XXX_ST_WADDR_NAK:
			case MV64XXX_ST_WADDR2_NAK:
			case MV64XXX_ST_WDATA_NAK:
			case MV64XXX_ST_RADDR_NAK:
			case MV64XXX_ST_RADDR2_NAK:
				mv64xxx_stop(d);
				return ENXIO;
			case MV64XXX_ST_ARB_LOST:
				mv64xxx_stop(d);
				return EAGAIN;
			default:
				mv64xxx_stop(d);
				return EIO;
		}
		mv64xxx_write(d,d->profile->control,mv64xxx_ack_iflg(d,control));
	}
}

static int mv64xxx_validate(i2c_msg*msgs,int count){
	if(!msgs||count<=0)return EINVAL;
	for(int i=0;i<count;i++)if(msgs[i].addr>((msgs[i].flags&I2C_M_TEN)?0x3ff:0x7f)||(msgs[i].len&&!msgs[i].buf))return EINVAL;
	return 0;
}

static bool mv64xxx_irq_start(mv64xxx_i2c*d){
	int r;
	if(unlikely(!d->irq_claimed||!irq_is_ready()))return false;
	if(!d->irq_armed){
		if((r=irq_set_type(d->irq,d->irq_type))!=0)return false;
		irq_enable(d->irq);
		d->irq_armed=true;
	}
	return true;
}

static int mv64xxx_xfer_poll(i2c_adapter*adapter,i2c_msg*msgs,int count,int*done){
	mv64xxx_i2c*d;
	int r;
	if(!adapter||!(d=adapter->algo_data)||!done)return EINVAL;
	*done=0;
	for(int i=0;i<count;i++){
		if((r=mv64xxx_message(d,&msgs[i],i==count-1))!=0)return r;
		(*done)++;
	}
	return 0;
}

static int mv64xxx_xfer(i2c_adapter*adapter,i2c_msg*msgs,int count,int*done){
	mv64xxx_i2c*d;
	uintn_t flags;
	unsigned timeout;
	bool offload;
	int r;
	if(!adapter||!(d=adapter->algo_data)||!done)return EINVAL;
	if((r=mv64xxx_validate(msgs,count))!=0)return r;
	offload=mv64xxx_i2c_can_offload(d,msgs,count);
	if(!sched_can_block()||!mv64xxx_irq_start(d))return mv64xxx_xfer_poll(adapter,msgs,count,done);
	*done=0;
	completion_reinit(&d->complete);
	flags=spinlock_lock_irqsave(&d->state_lock);
	d->msgs=msgs;
	d->num_msgs=count;
	d->current=0;
	d->completed=0;
	d->result=0;
	d->active=true;
	if((r=mv64xxx_i2c_hw_init(d))!=0){
		d->active=false;
		spinlock_unlock_irqrestore(&d->state_lock,flags);
		return r;
	}
	if(offload)mv64xxx_i2c_offload_start_locked(d);
	else mv64xxx_start_current_locked(d);
	spinlock_unlock_irqrestore(&d->state_lock,flags);
	timeout=adapter->timeout_ms?:1000;
	do{
		r=wait_for_completion_timeout(&d->complete,timeout);
	}while(r==EINTR);
	flags=spinlock_lock_irqsave(&d->state_lock);
	if(r&&d->active){
		if(d->offload_active)mv64xxx_i2c_offload_abort_locked(d,r);
		else mv64xxx_finish_locked(d,r);
		mv64xxx_i2c_hw_init(d);
	}else r=d->result;
	*done=d->completed;
	d->msgs=NULL;
	d->pos=0;
	d->num_msgs=0;
	d->current=0;
	spinlock_unlock_irqrestore(&d->state_lock,flags);
	return r;
}

static uint32_t mv64xxx_functionality(i2c_adapter*adapter){
	(void)adapter;
	return I2C_FUNC_I2C|I2C_FUNC_10BIT_ADDR|I2C_FUNC_SMBUS_EMUL;
}

const i2c_algorithm mv64xxx_i2c_algorithm={
	.master_xfer=mv64xxx_xfer,
	.functionality=mv64xxx_functionality,
};
