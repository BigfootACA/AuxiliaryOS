/* Allwinner sun6i/sun8i SPI controller. */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<list.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/irq.h>
#include<kernel/spinlock.h>
#include<kernel/task.h>
#include<kernel/sync.h>
#include<kernel/timer.h>
#include<kernel/log.h>
#include<kernel/mmio.h>
#include<kernel/pinctrl.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/driver/clock.h>
#include<kernel/spi.h>
#include<platform.h>

#define SUN6I_GBL_CTL  0x04
#define SUN6I_TFR_CTL  0x08
#define SUN6I_INT_CTL  0x10
#define SUN6I_INT_STA  0x14
#define SUN6I_FIFO_CTL 0x18
#define SUN6I_FIFO_STA 0x1c
#define SUN6I_CLK_CTL  0x24
#define SUN6I_BURST_CNT 0x30
#define SUN6I_XMIT_CNT  0x34
#define SUN6I_TXDATA    0x200
#define SUN6I_RXDATA    0x300

#define SUN6I_GBL_BUS_ENABLE BIT(0)
#define SUN6I_GBL_MASTER BIT(1)
#define SUN6I_GBL_RST BIT(31)
#define SUN6I_TFR_CPHA BIT(0)
#define SUN6I_TFR_CPOL BIT(1)
#define SUN6I_TFR_CS_SHIFT 4
#define SUN6I_TFR_CS_MASK (3U<<SUN6I_TFR_CS_SHIFT)
#define SUN6I_TFR_CS_MANUAL BIT(6)
#define SUN6I_TFR_CS_LEVEL BIT(7)
#define SUN6I_TFR_DHB BIT(8)
#define SUN6I_TFR_FBS BIT(12)
#define SUN6I_TFR_XCH BIT(31)
#define SUN6I_INT_RF_RDY BIT(0)
#define SUN6I_INT_TF_ERQ BIT(4)
#define SUN6I_INT_RF_OVF BIT(8)
#define SUN6I_INT_TC BIT(12)
#define SUN6I_INT_MASK (SUN6I_INT_RF_RDY|SUN6I_INT_TF_ERQ|\
	SUN6I_INT_RF_OVF|SUN6I_INT_TC)
#define SUN6I_FIFO_RX_TRIG_MASK 0xffU
#define SUN6I_FIFO_TX_TRIG_MASK (0xffU<<16)
#define SUN6I_FIFO_TX_TRIG_SHIFT 16
#define SUN6I_FIFO_RX_RST BIT(15)
#define SUN6I_FIFO_TX_RST BIT(31)
#define SUN6I_CLK_CDR2_MASK 0xffU
#define SUN6I_CLK_DRS BIT(12)
#define SUN6I_FIFO_RX_COUNT(v) ((v)&0xffU)
#define SUN6I_FIFO_TX_COUNT(v) (((v)>>16)&0xffU)
#define SUN6I_SPI_FIFO_DEPTH 64
#define SUN6I_SPI_TIMEOUT 1000000U
#define SUN6I_IRQ_TIMEOUT_MS 1000U

struct sun6i_spi_data{
	uint8_t*base;
	uint32_t mod_hz;
	clk*bus_clock;
	clk*mod_clock;
	spi_controller controller;
	spinlock state_lock;
	uint32_t tfr_ctl;
	completion done;
	const uint8_t*tx;
	uint8_t*rx;
	size_t tx_remaining;
	size_t rx_remaining;
	int transfer_status;
	unsigned irq;
	irq_type irq_type;
	bool irq_claimed;
	bool irq_armed;
	bool active;
};

static inline uint32_t sun6i_read(struct sun6i_spi_data*d,unsigned reg){
	return mmio_read32(d->base+reg);
}
static inline void sun6i_write(struct sun6i_spi_data*d,unsigned reg,uint32_t v){
	mmio_write32(d->base+reg,v);
}

static void sun6i_fill_fifo(struct sun6i_spi_data*d){
	uint32_t count=sun6i_read(d,SUN6I_FIFO_STA);
	unsigned room=SUN6I_SPI_FIFO_DEPTH-SUN6I_FIFO_TX_COUNT(count);
	while(d->tx_remaining&&room--){
		sun6i_write(d,SUN6I_TXDATA,d->tx?*d->tx++:0);
		d->tx_remaining--;
	}
}

static void sun6i_drain_fifo(struct sun6i_spi_data*d){
	unsigned count=SUN6I_FIFO_RX_COUNT(sun6i_read(d,SUN6I_FIFO_STA));
	while(d->rx_remaining&&count--){
		uint8_t value=(uint8_t)sun6i_read(d,SUN6I_RXDATA);
		if(d->rx)*d->rx++=value;
		d->rx_remaining--;
	}
}

static void sun6i_disable_interrupt(struct sun6i_spi_data*d,uint32_t mask){
	uint32_t value=sun6i_read(d,SUN6I_INT_CTL);
	sun6i_write(d,SUN6I_INT_CTL,value&~mask);
}

static bool sun6i_irq_handler(unsigned irq,void*arg){
	struct sun6i_spi_data*d=arg;
	uint32_t status;
	uintn_t flags;
	bool wake=false;
	(void)irq;
	if(unlikely(!d||!d->base))return false;
	flags=spinlock_lock_irqsave(&d->state_lock);
	status=sun6i_read(d,SUN6I_INT_STA)&SUN6I_INT_MASK;
	if(!status){
		spinlock_unlock_irqrestore(&d->state_lock,flags);
		return false;
	}
	if(unlikely(!d->active)){
		sun6i_write(d,SUN6I_INT_CTL,0);
		sun6i_write(d,SUN6I_INT_STA,status);
		spinlock_unlock_irqrestore(&d->state_lock,flags);
		return true;
	}
	if(status&(SUN6I_INT_RF_RDY|SUN6I_INT_RF_OVF|SUN6I_INT_TC))
		sun6i_drain_fifo(d);
	if(status&SUN6I_INT_RF_OVF)d->transfer_status=EIO;
	if((status&SUN6I_INT_TF_ERQ)&&!(status&SUN6I_INT_TC)){
		sun6i_fill_fifo(d);
		if(!d->tx_remaining)sun6i_disable_interrupt(d,SUN6I_INT_TF_ERQ);
	}
	if(status&SUN6I_INT_TC){
		sun6i_write(d,SUN6I_INT_CTL,0);
		if(d->tx_remaining||d->rx_remaining)d->transfer_status=EIO;
		d->active=false;
		wake=true;
	}
	/* Threshold sources must be serviced before their pending bits are cleared. */
	sun6i_write(d,SUN6I_INT_STA,status);
	spinlock_unlock_irqrestore(&d->state_lock,flags);
	if(wake)complete(&d->done);
	return true;
}

static bool sun6i_irq_can_run(struct sun6i_spi_data*d){
	int r;
	if(unlikely(!d->irq_claimed||!irq_is_ready()||
		!sched_is_enabled()||!timer_is_initialized()||!irq_enabled()))return false;
	if(!d->irq_armed){
		if((r=irq_set_type(d->irq,d->irq_type))!=0)return false;
		irq_enable(d->irq);
		d->irq_armed=true;
	}
	return irq_enabled();
}

static void sun6i_set_cs(spi_device*spi,bool active){
	struct sun6i_spi_data*d;
	uint32_t v;
	if(!spi||!(d=spi->controller->data))return;
	v=d->tfr_ctl|SUN6I_TFR_CS_MANUAL;
	v=(v&~SUN6I_TFR_CS_MASK)|((spi->chip_select&3U)<<SUN6I_TFR_CS_SHIFT);
	if(active!=(!!(spi->mode&SPI_CS_HIGH)))v|=SUN6I_TFR_CS_LEVEL;
	else v&=~SUN6I_TFR_CS_LEVEL;
	d->tfr_ctl=v;
	sun6i_write(d,SUN6I_TFR_CTL,v);
}

static int sun6i_setup(spi_device*spi){
	return spi&&spi->max_speed_hz>=1000&&spi->max_speed_hz<=100000000?
		0:EINVAL;
}

static int sun6i_transfer_one(spi_controller*ctlr,spi_device*spi,spi_transfer*t){
	struct sun6i_spi_data*d;
	const uint8_t*tx;
	uint8_t*rx;
	size_t sent=0,received=0;
	uint32_t v,div;
	unsigned timeout=SUN6I_SPI_TIMEOUT;
	unsigned trigger=SUN6I_SPI_FIFO_DEPTH/4*3;
	int r=0;
	if(!ctlr||!spi||!t||!(d=ctlr->data)||t->len>0xffffff)return EINVAL;
	tx=t->tx_buf,rx=t->rx_buf;
	if(!t->len)return 0;
	if(!d->mod_hz)d->mod_hz=24000000;
	/* With DRS set the module clock is divided by 2 * (CDR2 + 1). */
	div=(d->mod_hz+2*(t->speed_hz?:spi->max_speed_hz)-1)/
		(2*(t->speed_hz?:spi->max_speed_hz));
	if(!div)div=1;
	if(div>256)div=256;
	sun6i_write(d,SUN6I_CLK_CTL,SUN6I_CLK_DRS|((div-1)&0xff));
	v=d->tfr_ctl&~(SUN6I_TFR_CPHA|SUN6I_TFR_CPOL|SUN6I_TFR_FBS|SUN6I_TFR_DHB);
	if(spi->mode&SPI_CPHA)v|=SUN6I_TFR_CPHA;
	if(spi->mode&SPI_CPOL)v|=SUN6I_TFR_CPOL;
	if(spi->mode&SPI_LSB_FIRST)v|=SUN6I_TFR_FBS;
	/* Keep RX enabled for TX-only messages.  Both PIO paths drain received
	 * bytes even when rx_buf is NULL; DHB would otherwise make the polling
	 * completion condition impossible and hide FIFO overflow from the ISR. */
	d->tfr_ctl=v|SUN6I_TFR_CS_MANUAL;
	sun6i_write(d,SUN6I_TFR_CTL,d->tfr_ctl);
	sun6i_write(d,SUN6I_INT_CTL,0);
	sun6i_write(d,SUN6I_INT_STA,UINT32_MAX);
	sun6i_write(d,SUN6I_FIFO_CTL,SUN6I_FIFO_RX_RST|SUN6I_FIFO_TX_RST);
	sun6i_write(d,SUN6I_FIFO_CTL,
		(trigger&SUN6I_FIFO_RX_TRIG_MASK)|
		((trigger<<SUN6I_FIFO_TX_TRIG_SHIFT)&SUN6I_FIFO_TX_TRIG_MASK));
	sun6i_write(d,SUN6I_BURST_CNT,t->len);
	sun6i_write(d,SUN6I_XMIT_CNT,t->len);
	if(sun6i_irq_can_run(d)){
		uint32_t interrupts=SUN6I_INT_RF_OVF|SUN6I_INT_TC;
		uintn_t flags;
		completion_reinit(&d->done);
		flags=spinlock_lock_irqsave(&d->state_lock);
		d->tx=tx,d->rx=rx;
		d->tx_remaining=t->len,d->rx_remaining=t->len;
		d->transfer_status=0;
		mem_barrier();
		d->active=true;
		sun6i_fill_fifo(d);
		spinlock_unlock_irqrestore(&d->state_lock,flags);
		if(d->tx_remaining)interrupts|=SUN6I_INT_TF_ERQ;
		if(d->rx_remaining>SUN6I_SPI_FIFO_DEPTH)interrupts|=SUN6I_INT_RF_RDY;
		sun6i_write(d,SUN6I_INT_CTL,interrupts);
		sun6i_write(d,SUN6I_TFR_CTL,d->tfr_ctl|SUN6I_TFR_XCH);
		do r=wait_for_completion_timeout(&d->done,SUN6I_IRQ_TIMEOUT_MS);while(r==EINTR);
		flags=spinlock_lock_irqsave(&d->state_lock);
		sun6i_write(d,SUN6I_INT_CTL,0);
		if(d->active)d->active=false;
		if(!r)r=d->transfer_status;
		d->tx=NULL,d->rx=NULL;
		d->tx_remaining=0,d->rx_remaining=0;
		sun6i_write(d,SUN6I_INT_STA,UINT32_MAX);
		spinlock_unlock_irqrestore(&d->state_lock,flags);
		return r;
	}
	/* Prime the FIFO before XCH.  Starting the exchange with an empty FIFO
	 * can make the first word underrun on real H3 silicon. */
	v=sun6i_read(d,SUN6I_FIFO_STA);
	while(sent<t->len&&SUN6I_FIFO_TX_COUNT(v)<SUN6I_SPI_FIFO_DEPTH){
		sun6i_write(d,SUN6I_TXDATA,tx?tx[sent]:0);
		sent++;
		v=sun6i_read(d,SUN6I_FIFO_STA);
	}
	sun6i_write(d,SUN6I_TFR_CTL,d->tfr_ctl|SUN6I_TFR_XCH);
	while(received<t->len&&timeout--){
		v=sun6i_read(d,SUN6I_FIFO_STA);
		while(sent<t->len&&SUN6I_FIFO_TX_COUNT(v)<SUN6I_SPI_FIFO_DEPTH){
			sun6i_write(d,SUN6I_TXDATA,tx?tx[sent]:0);
			sent++;
			v=sun6i_read(d,SUN6I_FIFO_STA);
		}
		while(received<t->len&&SUN6I_FIFO_RX_COUNT(v)){
			uint8_t value=(uint8_t)sun6i_read(d,SUN6I_RXDATA);
			if(rx)rx[received]=value;
			received++;
			v=sun6i_read(d,SUN6I_FIFO_STA);
		}
		cpu_relax();
	}
	if(received<t->len)r=ETIMEDOUT;
	sun6i_write(d,SUN6I_INT_STA,UINT32_MAX);
	return r;
}

static const spi_controller_ops sun6i_ops={
	.setup=sun6i_setup,.set_cs=sun6i_set_cs,.transfer_one=sun6i_transfer_one,
};

static int sun6i_probe(device*dev){
	struct sun6i_spi_data*d;
	irq_type type;
	unsigned irq;
	int r;
	if(!dev||!dev->data||!dev->res)return EINVAL;
	d=dev->data;
	if(dev->res->next||dev->res->length<0x400)return ERANGE;
	d->base=(uint8_t*)(uintptr_t)dev->res->base;
	if(!d->bus_clock){
		if(!(d->bus_clock=clk_get(dev,"ahb")))return errno?:EPROBE_DEFER;
		if((r=clk_prepare_enable(d->bus_clock))!=0){clk_put(d->bus_clock);d->bus_clock=NULL;return r;}
	}
	if(!d->mod_clock){
		if(!(d->mod_clock=clk_get(dev,"mod")))return errno?:EPROBE_DEFER;
		if((r=clk_prepare_enable(d->mod_clock))!=0){clk_put(d->mod_clock);d->mod_clock=NULL;return r;}
	}
	d->mod_hz=(uint32_t)clk_get_rate(d->mod_clock)?:24000000;
	if((r=pinctrl_apply_default(dev))!=0&&r!=ENOENT)return r;
	sun6i_write(d,SUN6I_GBL_CTL,SUN6I_GBL_RST);
	sun6i_write(d,SUN6I_GBL_CTL,SUN6I_GBL_BUS_ENABLE|SUN6I_GBL_MASTER);
	sun6i_write(d,SUN6I_INT_CTL,0);
	sun6i_write(d,SUN6I_INT_STA,UINT32_MAX);
	completion_init(&d->done,"sun6i-spi");
	d->irq=IRQ_SPURIOUS;
	if((r=of_irq_get(&dev->of,0,&irq,&type))!=0)return r;
	if((r=irq_register(irq,sun6i_irq_handler,d,"sun6i-spi"))!=0)return r;
	d->irq=irq,d->irq_type=type,d->irq_claimed=true;
	memzero(&d->controller,sizeof(d->controller));
	strlcpy(d->controller.name,dev->id,sizeof(d->controller.name));
	d->controller.bus_num=-1;
	d->controller.num_chipselect=4;
	d->controller.max_speed_hz=MAX(d->mod_hz/2,1U);
	d->controller.min_speed_hz=MAX((d->mod_hz+511U)/512U,1U);
	d->controller.mode_bits=SPI_CPHA|SPI_CPOL|SPI_CS_HIGH|SPI_LSB_FIRST;
	d->controller.bits_per_word_mask=SPI_BPW_MASK(8);
	d->controller.ops=&sun6i_ops;
	d->controller.data=d;
	d->controller.dev=dev;
	d->controller.of_node=&dev->of;
	spinlock_init(&d->state_lock);
	if((r=spi_register_controller(&d->controller))!=0){
		irq_unregister_handler(d->irq,sun6i_irq_handler,d);
		d->irq_claimed=false,d->irq=IRQ_SPURIOUS;
		return r;
	}
	dev_info(dev,"Allwinner sun6i SPI at 0x%"FMT_H64,dev->res->real);
	return 0;
}

static of_match sun6i_of_match[]={
	{"allwinner,sun6i-a31-spi",NULL},
	{"allwinner,sun8i-h3-spi",NULL},
	{NULL,NULL},
};

static driver sun6i_driver={
	.id="sun6i-spi",.name="Allwinner sun6i/sun8i SPI",
	.type=DRIVER_SPI_BUS,.data_size=sizeof(struct sun6i_spi_data),
	.probe=sun6i_probe,
	.of=sun6i_of_match,
	.features={.mmio=true,.translatable=true,.irq=true},
};

REGISTER_DRIVER(sun6i_driver);
