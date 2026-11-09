/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "sunxi-musb-irq-test"
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/usb/musb/musb.h"

static int sunxi_musb_irq_selftest(void){
	sunxi_musb musb={.gadget_active=true,.gadget_generation=4};
	bool valid=sunxi_musb_gadget_generation_current(&musb,4)&&
		!sunxi_musb_gadget_generation_current(&musb,3);
	musb.gadget_active=false;
	valid&=!sunxi_musb_gadget_generation_current(&musb,4);
	if(!valid)log_error("FAIL: stale MUSB gadget events are rejected");
	return valid?0:EIO;
}

REGISTER_DRIVER_SELFTEST(musb_irq,"sunxi-musb-irq",
	"MUSB deferred gadget IRQ generation",sunxi_musb_irq_selftest,SELFTEST_DEFAULT);
