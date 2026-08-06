/* Broadcom BCM2835/BCM2711 main SPI controller (polling implementation). */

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

#define SPI_CS       0x00
#define SPI_FIFO     0x04
#define SPI_CLK      0x08

#define SPI_CS_RXF   BIT(20)
#define SPI_CS_RXD   BIT(17)
#define SPI_CS_TXD   BIT(18)
#define SPI_CS_DONE  BIT(16)
#define SPI_CS_TA    BIT(7)
#define SPI_CS_CSPOL BIT(6)
#define SPI_CS_CLEAR_RX BIT(5)
#define SPI_CS_CLEAR_TX BIT(4)
#define SPI_CS_CPOL  BIT(3)
#define SPI_CS_CPHA  BIT(2)
#define SPI_CS_SEL_MASK 0x3
#define SPI_TIMEOUT 1000000U

struct bcm2835_spi_data{
	uint8_t*base;
	uint32_t core_hz;
	clk*clock;
	spi_controller controller;
	uint32_t cs;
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
	return spi&&spi->controller&&spi->controller->data?0:EINVAL;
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

static int bcm2835_spi_transfer_one(spi_controller*ctlr,spi_device*spi,
	spi_transfer*t){
	struct bcm2835_spi_data*d;
	const uint8_t*tx;
	uint8_t*rx;
	size_t tx_pos=0,rx_pos=0;
	uint32_t cs;
	unsigned timeout=SPI_TIMEOUT;
	int r=0;
	if(!ctlr||!spi||!t||!(d=ctlr->data))return EINVAL;
	tx=t->tx_buf,rx=t->rx_buf;
	cs=d->cs&~(SPI_CS_CPOL|SPI_CS_CPHA);
	if(spi->mode&SPI_NO_CS)cs=(cs&~SPI_CS_SEL_MASK)|SPI_CS_SEL_MASK;
	if(spi->mode&SPI_CPOL)cs|=SPI_CS_CPOL;
	if(spi->mode&SPI_CPHA)cs|=SPI_CS_CPHA;
	spi_write_reg(d,SPI_CLK,spi_clock_div(d,t->speed_hz?:spi->max_speed_hz));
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
	int r;
	if(!dev||!dev->data||!dev->res)return EINVAL;
	d=dev->data;
	if(dev->res->next||dev->res->length<0x18)return ERANGE;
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
	spi_write_reg(d,SPI_CS,SPI_CS_CLEAR_RX|SPI_CS_CLEAR_TX);
	if((r=spi_register_controller(&d->controller))!=0)return r;
	dev_info(dev,"Broadcom BCM2835 SPI at 0x%"FMT_H64" (%u Hz core)",
		dev->res->real,d->core_hz);
	return 0;
}

static driver bcm2835_spi_driver={
	.id="bcm2835-spi",
	.name="Broadcom BCM2835/2711 SPI",
	.type=DRIVER_SPI_BUS,
	.data_size=sizeof(struct bcm2835_spi_data),
	.probe=bcm2835_spi_probe,
	.of=(of_match[]){{"brcm,bcm2835-spi",NULL},{NULL,NULL}},
	.features={.mmio=true,.translatable=true},
};

REGISTER_DRIVER(bcm2835_spi_driver);
