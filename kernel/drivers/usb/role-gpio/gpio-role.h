/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_USB_ROLE_GPIO_GPIO_ROLE_H
#define KERNEL_DRIVERS_USB_ROLE_GPIO_GPIO_ROLE_H

#include<kernel/usb/usb.h>
#include<stdbool.h>

static inline usb_role usb_gpio_role_resolve_role(
	bool has_id,int id,bool has_vbus,int vbus
){
	if((has_id&&(id<0||id>1))||(has_vbus&&(vbus<0||vbus>1)))
		return USB_ROLE_NONE;
	if(has_id&&!id)return USB_ROLE_HOST;
	if(has_vbus&&vbus)return USB_ROLE_DEVICE;
	return USB_ROLE_NONE;
}

#endif
