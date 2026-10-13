/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"usb-selftest-private.h"
#include"../../../drivers/usb/dwc3/dwc3-host/dwc3-host.h"
#include<libfdt.h>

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

void test_usb_role_binding(void){
	usb_role_test_state state={.role=USB_ROLE_NONE,.orientation=1};
	usb_role_switch_desc desc={
		.name="qcom-pdphy-selftest",
		.set=usb_role_test_set,
		.get=usb_role_test_get,
		.get_orientation=usb_role_test_orientation,
		.driver_data=&state,
	};
	void*storage=zalloc(4096);
	fdt tree=storage;
	fdt holder=tree;
	device provider={.id="qcom,usb-pdphy@1700",.status=DEVICE_STARTED};
	device wrapper={.id="ssusb@a600000",.status=DEVICE_STARTED};
	device child={.id="dwc3@a600000",.status=DEVICE_STARTED,.parent=&wrapper};
	usb_role_switch*provider_switch=NULL;
	usb_role_switch*consumer_switch=NULL;
	usb_role role=USB_ROLE_NONE;
	bool dynamic=false;
	bool legacy_extcon=false;
	int provider_node;
	int wrapper_node;
	int dwc3_node;
	int r;
	if(unlikely(!storage)){
		check(false,"allocate the DWC3 legacy-role FDT");
		return;
	}
	r=usb_role_test_build_fdt(tree,4096,&provider_node,&wrapper_node,&dwc3_node);
	check(r==0,"build the SDM845 legacy DWC3 extcon binding");
	if(r)goto out;
	provider.of=(of_node){.fdt=&holder,.node=provider_node};
	wrapper.of=(of_node){.fdt=&holder,.node=wrapper_node};
	child.of=(of_node){.fdt=&holder,.node=dwc3_node};
	provider_switch=usb_role_switch_register(&provider,&desc);
	check(provider_switch!=NULL,"register the QPNP PD PHY role provider");
	if(!provider_switch)goto out;
	consumer_switch=usb_role_switch_get(&wrapper);
	check(consumer_switch==provider_switch,"resolve the DWC3 parent extcon to its QPNP PD PHY role provider");
	check(
		dwc3_get_initial_role(&child,&role,&dynamic,&legacy_extcon)==0&&
		role==USB_ROLE_DEVICE&&dynamic&&legacy_extcon,
		"treat a downstream DWC3 child without dr_mode as a dynamic legacy-extcon port"
	);
	check(
		consumer_switch&&usb_role_switch_set_role(consumer_switch,USB_ROLE_HOST)==0&&
		usb_role_switch_get_role(consumer_switch)==USB_ROLE_HOST&&
		usb_role_switch_get_orientation(consumer_switch)==1,
		"propagate the live host role and Type-C orientation through the legacy extcon"
	);
	if(fdt_setprop_string(tree,dwc3_node,"dr_mode","host")<0)goto malformed;
	check(
		dwc3_get_initial_role(&child,&role,&dynamic,&legacy_extcon)==0&&
		role==USB_ROLE_HOST&&!dynamic&&!legacy_extcon,
		"honor a fixed DWC3 host role"
	);
	if(fdt_setprop_string(tree,dwc3_node,"dr_mode","peripheral")<0)goto malformed;
	check(
		dwc3_get_initial_role(&child,&role,&dynamic,&legacy_extcon)==0&&
		role==USB_ROLE_DEVICE&&!dynamic&&!legacy_extcon,
		"honor a fixed DWC3 peripheral role"
	);
	if(fdt_setprop_string(tree,dwc3_node,"dr_mode","otg")<0)goto malformed;
	check(
		dwc3_get_initial_role(&child,&role,&dynamic,&legacy_extcon)==0&&
		role==USB_ROLE_DEVICE&&dynamic&&legacy_extcon,
		"connect a downstream DWC3 OTG role to its parent extcon"
	);
	check(
		dwc3_role_phy_mode(USB_ROLE_NONE)==PHY_MODE_USB_OTG&&
		dwc3_role_phy_mode(USB_ROLE_HOST)==PHY_MODE_USB_HOST&&
		dwc3_role_phy_mode(USB_ROLE_DEVICE)==PHY_MODE_USB_DEVICE,
		"translate every DWC3 data role to the matching PHY mode"
	);
	goto out;
malformed:
	check(false,"update the DWC3 role property in the synthetic FDT");
out:
	usb_role_switch_put(consumer_switch);
	usb_role_switch_unregister(provider_switch);
	free(storage);
}
