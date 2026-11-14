/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "pmic-glink-binding-test"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/driver.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/power/power_supply.h>
#include<kernel/tests/selftest.h>

struct glink_fixture{
	uint8_t storage[4096];
	fdt tree;
	device dev[3];
	bool probed[3];
};

static bool glink_test_battery(void){
	return power_supply_find_by_name("qcom-battmgr-bat")!=NULL;
}

static int glink_test_tree(struct glink_fixture*f){
	static const char*const clients[]={
		"qcom,altmode-glink","qcom,ucsi-glink","qcom,battery-charger",
	};
	int node,child;
	f->tree=f->storage;
	if(fdt_create_empty_tree(f->tree,sizeof(f->storage)))return EINVAL;
	node=fdt_add_subnode(f->tree,0,"control");
	if(node<0||fdt_setprop_string(f->tree,node,"compatible","qcom,pmic-glink"))
		return EINVAL;
	if(fdt_setprop_string(f->tree,node,"qcom,pmic-glink-channel",
		"PMIC_RTR_ADSP_APPS"))return EINVAL;
	for(unsigned i=0;i<ARRAY_SIZE(clients);i++){
		child=fdt_add_subnode(f->tree,node,clients[i]);
		if(child<0||
		   fdt_setprop_string(f->tree,child,"compatible",clients[i]))return EINVAL;
	}
	node=fdt_add_subnode(f->tree,0,"logs");
	if(node<0||fdt_setprop_string(f->tree,node,"compatible","qcom,pmic-glink"))
		return EINVAL;
	if(fdt_setprop_string(f->tree,node,"qcom,pmic-glink-channel",
		"PMIC_LOGS_ADSP_APPS"))return EINVAL;
	child=fdt_add_subnode(f->tree,node,"debug");
	if(child<0||
	   fdt_setprop_string(f->tree,child,"compatible","qcom,battery-debug"))
		return EINVAL;
	node=fdt_add_subnode(f->tree,0,"mainline");
	return node<0||fdt_setprop_string(f->tree,node,"compatible","qcom,pmic-glink")?EINVAL:0;
}

static int glink_test_probe(struct glink_fixture*f,unsigned index){
	device*dev=&f->dev[index];
	int r=dev->driver->probe(dev);
	if(!r)f->probed[index]=true;
	return r;
}

static int glink_test_remove(struct glink_fixture*f,unsigned index){
	device*dev=&f->dev[index];
	int r=f->probed[index]?dev->driver->remove(dev):0;
	if(!r)f->probed[index]=false;
	return r;
}

static int pmic_glink_binding_selftest(void){
	static const char*const paths[]={"/control","/logs","/mainline"};
	struct glink_fixture*f=zalloc(sizeof(*f));
	unsigned passed=0,failed=0;
	int r=ENOMEM,cleanup;
	if(!f)return r;
	if((r=glink_test_tree(f))!=0)goto out;
	for(unsigned i=0;i<ARRAY_SIZE(f->dev);i++){
		device*dev=&f->dev[i];
		dev->of=(of_node){.fdt=&f->tree,.node=of_path_offset(f->tree,paths[i])};
		dev->driver=driver_find_by_node(f->tree,dev->of.node,&dev->of.match);
		if(!dev->driver||strcmp(dev->driver->id,"qcom-pmic-glink")){r=ENODEV;goto out;}
		if(!(dev->data=zalloc(dev->driver->data_size))){r=ENOMEM;goto out;}
		dev->status=DEVICE_PROBING;
		strcpy(dev->id,i==0?"glink-control-test":
			i==1?"glink-logs-test":"glink-mainline-test");
	}
#define check(c,w) do{if(c)passed++;else{failed++;log_error("FAIL: %s",w);}}while(0)
	check(!glink_test_probe(f,0),"probe control channel with generic downstream compatible");
	check(glink_test_battery(),"register the control channel's battery client");
	check(!glink_test_probe(f,1),"probe log channel without duplicating control clients");
	check(glink_test_battery(),"leave the control battery registered after log-channel probe");
	if((r=glink_test_remove(f,0))!=0)goto out;
	check(!glink_test_battery(),"the log channel owns no battery client");
	check(!glink_test_probe(f,2)&&glink_test_battery(),
		"retain implicit clients for mainline");
	if((r=glink_test_remove(f,2))!=0)goto out;
	if((r=glink_test_remove(f,1))!=0)goto out;
	int node=of_path_offset(f->tree,"/mainline");
	if(fdt_setprop(f->tree,node,"qcom,pmic-glink-channel","x",1)){r=EINVAL;goto out;}
	f->dev[2].of.node=of_path_offset(f->tree,"/mainline");
	check(glink_test_probe(f,2)==EINVAL&&!glink_test_battery(),
		"reject an unterminated channel string");
	log_info("PMIC GLINK binding self test: %u passed, %u failed",passed,failed);
	r=failed?EIO:0;
#undef check
out:
	for(unsigned i=ARRAY_SIZE(f->dev);i>0;i--)
		if((cleanup=glink_test_remove(f,i-1))!=0)return cleanup;
	for(unsigned i=0;i<ARRAY_SIZE(f->dev);i++)free(f->dev[i].data);
	free(f);
	return r;
}

REGISTER_DRIVER_SELFTEST(pmic_glink_binding,"pmic-glink-binding",
	"PMIC GLINK binding clients",pmic_glink_binding_selftest,SELFTEST_DEFAULT);
