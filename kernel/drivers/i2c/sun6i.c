/* Allwinner sun4i/sun6i I2C controller. */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<list.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/spinlock.h>
#include<kernel/task.h>
#include<kernel/sync.h>
#include<kernel/log.h>
#include<kernel/irq.h>
#include<kernel/timer.h>
#include<kernel/mmio.h>
#include<kernel/pinctrl.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/driver/clock.h>
#include<kernel/i2c.h>
#include<platform.h>

#define SUNXI_I2C_ADDR      0x00
#define SUNXI_I2C_XADDR     0x04
#define SUNXI_I2C_DATA      0x08
#define SUNXI_I2C_CTL       0x0c
#define SUNXI_I2C_STATUS    0x10
#define SUNXI_I2C_CLK       0x14
#define SUNXI_I2C_SRST      0x18

#define SUNXI_CTL_ACK       BIT(2)
#define SUNXI_CTL_IFLG      BIT(3)
#define SUNXI_CTL_STP       BIT(4)
#define SUNXI_CTL_STA       BIT(5)
#define SUNXI_CTL_TWIEN     BIT(6)
#define SUNXI_CTL_INTEN     BIT(7)

#define SUNXI_ST_START      0x08
#define SUNXI_ST_RESTART    0x10
#define SUNXI_ST_WADDR_ACK  0x18
#define SUNXI_ST_WADDR_NAK  0x20
#define SUNXI_ST_WDATA_ACK  0x28
#define SUNXI_ST_WDATA_NAK  0x30
#define SUNXI_ST_ARB_LOST   0x38
#define SUNXI_ST_RADDR_ACK  0x40
#define SUNXI_ST_RADDR_NAK  0x48
#define SUNXI_ST_RDATA_ACK  0x50
#define SUNXI_ST_RDATA_NAK  0x58

#define SUNXI_I2C_TIMEOUT 1000000U

struct sunxi_i2c_data{
	uint8_t*base;
	uint32_t input_hz;
	uint32_t bus_hz;
	clk*clock;
	spinlock state_lock;
	completion complete;
	i2c_msg*msgs;
	size_t pos;
	int num_msgs;
	int current;
	int completed;
	int result;
	unsigned irq;
	irq_type irq_type;
	bool active;
	bool irq_claimed;
	bool irq_armed;
	i2c_adapter adapter;
};

static inline uint32_t sunxi_read(struct sunxi_i2c_data*d,unsigned reg){
	return mmio_read32(d->base+reg);
}
static inline void sunxi_write(struct sunxi_i2c_data*d,unsigned reg,uint32_t v){
	mmio_write32(d->base+reg,v);
}

static void sunxi_i2c_stop(struct sunxi_i2c_data*d){
	sunxi_write(d,SUNXI_I2C_CTL,SUNXI_CTL_TWIEN|SUNXI_CTL_STP);
}

static uint32_t sunxi_i2c_ctl(bool interrupts){
	return SUNXI_CTL_TWIEN|(interrupts?SUNXI_CTL_INTEN:0);
}

static void sunxi_i2c_finish_locked(struct sunxi_i2c_data*d,int result){
	/* IFLG is write-one-to-clear on sun6i; leave INTEN clear while stopped. */
	sunxi_write(d,SUNXI_I2C_CTL,SUNXI_CTL_TWIEN|SUNXI_CTL_STP|SUNXI_CTL_IFLG);
	d->result=result;
	d->active=false;
}

static void sunxi_i2c_restart_locked(struct sunxi_i2c_data*d){
	d->completed++;
	d->current++;
	d->pos=0;
	/* START is latched by the first write.  The second write clears the
	 * previous interrupt flag, matching the sun6i irq_clear_inverted path in
	 * the mainline mv64xxx driver. */
	sunxi_write(d,SUNXI_I2C_CTL,sunxi_i2c_ctl(true)|SUNXI_CTL_IFLG);
	sunxi_write(d,SUNXI_I2C_CTL,sunxi_i2c_ctl(true)|SUNXI_CTL_STA);
}

static void sunxi_i2c_start_current_locked(struct sunxi_i2c_data*d){
	d->pos=0;
	sunxi_write(d,SUNXI_I2C_CTL,sunxi_i2c_ctl(true)|SUNXI_CTL_STA);
}

static bool sun6i_i2c_irq(unsigned irq,void*arg){
	struct sunxi_i2c_data*d=arg;
	uint32_t ctl,status,next_ctl=sunxi_i2c_ctl(true)|SUNXI_CTL_IFLG;
	bool handled=true,wake=false;
	(void)irq;
	if(unlikely(!d||!d->base))return false;
	spinlock_lock(&d->state_lock);
	ctl=sunxi_read(d,SUNXI_I2C_CTL);
	if(unlikely(!d->active)){
		if(ctl&SUNXI_CTL_IFLG)
			sunxi_write(d,SUNXI_I2C_CTL,SUNXI_CTL_TWIEN|SUNXI_CTL_IFLG);
		else handled=false;
		goto out;
	}
	if(!(ctl&SUNXI_CTL_IFLG)){
		handled=false;
		goto out;
	}
	status=sunxi_read(d,SUNXI_I2C_STATUS)&0xff;
	switch(status){
		case SUNXI_ST_START:
		case SUNXI_ST_RESTART:
			sunxi_write(d,SUNXI_I2C_DATA,
				((uint32_t)d->msgs[d->current].addr<<1)|
				!!(d->msgs[d->current].flags&I2C_M_RD));
			break;
		case SUNXI_ST_WADDR_ACK:
		case SUNXI_ST_WDATA_ACK:
			if(d->pos<d->msgs[d->current].len){
				sunxi_write(d,SUNXI_I2C_DATA,
					d->msgs[d->current].buf[d->pos++]);
				break;
			}
			if(d->current+1<d->num_msgs){
				sunxi_i2c_restart_locked(d);
				goto out;
			}
			d->completed++;
			sunxi_i2c_finish_locked(d,0);
			wake=true;
			goto out;
		case SUNXI_ST_RADDR_ACK:
			if(!d->msgs[d->current].len){
				if(d->current+1<d->num_msgs){
					sunxi_i2c_restart_locked(d);
					goto out;
				}
				d->completed++;
				sunxi_i2c_finish_locked(d,0);
				wake=true;
				goto out;
			}
			if(d->msgs[d->current].len>1)next_ctl|=SUNXI_CTL_ACK;
			break;
		case SUNXI_ST_RDATA_ACK:
			if(d->pos+1>=d->msgs[d->current].len){
				sunxi_i2c_finish_locked(d,EIO);
				wake=true;
				goto out;
			}
			d->msgs[d->current].buf[d->pos++]=(uint8_t)
				sunxi_read(d,SUNXI_I2C_DATA);
			if(d->pos+1<d->msgs[d->current].len)next_ctl|=SUNXI_CTL_ACK;
			break;
		case SUNXI_ST_RDATA_NAK:
			if(d->pos+1!=d->msgs[d->current].len){
				sunxi_i2c_finish_locked(d,EIO);
				wake=true;
				goto out;
			}
			d->msgs[d->current].buf[d->pos++]=(uint8_t)
				sunxi_read(d,SUNXI_I2C_DATA);
			if(d->current+1<d->num_msgs){
				sunxi_i2c_restart_locked(d);
				goto out;
			}
			d->completed++;
			sunxi_i2c_finish_locked(d,0);
			wake=true;
			goto out;
		case SUNXI_ST_WADDR_NAK:
		case SUNXI_ST_WDATA_NAK:
		case SUNXI_ST_RADDR_NAK:
			sunxi_i2c_finish_locked(d,ENXIO);
			wake=true;
			goto out;
		case SUNXI_ST_ARB_LOST:
			sunxi_i2c_finish_locked(d,EAGAIN);
			wake=true;
			goto out;
		default:
			sunxi_i2c_finish_locked(d,EIO);
			wake=true;
			goto out;
	}
	sunxi_write(d,SUNXI_I2C_CTL,next_ctl);
	out:
	spinlock_unlock(&d->state_lock);
	if(wake)complete(&d->complete);
	return handled;
}

static void sunxi_i2c_clock(struct sunxi_i2c_data*d){
	unsigned best_m=0,best_n=0;
	uint32_t best=0,best_diff=UINT32_MAX;
	unsigned n,m;
	if(!d->input_hz)d->input_hz=24000000;
	if(!d->bus_hz)d->bus_hz=100000;
	for(n=0;n<8;n++)for(m=0;m<16;m++){
		uint32_t rate=d->input_hz/(10U*(m+1U)*(1U<<n));
		uint32_t diff=rate>d->bus_hz?rate-d->bus_hz:d->bus_hz-rate;
		if(!best||diff<best_diff)best=rate,best_diff=diff,best_m=m,best_n=n;
	}
	sunxi_write(d,SUNXI_I2C_CLK,(best_m<<3)|best_n);
}

static int sunxi_i2c_wait_iflg(struct sunxi_i2c_data*d){
	unsigned count=SUNXI_I2C_TIMEOUT;
	while(count--){
		if(sunxi_read(d,SUNXI_I2C_CTL)&SUNXI_CTL_IFLG)return 0;
		cpu_relax();
	}
	return ETIMEDOUT;
}

static int sunxi_i2c_message(struct sunxi_i2c_data*d,i2c_msg*msg,bool last){
	uint32_t ctl,status;
	size_t pos=0;
	int r;
	if(!msg||msg->addr>0x7f||(msg->len&&!msg->buf))return EINVAL;
	/* START is left asserted for the first message and creates a repeated
	 * START for a following message. */
	ctl=SUNXI_CTL_TWIEN|SUNXI_CTL_STA;
	if((msg->flags&I2C_M_RD)&&msg->len>1)ctl|=SUNXI_CTL_ACK;
	sunxi_write(d,SUNXI_I2C_CTL,ctl);
	for(;;){
		if((r=sunxi_i2c_wait_iflg(d))!=0){sunxi_i2c_stop(d);return r;}
		status=sunxi_read(d,SUNXI_I2C_STATUS)&0xff;
		switch(status){
			case SUNXI_ST_START:
			case SUNXI_ST_RESTART:
				sunxi_write(d,SUNXI_I2C_DATA,
					((uint32_t)msg->addr<<1)|!!(msg->flags&I2C_M_RD));
				ctl=SUNXI_CTL_TWIEN|SUNXI_CTL_IFLG;
				break;
			case SUNXI_ST_WADDR_ACK:
			case SUNXI_ST_WDATA_ACK:
				if(pos<msg->len){
					sunxi_write(d,SUNXI_I2C_DATA,msg->buf[pos++]);
					ctl=SUNXI_CTL_TWIEN|SUNXI_CTL_IFLG;
				}else if(last){sunxi_i2c_stop(d);return 0;
				}else{return 0;}
				break;
			case SUNXI_ST_RADDR_ACK:
				if(!msg->len){if(last)sunxi_i2c_stop(d);return 0;}
				ctl=SUNXI_CTL_TWIEN|SUNXI_CTL_IFLG;
				if(msg->len>1)ctl|=SUNXI_CTL_ACK;
				break;
			case SUNXI_ST_RDATA_ACK:
				if(pos+1>=msg->len){sunxi_i2c_stop(d);return EIO;}
				msg->buf[pos++]=(uint8_t)sunxi_read(d,SUNXI_I2C_DATA);
				ctl=SUNXI_CTL_TWIEN|SUNXI_CTL_IFLG;
				if(pos+1<msg->len)ctl|=SUNXI_CTL_ACK;
				break;
			case SUNXI_ST_RDATA_NAK:
				if(pos+1!=msg->len){sunxi_i2c_stop(d);return EIO;}
				msg->buf[pos++]=(uint8_t)sunxi_read(d,SUNXI_I2C_DATA);
				if(last)sunxi_i2c_stop(d);
				return 0;
			case SUNXI_ST_WADDR_NAK:
			case SUNXI_ST_WDATA_NAK:
			case SUNXI_ST_RADDR_NAK:
				sunxi_i2c_stop(d);return ENXIO;
			case SUNXI_ST_ARB_LOST:
			default:
				sunxi_i2c_stop(d);return EIO;
		}
		sunxi_write(d,SUNXI_I2C_CTL,ctl);
	}
}

static int sunxi_i2c_validate(i2c_msg*msgs,int num){
	if(!msgs||num<=0)return EINVAL;
	for(int i=0;i<num;i++)
		if(msgs[i].addr>0x7f||(msgs[i].len&&!msgs[i].buf))return EINVAL;
	return 0;
}

static bool sunxi_i2c_irq_start(struct sunxi_i2c_data*d){
	int r;
	if(unlikely(!d->irq_claimed||!irq_is_ready()))return false;
	if(!d->irq_armed){
		if((r=irq_set_type(d->irq,d->irq_type))!=0)return false;
		irq_enable(d->irq);
		d->irq_armed=true;
	}
	return true;
}

static int sunxi_i2c_xfer_poll(i2c_adapter*adapter,i2c_msg*msgs,int num,int*done){
	struct sunxi_i2c_data*d;
	int i,r;
	if(!adapter||!(d=adapter->algo_data)||!msgs||num<=0||!done)return EINVAL;
	*done=0;
	for(i=0;i<num;i++){
		if((r=sunxi_i2c_message(d,&msgs[i],i==num-1))!=0)return r;
		(*done)++;
	}
	return 0;
}

static int sunxi_i2c_xfer(i2c_adapter*adapter,i2c_msg*msgs,int num,int*done){
	struct sunxi_i2c_data*d;
	uintn_t flags;
	unsigned timeout;
	int r;
	if(!adapter||!(d=adapter->algo_data)||!msgs||num<=0||!done)return EINVAL;
	if((r=sunxi_i2c_validate(msgs,num))!=0)return r;
	if(!sched_is_enabled()||!timer_is_initialized()||!irq_enabled()||
	   !sunxi_i2c_irq_start(d))
		return sunxi_i2c_xfer_poll(adapter,msgs,num,done);
	*done=0;
	completion_reinit(&d->complete);
	flags=spinlock_lock_irqsave(&d->state_lock);
	d->msgs=msgs,d->num_msgs=num,d->current=0,d->completed=0;
	d->result=0,d->active=true;
	sunxi_write(d,SUNXI_I2C_SRST,0);
	sunxi_i2c_start_current_locked(d);
	spinlock_unlock_irqrestore(&d->state_lock,flags);
	timeout=adapter->timeout_ms?:1000;
	r=wait_for_completion_timeout(&d->complete,timeout);
	flags=spinlock_lock_irqsave(&d->state_lock);
	if(r&&d->active){
		sunxi_i2c_finish_locked(d,r);
		sunxi_write(d,SUNXI_I2C_SRST,0);
	}else r=d->result;
	*done=d->completed;
	d->msgs=NULL,d->pos=0,d->num_msgs=0,d->current=0;
	spinlock_unlock_irqrestore(&d->state_lock,flags);
	return r;
}

static uint32_t sunxi_i2c_functionality(i2c_adapter*adapter){
	(void)adapter;
	return I2C_FUNC_I2C|I2C_FUNC_SMBUS_EMUL;
}

static const i2c_algorithm sunxi_i2c_algo={
	.master_xfer=sunxi_i2c_xfer,.functionality=sunxi_i2c_functionality,
};

static int sunxi_i2c_probe(device*dev){
	struct sunxi_i2c_data*d;
	uint32_t rate=100000;
	irq_type type;
	unsigned irq;
	int r;
	if(!dev||!dev->data||!dev->res)return EINVAL;
	d=dev->data;
	if(dev->res->next||dev->res->length<0x1c)return ERANGE;
	d->base=(uint8_t*)(uintptr_t)dev->res->base;
	of_read_u32(&dev->of,"clock-frequency",&rate);
	d->bus_hz=rate,d->input_hz=24000000;
	if(!d->clock){
		if(!(d->clock=clk_get(dev,NULL)))return errno?:EPROBE_DEFER;
		if((r=clk_prepare_enable(d->clock))!=0){clk_put(d->clock);d->clock=NULL;return r;}
		d->input_hz=(uint32_t)clk_get_rate(d->clock)?:24000000;
	}
	sunxi_write(d,SUNXI_I2C_SRST,0);
	sunxi_i2c_clock(d);
	if((r=pinctrl_apply_default(dev))!=0&&r!=ENOENT)return r;
	spinlock_init(&d->state_lock);
	completion_init(&d->complete,"sun6i-i2c");
	d->irq=IRQ_SPURIOUS;
	sunxi_write(d,SUNXI_I2C_CTL,SUNXI_CTL_TWIEN|SUNXI_CTL_STP|SUNXI_CTL_IFLG);
	if((r=of_irq_get(&dev->of,0,&irq,&type))!=0)return r;
	if((r=irq_register(irq,sun6i_i2c_irq,d,"sun6i-i2c"))!=0)return r;
	d->irq=irq,d->irq_type=type,d->irq_claimed=true;
	memzero(&d->adapter,sizeof(d->adapter));
	strlcpy(d->adapter.name,dev->id,sizeof(d->adapter.name));
	d->adapter.nr=-1;
	d->adapter.algo=&sunxi_i2c_algo;
	d->adapter.algo_data=d;
	d->adapter.dev=dev;
	d->adapter.of_node=&dev->of;
	d->adapter.retries=3;
	d->adapter.timeout_ms=1000;
	if((r=i2c_add_adapter(&d->adapter))!=0){
		if(d->irq_claimed){
			irq_unregister_handler(
			d->irq,sun6i_i2c_irq,d
			);
		}
		d->irq_claimed=false,d->irq=IRQ_SPURIOUS;
		return r;
	}
	dev_info(dev,"Allwinner sun6i I2C at 0x%"FMT_H64" (%u Hz%s)",
		dev->res->real,d->bus_hz,d->irq_claimed?", IRQ capable":"");
	return 0;
}

static of_match sunxi_i2c_of_match[]={
	{"allwinner,sun4i-a10-i2c",NULL},
	{"allwinner,sun6i-a31-i2c",NULL},
	{NULL,NULL},
};

static driver sunxi_i2c_driver={
	.id="sun6i-i2c",.name="Allwinner sun4i/sun6i I2C",
	.type=DRIVER_I2C_BUS,.data_size=sizeof(struct sunxi_i2c_data),
	.probe=sunxi_i2c_probe,
	.of=sunxi_i2c_of_match,
	.features={.mmio=true,.translatable=true,.irq=true},
};

REGISTER_DRIVER(sunxi_i2c_driver);
