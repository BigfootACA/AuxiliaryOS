/* Broadcom BCM2835 auxiliary SPI controller (polling implementation). */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/log.h>
#include<kernel/mmio.h>
#include<kernel/pinctrl.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/driver/clock.h>
#include<kernel/spi.h>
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
#define AUX_TX_FULL BIT(10)
#define AUX_BUSY BIT(6)
#define AUX_TIMEOUT 1000000U

struct bcm2835aux_spi_data{
	uint8_t*base;
	uint32_t core_hz;
	clk*clock;
	spi_controller controller;
	uint32_t cntl0;
	uint32_t cntl1;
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

static int aux_setup(spi_device*spi){
	return spi&&spi->controller&&spi->controller->data?0:EINVAL;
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

static int aux_transfer_one(spi_controller*ctlr,spi_device*spi,spi_transfer*t){
	struct bcm2835aux_spi_data*d;
	const uint8_t*tx;
	uint8_t*rx;
	size_t tx_pos=0,rx_pos=0,pending=0;
	uint32_t speed,div,cntl;
	unsigned timeout=AUX_TIMEOUT;
	int r=0;
	if(!ctlr||!spi||!t||!(d=ctlr->data))return EINVAL;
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
	.setup=aux_setup,.set_cs=aux_set_cs,.transfer_one=aux_transfer_one,
};

static int aux_probe(device*dev){
	struct bcm2835aux_spi_data*d;
	uint32_t hz=250000000;
	uint64_t clock_hz;
	int r;
	if(!dev||!dev->data||!dev->res)return EINVAL;
	d=dev->data;
	if(dev->res->next||dev->res->length<0x34)return ERANGE;
	d->base=(uint8_t*)(uintptr_t)dev->res->base;
	of_read_u32(&dev->of,"core-clock-frequency",&hz);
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
	if((r=spi_register_controller(&d->controller))!=0)return r;
	dev_info(dev,"Broadcom AUX SPI at 0x%"FMT_H64" (%u Hz core)",dev->res->real,d->core_hz);
	return 0;
}

static driver aux_driver={
	.id="bcm2835-aux-spi",
	.name="Broadcom BCM2835 auxiliary SPI",
	.type=DRIVER_SPI_BUS,
	.data_size=sizeof(struct bcm2835aux_spi_data),
	.probe=aux_probe,
	.of=(of_match[]){
		{"brcm,bcm2835-aux-spi",NULL},
		{NULL,NULL},
	},
	.features={.mmio=true,.translatable=true},
};

REGISTER_DRIVER(aux_driver);
