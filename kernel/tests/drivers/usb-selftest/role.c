/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"usb-selftest-private.h"
#include"../../../drivers/usb/dwc3/dwc3-host/dwc3-host.h"
#include<libfdt.h>
#include<kernel/core/of-tree.h>
#include<kernel/core/irq.h>

typedef struct usb_role_test_state{
	usb_role role;
	int orientation;
}usb_role_test_state;

static int usb_role_test_set(usb_role_switch*sw,usb_role role){
	usb_role_test_state*state=usb_role_switch_get_drvdata(sw);
	if(unlikely(!state))return EINVAL;
	state->role=role;
	return 0;
}

static usb_role usb_role_test_get(usb_role_switch*sw){
	usb_role_test_state*state=usb_role_switch_get_drvdata(sw);
	return state?state->role:USB_ROLE_NONE;
}

static int usb_role_test_orientation(usb_role_switch*sw){
	usb_role_test_state*state=usb_role_switch_get_drvdata(sw);
	return state?state->orientation:-1;
}

static bool usb_role_test_delprop(fdt tree,int node,const char*name){
	return fdt_delprop(tree,node,name)>=0||fdt_getprop(tree,node,name,NULL)==NULL;
}

static bool usb_role_test_mode(fdt tree,int node,const char*mode){
	return mode?fdt_setprop_string(tree,node,"dr_mode",mode)>=0:
		usb_role_test_delprop(tree,node,"dr_mode");
}

static bool usb_role_test_bool(fdt tree,int node,const char*name,bool value){
	return value?fdt_setprop(tree,node,name,NULL,0)>=0:
		usb_role_test_delprop(tree,node,name);
}

static void usb_role_test_expect(
	device*dev,uint32_t hwparams0,bool have_hwparams,
	usb_role want_role,bool want_dynamic,bool want_legacy,const char*what
){
	usb_role role=USB_ROLE_NONE;
	bool dynamic=true,legacy=true;
	int r=dwc3_get_initial_role(dev,hwparams0,have_hwparams,&role,&dynamic,&legacy);
	check(r==0&&role==want_role&&dynamic==want_dynamic&&legacy==want_legacy,what);
}

static void usb_role_test_expect_error(
	device*dev,uint32_t hwparams0,int want,const char*what
){
	usb_role role=USB_ROLE_NONE;
	bool dynamic=false,legacy=false;
	int r=dwc3_get_initial_role(dev,hwparams0,true,&role,&dynamic,&legacy);
	check(r==want,what);
}

static int usb_role_test_build_fdt(fdt tree,size_t size,int*provider_node,int*wrapper_node,int*dwc3_node){
	const fdt32_t extcon[]={cpu_to_fdt32(0x100U),cpu_to_fdt32(0x100U)};
	int root;
	int r;
	if(unlikely(!tree||!size||!provider_node||!wrapper_node||!dwc3_node))return EINVAL;
	if((r=fdt_create_empty_tree(tree,(int)size))<0)return r;
	if((root=fdt_path_offset(tree,"/"))<0)return root;
	if(fdt_add_subnode(tree,root,"ssusb@a600000")<0)return EIO;
	if(fdt_add_subnode(tree,root,"qcom,usb-pdphy@1700")<0)return EIO;
	*provider_node=fdt_path_offset(tree,"/qcom,usb-pdphy@1700");
	*wrapper_node=fdt_path_offset(tree,"/ssusb@a600000");
	if(*provider_node<0||*wrapper_node<0)return EIO;
	if(
		fdt_setprop_string(tree,*provider_node,"compatible","qcom,qpnp-pdphy")<0||
		fdt_setprop_u32(tree,*provider_node,"phandle",0x100U)<0
	)return EIO;
	*wrapper_node=fdt_path_offset(tree,"/ssusb@a600000");
	if(
		*wrapper_node<0||fdt_setprop_string(tree,*wrapper_node,"compatible","qcom,dwc-usb3-msm")<0||
		fdt_setprop(tree,*wrapper_node,"extcon",extcon,sizeof(extcon))<0||
		fdt_add_subnode(tree,*wrapper_node,"dwc3@a600000")<0
	)return EIO;
	*dwc3_node=fdt_path_offset(tree,"/ssusb@a600000/dwc3@a600000");
	if(*dwc3_node<0||fdt_setprop_string(tree,*dwc3_node,"compatible","snps,dwc3")<0)return EIO;
	return 0;
}

static void usb_role_test_deferred(device*wrapper,device*child){
	const driver*drv=driver_find_by_id("dwc3-host");
	fdt tree=device_get_fdt(child);
	char path[128];
	uint8_t*regs=zalloc(DWC3_GHWPARAMS0+sizeof(uint32_t));
	device_mem memory={.base=(uintptr_t)regs,.length=DWC3_GHWPARAMS0+sizeof(uint32_t)};
	void*data=drv?zalloc(drv->data_size):NULL;

	check(drv&&regs&&data,"allocate a RAM-backed DWC3 deferred probe");
	if(!drv||!regs||!data)goto out;
	/* Keep the extcon wrapper without unrelated Qualcomm clock/IRQ setup. */
	if(fdt_setprop_string(tree,wrapper->of.node,"compatible","simple-bus")){
		check(false,"isolate the connector lookup from wrapper hardware");
		goto out;
	}
	child->of.node=fdt_path_offset(tree,"/ssusb@a600000/dwc3@a600000");
	child->res=&memory;
	child->data=data;
	spinlock_init(&child->lock);
	child->probe_running=true;
	check(drv->probe(child)==EPROBE_DEFER,"DWC3 defers until its wrapper extcon is registered");
	child->probe_running=false;
	check(child->defer_reason&&!strcmp(child->defer_reason,"extcon")&&
		!of_node_full_name(&child->defer_node,path,sizeof(path))&&
		!strcmp(path,"/qcom,usb-pdphy@1700"),
		"DWC3 reports the exact wrapper extcon supplier path");
	check(!((dwc3_host*)data)->resources_ready&&!child->remove_pending,
		"a deferred connector releases the controller resources");
	check(!fdt_setprop_string(tree,wrapper->of.node,"compatible","qcom,dwc-usb3-msm"),
		"restore the Qualcomm wrapper binding");
	child->of.node=fdt_path_offset(tree,"/ssusb@a600000/dwc3@a600000");
out:
	child->res=NULL;
	child->data=NULL;
	free(data);
	free(regs);
}

static void usb_role_test_mask(irq_data*data){
	(void)data;
}

static void usb_role_test_gadget_unbind(usb_gadget*gadget){
	(void)gadget;
}

static int usb_role_test_gadget_setup(usb_gadget*gadget,const usb_ctrlrequest*request){
	(void)gadget;
	(void)request;
	return ENOTSUP;
}

static bool usb_role_test_wait_for_gadget(dwc3_host*host){
	for(unsigned i=0;i<200;i++){
		bool active;
		if(mutex_lock_uninterruptible(&host->role_lock)!=0)return false;
		active=host->gadget_active&&host->current_role==USB_ROLE_DEVICE;
		mutex_unlock(&host->role_lock);
		if(active)return true;
		task_msleep(10);
	}
	return false;
}

static void test_dwc3_role_switch_probe(void){
	const driver*drv=driver_find_by_id("dwc3-host");
	uint8_t*regs=zalloc(0x10000),*storage=zalloc(4096);
	dwc3_host*host=drv?zalloc(drv->data_size):NULL;
	fdt tree=storage;
	device_mem memory={.base=(uintptr_t)regs,.length=0x10000};
	device wrapper={.id="usb-role-fixture-wrapper",.status=DEVICE_STARTED};
	device dev={.id="dwc3-role-fixture",.res=&memory,.data=host,.status=DEVICE_PROBING,.parent=&wrapper};
	device connector={.id="usb-role-fixture-connector",.status=DEVICE_STARTED};
	usb_role_test_state state={.role=USB_ROLE_NONE,.orientation=-1};
	usb_role_switch_desc desc={.set=usb_role_test_set,.get=usb_role_test_get,.driver_data=&state};
	usb_role_switch*sw=NULL;
	irq_chip chip={.name="usb-role-fixture",.enable=usb_role_test_mask,.disable=usb_role_test_mask};
	irq_domain*domain=NULL;
	usb_gadget_driver gadget_driver={
		.name="dwc3-role-fixture",.udc_name="dwc3-role-fixture-gadget",.max_speed=USB_SPEED_HIGH,
		.bind=dwc3_test_role_gadget_bind,.unbind=usb_role_test_gadget_unbind,.setup=usb_role_test_gadget_setup,
	};
	const fdt32_t irq[]={cpu_to_fdt32(2U),cpu_to_fdt32(1U)};
	int node,r;
	bool ready;

	ready=host&&regs&&tree&&!fdt_create_empty_tree(tree,4096)&&
		fdt_add_subnode(tree,0,"connector")>=0&&fdt_add_subnode(tree,0,"interrupt-controller")>=0;
	if(ready){
		node=fdt_path_offset(tree,"/connector");
		ready=!fdt_setprop_u32(tree,node,"phandle",1);
		node=fdt_path_offset(tree,"/interrupt-controller");
		ready=ready&&!fdt_setprop_u32(tree,node,"phandle",2)&&!fdt_setprop_u32(tree,node,"#interrupt-cells",1);
		node=fdt_add_subnode(tree,0,"wrapper");
		ready=ready&&node>=0&&!fdt_setprop_u32(tree,node,"extcon",1)&&fdt_add_subnode(tree,node,"controller")>=0;
		node=fdt_path_offset(tree,"/wrapper/controller");
		ready=ready&&node>=0&&!fdt_setprop(tree,node,"usb-role-switch",NULL,0)&&
			!fdt_setprop(tree,node,"interrupts-extended",irq,sizeof(irq));
	}
	check(ready,"build a RAM-backed DWC3 role switch with extcon on its parent");
	if(!ready)goto out;
	dev.of=(of_node){.fdt=&tree,.node=fdt_path_offset(tree,"/wrapper/controller")};
	wrapper.of=(of_node){.fdt=&tree,.node=fdt_path_offset(tree,"/wrapper")};
	node=fdt_path_offset(tree,"/interrupt-controller");
	domain=irq_domain_create(chip.name,tree,node,4,&chip,NULL,NULL,NULL,0);
	r=usb_gadget_register_driver(&gadget_driver);
	check(domain&&!r,"register the fake interrupt domain and gadget driver");
	if(!domain||r)goto out;
	spinlock_init(&dev.lock);
	mmio_write32(regs+DWC3_GSNPSID,0x33313130U);
	mmio_write32(regs+DWC3_VER_NUMBER,DWC31_REVISION_190A);
	mmio_write32(regs+DWC3_GHWPARAMS0,DWC3_GHWPARAMS0_MODE_DRD|(64U<<24));
	dwc3_test_role_gadget_regs(regs);
	dwc3_test_emulate_device_reset(&dev);
	r=drv->probe(&dev);
	check(!r&&host->gadget_active&&host->current_role==USB_ROLE_DEVICE,
		"start as a gadget when the child role switch takes precedence over the wrapper extcon");
	if(!r){
		dev.status=DEVICE_STARTED;
		sw=usb_role_switch_get(&dev);
		check(sw&&usb_role_switch_get_role(sw)==USB_ROLE_DEVICE,"publish the active gadget role");
		check(sw&&!usb_role_switch_set_role(sw,USB_ROLE_NONE)&&usb_role_switch_get_role(sw)==USB_ROLE_NONE,
			"allow an explicit none role after starting as a gadget");
		check(!drv->remove(&dev),"remove DWC3 and its published role switch");
		usb_role_switch_put(sw);
		sw=NULL;
	}
	dev.status=DEVICE_PROBING;
	r=usb_role_switch_register(&dev,&desc,&sw);
	check(!r,"reserve the DWC3 role provider's node with a conflicting switch");
	if(!r){
		errno=ENOMEM;
		r=drv->probe(&dev);
		check(r==EEXIST&&!host->gadget_active&&!host->resources_ready&&!dev.remove_pending,
			"reject a permanent role-switch conflict and roll back the gadget");
		if(!r)check(!drv->remove(&dev),"clean up a controller that accepted a conflicting provider");
		usb_role_switch_unregister(sw);
		sw=NULL;
	}
	/* Leave the registered IRQ domain's node offset in place. */
	r=fdt_nop_property(tree,dev.of.node,"usb-role-switch");
	check(!r,"select the wrapper extcon as the DWC3 role source");
	if(!r){
		connector.of=(of_node){.fdt=&tree,.node=fdt_path_offset(tree,"/connector")};
		r=usb_role_switch_register(&connector,&desc,&sw);
		check(!r,"register the extcon provider with no attached cable");
	}
	if(!r){
		/* A stopped DMA device rejects the allocations for an inactive gadget. */
		__atomic_store_n(&dev.dma_stopped,true,__ATOMIC_RELEASE);
		r=drv->probe(&dev);
		log_info("DWC3 initial-none fixture probe returned %d at role %s",r,usb_role_string(host->current_role));
		check(!r&&host->role_initialized&&host->current_role==USB_ROLE_NONE&&!host->gadget,
			"probe DWC3 in none without allocating an inactive gadget");
		__atomic_store_n(&dev.dma_stopped,false,__ATOMIC_RELEASE);
		if(!r){
			dev.status=DEVICE_STARTED;
			check(!usb_role_switch_set_role(sw,USB_ROLE_DEVICE)&&usb_role_test_wait_for_gadget(host),
				"start the gadget when the extcon later requests device");
			check(!drv->remove(&dev),"remove DWC3 after the extcon starts the gadget");
		}
		usb_role_switch_unregister(sw);
	}
	dwc3_test_emulate_device_reset(NULL);
out:
	if(gadget_driver.registered)check(!usb_gadget_unregister_driver(&gadget_driver),"unregister the fixture gadget driver");
	if(domain){
		(void)irq_domain_dispose_mappings(domain);
		(void)irq_domain_remove(domain);
	}
	free(host);
	free(regs);
	free(storage);
}

static void test_dwc3_global_lpm(void)
{
	static const struct {
		uint32_t id;
		uint32_t expected;
	} cases[] = {
		{ 0x5533240a, 0 },
		{ 0x5533250a, 0 },
		{ 0x5533289a, 0 },
		{ 0x5533290a, BIT(24) },
		{ 0x5533300a, BIT(24) | BIT(31) },
		{ 0x33313130, BIT(24) | BIT(31) },
		{ 0x33323130, BIT(24) | BIT(31) },
	};
	void *storage = zalloc(1024);
	fdt tree = storage;
	fdt holder = tree;
	device dev = { .of = { .fdt = &holder } };
	uint8_t *registers = zalloc(DWC3_GSNPSID + sizeof(uint32_t));
	uint32_t original = 0x1808;

	check(registers && storage, "allocate native global-control registers and properties");
	if (!registers || !storage)
		goto out;
	if (fdt_create_empty_tree(tree, 1024))
		goto out;
	dev.of.node = fdt_path_offset(tree, "/");
	for (unsigned int quirks = 0; quirks < 2; quirks++) {
		check(usb_role_test_bool(tree, dev.of.node,
					 "snps,dis-tx-ipgap-linecheck-quirk", quirks) &&
		      usb_role_test_bool(tree, dev.of.node,
					 "snps,parkmode-disable-ss-quirk", quirks),
		      "set global-control quirk properties independently of L1 support");
		for (unsigned int i = 0; i < ARRAY_SIZE(cases); i++) {
			uint32_t expected = original | cases[i].expected;

			if (quirks && cases[i].id != 0x5533240a)
				expected |= DWC3_GUCTL1_TX_IPGAP_DIS |
					DWC3_GUCTL1_PARKMODE_DISABLE_SS;
			mmio_write32(registers + DWC3_GSNPSID, cases[i].id);
			mmio_write32(registers + DWC3_GUCTL1, original);
			dwc3_setup_global_control(&dev, registers);
			check(mmio_read32(registers + DWC3_GUCTL1) == expected,
			      "preserve full global-control policy at each revision boundary");
		}
	}
out:
	free(registers);
	free(storage);
}

void test_usb_role_binding(void){
	usb_role_test_state state={.role=USB_ROLE_NONE,.orientation=1};
	usb_role_switch_desc desc={
		.name="qcom-pdphy-selftest",
		.set=usb_role_test_set,
		.get=usb_role_test_get,
		.get_orientation=usb_role_test_orientation,
		.driver_data=&state,
	};
	void*storage=zalloc(16384);
	fdt tree=storage;
	fdt holder=tree;
	device provider={.id="qcom,usb-pdphy@1700",.status=DEVICE_STARTED};
	device wrapper={.id="ssusb@a600000",.status=DEVICE_STARTED};
	device child={.id="dwc3@a600000",.status=DEVICE_STARTED,.parent=&wrapper};
	usb_role_switch*provider_switch=NULL;
	usb_role_switch*consumer_switch=NULL;
	bool device_mode=false;
	int provider_node;
	int wrapper_node;
	int dwc3_node;
	int r;
	test_dwc3_global_lpm();
	test_dwc3_role_switch_probe();
	if(unlikely(!storage)){
		check(false,"allocate the DWC3 legacy-role FDT");
		return;
	}
	r=usb_role_test_build_fdt(tree,16384,&provider_node,&wrapper_node,&dwc3_node);
	check(r==0,"build the SDM845 legacy DWC3 extcon binding");
	if(r)goto out;
	provider.of=(of_node){.fdt=&holder,.node=provider_node};
	wrapper.of=(of_node){.fdt=&holder,.node=wrapper_node};
	child.of=(of_node){.fdt=&holder,.node=dwc3_node};
	usb_role_test_deferred(&wrapper,&child);
	check(!usb_role_switch_register(&provider,&desc,&provider_switch),"register the QPNP PD PHY role provider");
	if(!provider_switch)goto out;
	errno=ENOMEM;
	check(usb_role_switch_register(&provider,&desc,&consumer_switch)==EEXIST&&!consumer_switch,
		"return EEXIST for a duplicate provider despite stale ENOMEM");
	errno=ENOMEM;
	check(usb_role_switch_register(NULL,&desc,&consumer_switch)==EINVAL&&!consumer_switch,
		"return EINVAL for an invalid provider despite stale ENOMEM");
	consumer_switch=usb_role_switch_get(&wrapper);
	check(consumer_switch==provider_switch,"resolve the DWC3 parent extcon to its QPNP PD PHY role provider");
	usb_role_test_expect(
		&child,0,false,USB_ROLE_DEVICE,true,true,
		"treat a downstream DWC3 child without dr_mode as a dynamic legacy-extcon port"
	);
	check(
		qcom_dwc3_legacy_child_device_mode(&wrapper,&device_mode)==0&&device_mode,
		"enable the legacy wrapper VBUS override when the child has no dr_mode"
	);
	if(!usb_role_test_mode(tree,dwc3_node,"host"))goto malformed;
	usb_role_test_expect(&child,0,false,USB_ROLE_HOST,false,false,"honor a fixed DWC3 host role");
	check(
		qcom_dwc3_legacy_child_device_mode(&wrapper,&device_mode)==0&&!device_mode,
		"disable the legacy wrapper VBUS override only for an explicit host mode"
	);
	if(!usb_role_test_mode(tree,dwc3_node,"peripheral"))goto malformed;
	usb_role_test_expect(&child,0,false,USB_ROLE_DEVICE,false,false,"honor a fixed DWC3 peripheral role");
	check(
		qcom_dwc3_legacy_child_device_mode(&wrapper,&device_mode)==0&&device_mode,
		"enable the legacy wrapper VBUS override for an explicit peripheral mode"
	);
	if(!usb_role_test_mode(tree,dwc3_node,"otg"))goto malformed;
	usb_role_test_expect(
		&child,0,false,USB_ROLE_DEVICE,true,true,
		"connect a downstream DWC3 OTG role to its parent extcon"
	);
	check(
		qcom_dwc3_legacy_child_device_mode(&wrapper,&device_mode)==0&&device_mode,
		"enable the legacy wrapper VBUS override for an explicit OTG mode"
	);
	if(!usb_role_test_mode(tree,dwc3_node,"invalid-mode"))goto malformed;
	usb_role_test_expect(
		&child,0,false,USB_ROLE_DEVICE,true,true,
		"treat an unknown dr_mode string like Linux UNKNOWN instead of rejecting it"
	);
	check(
		qcom_dwc3_legacy_child_device_mode(&wrapper,&device_mode)==0&&device_mode,
		"keep the legacy wrapper VBUS override for an unknown dr_mode string"
	);
	if(!usb_role_test_mode(tree,dwc3_node,NULL)||
	   !usb_role_test_bool(tree,dwc3_node,"usb-role-switch",true))goto malformed;
	usb_role_test_expect(
		&child,0,false,USB_ROLE_DEVICE,true,false,
		"prefer usb-role-switch over a legacy extcon and default it to device"
	);
	if(!usb_role_test_bool(tree,dwc3_node,"role-switch-default-mode",false)||
	   fdt_setprop_string(tree,dwc3_node,"role-switch-default-mode","host")<0)goto malformed;
	usb_role_test_expect(
		&child,0,false,USB_ROLE_HOST,true,false,
		"honor role-switch-default-mode host for a dual-role DWC3 child"
	);
	usb_role_test_expect(
		&child,DWC3_GHWPARAMS0_MODE_GADGET,true,USB_ROLE_DEVICE,true,false,
		"keep the role switch while forcing peripheral on a gadget-only core"
	);
	if(fdt_setprop_string(tree,dwc3_node,"role-switch-default-mode","invalid-mode")<0)goto malformed;
	usb_role_test_expect(
		&child,0,false,USB_ROLE_DEVICE,true,false,
		"fall back to peripheral for an unknown role-switch-default-mode"
	);
	if(!usb_role_test_mode(tree,dwc3_node,"host")||
	   !usb_role_test_bool(tree,dwc3_node,"role-switch-default-mode",false))goto malformed;
	usb_role_test_expect(
		&child,0,false,USB_ROLE_HOST,false,false,
		"keep an explicit host dr_mode static even with usb-role-switch"
	);
	if(!usb_role_test_mode(tree,dwc3_node,"peripheral"))goto malformed;
	usb_role_test_expect(
		&child,0,false,USB_ROLE_DEVICE,false,false,
		"keep an explicit peripheral dr_mode static even with usb-role-switch"
	);
	usb_role_test_expect_error(
		&child,DWC3_GHWPARAMS0_MODE_HOST,EINVAL,
		"reject an explicit peripheral dr_mode on a host-only GHWPARAMS0 core"
	);
	if(!usb_role_test_mode(tree,dwc3_node,NULL)||
	   !usb_role_test_bool(tree,dwc3_node,"usb-role-switch",false)||
	   !usb_role_test_delprop(tree,wrapper_node,"extcon"))goto malformed;
	dwc3_node=fdt_path_offset(tree,"/ssusb@a600000/dwc3@a600000");
	if(dwc3_node<0)goto malformed;
	child.of.node=dwc3_node;
	usb_role_test_expect(
		&child,0,false,USB_ROLE_DEVICE,false,false,
		"default a DWC3 without dr_mode, extcon or role switch to peripheral"
	);
	if(fdt_setprop_string(tree,dwc3_node,"role-switch-default-mode","host")<0)goto malformed;
	usb_role_test_expect(
		&child,0,false,USB_ROLE_DEVICE,false,false,
		"ignore role-switch-default-mode without usb-role-switch"
	);
	if(!usb_role_test_bool(tree,dwc3_node,"role-switch-default-mode",false))goto malformed;
	usb_role_test_expect(
		&child,DWC3_GHWPARAMS0_MODE_DRD,true,USB_ROLE_DEVICE,false,false,
		"keep the DT role when GHWPARAMS0 reports a DRD core"
	);
	usb_role_test_expect(
		&child,DWC3_GHWPARAMS0_MODE_GADGET,true,USB_ROLE_DEVICE,false,false,
		"force peripheral for a gadget-only GHWPARAMS0 core"
	);
	usb_role_test_expect(
		&child,DWC3_GHWPARAMS0_MODE_HOST,true,USB_ROLE_HOST,false,false,
		"force host for a host-only GHWPARAMS0 core"
	);
	if(!usb_role_test_bool(tree,dwc3_node,"usb-role-switch",true))goto malformed;
	usb_role_test_expect(
		&child,DWC3_GHWPARAMS0_MODE_HOST,true,USB_ROLE_HOST,true,false,
		"keep role-switch mediation when GHWPARAMS0 only supports host"
	);
	usb_role_test_expect(
		&child,DWC3_GHWPARAMS0_MODE_GADGET,true,USB_ROLE_DEVICE,true,false,
		"keep role-switch mediation when GHWPARAMS0 only supports gadget"
	);
	usb_role_test_expect(
		&child,DWC3_GHWPARAMS0_MODE_DRD,true,USB_ROLE_DEVICE,true,false,
		"keep role-switch mediation when GHWPARAMS0 reports a DRD core"
	);
	if(!usb_role_test_mode(tree,dwc3_node,"host"))goto malformed;
	usb_role_test_expect(
		&child,DWC3_GHWPARAMS0_MODE_HOST,true,USB_ROLE_HOST,false,false,
		"keep a host dr_mode static on a host-only core"
	);
	usb_role_test_expect_error(
		&child,DWC3_GHWPARAMS0_MODE_GADGET,EINVAL,
		"reject an explicit host dr_mode on a gadget-only GHWPARAMS0 core"
	);
	if(!usb_role_test_mode(tree,dwc3_node,NULL)||
	   !usb_role_test_bool(tree,dwc3_node,"usb-role-switch",false)||
	   !usb_role_test_bool(tree,wrapper_node,"extcon",true))goto malformed;
	dwc3_node=fdt_path_offset(tree,"/ssusb@a600000/dwc3@a600000");
	if(dwc3_node<0)goto malformed;
	child.of.node=dwc3_node;
	usb_role_test_expect(
		&child,DWC3_GHWPARAMS0_MODE_HOST,true,USB_ROLE_HOST,true,true,
		"keep the legacy extcon monitor when GHWPARAMS0 only supports host"
	);
	check(
		qcom_dwc3_legacy_child_device_mode(&provider,&device_mode)==ENODEV,
		"refuse to guess a wrapper VBUS override without a DWC3 child"
	);
	check(
		consumer_switch&&usb_role_switch_set_role(consumer_switch,USB_ROLE_HOST)==0&&
		usb_role_switch_get_role(consumer_switch)==USB_ROLE_HOST&&
		usb_role_switch_get_orientation(consumer_switch)==1,
		"propagate the live host role and Type-C orientation through the legacy extcon"
	);
	check(
		dwc3_role_phy_mode(USB_ROLE_NONE)==PHY_MODE_USB_OTG&&
		dwc3_role_phy_mode(USB_ROLE_HOST)==PHY_MODE_USB_HOST&&
		dwc3_role_phy_mode(USB_ROLE_DEVICE)==PHY_MODE_USB_DEVICE,
		"translate every DWC3 data role to the matching PHY mode"
	);
	{
		dwc3_host*reset=zalloc(sizeof(*reset));
		uint8_t*regs=zalloc(DWC3_VER_NUMBER+sizeof(uint32_t));
		if(!reset||!regs)check(false,"allocate the DWC3 reset policy test");
		else{
			reset->base=regs;
			reset->length=DWC3_VER_NUMBER+sizeof(uint32_t);
			reset->role_initialized=true;
			mmio_write32(regs+DWC3_GSNPSID,0x5533330aU);
			check(dwc3_role_soft_reset_required(reset,USB_ROLE_HOST),
				"soft-reset every DWC_usb3 controller before a role change");
			mmio_write32(regs+DWC3_GSNPSID,0x33310000U);
			mmio_write32(regs+DWC3_VER_NUMBER,DWC31_REVISION_190A);
			check(!dwc3_role_soft_reset_required(reset,USB_ROLE_HOST),
				"skip the soft reset from DWC_usb31 revision 190a onwards");
			mmio_write32(regs+DWC3_VER_NUMBER,DWC31_REVISION_190A-0x100U);
			check(dwc3_role_soft_reset_required(reset,USB_ROLE_DEVICE),
				"soft-reset DWC_usb31 revisions older than 190a");
			mmio_write32(regs+DWC3_GSNPSID,0x33320000U);
			mmio_write32(regs+DWC3_VER_NUMBER,DWC31_REVISION_190A);
			check(!dwc3_role_soft_reset_required(reset,USB_ROLE_DEVICE),
				"leave DWC_usb32 role transitions to the controller");
			check(!dwc3_role_soft_reset_required(reset,USB_ROLE_NONE)&&
				!dwc3_role_soft_reset_required(NULL,USB_ROLE_HOST),
				"skip the soft reset without a concrete role or host");
			reset->role_initialized=false;
			check(!dwc3_role_soft_reset_required(reset,USB_ROLE_HOST),
				"skip the soft reset before the first role is applied");
		}
		free(reset);
		free(regs);
	}
	check(
		dwc3_clamp_role(USB_ROLE_NONE,USB_ROLE_HOST)==USB_ROLE_HOST&&
		dwc3_clamp_role(USB_ROLE_DEVICE,USB_ROLE_DEVICE)==USB_ROLE_DEVICE&&
		dwc3_clamp_role(USB_ROLE_DEVICE,USB_ROLE_HOST)==USB_ROLE_DEVICE&&
		dwc3_clamp_role(USB_ROLE_HOST,USB_ROLE_DEVICE)==USB_ROLE_HOST&&
		dwc3_clamp_role(USB_ROLE_HOST,USB_ROLE_NONE)==USB_ROLE_NONE,
		"clamp a single-role core to its capability but always allow removal"
	);
	goto out;
malformed:
	check(false,"update the DWC3 role property in the synthetic FDT");
out:
	usb_role_switch_put(consumer_switch);
	usb_role_switch_unregister(provider_switch);
	free(storage);
}
