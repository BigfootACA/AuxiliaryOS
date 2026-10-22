/* Broadcom BCM2835 auxiliary SPI controller. */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<list.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/irq.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/time/timer.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/connections/spi.h>
#include<platform.h>

#define AUX_CNTL0 0x00
#define AUX_CNTL1 0x04
#define AUX_STAT  0x08
#define AUX_IO    0x20
#define AUX_TXHOLD 0x30
#define AUX_SPEED_MASK 0xfff00000U
#define AUX_SPEED_SHIFT 20
#define AUX_CS_MASK 0x000e0000U
#define AUX_ENABLE BIT(11)
#define AUX_IN_RISING BIT(10)
#define AUX_CLEARFIFO BIT(9)
#define AUX_OUT_RISING BIT(8)
#define AUX_CPOL BIT(7)
#define AUX_MSBF_OUT BIT(6)
#define AUX_VAR_WIDTH BIT(14)
#define AUX_MSBF_IN BIT(1)
#define AUX_CSHIGH_MASK 0x00000700U
#define AUX_CS0 BIT(17)
#define AUX_IRQ_TXEMPTY BIT(7)
#define AUX_IRQ_IDLE BIT(6)
#define AUX_TX_FULL BIT(10)
#define AUX_BUSY BIT(6)
#define AUX_TIMEOUT 1000000U
#define AUX_IRQ_MIN_LEN 12U
#define AUX_POLLING_LIMIT_US 30U
#define AUX_CLOCKS_PER_BYTE 9U
#define AUX_IRQ_TIMEOUT_MS 1000U

struct bcm2835aux_spi_data{
	uint8_t*base;
	uint32_t core_hz;
	clk*clock;
	spi_controller controller;
	uint32_t cntl0;
	uint32_t cntl1;
	uint32_t transfer_cntl1;
	unsigned irq;
	irq_type irq_type;
	spinlock state_lock;
	completion done;
	const uint8_t*tx_buf;
	uint8_t*rx_buf;
	size_t tx_pos;
	size_t rx_pos;
	size_t pending;
	size_t transfer_len;
	bool irq_claimed;
	bool irq_armed;
	bool irq_active;
};

static inline uint32_t aux_read(struct bcm2835aux_spi_data*d,unsigned r){
	return mmio_read32(d->base+r);
}
static inline void aux_write(struct bcm2835aux_spi_data*d,unsigned r,uint32_t v){
	mmio_write32(d->base+r,v);
}
static int aux_wait(struct bcm2835aux_spi_data*d,uint32_t mask,bool set){
	unsigned n=AUX_TIMEOUT;
	while(n--){
		bool v=!!(aux_read(d,AUX_STAT)&mask);
		if(v==set)return 0;
		cpu_relax();
	}
	return ETIMEDOUT;
}

static void aux_irq_read_fifo(struct bcm2835aux_spi_data*d){
	uint32_t stat=aux_read(d,AUX_STAT);
	while(d->rx_pos<d->transfer_len&&((stat>>16)&0xff)){
		uint32_t value;
		size_t count=MIN((size_t)3,d->transfer_len-d->rx_pos);
		count=MIN(count,d->pending);
		if(unlikely(!count))break;
		value=aux_read(d,AUX_IO);
		if(d->rx_buf){
			if(count>0)d->rx_buf[d->rx_pos]=(uint8_t)(value>>16);
			if(count>1)d->rx_buf[d->rx_pos+1]=(uint8_t)(value>>8);
			if(count>2)d->rx_buf[d->rx_pos+2]=(uint8_t)value;
		}
		d->rx_pos+=count;
		d->pending-=count;
		stat=aux_read(d,AUX_STAT);
	}
}

static void aux_irq_write_fifo(struct bcm2835aux_spi_data*d){
	while(d->tx_pos<d->transfer_len&&d->pending<12&&!(aux_read(d,AUX_STAT)&AUX_TX_FULL)){
		size_t count=MIN((size_t)3,d->transfer_len-d->tx_pos);
		uint32_t value=(uint32_t)(count*8U)<<24;
		for(size_t i=0;i<count;i++)
			value|=(uint32_t)(d->tx_buf?d->tx_buf[d->tx_pos+i]:0)
				<<(8*(2-i));
		d->tx_pos+=count;
		d->pending+=count;
		aux_write(d,d->tx_pos<d->transfer_len?AUX_TXHOLD:AUX_IO,value);
	}
}

static void aux_irq_service(struct bcm2835aux_spi_data*d){
	aux_irq_read_fifo(d);
	aux_irq_write_fifo(d);
}

static bool aux_irq_handler(unsigned irq,void*arg){
	struct bcm2835aux_spi_data*d=arg;
	uint32_t cntl1;
	uintn_t flags;
	bool finished=false;
	(void)irq;
	if(unlikely(!d||!d->base))return false;
	flags=spinlock_lock_irqsave(&d->state_lock);
	cntl1=aux_read(d,AUX_CNTL1);
	/* AUX interrupt lines are shared with the mini UART. */
	if(!(cntl1&(AUX_IRQ_TXEMPTY|AUX_IRQ_IDLE))||!__atomic_load_n(&d->irq_active,__ATOMIC_ACQUIRE)){
		spinlock_unlock_irqrestore(&d->state_lock,flags);
		return false;
	}
	aux_irq_service(d);
	if(d->tx_pos==d->transfer_len)
		aux_write(d,AUX_CNTL1,d->transfer_cntl1|AUX_IRQ_IDLE);
	if(d->rx_pos==d->transfer_len){
		aux_write(d,AUX_CNTL1,d->transfer_cntl1);
		__atomic_store_n(&d->irq_active,false,__ATOMIC_RELEASE);
		finished=true;
	}
	spinlock_unlock_irqrestore(&d->state_lock,flags);
	if(finished)complete(&d->done);
	return true;
}

static bool aux_irq_start(struct bcm2835aux_spi_data*d){
	int r;
	if(unlikely(!d->irq_claimed||!irq_is_ready()))return false;
	if(!d->irq_armed){
		r=irq_set_type(d->irq,d->irq_type);
		if(unlikely(r!=0))return false;
		irq_enable(d->irq);
		d->irq_armed=true;
	}
	return true;
}

static bool aux_use_irq(
	struct bcm2835aux_spi_data*d,size_t len,uint32_t speed
){
	size_t limit;
	if(unlikely(!sched_is_enabled()||!timer_is_initialized()||!irq_enabled()))return false;
	if(!aux_irq_start(d))return false;
	limit=speed/(AUX_CLOCKS_PER_BYTE*1000000U/AUX_POLLING_LIMIT_US);
	limit=MAX(limit,(size_t)AUX_IRQ_MIN_LEN);
	return len>=limit;
}

static int aux_setup(spi_device*spi){
	if(spi&&spi->controller&&spi->controller->data)return 0;
	return EINVAL;
}

static void aux_set_cs(spi_device*spi,bool active){
	struct bcm2835aux_spi_data*d;
	uint32_t bit;
	if(!spi||!(d=spi->controller->data))return;
	if(spi->chip_select>=1)return;
	bit=AUX_CS0;
	/* Native AUX CS lines are active low.  Keep all unused lines inactive
	 * and select only the requested line while the controller is enabled. */
	d->cntl0|=AUX_CS_MASK;
	d->cntl1&=~AUX_CSHIGH_MASK;
	if(spi->mode&SPI_CS_HIGH)d->cntl1|=BIT(8+spi->chip_select);
	if(active){
		d->cntl0&=~bit;
		d->cntl0|=AUX_ENABLE;
	}else{
		d->cntl0|=bit;
		d->cntl0&=~AUX_ENABLE;
	}
	aux_write(d,AUX_CNTL1,d->cntl1);
	aux_write(d,AUX_CNTL0,d->cntl0);
}

static int aux_transfer_irq(struct bcm2835aux_spi_data*d,spi_transfer*t,uint32_t cntl){
	uintn_t flags;
	int r;
	completion_reinit(&d->done);
	flags=spinlock_lock_irqsave(&d->state_lock);
	d->tx_buf=t->tx_buf;
	d->rx_buf=t->rx_buf;
	d->tx_pos=0;
	d->rx_pos=0;
	d->pending=0;
	d->transfer_len=t->len;
	d->transfer_cntl1=d->cntl1&~(AUX_IRQ_TXEMPTY|AUX_IRQ_IDLE);
	__atomic_store_n(&d->irq_active,true,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&d->state_lock,flags);
	/* Fill the FIFO before enabling the empty and idle sources. */
	aux_write(d,AUX_CNTL1,d->transfer_cntl1);
	aux_write(d,AUX_CNTL0,cntl|AUX_CLEARFIFO|AUX_ENABLE);
	aux_irq_write_fifo(d);
	aux_write(d,AUX_CNTL1,d->transfer_cntl1|AUX_IRQ_TXEMPTY|AUX_IRQ_IDLE);
	do{
		r=wait_for_completion_timeout(&d->done,AUX_IRQ_TIMEOUT_MS);
	}while(r==EINTR);
	if(unlikely(r!=0)){
		flags=spinlock_lock_irqsave(&d->state_lock);
		aux_write(d,AUX_CNTL1,d->transfer_cntl1);
		__atomic_store_n(&d->irq_active,false,__ATOMIC_RELEASE);
		aux_write(d,AUX_CNTL0,cntl|AUX_CLEARFIFO);
		spinlock_unlock_irqrestore(&d->state_lock,flags);
		return r;
	}
	r=aux_wait(d,AUX_BUSY,false);
	aux_write(d,AUX_CNTL0,cntl|AUX_CLEARFIFO);
	return r;
}

static int aux_transfer_one(spi_controller*ctlr,spi_device*spi,spi_transfer*t){
	struct bcm2835aux_spi_data*d;
	const uint8_t*tx;
	uint8_t*rx;
	size_t tx_pos=0,rx_pos=0,pending=0;
	uint32_t speed,div,cntl;
	unsigned timeout=AUX_TIMEOUT;
	int r=0;
	if(!ctlr||!spi||!t||!(d=ctlr->data))return EINVAL;
	if(!t->len)return 0;
	tx=t->tx_buf,rx=t->rx_buf;
	speed=t->speed_hz?:spi->max_speed_hz;
	div=(d->core_hz+2*speed-1)/(2*speed);
	if(!div)div=1;
	if(div>0x1000)div=0x1000;
	cntl=d->cntl0&~(AUX_SPEED_MASK|AUX_CPOL|AUX_IN_RISING|AUX_OUT_RISING);
	cntl|=(div-1)<<AUX_SPEED_SHIFT;
	if(spi->mode&SPI_CPOL)cntl|=AUX_CPOL;
	/* The auxiliary block only exposes CPOL; CPHA is not a supported
	 * hardware mode (matching the Linux driver's mode_bits).  For CPOL=0
	 * sample on the rising edge; for CPOL=1 drive on the rising edge. */
	if(spi->mode&SPI_CPOL)cntl|=AUX_OUT_RISING;
	else cntl|=AUX_IN_RISING;
	if(aux_use_irq(d,t->len,speed))return aux_transfer_irq(d,t,cntl);
	aux_write(d,AUX_CNTL1,d->cntl1);
	aux_write(d,AUX_CNTL0,cntl|AUX_CLEARFIFO|AUX_ENABLE);
	while(rx_pos<t->len&&timeout--){
		uint32_t stat=aux_read(d,AUX_STAT);
		if((stat>>16)&0xff){
			uint32_t value=aux_read(d,AUX_IO);
			unsigned count=MIN((size_t)3,MIN(pending,t->len-rx_pos));
			if(rx){
				if(count>0)rx[rx_pos]=(uint8_t)(value>>16);
				if(count>1)rx[rx_pos+1]=(uint8_t)(value>>8);
				if(count>2)rx[rx_pos+2]=(uint8_t)value;
			}
			rx_pos+=count,pending-=count;
			continue;
		}
		if(tx_pos<t->len&&pending<12&&!(stat&AUX_TX_FULL)){
			unsigned count=MIN((size_t)3,t->len-tx_pos);
			/* CNTL0_VAR_WIDTH encodes the transfer width in bits. */
			uint32_t value=(count*8U)<<24;
			for(unsigned i=0;i<count;i++)value|=(uint32_t)(tx?tx[tx_pos+i]:0)<<(8*(2-i));
			tx_pos+=count,pending+=count;
			aux_write(d,tx_pos<t->len?AUX_TXHOLD:AUX_IO,value);
			continue;
		}
		cpu_relax();
	}
	if(rx_pos<t->len)r=ETIMEDOUT;
	if(!r)r=aux_wait(d,AUX_BUSY,false);
	aux_write(d,AUX_CNTL0,d->cntl0|AUX_CLEARFIFO);
	return r;
}

static const spi_controller_ops aux_ops={
	.setup=aux_setup,
	.set_cs=aux_set_cs,
	.transfer_one=aux_transfer_one,
};

static int aux_probe(device*dev){
	struct bcm2835aux_spi_data*d;
	uint32_t hz=250000000;
	uint64_t clock_hz;
	unsigned irq;
	irq_type type;
	int r;
	if(!dev||!dev->data||!dev->res)return EINVAL;
	d=dev->data;
	if(dev->res->next||dev->res->length<0x34)return ERANGE;
	d->base=(uint8_t*)(uintptr_t)dev->res->base;
	if(of_read_u32(&dev->of,"core-clock-frequency",&hz))hz=250000000;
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
	if(d->clock){
		clock_hz=clk_get_rate(d->clock);
		if(clock_hz)hz=(uint32_t)clock_hz;
	}
	d->core_hz=hz;
	if((r=pinctrl_apply_default(dev))!=0&&r!=ENOENT)return r;
	d->cntl0=AUX_ENABLE|AUX_VAR_WIDTH|AUX_MSBF_OUT|AUX_CS_MASK;
	d->cntl1=AUX_MSBF_IN;
	aux_write(d,AUX_CNTL1,d->cntl1);
	aux_write(d,AUX_CNTL0,d->cntl0|AUX_CLEARFIFO);
	memzero(&d->controller,sizeof(d->controller));
	strlcpy(d->controller.name,dev->id,sizeof(d->controller.name));
	d->controller.bus_num=-1;
	/* The Linux driver only supports the legacy native CS0 binding.  Other
	 * chip-selects must be represented by GPIO descriptors, which this small
	 * SPI core does not yet expose. */
	d->controller.num_chipselect=1;
	d->controller.max_speed_hz=MAX(d->core_hz/2,1U);
	d->controller.min_speed_hz=MAX((d->core_hz+8191U)/8192U,1U);
	d->controller.mode_bits=SPI_CPOL|SPI_CS_HIGH|SPI_NO_CS;
	d->controller.bits_per_word_mask=SPI_BPW_MASK(8);
	d->controller.ops=&aux_ops;
	d->controller.data=d;
	d->controller.dev=dev;
	d->controller.of_node=&dev->of;
	spinlock_init(&d->state_lock);
	completion_init(&d->done,"bcm2835-aux-spi");
	d->irq=IRQ_SPURIOUS;
	if((r=of_irq_get(&dev->of,0,&irq,&type))!=0)return r;
	if((r=irq_register(irq,aux_irq_handler,d,"bcm2835-aux-spi"))!=0)return r;
	d->irq=irq;
	d->irq_type=type;
	d->irq_claimed=true;
	if((r=spi_register_controller(&d->controller))!=0){
		if(d->irq_claimed)irq_unregister_handler(
			d->irq,aux_irq_handler,d
		);
		return r;
	}
	dev_info(
		dev,
		"Broadcom AUX SPI at 0x%"FMT_H64" (%u Hz core%s)",
		dev->res->real,
		d->core_hz,
		d->irq_claimed?", IRQ capable":""
	);
	return 0;
}

static of_match bcm2835aux_of_match[]={
	{"brcm,bcm2835-aux-spi",NULL},
	{NULL,NULL},
};

static driver aux_driver={
	.id="bcm2835-aux-spi",
	.name="Broadcom BCM2835 auxiliary SPI",
	.type=DRIVER_SPI_BUS,
	.data_size=sizeof(struct bcm2835aux_spi_data),
	.probe=aux_probe,
	.of=bcm2835aux_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(aux_driver);
