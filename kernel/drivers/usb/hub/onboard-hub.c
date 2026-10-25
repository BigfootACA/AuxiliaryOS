/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Power sequencing for USB devices represented as OF child nodes
 */

#define TAG "onboard-usb"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/usb/usb.h>
#include<kernel/connections/gpio.h>
#include<kernel/power/regulator.h>
#include<kernel/soc/clock.h>
#include<platform.h>
#include"../host/hcd-platform.h"

#define ONBOARD_USB_MAX_SUPPLIES 2

typedef struct onboard_usb_data{
	unsigned reset_us;
	unsigned power_on_delay_us;
	unsigned num_supplies;
	const char*supply_names[ONBOARD_USB_MAX_SUPPLIES];
}onboard_usb_data;

typedef struct onboard_usb_state{
	regulator*supplies[ONBOARD_USB_MAX_SUPPLIES];
	gpio_desc*reset;
	clk*clock;
	unsigned supply_count;
	bool reset_requested;
	bool clock_enabled;
}onboard_usb_state;

static const onboard_usb_data usb_a_connector={
	.num_supplies=1,
	.supply_names={"vbus"},
};
static const onboard_usb_data microchip_usb424={
	.reset_us=1,
	.num_supplies=1,
	.supply_names={"vdd"},
};
static const onboard_usb_data microchip_usb2514={
	.reset_us=1,
	.num_supplies=2,
	.supply_names={"vdd","vdda"},
};
static const onboard_usb_data microchip_usb5744={
	.power_on_delay_us=10000,
	.num_supplies=2,
	.supply_names={"vdd","vdd2"},
};
static const onboard_usb_data parade_ps5511={
	.reset_us=500,
	.num_supplies=2,
	.supply_names={"vddd11","vdd33"},
};
static const onboard_usb_data realtek_rts5411={
	.num_supplies=1,
	.supply_names={"vdd"},
};
static const onboard_usb_data realtek_rtl8188etv={
	.num_supplies=1,
	.supply_names={"vdd"},
};
static const onboard_usb_data ti_tusb8020b={
	.reset_us=3000,
	.num_supplies=1,
	.supply_names={"vdd"},
};
static const onboard_usb_data corechips_sl6341={
	.reset_us=10000,
	.num_supplies=2,
	.supply_names={"vdd1v1","vdd3v3"},
};
static const onboard_usb_data cypress_hx3={
	.reset_us=10000,
	.num_supplies=2,
	.supply_names={"vdd","vdd2"},
};
static const onboard_usb_data genesys_gl850g={
	.reset_us=3,
	.num_supplies=1,
	.supply_names={"vdd"},
};
static const onboard_usb_data genesys_gl852g={
	.reset_us=50,
	.num_supplies=1,
	.supply_names={"vdd"},
};
static const onboard_usb_data vialab_vl817={
	.reset_us=10,
	.num_supplies=1,
	.supply_names={"vdd"},
};
static const onboard_usb_data wch_ch334={
	.reset_us=14000,
	.num_supplies=2,
	.supply_names={"vdd33","v5"},
};
static const onboard_usb_data xmos_xvf3500={
	.reset_us=1,
	.num_supplies=2,
	.supply_names={"vdd","vddio"},
};
static const onboard_usb_data bison_camera={
	.reset_us=1000,
	.num_supplies=1,
	.supply_names={"vdd"},
};

static int onboard_usb_release(onboard_usb_state*state,bool force){
	int first=0,r;
	if(state->reset&&state->reset_requested&&(r=gpiod_set_value(state->reset,true))!=0){
		if(!force)return r;
		first=r;
	}
	while(state->supply_count){
		unsigned index=state->supply_count-1;
		regulator*reg=state->supplies[index];
		if((r=regulator_disable(reg))!=0){
			if(!force)return r;
			if(!first)first=r;
		}
		regulator_put(reg);
		state->supplies[index]=NULL;
		state->supply_count=index;
	}
	if(state->reset){
		gpiod_put(state->reset),state->reset=NULL;
		state->reset_requested=false;
	}
	if(state->clock){
		if(state->clock_enabled)clk_disable_unprepare(state->clock);
		clk_put(state->clock);
		state->clock=NULL;
		state->clock_enabled=false;
	}
	return first;
}

static int onboard_usb_probe(device*dev){
	onboard_usb_state*state;
	const onboard_usb_data*data;
	int r=0;
	if(unlikely(!dev||!(state=dev->data)||!dev->of.match||!(data=dev->of.match->data)))RET(EINVAL);
	state->clock=clk_get_index(dev,0);
	if(!state->clock){
		if(errno!=ENOENT&&errno!=ENODEV&&errno!=0)return errno;
		errno=0;
	}else if((r=clk_prepare_enable(state->clock))!=0)goto fail;
	else state->clock_enabled=true;
	for(unsigned i=0;i<data->num_supplies;i++){
		/* Omitted supplies are externally powered. */
		errno=0;
		regulator*reg=regulator_get_optional(dev,data->supply_names[i]);
		if(!reg){
			if(!errno||errno==ENODEV||errno==ENOENT)continue;
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
		if((r=regulator_enable(reg))!=0){
			regulator_put(reg);
			goto fail;
		}
		state->supplies[state->supply_count++]=reg;
	}
	state->reset=gpiod_get_optional(dev,"reset",0);
	if(!state->reset){
		if(errno&&errno!=ENOENT&&errno!=ENODEV){
			r=errno;
			goto fail;
		}
		errno=0;
	}else{
		if((r=gpiod_request(state->reset,"onboard-usb-reset"))!=0)goto fail;
		state->reset_requested=true;
		if((r=gpiod_direction_output(state->reset,true))!=0)goto fail;
		if(data->reset_us)usb_hcd_delay_ms(MAX(1U,(data->reset_us+999U)/1000U));
		if((r=gpiod_set_value(state->reset,false))!=0)goto fail;
	}
	if(data->power_on_delay_us)usb_hcd_delay_ms(MAX(1U,(data->power_on_delay_us+999U)/1000U));
	dev_info(dev,"onboard USB power sequence complete");
	(void)usb_rescan_parent_hcd(dev);
	return 0;
fail:
	(void)onboard_usb_release(state,true);
	return r?:EIO;
}

static int onboard_usb_remove(device*dev){
	onboard_usb_state*state;
	if(unlikely(!dev||!(state=dev->data)))RET(EINVAL);
	return onboard_usb_release(state,false);
}

static of_match onboard_usb_of_match[]={
	{"usb-a-connector",(void*)&usb_a_connector},
	{"usb424,2412",(void*)&microchip_usb424},
	{"usb424,2514",(void*)&microchip_usb2514},
	{"usb424,2517",(void*)&microchip_usb424},
	{"usb424,2744",(void*)&microchip_usb5744},
	{"usb424,5744",(void*)&microchip_usb5744},
	{"usb451,8025",(void*)&ti_tusb8020b},
	{"usb451,8027",(void*)&ti_tusb8020b},
	{"usb451,8140",(void*)&ti_tusb8020b},
	{"usb451,8142",(void*)&ti_tusb8020b},
	{"usb451,8440",(void*)&ti_tusb8020b},
	{"usb451,8442",(void*)&ti_tusb8020b},
	{"usb4b4,6504",(void*)&cypress_hx3},
	{"usb4b4,6506",(void*)&cypress_hx3},
	{"usb4b4,6570",(void*)&microchip_usb424},
	{"usb5e3,608",(void*)&genesys_gl850g},
	{"usb5e3,610",(void*)&genesys_gl852g},
	{"usb5e3,620",(void*)&genesys_gl852g},
	{"usb5e3,626",(void*)&genesys_gl852g},
	{"usbbda,179",(void*)&realtek_rtl8188etv},
	{"usbbda,411",(void*)&realtek_rts5411},
	{"usbbda,5411",(void*)&realtek_rts5411},
	{"usbbda,414",(void*)&realtek_rts5411},
	{"usbbda,5414",(void*)&realtek_rts5411},
	{"usb1a40,0101",(void*)&vialab_vl817},
	{"usb1a86,8091",(void*)&wch_ch334},
	{"usb1da0,5511",(void*)&parade_ps5511},
	{"usb1da0,55a1",(void*)&parade_ps5511},
	{"usb2109,817",(void*)&vialab_vl817},
	{"usb2109,2817",(void*)&vialab_vl817},
	{"usb20b1,0013",(void*)&xmos_xvf3500},
	{"usb3431,6241",(void*)&corechips_sl6341},
	{"usb3431,6341",(void*)&corechips_sl6341},
	{"usb5986,1198",(void*)&bison_camera},
	{NULL,NULL},
};

static driver onboard_usb_driver={
	.id="onboard-usb",
	.name="Onboard USB device power sequencer",
	.type=DRIVER_GENERIC,
	.probe=onboard_usb_probe,
	.remove=onboard_usb_remove,
	.data_size=sizeof(onboard_usb_state),
	.of=onboard_usb_of_match,
};

REGISTER_DRIVER(onboard_usb_driver);
