/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Qualcomm PMIC PON reboot-mode support, based on Linux qcom-pon.c.
 */

#define TAG "qcom-pon"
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
#include<kernel/core/kernel.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/reboot.h>
#include<kernel/time/timer.h>
#include<kernel/soc/spmi.h>

#define PON_SOFT_RB_SPARE 0x8fU
#define PON_REVISION2 0x01U
#define PON_PERPH_SUBTYPE 0x05U
#define PON_PS_HOLD_RST_CTL 0x5aU
#define PON_PS_HOLD_RST_CTL2 0x5bU
#define PON_WD_RST_S2_CTL2 0x57U
#define PON_RESET_ENABLE BIT(7)
#define PON_POWER_OFF_MASK 0x0fU
#define PON_POWER_OFF_HARD_RESET 0x07U
#define PON_POWER_OFF_WARM_RESET 0x01U
#define PON_POWER_OFF_SHUTDOWN 0x04U
#define PON_MODE_PREFIX   "mode-"
#define PON_MODE_PREFIX_LEN (sizeof(PON_MODE_PREFIX)-1U)
#define PON_COMMAND_MAX   109U

#define PON_REASON_NONE 0U
#define PON_REASON_GEN2 1U
#define PON_REASON_GEN1 2U

#define PON_SUBTYPE_PRIMARY 0x01U
#define PON_SUBTYPE_SECONDARY 0x02U
#define PON_SUBTYPE_1REG 0x03U
#define PON_SUBTYPE_GEN2_PRIMARY 0x04U
#define PON_SUBTYPE_GEN2_SECONDARY 0x05U

typedef struct qcom_pon_mode{
	const char*name;
	uint32_t magic;
}qcom_pon_mode;

typedef struct qcom_pon{
	device*dev;
	spmi_device spmi;
	uint16_t base;
	unsigned reason_shift;
	qcom_pon_mode*modes;
	unsigned mode_count;
	const qcom_pon_mode*platform_modes;
	unsigned platform_mode_count;
	bool notifier_registered;
	bool system_reset;
	bool system_notifier_registered;
	uint8_t revision;
}qcom_pon;

static const qcom_pon_mode qcom_pon_qpnp_modes[]={
	{"recovery",0x01U},
	{"bootloader",0x02U},
	{"rtc",0x03U},
	{"dm-verity-device-corrupted",0x04U},
	{"dm-verity-enforcing",0x05U},
	{"keys-clear",0x06U},
};

static bool qcom_pon_property_present(device*dev,const char*name){
	fdt tree=device_get_fdt(dev);
	return tree&&fdt_getprop(tree,dev->of.node,name,NULL)!=NULL;
}

static int qcom_pon_parse_mode(fdt tree,const struct fdt_property*property,const char**name,uint32_t*magic){
	const char*property_name;
	unsigned length;
	if(unlikely(!tree||!property))return EINVAL;
	property_name=fdt_string(tree,(int)fdt32_to_cpu(property->nameoff));
	if(!property_name)return EINVAL;
	if(strncmp(property_name,PON_MODE_PREFIX,PON_MODE_PREFIX_LEN))return ENOENT;
	if(name)*name=property_name+PON_MODE_PREFIX_LEN;
	if(!property_name[PON_MODE_PREFIX_LEN])return EINVAL;
	length=fdt32_to_cpu(property->len);
	if(length!=sizeof(fdt32_t))return ENODATA;
	if(magic)*magic=fdt32_to_cpu(*(const fdt32_t*)property->data);
	return 0;
}

static int qcom_pon_load_modes(qcom_pon*pon){
	const struct fdt_property*property;
	fdt tree=device_get_fdt(pon->dev);
	unsigned count=0,index=0;
	const char*name;
	int offset,length,r;
	if(unlikely(!tree))return ENODEV;
	fdt_for_each_property_offset(offset,tree,pon->dev->of.node){
		property=fdt_get_property_by_offset(tree,offset,&length);
		if(!property)continue;
		name=NULL;
		r=qcom_pon_parse_mode(tree,property,&name,NULL);
		if(!r)count++;
		else if(r==ENOENT)continue;
		else if(r==ENODATA){
			dev_err(pon->dev,"reboot mode %s has no magic number",name);
			continue;
		}else{
			dev_err(pon->dev,"invalid reboot-mode property");
			return r;
		}
	}
	if(!count)return 0;
	if((size_t)count>SIZE_MAX/sizeof(*pon->modes))return ENOMEM;
	pon->modes=zalloc(count*sizeof(*pon->modes));
	if(!pon->modes)return ENOMEM;
	fdt_for_each_property_offset(offset,tree,pon->dev->of.node){
		property=fdt_get_property_by_offset(tree,offset,&length);
		if(!property||qcom_pon_parse_mode(tree,property,&pon->modes[index].name,&pon->modes[index].magic))continue;
		if(++index==count)break;
	}
	pon->mode_count=index;
	return 0;
}

static const qcom_pon_mode*qcom_pon_find_mode(qcom_pon*pon,const char*command,size_t length){
	char normalized[PON_COMMAND_MAX+1U];
	const char*end;
	size_t command_length;
	if(!command){
		command="normal";
		length=sizeof("normal");
	}
	end=memchr(command,'\0',length);
	command_length=end?(size_t)(end-command):length;
	if(command_length>PON_COMMAND_MAX)return NULL;
	memcpy(normalized,command,command_length);
	normalized[command_length]='\0';
	for(unsigned i=0;i<pon->mode_count;i++)
		if(!strcmp(pon->modes[i].name,normalized))return &pon->modes[i];
	for(unsigned i=0;i<pon->platform_mode_count;i++)
		if(!strcmp(pon->platform_modes[i].name,normalized))return &pon->platform_modes[i];
	for(size_t i=0;i<command_length;i++)
		if(normalized[i]==' '||normalized[i]==','||normalized[i]=='/')
			normalized[i]='-';
	for(unsigned i=0;i<pon->mode_count;i++)
		if(!strcmp(pon->modes[i].name,normalized))return &pon->modes[i];
	for(unsigned i=0;i<pon->platform_mode_count;i++)
		if(!strcmp(pon->platform_modes[i].name,normalized))return &pon->platform_modes[i];
	return NULL;
}

static int qcom_pon_load_qpnp_modes(qcom_pon*pon){
	uint8_t subtype;
	int r;
	if(!qcom_pon_property_present(pon->dev,"qcom,store-hard-reset-reason"))return 0;
	r=spmi_read(&pon->spmi,(uint16_t)(pon->base+PON_PERPH_SUBTYPE),&subtype,1);
	if(r)return r;
	switch(subtype){
		case PON_SUBTYPE_PRIMARY:
		case PON_SUBTYPE_SECONDARY:
		case PON_SUBTYPE_1REG:pon->reason_shift=PON_REASON_GEN1;break;
		case PON_SUBTYPE_GEN2_PRIMARY:
		case PON_SUBTYPE_GEN2_SECONDARY:pon->reason_shift=PON_REASON_GEN2;break;
		default:
			dev_err(pon->dev,"unsupported PON subtype %#x",subtype);
			return ENODEV;
	}
	pon->platform_modes=qcom_pon_qpnp_modes;
	pon->platform_mode_count=ARRAY_SIZE(qcom_pon_qpnp_modes);
	return 0;
}

static int qcom_pon_remove(device*dev);

void qcom_pon_reboot_mode_notify(kern_reboot_notify_data*data){
	qcom_pon*pon=data?data->data:NULL;
	const qcom_pon_mode*mode;
	uint8_t mask,value;
	int r;
	if(unlikely(!pon||!pon->reason_shift||(data->mode!=REBOOT_REBOOT_COLD&&data->mode!=REBOOT_REBOOT_WARM)))return;
	mode=qcom_pon_find_mode(pon,data->arg,data->len);
	if (!mode && data->fallback)
		mode = qcom_pon_find_mode(pon, data->fallback, strlen(data->fallback));
	if (!mode || (!mode->magic && !data->fallback))
		return;
	mask=(uint8_t)(UINT8_MAX<<pon->reason_shift);
	value=(uint8_t)(mode->magic<<pon->reason_shift);
	r=spmi_update_bits(&pon->spmi,(uint16_t)(pon->base+PON_SOFT_RB_SPARE),mask,value);
	if(r)dev_err(pon->dev,"failed to store reboot mode %s: %s",mode->name,strerror(r));
}

void qcom_pon_system_reboot_notify(kern_reboot_notify_data*data){
	qcom_pon*pon=data?data->data:NULL;
	uint16_t enable_register;
	uint8_t reset_type;
	int r;
	if(unlikely(!pon||!pon->system_reset))return;
	switch(data->mode){
		case REBOOT_REBOOT_WARM:reset_type=PON_POWER_OFF_WARM_RESET;break;
		case REBOOT_REBOOT_COLD:reset_type=PON_POWER_OFF_HARD_RESET;break;
		case REBOOT_POWER_OFF:reset_type=PON_POWER_OFF_SHUTDOWN;break;
		default:return;
	}
	enable_register=(uint16_t)(pon->base+(pon->revision?PON_PS_HOLD_RST_CTL2:PON_PS_HOLD_RST_CTL));
	r=spmi_update_bits(&pon->spmi,enable_register,PON_RESET_ENABLE,0);
	if(r)goto error;
	usleep(500);
	r=spmi_update_bits(
		&pon->spmi,
		(uint16_t)(pon->base+PON_PS_HOLD_RST_CTL),
		PON_POWER_OFF_MASK,
		reset_type
	);
	if(r)goto error;
	r=spmi_update_bits(&pon->spmi,enable_register,PON_RESET_ENABLE,PON_RESET_ENABLE);
	if(r)goto error;
	(void)spmi_update_bits(
		&pon->spmi,
		(uint16_t)(pon->base+PON_WD_RST_S2_CTL2),
		PON_RESET_ENABLE,
		0
	);
	return;
error:
	dev_err(pon->dev,"failed to configure PMIC reset: %s",strerror(r));
}

static int qcom_pon_probe(device*dev){
	qcom_pon*pon;
	uintptr_t shift;
	uint32_t base;
	uint8_t revision;
	int r;
	if(unlikely(!dev||!(pon=dev->data)||!dev->of.match))return EINVAL;
	shift=(uintptr_t)dev->of.match->data;
	if(shift>PON_REASON_GEN1)return EINVAL;
	pon->dev=dev;
	pon->reason_shift=(unsigned)shift;
	pon->system_reset=qcom_pon_property_present(dev,"qcom,system-reset");
	if((r=spmi_device_init(dev,&pon->spmi))!=0)return r;
	if(of_read_u32_index(&dev->of,"reg",0,&base)!=0||base>UINT16_MAX||base>UINT16_MAX-PON_SOFT_RB_SPARE)return EINVAL;
	pon->base=(uint16_t)base;
	if(!pon->reason_shift&&of_is_compatible(&dev->of,"qcom,qpnp-power-on"))
		if((r=qcom_pon_load_qpnp_modes(pon))!=0)return r;
	if(pon->system_reset){
		if(spmi_read(&pon->spmi,(uint16_t)(pon->base+PON_REVISION2),&revision,1)!=0)return EIO;
		pon->revision=revision;
		if((r=kern_reboot_notify_register(REBOOT_PRIO_PRE,qcom_pon_system_reboot_notify,pon))!=0)goto fail;
		pon->system_notifier_registered=true;
	}
	if(pon->reason_shift){
		if((r=qcom_pon_load_modes(pon))!=0)goto fail;
		if(pon->mode_count||pon->platform_mode_count){
			r=kern_reboot_notify_register(REBOOT_PRIO_EARLY,qcom_pon_reboot_mode_notify,pon);
			if(r)goto fail;
			pon->notifier_registered=true;
		}
	}
	dev_info(
		dev,"Qualcomm PON at SID %u base %#x (%u reboot mode%s)",
		pon->spmi.sid,pon->base,pon->mode_count+pon->platform_mode_count,
		pon->mode_count+pon->platform_mode_count==1?"":"s"
	);
	return 0;
fail:
	(void)qcom_pon_remove(dev);
	return r;
}

static int qcom_pon_remove(device*dev){
	qcom_pon*pon;
	int r;
	if(unlikely(!dev||!(pon=dev->data)))return EINVAL;
	if(pon->notifier_registered){
		r=kern_reboot_notify_unregister(REBOOT_PRIO_EARLY,qcom_pon_reboot_mode_notify,pon);
		if(r&&r!=ENOENT)return r;
		pon->notifier_registered=false;
	}
	if(pon->system_notifier_registered){
		r=kern_reboot_notify_unregister(REBOOT_PRIO_PRE,qcom_pon_system_reboot_notify,pon);
		if(r&&r!=ENOENT)return r;
		pon->system_notifier_registered=false;
	}
	free(pon->modes);
	pon->modes=NULL;
	pon->mode_count=0;
	return 0;
}

static const of_match qcom_pon_matches[]={
	{"qcom,pm8916-pon",(void*)(uintptr_t)PON_REASON_GEN1},
	{"qcom,pm8941-pon",(void*)(uintptr_t)PON_REASON_NONE},
	{"qcom,pms405-pon",(void*)(uintptr_t)PON_REASON_GEN1},
	{"qcom,pm8998-pon",(void*)(uintptr_t)PON_REASON_GEN2},
	{"qcom,pmk8350-pon",(void*)(uintptr_t)PON_REASON_GEN2},
	{"qcom,qpnp-power-on",(void*)(uintptr_t)PON_REASON_NONE},
	{NULL,NULL},
};

static driver qcom_pon_driver={
	.id="qcom-pon",
	.name="Qualcomm PMIC PON",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_pon),
	.probe=qcom_pon_probe,
	.remove=qcom_pon_remove,
	.of=(of_match*)qcom_pon_matches,
};
REGISTER_DRIVER(qcom_pon_driver);
