/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<stdlib.h>
#include<string.h>
#include <kernel/time/timer.h>
#include"usb-selftest-private.h"
#include"../../../drivers/usb/dwc3/dwc3-gadget/gadget-controller.h"

static uint32_t reset_commands[32];
static unsigned reset_command_count;

static bool reset_saw_command(unsigned ep,unsigned opcode){
	for(unsigned i=0;i<reset_command_count;i++)
		if(reset_commands[i]==((ep<<8)|opcode))return true;
	return false;
}

static void reset_write_reg(dwc3_gadget*g,unsigned offset,uint32_t value){
	uint32_t*reg=(uint32_t*)(g->base+offset);
	if(offset>=DWC3_DEPCMD(0)&&offset<DWC3_DEPCMD(g->num_eps)&&
	   !((offset-DWC3_DEPCMD(0))%16U)){
		unsigned ep=(offset-DWC3_DEPCMD(0))/16U;
		if(reset_command_count<ARRAY_SIZE(reset_commands))
			reset_commands[reset_command_count++]=(ep<<8)|(value&0xfU);
		value&=~(DWC3_DEPCMD_CMDACT|(0xfU<<12));
	}else if(offset==DWC3_DGCMD)value&=~DWC3_DGCMD_CMDACT;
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
	struct device lpm_device = { 0 };
	struct usb_dcd_config_params params;
	uint8_t lpm_tree[512], hird = 5, nyet = 7;
	fdt lpm_fdt = lpm_tree;
	uint32_t dcfg = DWC3_DCFG_LPM_CAP | DWC3_DCFG_HIGHSPEED;
	unsigned generation;
	if(unlikely(!gadget||!registers)){
		check(false,"allocate DWC3 reset self-test state");
		free(gadget);
		free(registers);
		return;
	}
	gadget->base=registers;
	check(!fdt_create_empty_tree(lpm_fdt, sizeof(lpm_tree)) &&
	      !fdt_setprop(lpm_fdt, 0, "snps,hird-threshold", &hird, sizeof(hird)) &&
	      !fdt_setprop(lpm_fdt, 0, "snps,lpm-nyet-threshold", &nyet, sizeof(nyet)) &&
	      !fdt_setprop(lpm_fdt, 0, "snps,is-utmi-l1-suspend", NULL, 0) &&
	      !fdt_setprop(lpm_fdt, 0, "snps,has-lpm-erratum", NULL, 0),
	      "build a byte-valued USB2 LPM binding fixture");
	lpm_device.of.fdt = &lpm_fdt;
	lpm_device.of.node = 0;
	gadget->dev = &lpm_device;
	gadget->gadget.controller_data = gadget;
	dwc3_gadget_ops.get_config_params(&gadget->gadget, &params);
	check(params.besl_baseline == 1 && params.besl_deep == 5,
	      "DWC3 advertises baseline BESL and the configured UTMI exit latency");
	hird = 0;
	check(!fdt_setprop(lpm_fdt, 0, "snps,hird-threshold", &hird, sizeof(hird)),
	      "set the minimum UTMI threshold");
	dwc3_gadget_ops.get_config_params(&gadget->gadget, &params);
	check(params.besl_baseline == 1 && params.besl_deep == 2,
	      "clamp the recommended deep BESL to a host-compatible minimum");
	hird = 255;
	check(!fdt_setprop(lpm_fdt, 0, "snps,hird-threshold", &hird, sizeof(hird)),
	      "set an oversized UTMI threshold");
	dwc3_gadget_ops.get_config_params(&gadget->gadget, &params);
	check(params.besl_deep == 15, "clamp the deep BESL to its four-bit maximum");
	check(!fdt_setprop(lpm_fdt, 0, "snps,dis_enblslpm_quirk", NULL, 0),
	      "disable hardware LPM signaling in the fixture");
	dwc3_gadget_ops.get_config_params(&gadget->gadget, &params);
	check(params.besl_baseline == USB_DEFAULT_BESL_UNSPECIFIED &&
	      params.besl_deep == USB_DEFAULT_BESL_UNSPECIFIED,
	      "omit BESL recommendations when hardware LPM signaling is disabled");
	hird = 5;
	check(!fdt_delprop(lpm_fdt, 0, "snps,dis_enblslpm_quirk") &&
	      !fdt_setprop(lpm_fdt, 0, "snps,hird-threshold", &hird, sizeof(hird)),
	      "restore the USB2 LPM policy for connect-done");
	gadget->snpsid = 0x33313130U;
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
	gadget->eps[1].hw_enabled=true;
	gadget->eps[1].ep.halted=true;
	gadget->eps[2].hw_enabled=true;
	gadget->eps[2].transfer_started=true;
	gadget->eps[2].resource_index=7;
	gadget->eps[2].ep.halted=true;
	gadget->eps[2].ep.wedged=true;
	ep0_trbs[0].ctrl=DWC3_TRBCTL_CONTROL_SETUP|DWC3_TRB_CTRL_HWO;
	spinlock_init(&gadget->lock);
	spinlock_init(&gadget->gadget.state_lock);
	dwc3_writel(gadget,DWC3_DCFG,DWC3_DCFG_DEVADDR(31U));
	dwc3_writel(
		gadget,DWC3_DCTL,
		DWC3_DCTL_TSTCTRL(3U)|DWC3_DCTL_INITU1ENA|DWC3_DCTL_INITU2ENA
	);
	generation=gadget->setup_generation;
	reset_command_count=0;
	dwc3_device_event(gadget,DWC3_DEVICE_EVENT_RESET,0);
	dwc3_device_event(gadget,DWC3_DEVICE_EVENT_RESET,0);
	check(
		gadget->connected&&gadget->ep0_state==DWC3_EP0_SETUP&&gadget->eps[0].transfer_started&&
		!gadget->eps[1].transfer_started&&!gadget->eps[2].transfer_started&&
		!gadget->eps[2].ep.halted&&!gadget->eps[2].ep.wedged&&
		(ep0_trbs[0].ctrl&DWC3_TRB_CTRL_HWO)&&
		(ep0_trbs[0].ctrl&DWC3_TRBCTL_CONTROL_SETUP)&&!gadget->command_failure.valid&&
		gadget->setup_generation==generation+2U,
		"preserve a pending EP0 SETUP and tear down only non-control endpoints on bus reset"
	);
	check(!reset_saw_command(0,DWC3_DEPCMD_ENDTRANSFER)&&
	      !reset_saw_command(0,DWC3_DEPCMD_SETSTALL)&&
	      !reset_saw_command(0,DWC3_DEPCMD_STARTTRANSFER)&&
	      !reset_saw_command(1,DWC3_DEPCMD_ENDTRANSFER)&&
	      reset_saw_command(1,DWC3_DEPCMD_CLEARSTALL)&&
	      reset_saw_command(2,DWC3_DEPCMD_ENDTRANSFER),
	      "bus reset issues no EP0 command while a SETUP TRB is pending");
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
	check((dwc3_readl(gadget, DWC3_DCTL) & (0x1fU << 24)) == (21U << 24) &&
	      (dwc3_readl(gadget, DWC3_DCTL) & (0xfU << 20)) == (7U << 20) &&
	      !(dwc3_readl(gadget, DWC3_DCTL) & BIT(18)),
	      "connect-done applies HIRD, UTMI L1 suspend and the LPM NYET threshold");
	check(!fdt_delprop(lpm_fdt, 0, "snps,hird-threshold") &&
	      !fdt_delprop(lpm_fdt, 0, "snps,lpm-nyet-threshold"),
	      "remove optional thresholds from the LPM binding fixture");
	dwc3_device_event(gadget, DWC3_DEVICE_EVENT_CONNECT_DONE, 0);
	check((dwc3_readl(gadget, DWC3_DCTL) & DWC3_DCTL_HIRD_THRES_MASK) ==
	      DWC3_DCTL_HIRD_THRES(28) &&
	      (dwc3_readl(gadget, DWC3_DCTL) & DWC3_DCTL_NYET_THRES_MASK) ==
	      DWC3_DCTL_NYET_THRES(15),
	      "missing LPM thresholds retain Linux defaults");
	gadget->usb2_lpm_disabled = true;
	dwc3_device_event(gadget, DWC3_DEVICE_EVENT_CONNECT_DONE, 0);
	check(!(dwc3_readl(gadget, DWC3_DCFG) & DWC3_DCFG_LPM_CAP) &&
	      !(dwc3_readl(gadget, DWC3_DCTL) & DWC3_DCTL_HIRD_THRES_MASK),
	      "disabling USB2 LPM clears capability and stale HIRD state");
	gadget->usb2_lpm_disabled = false;
	dwc3_writel(gadget, DWC3_DSTS, DWC3_DSTS_SUPERSPEED);
	dwc3_device_event(gadget, DWC3_DEVICE_EVENT_CONNECT_DONE, 0);
	check(!(dwc3_readl(gadget, DWC3_DCTL) & DWC3_DCTL_HIRD_THRES_MASK),
	      "SuperSpeed connect-done clears USB2 HIRD state");
	dwc3_writel(gadget, DWC3_DSTS, DWC3_DSTS_HIGHSPEED);
	dwc3_device_event(gadget, DWC3_DEVICE_EVENT_CONNECT_DONE, 0);
	reset_command_count=0;
	dwc3_device_event(gadget,DWC3_DEVICE_EVENT_RESET,0);
	dwc3_writel(gadget,DWC3_DSTS,DWC3_DSTS_HIGHSPEED);
	dwc3_device_event(gadget,DWC3_DEVICE_EVENT_CONNECT_DONE,0);
	check(gadget->connected&&gadget->ep0_state==DWC3_EP0_SETUP&&
	      gadget->eps[0].transfer_started&&gadget->setup_generation==generation+3U&&
	      !reset_saw_command(0,DWC3_DEPCMD_ENDTRANSFER)&&
	      !reset_saw_command(1,DWC3_DEPCMD_ENDTRANSFER),
	      "a host port reset followed by connect-done preserves the pending EP0 SETUP");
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
	reset_command_count=0;
	gadget->connected=true;
	gadget->ep0_state=DWC3_EP0_DATA;
	gadget->ep0_expect_in=true;
	gadget->eps[0].transfer_started=false;
	gadget->eps[1].transfer_started=true;
	gadget->eps[1].resource_index=5;
	dwc3_device_event(gadget,DWC3_DEVICE_EVENT_RESET,0);
	check(gadget->connected&&gadget->ep0_state==DWC3_EP0_SETUP&&
	      gadget->eps[0].transfer_started&&!gadget->eps[1].transfer_started&&
	      reset_saw_command(1,DWC3_DEPCMD_ENDTRANSFER)&&
	      reset_saw_command(0,DWC3_DEPCMD_SETSTALL)&&
	      reset_saw_command(0,DWC3_DEPCMD_STARTTRANSFER)&&
	      (ep0_trbs[0].ctrl&DWC3_TRBCTL_CONTROL_SETUP),
	      "restart a non-SETUP EP0 phase before re-arming its SETUP TRB");
	reset_command_count=0;
	dwc3_device_event(gadget,DWC3_DEVICE_EVENT_DISCONNECT,0);
	check(!gadget->connected&&gadget->ep0_state==DWC3_EP0_SETUP&&
	      gadget->eps[0].transfer_started&&
	      !reset_saw_command(0,DWC3_DEPCMD_ENDTRANSFER)&&
	      !reset_saw_command(0,DWC3_DEPCMD_SETSTALL)&&
	      !reset_saw_command(0,DWC3_DEPCMD_STARTTRANSFER),
	      "disconnect preserves a pending EP0 SETUP without issuing endpoint commands");
	free(gadget);
	free(registers);
}

static bool recovery_wedge;
static unsigned recovery_dep_commands;

static void recovery_write_reg(dwc3_gadget*g,unsigned offset,uint32_t value){
	uint32_t*reg=(uint32_t*)(g->base+offset);
	if(offset==DWC3_DCTL&&(value&DWC3_DCTL_CSFTRST))value&=~DWC3_DCTL_CSFTRST;
	if(offset>=DWC3_DEPCMD(0)&&offset<DWC3_DEPCMD(g->num_eps)&&
	   !((offset-DWC3_DEPCMD(0))%16U)){
		recovery_dep_commands++;
		value&=~(DWC3_DEPCMD_CMDACT|(0xfU<<12));
		if(recovery_wedge&&offset==DWC3_DEPCMD(2))value|=DWC3_DEPCMD_CMDACT;
	}else if(offset==DWC3_DGCMD)value&=~DWC3_DGCMD_CMDACT;
	*reg=value;
}

void test_dwc3_command_recovery(void){
	dwc3_gadget*gadget=zalloc(sizeof(*gadget));
	uint8_t*registers=zalloc(DWC3_DEPCMD(3)+sizeof(uint32_t));
	dwc3_trb ep0_trbs[2]={0};
	dwc3_request*done=NULL,*tail=NULL;
	uintn_t flags;
	bool first=true;
	int r;
	if(unlikely(!gadget||!registers)){
		check(false,"allocate DWC3 command recovery self-test state");
		free(gadget);
		free(registers);
		return;
	}
	check(!strcmp(dwc3_dep_command_name(DWC3_DEPCMD_SETEPCONFIG),"SetEpConfig")&&
	      !strcmp(dwc3_dep_command_name(DWC3_DEPCMD_ENDTRANSFER),"EndTransfer")&&
	      !strcmp(dwc3_dep_command_name(0xfU),"Unknown")&&
	      !strcmp(dwc3_generic_command_name(DWC3_DGCMD_ALL_FIFO_FLUSH),"FlushAllFifos"),
	      "name every DWC3 command used by failure diagnostics");
	for(unsigned i=0;i<DWC3_COMMAND_LOG_LIMIT;i++)first&=dwc3_failure_log_allowed(gadget);
	check(first&&!dwc3_failure_log_allowed(gadget)&&
	      dwc3_failure_log_take_suppressed(gadget)==1U,
	      "rate-limit repeated DWC3 failure logging and report the suppressed count");
	gadget->base=registers;
	gadget->length=DWC3_DEPCMD(3)+sizeof(uint32_t);
	gadget->write_reg=recovery_write_reg;
	gadget->num_eps=4U;
	gadget->active=true;
	gadget->running=true;
	gadget->connected=true;
	gadget->ep0_state=DWC3_EP0_SETUP;
	gadget->ep0_trbs=ep0_trbs;
	gadget->ep0_trbs_dma=0x12340000;
	gadget->event_dma=0x12341000;
	gadget->gadget.speed=USB_SPEED_HIGH;
	for(unsigned i=0;i<gadget->num_eps;i++){
		gadget->eps[i].gadget=gadget;
		gadget->eps[i].physical=(uint8_t)i;
		gadget->eps[i].direction_in=i&1U;
	}
	gadget->eps[0].transfer_started=true;
	gadget->eps[0].resource_index=4;
	spinlock_init(&gadget->lock);
	spinlock_init(&gadget->gadget.state_lock);
	dwc3_writel(gadget,DWC3_DSTS,DWC3_DSTS_HIGHSPEED);
	recovery_wedge=true;
	recovery_dep_commands=0;
	flags=spinlock_lock_irqsave(&gadget->lock);
	r=dwc3_dep_command_locked(&gadget->eps[2],DWC3_DEPCMD_STARTTRANSFER,1,2,3);
	spinlock_unlock_irqrestore(&gadget->lock,flags);
	check(r==ETIMEDOUT&&gadget->command_fault&&
	      (dwc3_readl(gadget,DWC3_DEPCMD(2))&DWC3_DEPCMD_CMDACT),
	      "latch a DWC3 command-engine fault when DEPCMD.CMDACT never clears");
	check(dwc3_dep_command_locked(&gadget->eps[2],DWC3_DEPCMD_ENDTRANSFER,0,0,0)==ESHUTDOWN,
	      "refuse new endpoint commands after a command-engine timeout");
	recovery_wedge=false;
	flags=spinlock_lock_irqsave(&gadget->lock);
	r=dwc3_recover_command_engine_locked(gadget,&done,&tail);
	spinlock_unlock_irqrestore(&gadget->lock,flags);
	check(!r&&!gadget->command_fault&&!gadget->command_recovering&&
	      !gadget->command_recovery_failed&&gadget->connected&&gadget->running&&
	      gadget->ep0_state==DWC3_EP0_SETUP&&gadget->eps[0].transfer_started&&
	      (ep0_trbs[0].ctrl&DWC3_TRBCTL_CONTROL_SETUP)&&
	      (ep0_trbs[0].ctrl&DWC3_TRB_CTRL_HWO)&&recovery_dep_commands,
	      "recover a timed-out DWC3 command engine with a full core reset");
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
