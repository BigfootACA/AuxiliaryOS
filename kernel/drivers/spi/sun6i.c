/* Allwinner sun6i/sun8i SPI controller (polling master). */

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
#define SUN6I_FIFO_RX_RST BIT(15)
#define SUN6I_FIFO_TX_RST BIT(31)
#define SUN6I_CLK_CDR2_MASK 0xffU
#define SUN6I_CLK_DRS BIT(12)
#define SUN6I_FIFO_RX_COUNT(v) ((v)&0xffU)
#define SUN6I_FIFO_TX_COUNT(v) (((v)>>16)&0xffU)
#define SUN6I_SPI_FIFO_DEPTH 64
#define SUN6I_SPI_TIMEOUT 1000000U

struct sun6i_spi_data{
	uint8_t*base;
	uint32_t mod_hz;
	clk*bus_clock;
	clk*mod_clock;
	spi_controller controller;
	uint32_t tfr_ctl;
};

static inline uint32_t sun6i_read(struct sun6i_spi_data*d,unsigned reg){
	return mmio_read32(d->base+reg);
}
static inline void sun6i_write(struct sun6i_spi_data*d,unsigned reg,uint32_t v){
	mmio_write32(d->base+reg,v);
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
	int r=0;
	if(!ctlr||!spi||!t||!(d=ctlr->data)||t->len>0xffffff)return EINVAL;
	tx=t->tx_buf,rx=t->rx_buf;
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
	/* Keep RX enabled for TX-only messages.  The polling loop uses received
	 * bytes as its completion signal and drains them even when rx_buf is NULL;
	 * DHB would discard those bytes and make TX-only transfers time out. */
	d->tfr_ctl=v|SUN6I_TFR_CS_MANUAL;
	sun6i_write(d,SUN6I_TFR_CTL,d->tfr_ctl);
	sun6i_write(d,SUN6I_FIFO_CTL,SUN6I_FIFO_RX_RST|SUN6I_FIFO_TX_RST);
	sun6i_write(d,SUN6I_BURST_CNT,t->len);
	sun6i_write(d,SUN6I_XMIT_CNT,t->len);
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
	if((r=spi_register_controller(&d->controller))!=0)return r;
	dev_info(dev,"Allwinner sun6i SPI at 0x%"FMT_H64,dev->res->real);
	return 0;
}

static driver sun6i_driver={
	.id="sun6i-spi",.name="Allwinner sun6i/sun8i SPI",
	.type=DRIVER_SPI_BUS,.data_size=sizeof(struct sun6i_spi_data),
	.probe=sun6i_probe,
	.of=(of_match[]){
		{"allwinner,sun6i-a31-spi",NULL},
		{"allwinner,sun8i-h3-spi",NULL},
		{NULL,NULL},
	},
	.features={.mmio=true,.translatable=true},
};

REGISTER_DRIVER(sun6i_driver);
