/*
 * Broadcom BCM2835/BCM2711 BSC I2C master.
 *
 * Interrupts drive normal transfers.  A polling fallback remains available
 * before the scheduler and timer are online.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include<kernel/time/timer.h>
#include<kernel/mm/mmio.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/connections/i2c.h>
#include<platform.h>

#define BSC_C       0x00
#define BSC_S       0x04
#define BSC_DLEN    0x08
#define BSC_A       0x0c
#define BSC_FIFO    0x10
#define BSC_DIV     0x14
#define BSC_DEL     0x18
#define BSC_CLKT    0x1c

#define BSC_C_I2CEN BIT(15)
#define BSC_C_INTR  BIT(10)
#define BSC_C_INTT  BIT(9)
#define BSC_C_INTD  BIT(8)
#define BSC_C_ST    BIT(7)
#define BSC_C_CLEAR (BIT(5)|BIT(4))
#define BSC_C_READ  BIT(0)

#define BSC_S_CLKT  BIT(9)
#define BSC_S_ERR   BIT(8)
#define BSC_S_RXF   BIT(7)
#define BSC_S_TXE   BIT(6)
#define BSC_S_RXD   BIT(5)
#define BSC_S_TXD   BIT(4)
#define BSC_S_RXR   BIT(3)
#define BSC_S_TXW   BIT(2)
#define BSC_S_DONE  BIT(1)
#define BSC_S_TA    BIT(0)
#define BSC_S_CLEAR (BSC_S_CLKT|BSC_S_ERR|BSC_S_DONE)

#define BCM2835_BSC_FIFO_SIZE 16
#define BCM2835_BSC_TIMEOUT   1000000U

struct bcm2835_i2c_data{
	uint8_t*base;
	uint32_t input_hz;
	uint32_t bus_hz;
	clk*clock;
	spinlock state_lock;
	completion complete;
	i2c_msg*msgs;
	uint8_t*buf;
	size_t remaining;
	int num_msgs;
	int current;
	int completed;
	int result;
	unsigned irq;
	irq_type irq_type;
	bool active;
	bool irq_claimed;
	bool irq_armed;
	bool clock_enabled;
	bool hardware_initialized;
	i2c_adapter adapter;
};

static inline uint32_t bsc_read(struct bcm2835_i2c_data*d,unsigned reg){
	return mmio_read32(d->base+reg);
}

static inline void bsc_write(struct bcm2835_i2c_data*d,unsigned reg,uint32_t v){
	mmio_write32(d->base+reg,v);
}

static void bsc_reset(struct bcm2835_i2c_data*d){
	bsc_write(d,BSC_C,BSC_C_I2CEN|BSC_C_CLEAR);
	bsc_write(d,BSC_S,BSC_S_CLEAR);
}

static void bsc_quiesce(struct bcm2835_i2c_data*d){
	/* CLEAR without I2CEN also disables every interrupt source. */
	bsc_write(d,BSC_C,BSC_C_CLEAR);
	bsc_write(d,BSC_S,BSC_S_CLEAR);
}

static int bsc_divider(struct bcm2835_i2c_data*d){
	uint32_t div;
	if(!d->bus_hz)d->bus_hz=100000;
	if(!d->input_hz)d->input_hz=250000000;
	div=(d->input_hz+d->bus_hz-1)/d->bus_hz;
	if(div<2)div=2;
	if(div>0xffff)div=0xffff;
	bsc_write(d,BSC_DIV,div&~1U);
	/* FEDL is the falling-edge delay and REDL the rising-edge sample
	 * delay.  Keep both within the hardware's half-divider limit, as the
	 * mainline driver does. */
	{
		uint32_t fedl=MAX(div/16,1U);
		uint32_t redl=MAX(div/4,1U);
		if(fedl>div/2)fedl=div/2;
		if(redl>div/2)redl=div/2;
		bsc_write(d,BSC_DEL,(fedl<<16)|redl);
	}
	bsc_write(d,BSC_CLKT,0);
	return 0;
}

static void bsc_start(struct bcm2835_i2c_data*d,const i2c_msg*msg,bool last,bool interrupts){
	uint32_t control=BSC_C_I2CEN|BSC_C_ST;
	/* INTT/INTR make TXW/RXR available while the transfer is active.  A
	 * subsequent BSC_C_ST written while TA is set produces a repeated START;
	 * this is how the hardware supports the usual register read sequence. */
	if(msg->flags&I2C_M_RD)control|=BSC_C_READ;
	if(interrupts)control|=(msg->flags&I2C_M_RD)?BSC_C_INTR:BSC_C_INTT;
	if(interrupts&&last)control|=BSC_C_INTD;
	bsc_write(d,BSC_A,msg->addr);
	bsc_write(d,BSC_DLEN,(uint32_t)msg->len);
	bsc_write(d,BSC_C,control);
}

static void bsc_start_current_locked(struct bcm2835_i2c_data*d){
	i2c_msg*msg=&d->msgs[d->current];
	d->buf=msg->buf;
	d->remaining=msg->len;
	bsc_start(d,msg,d->current==d->num_msgs-1,true);
}

static void bsc_fill_txfifo_locked(struct bcm2835_i2c_data*d){
	while(d->remaining&&(bsc_read(d,BSC_S)&BSC_S_TXD)){
		bsc_write(d,BSC_FIFO,*d->buf++);
		d->remaining--;
	}
}

static void bsc_drain_rxfifo_locked(struct bcm2835_i2c_data*d){
	while(d->remaining&&(bsc_read(d,BSC_S)&BSC_S_RXD)){
		*d->buf++=(uint8_t)bsc_read(d,BSC_FIFO);
		d->remaining--;
	}
}

static void bsc_finish_locked(struct bcm2835_i2c_data*d,int result){
	bsc_quiesce(d);
	d->result=result;
	d->active=false;
}

static bool bcm2835_i2c_irq(unsigned irq,void*arg){
	struct bcm2835_i2c_data*d=arg;
	uint32_t status;
	bool handled=false,wake=false;
	(void)irq;
	if(unlikely(!d||!d->base))return false;
	spinlock_lock(&d->state_lock);
	status=bsc_read(d,BSC_S);
	if(unlikely(!d->active)){
		if(status&(BSC_S_CLKT|BSC_S_ERR|BSC_S_DONE)){
			bsc_quiesce(d);
			handled=true;
		}
		goto out;
	}
	if(status&(BSC_S_CLKT|BSC_S_ERR)){
		bsc_finish_locked(d,(status&BSC_S_CLKT)?ETIMEDOUT:EREMOTEIO);
		handled=wake=true;
		goto out;
	}
	if(status&BSC_S_DONE){
		i2c_msg*msg=&d->msgs[d->current];
		if(msg->flags&I2C_M_RD)bsc_drain_rxfifo_locked(d);
		status=bsc_read(d,BSC_S);
		if(d->remaining||(msg->flags&I2C_M_RD&&status&BSC_S_RXD)||d->current!=d->num_msgs-1)bsc_finish_locked(d,EIO);
		else{
			d->completed++;
			bsc_finish_locked(d,0);
		}
		handled=wake=true;
		goto out;
	}
	if(status&BSC_S_TXW){
		handled=true;
		if(unlikely(d->remaining==0)){
			bsc_finish_locked(d,EIO);
			wake=true;
			goto out;
		}
		bsc_fill_txfifo_locked(d);
		if(d->current+1<d->num_msgs&&d->remaining==0){
			d->completed++;
			d->current++;
			bsc_start_current_locked(d);
		}
		goto out;
	}
	if(status&BSC_S_RXR){
		handled=true;
		if(unlikely(d->remaining==0)){
			bsc_finish_locked(d,EIO);
			wake=true;
		}else bsc_drain_rxfifo_locked(d);
	}
	out:
	spinlock_unlock(&d->state_lock);
	if(wake)complete(&d->complete);
	return handled;
}

static int bcm2835_i2c_validate(i2c_msg*msgs,int num){
	if(!msgs||num<=0)return EINVAL;
	for(int i=0;i<num;i++){
		if(msgs[i].addr>0x7f||msgs[i].len>0xffff||(msgs[i].len&&!msgs[i].buf))return EINVAL;
		if((msgs[i].flags&I2C_M_RD)&&i!=num-1)return ENOTSUP;
	}
	return 0;
}

static bool bcm2835_i2c_irq_start(struct bcm2835_i2c_data*d){
	int r;
	if(unlikely(!d->irq_claimed||!irq_is_ready()))return false;
	if(!d->irq_armed){
		if((r=irq_set_type(d->irq,d->irq_type))!=0)return false;
		irq_enable(d->irq);
		d->irq_armed=true;
	}
	return true;
}

static int bcm2835_i2c_xfer_poll(struct bcm2835_i2c_data*d,i2c_msg*msgs,int num,int*done){
	unsigned timeout=BCM2835_BSC_TIMEOUT;
	int current=0;
	size_t pos=0;
	if(!d||!done)return EINVAL;
	*done=0;
	bsc_reset(d);
	bsc_start(d,&msgs[0],num==1,false);
	while(timeout--){
		uint32_t status=bsc_read(d,BSC_S);
		i2c_msg*msg=&msgs[current];
		if(status&(BSC_S_ERR|BSC_S_CLKT)){
			bsc_reset(d);
			return (status&BSC_S_CLKT)?ETIMEDOUT:EIO;
		}
		/* Once all write bytes have been queued, hand the active bus to the
		 * next message before DONE can generate a STOP.  TXW is asserted when
		 * the FIFO reaches the low-water mark and is the reliable hand-off
		 * point used by the mainline driver. */
		if(!(msg->flags&I2C_M_RD)&&current+1<num&&pos==msg->len&&(status&BSC_S_TXW)){
			(*done)++;
			current++;
			pos=0;
			bsc_start(d,&msgs[current],current==num-1,false);
			continue;
		}
		if(msg->flags&I2C_M_RD){
			while(pos<msg->len&&(status&BSC_S_RXD)){
				msg->buf[pos++]=(uint8_t)bsc_read(d,BSC_FIFO);
				status=bsc_read(d,BSC_S);
			}
		}else{
			while(pos<msg->len&&(status&BSC_S_TXD)){
				bsc_write(d,BSC_FIFO,msg->buf[pos++]);
				status=bsc_read(d,BSC_S);
			}
		}
		if(status&BSC_S_DONE){
			/* Drain a final read FIFO before judging the received length. */
			if(msg->flags&I2C_M_RD){
				while(pos<msg->len&&(status&BSC_S_RXD)){
					msg->buf[pos++]=(uint8_t)bsc_read(d,BSC_FIFO);
					status=bsc_read(d,BSC_S);
				}
			}
			/* RXD after the expected length means the controller received more
			 * data than requested; match the mainline length check instead of
			 * silently accepting a truncated transaction. */
			if(pos!=msg->len||(msg->flags&I2C_M_RD&&status&BSC_S_RXD)||current!=num-1){
				bsc_reset(d);
				return EIO;
			}
			(*done)++;
			bsc_write(d,BSC_S,BSC_S_CLEAR);
			return 0;
		}
		cpu_relax();
	}
	bsc_reset(d);
	return ETIMEDOUT;
}

static int bcm2835_i2c_xfer(i2c_adapter*adapter,i2c_msg*msgs,int num,int*done){
	struct bcm2835_i2c_data*d;
	uintn_t flags;
	unsigned timeout;
	int r;
	if(!adapter||!(d=adapter->algo_data)||!msgs||num<=0||!done)return EINVAL;
	if((r=bcm2835_i2c_validate(msgs,num))!=0)return r;
	if(!sched_is_enabled()||!timer_is_initialized()||!irq_enabled()||!bcm2835_i2c_irq_start(d))
		return bcm2835_i2c_xfer_poll(d,msgs,num,done);
	*done=0;
	completion_reinit(&d->complete);
	flags=spinlock_lock_irqsave(&d->state_lock);
	d->msgs=msgs;
	d->num_msgs=num;
	d->current=0;
	d->completed=0;
	d->result=0;
	d->active=true;
	bsc_reset(d);
	bsc_start_current_locked(d);
	spinlock_unlock_irqrestore(&d->state_lock,flags);
	timeout=adapter->timeout_ms?:1000;
	r=wait_for_completion_timeout(&d->complete,timeout);
	flags=spinlock_lock_irqsave(&d->state_lock);
	if(r&&d->active)bsc_finish_locked(d,r);
	else r=d->result;
	*done=d->completed;
	d->msgs=NULL;
	d->buf=NULL;
	d->remaining=0;
	d->num_msgs=0;
	d->current=0;
	spinlock_unlock_irqrestore(&d->state_lock,flags);
	return r;
}

static uint32_t bcm2835_i2c_functionality(i2c_adapter*adapter){
	(void)adapter;
	return I2C_FUNC_I2C|I2C_FUNC_SMBUS_EMUL;
}

static const i2c_algorithm bcm2835_i2c_algo={
	.master_xfer=bcm2835_i2c_xfer,
	.functionality=bcm2835_i2c_functionality,
};

static int bcm2835_i2c_release(struct bcm2835_i2c_data*d){
	int r;
	if(!d)return EINVAL;
	if(d->adapter.registered&&(r=i2c_del_adapter(&d->adapter))!=0)return r;
	if(d->hardware_initialized){
		bsc_quiesce(d);
		d->hardware_initialized=false;
	}
	if(d->irq_claimed){
		if(d->irq_armed)irq_disable(d->irq);
		r=irq_unregister_handler(d->irq,bcm2835_i2c_irq,d);
		if(r&&r!=ENOENT)return r;
		d->irq_claimed=false;
		d->irq_armed=false;
		d->irq=IRQ_SPURIOUS;
	}
	if(d->clock){
		if(d->clock_enabled)clk_disable_unprepare(d->clock);
		clk_put(d->clock);
		d->clock=NULL;
		d->clock_enabled=false;
	}
	return 0;
}

static int bcm2835_i2c_probe(device*dev){
	struct bcm2835_i2c_data*d;
	uint32_t rate=100000;
	irq_type type;
	unsigned irq;
	int cleanup,r;
	if(!dev||!dev->data||!dev->res)return EINVAL;
	d=dev->data;
	if(dev->res->next||dev->res->length<0x20)return ERANGE;
	if(d->adapter.registered||d->irq_claimed||d->clock){
		if((r=bcm2835_i2c_release(d))!=0)return r;
	}
	memzero(d,sizeof(*d));
	d->base=(uint8_t*)(uintptr_t)dev->res->base;
	if(of_read_u32(&dev->of,"clock-frequency",&rate))rate=100000;
	d->bus_hz=rate;
	/* BSC is clocked by the DT-provided VPU clock.  Keep the fallback for
	 * old DTs without a clock property, but use the actual rate whenever it
	 * is available so divider calculations remain correct on BCM2711. */
	if(!d->clock){
		errno=0;
		d->clock=clk_get_optional(dev,NULL);
		if(errno){
			r=errno;
			goto fail;
		}
		if(d->clock&&(r=clk_prepare_enable(d->clock))!=0){
			goto fail;
		}
		d->clock_enabled=d->clock!=NULL;
	}
	d->input_hz=d->clock?(uint32_t)clk_get_rate(d->clock):0;
	if(!d->input_hz)d->input_hz=250000000;
	bsc_divider(d);
	d->hardware_initialized=true;
	if((r=pinctrl_apply_default(dev))!=0&&r!=ENOENT)goto fail;
	spinlock_init(&d->state_lock);
	completion_init(&d->complete,"bcm2835-i2c");
	d->irq=IRQ_SPURIOUS;
	bsc_quiesce(d);
	if((r=of_irq_get(&dev->of,0,&irq,&type))!=0)goto fail;
	if((r=irq_register(irq,bcm2835_i2c_irq,d,"bcm2835-i2c"))!=0)goto fail;
	d->irq=irq;
	d->irq_type=type;
	d->irq_claimed=true;
	memzero(&d->adapter,sizeof(d->adapter));
	strlcpy(d->adapter.name,dev->id,sizeof(d->adapter.name));
	d->adapter.nr=-1;
	d->adapter.algo=&bcm2835_i2c_algo;
	d->adapter.algo_data=d;
	d->adapter.dev=dev;
	d->adapter.of_node=&dev->of;
	d->adapter.retries=3;
	d->adapter.timeout_ms=1000;
	if((r=i2c_add_adapter(&d->adapter))!=0)goto fail;
	dev_info(dev,"Broadcom BSC I2C at 0x%"FMT_H64" (%u Hz%s)",dev->res->real,d->bus_hz,d->irq_claimed?", IRQ capable":"");
	return 0;
fail:
	cleanup=bcm2835_i2c_release(d);
	return cleanup?:r;
}

static int bcm2835_i2c_remove(device*dev){
	if(!dev||!dev->data)return EINVAL;
	return bcm2835_i2c_release(dev->data);
}

static of_match bcm2835_i2c_of_match[]={
	{"brcm,bcm2835-i2c",NULL},
	{"brcm,bcm2711-i2c",NULL},
	{NULL,NULL},
};

static driver bcm2835_i2c_driver={
	.id="bcm2835-i2c",
	.name="Broadcom BCM2835/2711 BSC I2C",
	.type=DRIVER_I2C_BUS,
	.data_size=sizeof(struct bcm2835_i2c_data),
	.probe=bcm2835_i2c_probe,
	.remove=bcm2835_i2c_remove,
	.of=bcm2835_i2c_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(bcm2835_i2c_driver);
