// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "qcom-pmic-enumeration-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/driver.h>
#include<kernel/soc/spmi.h>
#include<kernel/soc/qcom/pmic.h>
#include<kernel/power/power_supply.h>
#include<kernel/tests/selftest.h>
#include"qcom-pmic-fixture.h"

#define ENUM_PAGE 0x100U

static int enum_add_node(fdt tree,int parent,const char*name,const char*compatible,uint32_t sid){
	fdt32_t reg[2]={cpu_to_fdt32(sid),cpu_to_fdt32(0)};
	int node=fdt_add_subnode(tree,parent,name);
	if(node<0)return node;
	if(fdt_setprop_string(tree,node,"compatible",compatible))return -FDT_ERR_NOSPACE;
	if(fdt_setprop(tree,node,"reg",reg,sizeof(reg)))
		return -FDT_ERR_NOSPACE;
	return node;
}

static int enum_revision_page(qcom_pmic_fixture*fixture,uint8_t sid,uint8_t subtype,
	uint8_t major,uint8_t minor,uint8_t rev2){
	uint8_t page[16]={0};
	page[1]=rev2,page[2]=minor,page[3]=major,page[4]=0x51,page[5]=subtype;
	return qcom_pmic_fixture_fill(fixture,sid,ENUM_PAGE,page,sizeof(page));
}

static void enum_dispose(device*dev){
	if(!dev)return;
	if(dev->parent||dev->unregistering)(void)device_unregister(dev);
	if(dev->parent||dev->unregistering)return;
	device_mem_free_all(dev);
	free(dev->data);
	free(dev);
}

static device*enum_device(fdt*tree,int node,const driver*drv,const char*id){
	of_match*match=NULL;
	of_node of;
	device*dev;
	if(!driver_find_by_node(*tree,node,&match)){
		log_error("no driver match for node %s",fdt_get_name(*tree,node,NULL));
		return NULL;
	}
	of=(of_node){.fdt=tree,.node=node,.match=match};
	if(!(dev=device_create_by_driver(drv))){
		log_error("device allocation failed");
		return NULL;
	}
	if(device_fill_of_node(dev,&of)){
		log_error("device fill failed: %s",strerror(errno));
		enum_dispose(dev);
		return NULL;
	}
	strlcpy(dev->id,id,sizeof(dev->id));
	if(device_register(drv_system,dev)){
		log_error("device register failed: %s",strerror(errno));
		enum_dispose(dev);
		return NULL;
	}
	return dev;
}

static const qcom_spmi_pmic*enum_get(fdt*tree,int node){
	device consumer={0};
	consumer.of=(of_node){.fdt=tree,.node=node};
	return qcom_pmic_get(&consumer);
}

static bool enum_sid_read(qcom_pmic_fixture*fixture,uint8_t sid){
	for(size_t i=0;i<fixture->event_count;i++)
		if(fixture->events[i].sid==sid)return true;
	return false;
}

static int enum_pair_test(void){
	qcom_pmic_fixture*fixture=NULL;
	fdt tree=NULL;
	device*base_dev=NULL,*function_dev=NULL,*absent_dev=NULL,*orphan_dev=NULL;
	const driver*drv;
	const qcom_spmi_pmic*revision,*base_revision;
	int controller,base,function,absent,orphan,r=EIO;
	unsigned passed=0,failed=0;
	#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	if(!(drv=driver_find_by_id("qcom-spmi-pmic"))||!(tree=zalloc(8192))||
		!(fixture=zalloc(sizeof(*fixture))))goto out;
	if(fdt_create_empty_tree(tree,8192))goto out;
	if((controller=fdt_add_subnode(tree,0,"spmi@0"))<0)goto out;
	if((base=enum_add_node(tree,controller,"pmic@2","qcom,pm8998",2))<0||
		(function=enum_add_node(tree,controller,"pmic@3","qcom,pm8998",3))<0||
		(absent=enum_add_node(tree,controller,"pmic@6","qcom,pm8998",6))<0||
		(orphan=enum_add_node(tree,controller,"pmic@7","qcom,pm8998",7))<0)goto out;
	/* libfdt inserts subnodes ahead of existing children; resolve offsets last. */
	if((controller=of_path_offset(tree,"/spmi@0"))<0||
		(base=of_subnode_offset(tree,controller,"pmic@2"))<0||
		(function=of_subnode_offset(tree,controller,"pmic@3"))<0||
		(absent=of_subnode_offset(tree,controller,"pmic@6"))<0||
		(orphan=of_subnode_offset(tree,controller,"pmic@7"))<0)goto out;
	if(qcom_pmic_fixture_init(fixture,tree,controller,"pmic-enum-pair")||
		qcom_pmic_fixture_register(fixture))goto out;
	if(!(base_dev=enum_device(&tree,base,drv,"pmic-enum-base0"))||
		!(function_dev=enum_device(&tree,function,drv,"pmic-enum-func0"))||
		!(absent_dev=enum_device(&tree,absent,drv,"pmic-enum-base6"))||
		!(orphan_dev=enum_device(&tree,orphan,drv,"pmic-enum-func7")))goto out;
	check(driver_call_probe(function_dev)==EPROBE_DEFER);
	if(enum_revision_page(fixture,2,PM8998_SUBTYPE,3,2,0x10))goto out;
	qcom_pmic_fixture_clear_events(fixture);
	r=driver_call_probe(base_dev);
	check(r==0);
	check((base_revision=enum_get(&tree,base))!=NULL);
	if(base_revision)check(base_revision->valid&&base_revision->subtype==PM8998_SUBTYPE&&
		base_revision->major==3&&base_revision->minor==2);
	check(driver_call_probe(function_dev)==0);
	check((revision=enum_get(&tree,function))!=NULL);
	if(base_revision&&revision)check(revision->subtype==base_revision->subtype&&
		revision->major==base_revision->major&&revision->minor==base_revision->minor);
	check(!enum_sid_read(fixture,3));
	absent_dev->absent=true;
	check(driver_call_probe(orphan_dev)==ENODEV);
	r=failed?EIO:0;
out:
	enum_dispose(orphan_dev);
	enum_dispose(absent_dev);
	enum_dispose(function_dev);
	enum_dispose(base_dev);
	if(fixture&&fixture->registered)qcom_pmic_fixture_unregister(fixture);
	free(fixture);
	free(tree);
	#undef check
	log_info("Qualcomm PMIC enumeration pairing: %u passed, %u failed",passed,failed);
	return r;
}

static int enum_dual_bus_test(void){
	qcom_pmic_fixture*first=NULL,*second=NULL;
	fdt tree=NULL;
	device*first_base=NULL,*first_func=NULL,*second_base=NULL,*second_func=NULL;
	const driver*drv;
	const qcom_spmi_pmic*first_revision,*second_revision,*revision;
	int bus0,bus1,first_base_node,first_func_node,second_base_node,second_func_node,r=EIO;
	unsigned passed=0,failed=0;
	#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	if(!(drv=driver_find_by_id("qcom-spmi-pmic"))||!(tree=zalloc(8192))||
		!(first=zalloc(sizeof(*first)))||!(second=zalloc(sizeof(*second))))goto out;
	if(fdt_create_empty_tree(tree,8192))goto out;
	if((bus0=fdt_add_subnode(tree,0,"spmi@0"))<0)goto out;
	if((bus0=of_path_offset(tree,"/spmi@0"))<0)goto out;
	if((first_base_node=enum_add_node(tree,bus0,"pmic@2","qcom,pm8998",2))<0||
		(first_func_node=enum_add_node(tree,bus0,"pmic@3","qcom,pm8998",3))<0)goto out;
	if((bus1=fdt_add_subnode(tree,0,"spmi@1"))<0)goto out;
	if((bus1=of_path_offset(tree,"/spmi@1"))<0)goto out;
	if((second_base_node=enum_add_node(tree,bus1,"pmic@4","qcom,pm8998",4))<0||
		(second_func_node=enum_add_node(tree,bus1,"pmic@5","qcom,pm8998",5))<0)goto out;
	bus0=of_path_offset(tree,"/spmi@0");
	bus1=of_path_offset(tree,"/spmi@1");
	if(bus0<0||bus1<0||
		(first_base_node=of_subnode_offset(tree,bus0,"pmic@2"))<0||
		(first_func_node=of_subnode_offset(tree,bus0,"pmic@3"))<0||
		(second_base_node=of_subnode_offset(tree,bus1,"pmic@4"))<0||
		(second_func_node=of_subnode_offset(tree,bus1,"pmic@5"))<0)goto out;
	if(qcom_pmic_fixture_init(first,tree,bus0,"pmic-enum-bus0")||
		qcom_pmic_fixture_init(second,tree,bus1,"pmic-enum-bus1"))goto out;
	if(qcom_pmic_fixture_register(first)||qcom_pmic_fixture_register(second))goto out;
	if(!(first_base=enum_device(&tree,first_base_node,drv,"pmic-enum-bus0-base"))||
		!(first_func=enum_device(&tree,first_func_node,drv,"pmic-enum-bus0-func"))||
		!(second_base=enum_device(&tree,second_base_node,drv,"pmic-enum-bus1-base"))||
		!(second_func=enum_device(&tree,second_func_node,drv,"pmic-enum-bus1-func")))goto out;
	if(enum_revision_page(first,2,PM8998_SUBTYPE,3,1,0x11)||
		enum_revision_page(second,4,PM8998_SUBTYPE,4,7,0x22))goto out;
	check(driver_call_probe(first_base)==0);
	check(driver_call_probe(second_base)==0);
	check((first_revision=enum_get(&tree,first_base_node))&&first_revision->major==3);
	check((second_revision=enum_get(&tree,second_base_node))&&second_revision->major==4);
	check(driver_call_probe(first_func)==0);
	check(driver_call_probe(second_func)==0);
	revision=enum_get(&tree,first_func_node);
	check(revision&&revision->subtype==PM8998_SUBTYPE&&revision->major==3&&revision->minor==1);
	revision=enum_get(&tree,second_func_node);
	check(revision&&revision->subtype==PM8998_SUBTYPE&&revision->major==4&&revision->minor==7);
	r=failed?EIO:0;
out:
	enum_dispose(second_func);
	enum_dispose(second_base);
	enum_dispose(first_func);
	enum_dispose(first_base);
	if(second&&second->registered)qcom_pmic_fixture_unregister(second);
	if(first&&first->registered)qcom_pmic_fixture_unregister(first);
	free(second);
	free(first);
	free(tree);
	#undef check
	log_info("Qualcomm PMIC dual bus isolation: %u passed, %u failed",passed,failed);
	return r;
}

static int enum_debug_test(void){
	qcom_pmic_fixture*fixture=NULL;
	fdt tree=NULL;
	device*dev=NULL;
	const driver*drv;
	int controller,debug,pmic,r=EIO;
	unsigned passed=0,failed=0;
	#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	if(!(drv=driver_find_by_id("qcom-spmi-pmic"))||!(tree=zalloc(8192))||
		!(fixture=zalloc(sizeof(*fixture))))goto out;
	if(fdt_create_empty_tree(tree,8192))goto out;
	if((controller=fdt_add_subnode(tree,0,"spmi@0"))<0||
		(debug=fdt_add_subnode(tree,0,"spmi-debug@1000"))<0||
		fdt_setprop_string(tree,debug,"compatible","qcom,spmi-pmic-arb-debug")||
		(pmic=enum_add_node(tree,debug,"pmic@0","qcom,spmi-pmic",0))<0)goto out;
	if((controller=of_path_offset(tree,"/spmi@0"))<0||
		(debug=of_path_offset(tree,"/spmi-debug@1000"))<0||
		(pmic=of_subnode_offset(tree,debug,"pmic@0"))<0)goto out;
	if(qcom_pmic_fixture_init(fixture,tree,controller,"pmic-enum-debug")||
		qcom_pmic_fixture_register(fixture))goto out;
	if(!(dev=enum_device(&tree,pmic,drv,"pmic-enum-debug0")))goto out;
	qcom_pmic_fixture_clear_events(fixture);
	check(driver_call_probe(dev)==0);
	check(fixture->event_count==0);
	check(!enum_get(&tree,pmic)&&errno==ENODEV);
	r=failed?EIO:0;
out:
	enum_dispose(dev);
	if(fixture&&fixture->registered)qcom_pmic_fixture_unregister(fixture);
	free(fixture);
	free(tree);
	#undef check
	log_info("Qualcomm PMIC debug metadata: %u passed, %u failed",passed,failed);
	return r;
}

static int enum_generic_test(bool disabled_neighbor){
	qcom_pmic_fixture*fixture=NULL;
	fdt tree=NULL;
	device*dev=NULL;
	const driver*drv;
	const qcom_spmi_pmic*revision;
	int controller,pmic,r=EIO;
	unsigned passed=0,failed=0;
	#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	if(!(drv=driver_find_by_id("qcom-spmi-pmic"))||!(tree=zalloc(8192))||
		!(fixture=zalloc(sizeof(*fixture))))goto out;
	if(fdt_create_empty_tree(tree,8192))goto out;
	if((controller=fdt_add_subnode(tree,0,"spmi@0"))<0||
		(pmic=enum_add_node(tree,controller,"pmic@1","qcom,spmi-pmic",1))<0)goto out;
	if(disabled_neighbor){
		int neighbor=enum_add_node(tree,controller,"pmic@0","qcom,spmi-pmic",0);
		if(neighbor<0||fdt_setprop_string(tree,neighbor,"status","disabled"))goto out;
	}
	if((controller=of_path_offset(tree,"/spmi@0"))<0||
		(pmic=of_subnode_offset(tree,controller,"pmic@1"))<0)goto out;
	if(qcom_pmic_fixture_init(fixture,tree,controller,"pmic-enum-generic")||
		qcom_pmic_fixture_register(fixture))goto out;
	if(enum_revision_page(fixture,1,PM660_SUBTYPE,2,5,0x30))goto out;
	if(!(dev=enum_device(&tree,pmic,drv,"pmic-enum-generic1")))goto out;
	qcom_pmic_fixture_clear_events(fixture);
	check(driver_call_probe(dev)==0);
	check((revision=enum_get(&tree,pmic))&&revision->subtype==PM660_SUBTYPE);
	check(revision&&revision->major==2&&revision->minor==5);
	check(!enum_sid_read(fixture,0));
	r=failed?EIO:0;
out:
	enum_dispose(dev);
	if(fixture&&fixture->registered)qcom_pmic_fixture_unregister(fixture);
	free(fixture);
	free(tree);
	#undef check
	log_info("Qualcomm PMIC generic single SID (disabled neighbor %u): %u passed, %u failed",
		disabled_neighbor,passed,failed);
	return r;
}

typedef struct enum_fg_fixture{
	qcom_pmic_fixture pmic;
	uint16_t unowned;
}enum_fg_fixture;

static bool enum_fg_owned(spmi_controller*controller,uint8_t sid,uint16_t address){
	enum_fg_fixture*f=controller->private;
	(void)sid;
	return (address&0xff00)!=f->unowned;
}

static int enum_fg_test(void){
	enum_fg_fixture*f=zalloc(sizeof(*f));
	fdt tree=zalloc(8192);
	device*pmic=NULL,*gauge=NULL;
	const driver*pmic_driver=driver_find_by_id("qcom-spmi-pmic");
	const driver*fg_driver=driver_find_by_id("qcom-fg");
	spmi_controller_ops ops;
	power_supply*psy=NULL;
	union power_supply_propval value;
	unsigned passed=0,failed=0;
	bool started=false;
	int bus,node,parent,r=EIO;
	#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	if(!f||!tree||!pmic_driver||!fg_driver||fdt_create_empty_tree(tree,8192))goto out;
	if((bus=fdt_add_subnode(tree,0,"spmi"))<0||
		(parent=enum_add_node(tree,bus,"pmic","qcom,spmi-pmic",2))<0||
		(node=fdt_add_subnode(tree,parent,"fg"))<0||
		fdt_setprop_string(tree,node,"compatible","qcom,fg-gen3"))goto out;
	parent=of_path_offset(tree,"/spmi/pmic/fg");
	if((node=fdt_add_subnode(tree,parent,"soc"))<0||
		fdt_setprop_u32(tree,node,"reg",0x4000))goto out;
	parent=of_path_offset(tree,"/spmi/pmic/fg");
	if((node=fdt_add_subnode(tree,parent,"batt"))<0||
		fdt_setprop_u32(tree,node,"reg",0x4100))goto out;
	bus=of_path_offset(tree,"/spmi");
	if(qcom_pmic_fixture_init(&f->pmic,tree,bus,"pmic-enum-fg"))goto out;
	ops=*f->pmic.controller.ops;
	ops.address_owned=enum_fg_owned;
	f->pmic.controller.ops=&ops;
	if(qcom_pmic_fixture_register(&f->pmic)||
		enum_revision_page(&f->pmic,2,PMI8998_SUBTYPE,2,0,0))goto out;
	const uint8_t soc=0x10,batt=0x11,capacity[]={128,128};
	if(qcom_pmic_fixture_fill(&f->pmic,2,0x4005,&soc,1)||
		qcom_pmic_fixture_fill(&f->pmic,2,0x4105,&batt,1)||
		qcom_pmic_fixture_fill(&f->pmic,2,0x4009,capacity,sizeof(capacity)))goto out;
	parent=of_path_offset(tree,"/spmi/pmic");
	node=of_path_offset(tree,"/spmi/pmic/fg");
	if(!(pmic=enum_device(&tree,parent,pmic_driver,"pmic-fg-parent"))||
		driver_call_probe(pmic)||
		!(gauge=enum_device(&tree,node,fg_driver,"pmic-fg-test")))goto out;
	for(unsigned i=0;i<2;i++){
		f->unowned=0x4000+i*0x100;
		qcom_pmic_fixture_clear_events(&f->pmic);
		check(fg_driver->probe(gauge)==ENODEV);
		bool accessed=false;
		for(size_t j=0;j<f->pmic.event_count;j++)
			if((f->pmic.events[j].address&0xff00)==f->unowned)accessed=true;
		check(!accessed);
	}
	f->unowned=0;
	r=fg_driver->probe(gauge);
	check(!r);
	if(r)goto out;
	started=true;
	psy=power_supply_get_by_node(&gauge->of);
	check(psy&&power_supply_get_property(psy,POWER_SUPPLY_PROP_CAPACITY,&value)==0&&
		value.intval==50);
	r=failed?EIO:0;
out:
	if(psy)power_supply_put(psy);
	if(started&&fg_driver->remove(gauge))r=EIO;
	enum_dispose(gauge);
	enum_dispose(pmic);
	if(f&&f->pmic.registered)qcom_pmic_fixture_unregister(&f->pmic);
	free(f);
	free(tree);
	#undef check
	log_info("Qualcomm composite fuel gauge: %u passed, %u failed",passed,failed);
	return r;
}

static int qcom_pmic_enumeration_test(void){
	int r;
	if((r=enum_pair_test()))return r;
	if((r=enum_dual_bus_test()))return r;
	if((r=enum_debug_test()))return r;
	if((r=enum_generic_test(false)))return r;
	if((r=enum_generic_test(true)))return r;
	if((r=enum_fg_test()))return r;
	return 0;
}

REGISTER_DRIVER_SELFTEST(
	qcom_pmic_enumeration,"qcom-pmic-enumeration",
	"Qualcomm PMIC identification and USID pairing",
	qcom_pmic_enumeration_test,SELFTEST_DEFAULT
);
