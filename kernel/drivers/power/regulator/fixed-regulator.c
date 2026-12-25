/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Fixed voltage regulator provider
 */

#ifdef ACPI_DT_HOST
#include<kernel/firmware/acpi-dt.h>
#else
#include<assert.h>
#include<defines.h>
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
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/driver.h>
#include<kernel/connections/gpio.h>
#include<kernel/core/kernel.h>
#include<kernel/task/task.h>
#include<kernel/power/regulator.h>
#include<kernel/power/power_domain.h>
#include<kernel/soc/clock.h>

typedef enum fixed_regulator_type{
	FIXED_REGULATOR_GPIO,
	FIXED_REGULATOR_CLOCK,
	FIXED_REGULATOR_DOMAIN,
}fixed_regulator_type;

struct fixed_regulator_data{
	regulator_desc desc;
	regulator_dev*rdev;
	gpio_desc*enable_gpio;
	clk*enable_clock;
	power_domain_handle*enable_domain;
	char*name;
	char*supply_name;
	uint32_t startup_delay_us;
	uint32_t off_on_delay_us;
	uint32_t performance_state;
	fixed_regulator_type type;
	bool enabled;
	bool gpio_requested;
};

static int fixed_enable(regulator_dev*rdev){
	struct fixed_regulator_data*data=regulator_get_drvdata(rdev);
	int r;
	if(unlikely(!data))return EINVAL;
	switch(data->type){
		case FIXED_REGULATOR_GPIO:
			if(data->enable_gpio&&(r=gpiod_set_value(data->enable_gpio,true))!=0)return r;
		break;
		case FIXED_REGULATOR_CLOCK:
			if(!data->enable_clock)return ENODEV;
			if((r=clk_prepare_enable(data->enable_clock))!=0)return r;
		break;
		case FIXED_REGULATOR_DOMAIN:
			if(!data->enable_domain)return ENODEV;
			if((r=power_domain_set_performance_state(data->enable_domain,data->performance_state))!=0)return r;
		break;
		default:return EINVAL;
	}
	data->enabled=true;
	if(data->startup_delay_us)usleep(data->startup_delay_us);
	return 0;
}

static int fixed_disable(regulator_dev*rdev){
	struct fixed_regulator_data*data=regulator_get_drvdata(rdev);
	int r;
	if(unlikely(!data))return EINVAL;
	switch(data->type){
		case FIXED_REGULATOR_GPIO:
			if(data->enable_gpio&&(r=gpiod_set_value(data->enable_gpio,false))!=0)return r;
		break;
		case FIXED_REGULATOR_CLOCK:
			if(!data->enable_clock)return ENODEV;
			clk_disable_unprepare(data->enable_clock);
		break;
		case FIXED_REGULATOR_DOMAIN:
			if(!data->enable_domain)return ENODEV;
			if((r=power_domain_set_performance_state(data->enable_domain,0))!=0)return r;
		break;
		default:return EINVAL;
	}
	data->enabled=false;
	if(data->off_on_delay_us)usleep(data->off_on_delay_us);
	return 0;
}

static int fixed_is_enabled(regulator_dev*rdev){
	struct fixed_regulator_data*data=regulator_get_drvdata(rdev);
	int r;
	if(!data)return -EINVAL;
	/* Both answer 0, 1 or an errno. */
	if(data->type==FIXED_REGULATOR_GPIO&&data->enable_gpio){
		r=gpiod_get_value(data->enable_gpio);
		if(r>1)return -r;
		data->enabled=!!r;
	}else if(data->type==FIXED_REGULATOR_CLOCK&&data->enable_clock){
		r=clk_is_enabled(data->enable_clock);
		if(r>1)return -r;
		data->enabled=!!r;
	}
	return data->enabled?1:0;
}

static int fixed_list_voltage(regulator_dev*rdev,unsigned selector){
	const regulator_desc*desc=regulator_get_desc(rdev);
	if(unlikely(!desc||selector))return -EINVAL;
	return desc->fixed_uV>INT_MAX?-ERANGE:(int)desc->fixed_uV;
}

static const regulator_ops fixed_ops={
	.enable=fixed_enable,
	.disable=fixed_disable,
	.is_enabled=fixed_is_enabled,
	.list_voltage=fixed_list_voltage,
};

static void fixed_release(struct fixed_regulator_data*data){
	if(!data)return;
	if(data->gpio_requested)gpiod_free(data->enable_gpio);
	if(data->enable_gpio)gpiod_put(data->enable_gpio);
	data->enable_gpio=NULL,data->gpio_requested=false;
	if(data->enable_clock)clk_put(data->enable_clock);
	data->enable_clock=NULL;
	if(data->enable_domain)power_domain_put(data->enable_domain);
	data->enable_domain=NULL;
	free(data->supply_name),data->supply_name=NULL;
	free(data->name),data->name=NULL;
}

static int fixed_probe(device*dev){
	struct fixed_regulator_data*data;
	regulator_config config;
	uint32_t min=0,max=0;
	unsigned gpio_flags=0;
	bool initially_enabled;
	of_phandle_args opp;
	int min_ret,max_ret,r;
	if(unlikely(!dev||!(data=dev->data)))return EINVAL;
	data->type=dev->of.match&&dev->of.match->data?
		*(const fixed_regulator_type*)dev->of.match->data:
		FIXED_REGULATOR_GPIO;
	data->name=of_read_string(&dev->of,"regulator-name",NULL);
	if(!data->name)data->name=strdup(dev->id);
	if(unlikely(!data->name))return ENOMEM;
	min_ret=of_read_u32(&dev->of,"regulator-min-microvolt",&min);
	max_ret=of_read_u32(&dev->of,"regulator-max-microvolt",&max);
	if(min_ret<0&&max_ret>=0)min=max;
	else if(min_ret>=0&&max_ret<0)max=min;
	if(min!=max){
		r=EINVAL;
		goto fail;
	}
	data->supply_name=of_read_string(&dev->of,"regulator-supply-name",NULL);
	if(!data->supply_name&&of_count_u32(&dev->of,"vin-supply")>=0){
		data->supply_name=strdup("vin");
		if(!data->supply_name){
			r=ENOMEM;
			goto fail;
		}
	}
	initially_enabled=of_count_u8(&dev->of,"regulator-boot-on")>=0||
		of_count_u8(&dev->of,"regulator-always-on")>=0;
	switch(data->type){
		case FIXED_REGULATOR_GPIO:
			if(of_count_u8(&dev->of,"enable-active-high")<0)
				gpio_flags|=GPIO_ACTIVE_LOW;
			if(of_count_u8(&dev->of,"gpio-open-drain")>=0)
				gpio_flags|=GPIO_OPEN_DRAIN;
			errno=0,data->enable_gpio=gpiod_get_optional(dev,NULL,gpio_flags);
			if(!data->enable_gpio&&errno!=ENODEV){
				r=errno?:EIO;
				goto fail;
			}
			if(data->enable_gpio){
				if((r=gpiod_request_shared(data->enable_gpio,"regulator-fixed"))!=0)goto fail;
				data->gpio_requested=true;
				if((r=gpiod_direction_output(data->enable_gpio,initially_enabled))!=0)goto fail;
			}
		break;
		case FIXED_REGULATOR_CLOCK:
			errno=0,data->enable_clock=clk_get(dev,NULL);
			if(!data->enable_clock){
				r=errno?:EPROBE_DEFER;
				goto fail;
			}
		break;
		case FIXED_REGULATOR_DOMAIN:
			errno=0,data->enable_domain=power_domain_get_index(dev,0);
			if(!data->enable_domain){
				r=errno?:EPROBE_DEFER;
				goto fail;
			}
			if((r=of_parse_phandle_with_fixed_args(&dev->of,"required-opps",0,0,&opp))!=0)goto fail;
			if((r=of_read_u32(&opp.node,"opp-level",&data->performance_state))!=0)goto fail;
		break;
		default:
			r=EINVAL;
			goto fail;
	}
	data->enabled=data->type==FIXED_REGULATOR_GPIO&&initially_enabled;
	(void)of_read_u32(&dev->of,"regulator-enable-ramp-delay",&data->startup_delay_us);
	if(!data->startup_delay_us)
		(void)of_read_u32(&dev->of,"startup-delay-us",&data->startup_delay_us);
	(void)of_read_u32(&dev->of,"off-on-delay-us",&data->off_on_delay_us);
	data->desc=(regulator_desc){
		.name=data->name,
		.supply_name=data->supply_name,
		.ops=&fixed_ops,
		.n_voltages=min_ret<0&&max_ret<0?0:1,
		.fixed_uV=min,
	};
	memzero(&config,sizeof(config));
	config.dev=dev;
	config.of_node=&dev->of;
	config.driver_data=data;
	if(unlikely(!(data->rdev=regulator_register(&data->desc,&config)))){
		r=errno?:EIO;
		goto fail;
	}
	return 0;
fail:
	fixed_release(data);
	return r;
}

static int fixed_remove(device*dev){
	struct fixed_regulator_data*data=dev?dev->data:NULL;
	int r;
	if(!data)return 0;
	if(data->rdev&&(r=regulator_unregister(data->rdev))!=0)return r;
	data->rdev=NULL;
	fixed_release(data);
	return 0;
}

static const fixed_regulator_type fixed_gpio=FIXED_REGULATOR_GPIO;
static const fixed_regulator_type fixed_clock=FIXED_REGULATOR_CLOCK;
static const fixed_regulator_type fixed_domain=FIXED_REGULATOR_DOMAIN;

#endif
static of_match fixed_regulator_of_match[]={
	OF_MATCH("regulator-fixed",&fixed_gpio),
	OF_MATCH("qti-regulator-fixed",&fixed_gpio),
	OF_MATCH("regulator-fixed-clock",&fixed_clock),
	OF_MATCH("regulator-fixed-domain",&fixed_domain),
	{NULL,NULL},
};

#ifdef ACPI_DT_HOST
ACPI_DRIVER_HOST(fixed_regulator_acpi,fixed_regulator_of_match,false);
#else
extern const struct driver_acpi_ops fixed_regulator_acpi;

static driver fixed_regulator_driver={
	.acpi=&fixed_regulator_acpi,
	.id="regulator-fixed",
	.name="Fixed Voltage Regulator",
	.type=DRIVER_REG,
	.data_size=sizeof(struct fixed_regulator_data),
	.probe=fixed_probe,
	.remove=fixed_remove,
	.of=fixed_regulator_of_match,
};

REGISTER_DRIVER(fixed_regulator_driver);
#endif
