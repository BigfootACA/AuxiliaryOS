// SPDX-License-Identifier: GPL-2.0-only
#define TAG "usb-gpio-role-test"
#include<defines.h>
#include<errno.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/usb/role-gpio/gpio-role.h"

static int usb_gpio_role_selftest(void){
	if(usb_gpio_role_resolve_role(true,1,false,0)!=USB_ROLE_NONE||
	   usb_gpio_role_resolve_role(true,0,false,0)!=USB_ROLE_HOST||
	   usb_gpio_role_resolve_role(true,1,true,1)!=USB_ROLE_DEVICE||
	   usb_gpio_role_resolve_role(false,1,true,0)!=USB_ROLE_NONE||
	   usb_gpio_role_resolve_role(true,2,true,1)!=USB_ROLE_NONE){
		log_error("USB GPIO role accepted missing VBUS or invalid values");
		return EIO;
	}
	log_info("USB GPIO role selftest: 5 checks, 0 failures");
	return 0;
}

REGISTER_DRIVER_SELFTEST(usb_gpio_role,"usb-gpio-role",
	"USB GPIO role requires an actual VBUS signal",usb_gpio_role_selftest,
	SELFTEST_DEFAULT);
