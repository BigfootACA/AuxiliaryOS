/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Allwinner SD/MMC platform resources, lifecycle, and driver registration. */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/connections/gpio.h>
#include<kernel/power/regulator.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/dma.h>
#include<kernel/soc/reset.h>
#include<kernel/storage/mmc.h>
#include<platform.h>
#include "sunxi-mmc.h"

#define SDXC_GCTRL 0x00U
#define SDXC_TMOUT 0x08U
#define SDXC_IMASK 0x30U
#define SDXC_RINTR 0x38U
#define SDXC_FTRGL 0x40U
#define SDXC_IDST 0x88U
#define SDXC_IDIE 0x8cU
#define SDXC_INT_ENABLE BIT(4)
#define SUNXI_IDMA_DESC_COUNT 16U

static inline void mmc_write(sunxi_mmc*d,unsigned off,uint32_t value){
	mmio_write32(d->base+off,value);
}

static const sunxi_mmc_cfg sun4i_cfg={
	.idma_size_bits=13,
	.desc_shift=0,
	.phase_clocks=false,
};
static const sunxi_mmc_cfg sun5i_cfg={
	.idma_size_bits=16,
	.desc_shift=0,
	.phase_clocks=false,
};
static const sunxi_mmc_cfg sun7i_cfg={
	.idma_size_bits=16,
	.desc_shift=0,
	.phase_clocks=true,
};
static const sunxi_mmc_cfg sun8i_a83t_emmc_cfg={
	.idma_size_bits=16,
	.desc_shift=0,
	.phase_clocks=true,
};
static const sunxi_mmc_cfg sun9i_cfg={
	.idma_size_bits=16,
	.desc_shift=0,
	.phase_clocks=true,
};
static const sunxi_mmc_cfg sun20i_d1_cfg={
	.idma_size_bits=13,
	.desc_shift=2,
	.phase_clocks=false,
	.can_calibrate=true,
	.mask_data0=true,
	.new_timings=true,
};
static const sunxi_mmc_cfg sun50i_a64_cfg={
	.idma_size_bits=16,
	.desc_shift=0,
	.phase_clocks=false,
	.can_calibrate=true,
	.mask_data0=true,
	.new_timings=true,
};
static const sunxi_mmc_cfg sun50i_a64_emmc_cfg={
	.idma_size_bits=13,
	.desc_shift=0,
	.phase_clocks=false,
	.can_calibrate=true,
	.new_timings=true,
};
static const sunxi_mmc_cfg sun50i_h616_cfg={
	.idma_size_bits=16,
	.desc_shift=2,
	.phase_clocks=false,
	.can_calibrate=true,
	.mask_data0=true,
	.new_timings=true,
};
static const sunxi_mmc_cfg sun50i_a100_emmc_cfg={
	.idma_size_bits=13,
	.desc_shift=2,
	.phase_clocks=false,
	.can_calibrate=true,
	.new_timings=true,
};
static of_match sunxi_mmc_of_match[]={
	{"allwinner,sun4i-a10-mmc",&sun4i_cfg},
	{"allwinner,sun5i-a13-mmc",&sun5i_cfg},
	{"allwinner,sun7i-a20-mmc",&sun7i_cfg},
	{"allwinner,sun8i-a83t-emmc",&sun8i_a83t_emmc_cfg},
	{"allwinner,sun8i-h3-mmc",&sun7i_cfg},
	{"allwinner,sun9i-a80-mmc",&sun9i_cfg},
	{"allwinner,sun20i-d1-mmc",&sun20i_d1_cfg},
	{"allwinner,sun50i-a64-mmc",&sun50i_a64_cfg},
	{"allwinner,sun50i-a64-emmc",&sun50i_a64_emmc_cfg},
	{"allwinner,sun50i-a100-mmc",&sun20i_d1_cfg},
	{"allwinner,sun50i-a100-emmc",&sun50i_a100_emmc_cfg},
	{"allwinner,sun50i-h616-mmc",&sun50i_h616_cfg},
	{"allwinner,sun50i-h616-emmc",&sun50i_a100_emmc_cfg},
	{"allwinner,suniv-f1c100s-mmc",&sun7i_cfg},
	{NULL,NULL},
};

static bool sunxi_mmc_dt_bool(device*dev,const char*name){
	fdt tree=dev?of_node_get_fdt(&dev->of):NULL;
	int length;
	return tree&&fdt_getprop(tree,dev->of.node,name,&length)!=NULL;
}

static int sunxi_mmc_optional_regulator(
	device*dev,const char*name,regulator**out
){
	regulator*reg;
	errno=0,reg=regulator_get_optional(dev,name);
	if(!reg&&errno)return errno;
	*out=reg;
	return 0;
}

static int sunxi_mmc_optional_gpio(device*dev,const char*name,gpio_desc**out){
	gpio_desc*gpio;
	int r;
	errno=0,gpio=gpiod_get_optional(dev,name,0);
	if(!gpio){
		if(errno)return errno;
		*out=NULL;
		return 0;
	}
	if((r=gpiod_request(gpio,name))!=0){
		gpiod_put(gpio);
		return r;
	}
	if((r=gpiod_direction_input(gpio))!=0){
		gpiod_free(gpio);
		gpiod_put(gpio);
		return r;
	}
	*out=gpio;
	return 0;
}

static void sunxi_mmc_put_resources(sunxi_mmc*d){
	if(d->wp_gpio)gpiod_free(d->wp_gpio),gpiod_put(d->wp_gpio);
	if(d->cd_gpio)gpiod_free(d->cd_gpio),gpiod_put(d->cd_gpio);
	d->wp_gpio=NULL,d->cd_gpio=NULL;
	regulator_put(d->vqmmc);regulator_put(d->vmmc);
	d->vqmmc=NULL,d->vmmc=NULL;
	reset_control_put(d->reset);d->reset=NULL;
	clk_put(d->sample);clk_put(d->output);clk_put(d->mmc);clk_put(d->ahb);
	d->sample=NULL,d->output=NULL,d->mmc=NULL,d->ahb=NULL;
}

static int sunxi_mmc_unregister_irq(sunxi_mmc*d){
	int r;
	if(!d->irq_registered)return 0;
	if(d->irq_enabled){
		irq_disable(d->irq);
		d->irq_enabled=false;
	}
	r=irq_unregister_handler(d->irq,sunxi_mmc_irq,d);
	if(r&&r!=ENOENT)return r;
	d->irq_registered=false;
	return 0;
}

static int sunxi_mmc_probe(device*dev){
	sunxi_mmc*d;
	size_t desc_bytes=SUNXI_IDMA_DESC_COUNT*sizeof(*d->desc);
	size_t needed;
	uint32_t bus_width=4,max_frequency=52000000U;
	unsigned irq;
	irq_type type;
	int r;
	if(unlikely(!dev||!(d=dev->data)||!dev->res||dev->res->base>UINTPTR_MAX))RET(ENODEV);
	d->cfg=dev->of.match?(sunxi_mmc_cfg*)dev->of.match->data:NULL;
	if(!d->cfg)RET(ENODEV);
	if(d->cfg->idma_size_bits>=32||d->cfg->desc_shift>=32)RET(EINVAL);
	needed=d->cfg->can_calibrate?0x148U:0x100U;
	if(dev->res->length<needed||needed-1U>UINTPTR_MAX-dev->res->base)RET(ERANGE);
	if((r=of_irq_get(&dev->of,0,&irq,&type))!=0)return r;
	d->base=(uint8_t*)(uintptr_t)dev->res->base,d->irq=irq,d->irq_type=type;
	d->ahb=clk_get(dev,"ahb");
	d->mmc=clk_get(dev,"mmc");
	if(d->cfg->phase_clocks){
		d->output=clk_get(dev,"output");
		d->sample=clk_get(dev,"sample");
	}
	if(!d->ahb||!d->mmc||(d->cfg->phase_clocks&&(!d->output||!d->sample))){
		r=errno?:EPROBE_DEFER;
		goto fail_put_clocks;
	}
	errno=0,d->reset=reset_control_get_optional(dev,"ahb");
	if(!d->reset&&errno){
		r=errno;
		goto fail_put_clocks;
	}
	if(
		(r=sunxi_mmc_optional_regulator(dev,"vmmc",&d->vmmc))!=0||
		(r=sunxi_mmc_optional_regulator(dev,"vqmmc",&d->vqmmc))!=0||
		(r=sunxi_mmc_optional_gpio(dev,"cd",&d->cd_gpio))!=0||
		(r=sunxi_mmc_optional_gpio(dev,"wp",&d->wp_gpio))!=0
	)goto fail_put_clocks;
	d->non_removable=sunxi_mmc_dt_bool(dev,"non-removable");
	d->broken_cd=sunxi_mmc_dt_bool(dev,"broken-cd");
	d->disable_wp=sunxi_mmc_dt_bool(dev,"disable-wp");
	if(of_read_u32(&dev->of,"bus-width",&bus_width))bus_width=4;
	if(of_read_u32(&dev->of,"max-frequency",&max_frequency))max_frequency=52000000U;
	if((bus_width!=1&&bus_width!=4&&bus_width!=8)||!max_frequency){
		r=EINVAL;
		goto fail_put_clocks;
	}
	if(d->reset&&(r=reset_control_reset(d->reset))!=0)goto fail_put_clocks;
	if((r=clk_prepare_enable(d->ahb))!=0)goto fail_put_clocks;
	if((r=clk_prepare_enable(d->mmc))!=0)goto fail_ahb;
	if(d->output&&(r=clk_prepare_enable(d->output))!=0)goto fail_mmc;
	if(d->sample&&(r=clk_prepare_enable(d->sample))!=0)goto fail_output;
	d->clock_rate=clk_get_rate(d->mmc)?:24000000;
	spinlock_init(&d->lock);
	if((r=sunxi_mmc_reset(d))!=0)goto fail_sample;
	d->desc=dma_alloc_coherent(dev,desc_bytes,&d->desc_dma);
	if(!d->desc){
		r=ENOMEM;
		goto fail_sample;
	}
	if(
		d->desc_dma>UINT64_MAX-(desc_bytes-1U)||
		((d->desc_dma+desc_bytes-1U)>>d->cfg->desc_shift)>UINT32_MAX||
		(d->desc_dma&((UINT64_C(1)<<d->cfg->desc_shift)-1U))
	){
		r=EOVERFLOW;
		goto fail_desc;
	}
	d->host=(mmc_host){
		.name=dev->id,
		.dev=dev,
		.ops=&sunxi_mmc_ops,
		.f_min=400000,
		.f_max=max_frequency,
		.max_req_size=(1U<<d->cfg->idma_size_bits)*SUNXI_IDMA_DESC_COUNT,
		.max_blk_size=4096,
		.max_blk_count=8192,
		.bus_width=bus_width,
	};
	mmc_write(d,SDXC_TMOUT,UINT32_MAX);
	mmc_write(d,SDXC_FTRGL,0x20070008);
	mmc_write(d,SDXC_IMASK,0);
	mmc_write(d,SDXC_IDIE,0);
	mmc_write(d,SDXC_RINTR,UINT32_MAX);
	mmc_write(d,SDXC_IDST,UINT32_MAX);
	mmc_write(d,SDXC_GCTRL,SDXC_INT_ENABLE);
	if((r=irq_register(irq,sunxi_mmc_irq,d,"sunxi-mmc"))!=0)goto fail_desc;
	d->irq_registered=true;
	if((r=irq_set_type(irq,type))!=0)goto fail_irq;
	if((r=mmc_add_host(&d->host))!=0)goto fail_irq;
	irq_enable(irq);
	d->irq_enabled=true;
	dev_info(dev,"Allwinner SD/MMC host at 0x%"FMT_HN,(uintn_t)d->base);
	return 0;
fail_irq:
	{
		int cleanup=sunxi_mmc_unregister_irq(d);
		if(cleanup)return cleanup;
	}
fail_desc:
	mmc_write(d,SDXC_IMASK,0);
	mmc_write(d,SDXC_IDIE,0);
	{
		int cleanup=sunxi_mmc_reset(d);
		if(cleanup)return cleanup;
	}
	dma_free_coherent(
		dev,SUNXI_IDMA_DESC_COUNT*sizeof(*d->desc),d->desc,d->desc_dma
	);
	d->desc=NULL;
fail_sample:
	if(d->sample)clk_disable_unprepare(d->sample);
fail_output:
	if(d->output)clk_disable_unprepare(d->output);
fail_mmc:
	clk_disable_unprepare(d->mmc);
fail_ahb:
	clk_disable_unprepare(d->ahb);
fail_put_clocks:
	sunxi_mmc_disable_supplies(d);
	if(d->reset)(void)reset_control_assert(d->reset);
	sunxi_mmc_put_resources(d);
	return r;
}

static int sunxi_mmc_remove(device*dev){
	sunxi_mmc*d=dev?dev->data:NULL;
	int r;
	if(!d)return EINVAL;
	if(d->host.registered&&(r=mmc_remove_host(&d->host))!=0)return r;
	if((r=sunxi_mmc_unregister_irq(d))!=0)return r;
	mmc_write(d,SDXC_IMASK,0);
	mmc_write(d,SDXC_IDIE,0);
	if((r=sunxi_mmc_reset(d))!=0)return r;
	if(d->reset&&(r=reset_control_assert(d->reset))!=0)return r;
	if(d->desc){
		dma_free_coherent(
			dev,SUNXI_IDMA_DESC_COUNT*sizeof(*d->desc),d->desc,d->desc_dma
		);
	}
	d->desc=NULL;
	if(d->sample)clk_disable_unprepare(d->sample);
	if(d->output)clk_disable_unprepare(d->output);
	if(d->mmc)clk_disable_unprepare(d->mmc);
	if(d->ahb)clk_disable_unprepare(d->ahb);
	sunxi_mmc_disable_supplies(d);
	sunxi_mmc_put_resources(d);
	return 0;
}

static driver sunxi_mmc_driver={
	.id="sunxi-mmc",
	.name="Allwinner sunxi SD/MMC host",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(sunxi_mmc),
	.probe=sunxi_mmc_probe,
	.remove=sunxi_mmc_remove,
	.of=sunxi_mmc_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};
REGISTER_DRIVER(sunxi_mmc_driver);
