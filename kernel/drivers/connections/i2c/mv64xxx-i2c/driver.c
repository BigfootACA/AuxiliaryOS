/* Marvell MV64xxx and Allwinner sun4i/sun6i I2C platform integration. */

#define TAG "mv64xxx-i2c"
#include"mv64xxx-i2c.h"
#include<errno.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/of.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/reset.h>
#include<kernel/connections/pinctrl.h>

static const mv64xxx_i2c_profile sun4i_profile={
	.address=0x00,
	.extended_address=0x04,
	.data=0x08,
	.control=0x0c,
	.status=0x10,
	.clock=0x14,
	.soft_reset=0x18,
	.clock_n_base_zero=true,
};

static const mv64xxx_i2c_profile sun6i_profile={
	.address=0x00,
	.extended_address=0x04,
	.data=0x08,
	.control=0x0c,
	.status=0x10,
	.clock=0x14,
	.soft_reset=0x18,
	.irq_clear_inverted=true,
	.clock_n_base_zero=true,
};

static const mv64xxx_i2c_profile mv64xxx_profile={
	.address=0x00,
	.extended_address=0x10,
	.data=0x04,
	.control=0x08,
	.status=0x0c,
	.clock=0x0c,
	.soft_reset=0x1c,
};

static const mv64xxx_i2c_profile mv78230_profile={
	.address=0x00,
	.extended_address=0x10,
	.data=0x04,
	.control=0x08,
	.status=0x0c,
	.clock=0x0c,
	.soft_reset=0x1c,
	.repeated_start_delay=true,
	.offload=true,
};

static const mv64xxx_i2c_profile mv78230_a0_profile={
	.address=0x00,
	.extended_address=0x10,
	.data=0x04,
	.control=0x08,
	.status=0x0c,
	.clock=0x0c,
	.soft_reset=0x1c,
	.repeated_start_delay=true,
};

static const of_match mv64xxx_i2c_of_match[]={
	{"allwinner,sun4i-a10-i2c",&sun4i_profile},
	{"allwinner,sun6i-a31-i2c",&sun6i_profile},
	{"marvell,mv64xxx-i2c",&mv64xxx_profile},
	{"marvell,mv78230-i2c",&mv78230_profile},
	{"marvell,mv78230-a0-i2c",&mv78230_a0_profile},
	{NULL,NULL},
};

static int mv64xxx_i2c_release(mv64xxx_i2c*d){
	int r;
	if(!d)return EINVAL;
	if(d->adapter.registered&&(r=i2c_del_adapter(&d->adapter))!=0)return r;
	if(d->hardware_initialized){
		mv64xxx_i2c_quiesce(d);
		d->hardware_initialized=false;
	}
	if(d->irq_claimed){
		if(d->irq_armed)irq_disable(d->irq);
		r=irq_unregister_handler(d->irq,mv64xxx_i2c_irq,d);
		if(r&&r!=ENOENT)return r;
		d->irq_claimed=false;
		d->irq_armed=false;
		d->irq=IRQ_SPURIOUS;
	}
	if(d->reset&&d->reset_deasserted){
		if((r=reset_control_assert(d->reset))!=0)return r;
		d->reset_deasserted=false;
	}
	if(d->reg_clock){
		if(d->reg_clock_enabled)clk_disable_unprepare(d->reg_clock);
		clk_put(d->reg_clock);
		d->reg_clock=NULL;
		d->reg_clock_enabled=false;
	}
	if(d->clock){
		if(d->clock_enabled)clk_disable_unprepare(d->clock);
		clk_put(d->clock);
		d->clock=NULL;
		d->clock_enabled=false;
	}
	if(d->reset){
		reset_control_put(d->reset);
		d->reset=NULL;
	}
	return 0;
}

static int mv64xxx_i2c_probe(device*dev){
	mv64xxx_i2c*d;
	uint32_t rate=100000;
	irq_type type;
	unsigned irq;
	int cleanup,r;
	if(!dev||!(d=dev->data)||!dev->of.match||!dev->of.match->data||!dev->res||dev->res->next)return ENODEV;
	if(d->adapter.registered||d->irq_claimed||d->clock||d->reg_clock||d->reset){
		if((r=mv64xxx_i2c_release(d))!=0)return r;
	}
	memzero(d,sizeof(*d));
	d->dev=dev;
	d->profile=dev->of.match->data;
	d->irq=IRQ_SPURIOUS;
	if(dev->res->length<(d->profile->offload?0xe4U:(uint64_t)d->profile->soft_reset+4U))return ERANGE;
	d->base=(uint8_t*)(uintptr_t)dev->res->base;
	if(of_read_u32(&dev->of,"clock-frequency",&rate))rate=100000;
	if(!rate)return EINVAL;
	d->bus_hz=rate;
	if(!(d->clock=clk_get(dev,NULL)))return errno?:EPROBE_DEFER;
	if((r=clk_prepare_enable(d->clock))!=0)goto fail;
	d->clock_enabled=true;
	errno=0;
	d->reg_clock=clk_get_optional(dev,"reg");
	if(errno){
		r=errno;
		goto fail;
	}
	if(d->reg_clock){
		if((r=clk_prepare_enable(d->reg_clock))!=0)goto fail;
		d->reg_clock_enabled=true;
	}
	d->input_hz=(uint32_t)clk_get_rate(d->clock);
	if(!d->input_hz){
		r=EINVAL;
		goto fail;
	}
	errno=0;
	d->reset=reset_control_get_optional(dev,NULL);
	if(errno){
		r=errno;
		goto fail;
	}
	if(d->reset){
		if((r=reset_control_reset(d->reset))!=0)goto fail;
		d->reset_deasserted=true;
	}
	d->repeated_start_delay=d->profile->repeated_start_delay&&d->bus_hz<=100000;
	if((r=mv64xxx_i2c_hw_init(d))!=0)goto fail;
	if((r=pinctrl_apply_default(dev))!=0&&r!=ENOENT)goto fail;
	spinlock_init(&d->state_lock);
	completion_init(&d->complete,"mv64xxx-i2c");
	if((r=of_irq_get(&dev->of,0,&irq,&type))!=0)goto fail;
	if((r=irq_register(irq,mv64xxx_i2c_irq,d,"mv64xxx-i2c"))!=0)goto fail;
	d->irq=irq;
	d->irq_type=type;
	d->irq_claimed=true;
	strlcpy(d->adapter.name,dev->id,sizeof(d->adapter.name));
	d->adapter.nr=-1;
	d->adapter.algo=&mv64xxx_i2c_algorithm;
	d->adapter.algo_data=d;
	d->adapter.dev=dev;
	d->adapter.of_node=&dev->of;
	d->adapter.retries=3;
	d->adapter.timeout_ms=1000;
	if((r=i2c_add_adapter(&d->adapter))!=0)goto fail;
	dev_info(dev,"MV64xxx I2C at 0x%"FMT_H64" (%u Hz%s)",dev->res->real,d->bus_hz,d->irq_claimed?", IRQ capable":"");
	return 0;
fail:
	cleanup=mv64xxx_i2c_release(d);
	return cleanup?:r;
}

static int mv64xxx_i2c_remove(device*dev){
	if(!dev||!dev->data)return EINVAL;
	return mv64xxx_i2c_release(dev->data);
}

static driver mv64xxx_i2c_driver={
	.id="mv64xxx-i2c",
	.name="Marvell MV64xxx and Allwinner I2C",
	.type=DRIVER_I2C_BUS,
	.data_size=sizeof(mv64xxx_i2c),
	.probe=mv64xxx_i2c_probe,
	.remove=mv64xxx_i2c_remove,
	.of=(of_match*)mv64xxx_i2c_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(mv64xxx_i2c_driver);
