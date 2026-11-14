/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "qcom-gxclkctl-test"
#include<defines.h>
#include<errno.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/power/power_domain.h>
#include<kernel/power/regulator.h>
#include<kernel/tests/selftest.h>

typedef struct gx_fixture{
	fdt tree;
	uint32_t tree_data[1024];
	device parent,dev,consumer;
	device_mem mem;
	power_domain domains[3];
	power_domain*slots[3];
	power_domain_provider provider;
	power_domain_handle*handle;
	regulator_dev*supply;
	bool supply_on;
	int disable_error;
	bool probed;
	uint32_t regs[0x6000U/sizeof(uint32_t)];
}gx_fixture;

static unsigned passed,failed;
static gx_fixture*retained;

static bool gx_check(bool condition,const char*message){
	if(condition)passed++;
	else failed++,log_error("FAIL: %s",message);
	return condition;
}

static int gx_test_enable(regulator_dev*rdev){
	gx_fixture*test=regulator_get_drvdata(rdev);
	test->supply_on=true;
	return 0;
}

static int gx_test_disable(regulator_dev*rdev){
	gx_fixture*test=regulator_get_drvdata(rdev);
	if(test->disable_error)return test->disable_error;
	test->supply_on=false;
	return 0;
}

static int gx_test_enabled(regulator_dev*rdev){
	gx_fixture*test=regulator_get_drvdata(rdev);
	return test->supply_on;
}

static const regulator_ops gx_reg_ops={
	.enable=gx_test_enable,.disable=gx_test_disable,.is_enabled=gx_test_enabled,
};

static const regulator_desc gx_reg_desc={
	.name="gx-test-supply",.ops=&gx_reg_ops,.fixed_uV=1000U,
};

static int gx_tree(gx_fixture*test,bool downstream){
	fdt32_t parents[6],consumer[2]={cpu_to_fdt32(2U),0U};
	const char*compatible=downstream?"qcom,sun-gx_clkctl":"qcom,sm8750-gxclkctl";
	int node;
	if(fdt_create_empty_tree(test->tree,sizeof(test->tree_data)))return EIO;
	if(fdt_add_subnode(test->tree,0,"parent")<0||fdt_add_subnode(test->tree,0,"gx")<0||
		fdt_add_subnode(test->tree,0,"consumer")<0||fdt_add_subnode(test->tree,0,"supply")<0)return EIO;
	node=of_path_offset(test->tree,"/parent");
	if(fdt_setprop_u32(test->tree,node,"phandle",1U)||fdt_setprop_u32(test->tree,node,"#power-domain-cells",1U))return EIO;
	node=of_path_offset(test->tree,"/supply");
	if(fdt_setprop_u32(test->tree,node,"phandle",3U))return EIO;
	for(unsigned index=0;index<3U;index++){
		parents[index*2U]=cpu_to_fdt32(1U);
		parents[index*2U+1U]=cpu_to_fdt32(index);
	}
	node=of_path_offset(test->tree,"/gx");
	if(fdt_setprop_string(test->tree,node,"compatible",compatible)||
		fdt_setprop_u32(test->tree,node,"phandle",2U)||
		fdt_setprop_u32(test->tree,node,"#power-domain-cells",1U)||
		fdt_setprop(test->tree,node,"power-domains",parents,downstream?8:24))return EIO;
	if(downstream&&fdt_setprop_u32(test->tree,node,"vdd_gx-supply",3U))return EIO;
	node=of_path_offset(test->tree,"/consumer");
	if(fdt_setprop(test->tree,node,"power-domains",consumer,sizeof(consumer)))return EIO;
	test->parent.of=(of_node){.fdt=&test->tree,.node=of_path_offset(test->tree,"/parent")};
	test->dev.of=(of_node){.fdt=&test->tree,.node=of_path_offset(test->tree,"/gx")};
	test->consumer.of=(of_node){.fdt=&test->tree,.node=of_path_offset(test->tree,"/consumer")};
	return 0;
}

static int gx_case(bool downstream){
	gx_fixture*test=zalloc(sizeof(*test));
	const driver*drv=NULL;
	const char*compatible=downstream?"qcom,sun-gx_clkctl":"qcom,sm8750-gxclkctl";
	unsigned offset=downstream?0U:0x4024U;
	unsigned parents=downstream?1U:3U;
	int error=EIO,cleanup=0;
	#define require(condition,message) do{if(!gx_check(condition,message))goto out;}while(0)
	if(!test)return ENOMEM;
	test->tree=test->tree_data;
	strlcpy(test->dev.id,"gx-fixture",sizeof(test->dev.id));
	strlcpy(test->parent.id,"gx-parent-fixture",sizeof(test->parent.id));
	test->parent.status=DEVICE_STARTED;
	test->dev.status=DEVICE_PROBING;
	require(!gx_tree(test,downstream),"build private GX binding fixtures");
	drv=driver_find_by_compatible(compatible,strlen(compatible),&test->dev.of.match);
	require(drv&&drv->probe&&drv->remove,"resolve both GX controller compatible strings");
	test->dev.driver=drv;
	test->dev.data=zalloc(drv->data_size);
	require(test->dev.data,"allocate the real GX controller state");
	test->mem=(device_mem){.base=(uintptr_t)test->regs,.length=offset+3U};
	test->dev.res=&test->mem;
	require(drv->probe(&test->dev)==ERANGE,"reject GX resources smaller than the selected GDSCR");
	test->mem.length=downstream?8U:sizeof(test->regs);
	if(downstream){
		of_node node={.fdt=&test->tree,.node=of_path_offset(test->tree,"/supply")};
		regulator_config config={.dev=&test->parent,.of_node=&node,.driver_data=test};
		test->supply=regulator_register(&gx_reg_desc,&config);
		require(test->supply,"register a private downstream GX regulator");
	}
	require(drv->probe(&test->dev)==EPROBE_DEFER,"defer GX until all power suppliers exist");
	for(unsigned index=0;index<3U;index++){
		test->domains[index]=(power_domain){.name="gx-parent",.id=index};
		test->slots[index]=&test->domains[index];
	}
	test->provider=(power_domain_provider){
		.dev=&test->parent,.domains=test->slots,.num_domains=3U,.power_domain_cells=1U,
		.of_fdt=test->tree,.of_node=test->parent.of.node,.of_node_valid=true,
	};
	require(!power_domain_provider_register(&test->provider),"register private GX power suppliers");
	require(!drv->probe(&test->dev),"probe the actual GX driver against RAM registers");
	test->probed=true;
	test->handle=power_domain_get_index(&test->consumer,0U);
	require(test->handle,"resolve the exported GX domain through DT");
	require(!power_domain_power_on(test->handle)&&test->regs[offset/4U]==0U,
		"GX power-on leaves its GDSCR for the GMU to program");
	for(unsigned index=0;index<parents;index++)
		require(test->domains[index].use_count==1U,"hold every GX parent while the domain is active");
	if(downstream)require(test->supply_on,"hold the downstream GX supply vote");
	test->regs[offset/4U]=BIT(31);
	require(power_domain_power_off(test->handle)==EBUSY&&test->handle->enable_count==1U,
		"refuse to release GX while hardware still reports power on");
	require(drv->remove(&test->dev)==EBUSY,"refuse to remove a live GX controller");
	test->regs[offset/4U]=0U;
	if(downstream){
		test->disable_error=EREMOTEIO;
		require(power_domain_power_off(test->handle)==EREMOTEIO&&test->handle->enable_count==1U&&test->supply_on,
			"retain GX references when the regulator refuses power-off");
		test->disable_error=0;
	}
	require(!power_domain_power_off(test->handle),"release GX only after the GMU has collapsed it");
	for(unsigned index=0;index<parents;index++)
		require(!test->domains[index].use_count,"release GX parent references after collapse");
	if(downstream)require(!test->supply_on,"release the downstream supply after GX collapse");
	require(drv->remove(&test->dev)==EBUSY,"retain the GX provider while a client handle exists");
	if(downstream){
		power_domain_put(test->handle);
		test->handle=NULL;
		require(!drv->remove(&test->dev),"remove a collapsed GX controller after the last handle");
		test->probed=false;
		test->regs[offset/4U]=BIT(31);
		require(!drv->probe(&test->dev)&&test->supply_on,"adopt a firmware-powered GX supply vote");
		test->probed=true;
		test->regs[offset/4U]=0U;
		test->disable_error=EREMOTEIO;
		require(drv->remove(&test->dev)==EREMOTEIO,"propagate failed regulator cleanup during GX remove");
		test->handle=power_domain_get_index(&test->consumer,0U);
		require(test->handle,"republish GX after remove fails to release its regulator");
		test->disable_error=0;
	}
	error=0;
out:
	test->disable_error=0;
	if(test->handle){
		test->regs[offset/4U]=0U;
		while(test->handle->enable_count){
			cleanup=power_domain_power_off(test->handle);
			if(cleanup)goto retain;
		}
		power_domain_put(test->handle);
	}
	if(test->probed||test->dev.remove_pending){
		cleanup=drv->remove(&test->dev);
		if(cleanup)goto retain;
	}
	if(test->provider.registered&&(cleanup=power_domain_provider_unregister(&test->provider))!=0)goto retain;
	if(test->supply&&(cleanup=regulator_unregister(test->supply))!=0)goto retain;
	free(test->dev.data);
	free(test);
	#undef require
	return error;
retain:
	retained=test;
	log_error("GX fixture cleanup retained live resources: %d",cleanup);
	return cleanup;
}

static int qcom_gxclkctl_selftest(void){
	int error;
	if(retained)return EBUSY;
	passed=0,failed=0;
	error=gx_case(false);
	if(!error)error=gx_case(true);
	if(error&&!failed)failed++;
	log_info("=== Qualcomm GX clock self test: %u passed, %u failed ===",passed,failed);
	return error?:failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_gxclkctl,"qcom-gxclkctl","Qualcomm GX power domain self test",qcom_gxclkctl_selftest,SELFTEST_DEFAULT);
