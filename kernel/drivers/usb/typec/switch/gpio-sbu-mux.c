/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * GPIO controlled USB Type-C SBU mux, adapted from Linux gpio-sbu-mux.
 */

#define TAG "gpio-sbu-mux"
#include<defines.h>
#include<assert.h>
#include<errno.h>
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
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/connections/gpio.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/usb/typec.h>

typedef struct gpio_sbu_mux{
	device*dev;
	gpio_desc*enable_gpio;
	gpio_desc*select_gpio;
	typec_switch_dev*sw;
	typec_mux_dev*mux;
	mutex lock;
	bool enabled;
	bool swapped;
}gpio_sbu_mux;

static int gpio_sbu_switch_set(typec_switch_dev*sw,typec_orientation orientation){
	gpio_sbu_mux*sbu=typec_switch_get_drvdata(sw);
	bool enabled,swapped;
	int r=0;
	if(unlikely(!sbu))return EINVAL;
	if((r=mutex_lock(&sbu->lock))!=0)return r;
	enabled=sbu->enabled;
	swapped=sbu->swapped;
	switch(orientation){
		case TYPEC_ORIENTATION_NONE:
			enabled=false;
			break;
		case TYPEC_ORIENTATION_NORMAL:
			swapped=false;
			break;
		case TYPEC_ORIENTATION_REVERSE:
			swapped=true;
			break;
		default:
			r=EINVAL;
			goto out;
	}
	if(enabled!=sbu->enabled&&sbu->enable_gpio&&(r=gpiod_set_value(sbu->enable_gpio,enabled))!=0)goto out;
	if(swapped!=sbu->swapped&&(r=gpiod_set_value(sbu->select_gpio,swapped))!=0){
		if(enabled!=sbu->enabled&&sbu->enable_gpio)
			(void)gpiod_set_value(sbu->enable_gpio,sbu->enabled);
		goto out;
	}
	sbu->enabled=enabled;
	sbu->swapped=swapped;
out:
	mutex_unlock(&sbu->lock);
	return r;
}

static int gpio_sbu_mux_set(typec_mux_dev*mux,const typec_mux_state*state){
	gpio_sbu_mux*sbu=typec_mux_get_drvdata(mux);
	bool enabled;
	int r;
	if(unlikely(!sbu||!state))return EINVAL;
	if(!sbu->enable_gpio)return ENOTSUP;
	if((r=mutex_lock(&sbu->lock))!=0)return r;
	enabled=sbu->enabled;
	switch(state->mode){
		case TYPEC_STATE_SAFE:
		case TYPEC_STATE_USB:
			enabled=false;
			break;
		case TYPEC_DP_STATE_C:
		case TYPEC_DP_STATE_D:
		case TYPEC_DP_STATE_E:
		case TYPEC_DP_STATE_F:
			enabled=true;
			break;
		default:
			break;
	}
	if(enabled!=sbu->enabled){
		r=gpiod_set_value(sbu->enable_gpio,enabled);
		if(!r)sbu->enabled=enabled;
	}else r=0;
	mutex_unlock(&sbu->lock);
	return r;
}

static int gpio_sbu_release(gpio_sbu_mux*sbu){
	int r;
	if(!sbu)return 0;
	if(sbu->mux){
		typec_mux_unregister(sbu->mux);
		sbu->mux=NULL;
	}
	if(sbu->sw){
		typec_switch_unregister(sbu->sw);
		sbu->sw=NULL;
	}
	if((r=mutex_lock_uninterruptible(&sbu->lock))!=0)return r;
	if(sbu->enable_gpio){
		r=gpiod_set_value(sbu->enable_gpio,false);
		if(r){
			mutex_unlock(&sbu->lock);
			return r;
		}
		sbu->enabled=false;
	}
	mutex_unlock(&sbu->lock);
	if(sbu->select_gpio){
		gpiod_put(sbu->select_gpio);
		sbu->select_gpio=NULL;
	}
	if(sbu->enable_gpio){
		gpiod_put(sbu->enable_gpio);
		sbu->enable_gpio=NULL;
	}
	return 0;
}

static int gpio_sbu_probe(device*dev){
	gpio_sbu_mux*sbu;
	typec_switch_desc sw_desc;
	typec_mux_desc mux_desc;
	int cleanup,r;
	if(unlikely(!dev||!(sbu=dev->data)))return EINVAL;
	memzero(sbu,sizeof(*sbu));
	sbu->dev=dev;
	mutex_init(&sbu->lock,"gpio-sbu");
	if((r=pinctrl_apply_default(dev))!=0&&r!=ENOENT)return r;
	errno=0;
	sbu->enable_gpio=gpiod_get_optional(dev,"enable",0);
	if(!sbu->enable_gpio&&errno!=0&&errno!=ENOENT&&errno!=ENODEV)return errno;
	errno=0;
	sbu->select_gpio=gpiod_get(dev,"select",0);
	if(!sbu->select_gpio){
		r=errno?:EINVAL;
		goto fail;
	}
	if(sbu->enable_gpio){
		if((r=gpiod_request(sbu->enable_gpio,"typec-sbu-enable"))!=0)goto fail;
		if((r=gpiod_direction_output(sbu->enable_gpio,false))!=0)goto fail;
	}
	if((r=gpiod_request(sbu->select_gpio,"typec-sbu-select"))!=0)goto fail;
	if((r=gpiod_direction_output(sbu->select_gpio,false))!=0)goto fail;
	sw_desc=(typec_switch_desc){
		.name="gpio-sbu-orientation",
		.set=gpio_sbu_switch_set,
		.driver_data=sbu,
	};
	sbu->sw=typec_switch_register(dev,&sw_desc);
	if(!sbu->sw){
		r=errno?:EIO;
		goto fail;
	}
	mux_desc=(typec_mux_desc){
		.name="gpio-sbu-mode",
		.set=gpio_sbu_mux_set,
		.driver_data=sbu,
	};
	sbu->mux=typec_mux_register(dev,&mux_desc);
	if(!sbu->mux){
		r=errno?:EIO;
		goto fail;
	}
	dev_info(dev,"registered Type-C SBU mux%s",sbu->enable_gpio?" with mode switching":"");
	return 0;
fail:
	cleanup=gpio_sbu_release(sbu);
	if(cleanup)dev->remove_pending=true;
	if(cleanup)return cleanup;
	return r;
}

static int gpio_sbu_remove(device*dev){
	gpio_sbu_mux*sbu=dev?dev->data:NULL;
	if(unlikely(!sbu))return EINVAL;
	return gpio_sbu_release(sbu);
}

static const of_match gpio_sbu_matches[]={
	{"pericom,pi3usb102",NULL},
	{"gpio-sbu-mux",NULL},
	{NULL,NULL},
};

static driver gpio_sbu_driver={
	.id="gpio-sbu-mux",
	.name="GPIO USB Type-C SBU mux",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(gpio_sbu_mux),
	.probe=gpio_sbu_probe,
	.remove=gpio_sbu_remove,
	.of=(of_match*)gpio_sbu_matches,
};

REGISTER_DRIVER(gpio_sbu_driver);
