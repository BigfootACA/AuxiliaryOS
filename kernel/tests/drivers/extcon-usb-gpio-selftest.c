// SPDX-License-Identifier: GPL-2.0-only
#define TAG "extcon-usb-gpio-test"
#include<defines.h>
#include<errno.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/usb/extcon/extcon-usb-gpio.h"

static int extcon_usb_gpio_selftest(void){
	if(extcon_usb_gpio_resolve_role(true,1,false,0)!=USB_ROLE_NONE||
	   extcon_usb_gpio_resolve_role(true,0,false,0)!=USB_ROLE_HOST||
	   extcon_usb_gpio_resolve_role(true,1,true,1)!=USB_ROLE_DEVICE||
	   extcon_usb_gpio_resolve_role(false,1,true,0)!=USB_ROLE_NONE||
	   extcon_usb_gpio_resolve_role(true,2,true,1)!=USB_ROLE_NONE){
		log_error("USB GPIO role accepted missing VBUS or invalid values");
		return EIO;
	}
	log_info("USB GPIO role selftest: 5 checks, 0 failures");
	return 0;
}

REGISTER_DRIVER_SELFTEST(extcon_usb_gpio,"extcon-usb-gpio",
	"USB GPIO role requires an actual VBUS signal",extcon_usb_gpio_selftest,
	SELFTEST_DEFAULT);
