/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "qcom-lmh-test"
#include<kernel/tests/selftest.h>
#include<kernel/core/driver.h>
#include<kernel/power/regulator.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<stdlib.h>
#include<string.h>

struct lmh_test_rail{bool enabled;int load;};

static int rail_enable(regulator_dev*rdev){
	struct lmh_test_rail*rail=regulator_get_drvdata(rdev);
	rail->enabled=true;
	return 0;
}

static int rail_disable(regulator_dev*rdev){
	struct lmh_test_rail*rail=regulator_get_drvdata(rdev);
	rail->enabled=false;
	return 0;
}

static int rail_load(regulator_dev*rdev,int load){
	struct lmh_test_rail*rail=regulator_get_drvdata(rdev);
	rail->load=load;
	return 0;
}

static int lmh_selftest(void){
	static const regulator_ops ops={.enable=rail_enable,.disable=rail_disable,.set_load=rail_load};
	regulator_desc desc[2]={
		{.name = "lmh-ref-test0", .ops = &ops, .n_voltages = 1,
		 .fixed_uV = 1200000},
		{.name = "lmh-ref-test1", .ops = &ops, .n_voltages = 1,
		 .fixed_uV = 880000},
	};
	struct lmh_test_rail rails[2]={0};
	regulator_dev*providers[2]={0};
	of_node nodes[2];
	static uint32_t storage[1024];
	fdt tree=storage;
	device dev={.id="lmh-reference-test"};
	const driver*drv=driver_find_by_id("qcom-lmh-downstream");
	fdt32_t settings0[]={cpu_to_fdt32(1200000),cpu_to_fdt32(1200000),cpu_to_fdt32(8000)};
	fdt32_t settings1[]={cpu_to_fdt32(880000),cpu_to_fdt32(880000),cpu_to_fdt32(30000)};
	unsigned passed=0,failed=0;
	bool probed=false;
	int node,r=EIO;
#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	if(!drv||fdt_create_empty_tree(tree,sizeof(storage)))return EIO;
	if(fdt_add_subnode(tree,0,"rail0")<0||fdt_add_subnode(tree,0,"rail1")<0||
	   (node=fdt_add_subnode(tree,0,"limits"))<0)return EIO;
	if(fdt_setprop_string(tree,node,"compatible","qcom,msm-hw-limits")||
	   fdt_setprop_u32(tree,node,"isens_vref_1p8-supply",1)||
	   fdt_setprop_u32(tree,node,"isens_vref_0p8-supply",2)||
	   fdt_setprop(tree,node,"isens-vref-1p8-settings",settings0,sizeof(settings0))||
	   fdt_setprop(tree,node,"isens-vref-0p8-settings",settings1,sizeof(settings1)))return EIO;
	for(unsigned i=0;i<2;i++){
		node=of_path_offset(tree,i?"/rail1":"/rail0");
		if(fdt_setprop_u32(tree,node,"phandle",i+1))return EIO;
	}
	dev.of=(of_node){.fdt=&tree,.node=of_path_offset(tree,"/limits")};
	if(!(dev.data=zalloc(drv->data_size)))return ENOMEM;
	for(unsigned i=0;i<2;i++){
		regulator_config config={.dev=&dev,.driver_data=&rails[i]};
		nodes[i]=(of_node){.fdt=&tree,.node=of_path_offset(tree,i?"/rail1":"/rail0")};
		config.of_node=&nodes[i];
		config.constraints.min_uV=config.constraints.max_uV=desc[i].fixed_uV;
		if(!(providers[i]=regulator_register(&desc[i],&config)))goto out;
		if(!i){
			check(drv->probe(&dev)==EPROBE_DEFER);
			check(!rails[0].enabled);
		}
	}
	r=drv->probe(&dev);
	check(!r);
	if(r)goto out;
	probed=true;
	check(rails[0].enabled&&rails[1].enabled&&rails[0].load==8000&&rails[1].load==30000);
	r=drv->remove(&dev);
	check(!r&&!rails[0].enabled&&!rails[1].enabled);
	if(!r)probed=false;
out:
	if(probed&&drv->remove(&dev))return EBUSY;
	for(unsigned i=2;i--;)if(providers[i])check(!regulator_unregister(providers[i]));
	free(dev.data);
	log_info("Qualcomm LMH reference self test: %u passed, %u failed",passed,failed);
	return r?r:failed?EIO:0;
#undef check
}

REGISTER_DRIVER_SELFTEST(qcom_lmh,"qcom-lmh","LMH reference supply probe and rollback",lmh_selftest,SELFTEST_DEFAULT);
