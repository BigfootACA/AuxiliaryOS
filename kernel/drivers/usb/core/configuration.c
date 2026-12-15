/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * USB descriptor and configuration control requests
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/driver.h>
#include<kernel/core/device-handoff.h>
#include<kernel/usb/usb.h>
#include"usb-internal.h"
#include"core/core-registration.h"

#ifdef CONFIG_FULL_SELFTEST
static usb_configuration_test_hook configuration_test_hook;
static void*configuration_test_private;

void usb_set_configuration_test_hook(usb_configuration_test_hook hook,void*private){
	configuration_test_hook=hook;
	configuration_test_private=private;
}
#endif

int usb_get_descriptor(usb_device*udev,uint8_t type,uint8_t index,void*data,size_t len,size_t*actual){
	return usb_control_msg(udev,USB_DIR_IN|USB_TYPE_STANDARD|USB_RECIP_DEVICE,USB_REQ_GET_DESCRIPTOR,(uint16_t)((uint16_t)type<<8|index),0,data,len,actual);
}

int usb_choose_configuration(usb_device*udev,uint8_t*configuration){
	usb_device candidate={0};
	const usb_config_descriptor*config;
	size_t offset=0,total;
	unsigned best_score=0,score;
	bool selected=false;
	int r;
	if(unlikely(!udev||!configuration||!udev->raw_configurations))RET(EINVAL);
	while(offset<udev->raw_configurations_length){
		if(udev->raw_configurations_length-offset<sizeof(*config))RET(EPROTO);
		config=(const void*)(udev->raw_configurations+offset);
		total=usb_get_le16(&config->wTotalLength);
		if(
			config->bLength<sizeof(*config)||config->bDescriptorType!=USB_DT_CONFIG||
			total<config->bLength||total>udev->raw_configurations_length-offset
		)RET(EPROTO);
		candidate.speed=udev->speed;
		if((r=usb_parse_configuration(&candidate,config,total))!=0)return r;
		score=usb_configuration_match_score(&candidate);
		usb_release_parsed_configuration(&candidate);
		if(!selected||score>best_score){
			*configuration=config->bConfigurationValue;
			best_score=score;
			selected=true;
		}
		offset+=total;
	}
	return selected?0:ENODEV;
}

static int usb_find_raw_configuration(usb_device*udev,uint8_t value,const uint8_t**data,size_t*length){
	size_t offset=0,total;
	if(unlikely(!udev||!data||!length))RET(EINVAL);
	while(offset<udev->raw_configurations_length){
		const usb_config_descriptor*config;
		if(udev->raw_configurations_length-offset<sizeof(*config))RET(EPROTO);
		config=(const void*)(udev->raw_configurations+offset);
		total=usb_get_le16(&config->wTotalLength);
		if(
			config->bLength<sizeof(*config)||config->bDescriptorType!=USB_DT_CONFIG||
			total<config->bLength||total>udev->raw_configurations_length-offset
		)
			RET(EPROTO);
		if(config->bConfigurationValue==value){
			*data=(const uint8_t*)config,*length=total;
			return 0;
		}
		offset+=total;
	}
	RET(EINVAL);
}

enum admission { KEEP_ADMISSION, ALLOW_DEVICE, BLOCK_DEVICE };

static int usb_set_configuration_impl(usb_device*udev,uint8_t configuration,
	bool require_unclaimed,enum admission change){
	usb_device replacement={0};
	const uint8_t*raw=NULL;
	size_t length=0;
	uint8_t previous;
	bool disconnected=false;
	bool blocked=false;
	int r=0;
	if(unlikely(!udev||(!udev->enumerating&&!udev->registered)))RET(ENODEV);
#ifdef CONFIG_FULL_SELFTEST
	if(configuration_test_hook)configuration_test_hook(udev,configuration_test_private);
#endif
	if(unlikely((r=(require_unclaimed?
		usb_device_begin_unclaimed_configuration(udev):
		usb_device_begin_configuration(udev,NULL)))!=0))return r;
	if(require_unclaimed){
		spinlock_lock(&usb_lock);
		for(unsigned i=0;i<udev->num_interfaces;i++){
			usb_interface*interface=&udev->interfaces[i];
			if(interface->driver||interface->claim_owner){
				r=EBUSY;
				break;
			}
		}
		spinlock_unlock(&usb_lock);
		if(r)goto done;
	}
	spinlock_lock(&usb_lock);
	blocked=udev->admission_blocked;
	spinlock_unlock(&usb_lock);
	if(change==KEEP_ADMISSION&&blocked){r=EACCES;goto done;}
	if(change!=KEEP_ADMISSION&&blocked==(change==BLOCK_DEVICE)){r=0;goto done;}
	if(change==ALLOW_DEVICE){
		configuration=udev->config.bConfigurationValue;
		spinlock_lock(&usb_lock);
		udev->admission_blocked=false;
		spinlock_unlock(&usb_lock);
	}
	if(configuration&&configuration!=udev->config.bConfigurationValue){
		if((r=usb_find_raw_configuration(udev,configuration,&raw,&length))!=0)goto done;
		replacement.speed=udev->speed;
		if((r=usb_parse_configuration(&replacement,raw,length))!=0)goto done;
	}
	if((r=usb_unregister_children(udev))!=0){
		usb_release_configuration(&replacement);
		goto done;
	}
	if((r=usb_device_disconnect_configuration(udev))!=0){
		usb_release_configuration(&replacement);
		goto done;
	}
	disconnected=true;
	previous=udev->configuration_value;
	r=usb_control_msg(udev,USB_DIR_OUT|USB_TYPE_STANDARD|USB_RECIP_DEVICE,USB_REQ_SET_CONFIGURATION,configuration,0,NULL,0,NULL);
	if(r){
		usb_release_configuration(&replacement);
		goto done;
	}
	if(raw&&(r=usb_replace_configuration(udev,&replacement))!=0){
		(void)usb_control_msg(udev,USB_DIR_OUT|USB_TYPE_STANDARD|USB_RECIP_DEVICE,USB_REQ_SET_CONFIGURATION,previous,0,NULL,0,NULL);
		usb_release_configuration(&replacement);
		goto done;
	}
	udev->configuration_value=configuration;
	if(configuration)for(unsigned i=0;i<udev->num_interfaces;i++){
		udev->interfaces[i].cur_altsetting=usb_find_altsetting(&udev->interfaces[i],0);
		if(!udev->interfaces[i].cur_altsetting)
			udev->interfaces[i].cur_altsetting=&udev->interfaces[i].altsettings[0];
	}
	r=0;
	done:
	if(change!=KEEP_ADMISSION){
		spinlock_lock(&usb_lock);
		udev->admission_blocked=r?blocked:change==BLOCK_DEVICE;
		spinlock_unlock(&usb_lock);
	}
	usb_device_end_configuration(udev);
	if(disconnected&&udev->registered&&(r||configuration))for(unsigned i=0;i<udev->num_interfaces;i++)
		(void)usb_bind_interface(&udev->interfaces[i]);
	return r;
}

int usb_set_authorized(usb_device*udev,bool allowed){
	/* The configuration guard excludes probe, claims and concurrent I/O. */
	int r=device_handoff_mutation_begin();
	if(r)return SETERR(r);
	r=usb_set_configuration_impl(udev,0,false,
		allowed?ALLOW_DEVICE:BLOCK_DEVICE);
	device_handoff_mutation_end();
	return r;
}

int usb_set_configuration(usb_device*udev,uint8_t configuration){
	int r=device_handoff_mutation_begin();
	if(r)return SETERR(r);
	r=usb_set_configuration_impl(udev,configuration,false,KEEP_ADMISSION);
	device_handoff_mutation_end();
	return r;
}

int usb_set_configuration_unclaimed(usb_device*udev,uint8_t configuration){
	int r=device_handoff_mutation_begin();
	if(r)return SETERR(r);
	r=usb_set_configuration_impl(udev,configuration,true,KEEP_ADMISSION);
	device_handoff_mutation_end();
	return r;
}

/*
 * A transfer like any other, so it holds the device as a submitter: that keeps
 * the configuration from changing under the lookup, and unlike the
 * configuration guard it works from a probe and beside other transfers, where
 * a driver recovering from a stall needs it.
 */
static int usb_clear_halt_impl(usb_device*udev,uint8_t endpoint){
	usb_hcd*hcd;
	int r;
	if(unlikely(!udev||(endpoint&~(USB_DIR_IN|USB_ENDPOINT_NUMBER_MASK))))RET(EINVAL);
	if(unlikely((r=usb_hcd_acquire_device(udev,&hcd))!=0))return r;
	if(!udev->configuration_value)r=ESRCH;
	else if(!usb_find_endpoint(udev,endpoint))r=ENOENT;
	else r=usb_control_msg(udev,USB_DIR_OUT|USB_TYPE_STANDARD|USB_RECIP_ENDPOINT,USB_REQ_CLEAR_FEATURE,USB_ENDPOINT_HALT,endpoint,NULL,0,NULL);
	usb_hcd_release_device(hcd,udev);
	return r;
}

int usb_clear_halt(usb_device*udev,uint8_t endpoint){
	int r=device_handoff_mutation_begin();
	if(r)return SETERR(r);
	r=usb_clear_halt_impl(udev,endpoint);
	device_handoff_mutation_end();
	return r;
}
