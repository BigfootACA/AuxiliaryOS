/* Broadcom BCM2835/BCM2711 main SPI controller. */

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

#define SPI_CS       0x00
#define SPI_FIFO     0x04
#define SPI_CLK      0x08

#define SPI_CS_RXF   BIT(20)
#define SPI_CS_RXR   BIT(19)
#define SPI_CS_RXD   BIT(17)
#define SPI_CS_TXD   BIT(18)
#define SPI_CS_DONE  BIT(16)
#define SPI_CS_INTR  BIT(10)
#define SPI_CS_INTD  BIT(9)
#define SPI_CS_TA    BIT(7)
#define SPI_CS_CSPOL BIT(6)
#define SPI_CS_CLEAR_RX BIT(5)
#define SPI_CS_CLEAR_TX BIT(4)
#define SPI_CS_CPOL  BIT(3)
#define SPI_CS_CPHA  BIT(2)
#define SPI_CS_SEL_MASK 0x3
#define SPI_TIMEOUT 1000000U
#define SPI_FIFO_SIZE 64U
#define SPI_FIFO_SIZE_3_4 48U
#define SPI_IRQ_MIN_LEN SPI_FIFO_SIZE
#define SPI_POLLING_LIMIT_US 30U
#define SPI_CLOCKS_PER_BYTE 9U
#define SPI_IRQ_TIMEOUT_MS 1000U

struct bcm2835_spi_data{
	uint8_t*base;
	uint32_t core_hz;
	clk*clock;
	spi_controller controller;
	uint32_t cs;
	unsigned irq;
	irq_type irq_type;
	spinlock state_lock;
	completion done;
	const uint8_t*tx_buf;
	uint8_t*rx_buf;
	size_t tx_pos;
	size_t rx_pos;
	size_t transfer_len;
	bool irq_claimed;
	bool irq_armed;
	bool irq_active;
};

static inline uint32_t bcm_spi_read(struct bcm2835_spi_data*d,unsigned r){
	return mmio_read32(d->base+r);
}
static inline void spi_write_reg(struct bcm2835_spi_data*d,unsigned r,uint32_t v){
	mmio_write32(d->base+r,v);
}

static int spi_wait(struct bcm2835_spi_data*d,uint32_t mask,bool set){
	unsigned n=SPI_TIMEOUT;
	while(n--){
		bool v=!!(bcm_spi_read(d,SPI_CS)&mask);
		if(v==set)return 0;
		cpu_relax();
	}
	return ETIMEDOUT;
}

static void bcm2835_spi_reset(struct bcm2835_spi_data*d){
	uint32_t cs=bcm_spi_read(d,SPI_CS);
	cs&=~(SPI_CS_INTR|SPI_CS_INTD|SPI_CS_TA);
	/* DONE is documented read-only, but real hardware requires this write at
	 * the end of a transfer before the FIFOs are cleared. */
	cs|=SPI_CS_DONE|SPI_CS_CLEAR_RX|SPI_CS_CLEAR_TX;
	spi_write_reg(d,SPI_CS,cs);
}

static void bcm2835_spi_read_fifo_blind(
	struct bcm2835_spi_data*d,size_t count
){
	count=MIN(count,d->transfer_len-d->rx_pos);
	while(count--){
		uint8_t value=(uint8_t)bcm_spi_read(d,SPI_FIFO);
		if(d->rx_buf)d->rx_buf[d->rx_pos]=value;
		d->rx_pos++;
	}
}

static void bcm2835_spi_write_fifo_blind(
	struct bcm2835_spi_data*d,size_t count
){
	count=MIN(count,d->transfer_len-d->tx_pos);
	while(count--){
		spi_write_reg(d,SPI_FIFO,d->tx_buf?d->tx_buf[d->tx_pos]:0);
		d->tx_pos++;
	}
}

static void bcm2835_spi_read_fifo(struct bcm2835_spi_data*d){
	while(d->rx_pos<d->transfer_len&&(bcm_spi_read(d,SPI_CS)&SPI_CS_RXD))
		bcm2835_spi_read_fifo_blind(d,1);
}

static void bcm2835_spi_write_fifo(struct bcm2835_spi_data*d){
	while(d->tx_pos<d->transfer_len&&(bcm_spi_read(d,SPI_CS)&SPI_CS_TXD))
		bcm2835_spi_write_fifo_blind(d,1);
}

static bool bcm2835_spi_irq_handler(unsigned irq,void*arg){
	struct bcm2835_spi_data*d=arg;
	uint32_t cs;
	uintn_t flags;
	bool finished=false;
	bool pending;
	(void)irq;
	if(unlikely(!d||!d->base))return false;
	flags=spinlock_lock_irqsave(&d->state_lock);
	cs=bcm_spi_read(d,SPI_CS);
	/* The line can be shared: an enabled source is not, by itself, pending.
	 * RXR/RXF report FIFO thresholds, while DONE is only actionable when the
	 * corresponding interrupt source is enabled. */
	pending=(cs&SPI_CS_RXF)||(cs&SPI_CS_RXR)||((cs&SPI_CS_INTD)&&(cs&SPI_CS_DONE));
	if(!(cs&SPI_CS_INTR)||!pending||!__atomic_load_n(&d->irq_active,__ATOMIC_ACQUIRE)){
		spinlock_unlock_irqrestore(&d->state_lock,flags);
		return false;
	}
	if(cs&SPI_CS_RXF)bcm2835_spi_read_fifo_blind(d,SPI_FIFO_SIZE);
	else if(cs&SPI_CS_RXR)
		bcm2835_spi_read_fifo_blind(d,SPI_FIFO_SIZE_3_4);
	if(d->tx_pos<d->transfer_len&&(cs&SPI_CS_DONE))
		bcm2835_spi_write_fifo_blind(d,SPI_FIFO_SIZE);
	bcm2835_spi_read_fifo(d);
	bcm2835_spi_write_fifo(d);
	if(d->rx_pos==d->transfer_len){
		bcm2835_spi_reset(d);
		__atomic_store_n(&d->irq_active,false,__ATOMIC_RELEASE);
		finished=true;
	}
	spinlock_unlock_irqrestore(&d->state_lock,flags);
	if(finished)complete(&d->done);
	return true;
}

static bool bcm2835_spi_irq_start(struct bcm2835_spi_data*d){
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

static bool bcm2835_spi_use_irq(
	struct bcm2835_spi_data*d,size_t len,uint32_t speed
){
	size_t limit;
	if(unlikely(!sched_is_enabled()||!timer_is_initialized()||!irq_enabled()))return false;
	if(!bcm2835_spi_irq_start(d))return false;
	limit=speed/(SPI_CLOCKS_PER_BYTE*1000000U/SPI_POLLING_LIMIT_US);
	limit=MAX(limit,(size_t)SPI_IRQ_MIN_LEN);
	return len>=limit;
}

static uint32_t spi_clock_div(struct bcm2835_spi_data*d,uint32_t speed){
	uint32_t div;
	if(!speed)speed=1000000;
	if(!d->core_hz)d->core_hz=250000000;
	div=(d->core_hz+speed-1)/speed;
	if(div<2)div=2;
	if(div>0xffff)div=0xffff;
	return div&~1U;
}

static int bcm2835_spi_setup(spi_device*spi){
	if(spi&&spi->controller&&spi->controller->data)return 0;
	return EINVAL;
}

static void bcm2835_spi_set_cs(spi_device*spi,bool active){
	struct bcm2835_spi_data*d;
	uint32_t cs;
	if(!spi||!(d=spi->controller->data))return;
	cs=d->cs&~(SPI_CS_SEL_MASK|SPI_CS_CSPOL|SPI_CS_TA);
	cs|=spi->chip_select&SPI_CS_SEL_MASK;
	if(spi->mode&SPI_CS_HIGH)cs|=SPI_CS_CSPOL;
	if(active){
		cs|=SPI_CS_CLEAR_RX|SPI_CS_CLEAR_TX|SPI_CS_TA;
		spi_write_reg(d,SPI_CS,cs);
	}else{
		spi_write_reg(d,SPI_CS,cs|SPI_CS_CLEAR_RX|SPI_CS_CLEAR_TX);
	}
	d->cs=cs;
}

static int bcm2835_spi_transfer_irq(struct bcm2835_spi_data*d,spi_transfer*t,uint32_t cs){
	uintn_t flags;
	int r;
	completion_reinit(&d->done);
	flags=spinlock_lock_irqsave(&d->state_lock);
	d->tx_buf=t->tx_buf;
	d->rx_buf=t->rx_buf;
	d->tx_pos=0;
	d->rx_pos=0;
	d->transfer_len=t->len;
	__atomic_store_n(&d->irq_active,true,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&d->state_lock,flags);
	/* Prime an empty FIFO before enabling its empty interrupt. */
	spi_write_reg(d,SPI_CS,(cs&~(SPI_CS_INTR|SPI_CS_INTD))|SPI_CS_TA);
	bcm2835_spi_write_fifo_blind(d,SPI_FIFO_SIZE);
	bcm2835_spi_write_fifo(d);
	spi_write_reg(d,SPI_CS,cs|SPI_CS_INTR|SPI_CS_INTD|SPI_CS_TA);
	do{
		r=wait_for_completion_timeout(&d->done,SPI_IRQ_TIMEOUT_MS);
	}while(r==EINTR);
	if(unlikely(r!=0)){
		flags=spinlock_lock_irqsave(&d->state_lock);
		bcm2835_spi_reset(d);
		__atomic_store_n(&d->irq_active,false,__ATOMIC_RELEASE);
		spinlock_unlock_irqrestore(&d->state_lock,flags);
		return r;
	}
	return 0;
}

static int bcm2835_spi_transfer_one(spi_controller*ctlr,spi_device*spi,spi_transfer*t){
	struct bcm2835_spi_data*d;
	const uint8_t*tx;
	uint8_t*rx;
	size_t tx_pos=0,rx_pos=0;
	uint32_t cs,speed;
	unsigned timeout=SPI_TIMEOUT;
	int r=0;
	if(!ctlr||!spi||!t||!(d=ctlr->data))return EINVAL;
	if(!t->len)return 0;
	tx=t->tx_buf,rx=t->rx_buf;
	cs=d->cs&~(SPI_CS_CPOL|SPI_CS_CPHA);
	if(spi->mode&SPI_NO_CS)cs=(cs&~SPI_CS_SEL_MASK)|SPI_CS_SEL_MASK;
	if(spi->mode&SPI_CPOL)cs|=SPI_CS_CPOL;
	if(spi->mode&SPI_CPHA)cs|=SPI_CS_CPHA;
	speed=t->speed_hz?:spi->max_speed_hz;
	spi_write_reg(d,SPI_CLK,spi_clock_div(d,speed));
	if(bcm2835_spi_use_irq(d,t->len,speed))
		return bcm2835_spi_transfer_irq(d,t,cs);
	spi_write_reg(d,SPI_CS,cs|SPI_CS_CLEAR_RX|SPI_CS_CLEAR_TX|SPI_CS_DONE|SPI_CS_TA);
	while(rx_pos<t->len&&timeout--){
		uint32_t status=bcm_spi_read(d,SPI_CS);
		if(status&SPI_CS_RXD){
			uint8_t value=(uint8_t)bcm_spi_read(d,SPI_FIFO);
			if(rx)rx[rx_pos]=value;
			rx_pos++;
			continue;
		}
		if(tx_pos<t->len&&(status&SPI_CS_TXD)){
			spi_write_reg(d,SPI_FIFO,tx?tx[tx_pos]:0);
			tx_pos++;
			continue;
		}
		cpu_relax();
	}
	if(rx_pos<t->len)r=ETIMEDOUT;
	if(!r&&(r=spi_wait(d,SPI_CS_DONE,true))==0){
		while((bcm_spi_read(d,SPI_CS)&SPI_CS_RXD)&&rx_pos<t->len){
			uint8_t value=(uint8_t)bcm_spi_read(d,SPI_FIFO);
			if(rx)rx[rx_pos]=value;
			rx_pos++;
		}
	}
	return r;
}

static const spi_controller_ops bcm2835_spi_ops={
	.setup=bcm2835_spi_setup,
	.set_cs=bcm2835_spi_set_cs,
	.transfer_one=bcm2835_spi_transfer_one,
};

static int bcm2835_spi_probe(device*dev){
	struct bcm2835_spi_data*d;
	uint32_t hz=250000000;
	uint64_t clock_hz;
	unsigned irq;
	irq_type type;
	int r;
	if(!dev||!dev->data||!dev->res)return EINVAL;
	d=dev->data;
	if(dev->res->next||dev->res->length<0x18)return ERANGE;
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
	memzero(&d->controller,sizeof(d->controller));
	strlcpy(d->controller.name,dev->id,sizeof(d->controller.name));
	d->controller.bus_num=-1;
	d->controller.num_chipselect=3;
	d->controller.max_speed_hz=MAX(d->core_hz/2,1U);
	d->controller.min_speed_hz=MAX((d->core_hz+65535U)/65536U,1U);
	d->controller.mode_bits=SPI_CPOL|SPI_CPHA|SPI_CS_HIGH|SPI_NO_CS;
	d->controller.bits_per_word_mask=SPI_BPW_MASK(8);
	d->controller.ops=&bcm2835_spi_ops;
	d->controller.data=d;
	d->controller.dev=dev;
	d->controller.of_node=&dev->of;
	spinlock_init(&d->state_lock);
	completion_init(&d->done,"bcm2835-spi");
	d->irq=IRQ_SPURIOUS;
	if((r=of_irq_get(&dev->of,0,&irq,&type))!=0)return r;
	if((r=irq_register(
		irq,bcm2835_spi_irq_handler,d,"bcm2835-spi"
	))!=0)return r;
	d->irq=irq;
	d->irq_type=type;
	d->irq_claimed=true;
	spi_write_reg(d,SPI_CS,SPI_CS_CLEAR_RX|SPI_CS_CLEAR_TX);
	if((r=spi_register_controller(&d->controller))!=0){
		if(d->irq_claimed)irq_unregister_handler(
			d->irq,bcm2835_spi_irq_handler,d
		);
		return r;
	}
	dev_info(
		dev,
		"Broadcom BCM2835 SPI at 0x%"FMT_H64" (%u Hz core%s)",
		dev->res->real,
		d->core_hz,
		d->irq_claimed?", IRQ capable":""
	);
	return 0;
}

static of_match bcm2835_spi_of_match[]={{"brcm,bcm2835-spi",NULL},{NULL,NULL}};

static driver bcm2835_spi_driver={
	.id="bcm2835-spi",
	.name="Broadcom BCM2835/2711 SPI",
	.type=DRIVER_SPI_BUS,
	.data_size=sizeof(struct bcm2835_spi_data),
	.probe=bcm2835_spi_probe,
	.of=bcm2835_spi_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(bcm2835_spi_driver);
