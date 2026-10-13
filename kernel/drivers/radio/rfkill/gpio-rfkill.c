/* SPDX-License-Identifier: GPL-2.0-or-later */
/* GPIO RF kill switch, based on Linux net/rfkill/rfkill-gpio.c. */

#define TAG "rfkill-gpio"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/connections/gpio.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/radio/rfkill.h>

typedef struct rfkill_gpio{
	device*dev;
	rfkill rfk;
	gpio_desc*reset_gpio;
	gpio_desc*shutdown_gpio;
	clk*clock;
	char*name;
	bool clock_enabled;
}rfkill_gpio;

static bool rfkill_gpio_has_property(rfkill_gpio*gpio,const char*name){
	fdt tree;
	if(!gpio)return false;
	tree=of_node_get_fdt(&gpio->dev->of);
	return tree&&fdt_getprop(tree,gpio->dev->of.node,name,NULL)!=NULL;
}

static int rfkill_gpio_set_line(gpio_desc*line,bool value){
	if(line)
		return gpiod_set_value(line,value);
	return 0;
}

static int rfkill_gpio_set_power(rfkill*rfk,bool blocked){
	rfkill_gpio*gpio=rfk?rfk->private:NULL;
	int first=0,r;
	if(unlikely(!gpio))return EINVAL;
	if(!blocked){
		if(gpio->clock&&!gpio->clock_enabled){
			if((r=clk_prepare_enable(gpio->clock))!=0)return r;
			gpio->clock_enabled=true;
		}
		if((r=rfkill_gpio_set_line(gpio->shutdown_gpio,true))!=0)
			first=r;
		if(!first&&(r=rfkill_gpio_set_line(gpio->reset_gpio,true))!=0)
			first=r;
		if(!first)return 0;
		(void)rfkill_gpio_set_line(gpio->reset_gpio,false);
		(void)rfkill_gpio_set_line(gpio->shutdown_gpio,false);
		if(gpio->clock_enabled){
			clk_disable_unprepare(gpio->clock);
			gpio->clock_enabled=false;
		}
		return first;
	}
	if((r=rfkill_gpio_set_line(gpio->shutdown_gpio,false))!=0)first=r;
	if((r=rfkill_gpio_set_line(gpio->reset_gpio,false))!=0&&!first)first=r;
	if(gpio->clock_enabled){
		clk_disable_unprepare(gpio->clock);
		gpio->clock_enabled=false;
	}
	return first;
}

static const rfkill_ops rfkill_gpio_ops={.set_block=rfkill_gpio_set_power};

static int rfkill_gpio_get_line(rfkill_gpio*gpio,const char*id,gpio_desc**line){
	int r;
	errno=0,*line=gpiod_get_optional(gpio->dev,id,0);
	if(*line)return 0;
	r=errno;
	if(!r||r==ENOENT||r==ENODEV){
		errno=0;
		return 0;
	}
	return r;
}

static int rfkill_gpio_prepare_line(gpio_desc*line,const char*label){
	int r;
	if(!line)return 0;
	if((r=gpiod_request(line,label))!=0)return r;
	return gpiod_direction_output(line,false);
}

static void rfkill_gpio_release(rfkill_gpio*gpio){
	if(!gpio)return;
	(void)rfkill_gpio_set_line(gpio->reset_gpio,false);
	(void)rfkill_gpio_set_line(gpio->shutdown_gpio,false);
	if(gpio->clock_enabled){
		clk_disable_unprepare(gpio->clock);
		gpio->clock_enabled=false;
	}
	if(gpio->clock)clk_put(gpio->clock);
	gpio->clock=NULL;
	if(gpio->reset_gpio)gpiod_put(gpio->reset_gpio);
	gpio->reset_gpio=NULL;
	if(gpio->shutdown_gpio)gpiod_put(gpio->shutdown_gpio);
	gpio->shutdown_gpio=NULL;
	free(gpio->name),gpio->name=NULL;
}

static int rfkill_gpio_probe(device*dev){
	rfkill_gpio*gpio;
	char*type_name=NULL;
	rfkill_type type;
	int r;
	if(unlikely(!dev||!(gpio=dev->data)))return EINVAL;
	memzero(gpio,sizeof(*gpio)),gpio->dev=dev;
	if((r=pinctrl_apply_default(dev))!=0&&r!=ENOENT)return r;
	gpio->name=of_read_string(&dev->of,"label",NULL);
	if(!gpio->name&&!(gpio->name=strdup(dev->id)))return ENOMEM;
	type_name=of_read_string(&dev->of,"radio-type",NULL);
	type=rfkill_find_type(type_name);
	free(type_name);
	if(type==RFKILL_TYPE_ALL){
		r=EINVAL;
		goto fail;
	}
	if((r=rfkill_gpio_get_line(gpio,"reset",&gpio->reset_gpio))!=0)goto fail;
	if((r=rfkill_gpio_get_line(gpio,"shutdown",&gpio->shutdown_gpio))!=0)goto fail;
	if(!gpio->reset_gpio&&!gpio->shutdown_gpio){
		r=EINVAL;
		goto fail;
	}
	if((r=rfkill_gpio_prepare_line(gpio->reset_gpio,"rfkill-reset"))!=0)goto fail;
	if((r=rfkill_gpio_prepare_line(gpio->shutdown_gpio,"rfkill-shutdown"))!=0)goto fail;
	errno=0,gpio->clock=clk_get_optional(dev,NULL);
	if(!gpio->clock&&errno){
		r=errno;
		goto fail;
	}
	gpio->rfk=(rfkill){
		.name=gpio->name,
		.dev=dev,
		.type=type,
		.ops=&rfkill_gpio_ops,
		.private=gpio,
		.blocked=rfkill_gpio_has_property(gpio,"default-blocked"),
	};
	if((r=rfkill_register(&gpio->rfk))!=0)goto fail;
	dev_info(
		dev,
		"registered %s radio %s (%s)",
		rfkill_type_name(type),
		gpio->name,
		gpio->rfk.blocked?"blocked":"unblocked"
	);
	return 0;
fail:
	rfkill_gpio_release(gpio);
	return r;
}

static int rfkill_gpio_remove(device*dev){
	rfkill_gpio*gpio;
	int r;
	if(unlikely(!dev||!(gpio=dev->data)))return EINVAL;
	if(gpio->rfk.registered&&(r=rfkill_unregister(&gpio->rfk))!=0)
		return r;
	rfkill_gpio_release(gpio);
	return 0;
}

static const of_match rfkill_gpio_matches[]={
	{"rfkill-gpio",NULL},
	{NULL,NULL},
};

static driver rfkill_gpio_driver={
	.id="rfkill-gpio",
	.name="GPIO RF kill switch",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(rfkill_gpio),
	.probe=rfkill_gpio_probe,
	.remove=rfkill_gpio_remove,
	.of=(of_match*)rfkill_gpio_matches,
};

REGISTER_DRIVER(rfkill_gpio_driver);
