/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "qce-binding-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/tests/selftest.h>

static int qce_binding_selftest(void){
	const char*compatible="qcom,qcedev";
	of_match*match=NULL;
	const driver*drv=driver_find_by_compatible(compatible,strlen(compatible),&match);
	uint64_t storage[128];
	fdt tree=storage;
	int node,r;
	if(!drv||!drv->probe||!drv->probe_check||strcmp(drv->id,"qcom-qce"))return EIO;
	if(fdt_create_empty_tree(storage,sizeof(storage))||
		(node=fdt_add_subnode(storage,0,"crypto"))<0||
		fdt_setprop_string(storage,node,"compatible",compatible))return EIO;
	device*dev=device_create_by_driver(drv);
	if(!dev)return ENOMEM;
	/* An unmapped window makes any premature MMIO access fail the test. */
	device_mem memory={.length=0x10000};
	dev->of=(of_node){.fdt=&tree,.node=node,.match=match};
	dev->res=&memory;
	r=drv->probe_check(dev);
	if(r==ENODEV)r=drv->probe(dev);
	dev->res=NULL;
	free(dev->data);
	free(dev);
	if(r!=ENODEV){
		log_error("missing DMA properties returned %d instead of ENODEV",r);
		return EIO;
	}
	log_debug("downstream QCE without DMA properties rejected before MMIO");
	return 0;
}

REGISTER_DRIVER_SELFTEST(qce_binding,"qce-binding","downstream QCE probe validation",qce_binding_selftest,SELFTEST_DEFAULT);
