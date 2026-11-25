// SPDX-License-Identifier: LGPL-3.0-or-later
#include<errno.h>
#include<kernel/core/driver.h>
#include<kernel/interaction/display/backlight.h>
#include<kernel/power/power_supply.h>
#include<kernel/tests/selftest.h>

static device fixture={.id="battstats-fixture"};
static const enum power_supply_property gauge_props[]={
	POWER_SUPPLY_PROP_PRESENT,POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_CURRENT_NOW,POWER_SUPPLY_PROP_VOLTAGE_NOW,
};
static const enum power_supply_property charger_props[]={POWER_SUPPLY_PROP_ONLINE};

static int read_supply(power_supply*psy,enum power_supply_property prop,union power_supply_propval*value){
	switch(prop){
		case POWER_SUPPLY_PROP_PRESENT:value->intval=1;break;
		case POWER_SUPPLY_PROP_STATUS:value->intval=POWER_SUPPLY_STATUS_DISCHARGING;break;
		case POWER_SUPPLY_PROP_CURRENT_NOW:value->intval=-500000;break;
		case POWER_SUPPLY_PROP_VOLTAGE_NOW:value->intval=4000000;break;
		case POWER_SUPPLY_PROP_ONLINE:value->intval=psy->desc->type==POWER_SUPPLY_TYPE_WIRELESS;break;
		default:return ENOTSUP;
	}
	return 0;
}

static const power_supply_desc gauge={
	.name="battstats-gauge",.type=POWER_SUPPLY_TYPE_BATTERY,.properties=gauge_props,
	.num_properties=ARRAY_SIZE(gauge_props),.get_property=read_supply,
};
static const power_supply_desc offline={
	.name="battstats-offline",.type=POWER_SUPPLY_TYPE_USB,.properties=charger_props,
	.num_properties=ARRAY_SIZE(charger_props),.get_property=read_supply,
};
static const power_supply_desc online={
	.name="battstats-online",.type=POWER_SUPPLY_TYPE_WIRELESS,.properties=charger_props,
	.num_properties=ARRAY_SIZE(charger_props),.get_property=read_supply,
};

static int set_brightness(backlight_device*dev,unsigned actual){
	(void)dev;(void)actual;
	return 0;
}

static int get_brightness(backlight_device*dev,unsigned*actual){
	(void)dev;
	*actual=40;
	return 0;
}

static const backlight_ops ops={.set_brightness=set_brightness,.get_brightness=get_brightness};
static backlight_device light={.name="battstats-fixture",.dev=&fixture,
	.ops=&ops,.brightness=40,.max_brightness=100};

static int start_sources(void){
	power_supply*g=power_supply_register(&fixture,&gauge,NULL);
	power_supply*a=power_supply_register(&fixture,&offline,NULL);
	power_supply*b=power_supply_register(&fixture,&online,NULL);
	int r=g&&a&&b?backlight_device_register(&light):ENODEV;
	if(!r){
		if(!(r=backlight_enable(&light)))return 0;
		backlight_device_unregister(&light);
	}
	if(b)power_supply_unregister(b);
	if(a)power_supply_unregister(a);
	if(g)power_supply_unregister(g);
	return r;
}

REGISTER_DRIVER_SELFTEST(battstats_sources,"battstats-sources",
	"battery statistics test sources",start_sources,SELFTEST_EXPLICIT);
