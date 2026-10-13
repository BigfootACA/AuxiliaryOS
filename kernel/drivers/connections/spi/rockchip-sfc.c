/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Rockchip serial flash controller, adapted from Linux spi-rockchip-sfc.
 */

#define TAG "rockchip-sfc"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/kernel.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/connections/spi.h>
#include<platform.h>

#define SFC_CTRL                       0x000U
#define SFC_CTRL_PHASE_SEL_NEGATIVE    BIT(1)
#define SFC_CTRL_CMD_BITS_SHIFT        8
#define SFC_CTRL_ADDR_BITS_SHIFT       10
#define SFC_CTRL_DATA_BITS_SHIFT       12
#define SFC_IMR                        0x004U
#define SFC_ICLR                       0x008U
#define SFC_RCVR                       0x010U
#define SFC_RCVR_RESET                 BIT(0)
#define SFC_ABIT                       0x018U
#define SFC_FSR                        0x020U
#define SFC_FSR_TXLV_MASK              (0x1fU<<8)
#define SFC_FSR_TXLV_SHIFT             8
#define SFC_FSR_RXLV_MASK              (0x1fU<<16)
#define SFC_FSR_RXLV_SHIFT             16
#define SFC_SR                         0x024U
#define SFC_SR_BUSY                     BIT(0)
#define SFC_RISR                       0x028U
#define SFC_RISR_BUS_ERR               BIT(5)
#define SFC_RISR_NSPI_ERR              BIT(6)
#define SFC_VER                        0x02cU
#define SFC_VER_4                      4U
#define SFC_VER_8                      8U
#define SFC_LEN_CTRL                   0x088U
#define SFC_LEN_CTRL_TRB_SEL           BIT(0)
#define SFC_LEN_EXT                    0x08cU
#define SFC_CMD                        0x100U
#define SFC_CMD_DUMMY_SHIFT            8
#define SFC_CMD_DIR_SHIFT              12
#define SFC_CMD_DIR_WRITE              BIT(SFC_CMD_DIR_SHIFT)
#define SFC_CMD_ADDR_SHIFT             14
#define SFC_CMD_ADDR_24BITS            (1U<<SFC_CMD_ADDR_SHIFT)
#define SFC_CMD_ADDR_32BITS            (2U<<SFC_CMD_ADDR_SHIFT)
#define SFC_CMD_ADDR_XBITS             (3U<<SFC_CMD_ADDR_SHIFT)
#define SFC_CMD_TRAN_BYTES_SHIFT       16
#define SFC_CMD_CS_SHIFT               30
#define SFC_ADDR                       0x104U
#define SFC_DATA                       0x108U
#define SFC_CS_STRIDE                  0x200U

#define SFC_MAX_CHIPSELECT             2U
#define SFC_MAX_IOSIZE_V3              (512U*31U)
#define SFC_MAX_SPEED                  150000000U
#define SFC_FIFO_TIMEOUT_US            1000U
#define SFC_IDLE_TIMEOUT_US            100000U
#define SFC_RESET_TIMEOUT_US           1000000U

typedef struct rk_sfc{
	device*dev;
	uint8_t*base;
	clk*clock;
	clk*hclock;
	spi_controller controller;
	uint32_t speed[SFC_MAX_CHIPSELECT];
	uint32_t max_iosize;
	uint16_t version;
	bool clock_enabled;
	bool hclock_enabled;
}rk_sfc;

static inline uint32_t sfc_read(rk_sfc*sfc,unsigned reg){
	return mmio_read32(sfc->base+reg);
}

static inline void sfc_write(rk_sfc*sfc,unsigned reg,uint32_t value){
	mmio_write32(sfc->base+reg,value);
}

static bool sfc_poll_expired(uint64_t start,uint64_t frequency,uint64_t timeout_ticks,unsigned*spins){
	if(frequency)return timer_read_tick()-start>=timeout_ticks;
	if(!*spins)return true;
	(*spins)--;
	return false;
}

static int sfc_wait_clear(rk_sfc*sfc,unsigned reg,uint32_t mask,unsigned timeout_us){
	uint64_t frequency=timer_read_freq(),start=timer_read_tick();
	uint64_t ticks=frequency?
		MAX((frequency*timeout_us+999999U)/1000000U,1U):0;
	unsigned spins=MAX(timeout_us*32U,1024U);
	while(sfc_read(sfc,reg)&mask){
		if(sfc_poll_expired(start,frequency,ticks,&spins))return ETIMEDOUT;
		cpu_relax();
	}
	return 0;
}

static int sfc_wait_level(rk_sfc*sfc,uint32_t mask,unsigned shift){
	uint64_t frequency=timer_read_freq(),start=timer_read_tick();
	uint64_t ticks=frequency?
		MAX((frequency*SFC_FIFO_TIMEOUT_US+999999U)/1000000U,1U):0;
	unsigned spins=SFC_FIFO_TIMEOUT_US*32U;
	for(;;){
		uint32_t status=sfc_read(sfc,SFC_FSR);
		if(status&mask)return (int)((status&mask)>>shift);
		if(sfc_poll_expired(start,frequency,ticks,&spins))return -ETIMEDOUT;
		cpu_relax();
	}
}

static int sfc_reset(rk_sfc*sfc){
	int r;
	sfc_write(sfc,SFC_RCVR,SFC_RCVR_RESET);
	r=sfc_wait_clear(sfc,SFC_RCVR,SFC_RCVR_RESET,SFC_RESET_TIMEOUT_US);
	sfc_write(sfc,SFC_ICLR,UINT32_MAX);
	return r;
}

static void sfc_init(rk_sfc*sfc){
	sfc_write(sfc,SFC_CTRL,0);
	sfc_write(sfc,SFC_ICLR,UINT32_MAX);
	sfc_write(sfc,SFC_IMR,UINT32_MAX);
	if(sfc->version>=SFC_VER_4)
		sfc_write(sfc,SFC_LEN_CTRL,SFC_LEN_CTRL_TRB_SEL);
}

static int sfc_write_fifo(rk_sfc*sfc,const uint8_t*buffer,size_t length){
	while(length){
		int level=sfc_wait_level(sfc,SFC_FSR_TXLV_MASK,SFC_FSR_TXLV_SHIFT);
		size_t words,bytes;
		if(level<0)return -level;
		words=MIN((size_t)level,(length+3U)/4U);
		bytes=MIN(length,words*4U);
		while(bytes){
			uint32_t value=0;
			size_t chunk=MIN(bytes,sizeof(value));
			memcpy(&value,buffer,chunk);
			sfc_write(sfc,SFC_DATA,value);
			buffer+=chunk,length-=chunk,bytes-=chunk;
		}
	}
	return 0;
}

static int sfc_read_fifo(rk_sfc*sfc,uint8_t*buffer,size_t length){
	while(length){
		int level=sfc_wait_level(sfc,SFC_FSR_RXLV_MASK,SFC_FSR_RXLV_SHIFT);
		size_t words,bytes;
		if(level<0)return -level;
		words=MIN((size_t)level,(length+3U)/4U);
		bytes=MIN(length,words*4U);
		while(bytes){
			uint32_t value=sfc_read(sfc,SFC_DATA);
			size_t chunk=MIN(bytes,sizeof(value));
			memcpy(buffer,&value,chunk);
			buffer+=chunk,length-=chunk,bytes-=chunk;
		}
	}
	return 0;
}

static bool sfc_buswidth(uint8_t width){
	return width==SPI_NBITS_SINGLE||width==SPI_NBITS_DUAL||
		width==SPI_NBITS_QUAD;
}

static bool sfc_supports_mem_op(spi_controller*controller,spi_device*spi,const spi_mem_op*op){
	rk_sfc*sfc=controller?controller->data:NULL;
	unsigned dummy_cycles;
	(void)spi;
	if(
		!sfc||!op||!sfc_buswidth(op->cmd.buswidth)||(op->addr.nbytes&&(!sfc_buswidth(op->addr.buswidth)||op->addr.nbytes>4))||
		(op->dummy.nbytes&&!sfc_buswidth(op->dummy.buswidth))||(op->data.nbytes&&!sfc_buswidth(op->data.buswidth))||
		op->data.nbytes>sfc->max_iosize)return false;
	if(op->dummy.nbytes&&!op->addr.nbytes)return op->dummy.nbytes<=4;
	dummy_cycles=op->dummy.nbytes*8U/(op->dummy.buswidth?:1U);
	return dummy_cycles<=15U;
}

static int sfc_adjust_mem_op_size(spi_controller*controller,spi_device*spi,spi_mem_op*op){
	rk_sfc*sfc=controller?controller->data:NULL;
	(void)spi;
	if(unlikely(!sfc||!op))return EINVAL;
	op->data.nbytes=MIN(op->data.nbytes,(size_t)sfc->max_iosize);
	return 0;
}

static int sfc_set_speed(rk_sfc*sfc,spi_device*spi,uint32_t requested){
	uint64_t clock_rate;
	int r;
	if(!requested)requested=spi->max_speed_hz;
	if(sfc->speed[spi->chip_select]==requested)return 0;
	clock_rate=sfc->version>=SFC_VER_8?(uint64_t)requested*2U:requested;
	if((r=clk_set_rate(sfc->clock,clock_rate))!=0)return r;
	sfc->speed[spi->chip_select]=requested;
	return 0;
}

static int sfc_setup_transfer(rk_sfc*sfc,spi_device*spi,const spi_mem_op*op){
	uint32_t control=SFC_CTRL_PHASE_SEL_NEGATIVE;
	uint32_t command=op->cmd.opcode;
	uint32_t cs=spi->chip_select;
	unsigned dummy_cycles=0;
	control|=((uint32_t)(op->cmd.buswidth>>1))<<SFC_CTRL_CMD_BITS_SHIFT;
	if(op->addr.nbytes){
		if(op->addr.nbytes==4)command|=SFC_CMD_ADDR_32BITS;
		else if(op->addr.nbytes==3)command|=SFC_CMD_ADDR_24BITS;
		else{
			command|=SFC_CMD_ADDR_XBITS;
			sfc_write(sfc,cs*SFC_CS_STRIDE+SFC_ABIT,op->addr.nbytes*8U-1U);
		}
		control|=((uint32_t)(op->addr.buswidth>>1))<<SFC_CTRL_ADDR_BITS_SHIFT;
	}
	if(op->dummy.nbytes){
		dummy_cycles=op->dummy.nbytes*8U/op->dummy.buswidth;
		command|=dummy_cycles<<SFC_CMD_DUMMY_SHIFT;
	}
	if(sfc->version>=SFC_VER_4)sfc_write(sfc,SFC_LEN_EXT,(uint32_t)op->data.nbytes);
	else command|=(uint32_t)op->data.nbytes<<SFC_CMD_TRAN_BYTES_SHIFT;
	if(op->data.nbytes){
		if(op->data.dir==SPI_MEM_DATA_OUT)command|=SFC_CMD_DIR_WRITE;
		control|=((uint32_t)(op->data.buswidth>>1))<<SFC_CTRL_DATA_BITS_SHIFT;
	}else if(op->addr.nbytes)command|=SFC_CMD_DIR_WRITE;
	command|=cs<<SFC_CMD_CS_SHIFT;
	sfc_write(sfc,cs*SFC_CS_STRIDE+SFC_CTRL,control);
	sfc_write(sfc,SFC_ICLR,UINT32_MAX);
	sfc_write(sfc,SFC_CMD,command);
	if(op->addr.nbytes)sfc_write(sfc,SFC_ADDR,(uint32_t)op->addr.val);
	return 0;
}

static int sfc_exec_mem_op(spi_controller*controller,spi_device*spi,const spi_mem_op*original){
	rk_sfc*sfc=controller?controller->data:NULL;
	spi_mem_op op;
	uint32_t raw;
	int r;
	if(unlikely(!sfc||!spi||!original))return EINVAL;
	op=*original;
	if(op.dummy.nbytes&&!op.addr.nbytes){
		op.addr.nbytes=op.dummy.nbytes;
		op.addr.buswidth=op.dummy.buswidth;
		op.addr.val=UINT64_MAX;
		op.dummy.nbytes=0;
		op.dummy.buswidth=0;
	}
	if(unlikely(!sfc_supports_mem_op(controller,spi,&op)))return ENOTSUP;
	if((r=sfc_set_speed(sfc,spi,op.max_freq))!=0)return r;
	if((r=sfc_wait_clear(sfc,SFC_SR,SFC_SR_BUSY,SFC_IDLE_TIMEOUT_US))!=0){
		if((r=sfc_reset(sfc))!=0)return r;
		sfc_init(sfc);
	}
	sfc_setup_transfer(sfc,spi,&op);
	if(op.data.dir==SPI_MEM_DATA_OUT)
		r=sfc_write_fifo(sfc,op.data.buf.out,op.data.nbytes);
	else if(op.data.dir==SPI_MEM_DATA_IN)
		r=sfc_read_fifo(sfc,op.data.buf.in,op.data.nbytes);
	else r=0;
	if(!r)r=sfc_wait_clear(sfc,SFC_SR,SFC_SR_BUSY,SFC_IDLE_TIMEOUT_US);
	raw=sfc_read(sfc,SFC_RISR);
	sfc_write(sfc,SFC_ICLR,raw);
	if(!r&&(raw&(SFC_RISR_BUS_ERR|SFC_RISR_NSPI_ERR)))r=EIO;
	if(r){
		(void)sfc_reset(sfc);
		sfc_init(sfc);
	}
	return r;
}

static const spi_controller_ops sfc_ops={
	.supports_mem_op=sfc_supports_mem_op,
	.adjust_mem_op_size=sfc_adjust_mem_op_size,
	.exec_mem_op=sfc_exec_mem_op,
};

static void sfc_release(rk_sfc*sfc){
	if(!sfc)return;
	if(sfc->controller.registered)(void)spi_unregister_controller(&sfc->controller);
	if(sfc->clock){
		if(sfc->clock_enabled)clk_disable_unprepare(sfc->clock);
		clk_put(sfc->clock);
	}
	if(sfc->hclock){
		if(sfc->hclock_enabled)clk_disable_unprepare(sfc->hclock);
		clk_put(sfc->hclock);
	}
	sfc->clock=sfc->hclock=NULL;
	sfc->clock_enabled=sfc->hclock_enabled=false;
}

static int sfc_probe(device*dev){
	rk_sfc*sfc;
	int r;
	if(unlikely(!dev||!(sfc=dev->data)||!dev->res||dev->res->next||dev->res->length<SFC_DATA+sizeof(uint32_t)))return ENODEV;
	memzero(sfc,sizeof(*sfc));
	sfc->dev=dev,sfc->base=(uint8_t*)(uintptr_t)dev->res->base;
	if(!(sfc->hclock=clk_get(dev,"hclk_sfc"))){
		if(errno)return errno;
		return EPROBE_DEFER;
	}
	if((r=clk_prepare_enable(sfc->hclock))!=0)goto fail;
	sfc->hclock_enabled=true;
	if(!(sfc->clock=clk_get(dev,"clk_sfc"))){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if((r=clk_prepare_enable(sfc->clock))!=0)goto fail;
	sfc->clock_enabled=true;
	if((r=pinctrl_apply_default(dev))!=0&&r!=ENOENT)goto fail;
	sfc->version=(uint16_t)(sfc_read(sfc,SFC_VER)&UINT16_MAX);
	sfc->max_iosize=SFC_MAX_IOSIZE_V3;
	sfc_init(sfc);
	memzero(&sfc->controller,sizeof(sfc->controller));
	strlcpy(sfc->controller.name,dev->id,sizeof(sfc->controller.name));
	sfc->controller.bus_num=-1;
	sfc->controller.num_chipselect=SFC_MAX_CHIPSELECT;
	sfc->controller.min_speed_hz=1;
	sfc->controller.max_speed_hz=SFC_MAX_SPEED;
	sfc->controller.mode_bits=SPI_TX_DUAL|SPI_RX_DUAL|SPI_TX_QUAD|SPI_RX_QUAD;
	sfc->controller.bits_per_word_mask=SPI_BPW_MASK(8);
	sfc->controller.ops=&sfc_ops;
	sfc->controller.data=sfc;
	sfc->controller.dev=dev;
	sfc->controller.of_node=&dev->of;
	if((r=spi_register_controller(&sfc->controller))!=0)goto fail;
	dev_info(
		dev,
		"Rockchip SFC v%u at 0x%"FMT_H64" (%u-byte max operation)",
		sfc->version,
		dev->res->real,
		sfc->max_iosize
	);
	return 0;
fail:
	sfc_release(sfc);
	return r;
}

static of_match sfc_matches[]={
	{"rockchip,sfc",NULL},
	{NULL,NULL},
};

static driver sfc_driver={
	.id="rockchip-sfc",
	.name="Rockchip serial flash controller",
	.type=DRIVER_SPI_BUS,
	.data_size=sizeof(rk_sfc),
	.probe=sfc_probe,
	.of=sfc_matches,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(sfc_driver);
