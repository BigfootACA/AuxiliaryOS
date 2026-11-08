/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Allwinner consumer IR receiver, based on Linux sunxi-cir.c.
 *
 * Raw samples are exported as MSC_SCAN values. Bit 30 marks a pulse and the
 * low 30 bits contain its duration in microseconds; SYN_REPORT terminates a
 * received packet and SYN_DROPPED reports FIFO overflow.
 */

#define TAG "sunxi-cir"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/reset.h>
#include<kernel/core/irq.h>
#include<kernel/interaction/input/input.h>
#include"rc-core.h"

#define CIR_CTL 0x00U
#define CIR_RXCTL 0x10U
#define CIR_RXFIFO 0x20U
#define CIR_RXINT 0x2cU
#define CIR_RXSTA 0x30U
#define CIR_CFG 0x34U

#define CIR_CTL_GLOBAL BIT(0)
#define CIR_CTL_RX BIT(1)
#define CIR_CTL_MODE (BIT(4)|BIT(5))
#define CIR_RXCTL_INVERT BIT(2)
#define CIR_IRQ_OVERFLOW BIT(0)
#define CIR_IRQ_PACKET_END BIT(1)
#define CIR_IRQ_AVAILABLE BIT(4)
#define CIR_IRQ_LEVEL(v) ((uint32_t)(v)<<8)
#define CIR_STATUS_COUNT(v,mask) (((v)>>8)&(mask))
#define CIR_STATUS_CLEAR UINT32_C(0xff)
#define CIR_BASE_CLOCK 8000000U
#define CIR_NOISE_THRESHOLD 1U
#define CIR_DEFAULT_TIMEOUT_US 20000U
#define CIR_RAW_PULSE BIT(30)

typedef struct sunxi_cir_variant{
	unsigned fifo_size;
	bool has_reset;
	const char*name;
}sunxi_cir_variant;

typedef struct sunxi_cir{
	device*dev;
	const sunxi_cir_variant*variant;
	uint8_t*base;
	clk*apb;
	clk*clock;
	reset_control*reset;
	input_dev input;
	rc_dev rc;
	unsigned irq;
	uint32_t sample_us;
	uint32_t timeout_us;
	bool irq_registered;
	bool input_registered;
	bool apb_enabled;
	bool clock_enabled;
	bool reset_deasserted;
	bool hardware_enabled;
}sunxi_cir;

static unsigned sunxi_cir_timeout_threshold(
	uint64_t clock,
	unsigned timeout_us
){
	uint64_t samples_per_second=clock/(128U*64U),value;
	if(!samples_per_second)return 0;
	value=((uint64_t)timeout_us*samples_per_second+999999U)/1000000U;
	if(value)value--;
	return (unsigned)MIN(value,UINT64_C(255));
}

static bool sunxi_cir_irq(unsigned irq,void*arg){
	sunxi_cir*cir=arg;
	uint32_t status,count,mask;
	bool handled;
	(void)irq;
	if(unlikely(!cir))return false;
	status=mmio_read32(cir->base+CIR_RXSTA);
	handled=!!(status&(CIR_IRQ_OVERFLOW|CIR_IRQ_PACKET_END|
		CIR_IRQ_AVAILABLE));
	if(!handled)return false;
	mmio_write32(cir->base+CIR_RXSTA,status|CIR_STATUS_CLEAR);
	if(status&(CIR_IRQ_AVAILABLE|CIR_IRQ_PACKET_END)){
		mask=cir->variant->fifo_size*2U-1U;
		count=MIN(CIR_STATUS_COUNT(status,mask),cir->variant->fifo_size);
		for(unsigned i=0;i<count;i++){
			uint8_t sample=mmio_read8(cir->base+CIR_RXFIFO);
			uint32_t duration=((uint32_t)(sample&0x7fU)+1U)*
				cir->sample_us;
			input_report_msc(
				&cir->input,
				MSC_SCAN,
				(int)(duration|((sample&0x80U)?CIR_RAW_PULSE:0))
			);
			(void)rc_rx_pulse(&cir->rc,duration,
				!!(sample&0x80U));
		}
	}
	if(status&CIR_IRQ_OVERFLOW)
		input_event(&cir->input,EV_SYN,SYN_DROPPED,0);
	if(status&(CIR_IRQ_PACKET_END|CIR_IRQ_OVERFLOW)){
		input_sync(&cir->input);
		rc_rx_timeout(&cir->rc);
	}
	return true;
}

static int sunxi_cir_hw_enable(sunxi_cir*cir){
	uint64_t rate;
	unsigned threshold;
	int r;
	if(cir->variant->has_reset){
		if((r=reset_control_deassert(cir->reset))!=0)return r;
		cir->reset_deasserted=true;
	}
	if((r=clk_prepare_enable(cir->apb))!=0)goto fail;
	cir->apb_enabled=true;
	if((r=clk_prepare_enable(cir->clock))!=0)goto fail;
	cir->clock_enabled=true;
	rate=clk_get_rate(cir->clock);
	if(!rate){
		r=errno?:EIO;
		goto fail;
	}
	cir->sample_us=(uint32_t)MAX(
		UINT64_C(1),
		(UINT64_C(64000000)+rate-1U)/rate
	);
	threshold=sunxi_cir_timeout_threshold(rate,cir->timeout_us);
	mmio_write32(cir->base+CIR_CTL,CIR_CTL_MODE);
	mmio_write32(
		cir->base+CIR_CFG,
		((CIR_NOISE_THRESHOLD<<2)&0xfcU)|((threshold&0xffU)<<8)
	);
	mmio_write32(cir->base+CIR_RXCTL,CIR_RXCTL_INVERT);
	mmio_write32(cir->base+CIR_RXSTA,CIR_STATUS_CLEAR);
	mmio_write32(
		cir->base+CIR_RXINT,
		CIR_IRQ_OVERFLOW|CIR_IRQ_PACKET_END|CIR_IRQ_AVAILABLE|
		CIR_IRQ_LEVEL(cir->variant->fifo_size/2U-1U)
	);
	mmio_write32(
		cir->base+CIR_CTL,
		CIR_CTL_MODE|CIR_CTL_GLOBAL|CIR_CTL_RX
	);
	cir->hardware_enabled=true;
	return 0;
fail:
	if(cir->clock_enabled){
		clk_disable_unprepare(cir->clock);
		cir->clock_enabled=false;
	}
	if(cir->apb_enabled){
		clk_disable_unprepare(cir->apb);
		cir->apb_enabled=false;
	}
	if(cir->reset_deasserted){
		reset_control_assert(cir->reset);
		cir->reset_deasserted=false;
	}
	return r;
}

static int sunxi_cir_cleanup(sunxi_cir*cir){
	int r;
	if(!cir)return 0;
	if(cir->irq_registered){
		irq_disable(cir->irq);
		r=irq_unregister_handler(cir->irq,sunxi_cir_irq,cir);
		if(r&&r!=ENOENT)return r;
		cir->irq_registered=false;
	}
	if(cir->hardware_enabled){
		mmio_write32(cir->base+CIR_RXINT,0);
		mmio_write32(cir->base+CIR_CTL,0);
		cir->hardware_enabled=false;
	}
	if(cir->rc.published){
		if((r=rc_unregister_device(&cir->rc))!=0)return r;
	}
	if(cir->input_registered){
		if((r=input_unregister_device(&cir->input))!=0)return r;
		cir->input_registered=false;
	}
	if(cir->clock_enabled){
		clk_disable_unprepare(cir->clock);
		cir->clock_enabled=false;
	}
	if(cir->apb_enabled){
		clk_disable_unprepare(cir->apb);
		cir->apb_enabled=false;
	}
	if(cir->reset_deasserted){
		reset_control_assert(cir->reset);
		cir->reset_deasserted=false;
	}
	reset_control_put(cir->reset);
	cir->reset=NULL;
	clk_put(cir->clock);
	cir->clock=NULL;
	clk_put(cir->apb);
	cir->apb=NULL;
	return 0;
}

static int sunxi_cir_probe(device*dev){
	sunxi_cir*cir;
	irq_type type;
	uint32_t base_clock=CIR_BASE_CLOCK;
	int cleanup,r;
	if(unlikely(!dev||!(cir=dev->data)||!dev->of.match))RET(ENODEV);
	cir->variant=dev->of.match->data;
	if(unlikely(!cir->variant||!dev->res||dev->res->length<0x38))RET(ENODEV);
	cir->dev=dev;
	cir->base=(uint8_t*)(uintptr_t)dev->res->base;
	cir->timeout_us=CIR_DEFAULT_TIMEOUT_US;
	if(of_read_u32(&dev->of,"clock-frequency",&base_clock)!=0)
		base_clock=CIR_BASE_CLOCK;
	if(!base_clock)return EINVAL;
	if(!(cir->apb=clk_get(dev,"apb"))||!(cir->clock=clk_get(dev,"ir"))){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if(cir->variant->has_reset&&!(cir->reset=reset_control_get(dev,NULL))){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if((r=clk_set_rate(cir->clock,base_clock))!=0)goto fail;
	memzero(&cir->rc,sizeof(cir->rc));
	cir->rc.dev=dev;
	cir->rc.device_name="sunxi-ir";
	cir->rc.driver_name="sunxi-cir";
	cir->rc.priv=cir;
	cir->rc.protocols=RC_PROTOCOL_MASK(RC_PROTO_NEC);
	cir->rc.can_receive=true;
	if((r=rc_register_device(&cir->rc))!=0)goto fail;
	memzero(&cir->input,sizeof(cir->input));
	cir->input.name="sunxi-ir";
	cir->input.phys="sunxi-ir/input0";
	cir->input.dev=dev;
	cir->input.driver_data=cir;
	cir->input.id.bustype=BUS_HOST;
	cir->input.kind=INPUT_DEVICE_REMOTE_CONTROL;
	if((r=input_set_capability(&cir->input,EV_MSC,MSC_SCAN))!=0)goto fail;
	if((r=of_irq_get(&dev->of,0,&cir->irq,&type))!=0)goto fail;
	if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(cir->irq,type))!=0)goto fail;
	if((r=irq_register(cir->irq,sunxi_cir_irq,cir,"sunxi-ir"))!=0)goto fail;
	cir->irq_registered=true;
	if((r=input_register_device(&cir->input))!=0)goto fail;
	cir->input_registered=true;
	if((r=sunxi_cir_hw_enable(cir))!=0)goto fail;
	irq_enable(cir->irq);
	dev_info(
		dev,
		"%s raw receiver, %u-byte FIFO, %u us samples",
		cir->variant->name,
		cir->variant->fifo_size,
		cir->sample_us
	);
	return 0;
fail:
	cleanup=sunxi_cir_cleanup(cir);
	return cleanup?:r;
}

static int sunxi_cir_remove(device*dev){
	return sunxi_cir_cleanup(dev?dev->data:NULL);
}

static const sunxi_cir_variant cir_a10={
	.fifo_size=16,
	.has_reset=false,
	.name="A10 CIR",
};
static const sunxi_cir_variant cir_a13={
	.fifo_size=64,
	.has_reset=false,
	.name="A13 CIR",
};
static const sunxi_cir_variant cir_a31={
	.fifo_size=64,
	.has_reset=true,
	.name="A31/H3/H616 CIR",
};

static of_match sunxi_cir_matches[]={
	{"allwinner,sun4i-a10-ir",&cir_a10},
	{"allwinner,sun5i-a13-ir",&cir_a13},
	{"allwinner,sun6i-a31-ir",&cir_a31},
	{"allwinner,suniv-f1c100s-ir",&cir_a31},
	{"allwinner,sun8i-a83t-ir",&cir_a31},
	{"allwinner,sun8i-r40-ir",&cir_a31},
	{"allwinner,sun50i-a64-ir",&cir_a31},
	{"allwinner,sun50i-h6-ir",&cir_a31},
	{"allwinner,sun50i-h616-ir",&cir_a31},
	{NULL,NULL},
};

static driver sunxi_cir_driver={
	.id="sunxi-cir",
	.name="Allwinner CIR receiver",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(sunxi_cir),
	.probe=sunxi_cir_probe,
	.remove=sunxi_cir_remove,
	.of=sunxi_cir_matches,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(sunxi_cir_driver);
