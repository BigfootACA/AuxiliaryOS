/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<stdlib.h>
#include<string.h>
#include"usb-selftest-private.h"
#include"../../../drivers/usb/dwc3/dwc3-gadget/gadget-controller.h"

void test_dwc3_reset_setup_transfer(void){
	dwc3_gadget*gadget=zalloc(sizeof(*gadget));
	uint8_t*registers=zalloc(DWC3_DCFG1+sizeof(uint32_t));
	unsigned generation;
	if(unlikely(!gadget||!registers)){
		check(false,"allocate DWC3 reset self-test state");
		free(gadget);
		free(registers);
		return;
	}
	gadget->base=registers;
	gadget->length=DWC3_DCFG1+sizeof(uint32_t);
	gadget->num_eps=2U;
	gadget->active=true;
	gadget->running=true;
	gadget->connected=true;
	gadget->ep0_state=DWC3_EP0_SETUP;
	gadget->eps[0].gadget=gadget;
	gadget->eps[0].transfer_started=true;
	gadget->eps[1].gadget=gadget;
	spinlock_init(&gadget->lock);
	spinlock_init(&gadget->gadget.state_lock);
	dwc3_writel(gadget,DWC3_DCFG,DWC3_DCFG_DEVADDR(31U));
	dwc3_writel(
		gadget,DWC3_DCTL,
		DWC3_DCTL_TSTCTRL(3U)|DWC3_DCTL_INITU1ENA|DWC3_DCTL_INITU2ENA
	);
	generation=gadget->setup_generation;
	dwc3_device_event(gadget,DWC3_DEVICE_EVENT_RESET,0);
	dwc3_device_event(gadget,DWC3_DEVICE_EVENT_RESET,0);
	check(
		gadget->connected&&gadget->ep0_state==DWC3_EP0_SETUP&&gadget->eps[0].transfer_started&&
		!gadget->eps[1].transfer_started&&!gadget->command_failure.valid&&
		gadget->setup_generation==generation+2U,
		"preserve an active EP0 SETUP transfer across repeated DWC3 bus resets"
	);
	check(
		!(dwc3_readl(gadget,DWC3_DCFG)&DWC3_DCFG_DEVADDR_MASK)&&
		!(dwc3_readl(gadget,DWC3_DCTL)&(DWC3_DCTL_TSTCTRL_MASK|DWC3_DCTL_INITU1ENA|DWC3_DCTL_INITU2ENA)),
		"clear DWC3 address and link-test state without restarting EP0"
	);
	free(gadget);
	free(registers);
}
