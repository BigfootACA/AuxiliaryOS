/* SPDX-License-Identifier: GPL-2.0-only */

#define TAG "qcom-spmi-flash"
#include"qcom-flash.h"

static int qcom_flash_detect(qcom_flash_controller*flash){
	uint8_t type,subtype;
	int r;
	if((r=qcom_flash_read(flash,QCOM_FLASH_TYPE_REG,&type))!=0)return r;
	if((r=qcom_flash_read(flash,QCOM_FLASH_SUBTYPE_REG,&subtype))!=0)return r;
	if(type!=QCOM_FLASH_TYPE_VALUE)return ENODEV;
	if(subtype==QCOM_FLASH_SUBTYPE_PMI8998){
		flash->kind=QCOM_FLASH_3CH_PMI8998;
		flash->registers=(qcom_flash_registers){
			.status1=0x08,
			.status2=0x09,
			.status3=0x0a,
			.timer=0x40,
			.itarget=0x43,
			.iresolution=0x47,
			.strobe=0x49,
			.channel_enable=0x4c,
			.torch_clamp=0xea,
			.channels=3,
		};
	}else if(subtype==QCOM_FLASH_SUBTYPE_PM8150){
		flash->kind=QCOM_FLASH_3CH;
		flash->registers=(qcom_flash_registers){
			.status1=0x08,
			.status2=0x09,
			.status3=0x0a,
			.timer=0x40,
			.itarget=0x43,
			.iresolution=0x47,
			.strobe=0x49,
			.channel_enable=0x4c,
			.torch_clamp=0xec,
			.channels=3,
		};
	}else if(subtype==QCOM_FLASH_SUBTYPE_4CH){
		flash->kind=QCOM_FLASH_4CH;
		flash->registers=(qcom_flash_registers){
			.status1=0x06,
			.status2=0x07,
			.status3=0x09,
			.timer=0x3e,
			.itarget=0x42,
			.iresolution=0x49,
			.strobe=0x4a,
			.channel_enable=0x4e,
			.torch_clamp=0xed,
			.channels=4,
		};
	}else return ENODEV;
	return 0;
}

/*
 * Stops at the first LED that will not unregister, keeping it and the ones
 * before it counted and the channels on, so a later remove continues.
 */
static int qcom_flash_cleanup(qcom_flash_controller*flash){
	int r;
	if(!flash)return 0;
	while(flash->count){
		qcom_flash_led*led=&flash->leds[flash->count-1];
		if(led->registered){
			if(led->led.flash_strobing)
				(void)led_flash_strobe_set(&led->led,false);
			(void)led_set_brightness(&led->led,0);
			r=led_device_unregister(&led->led);
			if(r&&r!=ENOENT)return r;
			led->registered=false;
		}
		free(led->name),led->name=NULL;
		flash->count--;
	}
	flash->enabled_channels=0,flash->total_current_ua=0;
	if(flash->registers.channel_enable)
		(void)qcom_flash_commit_channels(flash);
	return 0;
}

static int qcom_flash_probe(device*dev){
	qcom_flash_controller*flash;
	fdt tree;
	uint32_t base;
	unsigned available=0;
	bool downstream;
	int child,r;
	if(unlikely(!dev||!(flash=dev->data)))return EINVAL;
	tree=of_node_get_fdt(&dev->of);
	if(unlikely(!tree))return EINVAL;
	memzero(flash,sizeof(*flash)),flash->dev=dev;
	mutex_init(&flash->lock,dev->id);
	if((r=spmi_device_init(dev,&flash->spmi))!=0)return r;
	if((r=of_read_u32(&dev->of,"reg",&base))!=0||base>UINT16_MAX-0xedU)
		return r?:ERANGE;
	flash->base=(uint16_t)base;
	if((r=qcom_flash_detect(flash))!=0)return r;
	downstream=of_is_compatible(&dev->of,"qcom,qti-pm8350c-flash-led")||of_is_compatible(&dev->of,"qcom,qpnp-flash-led-v2");
	fdt_for_each_subnode(child,tree,dev->of.node)
		if(qcom_flash_downstream_led(flash,child)){downstream=true;break;}
	fdt_for_each_subnode(child,tree,dev->of.node){
		of_node node={
			.fdt=dev->of.fdt,
			.node=child,
		};
		if(downstream&&!qcom_flash_downstream_led(flash,child))continue;
		if(of_is_enabled(&node))available++;
	}
	if(!available||available>flash->registers.channels||available>ARRAY_SIZE(flash->leds))return EINVAL;
	fdt_for_each_subnode(child,tree,dev->of.node){
		of_node node={
			.fdt=dev->of.fdt,
			.node=child,
		};
		if(downstream&&!qcom_flash_downstream_led(flash,child))continue;
		if(!of_is_enabled(&node))continue;
		if((r=qcom_flash_add_led(flash,child))!=0)goto fail;
		flash->count++;
	}
	if((r=qcom_flash_write(flash,flash->registers.torch_clamp,flash->torch_clamp))!=0)goto fail;
	for(unsigned i=0;i<flash->count;i++){
		qcom_flash_led*led=&flash->leds[i];
		if(led->initial_brightness&&(r=led_set_brightness(&led->led,led->initial_brightness))!=0)
			dev_warn(dev,"failed to initialize LED %s: %s",led->name,strerror(r));
		if(led->default_trigger!=LED_TRIGGER_NONE&&(r=led_set_trigger(&led->led,led->default_trigger))!=0)
			dev_warn(dev,"failed to start LED %s trigger: %s",led->name,strerror(r));
	}
	dev_info(
		dev,
		"Qualcomm flash controller: %u channel%s, %u LED%s",
		flash->registers.channels,
		flash->registers.channels==1?"":"s",
		flash->count,
		flash->count==1?"":"s"
	);
	return 0;
fail:
	// registration is the add's last step: the LED that failed is not registered
	free(flash->leds[flash->count].name);
	flash->leds[flash->count].name=NULL;
	if(qcom_flash_cleanup(flash)!=0){
		dev->remove_pending=true;
		dev_err(dev,"flash LED unwind pending: the next remove continues it");
	}
	return r;
}

static int qcom_flash_remove(device*dev){
	qcom_flash_controller*flash=dev?dev->data:NULL;
	if(!flash)return EINVAL;
	return qcom_flash_cleanup(flash);
}

static of_match qcom_flash_matches[]={
	{"qcom,qpnp-flash-led-v2",NULL},
	{"qcom,pm6150l-flash-led",NULL},
	{"qcom,pm660l-flash-led",NULL},
	{"qcom,pm7550-flash-led",NULL},
	{"qcom,pm8150c-flash-led",NULL},
	{"qcom,pm8150l-flash-led",NULL},
	{"qcom,pm8350c-flash-led",NULL},
	{"qcom,pm8550-flash-led",NULL},
	{"qcom,pmh0101-flash-led",NULL},
	{"qcom,pmi8998-flash-led",NULL},
	{"qcom,qti-pm8350c-flash-led",NULL},
	{"qcom,spmi-flash-led",NULL},
	{NULL,NULL},
};

static driver qcom_flash_driver={
	.id="qcom-spmi-flash-led",
	.name="Qualcomm SPMI flash LED",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_flash_controller),
	.probe=qcom_flash_probe,
	.remove=qcom_flash_remove,
	.of=qcom_flash_matches,
};

REGISTER_DRIVER(qcom_flash_driver);
