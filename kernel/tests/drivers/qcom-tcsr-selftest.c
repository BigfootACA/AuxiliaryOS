#define TAG "qcom-tcsr-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/tests/selftest.h>

static bool tcsr_check(bool condition,const char*what,unsigned*passed,unsigned*failed){
	if(condition)(*passed)++;
	else{
		(*failed)++;
		log_error("FAIL: %s",what);
	}
	return condition;
}

static int qcom_tcsr_selftest(void){
	static const struct{
		const char*compatible;
		size_t size;
		uint32_t offsets[4];
	}cases[]={
		{"qcom,kaanapali-tcsr",0x30000,{0x15044,0x15054,0x1505c,0x1504c}},
		{"qcom,canoe-tcsrcc",0x1c,{0,0x10,0x18,0x08}},
	};
	static device dev,consumer,parent;
	static device_mem resource;
	static clk_fixed_rate fixed;
	static clk_hw*input;
	static clk_provider source;
	static fdt tree;
	static uint32_t*registers;
	static clk*held;
	static bool fixture_busy;
	unsigned passed=0,failed=0;
#define check(condition,what) tcsr_check(condition,what,&passed,&failed)
	if(fixture_busy){
		check(false,"preserve the previously registered TCSR fixture after busy cleanup");
		return EBUSY;
	}
	for(unsigned variant=0;variant<ARRAY_SIZE(cases);variant++){
		of_match*match=NULL;
		const driver*controller=driver_find_by_compatible(cases[variant].compatible,
			strlen(cases[variant].compatible),&match);
		dev=(device){.id="tcsr-clock-model",.status=DEVICE_STARTED};
		consumer=(device){0};
		parent=(device){.id="tcsr-xo-model",.status=DEVICE_STARTED};
		resource=(device_mem){.length=cases[variant].size};
		fixed=(clk_fixed_rate){0};
		input=variant?clk_hw_get_by_name("bi_tcxo"):NULL;
		source=(clk_provider){0};
		tree=NULL;
		registers=NULL;
		held=NULL;
		bool own_input=false,probed=false,published=false;
		int parent_node,controller_node,consumer_node,result;
		check(controller&&match,"match both SM8850 TCSR bindings");
		if(!controller||!match)continue;
		fixture_busy=true;
		tree=zalloc(4096);
		registers=malloc(cases[variant].size);
		dev.data=zalloc(controller->data_size);
		if(!check(tree&&registers&&dev.data,"allocate TCSR probe model"))goto cleanup;
		for(size_t word=0;word<cases[variant].size/4;word++)registers[word]=0xa5a50000U;
		if(!check(!fdt_create_empty_tree(tree,4096),"create TCSR binding tree"))goto cleanup;
		parent_node=fdt_add_subnode(tree,0,"xo");
		if(!check(parent_node>=0&&!fdt_setprop_u32(tree,parent_node,"phandle",1)&&
			!fdt_setprop_u32(tree,parent_node,"#clock-cells",0),"describe XO provider"))goto cleanup;
		controller_node=fdt_add_subnode(tree,0,"tcsr");
		if(!check(controller_node>=0&&!fdt_setprop_u32(tree,controller_node,"phandle",2)&&
			!fdt_setprop_u32(tree,controller_node,"#clock-cells",1),"describe TCSR provider"))goto cleanup;
		if(!variant&&!check(!fdt_setprop_u32(tree,controller_node,"clocks",1),"retain mainline XO phandle"))goto cleanup;
		consumer_node=fdt_add_subnode(tree,0,"consumer");
		fdt32_t clocks[]={cpu_to_fdt32(2),0};
		if(!check(consumer_node>=0&&!fdt_setprop(tree,consumer_node,"clocks",clocks,sizeof(clocks)),
			"describe indexed reference-clock consumer"))goto cleanup;
		if(!input){
			input=clk_fixed_rate_init(&fixed,variant?"bi_tcxo":"tcsr-test-xo",19200000);
			if(!check(input&&!clk_hw_register(input),"register XO input"))goto cleanup;
			own_input=true;
		}
		parent.of=(of_node){.fdt=&tree,.node=fdt_path_offset(tree,"/xo")};
		source=(clk_provider){.dev=&parent,.clocks=&input,.num_clocks=1,.clock_cells=0,
			.of_fdt=tree,.of_node=parent.of.node,.of_node_valid=true};
		if(!variant&&!check(!clk_provider_register(&source),"publish XO input"))goto cleanup;
		dev.driver=controller;
		dev.of=(of_node){.fdt=&tree,.node=fdt_path_offset(tree,"/tcsr"),.match=match};
		spinlock_init(&dev.lock);
		if(!check(!device_register(drv_system,&dev),"publish TCSR device for phandle lookup"))goto cleanup;
		published=true;
		resource.base=(uintptr_t)registers;
		dev.res=&resource;
		resource.length=cases[variant].offsets[2];
		check(controller->probe(&dev)==ENODEV,"reject resources missing the final gate word");
		resource.length=cases[variant].size;
		result=controller->probe(&dev);
		if(!check(!result,"probe the exact mainline and downstream resource sizes"))goto cleanup;
		probed=true;
		consumer.of=(of_node){.fdt=&tree,.node=fdt_path_offset(tree,"/consumer")};
		for(unsigned index=0;index<4;index++){
			clk*clock;
			clocks[1]=cpu_to_fdt32(index);
			if(!check(!fdt_setprop_inplace(tree,consumer.of.node,"clocks",clocks,sizeof(clocks)),
				"select a TCSR reference-clock ID"))continue;
			clock=clk_get_index(&consumer,0);
			if(!check(clock!=NULL,"resolve all four clock IDs through the provider"))continue;
			check(!clk_prepare_enable(clock),"enable a TCSR gate");
			check(registers[cases[variant].offsets[index]/4]==0xa5a50001U,
				"change only bit zero at the Linux gate offset");
			if(index)check(clk_get_rate(clock)==clk_hw_get_rate(input),"USB and UFS gates inherit XO rate");
			bool unchanged=true;
			for(size_t word=0;word<cases[variant].size/4;word++)
				if(registers[word]!=(0xa5a50000U|(word==cases[variant].offsets[index]/4)))unchanged=false;
			check(unchanged,"preserve every unrelated register and gate bit");
			clk_disable_unprepare(clock);
			check(registers[cases[variant].offsets[index]/4]==0xa5a50000U,"disable only the selected reference gate");
			clk_put(clock);
		}
		clocks[1]=cpu_to_fdt32(4);
		check(!fdt_setprop_inplace(tree,consumer.of.node,"clocks",clocks,sizeof(clocks))&&
			!clk_get_index(&consumer,0),"reject an out-of-range reference-clock ID");
		clocks[1]=0;
		check(!fdt_setprop_inplace(tree,consumer.of.node,"clocks",clocks,sizeof(clocks)),
			"select a published clock for the busy-remove test");
		held=clk_get_index(&consumer,0);
		check(held!=NULL,"retain an external handle to force provider removal busy");
		result=driver_call_remove(&dev);
		check(held&&result==EBUSY&&dev.status==DEVICE_STARTED,
			"keep the registered TCSR fixture alive when provider removal is busy");
		if(held)clk_put(held),held=NULL;
		result=driver_call_remove(&dev);
		check(!result&&dev.status==DEVICE_STOPPED,
			"retry TCSR removal after releasing the external clock handle");
		if(!result)probed=false;
cleanup:
		if(probed){
			result=driver_call_remove(&dev);
			if(result==EBUSY&&held){clk_put(held),held=NULL;result=driver_call_remove(&dev);}
			if(!check(!result,"remove TCSR provider after releasing retained references"))return EBUSY;
		}
		if(held)clk_put(held),held=NULL;
		dev.status=DEVICE_STOPPED;
		if(published&&!check(!device_unregister(&dev),"unpublish TCSR device"))return EBUSY;
		if(source.registered&&!check(!clk_provider_unregister(&source),"remove XO provider"))return EBUSY;
		if(own_input&&!check(!clk_hw_unregister(input),"remove XO input"))return EBUSY;
		free(dev.data);
		free(registers);
		free(tree);
		dev=(device){0};
		consumer=(device){0};
		parent=(device){0};
		resource=(device_mem){0};
		fixed=(clk_fixed_rate){0};
		input=NULL;
		source=(clk_provider){0};
		tree=NULL;
		registers=NULL;
		fixture_busy=false;
	}
	log_info("SM8850 TCSR self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
#undef check
}

REGISTER_DRIVER_SELFTEST(qcom_tcsr,"qcom-tcsr","SM8850 TCSR clock bindings and gate registers",qcom_tcsr_selftest,SELFTEST_DEFAULT);
