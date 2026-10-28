/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<stdlib.h>
#include<string.h>
#include <kernel/time/timer.h>
#include"usb-selftest-private.h"
#include"../../../drivers/usb/dwc3/dwc3-gadget/gadget-controller.h"

static void reset_write_reg(dwc3_gadget*g,unsigned offset,uint32_t value){
	uint32_t*reg=(uint32_t*)(g->base+offset);
	if(offset>=DWC3_DEPCMD(0)&&offset<DWC3_DEPCMD(g->num_eps)&&
	   !((offset-DWC3_DEPCMD(0))%16U))
		value&=~(DWC3_DEPCMD_CMDACT|(0xfU<<12));
	else if(offset==DWC3_DGCMD)value&=~DWC3_DGCMD_CMDACT;
	*reg=value;
}

void test_dwc3_reset_setup_transfer(void){
	dwc3_gadget*gadget=zalloc(sizeof(*gadget));
	uint8_t *registers = zalloc(DWC3_DEPCMD(3) + sizeof(uint32_t));
	dwc3_trb ep0_trbs[2] = { 0 };
	usb_ctrlrequest control = {
		.bRequestType = USB_DIR_OUT | USB_TYPE_STANDARD | USB_RECIP_DEVICE,
		.bRequest = USB_REQ_SET_ADDRESS,
		.wValue = usb_cpu_to_le16(23),
	};
	dwc3_setup_result result = { 0 };
	uint32_t dcfg = DWC3_DCFG_LPM_CAP | DWC3_DCFG_HIGHSPEED;
	unsigned generation;
	if(unlikely(!gadget||!registers)){
		check(false,"allocate DWC3 reset self-test state");
		free(gadget);
		free(registers);
		return;
	}
	gadget->base=registers;
	gadget->length = DWC3_DEPCMD(3) + sizeof(uint32_t);
	gadget->write_reg=reset_write_reg;
	gadget->num_eps=4U;
	gadget->active=true;
	gadget->running=true;
	gadget->connected=true;
	gadget->ep0_state=DWC3_EP0_SETUP;
	gadget->ep0_trbs=ep0_trbs;
	gadget->ep0_trbs_dma=0x12340000;
	for(unsigned int i=0;i<gadget->num_eps;i++){
		gadget->eps[i].gadget=gadget;
		gadget->eps[i].physical=i;
	}
	gadget->eps[0].transfer_started=true;
	gadget->eps[2].hw_enabled=true;
	gadget->eps[2].transfer_started=true;
	gadget->eps[2].resource_index=7;
	gadget->eps[2].ep.halted=true;
	gadget->eps[2].ep.wedged=true;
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
		!gadget->eps[1].transfer_started&&!gadget->eps[2].transfer_started&&
		!gadget->eps[2].ep.halted&&!gadget->eps[2].ep.wedged&&
		(ep0_trbs[0].ctrl&DWC3_TRB_CTRL_HWO)&&
		(ep0_trbs[0].ctrl&DWC3_TRBCTL_CONTROL_SETUP)&&!gadget->command_failure.valid&&
		gadget->setup_generation==generation+2U,
		"restart EP0 SETUP and clear stale endpoint state on repeated DWC3 bus resets"
	);
	check(
		!(dwc3_readl(gadget,DWC3_DCFG)&DWC3_DCFG_DEVADDR_MASK)&&
		!(dwc3_readl(gadget,DWC3_DCTL)&(DWC3_DCTL_TSTCTRL_MASK|DWC3_DCTL_INITU1ENA|DWC3_DCTL_INITU2ENA)),
		"clear DWC3 address and link-test state before re-arming EP0"
	);
	dwc3_writel(gadget,DWC3_DSTS,DWC3_DSTS_HIGHSPEED);
	dwc3_device_event(gadget,DWC3_DEVICE_EVENT_CONNECT_DONE,0);
	check(gadget->connected&&gadget->gadget.speed==USB_SPEED_HIGH&&
	      gadget->eps[0].ep.maxpacket==64U&&gadget->eps[1].ep.maxpacket==64U&&
	      gadget->eps[0].hw_enabled&&gadget->eps[1].hw_enabled,
	      "connect-done reconfigures and publishes EP0 at the detected speed");
	dwc3_device_event(gadget,DWC3_DEVICE_EVENT_RESET,0);
	dwc3_writel(gadget,DWC3_DSTS,DWC3_DSTS_HIGHSPEED);
	dwc3_device_event(gadget,DWC3_DEVICE_EVENT_CONNECT_DONE,0);
	check(gadget->connected&&gadget->ep0_state==DWC3_EP0_SETUP&&
	      gadget->eps[0].transfer_started&&gadget->setup_generation==generation+3U,
	      "a host port reset followed by connect-done arms a fresh EP0 SETUP");
	dwc3_writel(gadget, DWC3_DCFG, dcfg | DWC3_DCFG_DEVADDR(31));
	check(!dwc3_ep0_handle_special_locked(gadget, &control, &result) &&
	      dwc3_readl(gadget, DWC3_DCFG) == (dcfg | DWC3_DCFG_DEVADDR(23)) &&
	      gadget->gadget.state == USB_STATE_ADDRESS && !result.dispatch && result.internal,
	      "program DWC3 address during SETUP before the status handshake");
	control.wValue = 0;
	check(!dwc3_ep0_handle_special_locked(gadget, &control, &result) &&
	      dwc3_readl(gadget, DWC3_DCFG) == dcfg && gadget->gadget.state == USB_STATE_DEFAULT,
	      "address zero restores the default state without changing other DCFG fields");
	control.wValue = usb_cpu_to_le16(128);
	check(dwc3_ep0_handle_special_locked(gadget, &control, &result) == EINVAL &&
	      dwc3_readl(gadget, DWC3_DCFG) == dcfg && gadget->gadget.state == USB_STATE_DEFAULT,
	      "reject invalid DWC3 addresses before changing the register or USB state");
	gadget->gadget.state = USB_STATE_CONFIGURED;
	control.wValue = usb_cpu_to_le16(23);
	check(dwc3_ep0_handle_special_locked(gadget, &control, &result) == EINVAL &&
	      dwc3_readl(gadget, DWC3_DCFG) == dcfg && gadget->gadget.state == USB_STATE_CONFIGURED,
	      "reject SET_ADDRESS while configured");
	gadget->gadget.state = USB_STATE_ADDRESS;
	gadget->gadget.speed = USB_SPEED_HIGH;
	control.bRequest = USB_REQ_SET_FEATURE;
	control.wValue = usb_cpu_to_le16(USB_DEVICE_TEST_MODE);
	control.wIndex = usb_cpu_to_le16(USB_TEST_J << 8);
	check(!dwc3_ep0_handle_special_locked(gadget, &control, &result) &&
	      gadget->pending_test_mode_valid && gadget->pending_test_mode == USB_TEST_J &&
	      !(dwc3_readl(gadget, DWC3_DCTL) & DWC3_DCTL_TSTCTRL_MASK),
	      "USB test mode still waits for its status stage");
	for (unsigned int family = 0; family < 2; family++) {
		uint64_t started, elapsed;
		int status;

		gadget->snpsid = family ? 0x55330000 : 0x33310000;
		gadget->eps[2].gadget = gadget;
		gadget->eps[2].physical = 2;
		gadget->eps[2].resource_index = 7;
		gadget->eps[2].transfer_started = true;
		started = timer_read_tick();
		status = dwc3_end_transfer_locked(&gadget->eps[2], true);
		elapsed = timer_read_tick() - started;
		check(!status && !gadget->eps[2].transfer_started &&
		      !gadget->eps[2].resource_index && elapsed >= timer_read_freq() / 1000 &&
		      !(dwc3_readl(gadget, DWC3_DEPCMD(2)) & DWC3_DEPCMD_CMDIOC) &&
		      (dwc3_readl(gadget, DWC3_DEPCMD(2)) & DWC3_DEPCMD_HIPRI_FORCERM),
		      "settle synchronous DWC3 and DWC31 End Transfer before resource reuse");
	}
	free(gadget);
	free(registers);
}

void test_dwc3_ep0_zlp(void){
	dwc3_gadget*gadget=zalloc(sizeof(*gadget));
	dwc3_trb trbs[2];
	dwc3_request request={0};
	dma_addr_t dma=0x12340000;
	if(unlikely(!gadget)){
		check(false,"allocate DWC3 EP0 ZLP self-test state");
		return;
	}
	memzero(trbs,sizeof(trbs));
	gadget->eps[0].gadget=gadget;
	gadget->eps[0].desired_packet=64;
	gadget->ep0_trbs=trbs;
	gadget->bounce_dma=dma+0x1000;
	request.dep=&gadget->eps[0];
	request.request.dma=dma;
	request.request.zero=true;
	gadget->ep0_host_length=255;
	check(!dwc3_ep0_prepare_data_trbs_locked(gadget,&request,false,true,64,dma)&&
	      request.transfer_length==64&&request.data_trbs==1&&request.total_trbs==2&&
	      (trbs[0].size&DWC3_TRB_SIZE_MASK)==64&&
	      (trbs[0].ctrl&DWC3_TRB_CTRL_CHN)&&!(trbs[0].ctrl&DWC3_TRB_CTRL_LST)&&
	      !(trbs[1].size&DWC3_TRB_SIZE_MASK)&&(trbs[1].ctrl&DWC3_TRB_CTRL_IOC)&&
	      (trbs[1].ctrl&DWC3_TRB_CTRL_LST)&&(trbs[1].ctrl&DWC3_TRB_CTRL_HWO),
	      "chain a zero-length DWC3 EP0 TRB after an exact 64-byte response");
	memzero(trbs,sizeof(trbs));
	request.total_trbs=request.data_trbs=0;
	request.request.zero=false;
	gadget->ep0_host_length=64;
	check(!dwc3_ep0_prepare_data_trbs_locked(gadget,&request,false,true,64,dma)&&
	      request.total_trbs==1&&request.data_trbs==1&&
	      (trbs[0].size&DWC3_TRB_SIZE_MASK)==64&&
	      (trbs[0].ctrl&DWC3_TRB_CTRL_IOC)&&(trbs[0].ctrl&DWC3_TRB_CTRL_LST)&&
	      !(trbs[1].ctrl&DWC3_TRB_CTRL_HWO),
	      "keep a single DWC3 EP0 TRB when the host length ends at 64 bytes");
	memzero(trbs,sizeof(trbs));
	request.total_trbs=request.data_trbs=0;
	request.request.zero=true;
	gadget->ep0_host_length=255;
	check(!dwc3_ep0_prepare_data_trbs_locked(gadget,&request,false,true,18,dma)&&
	      request.total_trbs==1&&!(trbs[1].ctrl&DWC3_TRB_CTRL_HWO),
	      "do not add a ZLP after a short DWC3 EP0 response");
	memzero(trbs,sizeof(trbs));
	check(!dwc3_ep0_prepare_data_trbs_locked(gadget,NULL,true,true,64,dma)&&
	      (trbs[1].ctrl&DWC3_TRB_CTRL_HWO),
	      "chain a ZLP after an exact DWC3 internal response shorter than wLength");
	free(gadget);
}
