/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<stdlib.h>
#include<string.h>
#include <kernel/time/timer.h>
#include"usb-selftest-private.h"
#include<kernel/core/log.h>
#include"../../../drivers/usb/dwc3/dwc3-gadget/gadget-controller.h"

static uint32_t reset_commands[32];
static unsigned reset_command_count;

static bool reset_saw_command(unsigned ep,unsigned opcode){
	for(unsigned i=0;i<reset_command_count;i++)
		if(reset_commands[i]==((ep<<8)|opcode))return true;
	return false;
}

static unsigned int maximum_speed_warnings;

static bool maximum_speed_capture(log_level level, const char *text,
				  size_t length, void *data)
{
	(void)length;
	(void)data;
	if (level == LOG_WARNING && text &&
	    strstr(text, "ignoring unknown maximum-speed"))
		maximum_speed_warnings++;
	return true;
}

static __attribute__((noinline)) void test_dwc3_maximum_speed(void)
{
	static const struct {
		const char *name;
		usb_speed speed;
	} values[] = {
		{ "low-speed", USB_SPEED_LOW },
		{ "full-speed", USB_SPEED_FULL },
		{ "high-speed", USB_SPEED_HIGH },
		{ "super-speed", USB_SPEED_SUPER },
		{ "super-speed-plus", USB_SPEED_SUPER_PLUS },
		{ "super-speed-plus-gen2x1", USB_SPEED_SUPER_PLUS },
		{ "super-speed-plus-gen1x2", USB_SPEED_SUPER_PLUS },
		{ "super-speed-plus-gen2x2", USB_SPEED_SUPER_PLUS },
	};
	uint8_t *storage = zalloc(512);
	fdt tree = storage;
	device *dev = zalloc(sizeof(*dev));
	dwc3_gadget *gadget = zalloc(sizeof(*gadget));
	log_backend *backend;
	unsigned int i;

	if (!storage || !dev || !gadget) {
		check(false, "allocate DWC3 speed fixture");
		free(gadget);
		free(dev);
		free(storage);
		return;
	}
	check(!fdt_create_empty_tree(tree, 512) &&
	      !fdt_setprop_string(tree, 0, "compatible", "snps,dwc3"),
	      "build a DWC3 maximum-speed binding fixture");
	dev->of = (of_node) { .fdt = &tree, .node = 0 };
	snprintf(dev->id, sizeof(dev->id), "dwc3-speed-test");
	gadget->dev = dev;
	gadget->hardware_max_speed = USB_SPEED_SUPER_PLUS;
	maximum_speed_warnings = 0;
	backend = log_register_flush_cb_no_replay("dwc3-speed-test", LOG_WARNING,
							  maximum_speed_capture, NULL);
	check(backend != NULL, "capture DWC3 maximum-speed warnings");
	if (!backend) {
		free(gadget);
		free(dev);
		free(storage);
		return;
	}
	for (i = 0; i < ARRAY_SIZE(values); i++) {
		check(!fdt_setprop_string(tree, 0, "maximum-speed", values[i].name) &&
		      dwc3_parse_maximum_speed(gadget) == values[i].speed &&
		      maximum_speed_warnings == 0,
		      values[i].name);
	}
	check(!fdt_setprop_string(tree, 0, "maximum-speed",
				  "super-speed-plus-gen1x1") &&
	      dwc3_parse_maximum_speed(gadget) == USB_SPEED_SUPER_PLUS &&
	      maximum_speed_warnings == 1,
	      "warn for the non-binding SuperSpeed Plus Gen 1 single-lane string");
	maximum_speed_warnings = 0;
	check(!fdt_setprop_string(tree, 0, "maximum-speed", "unlisted-speed") &&
	      dwc3_maximum_speed(gadget) == USB_SPEED_SUPER_PLUS &&
	      maximum_speed_warnings == 1,
	      "clamp an unknown maximum-speed value after one parser call");
	gadget->hardware_max_speed = USB_SPEED_SUPER;
	check(!fdt_setprop_string(tree, 0, "maximum-speed",
				  "super-speed-plus-gen2x2") &&
	      dwc3_parse_maximum_speed(gadget) == USB_SPEED_SUPER &&
	      maximum_speed_warnings == 1,
	      "clamp a recognized SuperSpeed Plus lane value to hardware");
	check(!log_unregister_flush_cb(backend), "remove DWC3 warning capture");
	free(gadget);
	free(dev);
	free(storage);
}

static void reset_write_reg(dwc3_gadget*g,unsigned offset,uint32_t value){
	uint32_t*reg=(uint32_t*)(g->base+offset);
	if(offset==DWC3_DCTL&&(value&DWC3_DCTL_CSFTRST)){
		value&=~DWC3_DCTL_CSFTRST;
		*(uint32_t*)(g->base+DWC3_DCFG)=0;
	}
	if(offset>=DWC3_DEPCMD(0)&&offset<DWC3_DEPCMD(g->num_eps)&&
	   !((offset-DWC3_DEPCMD(0))%16U)){
		unsigned ep=(offset-DWC3_DEPCMD(0))/16U;
		if(reset_command_count<ARRAY_SIZE(reset_commands))
			reset_commands[reset_command_count++]=(ep<<8)|(value&0xfU);
		value&=~(DWC3_DEPCMD_CMDACT|(0xfU<<12));
	}else if(offset==DWC3_DGCMD)value&=~DWC3_DGCMD_CMDACT;
	*reg=value;
}

/* Qualcomm glue: a flat node, or the child of any wrapper binding. */
void test_dwc3_qcom_glue(void){
	static const char*const wrappers[]={"qcom,dwc3","qcom,sdm845-dwc3","qcom,sdm660-dwc3","qcom,dwc-usb3-msm"};
	uint8_t tree_buffer[1024];
	fdt tree=tree_buffer;
	struct device dev={0};
	int node,child;
	dev.of.fdt=&tree;
	check(!fdt_create_empty_tree(tree,sizeof(tree_buffer))&&
	      (node=fdt_add_subnode(tree,0,"usb"))>=0&&
	      !fdt_setprop_string(tree,node,"compatible","qcom,snps-dwc3"),
	      "build a flat Qualcomm DWC3 node");
	dev.of.node=fdt_path_offset(tree,"/usb");
	check(dwc3_gadget_qcom_glue(&dev),"a flat Qualcomm DWC3 node is Qualcomm glue");
	for(size_t i=0;i<ARRAYLEN(wrappers);i++){
		check(!fdt_create_empty_tree(tree,sizeof(tree_buffer))&&
		      (node=fdt_add_subnode(tree,0,"usb"))>=0&&
		      !fdt_setprop_string(tree,node,"compatible",wrappers[i])&&
		      (child=fdt_add_subnode(tree,node,"dwc3"))>=0&&
		      !fdt_setprop_string(tree,child,"compatible","snps,dwc3"),
		      "build a Qualcomm DWC3 wrapper");
		dev.of.node=fdt_path_offset(tree,"/usb/dwc3");
		check(dwc3_gadget_qcom_glue(&dev),"the core under every Qualcomm wrapper is Qualcomm glue");
	}
	check(!fdt_create_empty_tree(tree,sizeof(tree_buffer))&&
	      (node=fdt_add_subnode(tree,0,"usb"))>=0&&
	      !fdt_setprop_string(tree,node,"compatible","snps,dwc3"),
	      "build a plain DWC3 node");
	dev.of.node=fdt_path_offset(tree,"/usb");
	check(!dwc3_gadget_qcom_glue(&dev),"a plain DWC3 node is not Qualcomm glue");
}

#define DWC3_LPM_TEST_REG_BYTES 0xe000U

static bool dwc3_lpm_case(
	const char*wrapper_compat,const char*node_compat,
	bool disable_gadget,bool disable_host,bool expected
){
	static uint32_t registers[DWC3_LPM_TEST_REG_BYTES/sizeof(uint32_t)];
	uint8_t*storage=zalloc(2048);
	struct device*dev=zalloc(sizeof(*dev));
	fdt tree=storage;
	dwc3_gadget*gadget=NULL;
	int node,child=-1;
	bool good=false;
	if(!storage||!dev){
		check(false,"allocate DWC3 LPM create fixture");
		free(dev);
		free(storage);
		return false;
	}
	memset(registers,0,sizeof(registers));
	registers[DWC3_GSNPSID/4]=0x33313130U;
	registers[DWC3_GHWPARAMS0/4]=(64U<<24U)|DWC3_GHWPARAMS0_MODE_GADGET;
	registers[DWC3_GHWPARAMS3/4]=(32U<<12U)|(16U<<18U);
	snprintf(dev->id,sizeof(dev->id),"dwc3-lpm-test");
	if(fdt_create_empty_tree(tree,2048))goto out;
	if(wrapper_compat){
		node=fdt_add_subnode(tree,0,"usb");
		if(node<0||fdt_setprop_string(tree,node,"compatible",wrapper_compat))goto out;
		child=fdt_add_subnode(tree,node,"dwc3");
		if(child<0||fdt_setprop_string(tree,child,"compatible",node_compat))goto out;
		node=child;
	}else{
		node=fdt_add_subnode(tree,0,"usb");
		if(node<0||fdt_setprop_string(tree,node,"compatible",node_compat))goto out;
	}
	if(disable_gadget&&fdt_setprop(tree,node,"snps,usb2-gadget-lpm-disable",NULL,0))goto out;
	if(disable_host&&fdt_setprop(tree,node,"snps,usb2-lpm-disable",NULL,0))goto out;
	dev->of=(of_node){.fdt=&tree,.node=node};
	if(dma_set_mask_and_coherent(dev,UINT64_MAX))goto out;
	if(dwc3_gadget_create(dev,registers,sizeof(registers),&gadget)||!gadget)goto out;
	dwc3_program_dcfg_locked(gadget);
	good=gadget->usb2_lpm_disabled==expected&&
		gadget->gadget.lpm_capable==!expected&&
		!!(dwc3_readl(gadget,DWC3_DCFG)&DWC3_DCFG_LPM_CAP)==!expected;
	if(dwc3_gadget_destroy(gadget))good=false;
	gadget=NULL;
out:
	if(gadget)(void)dwc3_gadget_destroy(gadget);
	free(dev);
	free(storage);
	return good;
}

void test_dwc3_usb2_lpm_create(void){
	check(dwc3_lpm_case(NULL,"snps,dwc3",false,false,false),
		"plain DWC3 keeps USB2 gadget LPM");
	check(dwc3_lpm_case(NULL,"snps,dwc3",true,false,true),
		"snps,usb2-gadget-lpm-disable disables USB2 gadget LPM");
	check(dwc3_lpm_case(NULL,"snps,dwc3",false,true,false),
		"snps,usb2-lpm-disable leaves gadget LPM enabled");
	check(dwc3_lpm_case("qcom,dwc-usb3-msm","snps,dwc3",false,false,true),
		"downstream Qualcomm wrapper disables USB2 gadget LPM");
	check(dwc3_lpm_case("qcom,dwc3","snps,dwc3",false,false,false),
		"other Qualcomm glue keeps USB2 gadget LPM DT-driven");
	check(dwc3_lpm_case(NULL,"qcom,snps-dwc3",false,false,false),
		"flat Qualcomm DWC3 keeps USB2 gadget LPM without the property");
	check(dwc3_lpm_case(NULL,"qcom,snps-dwc3",true,false,true),
		"flat Qualcomm DWC3 honors the gadget LPM property");
}

static void role_write_reg(dwc3_gadget*g,unsigned offset,uint32_t value){
	if(offset==DWC3_DCTL){
		uint32_t status=(value&DWC3_DCTL_RUN_STOP)?0:DWC3_DSTS_DEVCTRLHLT;
		mmio_write32(g->base+DWC3_DSTS,status);
	}else if(offset==DWC3_DEPCMD(0)||offset==DWC3_DEPCMD(1)||offset==DWC3_DGCMD){
		value&=~DWC3_DEPCMD_CMDACT;
	}
	mmio_write32(g->base+offset,value);
}

void dwc3_test_role_gadget_regs(uint8_t*regs){
	mmio_write32(regs+DWC3_DSTS,DWC3_DSTS_DEVCTRLHLT);
	mmio_write32(regs+DWC3_GHWPARAMS3,(4U<<12)|(2U<<18)|BIT(2));
}

int dwc3_test_role_gadget_bind(usb_gadget*gadget,usb_gadget_driver*driver){
	dwc3_gadget*g=gadget->controller_data;
	(void)driver;
	g->write_reg=role_write_reg;
	return 0;
}
static uint32_t run_stop_test_dcfg(uint32_t speed,uint32_t address){
	return speed|DWC3_DCFG_DEVADDR(address)|DWC3_DCFG_NUMP(5)|DWC3_DCFG_LPM_CAP;
}

static dwc3_gadget*run_stop_test_gadget(uint8_t**registers){
	dwc3_gadget*gadget=zalloc(sizeof(*gadget));
	uint8_t*storage=zalloc(DWC3_DEPCMD(3)+sizeof(uint32_t));
	if(!gadget||!storage){
		free(gadget);
		free(storage);
		return NULL;
	}
	gadget->base=storage;
	gadget->length=DWC3_DEPCMD(3)+sizeof(uint32_t);
	gadget->write_reg=reset_write_reg;
	gadget->snpsid=0x33313130U;
	gadget->revision=0x3130U;
	gadget->num_eps=4;
	gadget->hardware_max_speed=USB_SPEED_SUPER_PLUS;
	gadget->gadget.max_speed=USB_SPEED_SUPER;
	gadget->gadget.controller_max_speed=USB_SPEED_SUPER_PLUS;
	gadget->gadget.speed=USB_SPEED_SUPER;
	gadget->gadget.controller_data=gadget;
	spinlock_init(&gadget->lock);
	spinlock_init(&gadget->gadget.state_lock);
	*registers=storage;
	return gadget;
}

void test_dwc3_run_stop_preserves_speed(void){
	uint8_t*registers=NULL;
	dwc3_gadget*gadget=run_stop_test_gadget(&registers);
	uint32_t dcfg=run_stop_test_dcfg(DWC3_DCFG_SUPERSPEED_PLUS,23);
	if(unlikely(!gadget||!registers)){
		check(false,"allocate a DCFG Run/Stop fixture");
		free(gadget);
		free(registers);
		return;
	}
	dwc3_writel(gadget,DWC3_DCFG,dcfg);
	dwc3_writel(gadget,DWC3_DCTL,0);
	dwc3_writel(gadget,DWC3_DSTS,0);
	check(!dwc3_run_stop_locked(gadget,true)&&
	      dwc3_readl(gadget,DWC3_DCFG)==dcfg,
	      "Run/Stop leaves the controller-selected DCFG unchanged");
	gadget->running=true;
	dwc3_writel(gadget,DWC3_DCTL,DWC3_DCTL_RUN_STOP);
	dwc3_writel(gadget,DWC3_DCFG,dcfg);
	check(!dwc3_run_stop_locked(gadget,true)&&
	      dwc3_readl(gadget,DWC3_DCFG)==dcfg&&
	      (dwc3_readl(gadget,DWC3_DCTL)&DWC3_DCTL_RUN_STOP),
	      "an already-running controller keeps its runtime DCFG");
	free(gadget);
	free(registers);
}

void test_dwc3_restart_preserves_speed(void){
	uint8_t*registers=NULL;
	dwc3_gadget*gadget=run_stop_test_gadget(&registers);
	uint32_t dcfg=run_stop_test_dcfg(DWC3_DCFG_SUPERSPEED_PLUS,23);
	if(unlikely(!gadget||!registers)){
		check(false,"allocate a DCFG restart fixture");
		free(gadget);
		free(registers);
		return;
	}
	gadget->active=true;
	gadget->running=true;
	for(unsigned int i=0;i<gadget->num_eps;i++){
		gadget->eps[i].gadget=gadget;
		gadget->eps[i].physical=(uint8_t)i;
		gadget->eps[i].direction_in=i&1U;
	}
	spinlock_init(&gadget->event_lock);
	dwc3_writel(gadget,DWC3_DCFG,dcfg);
	dwc3_writel(gadget,DWC3_DCTL,DWC3_DCTL_RUN_STOP);
	dwc3_writel(gadget,DWC3_DSTS,DWC3_DSTS_DEVCTRLHLT);
	check(!dwc3_run_stop_locked(gadget,false)&&
	      (dwc3_readl(gadget,DWC3_DCFG)&DWC3_DCFG_SPEED_MASK)==DWC3_DCFG_SUPERSPEED_PLUS,
	      "stop before restart keeps the controller-selected speed");
	check(!dwc3_restart_locked(gadget,true)&&
	      (dwc3_readl(gadget,DWC3_DCFG)&DWC3_DCFG_SPEED_MASK)==DWC3_DCFG_SUPERSPEED_PLUS,
	      "command recovery restores the controller-selected speed");
	check(!dwc3_run_stop_locked(gadget,false)&&gadget->running==false&&
	      (dwc3_readl(gadget,DWC3_DCFG)&DWC3_DCFG_SPEED_MASK)==DWC3_DCFG_SUPERSPEED_PLUS,
	      "stop after restart keeps the restored speed");
	dwc3_writel(gadget,DWC3_DSTS,0);
	check(!dwc3_run_stop_locked(gadget,true)&&gadget->running&&
	      (dwc3_readl(gadget,DWC3_DCFG)&DWC3_DCFG_SPEED_MASK)==DWC3_DCFG_SUPERSPEED_PLUS,
	      "start after restart keeps the restored speed");
	free(gadget);
	free(registers);
}

void test_dwc3_restart_caps_speed(void){
	uint8_t*registers=NULL;
	dwc3_gadget*gadget=run_stop_test_gadget(&registers);
	uint32_t dcfg=run_stop_test_dcfg(DWC3_DCFG_SUPERSPEED_PLUS,23);
	if(unlikely(!gadget||!registers)){
		check(false,"allocate a DCFG speed-cap fixture");
		free(gadget);
		free(registers);
		return;
	}
	gadget->active=true;
	gadget->hardware_max_speed=USB_SPEED_HIGH;
	gadget->gadget.controller_max_speed=USB_SPEED_HIGH;
	gadget->gadget.max_speed=USB_SPEED_HIGH;
	for(unsigned int i=0;i<gadget->num_eps;i++){
		gadget->eps[i].gadget=gadget;
		gadget->eps[i].physical=(uint8_t)i;
		gadget->eps[i].direction_in=i&1U;
	}
	spinlock_init(&gadget->event_lock);
	dwc3_writel(gadget,DWC3_DCFG,dcfg);
	dwc3_program_dcfg_locked(gadget);
	check((dwc3_readl(gadget,DWC3_DCFG)&DWC3_DCFG_SPEED_MASK)==DWC3_DCFG_HIGHSPEED,
	      "activation honors a maximum-speed high-speed cap");
	dwc3_writel(gadget,DWC3_DCFG,dcfg);
	check(!dwc3_restart_locked(gadget,false)&&
	      (dwc3_readl(gadget,DWC3_DCFG)&DWC3_DCFG_SPEED_MASK)==DWC3_DCFG_HIGHSPEED,
	      "restart clamps the controller speed to the high-speed cap");
	dcfg=(dcfg&~DWC3_DCFG_SPEED_MASK)|DWC3_DCFG_SPEED_MASK;
	dwc3_writel(gadget,DWC3_DCFG,dcfg);
	check(!dwc3_restart_locked(gadget,false)&&
	      (dwc3_readl(gadget,DWC3_DCFG)&DWC3_DCFG_SPEED_MASK)==DWC3_DCFG_HIGHSPEED,
	      "restart replaces an invalid speed with the configured cap");
	free(gadget);
	free(registers);
}

void test_dwc3_reset_setup_transfer(void){
	test_dwc3_maximum_speed();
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
	gadget->dis_enblslpm=true;
	dwc3_gadget_ops.get_config_params(&gadget->gadget, &params);
	check(params.besl_baseline == USB_DEFAULT_BESL_UNSPECIFIED &&
	      params.besl_deep == USB_DEFAULT_BESL_UNSPECIFIED,
	      "omit BESL recommendations when hardware LPM signaling is disabled");
	hird = 5;
	check(!fdt_delprop(lpm_fdt, 0, "snps,dis_enblslpm_quirk") &&
	      !fdt_setprop(lpm_fdt, 0, "snps,hird-threshold", &hird, sizeof(hird)),
	      "restore the USB2 LPM policy for connect-done");
	gadget->dis_enblslpm=false;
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
	if(offset==DWC3_DCTL&&(value&DWC3_DCTL_CSFTRST)){
		value&=~DWC3_DCTL_CSFTRST;
		*(uint32_t*)(g->base+DWC3_DCFG)=0;
	}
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
	gadget->gadget.max_speed=USB_SPEED_SUPER;
	gadget->gadget.controller_max_speed=USB_SPEED_SUPER_PLUS;
	gadget->hardware_max_speed=USB_SPEED_SUPER_PLUS;
	for(unsigned i=0;i<gadget->num_eps;i++){
		gadget->eps[i].gadget=gadget;
		gadget->eps[i].physical=(uint8_t)i;
		gadget->eps[i].direction_in=i&1U;
	}
	gadget->eps[0].transfer_started=true;
	gadget->eps[0].resource_index=4;
	spinlock_init(&gadget->lock);
	spinlock_init(&gadget->gadget.state_lock);
	dwc3_writel(gadget,DWC3_DCFG,DWC3_DCFG_SUPERSPEED_PLUS);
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
	check((dwc3_readl(gadget,DWC3_DCFG)&DWC3_DCFG_SPEED_MASK)==DWC3_DCFG_SUPERSPEED_PLUS,
	      "command-engine restart recovery keeps the controller-selected speed");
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

/*
 * A connect done that no SETUP follows: due after DWC3_SETUP_WATCH_MS, at
 * most DWC3_SETUP_RECONNECTS times, never after the first SETUP, once
 * disconnected, on a suspended bus or with the watch closed.
 */
static void test_dwc3_setup_watch_claim(void){
	dwc3_gadget*g=zalloc(sizeof(*g));
	uint64_t elapsed=0;
	unsigned attempt=0;
	bool all=true;
	if(!g){
		check(false,"allocate DWC3 SETUP watch state");
		return;
	}
	spinlock_init(&g->lock);
	g->active=true,g->connected=true,g->pullup_wanted=true;
	g->setup_watch_since=1000U;
	g->setup_watch_ms=DWC3_SETUP_WATCH_MS;
	check(!dwc3_setup_watch_claim(g,1000U+DWC3_SETUP_WATCH_MS-1U,&elapsed,&attempt),
	      "no soft reconnect before the SETUP deadline");
	for(unsigned i=1;i<=DWC3_SETUP_RECONNECTS;i++)
		all=all&&dwc3_setup_watch_claim(g,1000U+DWC3_SETUP_WATCH_MS,&elapsed,&attempt)&&
			attempt==i&&elapsed==DWC3_SETUP_WATCH_MS;
	check(all,"a connection with no SETUP is reconnected once per expiry");
	check(!dwc3_setup_watch_claim(g,UINT64_C(1)<<40,&elapsed,&attempt),
	      "soft reconnects stop at their limit");
	g->setup_reconnects=0;
	g->setup_seen=true;
	check(!dwc3_setup_watch_claim(g,UINT64_C(1)<<40,&elapsed,&attempt),
	      "a host that sent a SETUP is never reconnected");
	g->setup_seen=false,g->connected=false;
	check(!dwc3_setup_watch_claim(g,UINT64_C(1)<<40,&elapsed,&attempt),
	      "a disconnected controller is not reconnected");
	g->connected=true,g->suspended=true;
	check(!dwc3_setup_watch_claim(g,UINT64_C(1)<<40,&elapsed,&attempt),
	      "a suspended bus is not reconnected");
	g->suspended=false,g->setup_watch_closed=true;
	check(!dwc3_setup_watch_claim(g,UINT64_C(1)<<40,&elapsed,&attempt),
	      "a closed SETUP watch does not reconnect");
	free(g);
}

static unsigned watch_pullups;
static bool watch_pullup_values[4];
static bool watch_pullup_locked;
static bool watch_unbind_when_off;

static int watch_pullup(usb_gadget*gadget,bool connected){
	if(watch_pullups<ARRAY_SIZE(watch_pullup_values))watch_pullup_values[watch_pullups]=connected;
	watch_pullups++;
	watch_pullup_locked&=mutex_is_locked(&gadget->lock);
	/* an unbind that starts while the pull-up is off, not taking the core lock */
	if(!connected&&watch_unbind_when_off){
		spinlock_lock(&gadget->state_lock);
		gadget->started=false;
		spinlock_unlock(&gadget->state_lock);
	}
	return 0;
}

static const usb_gadget_ops watch_ops={.pullup=watch_pullup};

static void watch_setup_after_claim(dwc3_gadget*g){
	uintn_t flags=spinlock_lock_irqsave(&g->lock);
	dwc3_setup_watch_seen_locked(g);
	spinlock_unlock_irqrestore(&g->lock,flags);
}

static dwc3_gadget*watch_stopped;
static bool watch_stopped_pending;

static void watch_stop_seen(dwc3_gadget*g){
	watch_stopped=g;
	watch_stopped_pending=delayed_work_pending(&g->setup_watch);
}

/* The timer's reconnect goes through the gadget core and its lock. */
static void test_dwc3_setup_watch_core(void){
	dwc3_gadget*g=zalloc(sizeof(*g));
	struct device dev={0};
	if(!g){
		check(false,"allocate DWC3 SETUP watch core state");
		return;
	}
	spinlock_init(&g->lock);
	spinlock_init(&g->gadget.state_lock);
	mutex_init(&g->gadget.lock,"dwc3-watch-test");
	g->dev=&dev;
	g->gadget.ops=&watch_ops;
	g->gadget.controller_data=g;
	g->gadget.registered=g->gadget.started=g->gadget.connected=true;
	g->active=g->connected=g->pullup_wanted=g->bound=true;
	dwc3_setup_watch_init(g);
	g->setup_watch_since=1000U;
	watch_pullups=0,watch_pullup_locked=true,watch_unbind_when_off=false;
	dwc3_setup_watch_fire(g,1000U+DWC3_SETUP_WATCH_MS);
	check(watch_pullups==2&&!watch_pullup_values[0]&&watch_pullup_values[1]&&
	      watch_pullup_locked&&g->gadget.connected&&g->setup_reconnects==1,
	      "a soft reconnect drops and restores the pull-up under the gadget core lock");
	watch_pullups=0,watch_unbind_when_off=true;
	dwc3_setup_watch_fire(g,1000U+DWC3_SETUP_WATCH_MS);
	check(watch_pullups==1&&!watch_pullup_values[0]&&!g->gadget.connected,
	      "an unbind during the soft disconnect leaves the pull-up off");
	watch_pullups=0;
	g->gadget.started=true;
	dwc3_setup_watch_fire(g,1000U+DWC3_SETUP_WATCH_MS);
	check(!watch_pullups,"a gadget the core sees disconnected is not reconnected");
	/* a SETUP that lands after the claim, before the pull-down */
	g->gadget.connected=true,g->setup_reconnects=0,g->setup_seen=false;
	watch_pullups=0,watch_unbind_when_off=false;
	dwc3_setup_watch_claimed_hook=watch_setup_after_claim;
	dwc3_setup_watch_fire(g,1000U+DWC3_SETUP_WATCH_MS);
	dwc3_setup_watch_claimed_hook=NULL;
	check(!watch_pullups&&g->gadget.connected&&g->setup_seen,
	      "a SETUP after the claim cancels the soft reconnect");
	/* the timer itself: a short watch fires through the work item */
	g->setup_seen=false,g->setup_reconnects=0,watch_pullups=0;
	g->setup_watch_ms=20U;
	uintn_t flags=spinlock_lock_irqsave(&g->lock);
	dwc3_setup_watch_arm_locked(g);
	spinlock_unlock_irqrestore(&g->lock,flags);
	for(unsigned i=0;i<100&&watch_pullups<2;i++)task_msleep(10);
	check(watch_pullups==2&&g->setup_reconnects==1,"the SETUP watch timer runs the soft reconnect");
	/* unbind: the core calls udc_stop without its lock; the watch stops there */
	g->setup_watch_ms=DWC3_SETUP_WATCH_MS,g->setup_seen=false;
	flags=spinlock_lock_irqsave(&g->lock);
	dwc3_setup_watch_arm_locked(g);
	spinlock_unlock_irqrestore(&g->lock,flags);
	g->active=false;
	watch_stopped=NULL;
	dwc3_setup_watch_stopped_hook=watch_stop_seen;
	bool pending=delayed_work_pending(&g->setup_watch);
	(void)dwc3_gadget_ops.udc_stop(&g->gadget);
	check(pending&&watch_stopped==g&&!watch_stopped_pending&&g->setup_watch_closed,
	      "an unbind stops the SETUP watch and waits for it");
	/* an unbind that gives up (activation in progress) keeps the binding: watch again */
	g->active=true,g->activating=true,g->bound=true,g->pullup_wanted=true;
	g->connected=true,g->setup_seen=false,g->setup_reconnects=0;
	int busy=dwc3_gadget_ops.udc_stop(&g->gadget);
	g->activating=false;
	check(busy==EBUSY&&!g->setup_watch_closed&&delayed_work_pending(&g->setup_watch),
	      "an unbind that fails reopens and re-arms the SETUP watch");
	dwc3_setup_watch_stopped_hook=NULL;
	dwc3_setup_watch_stop(g);
	watch_stopped=NULL;
	dwc3_setup_watch_stopped_hook=NULL;
	free(g);
}

/* destroy frees the controller: the watch must be stopped first */
static void test_dwc3_setup_watch_destroy(void){
	dwc3_gadget*g=zalloc(sizeof(*g));
	if(!g){
		check(false,"allocate DWC3 SETUP watch destroy state");
		return;
	}
	spinlock_init(&g->lock);
	spinlock_init(&g->gadget.state_lock);
	dwc3_setup_watch_init(g);
	(void)mod_delayed_work(system_wq,&g->setup_watch,DWC3_SETUP_WATCH_MS);
	watch_stopped=NULL;
	dwc3_setup_watch_stopped_hook=watch_stop_seen;
	int r=dwc3_gadget_destroy(g);
	dwc3_setup_watch_stopped_hook=NULL;
	check(!r&&watch_stopped==g&&!watch_stopped_pending,"destroy stops the SETUP watch before it frees the controller");
	watch_stopped=NULL;
}

/* Connect done, SETUP, reset, disconnect, suspend: the real event paths. */
static void test_dwc3_setup_watch_events(void){
	dwc3_gadget*g=zalloc(sizeof(*g));
	uint8_t*registers=zalloc(DWC3_DEPCMD(4)+sizeof(uint32_t));
	uint8_t*setup=zalloc(DWC3_SETUP_BUFFER_SIZE);
	usb_ctrlrequest*control=zalloc(sizeof(*control));
	dwc3_trb ep0_trbs[2]={0};
	struct device dev={0};
	uintn_t flags;
	if(!g||!registers||!setup||!control){
		check(false,"allocate DWC3 SETUP watch event state");
		goto out;
	}
	g->base=registers;
	g->length=DWC3_DEPCMD(4)+sizeof(uint32_t);
	g->write_reg=reset_write_reg;
	g->dev=&dev;
	g->num_eps=4U;
	g->active=g->running=g->pullup_wanted=true;
	g->ep0_state=DWC3_EP0_SETUP;
	g->ep0_trbs=ep0_trbs;
	g->ep0_trbs_dma=0x12340000;
	g->setup_buffer=setup;
	g->control=control;
	control->bRequestType=USB_DIR_OUT|USB_TYPE_STANDARD|USB_RECIP_DEVICE;
	control->bRequest=USB_REQ_SET_ADDRESS;
	control->wValue=usb_cpu_to_le16(5);
	for(unsigned i=0;i<g->num_eps;i++){
		g->eps[i].gadget=g;
		g->eps[i].physical=(uint8_t)i;
		g->eps[i].direction_in=i&1U;
	}
	spinlock_init(&g->lock);
	spinlock_init(&g->gadget.state_lock);
	dwc3_setup_watch_init(g);
	dwc3_writel(g,DWC3_DSTS,DWC3_DSTS_HIGHSPEED);
	dwc3_device_event(g,DWC3_DEVICE_EVENT_CONNECT_DONE,0);
	check(g->connected&&delayed_work_pending(&g->setup_watch),"connect done arms the SETUP watch");
	g->eps[0].transfer_started=true;
	ep0_trbs[0].ctrl=DWC3_TRBCTL_CONTROL_SETUP;
	dwc3_process_event(g,DWC3_DEPEVT_XFERCOMPLETE<<6);
	check(g->setup_seen&&!delayed_work_pending(&g->setup_watch),"the first SETUP cancels the SETUP watch");
	g->setup_reconnects=DWC3_SETUP_RECONNECTS;
	dwc3_device_event(g,DWC3_DEVICE_EVENT_DISCONNECT,0);
	check(!g->setup_seen&&!g->setup_reconnects&&!delayed_work_pending(&g->setup_watch),
	      "a disconnect clears the SETUP watch and its tries");
	dwc3_device_event(g,DWC3_DEVICE_EVENT_RESET,0);
	dwc3_writel(g,DWC3_DSTS,DWC3_DSTS_HIGHSPEED);
	dwc3_device_event(g,DWC3_DEVICE_EVENT_CONNECT_DONE,0);
	check(delayed_work_pending(&g->setup_watch),"a connection after an enumerated one is watched again");
	g->eps[0].transfer_started=true;
	ep0_trbs[0].ctrl=DWC3_TRBCTL_CONTROL_SETUP;
	g->ep0_state=DWC3_EP0_SETUP;
	dwc3_process_event(g,DWC3_DEPEVT_XFERCOMPLETE<<6);
	g->setup_watch_since=0;
	dwc3_device_event(g,DWC3_DEVICE_EVENT_RESET,0);
	check(!g->setup_seen&&g->setup_watch_since&&delayed_work_pending(&g->setup_watch),
	      "a bus reset with no SETUP after it starts the SETUP watch again");
	dwc3_device_event(g,DWC3_DEVICE_EVENT_SUSPEND,DWC3_LINK_STATE_U3);
	g->setup_watch_since=0;
	dwc3_device_event(g,DWC3_DEVICE_EVENT_WAKEUP,DWC3_LINK_STATE_U0);
	check(!g->suspended&&g->setup_watch_since&&delayed_work_pending(&g->setup_watch),
	      "a resume starts the SETUP watch again");
	/* a deactivate whose controller never halts gives up: watch again */
	g->setup_seen=false;
	int stopped=dwc3_gadget_deactivate(g);
	check(stopped&&g->active&&!g->stopping&&!g->setup_watch_closed&&delayed_work_pending(&g->setup_watch),
	      "a deactivate that fails reopens and re-arms the SETUP watch");
	/* deactivate, unbind and destroy close the watch before they wait for it */
	dwc3_setup_watch_stop(g);
	dwc3_device_event(g,DWC3_DEVICE_EVENT_RESET,0);
	dwc3_writel(g,DWC3_DSTS,DWC3_DSTS_HIGHSPEED);
	dwc3_device_event(g,DWC3_DEVICE_EVENT_CONNECT_DONE,0);
	check(g->connected&&!delayed_work_pending(&g->setup_watch),
	      "a connect done after the watch is stopped does not re-arm it");
	flags=spinlock_lock_irqsave(&g->lock);
	dwc3_setup_watch_open_locked(g);
	g->stopping=true;
	dwc3_setup_watch_arm_locked(g);
	g->stopping=false;
	spinlock_unlock_irqrestore(&g->lock,flags);
	check(!delayed_work_pending(&g->setup_watch),"a stopping controller does not arm the SETUP watch");
	dwc3_setup_watch_stop(g);
out:
	free(control);
	free(setup);
	free(registers);
	free(g);
}

void test_dwc3_setup_watch(void){
	test_dwc3_setup_watch_claim();
	test_dwc3_setup_watch_core();
	test_dwc3_setup_watch_destroy();
	test_dwc3_setup_watch_events();
}
