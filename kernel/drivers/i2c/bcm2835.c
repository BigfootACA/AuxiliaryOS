/*
 * Broadcom BCM2835/BCM2711 BSC I2C master.
 *
 * The BSC block is deliberately kept polling based here.  This is enough for
 * early board bring-up and for the small EEPROM/sensor clients supported by
 * this kernel, while retaining the Linux-compatible i2c_adapter ABI.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/spinlock.h>
#include<kernel/task.h>
#include<kernel/sync.h>
#include<kernel/log.h>
#include<kernel/mmio.h>
#include<kernel/pinctrl.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/driver/clock.h>
#include<kernel/i2c.h>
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

static void bsc_start(struct bcm2835_i2c_data*d,const i2c_msg*msg,bool last){
	uint32_t control=BSC_C_I2CEN|BSC_C_ST;
	/* INTT/INTR make TXW/RXR available while the transfer is active.  A
	 * subsequent BSC_C_ST written while TA is set produces a repeated START;
	 * this is how the hardware supports the usual register read sequence. */
	if(msg->flags&I2C_M_RD)control|=BSC_C_READ|BSC_C_INTR;
	else control|=BSC_C_INTT;
	if(last)control|=BSC_C_INTD;
	bsc_write(d,BSC_A,msg->addr);
	bsc_write(d,BSC_DLEN,(uint32_t)msg->len);
	bsc_write(d,BSC_C,control);
}

static int bcm2835_i2c_xfer_messages(struct bcm2835_i2c_data*d,
	 i2c_msg*msgs,int num,int*done){
	unsigned timeout=BCM2835_BSC_TIMEOUT;
	int current=0;
	size_t pos=0;
	if(!d||!msgs||num<=0||!done)return EINVAL;
	/* The BSC state machine can only hand over to another message while a
	 * write is active.  Linux exposes the same restriction: a read must be
	 * the final message in a combined transfer. */
	for(int i=0;i<num;i++){
		if(msgs[i].addr>0x7f||msgs[i].len>0xffff||
		   (msgs[i].len&&!msgs[i].buf))return EINVAL;
		if((msgs[i].flags&I2C_M_RD)&&i!=num-1)return ENOTSUP;
	}
	*done=0;
	bsc_reset(d);
	bsc_start(d,&msgs[0],num==1);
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
		if(!(msg->flags&I2C_M_RD)&&current+1<num&&pos==msg->len&&
		   (status&BSC_S_TXW)){
			(*done)++;
			current++;
			pos=0;
			bsc_start(d,&msgs[current],current==num-1);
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
			if(pos!=msg->len||(msg->flags&I2C_M_RD&&status&BSC_S_RXD)||
			   current!=num-1){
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
	int r;
	if(!adapter||!(d=adapter->algo_data)||!msgs||num<=0||!done)return EINVAL;
	if((r=bcm2835_i2c_xfer_messages(d,msgs,num,done))!=0)return r;
	return 0;
}

static uint32_t bcm2835_i2c_functionality(i2c_adapter*adapter){
	(void)adapter;
	return I2C_FUNC_I2C|I2C_FUNC_SMBUS_EMUL;
}

static const i2c_algorithm bcm2835_i2c_algo={
	.master_xfer=bcm2835_i2c_xfer,
	.functionality=bcm2835_i2c_functionality,
};

static int bcm2835_i2c_probe(device*dev){
	struct bcm2835_i2c_data*d;
	uint32_t rate=100000;
	int r;
	if(!dev||!dev->data||!dev->res)return EINVAL;
	d=dev->data;
	if(dev->res->next||dev->res->length<0x20)return ERANGE;
	d->base=(uint8_t*)(uintptr_t)dev->res->base;
	of_read_u32(&dev->of,"clock-frequency",&rate);
	d->bus_hz=rate;
	/* BSC is clocked by the DT-provided VPU clock.  Keep the fallback for
	 * old DTs without a clock property, but use the actual rate whenever it
	 * is available so divider calculations remain correct on BCM2711. */
	if(!d->clock){
		errno=0;
		d->clock=clk_get_optional(dev,NULL);
		if(errno)return errno;
		if(d->clock&&(r=clk_prepare_enable(d->clock))!=0){
			clk_put(d->clock);
			d->clock=NULL;
			return r;
		}
	}
	d->input_hz=d->clock?(uint32_t)clk_get_rate(d->clock):0;
	if(!d->input_hz)d->input_hz=250000000;
	bsc_divider(d);
	if((r=pinctrl_apply_default(dev))!=0&&r!=ENOENT)return r;
	memzero(&d->adapter,sizeof(d->adapter));
	strlcpy(d->adapter.name,dev->id,sizeof(d->adapter.name));
	d->adapter.nr=-1;
	d->adapter.algo=&bcm2835_i2c_algo;
	d->adapter.algo_data=d;
	d->adapter.dev=dev;
	d->adapter.of_node=&dev->of;
	d->adapter.retries=3;
	d->adapter.timeout_ms=1000;
	if((r=i2c_add_adapter(&d->adapter))!=0)return r;
	dev_info(dev,"Broadcom BSC I2C at 0x%"FMT_H64" (%u Hz)",
		dev->res->real,d->bus_hz);
	return 0;
}

static driver bcm2835_i2c_driver={
	.id="bcm2835-i2c",
	.name="Broadcom BCM2835/2711 BSC I2C",
	.type=DRIVER_I2C_BUS,
	.data_size=sizeof(struct bcm2835_i2c_data),
	.probe=bcm2835_i2c_probe,
	.of=(of_match[]){
		{"brcm,bcm2835-i2c",NULL},
		{"brcm,bcm2711-i2c",NULL},
		{NULL,NULL},
	},
	.features={.mmio=true,.translatable=true},
};

REGISTER_DRIVER(bcm2835_i2c_driver);
