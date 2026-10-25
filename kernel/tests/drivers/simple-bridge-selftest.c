/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "simple-bridge-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>

static int simple_bridge_selftest(void){
	const driver*drv=driver_find_by_id("simple-display-bridge");
	char blob[512];
	fdt tree=blob;
	device dev={0};
	unsigned passed=0,failed=0;
	int node,r;
	#define check(ok,what) do{if(ok)passed++;else{failed++;log_error("FAIL: %s",what);}}while(0)
	if(!drv)return ENODEV;
	if(fdt_create_empty_tree(blob,sizeof(blob))!=0)return EINVAL;
	node=fdt_add_subnode(tree,0,"supply");
	if(node<0||fdt_setprop_u32(tree,node,"phandle",1)!=0)return EINVAL;
	strlcpy(dev.id,"simple-bridge-test",sizeof(dev.id));
	dev.driver=drv,dev.of=(of_node){.fdt=&tree,.node=0};
	if(!(dev.data=zalloc(drv->data_size)))return ENOMEM;
	r=drv->probe(&dev);
	check(!r,"a bridge without optional supply or GPIO probes");
	if(!r)check(!drv->remove(&dev),"release a bridge without optional power resources");
	if(fdt_setprop_u32(tree,0,"vdd-supply",1)==0){
		r=drv->probe(&dev);
		check(r==EPROBE_DEFER,"an explicitly described supply still defers until available");
		if(!r)(void)drv->remove(&dev);
	}else check(false,"create an explicit deferred bridge supply");
	free(dev.data);
	log_info("=== simple bridge self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(simple_bridge,"simple-bridge","transparent bridge resources",simple_bridge_selftest,SELFTEST_DEFAULT);

static int onboard_usb_power_selftest(void){
	char blob[512];
	fdt tree=blob;
	device dev={0};
	of_match*match=NULL;
	const driver*drv;
	int node,r;
	unsigned passed=0,failed=0;
	#define check(ok,what) do{if(ok)passed++;else{failed++;log_error("FAIL: %s",what);}}while(0)
	if(fdt_create_empty_tree(blob,sizeof(blob))!=0)return EINVAL;
	if(fdt_setprop_string(tree,0,"compatible","usb1a86,8091")!=0)return EINVAL;
	node=fdt_add_subnode(tree,0,"supply");
	if(node<0||fdt_setprop_u32(tree,node,"phandle",1)!=0)return EINVAL;
	drv=driver_find_by_node(tree,0,&match);
	if(!drv)return ENODEV;
	strlcpy(dev.id,"onboard-usb-power-test",sizeof(dev.id));
	dev.driver=drv,dev.of=(of_node){.fdt=&tree,.node=0,.match=match};
	if(!(dev.data=zalloc(drv->data_size)))return ENOMEM;
	r=drv->probe(&dev);
	check(!r,"an externally powered onboard USB device accepts omitted supplies");
	if(!r)check(!drv->remove(&dev),"release an externally powered onboard USB device");
	if(fdt_setprop_u32(tree,0,"vdd33-supply",1)==0){
		r=drv->probe(&dev);
		check(r==EPROBE_DEFER,"an explicit USB supply still waits for its provider");
		if(!r)(void)drv->remove(&dev);
	}else check(false,"describe an explicit USB supply");
	free(dev.data);
	log_info("=== onboard USB power self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(onboard_usb_power,"onboard-usb-power","onboard USB supplies",onboard_usb_power_selftest,SELFTEST_DEFAULT);
